#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cppkv::resp {

enum class ParseStatus : std::uint8_t {
  kOk,             // a full command was parsed
  kNeedMoreData,   // buffer doesn't yet contain a full command
  kProtocolError,  // malformed input; connection should be closed
};

struct ParseResult {
  ParseStatus status;
  std::vector<std::string> args;  // valid only when status == kOk
};

// Incremental parser for the RESP command formats real Redis clients send:
// the multi-bulk "array of bulk strings" format (`*<argc>\r\n$<len>\r\n...`)
// used by redis-cli and redis-benchmark for normal commands, and the plain
// newline-terminated "inline command" format (e.g. `PING\r\n`) kept for
// backward compatibility — redis-benchmark's PING_INLINE test specifically
// exercises this path, whitespace-split with no quoting support. Bytes
// arrive in arbitrary chunks from non-blocking socket reads, so the parser
// buffers internally and supports partial reads and pipelined commands:
// call feed() as data arrives, then call next_command() in a loop until it
// returns kNeedMoreData.
class RespParser {
public:
  void feed(std::string_view data);

  // Attempts to parse and consume one full command from the internal
  // buffer. Only consumes bytes from the buffer on kOk or kProtocolError;
  // on kNeedMoreData the buffer is left untouched so a subsequent feed()
  // can complete the command.
  ParseResult next_command();

  size_t buffered_bytes() const {
    return buffer_.size();
  }

private:
  ParseResult parse_multibulk();
  ParseResult parse_inline();

  std::string buffer_;
};

}  // namespace cppkv::resp
