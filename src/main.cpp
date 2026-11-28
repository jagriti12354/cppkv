#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>

#include "server/event_loop.h"
#include "store/kv_store.h"

namespace {

void usage() {
  std::cerr << "usage: cppkv_server [--port N] [--replicaof HOST:PORT]\n";
}

std::optional<cppkv::ServerOptions> parse_args(int argc, char** argv) {
  cppkv::ServerOptions opts;  // port 6380: avoid clashing with a real Redis on 6379
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
      ++i;
      char* end = nullptr;
      long parsed = std::strtol(argv[i], &end, 10);
      if (end == argv[i] || *end != '\0' || parsed <= 0 || parsed > 65535) {
        std::cerr << "invalid port\n";
        return std::nullopt;
      }
      opts.port = static_cast<int>(parsed);
    } else if (std::strcmp(argv[i], "--replicaof") == 0 && i + 1 < argc) {
      ++i;
      opts.replica_of = cppkv::net::parse_endpoint(argv[i]);
      if (!opts.replica_of) {
        std::cerr << "invalid --replicaof address (want HOST:PORT)\n";
        return std::nullopt;
      }
    } else {
      usage();
      return std::nullopt;
    }
  }
  return opts;
}

}  // namespace

int main(int argc, char** argv) {  // NOLINT(bugprone-exception-escape)
  try {
    auto opts = parse_args(argc, argv);
    if (!opts) {
      return 1;
    }
    cppkv::KVStore store;
    cppkv::EventLoop loop(std::move(*opts), store);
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
