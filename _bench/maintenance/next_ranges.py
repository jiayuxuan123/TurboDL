"""Isolated loopback comparison. All engines write the same bytes to a fresh path.
Use --release-zip with the published digest, not an old build directory.
"""
import argparse
import hashlib
import http.server
import json
from pathlib import Path
import random
import re
import statistics
import subprocess
import tempfile
import threading
import time
import zipfile


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


class Server(http.server.ThreadingHTTPServer):
    request_queue_size = 512
    daemon_threads = True


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def handle(self):
        try:
            super().handle()
        except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
            pass  # a client may detach a shortened range

    def log_message(self, *args):
        pass

    def do_HEAD(self):
        self.do_GET(head=True)

    def do_GET(self, head=False):
        data = self.server.data
        size = len(data)
        lo, hi = 0, size - 1
        part = self.headers.get("Range")
        if part:
            m = re.fullmatch(r"bytes=([0-9]+)-([0-9]*)", part)
            if not m or int(m[1]) >= size:
                self.send_error(416)
                return
            lo = int(m[1])
            hi = min(hi, int(m[2] or hi))
        self.send_response(206 if part else 200)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("ETag", '"next-ranges-v1"')
        self.send_header("Content-Length", str(hi - lo + 1))
        if part:
            self.send_header("Content-Range", f"bytes {lo}-{hi}/{size}")
        self.end_headers()
        if head:
            return
        try:
            if self.path == "/tail" and lo == 0:
                # Hold the first response to 1 MiB/s. Its assigned range
                # depends solely on each engine's normal scheduling decisions.
                for i in range(lo, hi + 1, 16384):
                    self.wfile.write(data[i:min(i + 16384, hi + 1)])
                    time.sleep(1 / 64)
            else:
                self.wfile.write(data[lo:hi+1])
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass


def summarize(rows):
    summary = {}
    for case in sorted({r["case"] for r in rows}):
        group = [r for r in rows if r["case"] == case]
        times = {}
        for row in group:
            times.setdefault(row["engine"], {})[row["pair"]] = row["seconds"]
        stats = {"failures": sum(not row["correct"] for row in group)}
        summary[case] = stats
        if stats["failures"]:
            continue
        stats["median_seconds"] = {name: statistics.median(t.values()) for name, t in times.items()}
        candidate = times["candidate"]
        for name, reference in times.items():
            if name == "candidate":
                continue
            if reference.keys() != candidate.keys():
                raise ValueError("missing paired result")
            ratios = [candidate[k] / reference[k] for k in candidate]
            rng = random.Random(1213)
            samples = sorted(statistics.median(rng.choices(ratios, k=len(ratios))) for _ in range(10000))
            stats["vs_" + name] = {"median_time_ratio": statistics.median(ratios),
                                 "bootstrap_95": [samples[249], samples[9749]]}
    return summary


def run(args, tmp):
    release = json.loads((Path(__file__).resolve().parents[2] / "website/data/releases.json").read_text(encoding="utf8"))
    assets = [v for v in [release["latest"], *release.get("releases", [])] if v["tag"] == "v0.6.0"]
    expected = next(a["sha256"] for a in assets[0]["assets"] if a["name"].endswith("polyglot-local.zip"))
    if digest(args.release_zip) != expected:
        raise ValueError("v0.6.0 release ZIP checksum mismatch")
    with zipfile.ZipFile(args.release_zip) as z:
        for item in z.namelist():
            if item.startswith("platforms/windows-x86_64/"):
                z.extract(item, tmp)
    bins = {"release": tmp / "platforms/windows-x86_64/tdl-vnext.exe", "candidate": args.candidate}
    if args.aria2:
        bins["aria2"] = args.aria2
    data = random.Random(1213).randbytes(args.mib * 1024 * 1024)
    expected_file = hashlib.sha256(data).hexdigest()
    rng = random.Random(1213)
    rows = []
    with Server(("127.0.0.1", 0), Handler) as server:
        server.data = memoryview(data)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        for case in args.cases:
            for pair in range(args.pairs):
                names = list(bins)
                rng.shuffle(names)
                for name in names:
                    url = f"http://127.0.0.1:{server.server_port}/{case}"
                    with tempfile.TemporaryDirectory(dir=tmp) as td:
                        out = Path(td) / "payload.bin"
                        c = str(args.connections)
                        if name == "aria2":
                            cmd = [bins[name], "--no-conf=true", "--file-allocation=none", "--min-split-size=1M",
                                   "--split="+c, "--max-connection-per-server="+c, "--dir="+td,
                                   "--out="+out.name, "--checksum=sha-256="+expected_file, url]
                        else:
                            cmd = [bins[name], url, "-o", out, "--checkpoint-dir", td+"/state",
                                   "--sha256", expected_file, "--connections", c, "--allow-loopback-fixture", "--json"]
                            if args.auto:
                                cmd.append("--auto-concurrency")
                        start = time.perf_counter()
                        try:
                            result = subprocess.run(cmd, capture_output=True, timeout=60)
                            seconds = time.perf_counter() - start
                            ok = result.returncode == 0 and out.is_file() and digest(out) == expected_file
                            detail = json.loads(result.stdout.splitlines()[-1]) if ok and name != "aria2" else {}
                        except subprocess.TimeoutExpired:
                            seconds, ok, detail = 60, False, {}
                        row = dict(case=case, pair=pair, engine=name, seconds=seconds, correct=ok,
                                   requests=detail.get("requests"), wire=detail.get("wire_bytes"),
                                   handoffs=detail.get("tail_handoffs"))
                        rows.append(row)
                        print(json.dumps(row), flush=True)
                        args.output.write_text(json.dumps(dict(
                            loopback=True, release_sha256=expected, candidate_library_sha256=digest(args.candidate.with_name("turbodl_engine.dll")),
                            mib=args.mib, connections=args.connections, auto=args.auto, rows=rows), indent=2))
        server.shutdown()
    report = json.loads(args.output.read_text())
    report["summary"] = summarize(rows)
    report["executable_sha256"] = {key: digest(value) for key, value in bins.items()}
    args.output.write_text(json.dumps(report, indent=2))
    for case in args.cases:
        for name in bins:
            times = [r["seconds"] for r in rows if r["case"] == case and r["engine"] == name and r["correct"]]
            print(case, name, len(times), statistics.median(times) if times else "failed")
    return int(any(not r["correct"] for r in rows))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--release-zip", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--aria2", type=Path)
    parser.add_argument("--mib", type=int, default=32)
    parser.add_argument("--pairs", type=int, default=9)
    parser.add_argument("--connections", type=int, default=8)
    parser.add_argument("--auto", action="store_true")
    parser.add_argument("--cases", nargs="+", choices=["fast", "tail"], default=["fast", "tail"])
    args = parser.parse_args()
    if not 1 <= args.connections <= (16 if args.aria2 else 512) or args.pairs < 1 or args.mib < 1:
        parser.error("use positive sample counts, file sizes and supported common connection limits")
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        raise SystemExit(run(args, Path(tmp)))
