#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace cppkv {

// Consistent-hash ring with virtual nodes.
//
// Every physical node is placed on a 64-bit ring at `vnodes_per_node`
// pseudo-random points (hash of "name#i"). A key belongs to the first node
// point at or clockwise after hash(key). Because each node owns many small
// arcs, load is roughly even, and adding/removing one node only moves the
// keys on the arcs that node gains/loses (~1/N of keys), unlike
// `hash(key) % N`, where changing N moves almost every key.
//
// The hash is FNV-1a followed by a 64-bit avalanche mix: stable across
// processes and machines (unlike std::hash), so every proxy instance routes
// a key to the same shard.
class HashRing {
public:
  explicit HashRing(int vnodes_per_node = 160) : vnodes_(vnodes_per_node) {}

  void add_node(const std::string& name);
  void remove_node(const std::string& name);

  // Owner of `key`. Must not be called on an empty ring.
  const std::string& node_for(std::string_view key) const;

  bool empty() const {
    return nodes_.empty();
  }
  size_t node_count() const {
    return nodes_.size();
  }
  size_t point_count() const {
    return ring_.size();
  }

  static uint64_t hash(std::string_view data);

private:
  int vnodes_;
  std::map<uint64_t, std::string> ring_;  // ring position → node name
  std::set<std::string> nodes_;
};

}  // namespace cppkv
