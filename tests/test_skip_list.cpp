#include "store/skip_list.h"

#include <algorithm>
#include <string>

#include <gtest/gtest.h>

using cppkv::SkipList;

TEST(SkipList, InsertAndFind) {
  SkipList<int, std::string> list;
  EXPECT_TRUE(list.insert(5, "five"));
  EXPECT_TRUE(list.insert(1, "one"));
  EXPECT_TRUE(list.insert(3, "three"));

  ASSERT_TRUE(list.find(5).has_value());
  EXPECT_EQ(*list.find(5), "five");
  ASSERT_TRUE(list.find(1).has_value());
  EXPECT_EQ(*list.find(1), "one");
  EXPECT_FALSE(list.find(42).has_value());
  EXPECT_EQ(list.size(), 3u);
}

TEST(SkipList, InsertDuplicateUpdatesValueNotSize) {
  SkipList<int, std::string> list;
  EXPECT_TRUE(list.insert(1, "one"));
  EXPECT_FALSE(list.insert(1, "uno"));

  EXPECT_EQ(list.size(), 1u);
  ASSERT_TRUE(list.find(1).has_value());
  EXPECT_EQ(*list.find(1), "uno");
}

TEST(SkipList, RangeReturnsSortedOrder) {
  SkipList<int, std::string> list;
  for (int k : {5, 1, 9, 3, 7, 2}) {
    list.insert(k, std::to_string(k));
  }
  auto all = list.range();
  std::vector<int> keys;
  for (auto& e : all) keys.push_back(e.key);
  EXPECT_TRUE(std::is_sorted(keys.begin(), keys.end()));
  EXPECT_EQ(keys, (std::vector<int>{1, 2, 3, 5, 7, 9}));
}

TEST(SkipList, RangeWithBoundsIsInclusive) {
  SkipList<int, std::string> list;
  for (int k = 0; k < 10; ++k) {
    list.insert(k, std::to_string(k));
  }
  int from = 3, to = 6;
  auto sub = list.range(&from, &to);
  std::vector<int> keys;
  for (auto& e : sub) keys.push_back(e.key);
  EXPECT_EQ(keys, (std::vector<int>{3, 4, 5, 6}));
}

TEST(SkipList, EraseRemovesKeyAndDecrementsSize) {
  SkipList<int, std::string> list;
  list.insert(1, "one");
  list.insert(2, "two");
  EXPECT_TRUE(list.erase(1));
  EXPECT_FALSE(list.find(1).has_value());
  EXPECT_EQ(list.size(), 1u);
  EXPECT_FALSE(list.erase(1));  // already gone
}

TEST(SkipList, EmptyListRangeIsEmpty) {
  SkipList<int, std::string> list;
  EXPECT_TRUE(list.range().empty());
  EXPECT_TRUE(list.empty());
}

TEST(SkipList, ManyInsertsMaintainOrderAndCount) {
  SkipList<int, int> list;
  std::vector<int> keys;
  for (int i = 0; i < 2000; ++i) {
    int k = (i * 2654435761u) % 100000;
    keys.push_back(k);
  }
  for (int k : keys) list.insert(k, k);

  std::vector<int> unique_sorted = keys;
  std::sort(unique_sorted.begin(), unique_sorted.end());
  unique_sorted.erase(std::unique(unique_sorted.begin(), unique_sorted.end()),
                       unique_sorted.end());

  EXPECT_EQ(list.size(), unique_sorted.size());
  auto all = list.range();
  std::vector<int> got;
  for (auto& e : all) got.push_back(e.key);
  EXPECT_EQ(got, unique_sorted);
}
