#include "cluster/hash_ring.h"

#include <stdexcept>

namespace cppkv {

uint64_t HashRing::hash(std::string_view data) {
  // FNV-1a 64-bit.
  uint64_t h = 0xcbf29ce484222325ULL;
  for (unsigned char c : data) {
    h ^= c;
    h *= 0x100000001b3ULL;
  }
  // FNV alone clusters similar short strings ("node#1", "node#2"); the
  // MurmurHash3 finalizer spreads them across the whole ring.
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53ULL;
  h ^= h >> 33;
  return h;
}

void HashRing::add_node(const std::string& name) {
  if (!nodes_.insert(name).second) {
    return;  // already present
  }
  for (int i = 0; i < vnodes_; ++i) {
    // On the (astronomically rare) collision the earlier node keeps the
    // point; the newcomer simply has one fewer vnode.
    ring_.emplace(hash(name + "#" + std::to_string(i)), name);
  }
}

void HashRing::remove_node(const std::string& name) {
  if (nodes_.erase(name) == 0) {
    return;
  }
  for (auto it = ring_.begin(); it != ring_.end();) {
    if (it->second == name) {
      it = ring_.erase(it);
    } else {
      ++it;
    }
  }
}

const std::string& HashRing::node_for(std::string_view key) const {
  if (ring_.empty()) {
    throw std::logic_error("HashRing::node_for on empty ring");
  }
  auto it = ring_.lower_bound(hash(key));
  if (it == ring_.end()) {
    it = ring_.begin();  // wrap around the ring
  }
  return it->second;
}

}  // namespace cppkv
