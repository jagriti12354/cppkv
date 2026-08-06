#include "protocol/resp_parser.h"

#include <cctype>
#include <charconv>
#include <optional>

namespace cppkv::resp {

namespace {

// Finds "\r\n" starting at `from`; returns npos if not present yet.
size_t find_crlf(const std::string& buf, size_t from) {
  return buf.find("\r\n", from);
}

std::optional<int64_t> parse_int(std::string_view s) {
  int64_t value = 0;
  auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (ec != std::errc() || ptr != s.data() + s.size()) {
    return std::nullopt;
  }
  return value;
}

// Matches redis's PROTO_INLINE_MAX_SIZE guard: an inline "line" with no
// newline in sight after this many bytes is treated as malformed rather
// than buffered forever.
constexpr size_t kMaxInlineLength = size_t{64} * 1024;

std::vector<std::string> split_whitespace(std::string_view line) {
  std::vector<std::string> tokens;
  size_t i = 0;
  while (i < line.size()) {
    while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
    size_t start = i;
    while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) ++i;
    if (i > start)
      tokens.emplace_back(line.substr(start, i - start));
  }
  return tokens;
}

}  // namespace

void RespParser::feed(std::string_view data) {
  buffer_.append(data);
}

ParseResult RespParser::next_command() {
  for (;;) {
    if (buffer_.empty()) {
      return {ParseStatus::kNeedMoreData, {}};
    }
    if (buffer_[0] == '*') {
      return parse_multibulk();
    }
    ParseResult result = parse_inline();
    if (result.status == ParseStatus::kOk && result.args.empty()) {
      // Blank inline line (redis skips these silently); keep scanning.
      continue;
    }
    return result;
  }
}

ParseResult RespParser::parse_inline() {
  size_t newline = buffer_.find('\n');
  if (newline == std::string::npos) {
    if (buffer_.size() > kMaxInlineLength) {
      return {ParseStatus::kProtocolError, {}};
    }
    return {ParseStatus::kNeedMoreData, {}};
  }
  size_t line_len = newline;
  if (line_len > 0 && buffer_[line_len - 1] == '\r')
    --line_len;
  std::string line = buffer_.substr(0, line_len);
  buffer_.erase(0, newline + 1);
  return {ParseStatus::kOk, split_whitespace(line)};
}

ParseResult RespParser::parse_multibulk() {
  size_t line_end = find_crlf(buffer_, 0);
  if (line_end == std::string::npos) {
    return {ParseStatus::kNeedMoreData, {}};
  }

  auto argc_opt = parse_int(std::string_view(buffer_).substr(1, line_end - 1));
  if (!argc_opt || *argc_opt <= 0) {
    return {ParseStatus::kProtocolError, {}};
  }
  int64_t argc = *argc_opt;

  size_t pos = line_end + 2;
  std::vector<std::string> args;
  args.reserve(static_cast<size_t>(argc));

  for (int64_t i = 0; i < argc; ++i) {
    if (pos >= buffer_.size() || buffer_[pos] != '$') {
      if (pos >= buffer_.size())
        return {ParseStatus::kNeedMoreData, {}};
      return {ParseStatus::kProtocolError, {}};
    }
    size_t len_line_end = find_crlf(buffer_, pos);
    if (len_line_end == std::string::npos) {
      return {ParseStatus::kNeedMoreData, {}};
    }
    auto len_opt = parse_int(std::string_view(buffer_).substr(pos + 1, len_line_end - pos - 1));
    if (!len_opt || *len_opt < 0) {
      return {ParseStatus::kProtocolError, {}};
    }
    size_t len = static_cast<size_t>(*len_opt);
    size_t data_start = len_line_end + 2;
    size_t data_end = data_start + len;  // followed by trailing \r\n
    if (buffer_.size() < data_end + 2) {
      return {ParseStatus::kNeedMoreData, {}};
    }
    if (buffer_[data_end] != '\r' || buffer_[data_end + 1] != '\n') {
      return {ParseStatus::kProtocolError, {}};
    }
    args.emplace_back(buffer_.substr(data_start, len));
    pos = data_end + 2;
  }

  buffer_.erase(0, pos);
  return {ParseStatus::kOk, std::move(args)};
}

}  // namespace cppkv::resp
