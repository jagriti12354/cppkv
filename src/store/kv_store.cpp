#include "store/kv_store.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <optional>
#include <sstream>

#include "protocol/resp_writer.h"

namespace cppkv {

namespace {

std::string to_upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
  return s;
}

std::optional<int64_t> parse_int(const std::string& s) {
  int64_t value = 0;
  auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (ec != std::errc() || ptr != s.data() + s.size())
    return std::nullopt;
  return value;
}

std::optional<double> parse_double(const std::string& s) {
  try {
    size_t pos = 0;
    double v = std::stod(s, &pos);
    if (pos != s.size())
      return std::nullopt;
    return v;
  } catch (...) {
    return std::nullopt;
  }
}

// Formats a double the way Redis does: integral scores print without a
// trailing ".0".
std::string format_score(double v) {
  if (v == std::floor(v) && std::abs(v) < 1e15) {
    return std::to_string(static_cast<int64_t>(v));
  }
  std::ostringstream oss;
  oss << v;
  return oss.str();
}

constexpr size_t kExpectedKeys = 1 << 16;
constexpr double kFalsePositiveRate = 0.01;

}  // namespace

KVStore::KVStore() : presence_filter_(kExpectedKeys, kFalsePositiveRate) {}

bool KVStore::is_expired(const std::string& key) const {
  auto it = expirations_.find(key);
  if (it == expirations_.end())
    return false;
  return std::chrono::steady_clock::now() >= it->second;
}

void KVStore::expire_now(const std::string& key) {
  data_.erase(key);
  expirations_.erase(key);
  // Note: the bloom filter has no removal operation, so it may still report
  // this key as "possibly present" after expiry — that's fine, since a
  // possibly-present result always falls through to the authoritative hash
  // map lookup, which correctly reports absence.
}

void KVStore::drop_expiry(const std::string& key) {
  expirations_.erase(key);
}

