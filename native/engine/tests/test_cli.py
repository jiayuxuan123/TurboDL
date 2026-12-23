import hashlib
import json
import os
from pathlib import Path
import subprocess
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
