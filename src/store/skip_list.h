#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <random>
#include <vector>

namespace cppkv {

// Header-only, templated skip list. Ordered by Compare over Key, with an
// associated Value per key. Provides O(log n) expected insert/find/erase and
// O(log n + k) forward range iteration, which is what backs the ZADD/ZRANGE
// family in KVStore.
template <typename Key, typename Value, typename Compare = std::less<Key>>
class SkipList {
 public:
  struct Entry {
    Key key;
    Value value;
  };

  explicit SkipList(int max_level = 16, double probability = 0.5)
      : max_level_(max_level),
        probability_(probability),
        level_(1),
        head_(new Node(max_level, Key{}, Value{})),
        rng_(std::random_device{}()) {}

  ~SkipList() {
    Node* node = head_->forward[0];
    while (node != nullptr) {
      Node* next = node->forward[0];
      delete node;
      node = next;
    }
    delete head_;
  }

  SkipList(const SkipList&) = delete;
  SkipList& operator=(const SkipList&) = delete;

  size_t size() const { return size_; }
  bool empty() const { return size_ == 0; }

  // Inserts or updates the value for `key`. Returns true if a new key was
  // inserted, false if an existing key's value was updated.
  bool insert(const Key& key, const Value& value) {
    std::vector<Node*> update(max_level_, head_);
    Node* cur = head_;
    for (int i = level_ - 1; i >= 0; --i) {
      while (cur->forward[i] != nullptr && less_(cur->forward[i]->key, key)) {
        cur = cur->forward[i];
      }
      update[i] = cur;
    }
    cur = cur->forward[0];

    if (cur != nullptr && equal(cur->key, key)) {
      cur->value = value;
      return false;
    }

    int new_level = random_level();
    if (new_level > level_) {
      for (int i = level_; i < new_level; ++i) {
        update[i] = head_;
      }
      level_ = new_level;
    }

    Node* node = new Node(new_level, key, value);
    for (int i = 0; i < new_level; ++i) {
      node->forward[i] = update[i]->forward[i];
      update[i]->forward[i] = node;
    }
    ++size_;
    return true;
  }

  std::optional<Value> find(const Key& key) const {
    Node* cur = head_;
    for (int i = level_ - 1; i >= 0; --i) {
      while (cur->forward[i] != nullptr && less_(cur->forward[i]->key, key)) {
        cur = cur->forward[i];
      }
    }
    cur = cur->forward[0];
    if (cur != nullptr && equal(cur->key, key)) {
      return cur->value;
    }
    return std::nullopt;
  }

  bool contains(const Key& key) const { return find(key).has_value(); }

  bool erase(const Key& key) {
    std::vector<Node*> update(max_level_, head_);
    Node* cur = head_;
    for (int i = level_ - 1; i >= 0; --i) {
      while (cur->forward[i] != nullptr && less_(cur->forward[i]->key, key)) {
        cur = cur->forward[i];
      }
      update[i] = cur;
    }
    cur = cur->forward[0];
    if (cur == nullptr || !equal(cur->key, key)) {
      return false;
    }
    for (int i = 0; i < level_; ++i) {
      if (update[i]->forward[i] != cur) break;
      update[i]->forward[i] = cur->forward[i];
    }
    delete cur;
    --size_;
    while (level_ > 1 && head_->forward[level_ - 1] == nullptr) {
      --level_;
    }
    return true;
  }

  // Returns entries in [from, to] (inclusive, ordered by Compare), or the
  // whole list in order if from/to are not provided.
  std::vector<Entry> range(const Key* from = nullptr,
                            const Key* to = nullptr) const {
    std::vector<Entry> result;
    Node* cur = head_;
    if (from != nullptr) {
      for (int i = level_ - 1; i >= 0; --i) {
        while (cur->forward[i] != nullptr && less_(cur->forward[i]->key, *from)) {
          cur = cur->forward[i];
        }
      }
      cur = cur->forward[0];
    } else {
      cur = head_->forward[0];
    }
    while (cur != nullptr && (to == nullptr || !less_(*to, cur->key))) {
      result.push_back(Entry{cur->key, cur->value});
      cur = cur->forward[0];
    }
    return result;
  }

 private:
  struct Node {
    Key key;
    Value value;
    std::vector<Node*> forward;
    Node(int level, Key k, Value v)
        : key(std::move(k)), value(std::move(v)), forward(level, nullptr) {}
  };

  bool equal(const Key& a, const Key& b) const {
    return !less_(a, b) && !less_(b, a);
  }

  int random_level() {
    int level = 1;
    std::uniform_real_distribution<double> dist(0.0, 1.0);
    while (level < max_level_ && dist(rng_) < probability_) {
      ++level;
    }
    return level;
  }

  int max_level_;
  double probability_;
  int level_;
  Node* head_;
  size_t size_ = 0;
  Compare less_;
  std::mt19937 rng_;
};

}  // namespace cppkv
