#include <gtest/gtest.h>

#include <string>

#include "protocol/resp_reply_parser.h"
#include "protocol/resp_writer.h"

using cppkv::resp::ParseStatus;
using cppkv::resp::RespReplyParser;

namespace {

// Feeds `wire` and expects exactly one reply equal to the whole input.
void expect_single_reply(const std::string& wire) {
  RespReplyParser p;
  p.feed(wire);
  std::string out;
  ASSERT_EQ(p.next(out), ParseStatus::kOk) << wire;
  EXPECT_EQ(out, wire);
  EXPECT_EQ(p.next(out), ParseStatus::kNeedMoreData);
  EXPECT_EQ(p.buffered_bytes(), 0u);
}

}  // namespace

TEST(RespReplyParser, AllTypes) {
  expect_single_reply("+OK\r\n");
  expect_single_reply("-ERR boom\r\n");
  expect_single_reply(":42\r\n");
  expect_single_reply("$3\r\nbar\r\n");
  expect_single_reply("$0\r\n\r\n");
  expect_single_reply("$-1\r\n");
  expect_single_reply("*-1\r\n");
  expect_single_reply("*0\r\n");
  expect_single_reply("*2\r\n$1\r\na\r\n:1\r\n");
  expect_single_reply("*2\r\n*1\r\n+x\r\n$-1\r\n");  // nested
}

TEST(RespReplyParser, BinarySafeBulk) {
  // Payload contains CRLF; framing must go by length, not delimiter.
  expect_single_reply("$4\r\n\r\n\r\n\r\n");
}

TEST(RespReplyParser, PartialFeedsByteByByte) {
  std::string wire = "*3\r\n$3\r\nfoo\r\n:7\r\n+OK\r\n";
  RespReplyParser p;
  std::string out;
  for (size_t i = 0; i + 1 < wire.size(); ++i) {
    p.feed(wire.substr(i, 1));
    ASSERT_EQ(p.next(out), ParseStatus::kNeedMoreData) << "at byte " << i;
  }
  p.feed(wire.substr(wire.size() - 1));
  ASSERT_EQ(p.next(out), ParseStatus::kOk);
  EXPECT_EQ(out, wire);
}

TEST(RespReplyParser, PipelinedReplies) {
  RespReplyParser p;
  p.feed("+OK\r\n$3\r\nbar\r\n:1\r\n$-1\r\n");
  std::string out;
  ASSERT_EQ(p.next(out), ParseStatus::kOk);
  EXPECT_EQ(out, "+OK\r\n");
  ASSERT_EQ(p.next(out), ParseStatus::kOk);
  EXPECT_EQ(out, "$3\r\nbar\r\n");
  ASSERT_EQ(p.next(out), ParseStatus::kOk);
  EXPECT_EQ(out, ":1\r\n");
  ASSERT_EQ(p.next(out), ParseStatus::kOk);
  EXPECT_EQ(out, "$-1\r\n");
  EXPECT_EQ(p.next(out), ParseStatus::kNeedMoreData);
}

TEST(RespReplyParser, ManyRepliesCompactBuffer) {
  RespReplyParser p;
  std::string out;
  for (int i = 0; i < 50000; ++i) {
    p.feed("$5\r\nhello\r\n:1");  // second reply split across feeds
    ASSERT_EQ(p.next(out), ParseStatus::kOk);
    p.feed("\r\n");
    ASSERT_EQ(p.next(out), ParseStatus::kOk);
    EXPECT_EQ(out, ":1\r\n");
  }
  EXPECT_EQ(p.buffered_bytes(), 0u);
}

TEST(RespReplyParser, MalformedInput) {
  for (const char* bad : {"?oops\r\n", ":12x\r\n", "$-5\r\n", "$3\r\nabcde\r\n", "*x\r\n"}) {
    RespReplyParser p;
    p.feed(bad);
    std::string out;
    EXPECT_EQ(p.next(out), ParseStatus::kProtocolError) << bad;
  }
}

TEST(RespWriter, CommandEncoding) {
  EXPECT_EQ(cppkv::resp::command({"SET", "k", "v"}), "*3\r\n$3\r\nSET\r\n$1\r\nk\r\n$1\r\nv\r\n");
  EXPECT_EQ(cppkv::resp::command({"SET", "", "a b"}), "*3\r\n$3\r\nSET\r\n$0\r\n\r\n$3\r\na b\r\n");
}
