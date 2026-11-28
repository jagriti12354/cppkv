#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cluster/hash_ring.h"
#include "protocol/resp_parser.h"
#include "protocol/resp_reply_parser.h"
#include "server/net_util.h"

namespace cppkv {

// Routing proxy (twemproxy-style). Clients speak plain RESP to the proxy as
// if it were one server; the proxy hashes each command's key on a
// consistent-hash ring and forwards it to the shard (a cppkv primary) that
// owns it.
//
// Design:
//  * One single-threaded epoll loop, like the server.
//  * One shared, pipelined TCP connection per shard. Many clients' commands
//    are multiplexed onto it; replies come back in the order requests were
//    sent (TCP + a single-threaded shard guarantee that), so each shard
//    keeps a FIFO of "who is waiting for the next reply".
//  * Each client keeps a FIFO of reply slots in request order. A client can
//    pipeline commands that go to different shards, and those shards may
//    answer out of order; a reply is only released to the client once every
//    earlier slot is filled, so the client always sees in-order replies.
//  * Multi-key DEL/EXISTS are forwarded only if all keys live on the same
//    shard; otherwise -CROSSSLOT, the same rule Redis Cluster applies.
//  * A shard that is down gets connected lazily on the next request;
//    requests in flight to a shard that drops get an error reply.
class Proxy {
public:
  Proxy(int port, const std::vector<net::Endpoint>& shards, int vnodes_per_node);
  ~Proxy();

  Proxy(const Proxy&) = delete;
  Proxy& operator=(const Proxy&) = delete;

  void run();

private:
  struct ReplySlot {
    bool ready = false;
    std::string data;
  };
  struct Client {
    int fd = -1;
    resp::RespParser parser;
    std::deque<ReplySlot> slots;  // in request order
    uint64_t first_seq = 0;       // sequence number of slots.front()
    std::string out;
    size_t out_offset = 0;
    bool write_interest = false;
  };
  struct Waiter {
    uint64_t client_id;
    uint64_t seq;
  };
  struct Shard {
    net::Endpoint endpoint;
    std::string name;
    int fd = -1;
    std::string out;
    size_t out_offset = 0;
    resp::RespReplyParser replies;
    std::deque<Waiter> waiters;  // in the order requests were sent
    bool write_interest = false;
  };

  void accept_clients();
  void on_client_readable(uint64_t client_id);
  void on_shard_readable(size_t shard_index);
  void route(uint64_t client_id, Client& client, const std::vector<std::string>& args);
  void deliver(uint64_t client_id, uint64_t seq, std::string reply);
  bool ensure_connected(Shard& shard);
  void fail_shard(size_t shard_index, const std::string& reason);
  void close_client(uint64_t client_id);
  void flush_dirty();
  void set_write_interest(int fd, bool& current, bool want);

  int listen_fd_;
  int epoll_fd_;
  HashRing ring_;
  std::vector<Shard> shards_;
  std::unordered_map<std::string, size_t> shard_by_name_;
  std::unordered_map<int, size_t> shard_by_fd_;

  uint64_t next_client_id_ = 1;  // never reused, so stale waiters are harmless
  std::unordered_map<uint64_t, Client> clients_;
  std::unordered_map<int, uint64_t> client_by_fd_;

  std::unordered_set<uint64_t> dirty_clients_;
  std::unordered_set<size_t> dirty_shards_;
};

}  // namespace cppkv
