#!/usr/bin/env python3
"""End-to-end test of sharding + replication with real processes.

Starts 3 primaries, a replica for each, and the routing proxy, then talks
RESP to them over TCP. Standard library only.

    python3 tests/integration/test_cluster.py [BUILD_DIR]
"""

import os
import socket
import subprocess
import sys
import time
import unittest

BUILD_DIR = os.path.abspath(sys.argv.pop(1) if len(sys.argv) > 1 else "build")
SERVER = os.path.join(BUILD_DIR, "cppkv_server")
PROXY = os.path.join(BUILD_DIR, "cppkv_proxy")

PRIMARY_PORTS = [16380, 16381, 16382]
REPLICA_PORTS = [16480, 16481, 16482]
PROXY_PORT = 17000


class Conn:
    """Tiny blocking RESP2 client."""

    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""

    def close(self):
        self.sock.close()

    def __del__(self):
        self.sock.close()

    def send(self, *args):
        out = b"*%d\r\n" % len(args)
        for a in args:
            a = a.encode() if isinstance(a, str) else a
            out += b"$%d\r\n%s\r\n" % (len(a), a)
        self.sock.sendall(out)

    def _line(self):
        while b"\r\n" not in self.buf:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionError("closed")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\r\n", 1)
        return line

    def _exact(self, n):
        while len(self.buf) < n + 2:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionError("closed")
            self.buf += chunk
        data, self.buf = self.buf[:n], self.buf[n + 2:]
        return data

    def reply(self):
        line = self._line()
        t, rest = line[:1], line[1:]
        if t == b"+":
            return rest.decode()
        if t == b"-":
            return RuntimeError(rest.decode())
        if t == b":":
            return int(rest)
        if t == b"$":
            n = int(rest)
            return None if n < 0 else self._exact(n).decode()
        if t == b"*":
            n = int(rest)
            return None if n < 0 else [self.reply() for _ in range(n)]
        raise ValueError(line)

    def cmd(self, *args):
        self.send(*args)
        return self.reply()


def wait_port(port, timeout=5):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
            return
        except OSError:
            time.sleep(0.05)
    raise TimeoutError(f"port {port} never opened")


def wait_until(fn, timeout=5):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if fn():
            return True
        time.sleep(0.05)
    return False


