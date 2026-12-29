#!/usr/bin/env python3
import http.client
import json
import os
import pathlib
import socket
import shutil
import subprocess
import threading
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = ROOT / ("httpd.exe" if os.name == "nt" else "httpd")


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def wait_port(port, proc, timeout=5):
    end = time.time() + timeout
    while time.time() < end:
        if proc.poll() is not None:
            raise RuntimeError("server exited early")
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
            return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("server did not start")


def read_response(f):
    line = f.readline()
    if not line:
        raise EOFError("connection closed")
    parts = line.decode("latin1").split()
    status = int(parts[1])
    headers = {}
    while True:
        line = f.readline()
        if line in (b"\r\n", b"\n", b""):
            break
        k, v = line.decode("latin1").split(":", 1)
        headers[k.lower()] = v.strip()
    length = int(headers.get("content-length", "0"))
    body = f.read(length)
    return status, headers, body


class ServerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        base = ROOT / ".tmp"
        base.mkdir(exist_ok=True)
        root = base / f"root-{os.getpid()}"
        if root.exists():
            shutil.rmtree(root)
        root.mkdir(parents=True)
        cls.root = root
        (root / "index.html").write_text("<!doctype html><h1>root</h1>", encoding="utf-8")
        (root / "hello.txt").write_text("hello world", encoding="utf-8")
        (root / "sub").mkdir()
        (root / "sub" / "index.html").write_text("sub index", encoding="utf-8")
        (root / "sub" / "a b.txt").write_text("space", encoding="utf-8")
        (root / "empty").mkdir()
        (root / "big.bin").write_bytes(bytes(range(256)) * 4096)

        cls.port = free_port()
        cls.log = open(root / "server.log", "wb")
        cls.proc = subprocess.Popen(
            [str(EXE), "-p", str(cls.port), "-d", str(root)],
            cwd=str(ROOT),
            stdout=cls.log,
            stderr=subprocess.STDOUT,
        )
        wait_port(cls.port, cls.proc)

    @classmethod
    def tearDownClass(cls):
        cls.proc.terminate()
        try:
            cls.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            cls.proc.kill()
            cls.proc.wait()
        cls.log.close()
        shutil.rmtree(cls.root, ignore_errors=True)

    def request(self, method, path, headers=None, body=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        conn.request(method, path, body=body, headers=headers or {})
        resp = conn.getresponse()
        data = resp.read()
        hdrs = {k.lower(): v for k, v in resp.getheaders()}
        status = resp.status
        conn.close()
        return status, hdrs, data

    def raw(self, data, timeout=1.5):
        with socket.create_connection(("127.0.0.1", self.port), timeout=5) as s:
            s.sendall(data)
            s.settimeout(timeout)
            chunks = []
            while True:
                try:
                    b = s.recv(65536)
                except socket.timeout:
                    break
                if not b:
                    break
                chunks.append(b)
            return b"".join(chunks)

    def test_index(self):
        status, hdrs, body = self.request("GET", "/")
        self.assertEqual(status, 200)
        self.assertIn(b"root", body)
        self.assertIn("text/html", hdrs["content-type"])

    def test_file(self):
        status, hdrs, body = self.request("GET", "/hello.txt")
        self.assertEqual(status, 200)
        self.assertEqual(body, b"hello world")
        self.assertEqual(hdrs["content-type"], "text/plain; charset=utf-8")

    def test_head(self):
        status, hdrs, body = self.request("HEAD", "/hello.txt")
        self.assertEqual(status, 200)
        self.assertEqual(body, b"")
        self.assertEqual(hdrs["content-length"], "11")

    def test_404(self):
        status, _, _ = self.request("GET", "/missing.txt")
        self.assertEqual(status, 404)

    def test_post_405(self):
        status, hdrs, _ = self.request("POST", "/hello.txt", body=b"abcd",
                                       headers={"Connection": "close"})
        self.assertEqual(status, 405)
        self.assertEqual(hdrs.get("allow"), "GET, HEAD")

    def test_traversal(self):
        out = self.raw(b"GET /../hello.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
        self.assertTrue(out.startswith(b"HTTP/1.1 403"))

    def test_encoded_traversal(self):
        out = self.raw(b"GET /%2e%2e/hello.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
        self.assertTrue(out.startswith(b"HTTP/1.1 403"))

    def test_space_in_name(self):
        status, _, body = self.request("GET", "/sub/a%20b.txt")
        self.assertEqual(status, 200)
        self.assertEqual(body, b"space")

    def test_directory_redirect(self):
        status, hdrs, _ = self.request("GET", "/sub")
        self.assertEqual(status, 301)
        self.assertEqual(hdrs["location"], "/sub/")

    def test_directory_index(self):
        status, _, body = self.request("GET", "/sub/")
        self.assertEqual(status, 200)
        self.assertEqual(body, b"sub index")

    def test_directory_without_index(self):
        status, _, _ = self.request("GET", "/empty/")
        self.assertEqual(status, 403)

    def test_keep_alive(self):
        with socket.create_connection(("127.0.0.1", self.port), timeout=5) as s:
            f = s.makefile("rb")
            s.sendall(b"GET /hello.txt HTTP/1.1\r\nHost: x\r\n\r\n")
            status1, hdrs1, body1 = read_response(f)
            s.sendall(b"GET /hello.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
            status2, hdrs2, body2 = read_response(f)
        self.assertEqual(status1, 200)
        self.assertEqual(hdrs1["connection"], "keep-alive")
        self.assertEqual(body1, b"hello world")
        self.assertEqual(status2, 200)
        self.assertEqual(hdrs2["connection"], "close")
        self.assertEqual(body2, b"hello world")

    def test_pipelined(self):
        with socket.create_connection(("127.0.0.1", self.port), timeout=5) as s:
            f = s.makefile("rb")
            s.sendall(b"GET /hello.txt HTTP/1.1\r\nHost: x\r\n\r\n"
                      b"GET /hello.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
            status1, _, body1 = read_response(f)
            status2, _, body2 = read_response(f)
        self.assertEqual((status1, body1), (200, b"hello world"))
        self.assertEqual((status2, body2), (200, b"hello world"))

    def test_large_file(self):
        expected = bytes(range(256)) * 4096
        status, hdrs, body = self.request("GET", "/big.bin")
        self.assertEqual(status, 200)
        self.assertEqual(int(hdrs["content-length"]), len(expected))
        self.assertEqual(body, expected)

    def test_concurrent(self):
        errors = []

        def worker():
            try:
                status, _, body = self.request("GET", "/hello.txt")
                if status != 200 or body != b"hello world":
                    errors.append((status, body))
            except Exception as exc:
                errors.append(exc)

        threads = [threading.Thread(target=worker) for _ in range(16)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        self.assertEqual(errors, [])

    def test_stats_and_cache(self):
        status, _, body = self.request("GET", "/stats")
        self.assertEqual(status, 200)
        before = json.loads(body)
        for _ in range(2):
            self.request("GET", "/hello.txt")
        status, _, body = self.request("GET", "/stats")
        self.assertEqual(status, 200)
        after = json.loads(body)
        self.assertGreater(after["cache_hits"], before["cache_hits"])
        for key in ("requests", "active", "cache_hits", "cache_misses", "uptime_sec"):
            self.assertIn(key, after)

    def test_bad_request_line(self):
        out = self.raw(b"BAD\r\n\r\n")
        self.assertTrue(out.startswith(b"HTTP/1.1 400"))


if __name__ == "__main__":
    unittest.main()