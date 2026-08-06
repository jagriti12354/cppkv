#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace cppkv {

// Header-only, templated bloom filter used as a fast-negative-check layer in
// front of KVStore's hash map on GET/EXISTS: a "definitely not present"
// answer lets us skip the hash lookup entirely. Sized from the expected item
// count and target false-positive rate; uses Kirsch-Mitzenmacher double
// hashing (two independent-enough hashes combined) to simulate k hash
// functions from a single std::hash call.
template <typename T, typename Hash = std::hash<T>>
class BloomFilter {
public:
  BloomFilter(size_t expected_items, double false_positive_rate)
      : num_bits_(optimal_bits(expected_items, false_positive_rate)),
        num_hashes_(optimal_hash_count(num_bits_, expected_items)),
        bits_(num_bits_, false) {}

  void add(const T& item) {
    auto [h1, h2] = hash_pair(item);
    for (size_t i = 0; i < num_hashes_; ++i) {
      bits_[combine(h1, h2, i) % num_bits_] = true;
    }
  }

  // False positives are possible; false negatives are not. A `false` return
  // means the item is definitely absent.
  bool possibly_contains(const T& item) const {
    auto [h1, h2] = hash_pair(item);
    for (size_t i = 0; i < num_hashes_; ++i) {
      if (!bits_[combine(h1, h2, i) % num_bits_]) {
        return false;
      }
    }
    return true;
  }

  size_t bit_count() const {
    return num_bits_;
  }
  size_t hash_count() const {
    return num_hashes_;
  }

private:
  static size_t optimal_bits(size_t n, double p) {
    if (n == 0)
      n = 1;
    double m = -(static_cast<double>(n) * std::log(p)) / (std::log(2.0) * std::log(2.0));
    return std::max<size_t>(1, static_cast<size_t>(std::ceil(m)));
  }

  static size_t optimal_hash_count(size_t m, size_t n) {
    if (n == 0)
      n = 1;
    double k = (static_cast<double>(m) / static_cast<double>(n)) * std::log(2.0);
    return std::max<size_t>(1, static_cast<size_t>(std::round(k)));
  }

  static uint64_t mix64(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
  }

  std::pair<uint64_t, uint64_t> hash_pair(const T& item) const {
    uint64_t h1 = static_cast<uint64_t>(hash_(item));
    uint64_t h2 = mix64(h1);
    return {h1, h2};
  }

  static uint64_t combine(uint64_t h1, uint64_t h2, size_t i) {
    return h1 + i * h2;
  }

  size_t num_bits_;
  size_t num_hashes_;
  std::vector<bool> bits_;
  Hash hash_;
};

}  // namespace cppkv
