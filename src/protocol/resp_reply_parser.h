#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "protocol/resp_parser.h"

namespace cppkv::resp {

// Frames RESP2 *replies* coming back from a shard (the proxy's side of the
// conversation). It doesn't decode values; it only finds where one complete
// reply ends so the proxy can hand those exact bytes back to the client.
// Handles all five RESP2 types, including nil bulk/array and nested arrays.
//
// Uses a read offset instead of erasing from the front of the buffer after
// every reply, so a burst of pipelined replies costs O(total bytes) rather
// than O(n^2) memmoves; the consumed prefix is compacted away occasionally.
class RespReplyParser {
public:
  void feed(std::string_view data);

  // kOk: `out` holds one complete reply (raw bytes) and it was consumed.
  // kNeedMoreData: nothing consumed. kProtocolError: malformed reply.
  ParseStatus next(std::string& out);

  size_t buffered_bytes() const {
    return buffer_.size() - start_;
  }

private:
  // Returns the index one past the end of the reply starting at `pos`,
  // nullopt if incomplete. Sets `error` on malformed input.
  std::optional<size_t> frame(size_t pos, int depth, bool& error) const;

  std::string buffer_;
  size_t start_ = 0;
};

}  // namespace cppkv::resp
