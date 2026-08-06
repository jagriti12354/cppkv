#include <gtest/gtest.h>

#include <string>

#include "store/bloom_filter.h"

using cppkv::BloomFilter;

TEST(BloomFilter, NoFalseNegatives) {
  BloomFilter<std::string> filter(1000, 0.01);
  std::vector<std::string> items;
  for (int i = 0; i < 1000; ++i) {
    items.push_back("key:" + std::to_string(i));
  }
  for (auto& item : items) filter.add(item);
  for (auto& item : items) {
    EXPECT_TRUE(filter.possibly_contains(item)) << item;
  }
}

TEST(BloomFilter, AbsentItemsAreUsuallyRejected) {
  BloomFilter<std::string> filter(1000, 0.01);
  for (int i = 0; i < 1000; ++i) {
    filter.add("present:" + std::to_string(i));
  }

  int false_positives = 0;
  int trials = 10000;
  for (int i = 0; i < trials; ++i) {
    if (filter.possibly_contains("absent:" + std::to_string(i))) {
      ++false_positives;
    }
  }
  double observed_rate = static_cast<double>(false_positives) / trials;
  // Configured for 1% target; allow generous slack since this is a
  // statistical property, not an exact guarantee.
  EXPECT_LT(observed_rate, 0.05);
}

TEST(BloomFilter, EmptyFilterRejectsEverything) {
  BloomFilter<std::string> filter(1000, 0.01);
  EXPECT_FALSE(filter.possibly_contains("anything"));
}

TEST(BloomFilter, SizingIsSane) {
  BloomFilter<std::string> filter(1000, 0.01);
  EXPECT_GT(filter.bit_count(), 0u);
  EXPECT_GE(filter.hash_count(), 1u);
}
