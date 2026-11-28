#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace cppkv::net {

// A "host:port" address, used for --replicaof and the proxy's --shard list.
struct Endpoint {
  std::string host;
  int port = 0;

  std::string to_string() const {
    return host + ":" + std::to_string(port);
  }
};

// Parses "host:port". Returns nullopt on a malformed address or bad port.
std::optional<Endpoint> parse_endpoint(std::string_view text);

void set_nonblocking(int fd);

// Socket bound to 0.0.0.0:port, listening, non-blocking. Exits on failure.
int make_listen_socket(int port, int backlog);

// Opens a TCP connection to `ep`, then switches it to non-blocking with
// TCP_NODELAY. The connect itself is blocking (fine for the loopback/LAN
// links this is used for). Returns -1 on failure.
int connect_to(const Endpoint& ep);

}  // namespace cppkv::net
