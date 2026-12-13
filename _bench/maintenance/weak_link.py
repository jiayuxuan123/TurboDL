"""Loopback transport faults. Count overlapping Range requests at the server."""
import argparse
import asyncio
import hashlib
import json
from pathlib import Path
import random
import re
import tempfile
import time

from next_ranges import digest


class Fixture:
    def __init__(self, mode, count, data):
        self.mode, self.count, self.data = mode, count, data
        self.busy = self.peak = self.aborts = self.limited = self.requests = 0
        self.release = asyncio.Event()
        self.writers = set()

    async def handle(self, reader, writer):
        self.writers.add(writer)
        try:
            while True:
                header = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=10)
                m = re.search(rb"(?im)^range: bytes=([0-9]+)-([0-9]*)", header)
                if not m:
                    raise ValueError("Range header missing")
                start, end = int(m[1]), min(len(self.data),int(m[2])+1 if m[2] else len(self.data))
                if not 0 <= start < end:
                    raise ValueError("invalid Range request")
                self.requests += 1
                self.busy += 1
                self.peak = max(self.peak, self.busy)
                try:
                    if self.mode == "busy" and self.limited < 2 and start:
                        self.limited += 1
                        writer.write(b"HTTP/1.1 503 Busy\r\nRetry-After: 1\r\nContent-Length: 0\r\n\r\n")
                        await writer.drain()
                        continue
                    response = (f"HTTP/1.1 206 Partial Content\r\nContent-Length: {end-start}\r\n"
                                f"Content-Range: bytes {start}-{end-1}/{len(self.data)}\r\n"
                                'ETag: "fixture-v1"\r\n\r\n')
                    writer.write(response.encode())
                    await writer.drain()
                    if self.mode == "overlap":
                        if self.busy >= self.count:
                            self.release.set()
                        # Keep an independent ceiling on the fixture's wait.
                        try:
                            await asyncio.wait_for(self.release.wait(), 5)
                        except asyncio.TimeoutError:
                            self.release.set()
                    if self.mode == "drop" and self.aborts < 4 and end-start>32768:
                        self.aborts += 1
                        writer.write(self.data[start:start+32768])
                        await writer.drain()
                        return
                    for pos in range(start,end,65536):
                        if self.mode == "jitter":
                            await asyncio.sleep(.002 + ((pos // 65536) % 7)*.002)
                        writer.write(self.data[pos:min(pos+65536,end)])
                        await writer.drain()
                finally:
                    self.busy -= 1
        except (asyncio.IncompleteReadError, ConnectionError, asyncio.TimeoutError):
            pass
        finally:
            self.writers.discard(writer)
            writer.close()


async def run(args):
    data = memoryview(random.Random(1213).randbytes(64*1024*1024))
    sha = hashlib.sha256(data).hexdigest()
    rows = []
    for case,count in [("jitter",16),("drop",16),("busy",16),("overlap",512)]:
        f = Fixture(case,count,data)
        server = await asyncio.start_server(f.handle,"127.0.0.1",0,backlog=1024)
        port = server.sockets[0].getsockname()[1]
        with tempfile.TemporaryDirectory(dir=args.output.parent) as td:
            target = Path(td)/"payload.bin"
            async with server:
                started=time.monotonic()
                proc=await asyncio.create_subprocess_exec(str(args.cli),f"http://127.0.0.1:{port}/file",
                    "-o",str(target),"--allow-loopback-fixture","--connections",str(count),
                    "--window-bytes","65536","--sha256",sha,"--checkpoint-dir",td+"/checkpoints","--json","--deadline","60",
                    stdout=asyncio.subprocess.PIPE,stderr=asyncio.subprocess.PIPE)
                out,err=await proc.communicate()
                elapsed=time.monotonic()-started
                for writer in list(f.writers):
                    writer.close()
            last=json.loads(out.splitlines()[-1]) if out else {}
            verified=proc.returncode==0 and digest(target)==sha
            result=dict(case=case,ceiling=count,observed_peak=f.peak,requests=f.requests,seconds=elapsed,
                        aborted=f.aborts,limited=f.limited,verified=verified,wire=last.get("wire_bytes"),
                        error=last.get("message",err.decode(errors="replace")))
            rows.append(result)
            print(result,flush=True)
            args.output.write_text(json.dumps(rows,indent=2))
    if any(not row["verified"] for row in rows) or rows[-1]["observed_peak"]!=512:
        raise SystemExit(1)


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("--cli",type=Path,required=True)
    cli.add_argument("--output",type=Path,required=True)
    asyncio.run(run(cli.parse_args()))
