#!/usr/bin/env python3
"""End-to-end tests: start the real server and drive it with the real client or raw sockets.

Build first, then: python3 tests/test_integration.py
Set NPM_BIN to test binaries from another directory. ICMP tests are skipped without root.
"""
import math
import os
import signal
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.abspath(os.environ.get("NPM_BIN", os.path.join(ROOT, "network_monitor")))
CLIENT = os.path.join(BIN, "netmonitor")
SERVER = os.path.join(BIN, "netserver")

HEADER = struct.Struct("<IBBIIQ")
MAGIC = 0x4E504D31
PING, PONG, START, DATA, END, ACK, STATS, STATS_REPLY, ERROR = (
    0x01, 0x02, 0x10, 0x11, 0x12, 0x13, 0x20, 0x21, 0xFF)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def packet(kind, payload=b"", seq=1, magic=MAGIC, size=None):
    return HEADER.pack(magic, 1, kind, len(payload) if size is None else size, seq, 0) + payload


def start_packet(name, size):
    return packet(START, struct.pack("<Q", size) + name)


def read_exact(sock, size):
    data = b""
    while len(data) < size:
        part = sock.recv(size - len(data))
        if not part:
            raise EOFError("connection closed")
        data += part
    return data


def reply(sock):
    fields = HEADER.unpack(read_exact(sock, HEADER.size))
    return fields[2], read_exact(sock, fields[3])


class ServerTest(unittest.TestCase):
    server_args = []

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = os.path.join(tmp.name, "server")
        os.mkdir(self.dir)
        self.port = free_port()
        self.log_path = os.path.join(tmp.name, "server.log")
        with open(self.log_path, "wb") as log:
            self.server = subprocess.Popen(
                [SERVER, "--port", str(self.port)] + self.server_args,
                cwd=self.dir, stdout=log, stderr=log)
        self.addCleanup(self.stop_server)
        deadline = time.time() + 5
        while "Waiting for connections" not in self.log():
            self.assertIsNone(self.server.poll(), self.log())
            self.assertLess(time.time(), deadline, "server did not start")
            time.sleep(0.02)

    def stop_server(self):
        if self.server.poll() is None:
            self.server.kill()
        self.server.wait()

    def log(self):
        with open(self.log_path, encoding="utf-8", errors="replace") as f:
            return f.read()

    def connect(self):
        sock = socket.create_connection(("127.0.0.1", self.port), timeout=5)
        self.addCleanup(sock.close)
        return sock

    def client(self, *args):
        return subprocess.run(
            [CLIENT, "--connect", "127.0.0.1", "--port", str(self.port), *args],
            cwd=self.dir, capture_output=True, text=True, timeout=40)

    def make_file(self, name, size):
        path = os.path.join(self.dir, name)
        data = os.urandom(size)
        with open(path, "wb") as f:
            f.write(data)
        return path, data

    def received(self, name):
        with open(os.path.join(self.dir, "received_files", name), "rb") as f:
            return f.read()