size_t KVStore::sweep_expired() {
  size_t removed = 0;
  auto now = std::chrono::steady_clock::now();
  for (auto it = expirations_.begin(); it != expirations_.end();) {
    if (now >= it->second) {
      data_.erase(it->first);
      it = expirations_.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

std::string KVStore::execute(const std::vector<std::string>& args) {
  if (args.empty()) {
    return resp::error("ERR empty command");
  }
  std::string cmd = to_upper(args[0]);

  if (cmd == "PING")
    return cmd_ping(args);
  if (cmd == "SET")
    return cmd_set(args);
  if (cmd == "GET")
    return cmd_get(args);
  if (cmd == "DEL")
    return cmd_del(args);
  if (cmd == "EXISTS")
    return cmd_exists(args);
  if (cmd == "EXPIRE")
    return cmd_expire(args);
  if (cmd == "TTL")
    return cmd_ttl(args);
  if (cmd == "ZADD")
    return cmd_zadd(args);
  if (cmd == "ZRANGE")
    return cmd_zrange(args);
  if (cmd == "ZSCORE")
    return cmd_zscore(args);
  if (cmd == "FLUSHALL")
    return cmd_flushall(args);

  return resp::error("ERR unknown command '" + args[0] + "'");
}

std::string KVStore::cmd_ping(const std::vector<std::string>& args) {
  if (args.size() > 2) {
    return resp::error("ERR wrong number of arguments for 'ping' command");
  }
  if (args.size() == 2)
    return resp::bulk_string(args[1]);
  return resp::simple_string("PONG");
}

std::string KVStore::cmd_set(const std::vector<std::string>& args) {
  if (args.size() != 3 && args.size() != 5) {
    return resp::error("ERR wrong number of arguments for 'set' command");
  }
  const std::string& key = args[1];
  const std::string& value = args[2];

  // Validate options before touching any state: a failed SET must leave the
  // store unchanged (errors aren't replicated, so a half-applied SET would
  // make the primary and its replicas diverge).
  std::optional<int64_t> seconds;
  if (args.size() == 5) {
    if (to_upper(args[3]) != "EX") {
      return resp::error("ERR syntax error");
    }
    seconds = parse_int(args[4]);
    if (!seconds || *seconds <= 0) {
      return resp::error("ERR invalid expire time in 'set' command");
    }
  }

  data_[key] = value;
  presence_filter_.add(key);
  drop_expiry(key);
  if (seconds) {
    expirations_[key] = std::chrono::steady_clock::now() + std::chrono::seconds(*seconds);
  }
  return resp::simple_string("OK");
}

std::string KVStore::cmd_get(const std::vector<std::string>& args) {
  if (args.size() != 2) {
    return resp::error("ERR wrong number of arguments for 'get' command");
  }
  const std::string& key = args[1];

  if (!presence_filter_.possibly_contains(key)) {
    return resp::nil_bulk();
  }
  if (is_expired(key)) {
    expire_now(key);
    return resp::nil_bulk();
  }
  auto it = data_.find(key);
  if (it == data_.end())
    return resp::nil_bulk();
  return resp::bulk_string(it->second);
}

std::string KVStore::cmd_del(const std::vector<std::string>& args) {
  if (args.size() < 2) {
    return resp::error("ERR wrong number of arguments for 'del' command");
  }
  int64_t removed = 0;
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string& key = args[i];
    if (is_expired(key)) {
      expire_now(key);
      continue;
    }
    if (data_.erase(key) > 0) {
      drop_expiry(key);
      ++removed;
    }
  }
  return resp::integer(removed);
}

std::string KVStore::cmd_exists(const std::vector<std::string>& args) {
  if (args.size() < 2) {
    return resp::error("ERR wrong number of arguments for 'exists' command");
  }
  int64_t count = 0;
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string& key = args[i];
    if (!presence_filter_.possibly_contains(key))
      continue;
    if (is_expired(key)) {
      expire_now(key);
      continue;
    }
    if (data_.count(key) > 0)
      ++count;
  }
  return resp::integer(count);
}

std::string KVStore::cmd_expire(const std::vector<std::string>& args) {
  if (args.size() != 3) {
    return resp::error("ERR wrong number of arguments for 'expire' command");
  }
  const std::string& key = args[1];
  auto seconds = parse_int(args[2]);
  if (!seconds) {
    return resp::error("ERR value is not an integer or out of range");
  }
  if (is_expired(key)) {
    expire_now(key);
    return resp::integer(0);
  }
  if (data_.find(key) == data_.end()) {
    return resp::integer(0);
  }
  expirations_[key] = std::chrono::steady_clock::now() + std::chrono::seconds(*seconds);
  return resp::integer(1);
}

std::string KVStore::cmd_ttl(const std::vector<std::string>& args) {
  if (args.size() != 2) {
    return resp::error("ERR wrong number of arguments for 'ttl' command");
  }
  const std::string& key = args[1];
  if (is_expired(key)) {
    expire_now(key);
    return resp::integer(-2);
  }
  if (data_.find(key) == data_.end()) {
    return resp::integer(-2);
  }
  auto it = expirations_.find(key);
  if (it == expirations_.end()) {
    return resp::integer(-1);
  }
  auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
      it->second - std::chrono::steady_clock::now());
  int64_t seconds_ceil = (remaining.count() + 999) / 1000;
  return resp::integer(std::max<int64_t>(0, seconds_ceil));
}

std::string KVStore::cmd_zadd(const std::vector<std::string>& args) {
  if (args.size() < 4 || (args.size() - 2) % 2 != 0) {
    return resp::error("ERR wrong number of arguments for 'zadd' command");
  }
  const std::string& key = args[1];
  auto& zset = zsets_[key];

  int64_t added = 0;
  for (size_t i = 2; i < args.size(); i += 2) {
    auto score = parse_double(args[i]);
    if (!score) {
      return resp::error("ERR value is not a valid float");
    }
    const std::string& member = args[i + 1];

    auto existing = zset.scores.find(member);
    if (existing != zset.scores.end()) {
      zset.ordered.erase(ZSetMember{existing->second, member});
      existing->second = *score;
    } else {
      zset.scores.emplace(member, *score);
      ++added;
    }
    zset.ordered.insert(ZSetMember{*score, member}, 0);
  }
  return resp::integer(added);
}

