#pragma once

#include <chrono>
#include <string>
#include <unordered_map>
#include <vector>

#include "store/bloom_filter.h"
#include "store/skip_list.h"

namespace cppkv {

// Sorted-set member ordered by (score, member) — mirrors how real Redis
// backs ZSETs with a skip list.
struct ZSetMember {
  double score = 0.0;
  std::string member;

  bool operator<(const ZSetMember& other) const {
    if (score != other.score)
      return score < other.score;
    return member < other.member;
  }
};

// Command dispatcher and storage engine. Not thread-safe by design: it's
// meant to be driven exclusively from the single-threaded epoll event loop
// (Redis-style), so no internal locking is needed or used.
//
// Known simplification vs. real Redis: string keys (SET/GET/...) and sorted
// set keys (ZADD/ZRANGE/...) live in separate namespaces rather than a
// unified, type-checked keyspace — a key name can independently be both a
// string and a zset. This keeps the type system out of scope while still
// exercising every data structure.
class KVStore {
public:
  KVStore();

  // Parses `args[0]` as the command name (case-insensitive) and dispatches.
  // Returns the fully RESP-encoded reply, ready to write to a socket.
  std::string execute(const std::vector<std::string>& args);

  // Removes any keys whose TTL has passed. Intended to be called
  // periodically by the event loop's timer; also happens lazily on access.
  size_t sweep_expired();

  size_t key_count() const {
    return data_.size();
  }

  // True for commands that mutate the dataset (SET, DEL, EXPIRE, ZADD,
  // FLUSHALL). A primary propagates exactly these to its replicas, and a
  // replica rejects them from ordinary clients. Case-insensitive.
  static bool is_write_command(const std::string& name);

  // The whole dataset as a list of commands that rebuild it on an empty
  // store: FLUSHALL first, then one SET (with EX for keys that have a TTL)
  // per string key and one ZADD per sorted set. This is the "full sync" a
  // primary sends a replica when it attaches.
  std::vector<std::vector<std::string>> snapshot() const;

private:
  std::string cmd_ping(const std::vector<std::string>& args);
  std::string cmd_set(const std::vector<std::string>& args);
  std::string cmd_get(const std::vector<std::string>& args);
  std::string cmd_del(const std::vector<std::string>& args);
  std::string cmd_exists(const std::vector<std::string>& args);
  std::string cmd_expire(const std::vector<std::string>& args);
  std::string cmd_ttl(const std::vector<std::string>& args);
  std::string cmd_zadd(const std::vector<std::string>& args);
  std::string cmd_zrange(const std::vector<std::string>& args);
  std::string cmd_zscore(const std::vector<std::string>& args);
  std::string cmd_flushall(const std::vector<std::string>& args);

  bool is_expired(const std::string& key) const;
  void expire_now(const std::string& key);
  void drop_expiry(const std::string& key);

  std::unordered_map<std::string, std::string> data_;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> expirations_;
  BloomFilter<std::string> presence_filter_;

  struct ZSetData {
    SkipList<ZSetMember, char> ordered;
    std::unordered_map<std::string, double> scores;
  };
  std::unordered_map<std::string, ZSetData> zsets_;
};

}  // namespace cppkv
