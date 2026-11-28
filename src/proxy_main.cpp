#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

#include "proxy/proxy.h"
#include "server/net_util.h"

namespace {

void usage() {
  std::cerr << "usage: cppkv_proxy [--port N] [--vnodes N] --shard HOST:PORT [--shard ...]\n";
}

bool parse_positive(const char* text, int max, int& out) {
  char* end = nullptr;
  long v = std::strtol(text, &end, 10);
  if (end == text || *end != '\0' || v <= 0 || v > max)
    return false;
  out = static_cast<int>(v);
  return true;
}

}  // namespace

int main(int argc, char** argv) {  // NOLINT(bugprone-exception-escape)
  try {
    int port = 7000;
    int vnodes = 160;
    std::vector<cppkv::net::Endpoint> shards;
    for (int i = 1; i < argc; ++i) {
      bool has_value = i + 1 < argc;
      if (std::strcmp(argv[i], "--port") == 0 && has_value) {
        if (!parse_positive(argv[++i], 65535, port)) {
          std::cerr << "invalid port\n";
          return 1;
        }
      } else if (std::strcmp(argv[i], "--vnodes") == 0 && has_value) {
        if (!parse_positive(argv[++i], 100000, vnodes)) {
          std::cerr << "invalid --vnodes\n";
          return 1;
        }
      } else if (std::strcmp(argv[i], "--shard") == 0 && has_value) {
        auto ep = cppkv::net::parse_endpoint(argv[++i]);
        if (!ep) {
          std::cerr << "invalid --shard address (want HOST:PORT)\n";
          return 1;
        }
        shards.push_back(*ep);
      } else {
        usage();
        return 1;
      }
    }
    if (shards.empty()) {
      usage();
      return 1;
    }
    cppkv::Proxy proxy(port, shards, vnodes);
    proxy.run();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "fatal: " << e.what() << '\n';
    return 1;
  } catch (...) {
    std::cerr << "fatal: unknown exception\n";
    return 1;
  }
}
