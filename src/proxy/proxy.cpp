#include "proxy/proxy.h"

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
constexpr int kListenBacklog = 512;

void die(const char* what) {
  std::perror(what);
  std::exit(1);
}

std::string to_upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
  return s;
}

// Commands the proxy forwards. Every one of them carries its key in
// args[1]; DEL and EXISTS may carry several keys (args[1..]).
bool is_single_key_command(const std::string& cmd) {
  return cmd == "SET" || cmd == "GET" || cmd == "EXPIRE" || cmd == "TTL" || cmd == "ZADD" ||
         cmd == "ZRANGE" || cmd == "ZSCORE";
}
bool is_multi_key_command(const std::string& cmd) {
  return cmd == "DEL" || cmd == "EXISTS";
}

// Writes as much of out[offset..] as the socket takes. False on a hard error.
bool flush_buffer(int fd, std::string& out, size_t& offset) {
  while (offset < out.size()) {
    ssize_t n = write(fd, out.data() + offset, out.size() - offset);
    if (n > 0) {
      offset += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      return true;
    if (n < 0 && errno == EINTR)
      continue;
    return false;
  }
  out.clear();
  offset = 0;
  return true;
}

// Drains a socket. Calls sink(bytes) per chunk. False on EOF / hard error.
template <typename Sink>
bool read_all(int fd, Sink&& sink) {
  char buf[65536];
  for (;;) {
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n > 0) {
      sink(std::string_view(buf, static_cast<size_t>(n)));
      continue;
    }
    if (n == 0)
      return false;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
      return true;
    if (errno == EINTR)
      continue;
    return false;
  }
}

}  // namespace

Proxy::Proxy(int port, const std::vector<net::Endpoint>& shards, int vnodes_per_node)
    : ring_(vnodes_per_node) {
  for (const auto& ep : shards) {
    Shard shard;
    shard.endpoint = ep;
    shard.name = ep.to_string();
    if (shard_by_name_.count(shard.name) != 0) {
      continue;  // duplicate --shard
    }
    shard_by_name_[shard.name] = shards_.size();
    ring_.add_node(shard.name);
    shards_.push_back(std::move(shard));
  }

  listen_fd_ = net::make_listen_socket(port, kListenBacklog);
  epoll_fd_ = epoll_create1(0);
  if (epoll_fd_ < 0)
    die("epoll_create1");
  epoll_event ev{};
  ev.events = EPOLLIN;
  ev.data.fd = listen_fd_;
  if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, listen_fd_, &ev) < 0)
    die("epoll_ctl(listen_fd)");

  std::printf("cppkv_proxy listening on port %d, %zu shards, %d vnodes/shard\n", port,
              shards_.size(), vnodes_per_node);
  for (const auto& s : shards_) {
    std::printf("  shard %s\n", s.name.c_str());
  }
  std::fflush(stdout);
}

Proxy::~Proxy() {
  for (auto& [fd, id] : client_by_fd_)
    close(fd);
  for (auto& s : shards_)
    if (s.fd >= 0)
      close(s.fd);
  close(listen_fd_);
  close(epoll_fd_);
}

void Proxy::set_write_interest(int fd, bool& current, bool want) {
  if (current == want)
    return;
  epoll_event ev{};
  ev.events = EPOLLIN | (want ? static_cast<uint32_t>(EPOLLOUT) : 0u);
  ev.data.fd = fd;
  epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &ev);
  current = want;
}

void Proxy::accept_clients() {
  for (;;) {
    int fd = accept(listen_fd_, nullptr, nullptr);
    if (fd < 0) {
      if (errno == EINTR)
        continue;
      break;  // EAGAIN or a transient error
    }
    net::set_nonblocking(fd);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) < 0) {
      close(fd);
      continue;
    }
    uint64_t id = next_client_id_++;
    Client& c = clients_[id];
    c.fd = fd;
    client_by_fd_[fd] = id;
  }
}

