#include "server/connection.h"

#include <unistd.h>

#include <cerrno>

namespace cppkv {

bool Connection::read_available() {
  char buf[65536];
  for (;;) {
    ssize_t n = read(fd_, buf, sizeof(buf));
    if (n > 0) {
      parser_.feed(std::string_view(buf, static_cast<size_t>(n)));
      continue;
    }
    if (n == 0) {
      return false;  // peer closed
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return true;  // drained all available data
    }
    if (errno == EINTR) {
      continue;
    }
    return false;  // unrecoverable read error
  }
}

bool Connection::flush() {
  while (write_offset_ < write_buffer_.size()) {
    ssize_t n =
        write(fd_, write_buffer_.data() + write_offset_, write_buffer_.size() - write_offset_);
    if (n > 0) {
      write_offset_ += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return true;  // socket buffer full; wait for next EPOLLOUT
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return false;  // unrecoverable write error
  }
  // Fully flushed; reset so the buffer doesn't grow unboundedly.
  write_buffer_.clear();
  write_offset_ = 0;
  return true;
}

}  // namespace cppkv
