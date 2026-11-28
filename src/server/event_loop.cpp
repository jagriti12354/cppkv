#include "server/event_loop.h"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>

#include "protocol/resp_writer.h"

namespace cppkv {

namespace {

constexpr int kMaxEvents = 256;
constexpr auto kTickInterval = std::chrono::milliseconds(1000);
constexpr int kEpollTimeoutMs = 100;
constexpr int kListenBacklog = 512;

void die(const char* what) {
  std::perror(what);
  std::exit(1);
}

std::string to_upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
  return s;
}

}  // namespace

EventLoop::EventLoop(ServerOptions options, KVStore& store)
    : options_(std::move(options)), store_(store), last_tick_(std::chrono::steady_clock::now()) {
  listen_fd_ = net::make_listen_socket(options_.port, kListenBacklog);

  epoll_fd_ = epoll_create1(0);
  if (epoll_fd_ < 0)
    die("epoll_create1");

  epoll_event ev{};
  ev.events = EPOLLIN;
  ev.data.fd = listen_fd_;
  if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, listen_fd_, &ev) < 0) {
    die("epoll_ctl(listen_fd)");
  }

  std::printf("cppkv listening on port %d (%s)\n", options_.port,
              options_.replica_of ? "replica" : "primary");
  std::fflush(stdout);

  if (options_.replica_of) {
    connect_to_primary();
  }
}

EventLoop::~EventLoop() {
  for (auto& [fd, conn] : connections_) {
    close(fd);
  }
  close(listen_fd_);
  close(epoll_fd_);
}

Connection& EventLoop::add_connection(int fd, ConnRole role) {
  epoll_event ev{};
  ev.events = EPOLLIN;
  ev.data.fd = fd;
  if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) < 0) {
    die("epoll_ctl(add)");
  }
  return connections_.emplace(fd, Connection(fd, role)).first->second;
}

void EventLoop::accept_new_connections() {
  for (;;) {
    sockaddr_in client_addr{};
    socklen_t addr_len = sizeof(client_addr);
    int client_fd = accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_addr), &addr_len);
    if (client_fd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK)
        break;
      if (errno == EINTR)
        continue;
      break;  // transient accept error; try again on the next epoll_wait
    }
    net::set_nonblocking(client_fd);
    int one = 1;
    setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    add_connection(client_fd, ConnRole::kClient);
  }
}

void EventLoop::connect_to_primary() {
  int fd = net::connect_to(*options_.replica_of);
  if (fd < 0) {
    std::fprintf(stderr, "replica: cannot reach primary %s, will retry\n",
                 options_.replica_of->to_string().c_str());
    return;
  }
  primary_fd_ = fd;
  Connection& link = add_connection(fd, ConnRole::kPrimaryLink);
  link.queue(resp::command({"SYNC"}));
  mark_dirty(fd);
  std::printf("replica: connected to primary %s, requested SYNC\n",
              options_.replica_of->to_string().c_str());
  std::fflush(stdout);
}

void EventLoop::mark_dirty(int fd) {
  dirty_.insert(fd);
}

void EventLoop::update_write_interest(Connection& conn) {
  bool want = conn.has_pending_write();
  if (want == conn.write_interest()) {
    return;  // skip the syscall when nothing changes
  }
  epoll_event ev{};
  ev.events = EPOLLIN | (want ? static_cast<uint32_t>(EPOLLOUT) : 0u);
  ev.data.fd = conn.fd();
  epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, conn.fd(), &ev);
  conn.set_write_interest(want);
}

void EventLoop::flush_dirty() {
  // Collect first: close_connection() mutates dirty_.
  std::vector<int> fds(dirty_.begin(), dirty_.end());
  dirty_.clear();
  for (int fd : fds) {
    auto it = connections_.find(fd);
    if (it == connections_.end())
      continue;
    if (!it->second.flush()) {
      close_connection(fd);
      continue;
    }
    update_write_interest(it->second);
  }
}

void EventLoop::close_connection(int fd) {
  auto it = connections_.find(fd);
  if (it != connections_.end() && it->second.role() == ConnRole::kReplica) {
    std::printf("primary: replica on fd %d detached\n", fd);
    std::fflush(stdout);
  }
  epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
  close(fd);
  connections_.erase(fd);
  replica_fds_.erase(fd);
  dirty_.erase(fd);
  if (fd == primary_fd_) {
    primary_fd_ = -1;  // on_tick() will reconnect and resync
    std::fprintf(stderr, "replica: lost link to primary, will reconnect\n");
  }
}

