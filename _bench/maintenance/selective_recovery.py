"""Measure repair traffic using a real v0.6.0 checkpoint and one corrupt byte."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import subprocess
import tempfile
import threading
import time

from next_ranges import Server, Handler, digest


def run(args):
    block = random.Random(1213).randbytes(1024 * 1024)
    # Give every MiB its own marker so a misplaced block is detectable.
    payload = bytearray(args.mib * len(block))
    for n in range(args.mib):
        pos = n * len(block)
        payload[pos:pos + len(block)] = block
        payload[pos:pos + 8] = n.to_bytes(8, "little")
    sha = hashlib.sha256(payload).hexdigest()
    rows = []
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp, Server(("127.0.0.1", 0), Handler) as srv:
        srv.data = memoryview(payload)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        target = Path(tmp) / "test.bin"

        def transfer(label, exe):
            command = [exe, f"http://127.0.0.1:{srv.server_port}/file", "-o", target,
                       "--stable-key", "recovery-test", "--checkpoint-dir", str(Path(tmp) / "journal"),
                       "--connections", "8", "--auto-concurrency", "--sha256", sha,
                       "--allow-loopback-fixture", "--json"]
            start = time.perf_counter()
            proc = subprocess.run(command, capture_output=True, timeout=180)
            elapsed = time.perf_counter() - start
            if not proc.stdout:
                raise RuntimeError(proc.stderr.decode(errors="replace"))
            last = json.loads(proc.stdout.splitlines()[-1])
            row = dict(stage=label, seconds=elapsed, exit=proc.returncode, correct=digest(target) == sha,
                       library_sha256=digest(exe.with_name("turbodl_engine.dll")), snapshot=last)
            rows.append(row)
            args.output.write_text(json.dumps(rows, indent=2))
            print(label, proc.returncode, last["wire_bytes"], row["correct"], flush=True)
            return row

        try:
            first = transfer("release_download", args.release)
            if first["exit"] or not first["correct"]:
                raise RuntimeError("reference download failed")
            with target.open("r+b") as f:
                offset = len(payload) // 2 + 123
                f.seek(offset)
                f.write(bytes([payload[offset] ^ 1]))
            old = transfer("release_resume", args.release)
            if not old["exit"] or old["snapshot"]["error_code"] != 4:
                raise RuntimeError("unexpected baseline recovery result")
            new = transfer("candidate_resume", args.candidate)
            s = new["snapshot"]
            if (new["exit"] or not new["correct"] or not 0 < s["wire_bytes"] <= len(block)
                    or s["wire_bytes"] != s["invalidated_bytes"]
                    or s["reused_bytes"] + s["wire_bytes"] != len(payload)):
                raise RuntimeError("selective repair did not meet byte and integrity requirements")
            reopened = transfer("candidate_reopen", args.candidate)
            if reopened["exit"] or not reopened["correct"] or reopened["snapshot"]["wire_bytes"]:
                raise RuntimeError("reopening a repaired file triggered another transfer")
        finally:
            srv.shutdown()


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("--release", type=Path, required=True)
    cli.add_argument("--candidate", type=Path, required=True)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--mib", type=int, default=1152)
    run(cli.parse_args())