class Transfers(ServerTest):
    def test_round_trip(self):
        for size in (0, 1, 4096, 4097, 100000):
            with self.subTest(size=size):
                path, data = self.make_file("f%d.bin" % size, size)
                result = self.client("--send", path)
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertEqual(self.received(os.path.basename(path)), data)

    def test_transfer_is_not_stalled_by_delayed_acks(self):
        path, _ = self.make_file("speed.bin", 1024 * 1024)
        begin = time.time()
        self.client("--send", path)
        elapsed = time.time() - begin
        self.assertLess(elapsed, 3, "1 MiB over loopback took %.1f s" % elapsed)

    def test_each_message_is_counted_once(self):
        path, _ = self.make_file("count.bin", 8192)
        result = self.client("--send", path, "--server-stats")
        # start + 2 data chunks + end + stats request
        self.assertIn("Total Packets: 5\n", result.stdout)

    def test_failed_send_sets_exit_code(self):
        self.assertNotEqual(self.client("--send", "missing.bin").returncode, 0)

    def test_filename_cannot_leave_received_files(self):
        sock = self.connect()
        sock.sendall(start_packet(b"../escaped.txt", 4))
        kind, _ = reply(sock)
        self.assertEqual(kind, ERROR)
        self.assertFalse(os.path.exists(os.path.join(self.dir, "escaped.txt")))

    def test_data_beyond_declared_size_is_rejected(self):
        sock = self.connect()
        sock.sendall(start_packet(b"big.bin", 4))
        self.assertEqual(reply(sock)[0], ACK)
        sock.sendall(packet(DATA, b"x" * 100))
        self.assertEqual(reply(sock)[0], ERROR)

    def test_short_transfer_is_not_acknowledged(self):
        sock = self.connect()
        sock.sendall(start_packet(b"short.bin", 100))
        self.assertEqual(reply(sock)[0], ACK)
        sock.sendall(packet(END))
        self.assertEqual(reply(sock)[0], ERROR)

    def test_parallel_transfers(self):
        files = [self.make_file("p%d.bin" % i, 200000) for i in range(4)]
        threads = [threading.Thread(target=self.client, args=("--send", p)) for p, _ in files]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        for path, data in files:
            self.assertEqual(self.received(os.path.basename(path)), data)


class NoisyChannel(ServerTest):
    server_args = ["--snr", "8"]

    def test_bit_errors_match_theory(self):
        path, data = self.make_file("noisy.bin", 500000)
        self.assertEqual(self.client("--send", path).returncode, 0)
        flipped = sum(bin(a ^ b).count("1") for a, b in zip(data, self.received("noisy.bin")))
        expected = 0.5 * math.exp(-10 ** 0.8) * len(data) * 8
        self.assertAlmostEqual(flipped, expected, delta=6 * math.sqrt(expected))


class Robustness(ServerTest):
    def test_ping_and_stats(self):
        result = self.client("--server-ping", "--count", "3", "--server-stats")
        self.assertEqual(result.returncode, 0)
        self.assertIn("Received: 3", result.stdout)
        self.assertIn("Total Connections: 1", result.stdout)

    def test_client_vanishing_does_not_kill_server(self):
        for _ in range(150):
            sock = socket.create_connection(("127.0.0.1", self.port), timeout=5)
            sock.sendall(packet(STATS) * 20)
            sock.close()
        time.sleep(0.5)
        self.assertIsNone(self.server.poll(), "server died: %s" % self.server.poll())

    def test_bad_magic_closes_connection(self):
        sock = self.connect()
        sock.sendall(packet(PING, magic=0xDEADBEEF))
        self.assertEqual(reply(sock)[0], ERROR)
        with self.assertRaises((EOFError, ConnectionResetError)):
            reply(sock)

    def test_unknown_message_payload_does_not_desync(self):
        sock = self.connect()
        sock.sendall(packet(0x55, b"junk payload") + packet(PING))
        self.assertEqual(reply(sock)[0], PONG)

    def test_shutdown_with_idle_client(self):
        self.connect()
        time.sleep(0.2)
        self.server.send_signal(signal.SIGTERM)
        self.assertEqual(self.server.wait(timeout=5), 0)


@unittest.skipUnless(os.geteuid() == 0, "ICMP needs root")
class Icmp(unittest.TestCase):
    def run_client(self, *args):
        return subprocess.run([CLIENT, *args], capture_output=True, text=True, timeout=30)

    def test_ping_loopback(self):
        result = self.run_client("--ping", "127.0.0.1")
        self.assertEqual(result.returncode, 0, result.stdout)

    def test_packetloss_loopback(self):
        result = self.run_client("--packetloss", "127.0.0.1", "--count", "5")
        self.assertRegex(result.stdout, r"Packet loss:\s+0\.00%")


if __name__ == "__main__":
    unittest.main(verbosity=2)
