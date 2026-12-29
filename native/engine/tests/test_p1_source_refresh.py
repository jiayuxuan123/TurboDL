"""P1 source-refresh & pre-write identity validation tests (local loopback fixtures only)."""
import ctypes as C
import hashlib
import http.server
import os
from pathlib import Path
import re
import threading
import time
import unittest

from test_engine import (
    ABI,
    COMPLETED,
    FAILED,
    PAUSED,
    EngineCase,
    ExtendedOptions,
    Header,
    Options,
    ProjectedOptions,
    Snapshot,
    SourceOptions,
    TaskOptions,
)


def make_payload(seed: bytes, length: int) -> bytes:
    """Fast deterministic pseudo-random payload of exact length."""
    block = hashlib.sha256(seed).digest() * 128  # 4096 bytes
    full, rem = divmod(length, len(block))
    return (block * full) + block[:rem]


class P1FixtureState:
    def __init__(self):
        self.lock = threading.Lock()
        self.files = {}
        self.etag_map = {}
        self.force_403_after_bytes = {}
        self.force_403_paths = set()
        self.force_200_paths = set()
        self.force_bad_206_paths = set()
        self.retry_after_paths = {}
        self.request_times = {}
        self.served_requests = []

    def reset(self):
        with self.lock:
            self.files.clear()
            self.etag_map.clear()
            self.force_403_after_bytes.clear()
            self.force_403_paths.clear()
            self.force_200_paths.clear()
            self.force_bad_206_paths.clear()
            self.retry_after_paths.clear()
            self.request_times.clear()
            self.served_requests.clear()


STATE = P1FixtureState()


class P1Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def handle(self):
        try:
            super().handle()
        except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
            pass

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        rng = self.headers.get("Range")
        now = time.monotonic()
        with STATE.lock:
            STATE.served_requests.append((path, rng, now))
            STATE.request_times.setdefault(path, []).append(now)
            retry_after = STATE.retry_after_paths.get(path)
            force_403 = path in STATE.force_403_paths
            force_200 = path in STATE.force_200_paths
            force_bad_206 = path in STATE.force_bad_206_paths
            cutoff = STATE.force_403_after_bytes.get(path)
            data = STATE.files.get(path)
            etag = STATE.etag_map.get(path)

        if retry_after is not None:
            self.send_response(429)
            self.send_header("Retry-After", str(retry_after))
            self.send_header("Content-Length", "0")
            self.end_headers()
            return

        if force_403:
            self.send_response(403)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return

        if data is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return

        total = len(data)
        start, end = 0, total - 1
        status = 200
        if rng and rng.startswith("bytes="):
            spec = rng[6:].split(",")[0]
            s_part, e_part = spec.split("-", 1)
            start = int(s_part) if s_part else 0
            end = int(e_part) if e_part else total - 1
            end = min(end, total - 1)
            if cutoff is not None and start >= cutoff:
                self.send_response(403)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            if not force_200:
                status = 206

        if force_200:
            body = data
            self.send_response(200)
            if etag:
                self.send_header("ETag", etag)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return

        if force_bad_206 and status == 206:
            body = data[start : end + 1]
            self.send_response(206)
            if etag:
                self.send_header("ETag", etag)
            # Intentionally return a bogus Content-Range start offset.
            bad_start = start + 1 if start + 1 <= end else 0
            self.send_header("Content-Range", f"bytes {bad_start}-{end}/{total}")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return

        body = data[start : end + 1]
        self.send_response(status)
        self.send_header("Accept-Ranges", "bytes")
        if etag:
            self.send_header("ETag", etag)
        if status == 206:
            self.send_header("Content-Range", f"bytes {start}-{end}/{total}")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if cutoff is not None and status == 206 and start < cutoff < end + 1:
            part = body[: cutoff - start]
            self.wfile.write(part)
            self.wfile.flush()
            return
        self.wfile.write(body)