std::string EventLoop::cmd_role() const {
  if (options_.replica_of) {
    return resp::array({resp::bulk_string("replica"),
                        resp::bulk_string(options_.replica_of->to_string()),
                        resp::bulk_string(primary_fd_ >= 0 ? "connected" : "connecting")});
  }
  return resp::array(
      {resp::bulk_string("primary"), resp::integer(static_cast<int64_t>(replica_fds_.size()))});
}

void EventLoop::attach_replica(Connection& conn) {
  conn.set_role(ConnRole::kReplica);
  replica_fds_.insert(conn.fd());
  // Full sync: the replica rebuilds the dataset from these commands, then
  // keeps up via propagate(). Both go down the same ordered TCP stream, so
  // no write can be applied before the snapshot it depends on.
  std::string payload;
  auto commands = store_.snapshot();
  for (const auto& cmd : commands) {
    payload += resp::command(cmd);
  }
  conn.queue(payload);
  mark_dirty(conn.fd());
  std::printf("primary: replica attached on fd %d, full sync of %zu commands\n", conn.fd(),
              commands.size());
  std::fflush(stdout);
}

void EventLoop::propagate(const std::vector<std::string>& args) {
  if (replica_fds_.empty()) {
    return;
  }
  std::string encoded = resp::command(args);
  for (int fd : replica_fds_) {
    auto it = connections_.find(fd);
    if (it == connections_.end())
      continue;
    it->second.queue(encoded);
    mark_dirty(fd);
  }
}

std::string EventLoop::dispatch(Connection& conn, const std::vector<std::string>& args) {
  if (args.empty()) {
    return resp::error("ERR empty command");
  }
  std::string cmd = to_upper(args[0]);

  if (cmd == "ROLE") {
    return cmd_role();
  }
  if (cmd == "SYNC") {
    if (options_.replica_of) {
      return resp::error("ERR chained replication is not supported");
    }
    if (conn.role() == ConnRole::kClient) {
      attach_replica(conn);
    }
    return "";  // the snapshot is the reply
  }

  if (KVStore::is_write_command(cmd)) {
    if (options_.replica_of && conn.role() != ConnRole::kPrimaryLink) {
      return resp::error("READONLY You can't write against a read only replica.");
    }
    std::string reply = store_.execute(args);
    if (!reply.empty() && reply[0] != '-') {
      propagate(args);
    }
    return reply;
  }
  return store_.execute(args);
}

bool EventLoop::process_commands(Connection& conn) {
  for (;;) {
    resp::ParseResult result = conn.next_command();
    if (result.status == resp::ParseStatus::kNeedMoreData) {
      return true;
    }
    if (result.status == resp::ParseStatus::kProtocolError) {
      // Best-effort: get the error out before dropping the client.
      conn.queue(resp::error("ERR Protocol error"));
      conn.flush();
      return false;
    }
    std::string reply = dispatch(conn, result.args);
    // Replies to the primary's replication stream are discarded: the
    // primary isn't waiting for them.
    if (conn.role() != ConnRole::kPrimaryLink && !reply.empty()) {
      conn.queue(reply);
      mark_dirty(conn.fd());
    }
  }
}

void EventLoop::handle_event(int fd, uint32_t events) {
  auto it = connections_.find(fd);
  if (it == connections_.end())
    return;
  Connection& conn = it->second;

  if (events & (EPOLLHUP | EPOLLERR)) {
    close_connection(fd);
    return;
  }

  if (events & EPOLLIN) {
    bool open = conn.read_available();
    // Execute whatever arrived even if the peer has since closed.
    bool ok = process_commands(conn);
    if (!open || !ok) {
      close_connection(fd);
      return;
    }
  }
  if (events & EPOLLOUT) {
    mark_dirty(fd);
  }
}

void EventLoop::on_tick() {
  // Active expiry. Runs on a wall-clock schedule, not only when the loop is
  // idle, so expired keys are reclaimed under sustained load too.
  store_.sweep_expired();
  if (options_.replica_of && primary_fd_ < 0) {
    connect_to_primary();
  }
}

void EventLoop::run() {
  std::vector<epoll_event> events(kMaxEvents);

  for (;;) {
    int n = epoll_wait(epoll_fd_, events.data(), kMaxEvents, kEpollTimeoutMs);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      die("epoll_wait");
    }
    for (int i = 0; i < n; ++i) {
      int fd = events[i].data.fd;
      if (fd == listen_fd_) {
        accept_new_connections();
      } else {
        handle_event(fd, events[i].events);
      }
    }

    auto now = std::chrono::steady_clock::now();
    if (now - last_tick_ >= kTickInterval) {
      last_tick_ = now;
      on_tick();
    }
    flush_dirty();
  }
}

}  // namespace cppkv
