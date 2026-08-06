#pragma once

#include <unordered_map>

#include "server/connection.h"
#include "store/kv_store.h"

namespace cppkv {

// Single-threaded, level-triggered epoll reactor (Redis-style). Owns the
// listening socket and all client connections; drives KVStore, which is
// only ever touched from this one thread, so it needs no locking.
class EventLoop {
 public:
  EventLoop(int port, KVStore& store);
  ~EventLoop();

  EventLoop(const EventLoop&) = delete;
  EventLoop& operator=(const EventLoop&) = delete;

  // Blocks, servicing connections until the process is terminated.
  void run();

 private:
  void accept_new_connections();
  void handle_client_event(int fd, uint32_t events);
  void close_connection(int fd);
  void set_write_interest(int fd, bool want_write);

  int listen_fd_;
  int epoll_fd_;
  KVStore& store_;
  std::unordered_map<int, Connection> connections_;
};

}  // namespace cppkv
