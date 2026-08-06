#pragma once

#include <string>

#include "protocol/resp_parser.h"
#include "store/kv_store.h"

namespace cppkv {

// Per-client connection state: the incremental RESP parser for inbound
// bytes and a pending-write buffer for outbound bytes (a non-blocking
// socket write can be partial, so replies may need multiple send() calls).
class Connection {
public:
  explicit Connection(int fd) : fd_(fd) {}

  int fd() const {
    return fd_;
  }

  // Reads whatever is available on the socket, parses complete commands,
  // dispatches each to `store`, and queues the RESP-encoded replies for
  // writing. Returns false if the peer closed the connection or a
  // non-recoverable error occurred (caller should close and drop this
  // connection); a protocol error also returns false after queueing an
  // error reply, matching how a real Redis-style server drops misbehaving
  // clients.
  bool on_readable(KVStore& store);

  // Flushes as much of the pending write buffer as the socket accepts.
  // Returns false on a non-recoverable write error.
  bool on_writable();

  bool has_pending_write() const {
    return write_offset_ < write_buffer_.size();
  }

private:
  int fd_;
  resp::RespParser parser_;
  std::string write_buffer_;
  size_t write_offset_ = 0;
};

}  // namespace cppkv
