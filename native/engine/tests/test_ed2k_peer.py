"""Direct peer frames over a local TCP connection with independent digest vectors."""
import os
from pathlib import Path
import socketserver
import struct
import subprocess
import tempfile
import threading
import unittest

MD4 = bytes.fromhex("a448017aaf21d8525fc10ae87aa6729d")


class Peer(socketserver.StreamRequestHandler):
    def recv(self, op):
        proto, length, code = struct.unpack("<BIB", self.rfile.read(6))
        if proto != 0xe3 or code != op or not 1 <= length < 1024:
            raise ValueError("unexpected request")
        return self.rfile.read(length-1)

    def send(self, op, body=b""):
        self.wfile.write(struct.pack("<BIB", 0xe3, 1 + len(body), op) + body)

    def handle(self):
        if self.recv(1)[0] != 16:
            raise ValueError("missing identity")
        self.send(0x4c, bytes(32))
        requested=self.recv(0x58)
        if requested.hex()=="e7dc53daa97df35b9375ae09fe520263":
            part=self.server.modes.pop(0)
            self.send(0x59,requested+b"\x03\x00abc")
            self.recv(0x4f)
            self.send(0x50,requested+struct.pack("<HB",2,1<<part))
            self.recv(0x54)
            self.send(0x55)
            cursor=part*9728000
            end=9728000 if part==0 else 9728003
            while cursor<end:
                block=self.recv(0x47)
                start,_,_,stop,_,_=struct.unpack("<6I",block[16:])
                if start!=cursor or stop!=min(cursor+184320,end):
                    raise ValueError("invalid part boundary")
                payload=bytes(stop-start) if not part else b"abc"
                self.send(0x46,requested+struct.pack("<II",start,stop)+payload)
                cursor=stop
            return
        if requested != MD4:
            raise ValueError("wrong file requested")
        self.send(0x59, MD4 + b"\\x03\\x00abc")
        self.recv(0x4f)
        self.send(0x50, MD4 + bytes(2))
        self.recv(0x54)
        self.send(0x55)
        request = self.recv(0x47)
        if request != MD4 + struct.pack("<6I", 0, 0, 0, 3, 0, 0):
            raise ValueError("wrong range")
        mode = self.server.modes.pop(0)
        if mode == "closed":
            return
        if mode == "wrong_file":
            self.send(0x46, bytes(16) + struct.pack("<II", 0, 3) + b"abc")
            return
        if mode == "offset":
            self.send(0x46, MD4 + struct.pack("<II", 1, 4) + b"abc")
            return
        self.send(0x46, MD4 + struct.pack("<II", 0, 1) + b"a")
        self.send(0x46, MD4 + struct.pack("<II", 1, 3) + (b"bc" if mode == "good" else b"bd"))


class DirectPeerTests(unittest.TestCase):
    def run_peer(self, modes, ok):
        exe = Path(os.environ["TD_ENGINE_LIBRARY"]).with_name("tdl-ed2k.exe" if os.name=="nt" else "tdl-ed2k")
        with tempfile.TemporaryDirectory() as d, socketserver.TCPServer(("127.0.0.1", 0), Peer) as srv:
            srv.modes = list(modes)
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            try:
                dest = Path(d) / "test.txt"
                sources = ",".join([f"127.0.0.1:{srv.server_address[1]}"] * len(modes))
                link = f"ed2k://|file|test.txt|3|{MD4.hex()}|/|sources,{sources}|/"
                cmd = [exe, link, "-o", dest]
                blocked = subprocess.run(cmd, timeout=5, capture_output=True)
                self.assertNotEqual(0, blocked.returncode)
                self.assertFalse(dest.exists())
                result = subprocess.run(cmd + ["--allow-loopback-fixture"], timeout=8, capture_output=True)
                self.assertEqual(ok, result.returncode == 0, result.stderr)
                self.assertEqual([], srv.modes)
                if ok:
                    self.assertEqual(b"abc", dest.read_bytes())
                else:
                    self.assertEqual([], list(Path(d).iterdir()))
            finally:
                srv.shutdown()

    def test_partial_sources_share_only_validated_parts(self):
        exe = Path(os.environ["TD_ENGINE_LIBRARY"]).with_name("tdl-ed2k.exe" if os.name=="nt" else "tdl-ed2k")
        with tempfile.TemporaryDirectory() as d, socketserver.TCPServer(("127.0.0.1", 0), Peer) as srv:
            srv.modes = [1,0]
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            try:
                dest=Path(d)/"测试文件.bin"
                peer=f"127.0.0.1:{srv.server_address[1]}"
                link=("ed2k://|file|sample.bin|9728003|e7dc53daa97df35b9375ae09fe520263|"
                      f"p=d7def262a127cd79096a108e7a9fc138:{MD4.hex()}|/|sources,{peer},{peer}|/")
                result=subprocess.run([exe,link,"-o",dest,"--allow-loopback-fixture"],capture_output=True,timeout=30)
                self.assertEqual(0,result.returncode,result.stderr)
                self.assertEqual(bytes(9728000)+b"abc",dest.read_bytes())
            finally:
                srv.shutdown()

    def test_split_reply_and_source_fallback(self):
        self.run_peer(["closed","good"], True)

    def test_bad_data_is_not_published(self):
        self.run_peer(["wrong_file","offset","corrupt"], False)
