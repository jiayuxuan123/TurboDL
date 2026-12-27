"""Black-box C ABI tests. Only local fixtures; never public throughput evidence."""
import ctypes as C
import hashlib
import http.server
import json
import os
import sqlite3
from contextlib import closing
from pathlib import Path
import tempfile
import subprocess
import sys
import shutil
import threading
import time
import unittest

ABI=1
QUEUED,PROBING,TRANSFERRING,PAUSING,PAUSED,VERIFYING,COMPLETED,FAILED,CANCELLED=range(9)
DATA=hashlib.shake_256(b'TurboDL-independent-fixture-20261116').digest(2*1024*1024+73)

class Options(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32),('checkpoint_directory',C.c_char_p),('max_active_tasks',C.c_uint32),('max_total_connections',C.c_uint32),('buffer_budget_bytes',C.c_uint64),('flags',C.c_uint32),('reserved',C.c_uint32)]
class Header(C.Structure):
    _fields_=[('name',C.c_char_p),('value',C.c_char_p)]
class TaskOptions(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32),('url',C.c_char_p),('destination',C.c_char_p),('stable_key',C.c_char_p),('expected_sha256',C.c_char_p),('headers',C.POINTER(Header)),('header_count',C.c_uint32),('connections',C.c_uint32),('request_window_bytes',C.c_uint64),('connect_timeout_ms',C.c_uint32),('read_timeout_ms',C.c_uint32)]
class NetworkOptions(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32)]+[(name,C.c_char_p) for name in ['username','password','proxy','ca_bundle','ssh_known_hosts','ssh_public_key','ssh_private_key','doh_url']]+[('http_version',C.c_uint32),('reserved',C.c_uint32)]
class Policy(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32),('retry_count',C.c_uint32),('max_connections_per_host',C.c_uint32),('cooldown_group',C.c_char_p)]
class ExtendedOptions(C.Structure):
    _fields_=TaskOptions._fields_+[('network',C.POINTER(NetworkOptions)),('policy',C.POINTER(Policy))]
class RequestSlice(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32),('offset',C.c_uint64),('length',C.c_uint64)]
class ProjectedOptions(C.Structure):
    _fields_=ExtendedOptions._fields_+[('slice',C.POINTER(RequestSlice)),('maximum_response_bytes',C.c_uint64),('representation_id',C.c_char_p)]
class SourceOptions(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32),('url',C.c_char_p),('headers',C.POINTER(Header)),('header_count',C.c_uint32),('reserved',C.c_uint32)]
class Snapshot(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32),('task_id',C.c_uint64),('generation',C.c_uint64),('state',C.c_uint32),('error',C.c_uint32),('downloaded_bytes',C.c_uint64),('durable_bytes',C.c_uint64),('wire_bytes',C.c_uint64),('total_bytes',C.c_int64),('request_count',C.c_uint64),('active_requests',C.c_uint32),('peak_active_requests',C.c_uint32),('http_status',C.c_uint32),('reserved',C.c_uint32),('sha256',C.c_char*65),('message',C.c_char*192)]
class Event(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32),('sequence',C.c_uint64),('kind',C.c_uint32),('reserved',C.c_uint32),('snapshot',Snapshot)]
class Resources(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32)]+[(name,C.c_uint64) for name in ['tasks','connections','buffers','external_transfers','queued_tasks']]
class HttpMetrics(C.Structure):
    _fields_=[('struct_size',C.c_uint32),('abi_version',C.c_uint32)]+[(name,C.c_uint64) for name in ['finished_requests','new_connections','dns_us','connect_us','tls_us','request_first_byte_us','task_first_byte_us']]+[(name,C.c_uint32) for name in ['versions','active_streams','active_connections','peak_connections']]

def load():
    lib=C.CDLL(os.environ['TD_ENGINE_LIBRARY'])
    lib.td_engine_create.argtypes=[C.POINTER(Options),C.POINTER(C.c_void_p)]
    lib.td_engine_destroy.argtypes=[C.c_void_p]
    lib.td_engine_set_speed_limit.argtypes=[C.c_void_p,C.c_uint64]
    lib.td_task_set_speed_limit.argtypes=[C.c_void_p,C.c_uint64,C.c_uint64]
    lib.td_task_submit.argtypes=[C.c_void_p,C.POINTER(TaskOptions),C.POINTER(C.c_uint64)]
    lib.td_task_query.argtypes=[C.c_void_p,C.c_uint64,C.POINTER(Snapshot)]
    lib.td_task_control.argtypes=[C.c_void_p,C.c_uint64,C.c_uint32]
    lib.td_task_forget.argtypes=[C.c_void_p,C.c_uint64]
    lib.td_task_replace_source.argtypes=[C.c_void_p,C.c_uint64,C.POINTER(SourceOptions)]
    lib.td_engine_network_changed.argtypes=[C.c_void_p]
    lib.td_engine_wait.argtypes=[C.c_void_p,C.POINTER(Event),C.c_uint32,C.POINTER(C.c_uint32),C.c_uint32]
    lib.td_engine_poll.argtypes=[C.c_void_p,C.POINTER(Event),C.c_uint32,C.POINTER(C.c_uint32)]
    lib.td_engine_capabilities.restype=C.c_char_p
    lib.td_engine_resources.argtypes=[C.POINTER(Resources)]
    lib.td_task_http_metrics.argtypes=[C.c_void_p,C.c_uint64,C.POINTER(HttpMetrics)]
    return lib