class P1SourceRefreshTests(EngineCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.p1_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), P1Handler)
        cls.p1_server.daemon_threads = True
        cls.p1_url = f"http://127.0.0.1:{cls.p1_server.server_port}"
        cls.p1_thread = threading.Thread(target=cls.p1_server.serve_forever, daemon=True)
        cls.p1_thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.p1_server.shutdown()
        cls.p1_server.server_close()
        cls.p1_thread.join(2)
        super().tearDownClass()

    def setUp(self):
        super().setUp()
        STATE.reset()

    def submit_projected(self, e, url, dest, key, expected_sha256=None, rep_id=None, connections=2):
        opts = ProjectedOptions()
        opts.struct_size = C.sizeof(opts)
        opts.abi_version = ABI
        opts.url = url.encode()
        opts.destination = str(dest).encode()
        opts.stable_key = key.encode()
        opts.expected_sha256 = expected_sha256.encode() if expected_sha256 else None
        opts.connections = connections
        opts.request_window_bytes = 256 * 1024
        opts.connect_timeout_ms = 2000
        opts.read_timeout_ms = 3000
        opts.representation_id = rep_id.encode() if rep_id else None
        tid = C.c_uint64()
        rc = self.lib.td_task_submit(e, C.cast(C.byref(opts), C.POINTER(TaskOptions)), C.byref(tid))
        self.assertEqual(0, rc)
        return tid.value

    def replace_and_resume(self, e, tid, new_url, rep_id=None):
        src = SourceOptions()
        src.struct_size = C.sizeof(src)
        src.abi_version = ABI
        src.url = new_url.encode()
        src.headers = None
        src.header_count = 0
        rc = self.lib.td_task_replace_source(e, tid, C.byref(src))
        self.assertEqual(0, rc, f"replace_source failed rc={rc}")
        rc = self.lib.td_task_control(e, tid, 2)
        self.assertEqual(0, rc, f"resume failed rc={rc}")

    def _run_same_length_tampered_replace(self, size_bytes: int, with_expected_sha: bool, use_same_etag: bool):
        orig = make_payload(b"orig-" + str(size_bytes).encode(), size_bytes)
        tampered = bytearray(orig)
        # Flip bytes strictly inside the already-downloaded prefix so overlap probe catches it even with same ETag.
        cutoff = max(64 * 1024, min(size_bytes // 2, 256 * 1024))
        for i in range(max(0, cutoff - 16), cutoff):
            tampered[i] ^= 0xFF
        # Also flip the trailing byte so final SHA would also differ.
        tampered[-1] ^= 0xAA
        tampered_bytes = bytes(tampered)
        self.assertEqual(len(orig), len(tampered_bytes))

        with STATE.lock:
            STATE.files["/orig"] = orig
            STATE.etag_map["/orig"] = '"v1-strong"'
            STATE.force_403_after_bytes["/orig"] = cutoff
            STATE.files["/bad"] = tampered_bytes
            STATE.etag_map["/bad"] = '"v1-strong"' if use_same_etag else '"v2-changed"'

        expected_sha = hashlib.sha256(orig).hexdigest() if with_expected_sha else None
        dest = self.path / f"tampered_{size_bytes}_{int(with_expected_sha)}_{int(use_same_etag)}.bin"
        e = self.engine()
        tid = self.submit_projected(
            e,
            self.p1_url + "/orig",
            dest,
            key=f"tampered-{size_bytes}-{with_expected_sha}-{use_same_etag}",
            expected_sha256=expected_sha,
            rep_id="stable-rep-id",
            connections=1,
        )
        failed = self.until(e, tid, lambda s: s.state == FAILED, timeout=15)
        self.assertGreater(failed.durable_bytes, 0, "must have saved bytes before 403")
        before_bytes = dest.read_bytes()
        before_durable = failed.durable_bytes

        self.replace_and_resume(e, tid, self.p1_url + "/bad")
        rejected = self.until(e, tid, lambda s: s.state == FAILED and s.generation == 2, timeout=15)
        # TD_ERROR_SOURCE_CHANGED == 5
        self.assertEqual(5, rejected.error, f"expected TD_ERROR_SOURCE_CHANGED(5), got {rejected.error}: {rejected.message}")
        self.assertEqual(before_durable, rejected.durable_bytes, "checkpoint durable bytes must be preserved")
        self.assertEqual(before_bytes, dest.read_bytes(), "saved .part bytes must not be mutated before rejection")

    def test_same_length_tampered_below_equal_above_10mib(self):
        for size in (2 * 1024 * 1024, 10 * 1024 * 1024, 12 * 1024 * 1024):
            with self.subTest(size=size, mode="with_sha_diff_etag"):
                self._run_same_length_tampered_replace(size, with_expected_sha=True, use_same_etag=False)
            with self.subTest(size=size, mode="no_sha_same_etag_overlap"):
                self._run_same_length_tampered_replace(size, with_expected_sha=False, use_same_etag=True)

    def test_replaced_source_range_200_and_bad_206_preserve_bytes(self):
        data = make_payload(b"range-test", 2 * 1024 * 1024)
        cutoff = 256 * 1024
        for mode in ("200", "bad206"):
            with self.subTest(mode=mode):
                with STATE.lock:
                    STATE.files["/r_orig"] = data
                    STATE.etag_map["/r_orig"] = '"rv1"'
                    STATE.force_403_after_bytes["/r_orig"] = cutoff
                    STATE.files["/r_new"] = data
                    STATE.etag_map["/r_new"] = '"rv1"'
                    if mode == "200":
                        STATE.force_200_paths.add("/r_new")
                    else:
                        STATE.force_bad_206_paths.add("/r_new")
                dest = self.path / f"range_{mode}.bin"
                e = self.engine()
                tid = self.submit_projected(e, self.p1_url + "/r_orig", dest, key=f"range-{mode}", connections=1)
                failed = self.until(e, tid, lambda s: s.state == FAILED, timeout=15)
                self.assertGreater(failed.durable_bytes, 0)
                before = dest.read_bytes()
                self.replace_and_resume(e, tid, self.p1_url + "/r_new")
                rejected = self.until(e, tid, lambda s: s.state == FAILED and s.generation == 2, timeout=15)
                # TD_ERROR_RANGE == 7
                self.assertEqual(7, rejected.error, f"expected TD_ERROR_RANGE(7), got {rejected.error}: {rejected.message}")
                self.assertEqual(failed.durable_bytes, rejected.durable_bytes)
                self.assertEqual(before, dest.read_bytes())

    def test_retry_after_60s_fails_fast_with_seconds_and_no_1_5s_retry(self):
        with STATE.lock:
            STATE.retry_after_paths["/rl60"] = 60
        dest = self.path / "rl60.bin"
        e = self.engine()
        tid = self.submit_projected(e, self.p1_url + "/rl60", dest, key="rl60", connections=1)
        failed = self.until(e, tid, lambda s: s.state == FAILED, timeout=10)
        # TD_ERROR_RATE_LIMITED == 9
        self.assertEqual(9, failed.error, f"expected rate limited(9), got {failed.error}: {failed.message}")
        msg = failed.message.decode("utf-8", "replace")
        m = re.search(r"retry_after=(\d+)s", msg)
        self.assertIsNotNone(m, f"expected retry_after=Ns in message, got {msg!r}")
        self.assertGreaterEqual(int(m.group(1)), 59)
        with STATE.lock:
            reqs = list(STATE.request_times.get("/rl60", []))
        self.assertEqual(1, len(reqs), f"must not retry when Retry-After=60s, saw {len(reqs)} requests")

    def test_path_a_in_place_and_path_b_restart_resume_complete_with_sha256(self):
        data = make_payload(b"resume-ok", 4 * 1024 * 1024)
        sha = hashlib.sha256(data).hexdigest()
        cutoff = 512 * 1024
        with STATE.lock:
            STATE.files["/ok_orig"] = data
            STATE.etag_map["/ok_orig"] = '"okv1"'
            STATE.force_403_after_bytes["/ok_orig"] = cutoff
            STATE.files["/ok_new"] = data
            STATE.etag_map["/ok_new"] = '"okv1"'

        # Path A: live handle in-place replace_source + resume (multi-segment)
        dest_a = self.path / "path_a.bin"
        e = self.engine()
        tid_a = self.submit_projected(e, self.p1_url + "/ok_orig", dest_a, key="path-a", expected_sha256=sha, rep_id="rep-a", connections=4)
        failed_a = self.until(e, tid_a, lambda s: s.state == FAILED, timeout=15)
        self.assertGreater(failed_a.durable_bytes, 0)
        self.replace_and_resume(e, tid_a, self.p1_url + "/ok_new")
        done_a = self.until(e, tid_a, lambda s: s.state in (COMPLETED, FAILED) and s.generation == 2, timeout=20)
        self.assertEqual(COMPLETED, done_a.state, done_a.message)
        self.assertEqual(sha, hashlib.sha256(dest_a.read_bytes()).hexdigest())

        # Path B: close engine after 403, reopen with new engine pointing to refreshed URL
        dest_b = self.path / "path_b.bin"
        tid_b = self.submit_projected(e, self.p1_url + "/ok_orig", dest_b, key="path-b", expected_sha256=sha, rep_id="rep-b", connections=4)
        failed_b = self.until(e, tid_b, lambda s: s.state == FAILED, timeout=15)
        self.assertGreater(failed_b.durable_bytes, 0)
        if e in self.engines:
            self.engines.remove(e)
        self.lib.td_engine_destroy(e)
        e2 = self.engine()
        tid_b2 = self.submit_projected(e2, self.p1_url + "/ok_new", dest_b, key="path-b", expected_sha256=sha, rep_id="rep-b", connections=4)
        done_b = self.until(e2, tid_b2, lambda s: s.state in (COMPLETED, FAILED), timeout=20)
        self.assertEqual(COMPLETED, done_b.state, done_b.message)
        self.assertEqual(sha, hashlib.sha256(dest_b.read_bytes()).hexdigest())


if __name__ == "__main__":
    unittest.main(verbosity=2)