class ClusterTest(unittest.TestCase):
    procs = {}

    @classmethod
    def start(cls, name, args, port):
        cls.procs[name] = subprocess.Popen(args, stdout=subprocess.DEVNULL,
                                           stderr=subprocess.DEVNULL)
        wait_port(port)

    @classmethod
    def stop(cls, name):
        p = cls.procs.pop(name, None)
        if p:
            p.kill()
            p.wait()

    @classmethod
    def setUpClass(cls):
        for i, port in enumerate(PRIMARY_PORTS):
            cls.start(f"p{i}", [SERVER, "--port", str(port)], port)
        for i, port in enumerate(REPLICA_PORTS):
            cls.start(f"r{i}", [SERVER, "--port", str(port), "--replicaof",
                                f"127.0.0.1:{PRIMARY_PORTS[i]}"], port)
        shard_args = []
        for port in PRIMARY_PORTS:
            shard_args += ["--shard", f"127.0.0.1:{port}"]
        cls.start("proxy", [PROXY, "--port", str(PROXY_PORT)] + shard_args, PROXY_PORT)
        for i in range(3):
            ok = wait_until(lambda i=i: Conn(PRIMARY_PORTS[i]).cmd("ROLE") == ["primary", 1])
            assert ok, f"replica {i} never attached"

    @classmethod
    def tearDownClass(cls):
        for name in list(cls.procs):
            cls.stop(name)

    def setUp(self):
        self.proxy = Conn(PROXY_PORT)
        self.proxy_flush()

    def tearDown(self):
        self.proxy.close()

    def proxy_flush(self):
        for port in PRIMARY_PORTS:
            Conn(port).cmd("FLUSHALL")

    def shard_index(self, key):
        owner = self.proxy.cmd("SHARDOF", key)
        return PRIMARY_PORTS.index(int(owner.split(":")[1]))

    # --- sharding -----------------------------------------------------------

    def test_set_get_through_proxy(self):
        self.assertEqual(self.proxy.cmd("PING"), "PONG")
        self.assertEqual(self.proxy.cmd("SET", "foo", "bar"), "OK")
        self.assertEqual(self.proxy.cmd("GET", "foo"), "bar")
        self.assertEqual(self.proxy.cmd("GET", "missing"), None)
        self.assertEqual(self.proxy.cmd("ZADD", "lb", "10", "a", "5", "b"), 2)
        self.assertEqual(self.proxy.cmd("ZRANGE", "lb", "0", "-1"), ["b", "a"])

    def test_keys_land_only_on_their_owner_shard(self):
        counts = [0, 0, 0]
        for i in range(300):
            key = f"user:{i}"
            self.proxy.cmd("SET", key, str(i))
            owner = self.shard_index(key)
            counts[owner] += 1
            for s, port in enumerate(PRIMARY_PORTS):
                expected = str(i) if s == owner else None
                self.assertEqual(Conn(port).cmd("GET", key), expected, (key, s))
        self.assertTrue(all(c > 50 for c in counts), counts)  # roughly balanced

    def test_pipelined_commands_across_shards_stay_in_order(self):
        keys = [f"k{i}" for i in range(500)]
        self.assertGreater(len({self.shard_index(k) for k in keys}), 1)
        for k in keys:
            self.proxy.send("SET", k, "v" + k)
        for k in keys:
            self.proxy.send("GET", k)
        replies = [self.proxy.reply() for _ in range(2 * len(keys))]
        self.assertEqual(replies[:500], ["OK"] * 500)
        self.assertEqual(replies[500:], ["v" + k for k in keys])

    def test_multi_key_rules(self):
        # Find two keys on the same shard and two on different shards.
        same = [k for k in (f"m{i}" for i in range(100)) if self.shard_index(k) == 0][:2]
        diff_a, diff_b = "m0", next(f"m{i}" for i in range(1, 100)
                                    if self.shard_index(f"m{i}") != self.shard_index("m0"))
        for k in same:
            self.proxy.cmd("SET", k, "1")
        self.assertEqual(self.proxy.cmd("EXISTS", *same), 2)
        self.assertEqual(self.proxy.cmd("DEL", *same), 2)
        err = self.proxy.cmd("DEL", diff_a, diff_b)
        self.assertIsInstance(err, RuntimeError)
        self.assertIn("CROSSSLOT", str(err))

    def test_unsupported_command(self):
        self.assertIsInstance(self.proxy.cmd("CONFIG", "GET", "save"), RuntimeError)

    # --- replication --------------------------------------------------------

    def test_writes_reach_the_replica(self):
        self.proxy.cmd("SET", "rk", "rv")
        self.proxy.cmd("ZADD", "rz", "1.25", "m")
        i, j = self.shard_index("rk"), self.shard_index("rz")
        rk = Conn(REPLICA_PORTS[i])
        rz = Conn(REPLICA_PORTS[j])
        self.assertTrue(wait_until(lambda: rk.cmd("GET", "rk") == "rv"))
        self.assertTrue(wait_until(lambda: rz.cmd("ZSCORE", "rz", "m") == "1.25"))
        self.proxy.cmd("DEL", "rk")
        self.assertTrue(wait_until(lambda: rk.cmd("GET", "rk") is None))

    def test_replica_is_read_only(self):
        r = Conn(REPLICA_PORTS[0])
        err = r.cmd("SET", "x", "1")
        self.assertIsInstance(err, RuntimeError)
        self.assertIn("READONLY", str(err))
        self.assertEqual(r.cmd("ROLE")[0], "replica")

    def test_failed_writes_are_not_replicated(self):
        p = Conn(PRIMARY_PORTS[0])
        r = Conn(REPLICA_PORTS[0])
        p.cmd("SET", "same", "a")
        self.assertIsInstance(p.cmd("SET", "same", "b", "EX", "nope"), RuntimeError)
        p.cmd("SET", "marker", "1")  # replication stream is ordered
        self.assertTrue(wait_until(lambda: r.cmd("GET", "marker") == "1"))
        self.assertEqual(r.cmd("GET", "same"), "a")

    def test_full_sync_for_a_late_replica(self):
        p = Conn(PRIMARY_PORTS[1])
        for i in range(1000):
            p.send("SET", f"pre{i}", str(i))
        for _ in range(1000):
            p.reply()
        p.cmd("SET", "ttl-key", "x", "EX", "100")
        port = 16999
        self.start("late", [SERVER, "--port", str(port), "--replicaof",
                            f"127.0.0.1:{PRIMARY_PORTS[1]}"], port)
        try:
            late = Conn(port)
            self.assertTrue(wait_until(lambda: late.cmd("GET", "pre999") == "999"))
            self.assertEqual(late.cmd("GET", "pre0"), "0")
            self.assertGreater(late.cmd("TTL", "ttl-key"), 90)
            p.cmd("SET", "after-sync", "y")  # streaming continues after the snapshot
            self.assertTrue(wait_until(lambda: late.cmd("GET", "after-sync") == "y"))
        finally:
            self.stop("late")

    def test_replica_resyncs_after_primary_restart(self):
        port = PRIMARY_PORTS[2]
        r = Conn(REPLICA_PORTS[2])
        Conn(port).cmd("SET", "old", "1")
        self.assertTrue(wait_until(lambda: r.cmd("GET", "old") == "1"))

        self.stop("p2")  # primary dies; its memory is gone
        self.assertTrue(wait_until(lambda: r.cmd("ROLE")[2] == "connecting"))
        # Proxy reports the shard as unavailable instead of hanging.
        key = next(f"d{i}" for i in range(200) if self.shard_index(f"d{i}") == 2)
        self.assertIsInstance(self.proxy.cmd("GET", key), RuntimeError)

        self.start("p2", [SERVER, "--port", str(port)], port)
        Conn(port).cmd("SET", "new", "2")
        # Replica reconnects (1s tick), FLUSHALL wipes "old", gets "new".
        self.assertTrue(wait_until(lambda: r.cmd("GET", "new") == "2", timeout=8))
        self.assertIsNone(r.cmd("GET", "old"))
        # And the proxy reconnects to the restarted shard lazily.
        self.assertEqual(self.proxy.cmd("SET", key, "back"), "OK")
        self.assertEqual(self.proxy.cmd("GET", key), "back")


if __name__ == "__main__":
    unittest.main(verbosity=2)
