import hashlib
import json
import os
from pathlib import Path
import subprocess
import threading
import unittest
from test_engine import DATA,EngineCase

class CliTests(EngineCase):
    def executable(self):return str(Path(os.environ['TD_ENGINE_LIBRARY']).parent/('tdl-vnext.exe' if os.name=='nt' else 'tdl-vnext'))
    def test_ed2k_http_requires_valid_content_even_when_fast_verify_is_set(self):
        # "abc" has published MD4 and SHA-1 vectors. AICH for a single leaf
        # is the SHA-1 of the payload, base32 without padding.
        import base64
        aich=base64.b32encode(hashlib.sha1(b'abc').digest()).decode()
        for index,(md4,tree,ok) in enumerate([
            ('a448017aaf21d8525fc10ae87aa6729d',aich,True),
            ('1448017aaf21d8525fc10ae87aa6729d',aich,False),
            ('a448017aaf21d8525fc10ae87aa6729d','B'*32,False),
        ]):
            link=f'ed2k://|file|abc.txt|3|{md4}|h={tree}|/'
            out=self.path/f'file-{index}.bin'
            result=subprocess.run([self.executable(),'--ed2k',link,self.url+'/ed2k-abc','-o',str(out),
                                   '--allow-loopback-fixture','--fast-verify','--json'],
                                  capture_output=True,text=True,timeout=12)
            self.assertEqual(0 if ok else 3,result.returncode,result.stderr+result.stdout[-450:])
            final=json.loads(result.stdout.splitlines()[-1])
            self.assertEqual(6 if ok else 7,final['state'])
            self.assertEqual(0 if ok else 4,final['error_code'])
            if ok:self.assertEqual(b'abc',out.read_bytes())

    def test_low_speed_limit_finishes_without_disabling_the_limiter(self):
        output=self.path/'paced.bin'
        run=subprocess.run([self.executable(),self.url+'/file','-o',str(output),
                            '--connections','1','--speed-limit','262144','--deadline','14',
                            '--allow-loopback-fixture','--json'],capture_output=True,text=True,timeout=18)
        self.assertEqual(0,run.returncode,run.stderr+run.stdout[-500:])
        self.assertEqual(DATA,output.read_bytes())
        self.assertGreater(json.loads(run.stdout.splitlines()[-1])['elapsed_ms'],7000)

    def test_known_size_still_starts_peer_ranges_before_body(self):
        for transport_args in ([], ['--username', 'fixture']):
            with self.subTest(transport_args=transport_args):
                self.server.header_peer=threading.Event()
                self.server.header_peer_released=False
                output=self.path/('compat.bin' if transport_args else 'fast.bin')
                run=subprocess.run([self.executable(),self.url+'/header-gate','-o',str(output),
                                    '--connections','4','--known-size',str(len(DATA)),
                                    '--allow-loopback-fixture','--deadline','10','--json',
                                    *transport_args],capture_output=True,text=True,timeout=14)
                self.assertEqual(0,run.returncode,run.stderr+run.stdout[-500:])
                self.assertTrue(self.server.header_peer_released)
                self.assertEqual(DATA,output.read_bytes())

    def test_partial_range_failures_do_not_restart_healthy_peers(self):
        self.server.socket.listen(128)
        for compat in (False, True):
            for mode in ('403', '404', 'hang', 'always403', 'always404'):
                with self.subTest(compat=compat, mode=mode):
                    self.server.range_attempts = {}
                    self.server.release_peer = threading.Event()
                    out = self.path / f'{mode}-{compat}.bin'
                    try:
                        run = subprocess.run([
                            self.executable(), self.url + '/range-fault/' + mode, '-o', str(out),
                            '--connections', '32', '--deadline', '7', '--read-timeout-ms', '15000',
                            '--retry', '2', '--allow-loopback-fixture', '--json',
                            *(['--username', 'fixture'] if compat else []),
                        ], capture_output=True, timeout=12)
                        final = json.loads(run.stdout.splitlines()[-1])
                        if mode.startswith('always'):
                            self.assertEqual(7, final['state'])
                            self.assertEqual(12 if mode.endswith('403') else 2, final['error_code'])
                            self.assertEqual(int(mode[-3:]), final['http_status'])
                        else:
                            self.assertEqual(0, run.returncode, final)
                            self.assertEqual(DATA, out.read_bytes())
                            self.assertEqual(4, sum(n > 1 for n in self.server.range_attempts.values()))
                        self.assertLessEqual(max(self.server.range_attempts.values()), 2)
                    finally:
                        self.server.release_peer.set()

    def test_empty_peer_recovers_after_other_ranges_complete(self):
        for endpoint in ('peer-before-headers','peer-before-body'):
            for transport_args in ([], ['--username','fixture']):
                with self.subTest(endpoint=endpoint,transport_args=transport_args):
                    self.server.waiting_peer=threading.Event()
                    self.server.release_peer=threading.Event()
                    filename=endpoint+('-compat.bin' if transport_args else '-fast.bin')
                    output=self.path/filename
                    try:
                        run=subprocess.run([self.executable(),self.url+'/'+endpoint,'-o',str(output),
                                            '--connections','4','--read-timeout-ms','15000','--retry','1',
                                            '--allow-loopback-fixture','--deadline','6','--json',
                                            *transport_args],capture_output=True,text=True,timeout=10)
                        self.assertTrue(self.server.waiting_peer.is_set())
                        self.assertEqual(0,run.returncode,run.stderr+run.stdout[-500:])
                        self.assertEqual(DATA,output.read_bytes())
                        self.assertEqual(len(DATA),json.loads(run.stdout.splitlines()[-1])['wire_bytes'])
                    finally:
                        self.server.release_peer.set()

    def test_cli_unicode_output_and_checkpoint_paths(self):
        output=self.path/'下载-🌤.bin'
        command=[self.executable(),self.url+'/file','-o',str(output),'--checkpoint-dir',str(self.path/'断点'),'--sha256',hashlib.sha256(DATA).hexdigest(),'--allow-loopback-fixture','--timeout','10']
        result=subprocess.run(command,capture_output=True,encoding='utf-8',timeout=15)
        self.assertEqual(0,result.returncode,result.stderr+result.stdout[-500:])
        self.assertEqual(DATA,output.read_bytes())
        final=json.loads(result.stdout.splitlines()[-1]);self.assertEqual(6,final['state'])
        self.assertEqual('expected_sha256',final['identity'])
        self.assertEqual(0,final['invalidated_bytes'])
        self.assertGreater(final['concurrency_target'],0)
        self.assertEqual(1,final['negotiated_http_versions'])
    def test_cli_metalink_enters_real_download_lifecycle(self):
        document=self.path/'fixture.meta4';output=self.path/'selected.bin'
        document.write_text(f'<metalink xmlns="urn:ietf:params:xml:ns:metalink"><file name="fixture.bin"><size>{len(DATA)}</size><hash type="sha-256">{hashlib.sha256(DATA).hexdigest()}</hash><url>{self.url}/file</url></file></metalink>',encoding='utf-8')
        result=subprocess.run([self.executable(),'--metalink',str(document),'-o',str(output),'--allow-loopback-fixture','--timeout','10'],capture_output=True,encoding='utf-8',timeout=15)
        self.assertEqual(0,result.returncode,result.stderr+result.stdout[-500:])
        self.assertEqual(DATA,output.read_bytes())

if __name__=='__main__':unittest.main(verbosity=2)
