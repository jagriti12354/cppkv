#include "protocol/resp_parser.h"
#include "protocol/resp_writer.h"

#include <gtest/gtest.h>

using cppkv::resp::ParseStatus;
using cppkv::resp::RespParser;

TEST(RespParser, ParsesSingleCommand) {
  RespParser parser;
  parser.feed("*3\r\n$3\r\nSET\r\n$3\r\nfoo\r\n$3\r\nbar\r\n");
  auto result = parser.next_command();
  ASSERT_EQ(result.status, ParseStatus::kOk);
  EXPECT_EQ(result.args, (std::vector<std::string>{"SET", "foo", "bar"}));
}

TEST(RespParser, NeedsMoreDataOnPartialBuffer) {
  RespParser parser;
  parser.feed("*2\r\n$3\r\nGET\r\n$3\r\nfo");
  auto result = parser.next_command();
  EXPECT_EQ(result.status, ParseStatus::kNeedMoreData);

  parser.feed("o\r\n");
  result = parser.next_command();
  ASSERT_EQ(result.status, ParseStatus::kOk);
  EXPECT_EQ(result.args, (std::vector<std::string>{"GET", "foo"}));
}

TEST(RespParser, FeedByteByByteStillParses) {
  RespParser parser;
  std::string wire = "*1\r\n$4\r\nPING\r\n";
  for (char c : wire) {
    parser.feed(std::string_view(&c, 1));
  }
  auto result = parser.next_command();
  ASSERT_EQ(result.status, ParseStatus::kOk);
  EXPECT_EQ(result.args, (std::vector<std::string>{"PING"}));
}

TEST(RespParser, HandlesPipelinedCommands) {
  RespParser parser;
  parser.feed(
      "*1\r\n$4\r\nPING\r\n"
      "*3\r\n$3\r\nSET\r\n$1\r\na\r\n$1\r\nb\r\n");

  auto first = parser.next_command();
  ASSERT_EQ(first.status, ParseStatus::kOk);
  EXPECT_EQ(first.args, (std::vector<std::string>{"PING"}));

  auto second = parser.next_command();
  ASSERT_EQ(second.status, ParseStatus::kOk);
  EXPECT_EQ(second.args, (std::vector<std::string>{"SET", "a", "b"}));

  auto third = parser.next_command();
  EXPECT_EQ(third.status, ParseStatus::kNeedMoreData);
}

TEST(RespParser, ParsesInlineCommand) {
  // Plain-text inline commands (no RESP array framing) are kept for
  // backward compatibility, same as real Redis — redis-benchmark's
  // PING_INLINE test specifically exercises this path.
  RespParser parser;
  parser.feed("PING\r\n");
  auto result = parser.next_command();
  ASSERT_EQ(result.status, ParseStatus::kOk);
  EXPECT_EQ(result.args, (std::vector<std::string>{"PING"}));
}

TEST(RespParser, ParsesInlineCommandWithArgsAndBareLf) {
  RespParser parser;
  parser.feed("SET foo bar\n");  // bare \n terminator, no \r
  auto result = parser.next_command();
  ASSERT_EQ(result.status, ParseStatus::kOk);
  EXPECT_EQ(result.args, (std::vector<std::string>{"SET", "foo", "bar"}));
}

TEST(RespParser, SkipsBlankInlineLines) {
  RespParser parser;
  parser.feed("\r\n\r\nPING\r\n");
  auto result = parser.next_command();
  ASSERT_EQ(result.status, ParseStatus::kOk);
  EXPECT_EQ(result.args, (std::vector<std::string>{"PING"}));
}

TEST(RespParser, InlineNeedsMoreDataUntilNewline) {
  RespParser parser;
  parser.feed("PIN");
  EXPECT_EQ(parser.next_command().status, ParseStatus::kNeedMoreData);
  parser.feed("G\r\n");
  auto result = parser.next_command();
  ASSERT_EQ(result.status, ParseStatus::kOk);
  EXPECT_EQ(result.args, (std::vector<std::string>{"PING"}));
}

TEST(RespParser, MixesInlineAndMultibulkPipelined) {
  RespParser parser;
  parser.feed("PING\r\n*3\r\n$3\r\nSET\r\n$1\r\na\r\n$1\r\nb\r\n");

  auto first = parser.next_command();
  ASSERT_EQ(first.status, ParseStatus::kOk);
  EXPECT_EQ(first.args, (std::vector<std::string>{"PING"}));

  auto second = parser.next_command();
  ASSERT_EQ(second.status, ParseStatus::kOk);
  EXPECT_EQ(second.args, (std::vector<std::string>{"SET", "a", "b"}));
}

TEST(RespParser, RejectsMalformedBulkLength) {
  RespParser parser;
  parser.feed("*1\r\n$notanumber\r\nPING\r\n");
  auto result = parser.next_command();
  EXPECT_EQ(result.status, ParseStatus::kProtocolError);
}

TEST(RespParser, RejectsZeroArgCount) {
  RespParser parser;
  parser.feed("*0\r\n");
  auto result = parser.next_command();
  EXPECT_EQ(result.status, ParseStatus::kProtocolError);
}

TEST(RespWriter, EncodesReplyTypes) {
  EXPECT_EQ(cppkv::resp::simple_string("OK"), "+OK\r\n");
  EXPECT_EQ(cppkv::resp::error("ERR bad"), "-ERR bad\r\n");
  EXPECT_EQ(cppkv::resp::integer(42), ":42\r\n");
  EXPECT_EQ(cppkv::resp::bulk_string("hi"), "$2\r\nhi\r\n");
  EXPECT_EQ(cppkv::resp::nil_bulk(), "$-1\r\n");
  EXPECT_EQ(cppkv::resp::nil_array(), "*-1\r\n");
  EXPECT_EQ(cppkv::resp::array({cppkv::resp::bulk_string("a"),
                                 cppkv::resp::bulk_string("bb")}),
            "*2\r\n$1\r\na\r\n$2\r\nbb\r\n");
}

TEST(RespRoundTrip, WriterOutputParsesBackAsCommand) {
  // A client-style command encoded with the same array-of-bulk-strings shape
  // the writer uses for arrays should parse back to the same args.
  std::string wire = cppkv::resp::array({cppkv::resp::bulk_string("SET"),
                                          cppkv::resp::bulk_string("k"),
                                          cppkv::resp::bulk_string("v")});
  RespParser parser;
  parser.feed(wire);
  auto result = parser.next_command();
  ASSERT_EQ(result.status, ParseStatus::kOk);
  EXPECT_EQ(result.args, (std::vector<std::string>{"SET", "k", "v"}));
}
