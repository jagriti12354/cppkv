#include "store/kv_store.h"

#include <chrono>
#include <thread>

#include <gtest/gtest.h>

using cppkv::KVStore;

TEST(KVStore, Ping) {
  KVStore store;
  EXPECT_EQ(store.execute({"PING"}), "+PONG\r\n");
  EXPECT_EQ(store.execute({"ping"}), "+PONG\r\n");  // case-insensitive
  EXPECT_EQ(store.execute({"PING", "hello"}), "$5\r\nhello\r\n");
}

TEST(KVStore, SetGetDel) {
  KVStore store;
  EXPECT_EQ(store.execute({"GET", "missing"}), "$-1\r\n");

  EXPECT_EQ(store.execute({"SET", "foo", "bar"}), "+OK\r\n");
  EXPECT_EQ(store.execute({"GET", "foo"}), "$3\r\nbar\r\n");

  EXPECT_EQ(store.execute({"SET", "foo", "baz"}), "+OK\r\n");
  EXPECT_EQ(store.execute({"GET", "foo"}), "$3\r\nbaz\r\n");

  EXPECT_EQ(store.execute({"DEL", "foo", "missing"}), ":1\r\n");
  EXPECT_EQ(store.execute({"GET", "foo"}), "$-1\r\n");
}

TEST(KVStore, Exists) {
  KVStore store;
  store.execute({"SET", "a", "1"});
  store.execute({"SET", "b", "2"});
  EXPECT_EQ(store.execute({"EXISTS", "a", "b", "c"}), ":2\r\n");
}

TEST(KVStore, ExpireAndTtl) {
  KVStore store;
  EXPECT_EQ(store.execute({"TTL", "nope"}), ":-2\r\n");

  store.execute({"SET", "k", "v"});
  EXPECT_EQ(store.execute({"TTL", "k"}), ":-1\r\n");  // no expiry set

  EXPECT_EQ(store.execute({"EXPIRE", "k", "10"}), ":1\r\n");
  auto ttl_reply = store.execute({"TTL", "k"});
  ASSERT_TRUE(ttl_reply.size() > 3);
  int ttl = std::stoi(ttl_reply.substr(1));
  EXPECT_GE(ttl, 1);
  EXPECT_LE(ttl, 10);

  EXPECT_EQ(store.execute({"EXPIRE", "missing", "10"}), ":0\r\n");
}

TEST(KVStore, SetWithExOptionAndActualExpiry) {
  KVStore store;
  EXPECT_EQ(store.execute({"SET", "k", "v", "EX", "1"}), "+OK\r\n");
  EXPECT_EQ(store.execute({"GET", "k"}), "$1\r\nv\r\n");

  std::this_thread::sleep_for(std::chrono::milliseconds(1100));

  EXPECT_EQ(store.execute({"GET", "k"}), "$-1\r\n");
  EXPECT_EQ(store.execute({"TTL", "k"}), ":-2\r\n");
}

TEST(KVStore, SweepExpiredRemovesLapsedKeys) {
  KVStore store;
  store.execute({"SET", "k", "v", "EX", "1"});
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  EXPECT_EQ(store.sweep_expired(), 1u);
  EXPECT_EQ(store.key_count(), 0u);
}

TEST(KVStore, ZAddAndZScore) {
  KVStore store;
  EXPECT_EQ(store.execute({"ZADD", "z", "1", "a", "2", "b"}), ":2\r\n");
  EXPECT_EQ(store.execute({"ZSCORE", "z", "a"}), "$1\r\n1\r\n");
  EXPECT_EQ(store.execute({"ZSCORE", "z", "missing"}), "$-1\r\n");

  // Re-adding an existing member updates score without counting as new.
  EXPECT_EQ(store.execute({"ZADD", "z", "5", "a"}), ":0\r\n");
  EXPECT_EQ(store.execute({"ZSCORE", "z", "a"}), "$1\r\n5\r\n");
}

TEST(KVStore, ZRangeOrdersByScore) {
  KVStore store;
  store.execute({"ZADD", "z", "3", "c", "1", "a", "2", "b"});
  auto reply = store.execute({"ZRANGE", "z", "0", "-1"});
  EXPECT_EQ(reply,
            "*3\r\n$1\r\na\r\n$1\r\nb\r\n$1\r\nc\r\n");
}

TEST(KVStore, ZRangeWithScores) {
  KVStore store;
  store.execute({"ZADD", "z", "1", "a", "2", "b"});
  auto reply = store.execute({"ZRANGE", "z", "0", "-1", "WITHSCORES"});
  EXPECT_EQ(reply,
            "*4\r\n$1\r\na\r\n$1\r\n1\r\n$1\r\nb\r\n$1\r\n2\r\n");
}

TEST(KVStore, ZRangeOnMissingKeyIsEmptyArray) {
  KVStore store;
  EXPECT_EQ(store.execute({"ZRANGE", "nope", "0", "-1"}), "*0\r\n");
}

TEST(KVStore, UnknownCommandIsError) {
  KVStore store;
  auto reply = store.execute({"FROBNICATE", "x"});
  EXPECT_EQ(reply.substr(0, 1), "-");
}

TEST(KVStore, WrongArityIsError) {
  KVStore store;
  auto reply = store.execute({"SET", "onlyonearg"});
  EXPECT_EQ(reply.substr(0, 1), "-");
}