class Fixture(http.server.BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    requests=[]
    lock=threading.Lock()
    active=0
    peak=0
    short_reads=0
    short_read_end=0
    def log_message(self,*args):pass
    def handle(self):
        try:super().handle()
        except (ConnectionResetError,ConnectionAbortedError,BrokenPipeError):pass
    def do_GET(self):
        with self.lock:
            type(self).active+=1;type(self).peak=max(type(self).peak,type(self).active)
        try:self.serve_get()
        finally:
            with self.lock:type(self).active-=1
    def serve_get(self):
        with self.lock:self.requests.append((self.path,self.headers.get('Range'),self.headers.get('If-Range'),self.headers.get('Authorization')))
        if self.path=='/waiting-headers' and not self.server.waiting_headers.is_set():
            self.server.waiting_headers.set()
            self.server.release_headers.wait(10)
            self.close_connection=True
            return
        if self.path=='/empty':
            self.send_response(416);self.send_header('Content-Range','bytes */0');self.send_header('Content-Length','5');self.end_headers()
            try:self.wfile.write(b'empty')
            except (ConnectionError,OSError):pass
            return
        if self.path in ('/chunked','/chunked-empty'):
            self.send_response(200);self.send_header('Transfer-Encoding','chunked');self.end_headers()
            payload=DATA if self.path=='/chunked' else b''
            try:
                for i in range(0,len(payload),8192):
                    part=payload[i:i+8192];self.wfile.write(f'{len(part):x}\r\n'.encode()+part+b'\r\n')
                self.wfile.write(b'0\r\n\r\n');self.wfile.flush()
            except (ConnectionError,OSError):pass
            return
        if self.path=='/stall':
            time.sleep(3)
        if self.path=='/limited':
            self.send_response(429);self.send_header('Content-Length','0');self.send_header('Retry-After','300');self.end_headers();return
        if self.path=='/always-503':
            self.send_response(503);self.send_header('Content-Length','0');self.end_headers();return
        if self.path=='/limited-once':
            with self.lock:first=sum(1 for row in self.requests if row[0]==self.path)==1
            if first:
                self.send_response(429);self.send_header('Content-Length','0');self.end_headers();return
        if self.path=='/expired':
            self.send_response(403);self.send_header('Content-Length','0');self.end_headers();return
        if self.path in ('/redirect','/redirect-loop'):
            self.send_response(302);self.send_header('Content-Length','0');self.send_header('Location','/file');self.end_headers();return
        payload=DATA
        if self.path=='/small-slow-first':payload=DATA[:49152]
        if self.path=='/ed2k-abc':payload=b'abc'
        if self.path=='/changing-validator':payload=DATA[:512*1024]
        if self.path in ('/wide-range','/uniform-tail','/quark-throttle','/recover-503','/dual-tail-crawl','/per-conn-4','/mixed-tail'):payload=self.server.wide_payload
        etag='"fixture-v1"'
        if self.path=='/changed':payload=bytes(b^0x5a for b in DATA);etag='"fixture-v2"'
        if self.path=='/flaky-origin' and getattr(self.server,'corrupt_origin',False):
            buf=bytearray(payload);buf[len(buf)//2]^=1;payload=bytes(buf)
        request_range=self.headers.get('Range')
        start,end=0,len(payload)-1
        if request_range:
            raw=request_range.removeprefix('bytes=');a,b=raw.split('-');start=int(a);end=min(int(b) if b else end,end)
        ranged=bool(request_range) and self.path!='/ignore-range'
        if not ranged:start=0;end=len(payload)-1
        if self.path=='/bad-range' and ranged:start+=1
        if self.path=='/changing-validator' and start>0:etag='"fixture-v2"'
        if start>=len(payload):
            self.send_response(416);self.send_header('Content-Length','0');self.end_headers();return
        body=payload[start:end+1]
        if self.path.startswith('/range-fault/') and start:
            mode = self.path.split('/')[-1]
            with self.lock:
                attempts = self.server.range_attempts
                attempts[start] = attempts.get(start, 0) + 1
                affected = list(attempts).index(start) < 4
                first = attempts[start] == 1
            if affected and (first or mode.startswith('always')):
                if mode == 'hang':
                    self.server.release_peer.wait(10)
                    self.close_connection = True
                    return
                self.send_response(int(mode[-3:]))
                self.send_header('Content-Length', '0')
                self.end_headers()
                return
        waiting = self.path in ('/peer-before-headers','/peer-before-body') and start==262144
        if waiting:
            with self.lock:
                waiting = not self.server.waiting_peer.is_set()
                self.server.waiting_peer.set()
            if waiting and self.path=='/peer-before-headers':
                self.server.release_peer.wait(9)
                self.close_connection=True
                return
        if self.path=='/burst-503' and start>0:
            with self.lock:
                reject=self.server.burst_503_count<self.server.burst_503.parties
                if reject:self.server.burst_503_count+=1
            if reject:
                self.server.burst_503.wait()
                self.send_response(503);self.send_header('Content-Length','0');self.end_headers();return
        if self.path=='/disconnect-always':
            self.close_connection=True;return
        if self.path=='/disconnect-once' and len(body)>32768:
            with self.lock:
                tries=self.server.disconnect_attempts.get(start,0)
                self.server.disconnect_attempts[start]=tries+1
            if tries==0:
                self.close_connection=True;return
        if self.path=='/transient-416' and ranged and start>0:
            with self.lock:
                inj=getattr(self.server,'transient_416_injected',0)
                if inj<1:self.server.transient_416_injected=inj+1
            if inj<1:
                self.send_response(416);self.send_header('Content-Range',f'bytes */{len(payload)}');self.send_header('Content-Length','0');self.end_headers();return
        if self.path=='/recover-503' and start>0:
            with self.lock:
                reject=self.server.recover_503_count<self.server.recover_503_limit
                if reject:self.server.recover_503_count+=1
            if reject:
                self.send_response(503);self.send_header('Content-Length','0');self.end_headers();return
        straggler=False
        quark_throttled=False
        if self.path=='/straggler' and len(body)>32768:
            with self.lock:
                if not hasattr(self.server,'straggler_socket'):self.server.straggler_socket=self.client_address
                straggler=self.server.straggler_socket==self.client_address
        if self.path=='/quark-throttle' and start>0 and len(body)>=65536:
            with self.lock:
                if not hasattr(self.server,'quark_throttled_socket'):
                    self.server.quark_throttled_socket=self.client_address
                quark_throttled=self.server.quark_throttled_socket==self.client_address
        if self.path=='/dual-tail-crawl' and start>0 and len(body)>=65536:
            with self.lock:
                sockets=getattr(self.server,'dual_crawl_sockets',None)
                if sockets is None:
                    sockets=set();self.server.dual_crawl_sockets=sockets
                if len(sockets)<2 and start>=len(payload)//2:
                    sockets.add(self.client_address)
                quark_throttled=self.client_address in sockets
        self.send_response(206 if ranged else 200)
        self.send_header('Content-Length',str(len(body)))
        self.send_header('Accept-Ranges','bytes')
        if self.path!='/no-validator':self.send_header('ETag',etag)
        if ranged:self.send_header('Content-Range',f'bytes {start}-{end}/{len(payload)}')
        self.end_headers()
        try:
            if waiting:
                self.server.release_peer.wait(9)
                self.close_connection=True
                return
            if self.path=='/silent-with-active-peer':
                if start==0:
                    self.wfile.write(body[:65536])
                    self.wfile.flush()
                    self.server.silent_peer_release.wait(12)
                    self.close_connection=True
                    return
                if start==65536:
                    self.server.silent_peer_reclaimed.set()
                elif start==262144:
                    # Keep streaming steadily without completing until the stalled peer is reclaimed.
                    pos=0
                    while pos<len(body):
                        step=4096 if not self.server.silent_peer_reclaimed.is_set() else 65536
                        self.wfile.write(body[pos:pos+step])
                        self.wfile.flush()
                        pos+=step
                        if not self.server.silent_peer_reclaimed.is_set():
                            time.sleep(.18)
                    return
            if self.path=='/all-stalled':
                with self.lock:
                    attempt=self.server.all_stalled_attempts.get(start,0)+1
                    self.server.all_stalled_attempts[start]=attempt
                if attempt==1 and start in (0,262144):
                    self.wfile.write(body[:32768])
                    self.wfile.flush()
                    self.server.all_stalled_release.wait(12)
                    self.close_connection=True
                    return
            if self.path=='/silent-range' and start==0:
                self.wfile.write(body[:65536])
                self.wfile.flush()
                self.server.silent_range_release.wait(12)
                self.close_connection=True
                return
            if self.path=='/silent-mid-transfer':
                if start==0:
                    self.wfile.write(body[:65536])
                    self.wfile.flush()
                    self.server.silent_mid_release.wait(12)
                    self.close_connection=True
                    return
                if start==65536:
                    self.server.silent_mid_reclaimed.set()
                elif start>262144:
                    self.wfile.write(body[:65536])
                    self.wfile.flush()
                    self.server.silent_mid_reclaimed.wait(6)
                    self.wfile.write(body[65536:])
                    self.wfile.flush()
                    return
            if self.path=='/wide-range':
                with self.lock:
                    if type(self).active>=48:self.server.wide_ready.set()
                self.server.wide_ready.wait(1)
            if self.path=='/retry-isolation':
                if start==0:
                    self.server.healthy_range_started.wait(1.5)
                elif start==262144:
                    with self.lock:
                        self.server.isolated_attempts+=1
                        first=self.server.isolated_attempts==1
                    if first:
                        self.close_connection=True
                        return
                else:
                    self.server.healthy_range_started.set()
            if self.path in ('/header-gate','/changing-validator'):
                self.wfile.flush()
                if start==0:self.server.header_peer_released=self.server.header_peer.wait(.4)
                else:self.server.header_peer.set()
            if self.path=='/short-always' and len(body)>32768:
                self.wfile.write(body[:32768]);self.wfile.flush();self.close_connection=True;return
            if self.path=='/short-once' and len(body)>32768:
                with self.lock:
                    short=type(self).short_reads==0
                    type(self).short_reads+=1
                if short:
                    type(self).short_read_end=start+32768
                    self.wfile.write(body[:32768]);self.wfile.flush();self.close_connection=True;return
            slow_first=self.path=='/small-slow-first' and start==0
            chunk=1024 if slow_first else 8192
            for i in range(0,len(body),chunk):
                self.wfile.write(body[i:i+chunk]);self.wfile.flush()
                if slow_first:time.sleep(.03)
                if straggler:time.sleep(.025)
                if self.path=='/uniform-tail':
                    # Near-uniform per-connection pacing (slow tail is only ~1.33x slower,
                    # below the old 1.5x cutoff) to verify idle peers still split it.
                    time.sleep(.024 if start>=(len(payload)//2) else .018)
                if quark_throttled:
                    # Simulate Quark burst-then-throttle: first 64 KB fast, then crawl at ~8 KB/s
                    if i>=65536:time.sleep(1.0)
                if self.path=='/recover-503':
                    time.sleep(.006)
                if self.path=='/per-conn-4':
                    time.sleep(.0015)
                if self.path=='/mixed-tail':
                    time.sleep(.05 if start==65536 else .011)
                if self.path in ('/slow','/changed','/no-validator','/sparse','/short-once','/burst-503','/transient-416'):
                    time.sleep(.012 if self.path=='/sparse' and start==0 else .004)
        except (BrokenPipeError,ConnectionResetError,ConnectionAbortedError):pass

class RangeFixtureServer(http.server.ThreadingHTTPServer):
    # Apply the backlog on the first listen. Repeating listen after activation
    # can leave Windows using the default five-entry queue during a burst.
    request_queue_size = 128

class EngineCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lib=load()
        cls.next_port=8791
    def setUp(self):
        while True:
            if self.next_port>8990:raise RuntimeError('local fixture port range exhausted')
            port=type(self).next_port;type(self).next_port+=1
            try:self.server=RangeFixtureServer(('127.0.0.1',port),Fixture);break
            except OSError:continue
        self.server.daemon_threads=True
        self.thread=threading.Thread(target=self.server.serve_forever,daemon=True);self.thread.start()
        self.url=f'http://127.0.0.1:{self.server.server_port}'
        self.temp=tempfile.TemporaryDirectory(prefix='turbodl-native-')
        self.path=Path(self.temp.name);self.engines=[]
        with Fixture.lock:Fixture.requests.clear();Fixture.peak=Fixture.active;Fixture.short_reads=0;Fixture.short_read_end=0
    def tearDown(self):
        for handle in self.engines:self.assertEqual(0,self.lib.td_engine_destroy(handle))
        resources=self.resources()
        self.assertEqual(
            (0,0,0,0,0),
            (resources.tasks,resources.connections,resources.buffers,
             resources.external_transfers,resources.queued_tasks),
            'engine destruction left process-wide resources behind')
        self.server.shutdown();self.server.server_close();self.thread.join(2)
        self.temp.cleanup()
    def engine(self,slots=2,connections=4,buffers=8*1024*1024):
        opts=Options(C.sizeof(Options),ABI,os.fsencode(self.path/'journal'),slots,connections,buffers,1,0)
        handle=C.c_void_p();self.assertEqual(0,self.lib.td_engine_create(C.byref(opts),C.byref(handle)));self.engines.append(handle);return handle
    def submit(self,e,path='/file',key='task',sha=True,connections=1,read_timeout_ms=1500):
        o=TaskOptions(C.sizeof(TaskOptions),ABI,(self.url+path).encode(),str(self.path/(key+'.bin')).encode(),key.encode(),hashlib.sha256(DATA).hexdigest().encode() if sha else None,None,0,connections,256*1024,1000,read_timeout_ms)
        # Independent fixture services can reuse a port after teardown. Their
        # caller scopes must not inherit another test's intentional 5-min wait.
        if path.startswith('/limited'):
            policy=Policy(C.sizeof(Policy),ABI,3,512,self.path.name.encode())
            extended=ExtendedOptions();C.memmove(C.byref(extended),C.byref(o),C.sizeof(o));extended.struct_size=C.sizeof(extended);extended.policy=C.pointer(policy)
            tid=C.c_uint64();self.assertEqual(0,self.lib.td_task_submit(e,C.cast(C.byref(extended),C.POINTER(TaskOptions)),C.byref(tid)));return tid.value
        tid=C.c_uint64();self.assertEqual(0,self.lib.td_task_submit(e,C.byref(o),C.byref(tid)));return tid.value
    def query(self,e,t):
        s=Snapshot();s.struct_size=C.sizeof(s);s.abi_version=ABI
        self.assertEqual(0,self.lib.td_task_query(e,t,C.byref(s)));return s
    def resources(self):
        s=Resources();s.struct_size=C.sizeof(s);s.abi_version=ABI
        self.assertEqual(0,self.lib.td_engine_resources(C.byref(s)));return s
    def until(self,e,t,predicate,timeout=8):
        deadline=time.monotonic()+timeout
        while time.monotonic()<deadline:
            s=self.query(e,t)
            if predicate(s):return s
            time.sleep(.005)
        self.fail(f'task did not settle: state={s.state} error={s.error} message={s.message!r}')

class NativeEngineTests(EngineCase):
    def test_event_wait_times_out_then_drains_terminal_event(self):
        e=self.engine()
        events=(Event*16)()
        count=C.c_uint32(99)
        self.assertEqual(0,self.lib.td_engine_wait(e,events,16,C.byref(count),5))
        self.assertEqual(0,count.value)
        task=self.submit(e)
        deadline=time.monotonic()+8
        while time.monotonic()<deadline:
            self.assertEqual(0,self.lib.td_engine_wait(e,events,16,C.byref(count),250))
            if any(events[i].snapshot.task_id==task and events[i].snapshot.state==COMPLETED for i in range(count.value)):
                return
        self.fail("terminal notification missing")

    def test_long_native_output_and_checkpoint_paths_remain_usable(self):
        original_path=self.path
        self.path=self.path/('cache-'+('a'*76))/('records-'+('b'*76))/('task-'+('c'*76))
        independent_path=Path('\\\\?\\'+str(self.path)) if os.name=='nt' else self.path
        independent_path.mkdir(parents=True)
        try:
            e=self.engine();t=self.submit(e)
            done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
            self.assertEqual(COMPLETED,done.state,done.message)
            self.assertEqual(DATA,(independent_path/'task.bin').read_bytes())
        finally:
            for handle in self.engines:self.lib.td_engine_destroy(handle)
            self.engines.clear();shutil.rmtree(Path('\\\\?\\'+str(original_path)) if os.name=='nt' else original_path)

    def test_empty_range_representation_can_complete_with_independent_digest(self):
        e=self.engine()
        options=TaskOptions(C.sizeof(TaskOptions),ABI,(self.url+'/empty').encode(),str(self.path/'empty.bin').encode(),b'empty',hashlib.sha256(b'').hexdigest().encode(),None,0,1,262144,1000,1500)
        task=C.c_uint64();self.assertEqual(0,self.lib.td_task_submit(e,C.byref(options),C.byref(task)))
        done=self.until(e,task.value,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message);self.assertEqual(0,done.total_bytes)
        self.assertEqual(b'',(self.path/'empty.bin').read_bytes())
    def test_chunked_empty_file_finishes_without_missing_progress_error(self):
        e=self.engine()
        options=TaskOptions(C.sizeof(TaskOptions),ABI,(self.url+'/chunked-empty').encode(),str(self.path/'empty.bin').encode(),b'empty',hashlib.sha256(b'').hexdigest().encode(),None,0,1,262144,1000,1500)
        task=C.c_uint64();self.assertEqual(0,self.lib.td_task_submit(e,C.byref(options),C.byref(task)))
        done=self.until(e,task.value,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message);self.assertEqual(0,done.total_bytes)
        self.assertEqual(b'',(self.path/'empty.bin').read_bytes())
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        e=self.engine()
        self.assertEqual(0,self.lib.td_task_submit(e,C.byref(options),C.byref(task)))
        reopened=self.until(e,task.value,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,reopened.state,reopened.message)
        self.assertEqual(0,reopened.request_count)
    def test_unknown_length_transfer_publishes_the_final_size(self):
        e=self.engine();t=self.submit(e,'/chunked',key='chunked')
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message);self.assertEqual(len(DATA),done.total_bytes)
        self.assertEqual(DATA,(self.path/'chunked.bin').read_bytes())
    def test_empty_response_after_partial_download_does_not_discard_saved_data(self):
        e=self.engine();t=self.submit(e,'/slow');self.until(e,t,lambda s:s.downloaded_bytes>=131072)
        self.assertEqual(0,self.lib.td_task_control(e,t,1));paused=self.until(e,t,lambda s:s.state==PAUSED)
        source=SourceOptions(C.sizeof(SourceOptions),ABI,(self.url+'/empty').encode(),None,0,0)
        self.assertEqual(0,self.lib.td_task_replace_source(e,t,C.byref(source)));self.assertEqual(0,self.lib.td_task_control(e,t,2))
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED) and s.generation==2)
        self.assertEqual(FAILED,failed.state);self.assertEqual(5,failed.error)
        self.assertGreaterEqual(failed.durable_bytes,paused.durable_bytes)
        with (self.path/'task.bin').open('rb') as f:self.assertEqual(DATA[:paused.durable_bytes],f.read(paused.durable_bytes))
    def test_submission_and_shutdown_wake_an_idle_reactor(self):
        e=self.engine();time.sleep(.1)
        started=time.monotonic();t=self.submit(e,'/slow')
        # Startup is an event-loop wake-up check, not a throughput gate.
        self.until(e,t,lambda s:s.state==TRANSFERRING,timeout=.5)
        self.assertLess(time.monotonic()-started,.5)
        self.until(e,t,lambda s:s.downloaded_bytes>=8192,timeout=2)
        self.assertEqual(0,self.lib.td_task_control(e,t,1));self.until(e,t,lambda s:s.state==PAUSED)
        time.sleep(.1);started=time.monotonic()
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        self.assertLess(time.monotonic()-started,.5)
    def test_waiting_client_is_not_overtaken_and_cancelled_waiter_cannot_block_queue(self):
        a=self.engine(slots=1,connections=4);b=self.engine(slots=1,connections=4)
        first=self.submit(a,'/slow',key='fair-first')
        self.until(a,first,lambda s:s.downloaded_bytes>=131072)
        waiting=self.submit(b,'/slow',key='fair-waiting')
        deadline=time.monotonic()+3
        while self.resources().queued_tasks<1 and time.monotonic()<deadline:time.sleep(.005)
        self.assertGreaterEqual(self.resources().queued_tasks,1)
        later=self.submit(a,'/slow',key='fair-later')
        self.assertEqual(0,self.lib.td_task_control(a,first,1));self.until(a,first,lambda s:s.state==PAUSED)
        self.until(b,waiting,lambda s:s.downloaded_bytes>=131072)
        self.assertEqual(QUEUED,self.query(a,later).state)
        self.assertEqual(0,self.lib.td_task_control(a,later,3));self.until(a,later,lambda s:s.state==CANCELLED)
        self.assertEqual(0,self.lib.td_task_control(a,first,2))
        done=self.until(b,waiting,lambda s:s.state in (COMPLETED,FAILED));self.assertEqual(COMPLETED,done.state,done.message)
        done=self.until(a,first,lambda s:s.state in (COMPLETED,FAILED));self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(0,self.resources().queued_tasks)
    def test_task_slots_are_shared_by_separate_engine_handles(self):
        a=self.engine(slots=1,connections=4);b=self.engine(slots=1,connections=4)
        first=self.submit(a,'/slow',key='engine-one')
        self.until(a,first,lambda s:s.downloaded_bytes>=131072)
        second=self.submit(b,'/slow',key='engine-two')
        self.assertEqual(1,self.resources().tasks)
        self.assertEqual(QUEUED,self.query(b,second).state)
        self.assertEqual(0,self.lib.td_task_control(a,first,1))
        self.until(a,first,lambda s:s.state==PAUSED)
        done=self.until(b,second,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(DATA,(self.path/'engine-two.bin').read_bytes())
        self.assertEqual(0,self.resources().tasks)

    def test_capability_report_distinguishes_built_features_from_acceptance(self):
        report=json.loads(self.lib.td_engine_capabilities())
        self.assertTrue(report['experimental']);self.assertFalse(report['parity_verified'])
        self.assertTrue(report['http']);self.assertIn('curl_version',report)
        self.assertIn('http2_compiled',report);self.assertIn('http3_compiled',report)
    def test_single_stream_outputs_independent_sha256(self):
        e=self.engine();t=self.submit(e)
        s=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,s.state,s.message)
        self.assertEqual(hashlib.sha256(DATA).hexdigest(),hashlib.sha256((self.path/'task.bin').read_bytes()).hexdigest())
        self.assertEqual(len(DATA),s.durable_bytes)
        self.assertEqual(hashlib.sha256(DATA).hexdigest(),s.sha256.decode())

    def test_pause_acknowledges_durable_progress_and_resume_uses_range(self):
        e=self.engine();t=self.submit(e,'/slow')
        self.until(e,t,lambda s:s.downloaded_bytes>=131072)
        self.assertEqual(0,self.lib.td_task_control(e,t,1))
        paused=self.until(e,t,lambda s:s.state==PAUSED)
        self.assertGreater(paused.durable_bytes,0)
        self.assertEqual(paused.downloaded_bytes,paused.durable_bytes)
        self.assertEqual(0,paused.active_requests)
        self.assertEqual(0,self.lib.td_task_control(e,t,2))
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(2,done.generation)
        with Fixture.lock:requests=list(Fixture.requests)
        self.assertTrue(any(r[1] and r[1].startswith(f'bytes={paused.durable_bytes}-') and r[2]=='"fixture-v1"' for r in requests))
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_recreating_engine_preserves_saved_download(self):
        e=self.engine();t=self.submit(e,'/slow')
        self.until(e,t,lambda s:s.downloaded_bytes>=262144)
        self.assertEqual(0,self.lib.td_task_control(e,t,1))
        paused=self.until(e,t,lambda s:s.state==PAUSED)
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        e=self.engine();t=self.submit(e,'/slow')
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertLess(done.wire_bytes,len(DATA))
        self.assertEqual(len(DATA)-paused.durable_bytes,done.wire_bytes)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_resume_rejects_a_checkpoint_with_a_missing_byte_count(self):
        e=self.engine();t=self.submit(e,'/slow')
        self.until(e,t,lambda s:s.downloaded_bytes>=131072)
        self.assertEqual(0,self.lib.td_task_control(e,t,1))
        paused=self.until(e,t,lambda s:s.state==PAUSED)
        self.assertGreater(paused.durable_bytes,0)
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        target=self.path/'task.bin'
        prefix=target.read_bytes()
        with closing(sqlite3.connect(self.path/'journal'/'checkpoints.sqlite3')) as db:
            db.execute('UPDATE task_checkpoints SET durable=0')
            db.commit()
        e=self.engine();t=self.submit(e,'/slow')
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,failed.state)
        self.assertIn(b'integrity',failed.message)
        self.assertEqual(0,failed.wire_bytes)
        self.assertEqual(prefix,target.read_bytes())

    def test_changed_etag_keeps_previous_bytes_and_fails(self):
        e=self.engine();t=self.submit(e,'/slow',sha=False)
        self.until(e,t,lambda s:s.downloaded_bytes>=131072)
        self.assertEqual(0,self.lib.td_task_control(e,t,1));self.until(e,t,lambda s:s.state==PAUSED)
        prefix=(self.path/'task.bin').read_bytes()
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        e=self.engine();t=self.submit(e,'/changed',sha=False)
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,failed.state);self.assertEqual(5,failed.error)
        self.assertEqual(prefix,(self.path/'task.bin').read_bytes())

    def test_unverifiable_resume_does_not_append(self):
        e=self.engine();t=self.submit(e,'/no-validator',sha=False)
        self.until(e,t,lambda s:s.downloaded_bytes>=131072)
        self.assertEqual(0,self.lib.td_task_control(e,t,1));self.until(e,t,lambda s:s.state==PAUSED)
        prefix=(self.path/'task.bin').read_bytes()
        self.assertEqual(0,self.lib.td_task_control(e,t,2))
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,failed.state);self.assertEqual(6,failed.error)
        self.assertEqual(prefix,(self.path/'task.bin').read_bytes())

    def test_invalid_content_range_never_marks_complete(self):
        e=self.engine();t=self.submit(e,'/bad-range')
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,failed.state);self.assertEqual(7,failed.error)
        self.assertEqual(0,failed.durable_bytes)

    def test_server_without_range_can_finish_whole_file(self):
        e=self.engine();t=self.submit(e,'/ignore-range')
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_cancel_stalled_response_releases_task_slot(self):
        e=self.engine(slots=1,connections=1);t=self.submit(e,'/stall',key='stalled')
        self.until(e,t,lambda s:s.active_requests==1)
        next_task=self.submit(e,key='next')
        started=time.monotonic();self.assertEqual(0,self.lib.td_task_control(e,t,3))
        cancelled=self.until(e,t,lambda s:s.state==CANCELLED,timeout=1)
        self.assertLess(time.monotonic()-started,1)
        self.assertEqual(0,cancelled.active_requests)
        done=self.until(e,next_task,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)

    def test_rate_limit_keeps_real_status_and_stops(self):
        e=self.engine();t=self.submit(e,'/limited')
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,failed.state);self.assertEqual(429,failed.http_status)
        self.assertEqual(9,failed.error);self.assertEqual(1,failed.request_count)

    def test_same_target_cannot_be_submitted_twice_while_active(self):
        e=self.engine();t=self.submit(e,'/slow')
        options=TaskOptions(C.sizeof(TaskOptions),ABI,(self.url+'/file').encode(),str(self.path/'task.bin').encode(),b'other-key',None,None,0,1,262144,1000,1500)
        other=C.c_uint64()
        self.assertEqual(3,self.lib.td_task_submit(e,C.byref(options),C.byref(other)))

    def test_preexisting_unowned_file_is_preserved(self):
        target=self.path/'task.bin';target.write_bytes(b'personal file')
        e=self.engine();t=self.submit(e)
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,failed.state)
        self.assertEqual(b'personal file',target.read_bytes())

    def test_changed_local_prefix_without_expected_digest_is_rejected(self):
        e=self.engine();t=self.submit(e,'/slow',sha=False)
        self.until(e,t,lambda s:s.downloaded_bytes>=131072)
        self.assertEqual(0,self.lib.td_task_control(e,t,1));self.until(e,t,lambda s:s.state==PAUSED)
        with (self.path/'task.bin').open('r+b') as f:f.seek(100);f.write(b'CORRUPTED')
        self.assertEqual(0,self.lib.td_task_control(e,t,2))
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,failed.state,'local corruption must not be published as complete')

    def test_killed_process_recovers_only_durable_prefix(self):
        script=Path(__file__).with_name('crash_child.py')
        child=subprocess.Popen([sys.executable,str(script),str(self.path),self.url+'/slow'],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        try:
            line=child.stdout.readline()
            self.assertTrue(line.startswith('DURABLE '),line)
            durable=int(line.split()[1]);self.assertGreater(durable,0)
            child.kill();child.wait(timeout=5)
        finally:
            if child.poll() is None:child.kill();child.wait(timeout=5)
            child.stdout.close();child.stderr.close()
        e=self.engine();t=self.submit(e,'/slow')
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertLess(done.wire_bytes,len(DATA))
        self.assertLessEqual(done.wire_bytes,len(DATA)-durable)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_parallel_ranges_use_real_concurrency_and_preserve_sha(self):
        e=self.engine(connections=4);t=self.submit(e,'/slow',connections=4)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertGreaterEqual(done.peak_active_requests,2)
        self.assertLessEqual(done.peak_active_requests,4)
        with Fixture.lock:peak=Fixture.peak
        self.assertGreaterEqual(peak,2,'fixture must observe parallel requests')
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_verified_headers_start_peer_ranges_before_first_body_arrives(self):
        self.server.header_peer=threading.Event();self.server.header_peer_released=False
        e=self.engine(connections=4);t=self.submit(e,'/header-gate',connections=4)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertTrue(self.server.header_peer_released,'scheduler waited for the first body instead of using verified response headers')
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_idle_connections_reassign_a_measured_slow_tail_without_corrupting_bytes(self):
        e=self.engine(connections=4);t=self.submit(e,'/straggler',connections=4)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED),timeout=8)
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertGreater(done.request_count,5,'idle connections never helped the measured slow range')
        self.assertLessEqual(done.peak_active_requests,4)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_a_silent_range_recovers_without_manual_pause(self):
        self.server.silent_range_release = threading.Event()
        engine = self.engine()
        try:
            task = self.submit(engine, '/silent-range', connections=4, read_timeout_ms=10000)
            done = self.until(engine, task, lambda snapshot: snapshot.state in (COMPLETED, FAILED), timeout=6)
            self.assertEqual(COMPLETED, done.state, done.message)
            self.assertLessEqual(done.peak_active_requests, 4)
            with Fixture.lock:
                self.assertTrue(any(row[1] and row[1].startswith('bytes=65536-') for row in Fixture.requests))
            self.assertEqual(DATA, (self.path / 'task.bin').read_bytes())
        finally:
            self.server.silent_range_release.set()

    def test_a_silent_range_recovers_mid_transfer_while_slots_are_full(self):
        self.server.silent_mid_release = threading.Event()
        self.server.silent_mid_reclaimed = threading.Event()
        engine = self.engine(connections=2)
        try:
            task = self.submit(engine, '/silent-mid-transfer', connections=2, read_timeout_ms=10000)
            done = self.until(engine, task, lambda snapshot: snapshot.state in (COMPLETED, FAILED), timeout=6)
            self.assertEqual(COMPLETED, done.state, done.message)
            self.assertTrue(self.server.silent_mid_reclaimed.is_set(), 'stalled slot was not reclaimed while peer occupied the second slot')
            self.assertEqual(DATA, (self.path / 'task.bin').read_bytes())
        finally:
            self.server.silent_mid_reclaimed.set()
            self.server.silent_mid_release.set()

    def test_a_silent_range_recovers_while_peer_keeps_streaming(self):
        self.server.silent_peer_release = threading.Event()
        self.server.silent_peer_reclaimed = threading.Event()
        engine = self.engine(connections=2)
        try:
            task = self.submit(engine, '/silent-with-active-peer', connections=2, read_timeout_ms=12000)
            done = self.until(engine, task, lambda snapshot: snapshot.state in (COMPLETED, FAILED), timeout=9)
            self.assertEqual(COMPLETED, done.state, done.message)
            self.assertTrue(self.server.silent_peer_reclaimed.is_set(), 'stalled range was not reclaimed while active peer streamed')
            self.assertEqual(DATA, (self.path / 'task.bin').read_bytes())
        finally:
            self.server.silent_peer_reclaimed.set()
            self.server.silent_peer_release.set()

    def test_new_route_wakes_request_stuck_before_headers(self):
        self.server.waiting_headers = threading.Event()
        self.server.release_headers = threading.Event()
        engine = self.engine(connections=4)
        task = self.submit(engine, '/waiting-headers', connections=4, read_timeout_ms=15000)
        try:
            self.assertTrue(self.server.waiting_headers.wait(3))
            self.assertEqual(0,self.lib.td_engine_network_changed(engine))
            done=self.until(engine,task,lambda s:s.state in (COMPLETED,FAILED),timeout=4)
            self.assertEqual(COMPLETED,done.state,done.message)
            self.assertEqual(DATA,(self.path/'task.bin').read_bytes())
            self.assertEqual(len(DATA),done.wire_bytes)
        finally:
            self.server.release_headers.set()

    def test_route_change_does_not_spend_network_retry_budget(self):
        self.server.waiting_headers=threading.Event()
        self.server.release_headers=threading.Event()
        engine=self.engine(connections=4)
        policy=Policy(C.sizeof(Policy),ABI,0,4,None)
        options=ExtendedOptions()
        options.struct_size=C.sizeof(options)
        options.abi_version=ABI
        options.url=(self.url+'/waiting-headers').encode()
        options.destination=str(self.path/'route.bin').encode()
        options.stable_key=b'route-no-retries'
        options.connections=4
        options.request_window_bytes=256*1024
        options.read_timeout_ms=15000
        options.policy=C.pointer(policy)
        task=C.c_uint64()
        try:
            self.assertEqual(0,self.lib.td_task_submit(engine,C.cast(C.byref(options),C.POINTER(TaskOptions)),C.byref(task)))
            self.assertTrue(self.server.waiting_headers.wait(3))
            self.assertEqual(0,self.lib.td_engine_network_changed(engine))
            done=self.until(engine,task.value,lambda snapshot:snapshot.state in (COMPLETED,FAILED),timeout=4)
            self.assertEqual(COMPLETED,done.state,done.message)
            self.assertEqual(DATA,(self.path/'route.bin').read_bytes())
        finally:
            self.server.release_headers.set()

    def test_default_route_change_reassigns_blocked_ranges(self):
        self.server.all_stalled_attempts = {}
        self.server.all_stalled_release = threading.Event()
        engine = self.engine(connections=2)
        try:
            task = self.submit(engine, '/all-stalled', connections=2, read_timeout_ms=15000)
            self.until(engine,task,lambda s:s.active_requests==2)
            time.sleep(.15)
            self.assertEqual(0,self.lib.td_engine_network_changed(engine))
            done=self.until(engine,task,lambda s:s.state in (COMPLETED,FAILED),timeout=3)
            self.assertEqual(COMPLETED,done.state,done.message)
            self.assertEqual(DATA,(self.path/'task.bin').read_bytes())
            self.assertEqual(len(DATA),done.wire_bytes)
        finally:
            self.server.all_stalled_release.set()

    def test_all_stalled_ranges_recover_before_read_timeout(self):
        self.server.all_stalled_attempts = {}
        self.server.all_stalled_release = threading.Event()
        engine = self.engine(connections=2)
        try:
            started = time.monotonic()
            task = self.submit(engine, '/all-stalled', connections=2, read_timeout_ms=10000)
            done = self.until(engine, task, lambda snapshot: snapshot.state in (COMPLETED, FAILED), timeout=9)
            elapsed = time.monotonic() - started
            self.assertEqual(COMPLETED, done.state, done.message)
            self.assertLess(elapsed, 8.5, 'all-stalled streams waited for full read timeout instead of recovering early')
            self.assertEqual(DATA, (self.path / 'task.bin').read_bytes())
        finally:
            self.server.all_stalled_release.set()

    def test_no_etag_single_source_uses_parallel_ranges_without_bypassing_resume_check(self):
        engine = self.engine(connections=4)
        task = self.submit(engine, '/no-validator', key='no-etag-parallel', sha=False, connections=4)
        done = self.until(engine, task, lambda snapshot: snapshot.state in (COMPLETED, FAILED), timeout=8)
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertGreaterEqual(done.peak_active_requests, 2, 'single-source range server without ETag collapsed to 1 connection')
        self.assertEqual(DATA, (self.path / 'no-etag-parallel.bin').read_bytes())

    def test_slow_discovery_covering_the_whole_file_uses_an_idle_peer(self):
        e=self.engine(connections=2)
        task=self.submit(e,'/small-slow-first',connections=2,sha=False)
        done=self.until(e,task,lambda snapshot:snapshot.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertGreaterEqual(done.request_count,2)
        self.assertLessEqual(done.request_count,4)
        self.assertEqual(2,done.peak_active_requests)
        self.assertEqual(DATA[:49152],(self.path/'task.bin').read_bytes())

    def test_parallel_connection_failures_do_not_spend_other_ranges_retry_allowances(self):
        self.server.disconnect_attempts={}
        e=self.engine(connections=8);t=self.submit(e,'/disconnect-once',connections=8)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED),timeout=10)
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertGreaterEqual(len(self.server.disconnect_attempts),4,'fixture must fail several independent ranges')
        self.assertTrue(all(tries>=2 for tries in self.server.disconnect_attempts.values()))
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_large_ranges_fit_high_concurrency_in_the_android_buffer_budget(self):
        self.server.wide_payload = DATA * 40
        self.server.wide_ready = threading.Event()
        engine = self.engine(connections=64, buffers=32*1024*1024)
        task = self.submit(engine, '/wide-range', connections=64, sha=False)
        done = self.until(engine, task, lambda snapshot: snapshot.state in (COMPLETED, FAILED), timeout=18)
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertGreaterEqual(done.peak_active_requests, 48)
        self.assertTrue(self.server.wide_ready.is_set(), 'at least 48 ranges must reach the server together')
        with (self.path / 'task.bin').open('rb') as stream:
            self.assertEqual(hashlib.sha256(self.server.wide_payload).hexdigest(),
                             hashlib.file_digest(stream, 'sha256').hexdigest())

    def test_healthy_range_starts_during_another_ranges_retry_delay(self):
        self.server.isolated_attempts = 0
        self.server.healthy_range_started = threading.Event()
        engine = self.engine(connections=2)
        task = self.submit(engine, '/retry-isolation', connections=2)
        done = self.until(engine, task, lambda snapshot: snapshot.state in (COMPLETED, FAILED))
        self.assertEqual(COMPLETED, done.state, done.message)
        with Fixture.lock:
            starts = [int(row[1].removeprefix('bytes=').split('-')[0])
                      for row in Fixture.requests if row[0] == '/retry-isolation' and row[1]]
        first = starts.index(262144)
        retry = starts.index(262144, first + 1)
        self.assertTrue(any(offset > 262144 for offset in starts[first + 1:retry]), starts)
        self.assertEqual(DATA, (self.path / 'task.bin').read_bytes())

    def test_a_permanently_disconnected_range_still_obeys_its_retry_limit(self):
        e=self.engine(connections=1)
        policy=Policy(C.sizeof(Policy),ABI,1,1,self.path.name.encode())
        o=ExtendedOptions();o.struct_size=C.sizeof(o);o.abi_version=ABI
        o.url=(self.url+'/disconnect-always').encode();o.destination=str(self.path/'retry-limit.bin').encode()
        o.stable_key=b'retry-limit';o.connections=1;o.request_window_bytes=262144;o.policy=C.pointer(policy)
        task=C.c_uint64();self.assertEqual(0,self.lib.td_task_submit(e,C.cast(C.byref(o),C.POINTER(TaskOptions)),C.byref(task)))
        done=self.until(e,task.value,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,done.state);self.assertEqual(1,done.error)
        self.assertEqual(2,done.request_count);self.assertEqual(0,done.active_requests)

    def test_pause_after_tail_reassignment_preserves_extents_without_expected_hash(self):
        e=self.engine(connections=4);t=self.submit(e,'/straggler',connections=4,sha=False)
        self.until(e,t,lambda s:s.request_count>5 and s.state not in (COMPLETED,FAILED),timeout=5)
        self.assertEqual(0,self.lib.td_task_control(e,t,1))
        paused=self.until(e,t,lambda s:s.state in (PAUSED,FAILED))
        self.assertEqual(PAUSED,paused.state,paused.message)
        self.assertEqual(paused.downloaded_bytes,paused.durable_bytes)
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        e=self.engine(connections=4);t=self.submit(e,'/straggler',connections=4,sha=False)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_single_connection_uses_one_open_ended_range(self):
        e=self.engine(connections=1);t=self.submit(e,'/slow',connections=1)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(1,done.request_count)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_parallel_pause_and_process_recreation_preserve_disjoint_extents(self):
        e=self.engine(connections=4);t=self.submit(e,'/sparse',connections=4)
        self.until(e,t,lambda s:s.downloaded_bytes>=400000)
        self.assertEqual(0,self.lib.td_task_control(e,t,1));paused=self.until(e,t,lambda s:s.state==PAUSED)
        self.assertGreater(paused.durable_bytes,0)
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        e=self.engine(connections=4);t=self.submit(e,'/sparse',connections=4)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(len(DATA)-paused.durable_bytes,done.wire_bytes)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_digest_protected_resume_only_refetches_bad_block(self):
        e=self.engine();t=self.submit(e)
        self.until(e,t,lambda s:s.state==COMPLETED)
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        with closing(sqlite3.connect(self.path/'journal'/'checkpoints.sqlite3')) as db:
            blocks=db.execute('SELECT offset,length FROM block_digests ORDER BY offset').fetchall()
        self.assertGreaterEqual(len(blocks),3)
        offset,length=blocks[1]
        with (self.path/'task.bin').open('r+b') as stream:
            stream.seek(offset+3)
            stream.write(b'corrupt')
        e=self.engine();t=self.submit(e)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(length,done.wire_bytes)
        self.assertEqual(len(DATA),done.durable_bytes)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())
        class Stats(C.Structure):
            _fields_=[('size',C.c_uint32),('abi',C.c_uint32),('reused',C.c_uint64),
                      ('invalidated',C.c_uint64),('tails',C.c_uint64),('span',C.c_uint64),
                      ('target',C.c_uint32),('identity',C.c_uint32)]
        stats=Stats(C.sizeof(Stats),ABI)
        self.assertEqual(0,self.lib.td_task_transfer_stats(e,C.c_uint64(t),C.byref(stats)))
        self.assertEqual((len(DATA)-length,length,2),(stats.reused,stats.invalidated,stats.identity))
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        e=self.engine();t=self.submit(e)
        reopened=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual((COMPLETED,0),(reopened.state,reopened.wire_bytes))

    def test_completed_checkpoint_reopens_without_network_transfer(self):
        e=self.engine();t=self.submit(e)
        self.until(e,t,lambda s:s.state==COMPLETED)
        self.assertEqual(0,self.lib.td_engine_destroy(e));self.engines.remove(e)
        e=self.engine();t=self.submit(e)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(0,done.wire_bytes)

    def test_new_file_without_validator_or_expected_digest_still_downloads(self):
        e=self.engine();t=self.submit(e,'/no-validator',sha=False)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_parallel_ranges_reject_a_changed_validator_before_the_first_write(self):
        self.server.header_peer=threading.Event()
        e=self.engine();t=self.submit(e,'/changing-validator',sha=False,connections=3)
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertTrue(self.server.header_peer.is_set())
        self.assertEqual(FAILED,failed.state)
        self.assertEqual(5,failed.error)

    def test_repeated_short_reads_consume_one_ranges_retry_budget(self):
        e=self.engine();t=self.submit(e,'/short-always')
        failed=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED),timeout=12)
        self.assertEqual(FAILED,failed.state)
        self.assertEqual(1,failed.error)
        self.assertEqual(4,failed.request_count)
        self.assertGreater(failed.durable_bytes,0)

    def test_short_read_retries_missing_bytes_without_bad_completion(self):
        e=self.engine();t=self.submit(e,'/short-once',connections=3)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        with Fixture.lock:requests=list(Fixture.requests);missing=Fixture.short_read_end
        self.assertGreaterEqual(missing,32768,'fixture must actually interrupt a data response')
        self.assertTrue(any(r[1] and r[1].startswith(f'bytes={missing}-') for r in requests),'retry must start at the interrupted response extent')
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_clients_share_real_connection_budget(self):
        first=self.engine(connections=2);second=self.engine(connections=2)
        a=self.submit(first,'/slow',key='one',connections=4)
        b=self.submit(second,'/slow',key='two',connections=4)
        peak=0;deadline=time.monotonic()+10
        while time.monotonic()<deadline:
            sa=self.query(first,a);sb=self.query(second,b)
            peak=max(peak,sa.active_requests+sb.active_requests)
            if sa.state in (COMPLETED,FAILED) and sb.state in (COMPLETED,FAILED):break
            time.sleep(.005)
        self.assertEqual(COMPLETED,sa.state,sa.message);self.assertEqual(COMPLETED,sb.state,sb.message)
        self.assertLessEqual(peak,2)
        self.assertEqual(DATA,(self.path/'one.bin').read_bytes());self.assertEqual(DATA,(self.path/'two.bin').read_bytes())

    def test_small_payload_buffer_budget_restricts_actual_parallelism(self):
        e=self.engine(connections=8,buffers=81920);t=self.submit(e,'/slow',connections=8)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(1,done.peak_active_requests)

    def test_failed_source_can_be_replaced_without_losing_task_identity(self):
        e=self.engine();t=self.submit(e,'/expired')
        failed=self.until(e,t,lambda s:s.state==FAILED)
        self.assertEqual(403,failed.http_status)
        source=SourceOptions(C.sizeof(SourceOptions),ABI,(self.url+'/file').encode(),None,0,0)
        self.assertEqual(0,self.lib.td_task_replace_source(e,t,C.byref(source)))
        self.assertEqual(0,self.lib.td_task_control(e,t,2))
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED) and s.generation==2)
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(DATA,(self.path/'task.bin').read_bytes())

    def test_forgetting_inactive_task_retains_checkpoint_and_allows_resubmission(self):
        e=self.engine();t=self.submit(e)
        self.until(e,t,lambda s:s.state==COMPLETED)
        self.assertEqual(0,self.lib.td_task_forget(e,t))
        s=Snapshot(C.sizeof(Snapshot),ABI)
        self.assertEqual(2,self.lib.td_task_query(e,t,C.byref(s)))
        t=self.submit(e)
        done=self.until(e,t,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message);self.assertEqual(0,done.wire_bytes)

    def test_global_speed_limit_is_shared_by_tasks_and_can_be_disabled(self):
        e=self.engine(slots=2,connections=4)
        self.assertEqual(0,self.lib.td_engine_set_speed_limit(e,128*1024))
        a=self.submit(e,key='limit-one',connections=2);b=self.submit(e,key='limit-two',connections=2)
        time.sleep(.7)
        first=self.query(e,a);second=self.query(e,b)
        self.assertLess(first.downloaded_bytes+second.downloaded_bytes,200000,'limit must not multiply by task count')
        self.assertEqual(0,self.lib.td_engine_set_speed_limit(e,0))
        da=self.until(e,a,lambda s:s.state in (COMPLETED,FAILED));db=self.until(e,b,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,da.state,da.message);self.assertEqual(COMPLETED,db.state,db.message)

    def test_compat_task_limit_leaves_global_bandwidth_for_another_task(self):
        engine=self.engine(connections=4)
        self.assertEqual(0,self.lib.td_engine_set_speed_limit(engine,1024*1024))
        network=NetworkOptions()
        network.struct_size=C.sizeof(network)
        network.abi_version=ABI
        network.username=b'fixture'
        tasks=[]
        for key in ('paced','free'):
            options=ExtendedOptions()
            options.struct_size=C.sizeof(options)
            options.abi_version=ABI
            options.network=C.pointer(network)
            options.url=(self.url+'/file').encode()
            options.destination=str(self.path/(key+'.bin')).encode()
            options.stable_key=key.encode()
            options.connections=1
            options.request_window_bytes=1024*1024
            task=C.c_uint64()
            self.assertEqual(0,self.lib.td_task_submit(engine,C.cast(C.byref(options),C.POINTER(TaskOptions)),C.byref(task)))
            tasks.append(task.value)
            if key=='paced':
                self.assertEqual(0,self.lib.td_task_set_speed_limit(engine,task.value,64*1024))
        done=self.until(engine,tasks[1],lambda snapshot:snapshot.state in (COMPLETED,FAILED),timeout=5)
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertLess(self.query(engine,tasks[0]).downloaded_bytes,512*1024)
        self.assertEqual(0,self.lib.td_task_set_speed_limit(engine,tasks[0],0))
        self.assertEqual(0,self.lib.td_engine_set_speed_limit(engine,0))
        done=self.until(engine,tasks[0],lambda snapshot:snapshot.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message)
        for key in ('paced','free'):
            self.assertEqual(DATA,(self.path/(key+'.bin')).read_bytes())

    def test_source_byte_range_is_projected_into_its_own_file(self):
        e=self.engine();projected=DATA[12345:456789]
        slice=RequestSlice(C.sizeof(RequestSlice),ABI,12345,len(projected))
        o=ProjectedOptions();o.struct_size=C.sizeof(o);o.abi_version=ABI;o.url=(self.url+'/file').encode();o.destination=str(self.path/'projected.bin').encode();o.stable_key=b'projected';o.expected_sha256=hashlib.sha256(projected).hexdigest().encode();o.connections=3;o.request_window_bytes=131072;o.connect_timeout_ms=1000;o.read_timeout_ms=1500;o.slice=C.pointer(slice)
        tid=C.c_uint64();self.assertEqual(0,self.lib.td_task_submit(e,C.cast(C.byref(o),C.POINTER(TaskOptions)),C.byref(tid)))
        done=self.until(e,tid.value,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(COMPLETED,done.state,done.message);self.assertEqual(len(projected),done.total_bytes)
        self.assertEqual(projected,(self.path/'projected.bin').read_bytes())

    def test_response_size_limit_stops_unbounded_manifest_download(self):
        e=self.engine();o=ProjectedOptions();o.struct_size=C.sizeof(o);o.abi_version=ABI;o.url=(self.url+'/ignore-range').encode();o.destination=str(self.path/'limited.bin').encode();o.stable_key=b'limited-body';o.connections=1;o.request_window_bytes=262144;o.maximum_response_bytes=65536
        tid=C.c_uint64();self.assertEqual(0,self.lib.td_task_submit(e,C.cast(C.byref(o),C.POINTER(TaskOptions)),C.byref(tid)))
        done=self.until(e,tid.value,lambda s:s.state in (COMPLETED,FAILED))
        self.assertEqual(FAILED,done.state);self.assertEqual(10,done.error)
        self.assertLessEqual((self.path/'limited.bin').stat().st_size,65536)

    def test_uniform_throttled_single_source_splits_tail_for_idle_peers(self):
        self.server.wide_payload = DATA * 4
        e = self.engine(connections=4)
        t = self.submit(e, '/uniform-tail', key='uniform-tail', sha=False, connections=4)
        done = self.until(e, t, lambda s: s.state in (COMPLETED, FAILED), timeout=20)
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertGreater(done.request_count, 5, f'idle peers did not assist uniform tail: requests={done.request_count}')
        with (self.path / 'uniform-tail.bin').open('rb') as stream:
            self.assertEqual(
                hashlib.sha256(self.server.wide_payload).hexdigest(),
                hashlib.file_digest(stream, 'sha256').hexdigest(),
            )

    def test_burst_503_wave_deduplicates_and_reduces_concurrency_to_complete(self):
        self.server.burst_503 = threading.Barrier(4, timeout=3)
        self.server.burst_503_count = 0
        e = self.engine(connections=16)
        t = self.submit(e, '/burst-503', key='burst-503', connections=16)
        done = self.until(e, t, lambda s: s.state in (COMPLETED, FAILED), timeout=12)
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertEqual(4, self.server.burst_503_count)
        self.assertEqual(DATA, (self.path / 'burst-503.bin').read_bytes())

    def test_persistent_503_stops_after_retry_budget(self):
        e = self.engine()
        t = self.submit(e, '/always-503', key='persistent-503')
        done = self.until(e, t, lambda s: s.state == FAILED, timeout=7)
        self.assertEqual(9, done.error)
        self.assertEqual(4, done.request_count)

    def test_quark_style_throttled_tail_socket_is_replaced_on_fresh_connection(self):
        self.server.wide_payload = DATA * 3
        e = self.engine(connections=6)
        started = time.monotonic()
        t = self.submit(e, '/quark-throttle', key='quark-throttle', sha=False, connections=6, read_timeout_ms=10000)
        done = self.until(e, t, lambda s: s.state in (COMPLETED, FAILED), timeout=12)
        elapsed = time.monotonic() - started
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertLess(elapsed, 8.0, f'throttled socket dragged tail for {elapsed:.2f}s instead of being split/replaced')
        with (self.path / 'quark-throttle.bin').open('rb') as stream:
            self.assertEqual(
                hashlib.sha256(self.server.wide_payload).hexdigest(),
                hashlib.file_digest(stream, 'sha256').hexdigest(),
            )

    def test_rate_limit_ceiling_recovers_after_transient_503_wave(self):
        self.server.wide_payload = DATA * 4
        self.server.recover_503_count = 0
        self.server.recover_503_limit = 2
        e = self.engine(connections=8)
        t = self.submit(e, '/recover-503', key='recover-503', sha=False, connections=8)
        done = self.until(e, t, lambda s: s.state in (COMPLETED, FAILED), timeout=20)
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertGreaterEqual(done.peak_active_requests, 4)
        with (self.path / 'recover-503.bin').open('rb') as stream:
            self.assertEqual(
                hashlib.sha256(self.server.wide_payload).hexdigest(),
                hashlib.file_digest(stream, 'sha256').hexdigest(),
            )

    def test_bad_origin_integrity_failure_recovers_after_origin_fixes(self):
        self.server.corrupt_origin = True
        e = self.engine()
        t = self.submit(e, '/flaky-origin', key='bad-origin', sha=True, connections=2)
        failed = self.until(e, t, lambda s: s.state in (COMPLETED, FAILED))
        self.assertEqual(FAILED, failed.state)
        self.assertEqual(4, failed.error)
        self.assertEqual(0, self.lib.td_engine_destroy(e)); self.engines.remove(e)
        # Origin recovers with identical URL, ETag, and existing checkpoint directory.
        self.server.corrupt_origin = False
        e = self.engine()
        t = self.submit(e, '/flaky-origin', key='bad-origin', sha=True, connections=2)
        done = self.until(e, t, lambda s: s.state in (COMPLETED, FAILED))
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertEqual(DATA, (self.path / 'bad-origin.bin').read_bytes())

    def test_explicit_new_expected_sha256_replaces_stale_checkpoint(self):
        e = self.engine()
        t = self.submit(e, '/slow', key='entity-replace', sha=True, connections=1)
        self.until(e, t, lambda s: s.downloaded_bytes >= 131072)
        self.assertEqual(0, self.lib.td_task_control(e, t, 1))
        paused = self.until(e, t, lambda s: s.state == PAUSED)
        self.assertGreater(paused.durable_bytes, 0)
        self.assertEqual(0, self.lib.td_engine_destroy(e)); self.engines.remove(e)
        v2_payload = bytes(b ^ 0x5a for b in DATA)
        e = self.engine()
        o = TaskOptions(C.sizeof(TaskOptions), ABI, (self.url + '/changed').encode(),
                        str(self.path / 'entity-replace.bin').encode(), b'entity-replace',
                        hashlib.sha256(v2_payload).hexdigest().encode(), None, 0, 2, 262144, 1000, 3000)
        tid = C.c_uint64()
        self.assertEqual(0, self.lib.td_task_submit(e, C.byref(o), C.byref(tid)))
        done = self.until(e, tid.value, lambda s: s.state in (COMPLETED, FAILED))
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertEqual(v2_payload, (self.path / 'entity-replace.bin').read_bytes())

    def test_transient_416_during_resume_recovers_without_corruption(self):
        self.server.transient_416_injected = 0
        e = self.engine()
        t = self.submit(e, '/transient-416', key='transient-416', sha=True, connections=1)
        self.until(e, t, lambda s: s.downloaded_bytes >= 131072)
        self.assertEqual(0, self.lib.td_task_control(e, t, 1))
        paused = self.until(e, t, lambda s: s.state == PAUSED)
        self.assertGreater(paused.durable_bytes, 0)
        self.assertEqual(0, self.lib.td_engine_destroy(e)); self.engines.remove(e)
        e = self.engine()
        t = self.submit(e, '/transient-416', key='transient-416', sha=True, connections=1)
        done = self.until(e, t, lambda s: s.state in (COMPLETED, FAILED))
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertEqual(1, self.server.transient_416_injected)
        self.assertEqual(DATA, (self.path / 'transient-416.bin').read_bytes())

    def test_two_throttled_tail_stragglers_reclaimed_using_historical_speed(self):
        self.server.wide_payload = DATA * 4
        e = self.engine(connections=6)
        started = time.monotonic()
        t = self.submit(e, '/dual-tail-crawl', key='dual-tail-crawl', sha=False, connections=6, read_timeout_ms=10000)
        done = self.until(e, t, lambda s: s.state in (COMPLETED, FAILED), timeout=12)
        elapsed = time.monotonic() - started
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertLess(elapsed, 8.0, f'two throttled tail sockets stalled for {elapsed:.2f}s')
        with (self.path / 'dual-tail-crawl.bin').open('rb') as stream:
            self.assertEqual(
                hashlib.sha256(self.server.wide_payload).hexdigest(),
                hashlib.file_digest(stream, 'sha256').hexdigest(),
            )

    def test_per_conn_four_connections_all_active_on_8mib_payload(self):
        self.server.wide_payload = DATA * 4
        e = self.engine(connections=4)
        o = TaskOptions(C.sizeof(TaskOptions), ABI, (self.url + '/per-conn-4').encode(),
                        str(self.path / 'per-conn-4.bin').encode(), b'per-conn-4',
                        None, None, 0, 4, 4 * 1024 * 1024, 1000, 5000)
        tid = C.c_uint64()
        self.assertEqual(0, self.lib.td_task_submit(e, C.byref(o), C.byref(tid)))
        done = self.until(e, tid.value, lambda s: s.state in (COMPLETED, FAILED), timeout=12)
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertEqual(4, done.peak_active_requests, f'expected 4/4 active connections, got {done.peak_active_requests}')
        with (self.path / 'per-conn-4.bin').open('rb') as stream:
            self.assertEqual(
                hashlib.sha256(self.server.wide_payload).hexdigest(),
                hashlib.file_digest(stream, 'sha256').hexdigest(),
            )

    def test_high_cap_shares_a_slow_final_range(self):
        self.server.wide_payload=DATA*16
        engine=self.engine(connections=32,buffers=64*1024*1024)
        task=self.submit(engine,'/mixed-tail',connections=32,sha=False,read_timeout_ms=12000)
        done=self.until(engine,task,lambda snapshot:snapshot.state in (COMPLETED,FAILED),timeout=5.5)
        self.assertEqual(COMPLETED,done.state,done.message)
        self.assertEqual(self.server.wide_payload,(self.path/'task.bin').read_bytes())
        self.assertEqual(len(self.server.wide_payload),done.wire_bytes)
        with Fixture.lock:
            starts=[int(row[1].split('=')[1].split('-')[0]) for row in Fixture.requests if row[0]=='/mixed-tail']
        self.assertTrue(any(65536<offset<1024*1024 for offset in starts),starts)

    def test_four_connections_saturate_32mib_payload_with_zero_extra_wire_bytes(self):
        self.server.wide_payload = DATA * 16
        e = self.engine(connections=4)
        o = TaskOptions(C.sizeof(TaskOptions), ABI, (self.url + '/per-conn-4').encode(),
                        str(self.path / 'sat-32m-c4.bin').encode(), b'sat-32m-c4',
                        None, None, 0, 4, 32 * 1024 * 1024, 1000, 10000)
        tid = C.c_uint64()
        self.assertEqual(0, self.lib.td_task_submit(e, C.byref(o), C.byref(tid)))
        done = self.until(e, tid.value, lambda s: s.state in (COMPLETED, FAILED), timeout=20)
        self.assertEqual(COMPLETED, done.state, done.message)
        self.assertEqual(4, done.peak_active_requests, f'expected 4/4 active connections on 32 MiB, got {done.peak_active_requests}')
        self.assertEqual(len(self.server.wide_payload), done.wire_bytes)
        with (self.path / 'sat-32m-c4.bin').open('rb') as stream:
            self.assertEqual(
                hashlib.sha256(self.server.wide_payload).hexdigest(),
                hashlib.file_digest(stream, 'sha256').hexdigest(),
            )

if __name__=='__main__':unittest.main(verbosity=2)