std::string KVStore::cmd_zrange(const std::vector<std::string>& args) {
  if (args.size() != 4 && args.size() != 5) {
    return resp::error("ERR wrong number of arguments for 'zrange' command");
  }
  const std::string& key = args[1];
  auto start_opt = parse_int(args[2]);
  auto stop_opt = parse_int(args[3]);
  if (!start_opt || !stop_opt) {
    return resp::error("ERR value is not an integer or out of range");
  }
  bool with_scores = false;
  if (args.size() == 5) {
    if (to_upper(args[4]) != "WITHSCORES") {
      return resp::error("ERR syntax error");
    }
    with_scores = true;
  }

  auto it = zsets_.find(key);
  if (it == zsets_.end()) {
    return resp::array({});
  }
  auto entries = it->second.ordered.range();
  int64_t n = static_cast<int64_t>(entries.size());

  int64_t start = *start_opt;
  int64_t stop = *stop_opt;
  if (start < 0)
    start = std::max<int64_t>(0, n + start);
  if (stop < 0)
    stop = n + stop;
  stop = std::min<int64_t>(stop, n - 1);
  if (start > stop || n == 0) {
    return resp::array({});
  }

  std::vector<std::string> encoded;
  for (int64_t i = start; i <= stop; ++i) {
    encoded.push_back(resp::bulk_string(entries[i].key.member));
    if (with_scores) {
      encoded.push_back(resp::bulk_string(format_score(entries[i].key.score)));
    }
  }
  return resp::array(encoded);
}

std::string KVStore::cmd_zscore(const std::vector<std::string>& args) {
  if (args.size() != 3) {
    return resp::error("ERR wrong number of arguments for 'zscore' command");
  }
  const std::string& key = args[1];
  const std::string& member = args[2];

  auto it = zsets_.find(key);
  if (it == zsets_.end())
    return resp::nil_bulk();
  auto score_it = it->second.scores.find(member);
  if (score_it == it->second.scores.end())
    return resp::nil_bulk();
  return resp::bulk_string(format_score(score_it->second));
}

std::string KVStore::cmd_flushall(const std::vector<std::string>& args) {
  if (args.size() != 1) {
    return resp::error("ERR wrong number of arguments for 'flushall' command");
  }
  data_.clear();
  expirations_.clear();
  zsets_.clear();
  // A bloom filter can't delete, so start a fresh one.
  presence_filter_ = BloomFilter<std::string>(kExpectedKeys, kFalsePositiveRate);
  return resp::simple_string("OK");
}

bool KVStore::is_write_command(const std::string& name) {
  std::string cmd = to_upper(name);
  return cmd == "SET" || cmd == "DEL" || cmd == "EXPIRE" || cmd == "ZADD" || cmd == "FLUSHALL";
}

std::vector<std::vector<std::string>> KVStore::snapshot() const {
  std::vector<std::vector<std::string>> commands;
  commands.push_back({"FLUSHALL"});

  auto now = std::chrono::steady_clock::now();
  for (const auto& [key, value] : data_) {
    auto exp = expirations_.find(key);
    if (exp == expirations_.end()) {
      commands.push_back({"SET", key, value});
      continue;
    }
    auto remaining_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(exp->second - now).count();
    if (remaining_ms <= 0) {
      continue;  // already expired; don't ship it
    }
    // EX has 1s granularity; round up so the replica never drops a key
    // before the primary does.
    commands.push_back({"SET", key, value, "EX", std::to_string((remaining_ms + 999) / 1000)});
  }

  for (const auto& [key, zset] : zsets_) {
    if (zset.scores.empty()) {
      continue;
    }
    std::vector<std::string> zadd{"ZADD", key};
    for (const auto& [member, score] : zset.scores) {
      // Shortest round-trip representation: the replica parses back the
      // exact same double (format_score's ostream path would round).
      char buf[64];
      auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), score);
      zadd.emplace_back(buf, ec == std::errc() ? end : buf);
      zadd.push_back(member);
    }
    commands.push_back(std::move(zadd));
  }
  return commands;
}

}  // namespace cppkv
