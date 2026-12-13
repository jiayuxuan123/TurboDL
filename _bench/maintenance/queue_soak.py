"""Run repeated bounded 1000-job queues with a single native engine and fixture."""
import argparse
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import time

from next_ranges import Server, Handler, digest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "native/engine/tests"))
from test_engine import ABI, COMPLETED, FAILED, CANCELLED, Event, Options, Resources, TaskOptions, load


def check(status):
    if status:
        raise RuntimeError(f"native call failed: {status}")


def sample(lib):
    metrics = Resources(C.sizeof(Resources), ABI)
    check(lib.td_engine_resources(C.byref(metrics)))
    return {k: getattr(metrics, k) for k, _ in metrics._fields_[2:]}


def cycle(lib, engine, url, directory, expected, jobs):
    waiting = {}
    submitted = completed = 0
    events = (Event * 128)()
    last = time.monotonic()
    while completed < jobs:
        while submitted < jobs and len(waiting) < 32:
            key = f"job-{submitted}"
            path = directory / (key + ".bin")
            opts = TaskOptions(C.sizeof(TaskOptions), ABI, url, str(path).encode(), key.encode(),
                               expected.encode(), None, 0, 4, 262144, 3000, 5000)
            task = C.c_uint64()
            check(lib.td_task_submit(engine, C.byref(opts), C.byref(task)))
            waiting[task.value] = path
            submitted += 1
        count = C.c_uint32()
        check(lib.td_engine_wait(engine, events, len(events), C.byref(count), 500))
        for event in events[:count.value]:
            snap = event.snapshot
            if snap.state in (FAILED, CANCELLED):
                raise RuntimeError((snap.task_id, snap.error, snap.message))
            if snap.state == COMPLETED:
                path = waiting.pop(snap.task_id)
                if digest(path) != expected:
                    raise RuntimeError(f"bad bytes in {path}")
                check(lib.td_task_forget(engine, snap.task_id))
                completed += 1
                last = time.monotonic()
        if time.monotonic() - last > 30:
            raise TimeoutError(f"no completions after {completed} jobs")
    return completed


def run(args):
    os.environ["TD_ENGINE_LIBRARY"] = str(args.library.resolve())
    lib = load()
    end = time.monotonic() + args.hours * 3600
    with tempfile.TemporaryDirectory(dir=args.output.parent) as td, Server(("127.0.0.1", 0), Handler) as srv:
        server_thread = threading.Thread(target=srv.serve_forever, daemon=True)
        server_thread.start()
        srv.data = memoryview(hashlib.shake_256(b"bounded-queue").digest(64 * 1024))
        sha = hashlib.sha256(srv.data).hexdigest()
        url = f"http://127.0.0.1:{srv.server_port}/file".encode()
        engine = C.c_void_p()
        opts = Options(C.sizeof(Options), ABI, str(Path(td) / "journal").encode(), 8, 32, 32 << 20, 1, 0)
        check(lib.td_engine_create(C.byref(opts), C.byref(engine)))
        try:
            with args.output.open("x") as report:
                index = 0
                while index == 0 or time.monotonic() < end:
                    before = time.monotonic()
                    done = cycle(lib, engine, url, Path(td), sha, args.jobs)
                    usage = sample(lib)
                    row = dict(cycle=index, jobs=done, seconds=time.monotonic()-before, resources=usage)
                    print(json.dumps(row), file=report, flush=True)
                    if any(usage.values()):
                        raise RuntimeError(f"resources held after queue drained: {usage}")
                    index += 1
                    if args.hours:
                        time.sleep(min(10, max(0, end-time.monotonic())))
        finally:
            check(lib.td_engine_destroy(engine))
            srv.shutdown()
        if any(sample(lib).values()):
            raise RuntimeError("engine leaked resources after destruction")


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("--library", type=Path, required=True)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--jobs", type=int, default=1000)
    cli.add_argument("--hours", type=float, default=0)
    run(cli.parse_args())
