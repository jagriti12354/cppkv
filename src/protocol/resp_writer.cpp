#include "protocol/resp_writer.h"

namespace cppkv::resp {

std::string simple_string(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 3);
  out.push_back('+');
  out.append(s);
  out.append("\r\n");
  return out;
}

std::string error(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 3);
  out.push_back('-');
  out.append(s);
  out.append("\r\n");
  return out;
}

std::string integer(int64_t value) {
  return ":" + std::to_string(value) + "\r\n";
}

std::string bulk_string(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 16);
  out.push_back('$');
  out.append(std::to_string(s.size()));
  out.append("\r\n");
  out.append(s);
  out.append("\r\n");
  return out;
}

std::string nil_bulk() {
  return "$-1\r\n";
}

std::string array(const std::vector<std::string>& encoded_elements) {
  std::string out;
  out.push_back('*');
  out.append(std::to_string(encoded_elements.size()));
  out.append("\r\n");
  for (const auto& elem : encoded_elements) {
    out.append(elem);
  }
  return out;
}

std::string nil_array() {
  return "*-1\r\n";
}

std::string command(const std::vector<std::string>& args) {
  std::string out;
  out.push_back('*');
  out.append(std::to_string(args.size()));
  out.append("\r\n");
  for (const auto& arg : args) {
    out.push_back('$');
    out.append(std::to_string(arg.size()));
    out.append("\r\n");
    out.append(arg);
    out.append("\r\n");
  }
  return out;
}

}  // namespace cppkv::resp
