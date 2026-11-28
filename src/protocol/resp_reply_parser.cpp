#include "protocol/resp_reply_parser.h"

#include <charconv>
#include <cstdint>

namespace cppkv::resp {

namespace {

// Nesting this deep only comes from a broken or hostile peer.
constexpr int kMaxDepth = 32;
// Compact the consumed prefix once it is both large and most of the buffer.
constexpr size_t kCompactThreshold = size_t{64} * 1024;

std::optional<int64_t> parse_int(std::string_view s) {
  int64_t value = 0;
  auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (ec != std::errc() || ptr != s.data() + s.size()) {
    return std::nullopt;
  }
  return value;
}

}  // namespace

void RespReplyParser::feed(std::string_view data) {
  if (start_ > kCompactThreshold && start_ * 2 > buffer_.size()) {
    buffer_.erase(0, start_);
    start_ = 0;
  }
  buffer_.append(data);
}

ParseStatus RespReplyParser::next(std::string& out) {
  if (start_ >= buffer_.size()) {
    return ParseStatus::kNeedMoreData;
  }
  bool error = false;
  std::optional<size_t> end = frame(start_, 0, error);
  if (error) {
    return ParseStatus::kProtocolError;
  }
  if (!end) {
    return ParseStatus::kNeedMoreData;
  }
  out.assign(buffer_, start_, *end - start_);
  start_ = *end;
  if (start_ == buffer_.size()) {
    buffer_.clear();
    start_ = 0;
  }
  return ParseStatus::kOk;
}

std::optional<size_t> RespReplyParser::frame(size_t pos, int depth, bool& error) const {
  if (depth > kMaxDepth) {
    error = true;
    return std::nullopt;
  }
  if (pos >= buffer_.size()) {
    return std::nullopt;
  }
  size_t line_end = buffer_.find("\r\n", pos);
  if (line_end == std::string::npos) {
    return std::nullopt;
  }
  char type = buffer_[pos];
  std::string_view header = std::string_view(buffer_).substr(pos + 1, line_end - pos - 1);
  size_t after_header = line_end + 2;

  switch (type) {
    case '+':
    case '-':
      return after_header;
    case ':':
      if (!parse_int(header)) {
        error = true;
        return std::nullopt;
      }
      return after_header;
    case '$': {
      auto len = parse_int(header);
      if (!len || *len < -1) {
        error = true;
        return std::nullopt;
      }
      if (*len == -1) {
        return after_header;  // nil bulk
      }
      size_t data_end = after_header + static_cast<size_t>(*len);
      if (buffer_.size() < data_end + 2) {
        return std::nullopt;
      }
      if (buffer_[data_end] != '\r' || buffer_[data_end + 1] != '\n') {
        error = true;
        return std::nullopt;
      }
      return data_end + 2;
    }
    case '*': {
      auto count = parse_int(header);
      if (!count || *count < -1) {
        error = true;
        return std::nullopt;
      }
      size_t cur = after_header;
      for (int64_t i = 0; i < *count; ++i) {  // count == -1 → nil array, loop skipped
        std::optional<size_t> elem_end = frame(cur, depth + 1, error);
        if (!elem_end) {
          return std::nullopt;
        }
        cur = *elem_end;
      }
      return cur;
    }
    default:
      error = true;
      return std::nullopt;
  }
}

}  // namespace cppkv::resp
