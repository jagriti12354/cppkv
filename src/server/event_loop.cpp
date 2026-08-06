#include "server/event_loop.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace cppkv {

namespace {

constexpr int kMaxEvents = 256;
constexpr int kExpirySweepIntervalMs = 1000;
constexpr int kListenBacklog = 512;

void die(const char* what) {
  std::perror(what);
  std::exit(1);
}

void set_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    die("fcntl");
  }
}

int make_listen_socket(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) die("socket");

  int opt = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
    die("setsockopt(SO_REUSEADDR)");
  }

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons(static_cast<uint16_t>(port));

  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
    die("bind");
  }
  if (listen(fd, kListenBacklog) < 0) {
    die("listen");
  }
  set_nonblocking(fd);
  return fd;
}

}  // namespace

EventLoop::EventLoop(int port, KVStore& store) : store_(store) {
  listen_fd_ = make_listen_socket(port);

  epoll_fd_ = epoll_create1(0);
  if (epoll_fd_ < 0) die("epoll_create1");

  epoll_event ev{};
  ev.events = EPOLLIN;
  ev.data.fd = listen_fd_;
  if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, listen_fd_, &ev) < 0) {
    die("epoll_ctl(listen_fd)");
  }

  std::printf("cppkv listening on port %d\n", port);
}

EventLoop::~EventLoop() {
  for (auto& [fd, conn] : connections_) {
    close(fd);
  }
  close(listen_fd_);
  close(epoll_fd_);
}

void EventLoop::accept_new_connections() {
  for (;;) {
    sockaddr_in client_addr{};
    socklen_t addr_len = sizeof(client_addr);
    int client_fd = accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_addr),
                            &addr_len);
    if (client_fd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      if (errno == EINTR) continue;
      break;  // transient accept error; try again on the next epoll_wait
    }
    set_nonblocking(client_fd);
    int one = 1;
    setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = client_fd;
    if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, client_fd, &ev) < 0) {
      close(client_fd);
      continue;
    }
    connections_.emplace(client_fd, Connection(client_fd));
  }
}

void EventLoop::set_write_interest(int fd, bool want_write) {
  epoll_event ev{};
  ev.events = EPOLLIN | (want_write ? static_cast<uint32_t>(EPOLLOUT) : 0u);
  ev.data.fd = fd;
  epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &ev);
}

void EventLoop::close_connection(int fd) {
  epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
  close(fd);
  connections_.erase(fd);
}

void EventLoop::handle_client_event(int fd, uint32_t events) {
  auto it = connections_.find(fd);
  if (it == connections_.end()) return;
  Connection& conn = it->second;

  if (events & (EPOLLHUP | EPOLLERR)) {
    close_connection(fd);
    return;
  }

  bool ok = true;
  if (events & EPOLLIN) {
    ok = conn.on_readable(store_);
  }
  if (ok && (events & EPOLLOUT)) {
    ok = conn.on_writable();
  }
  if (ok && conn.has_pending_write()) {
    // Try an immediate opportunistic flush before relying on EPOLLOUT.
    ok = conn.on_writable();
  }
  if (!ok) {
    close_connection(fd);
    return;
  }
  set_write_interest(fd, conn.has_pending_write());
}

void EventLoop::run() {
  std::vector<epoll_event> events(kMaxEvents);

  for (;;) {
    int n = epoll_wait(epoll_fd_, events.data(), kMaxEvents,
                        kExpirySweepIntervalMs);
    if (n < 0) {
      if (errno == EINTR) continue;
      die("epoll_wait");
    }
    if (n == 0) {
      store_.sweep_expired();
      continue;
    }
    for (int i = 0; i < n; ++i) {
      int fd = events[i].data.fd;
      if (fd == listen_fd_) {
        accept_new_connections();
      } else {
        handle_client_event(fd, events[i].events);
      }
    }
  }
}

}  // namespace cppkv
