#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "protocol/resp_parser.h"

namespace cppkv {

// What the peer on the other end of a connection is.
enum class ConnRole : std::uint8_t {
  kClient,       // ordinary client (redis-cli, redis-benchmark, the proxy)
  kReplica,      // (on a primary) a replica that sent SYNC; we stream writes to it
  kPrimaryLink,  // (on a replica) our link to the primary; we apply what it sends
};

// Per-connection socket state: the incremental RESP parser for inbound
// bytes and a pending-write buffer for outbound bytes (a non-blocking
// socket write can be partial, so replies may need multiple write() calls).
// Command execution lives in EventLoop, which knows about roles and
// replication; this class only moves bytes.
class Connection {
public:
  explicit Connection(int fd, ConnRole role = ConnRole::kClient) : fd_(fd), role_(role) {}

  int fd() const {
    return fd_;
  }
  ConnRole role() const {
    return role_;
  }
  void set_role(ConnRole role) {
    role_ = role;
  }

  // Drains the socket into the parser. Returns false if the peer closed the
  // connection or a non-recoverable read error occurred.
  bool read_available();

  resp::ParseResult next_command() {
    return parser_.next_command();
  }

  void queue(std::string_view bytes) {
    write_buffer_.append(bytes);
  }

  // Writes as much of the pending buffer as the socket accepts. Returns
  // false on a non-recoverable write error.
  bool flush();

  bool has_pending_write() const {
    return write_offset_ < write_buffer_.size();
  }
  size_t pending_write_bytes() const {
    return write_buffer_.size() - write_offset_;
  }

  // Whether EPOLLOUT is currently registered for this fd (tracked so the
  // event loop only calls epoll_ctl when the interest actually changes).
  bool write_interest() const {
    return write_interest_;
  }
  void set_write_interest(bool on) {
    write_interest_ = on;
  }

private:
  int fd_;
  ConnRole role_;
  resp::RespParser parser_;
  std::string write_buffer_;
  size_t write_offset_ = 0;
  bool write_interest_ = false;
};

}  // namespace cppkv
