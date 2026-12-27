"""Loopback only. Compare native CLIs with the same HTTPS redirect and Range faults."""
import sys
import argparse, asyncio, hashlib, json, re, ssl, tempfile, time
from pathlib import Path
from test_http_versions import certificate

async def trial(exe, mode, slots, size, tls):
    data = memoryview(hashlib.shake_256(b'local-only').digest(size))
    calls, clients = [], set()
    active = peak = 0
    all_ready = asyncio.Event()
    async def serve(reader, writer):
        nonlocal active, peak
        clients.add(asyncio.current_task())
        try:
            while True:
                headers = await reader.readuntil(b'\r\n\r\n')
                if headers.startswith(b'GET /redirect '):
                    writer.write(b'HTTP/1.1 302 Found\r\nLocation: /data\r\nContent-Length: 0\r\n\r\n')
                    await writer.drain()
                    continue
                match = re.search(rb'(?i)Range: bytes=(\d+)-(\d*)', headers)
                start = int(match[1])
                end = min(size, int(match[2]) + 1 if match[2] else size)
                seq = len(calls)
                calls.append(start)
                fault = 0 < seq < slots and seq % 8 == 1
                active += 1
                peak = max(peak, active)
                try:
                    await asyncio.sleep(.035)
                    if fault and mode in ('403','404','503'):
                        writer.write(f'HTTP/1.1 {mode} Error\r\nContent-Length: 0\r\n\r\n'.encode())
                        await writer.drain()
                        continue
                    if fault and mode == 'hang':
                        await asyncio.sleep(14)
                    writer.write(f'HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {start}-{end-1}/{size}\r\nContent-Length: {end-start}\r\n\r\n'.encode())
                    if mode == 'hold':
                        await writer.drain()
                        if active == slots:
                            all_ready.set()
                        await asyncio.wait_for(all_ready.wait(), 13)
                    if mode == 'queued' and seq > 2:
                        await asyncio.sleep(3.3)
                    for i in range(start,end,16384):
                        if i > start and mode in ('mixed','even'):
                            await asyncio.sleep(.45 if fault and mode == 'mixed' else .035)
                        writer.write(data[i:min(end,i+16384)])
                        await writer.drain()
                finally:
                    active -= 1
        except (OSError, asyncio.IncompleteReadError):
            pass
        finally:
            writer.close()
            clients.discard(asyncio.current_task())

    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)/'out'
        ca,key = certificate(Path(tmp))
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(ca,key)
        async with await asyncio.start_server(serve,'127.0.0.1',0,backlog=1024,ssl=ctx if tls else None) as server:
            url = ('https' if tls else 'http') + '://127.0.0.1:%d/redirect' % server.sockets[0].getsockname()[1]
            if not tls:
                url = url.replace('/redirect','/data')
            begin = time.perf_counter()
            proc = await asyncio.create_subprocess_exec(exe,url,'-o',str(out),'--allow-loopback-fixture','--http-policy','http1',
                '--ca-bundle',str(ca),'--connections',str(slots),'--window-bytes','16777216','--read-timeout-ms','10000',
                '--retry','2','--deadline','18','--json',stdout=asyncio.subprocess.PIPE,stderr=asyncio.subprocess.PIPE)
            stdout,err = await proc.communicate()
            elapsed = time.perf_counter()-begin
            pending=list(clients)
            for task in pending: task.cancel()
            await asyncio.gather(*pending,return_exceptions=True)
            events=[json.loads(s) for s in stdout.splitlines()]
            final=events[-1]
            ok=proc.returncode==0 and hashlib.sha256(data).digest()==hashlib.sha256(out.read_bytes()).digest()
            return dict(exe=exe,engine_sha256=hashlib.sha256((Path(exe).parent / ('turbodl_engine.dll' if sys.platform=='win32' else 'libturbodl_engine.so')).read_bytes()).hexdigest(),mode=mode,slots=slots,size=size,tls=tls,ok=ok,seconds=round(elapsed,3),
                        new_connections=final.get('new_connections'),first_us=final.get('task_first_byte_us'),mib_s=round(size/1048576/elapsed,2) if ok else None,peak=peak,peak_requests=final.get('peak_active_requests'),peak_connections=final.get('peak_connections'),requests=len(calls),
                        err=final['error_code'],bytes=final['wire_bytes'],tails=final.get('tail_handoffs'),
                        progress=[(e['elapsed_ms'],e['downloaded_bytes'],e['active_requests']) for e in events])
async def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('out')
    parser.add_argument('exe',nargs='+')
    parser.add_argument('--cases',nargs='+',default=['403:64:32','404:64:32','hang:64:32','queued:64:32','mixed:512:155','even:512:60','fast:512:32'])
    parser.add_argument('--rounds',type=int,default=1)
    args=parser.parse_args()
    with open(args.out,'x',encoding='utf8') as log:
        for r in range(args.rounds):
            for case in args.cases:
                mode,c,m=case.split(':')
                for exe in (args.exe[::-1] if r%2 else args.exe):
                    result=await trial(exe,mode.removeprefix('http-'),int(c),int(float(m)*1048576),not mode.startswith('http-'))
                    print(json.dumps(result),file=log,flush=True)
                    print(case,exe,result['ok'],result['seconds'],result['peak'],result['requests'],result['err'],flush=True)

if __name__=='__main__':
    asyncio.run(main())