bool Proxy::ensure_connected(Shard& shard) {
  if (shard.fd >= 0)
    return true;
  int fd = net::connect_to(shard.endpoint);
  if (fd < 0)
    return false;
  epoll_event ev{};
  ev.events = EPOLLIN;
  ev.data.fd = fd;
  if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) < 0) {
    close(fd);
    return false;
  }
  shard.fd = fd;
  shard.write_interest = false;
  shard.replies = resp::RespReplyParser();
  shard_by_fd_[fd] = shard_by_name_[shard.name];
  return true;
}

void Proxy::fail_shard(size_t shard_index, const std::string& reason) {
  Shard& shard = shards_[shard_index];
  std::fprintf(stderr, "proxy: shard %s: %s\n", shard.name.c_str(), reason.c_str());
  if (shard.fd >= 0) {
    epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, shard.fd, nullptr);
    close(shard.fd);
    shard_by_fd_.erase(shard.fd);
    shard.fd = -1;
  }
  shard.out.clear();
  shard.out_offset = 0;
  shard.write_interest = false;
  dirty_shards_.erase(shard_index);
  // Requests already sent may or may not have been applied; the client
  // gets an error and must decide whether to retry.
  std::deque<Waiter> waiters;
  waiters.swap(shard.waiters);
  for (const Waiter& w : waiters) {
    deliver(w.client_id, w.seq, resp::error("ERR shard " + shard.name + " unavailable"));
  }
}

void Proxy::deliver(uint64_t client_id, uint64_t seq, std::string reply) {
  auto it = clients_.find(client_id);
  if (it == clients_.end())
    return;  // client left before its reply arrived
  Client& c = it->second;
  ReplySlot& slot = c.slots[seq - c.first_seq];
  slot.ready = true;
  slot.data = std::move(reply);
  // Release the in-order prefix of ready replies.
  bool released = false;
  while (!c.slots.empty() && c.slots.front().ready) {
    c.out += c.slots.front().data;
    c.slots.pop_front();
    ++c.first_seq;
    released = true;
  }
  if (released)
    dirty_clients_.insert(client_id);
}

void Proxy::route(uint64_t client_id, Client& client, const std::vector<std::string>& args) {
  uint64_t seq = client.first_seq + client.slots.size();
  client.slots.emplace_back();

  if (args.empty()) {
    deliver(client_id, seq, resp::error("ERR empty command"));
    return;
  }
  std::string cmd = to_upper(args[0]);

  // Answered by the proxy itself.
  if (cmd == "PING") {
    deliver(client_id, seq,
            args.size() == 2 ? resp::bulk_string(args[1]) : resp::simple_string("PONG"));
    return;
  }
  if (cmd == "SHARDOF") {  // debugging aid: which shard owns this key?
    if (args.size() != 2) {
      deliver(client_id, seq, resp::error("ERR wrong number of arguments for 'shardof' command"));
      return;
    }
    deliver(client_id, seq, resp::bulk_string(ring_.node_for(args[1])));
    return;
  }

  bool single = is_single_key_command(cmd);
  bool multi = is_multi_key_command(cmd);
  if (!single && !multi) {
    deliver(client_id, seq, resp::error("ERR command '" + args[0] + "' not supported by proxy"));
    return;
  }
  if (args.size() < 2) {
    deliver(client_id, seq,
            resp::error("ERR wrong number of arguments for '" + args[0] + "' command"));
    return;
  }

  const std::string& owner = ring_.node_for(args[1]);
  if (multi) {
    for (size_t i = 2; i < args.size(); ++i) {
      if (ring_.node_for(args[i]) != owner) {
        deliver(client_id, seq,
                resp::error("CROSSSLOT Keys in request don't hash to the same shard"));
        return;
      }
    }
  }

  size_t shard_index = shard_by_name_.at(owner);
  Shard& shard = shards_[shard_index];
  if (!ensure_connected(shard)) {
    deliver(client_id, seq, resp::error("ERR shard " + shard.name + " unavailable"));
    return;
  }
  shard.out += resp::command(args);
  shard.waiters.push_back(Waiter{client_id, seq});
  dirty_shards_.insert(shard_index);
}

