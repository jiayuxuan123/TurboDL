"""Same payload, warm process, same connection ceiling, external verification."""
import argparse
import contextlib
import json
from pathlib import Path
import random
import statistics
import sys
import tempfile
import threading
import time

import psutil
from next_ranges import Server, Handler, digest

REBUILD = Path(__file__).resolve().parents[2] / "engineering/rebuild/2026-11-16"
sys.path.insert(0, str(REBUILD))
from compare_local_engines import NativeProcessHost, GopeedHost, Aria2Host, ResourceSampler


class ProfileHandler(Handler):
    def do_GET(self, head=False):
        if self.server.profile == "tail":
            self.path = "/tail"
        elif self.server.profile == "latency":
            time.sleep(.08)
        super().do_GET(head=head)


def run(args):
    rows = []
    report = dict(loopback=True, input_mib=args.mib, profile=args.profile, pairs=args.pairs, rows=rows,
                  native_sha256=digest(args.native.with_name("turbodl_engine.dll")))
    refs = json.loads((REBUILD / "REFERENCES.lock.json").read_text())["references"]
    binaries = {}
    for name in ("aria2", "gopeed"):
        ref = next(x for x in refs if x["name"] == name)
        binary = next(x for x in ref["binaries"] if x["path"].endswith(name + ("c.exe" if name=="aria2" else ".exe")))
        path = args.references / name / "unpacked" / binary["path"]
        if digest(path) != binary["sha256"]:
            raise RuntimeError("Reference mismatch " + name)
        binaries[name] = path
        report[name] = [ref["tag"], binary["sha256"]]
    with tempfile.TemporaryDirectory(dir=args.output.parent) as folder, contextlib.ExitStack() as cleanup:
        folder = Path(folder).resolve()
        server = cleanup.enter_context(Server(("127.0.0.1",8845), ProfileHandler))
        server.profile = args.profile
        server.data = memoryview(random.Random(1213).randbytes(args.mib * 1024 * 1024))
        import hashlib
        sha = hashlib.sha256(server.data).hexdigest()
        threading.Thread(target=server.serve_forever, daemon=True).start()
        cleanup.callback(server.shutdown)
        hosts = {}
        for name, build in [
            ("candidate", lambda: NativeProcessHost(args.native,folder/"journal",folder/"native.log")),
            ("aria2", lambda: Aria2Host(binaries["aria2"],folder/"aria2",folder/"aria2.log")),
            ("gopeed", lambda: GopeedHost(binaries["gopeed"],folder/"gopeed",folder,folder/"gopeed.log")),
        ]:
            hosts[name] = build()
            cleanup.callback(hosts[name].close)
        order = random.Random(1213)
        for ceiling in args.connections:
            names = list(hosts) if ceiling <= 16 else ["candidate"]
            for pair in range(-1, args.pairs):
                order.shuffle(names)
                for name in names:
                    runner = hosts[name]
                    path = folder / f"f-{ceiling}-{pair}-{name}.bin"
                    url = "http://127.0.0.1:8845/" + path.name
                    proc = psutil.Process(runner.process.pid)
                    io = proc.io_counters()
                    begin = time.perf_counter()
                    try:
                        if name == "candidate":
                            stats = runner.download(url, path, -1, ceiling, "-")
                        else:
                            stats = runner.download(url, path, ceiling, ResourceSampler)
                        seconds = time.perf_counter() - begin
                        after = proc.io_counters()
                        ok = digest(path) == sha
                        row = dict(name=name, connections=ceiling, pair=pair, seconds=seconds,
                                   verified=ok, read_bytes=after.read_bytes-io.read_bytes,
                                   write_bytes=after.write_bytes-io.write_bytes, **stats)
                    except Exception as error:
                        row = dict(name=name, connections=ceiling, pair=pair, verified=False,
                                   error=str(error)[:240])
                        rows.append(row)
                        args.output.write_text(json.dumps(report, indent=2))
                        raise
                    rows.append(row)
                    args.output.write_text(json.dumps(report, indent=2))
                    if not ok:
                        raise RuntimeError("output digest mismatch")
                    path.unlink()
        for ceiling in args.connections:
            for name in hosts:
                selected = [row for row in rows if row["connections"] == ceiling and row["name"] == name and row["pair"] >= 0]
                if selected:
                    print(ceiling, name, {k:statistics.median(r[k] for r in selected)
                          for k in ["seconds","cpu_seconds","peak_rss_bytes","read_bytes","write_bytes"]})


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("--references", type=Path, required=True)
    cli.add_argument("--native", type=Path, required=True)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--mib", type=int, default=32)
    cli.add_argument("--profile", choices=["fast", "latency", "tail"], default="fast")
    cli.add_argument("--pairs", type=int, default=9)
    cli.add_argument("--connections", type=int, nargs="+", default=[8,64,256,512])
    run(cli.parse_args())
