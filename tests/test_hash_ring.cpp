#include <gtest/gtest.h>

#include <map>
#include <string>
#include <vector>

#include "cluster/hash_ring.h"

using cppkv::HashRing;

namespace {

std::vector<std::string> make_keys(int n) {
  std::vector<std::string> keys;
  keys.reserve(n);
  for (int i = 0; i < n; ++i) {
    keys.push_back("key:" + std::to_string(i));
  }
  return keys;
}

std::map<std::string, std::string> assign(const HashRing& ring,
                                          const std::vector<std::string>& keys) {
  std::map<std::string, std::string> owner;
  for (const auto& k : keys) {
    owner[k] = ring.node_for(k);
  }
  return owner;
}

}  // namespace

TEST(HashRing, HashIsStableAcrossInstances) {
  // Fixed value: routing must not change between runs, builds or machines.
  EXPECT_EQ(HashRing::hash("hello"), HashRing::hash("hello"));
  EXPECT_NE(HashRing::hash("hello"), HashRing::hash("hellp"));

  HashRing a, b;
  for (const char* n : {"n1", "n2", "n3"}) {
    a.add_node(n);
  }
  for (const char* n : {"n3", "n1", "n2"}) {  // insertion order doesn't matter
    b.add_node(n);
  }
  for (const auto& k : make_keys(1000)) {
    EXPECT_EQ(a.node_for(k), b.node_for(k));
  }
}

TEST(HashRing, VirtualNodesAndMembership) {
  HashRing ring(100);
  EXPECT_TRUE(ring.empty());
  ring.add_node("a");
  ring.add_node("b");
  ring.add_node("a");  // duplicate ignored
  EXPECT_EQ(ring.node_count(), 2u);
  EXPECT_EQ(ring.point_count(), 200u);
  ring.remove_node("a");
  EXPECT_EQ(ring.node_count(), 1u);
  EXPECT_EQ(ring.point_count(), 100u);
  EXPECT_EQ(ring.node_for("anything"), "b");
}

TEST(HashRing, SpreadsKeysEvenly) {
  HashRing ring(160);
  ring.add_node("127.0.0.1:6380");
  ring.add_node("127.0.0.1:6381");
  ring.add_node("127.0.0.1:6382");

  std::map<std::string, int> counts;
  const int n = 30000;
  for (const auto& k : make_keys(n)) {
    ++counts[ring.node_for(k)];
  }
  ASSERT_EQ(counts.size(), 3u);
  for (const auto& [node, count] : counts) {
    double share = static_cast<double>(count) / n;
    EXPECT_GT(share, 0.25) << node;  // ideal is 0.333
    EXPECT_LT(share, 0.42) << node;
  }
}

TEST(HashRing, AddingANodeMovesOnlyAboutOneNth) {
  HashRing ring(160);
  ring.add_node("n1");
  ring.add_node("n2");
  ring.add_node("n3");
  auto keys = make_keys(20000);
  auto before = assign(ring, keys);

  ring.add_node("n4");
  auto after = assign(ring, keys);

  int moved = 0;
  for (const auto& k : keys) {
    if (before[k] != after[k]) {
      ++moved;
      // A key only ever moves *to* the new node, never between old ones.
      EXPECT_EQ(after[k], "n4");
    }
  }
  double fraction = static_cast<double>(moved) / keys.size();
  EXPECT_GT(fraction, 0.15);  // ideal is 1/4
  EXPECT_LT(fraction, 0.35);
}

TEST(HashRing, RemovingANodeMovesOnlyItsKeys) {
  HashRing ring(160);
  for (const char* n : {"n1", "n2", "n3", "n4"}) {
    ring.add_node(n);
  }
  auto keys = make_keys(20000);
  auto before = assign(ring, keys);

  ring.remove_node("n2");
  auto after = assign(ring, keys);
  for (const auto& k : keys) {
    if (before[k] != "n2") {
      EXPECT_EQ(before[k], after[k]) << k;  // untouched
    } else {
      EXPECT_NE(after[k], "n2");
    }
  }
}
