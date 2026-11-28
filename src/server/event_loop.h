#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "server/connection.h"
#include "server/net_util.h"
#include "store/kv_store.h"

namespace cppkv {

struct ServerOptions {
  int port = 6380;
  // When set, this server is a read-only replica of that primary.
  std::optional<net::Endpoint> replica_of;
};

// Single-threaded, level-triggered epoll reactor (Redis-style). Owns the
// listening socket and all connections; drives KVStore, which is only ever
// touched from this one thread, so it needs no locking.
//
// Replication (asynchronous, primary → replica, Redis-style):
//  * A replica connects to its primary and sends SYNC.
//  * The primary marks that connection as a replica, queues a snapshot of
//    the whole dataset as commands (full sync), and from then on appends
//    every successful write command to it (command propagation).
//  * The primary replies to clients without waiting for replicas, so a
//    write acknowledged just before a primary crash can be lost.
//  * The replica applies the stream, rejects writes from ordinary clients
//    with -READONLY, serves reads, and reconnects + resyncs if the link drops.
//
// Writes are buffered and flushed once per event-loop iteration (like
// Redis's beforeSleep), so a burst of commands becomes one write() per
// connection instead of one per command.
class EventLoop {
public:
  EventLoop(ServerOptions options, KVStore& store);
  ~EventLoop();

  EventLoop(const EventLoop&) = delete;
  EventLoop& operator=(const EventLoop&) = delete;

  // Blocks, servicing connections until the process is terminated.
  void run();

private:
  void accept_new_connections();
  void handle_event(int fd, uint32_t events);
  // Executes every complete command buffered on `conn`. Returns false if
  // the connection must be closed (protocol error).
  bool process_commands(Connection& conn);
  std::string dispatch(Connection& conn, const std::vector<std::string>& args);
  std::string cmd_role() const;
  void attach_replica(Connection& conn);
  void propagate(const std::vector<std::string>& args);

  void connect_to_primary();
  void on_tick();

  Connection& add_connection(int fd, ConnRole role);
  void mark_dirty(int fd);
  void flush_dirty();
  void update_write_interest(Connection& conn);
  void close_connection(int fd);

  ServerOptions options_;
  int listen_fd_;
  int epoll_fd_;
  KVStore& store_;
  std::unordered_map<int, Connection> connections_;
  std::unordered_set<int> replica_fds_;  // on a primary: attached replicas
  int primary_fd_ = -1;                  // on a replica: link to the primary
  std::unordered_set<int> dirty_;        // connections with output to flush
  std::chrono::steady_clock::time_point last_tick_;
};

}  // namespace cppkv