void Proxy::on_client_readable(uint64_t client_id) {
  Client& c = clients_.at(client_id);
  bool open = read_all(c.fd, [&](std::string_view data) { c.parser.feed(data); });
  for (;;) {
    resp::ParseResult r = c.parser.next_command();
    if (r.status == resp::ParseStatus::kNeedMoreData)
      break;
    if (r.status == resp::ParseStatus::kProtocolError) {
      open = false;
      break;
    }
    route(client_id, c, r.args);
  }
  if (!open)
    close_client(client_id);
}

void Proxy::on_shard_readable(size_t shard_index) {
  Shard& shard = shards_[shard_index];
  bool open = read_all(shard.fd, [&](std::string_view data) { shard.replies.feed(data); });
  std::string reply;
  for (;;) {
    resp::ParseStatus st = shard.replies.next(reply);
    if (st == resp::ParseStatus::kNeedMoreData)
      break;
    if (st == resp::ParseStatus::kProtocolError) {
      fail_shard(shard_index, "malformed reply");
      return;
    }
    if (shard.waiters.empty()) {
      fail_shard(shard_index, "unexpected reply");
      return;
    }
    Waiter w = shard.waiters.front();
    shard.waiters.pop_front();
    deliver(w.client_id, w.seq, std::move(reply));
  }
  if (!open)
    fail_shard(shard_index, "connection closed");
}

void Proxy::close_client(uint64_t client_id) {
  auto it = clients_.find(client_id);
  if (it == clients_.end())
    return;
  int fd = it->second.fd;
  epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
  close(fd);
  client_by_fd_.erase(fd);
  clients_.erase(it);
  dirty_clients_.erase(client_id);
}

void Proxy::flush_dirty() {
  // Shards first: send this iteration's batch of forwarded commands.
  std::vector<size_t> shards(dirty_shards_.begin(), dirty_shards_.end());
  dirty_shards_.clear();
  for (size_t i : shards) {
    Shard& s = shards_[i];
    if (s.fd < 0)
      continue;
    if (!flush_buffer(s.fd, s.out, s.out_offset)) {
      fail_shard(i, "write failed");
      continue;
    }
    set_write_interest(s.fd, s.write_interest, s.out_offset < s.out.size());
  }
  std::vector<uint64_t> clients(dirty_clients_.begin(), dirty_clients_.end());
  dirty_clients_.clear();
  for (uint64_t id : clients) {
    auto it = clients_.find(id);
    if (it == clients_.end())
      continue;
    Client& c = it->second;
    if (!flush_buffer(c.fd, c.out, c.out_offset)) {
      close_client(id);
      continue;
    }
    set_write_interest(c.fd, c.write_interest, c.out_offset < c.out.size());
  }
}

void Proxy::run() {
  std::vector<epoll_event> events(kMaxEvents);
  for (;;) {
    int n = epoll_wait(epoll_fd_, events.data(), kMaxEvents, -1);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      die("epoll_wait");
    }
    for (int i = 0; i < n; ++i) {
      int fd = events[i].data.fd;
      uint32_t ev = events[i].events;
      if (fd == listen_fd_) {
        accept_clients();
        continue;
      }
      if (auto s = shard_by_fd_.find(fd); s != shard_by_fd_.end()) {
        size_t idx = s->second;
        if (ev & (EPOLLHUP | EPOLLERR)) {
          // Still read: the shard may have sent replies before hanging up.
          on_shard_readable(idx);
          if (shards_[idx].fd == fd)
            fail_shard(idx, "connection error");
          continue;
        }
        if (ev & EPOLLIN)
          on_shard_readable(idx);
        if ((ev & EPOLLOUT) && shards_[idx].fd == fd)
          dirty_shards_.insert(idx);
        continue;
      }
      if (auto c = client_by_fd_.find(fd); c != client_by_fd_.end()) {
        uint64_t id = c->second;
        if (ev & (EPOLLHUP | EPOLLERR)) {
          close_client(id);
          continue;
        }
        if (ev & EPOLLIN)
          on_client_readable(id);
        if ((ev & EPOLLOUT) && clients_.count(id) != 0)
          dirty_clients_.insert(id);
      }
    }
    flush_dirty();
  }
}

}  // namespace cppkv
