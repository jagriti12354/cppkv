#include <cstdlib>
#include <cstring>
#include <iostream>

#include "server/event_loop.h"
#include "store/kv_store.h"

namespace {

int parse_port(int argc, char** argv) {
  int port = 6380;  // avoid clashing with a real Redis on 6379
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
      ++i;
      char* end = nullptr;
      long parsed = std::strtol(argv[i], &end, 10);
      if (end == argv[i] || *end != '\0') {
        return -1;
      }
      port = static_cast<int>(parsed);
    }
  }
  return port;
}

}  // namespace

int main(int argc, char** argv) {  // NOLINT(bugprone-exception-escape)
  try {
    int port = parse_port(argc, argv);
    if (port <= 0 || port > 65535) {
      std::cerr << "invalid port\n";
      return 1;
    }

    cppkv::KVStore store;
    cppkv::EventLoop loop(port, store);
    loop.run();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "fatal: " << e.what() << '\n';
    return 1;
  } catch (...) {
    std::cerr << "fatal: unknown exception\n";
    return 1;
  }
}
