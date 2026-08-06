#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cppkv::resp {

// Serializes RESP replies. Each function returns the full wire-format bytes
// for that reply type; array() takes already-encoded elements (e.g. the
// output of bulk_string()) and wraps them in a RESP array header.
std::string simple_string(std::string_view s);
std::string error(std::string_view s);
std::string integer(int64_t value);
std::string bulk_string(std::string_view s);
std::string nil_bulk();
std::string array(const std::vector<std::string>& encoded_elements);
std::string nil_array();

}  // namespace cppkv::resp
