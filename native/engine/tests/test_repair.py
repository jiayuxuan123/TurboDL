import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import subprocess
import unittest
from test_engine import ABI, DATA, EngineCase, Header


class RepairOptions(C.Structure):
    _fields_ = [
        ('struct_size', C.c_uint32),
        ('abi_version', C.c_uint32),
        ('url', C.c_char_p),
        ('local_path', C.c_char_p),
        ('headers', C.POINTER(Header)),
        ('header_count', C.c_uint32),
        ('proxy', C.c_char_p),
        ('ca_bundle', C.c_char_p),
        ('connect_timeout_ms', C.c_uint32),
        ('read_timeout_ms', C.c_uint32),
        ('flags', C.c_uint32),
        ('network_flags', C.c_uint32),
    ]


class RepairResult(C.Structure):
    _fields_ = [
        ('struct_size', C.c_uint32),
        ('abi_version', C.c_uint32),
        ('error', C.c_uint32),
        ('http_status', C.c_uint32),
        ('total_bytes', C.c_int64),
        ('reused_bytes', C.c_uint64),
        ('repaired_bytes', C.c_uint64),
        ('stripped_zero_tail', C.c_uint64),
        ('already_complete', C.c_uint32),
        ('reserved', C.c_uint32),
        ('message', C.c_char * 192),
    ]


class RepairTests(EngineCase):
    def setUp(self):
        super().setUp()
        self.lib.td_repair_file.argtypes = [C.POINTER(RepairOptions), C.POINTER(RepairResult)]
        self.lib.td_repair_file.restype = C.c_int32

    def call_repair(self, path_suffix, local_file, flags=1):
        opts = RepairOptions()
        opts.struct_size = C.sizeof(opts)
        opts.abi_version = ABI
        opts.url = (self.url + path_suffix).encode()
        opts.local_path = str(local_file).encode()
        opts.connect_timeout_ms = 3000
        opts.read_timeout_ms = 5000
        opts.flags = flags
        res = RepairResult()
        res.struct_size = C.sizeof(res)
        res.abi_version = ABI
        rc = self.lib.td_repair_file(C.byref(opts), C.byref(res))
        return rc, res

    def test_truncated_partial_repairs_only_missing_tail(self):
        partial = self.path / 'partial.bin'
        prefix = len(DATA) // 3
        partial.write_bytes(DATA[:prefix])
        rc, res = self.call_repair('/file', partial)
        self.assertEqual(0, rc)
        self.assertEqual(0, res.error, res.message.decode())
        self.assertEqual(prefix, res.reused_bytes)
        self.assertEqual(len(DATA) - prefix, res.repaired_bytes)
        self.assertEqual(0, res.already_complete)
        self.assertEqual(DATA, partial.read_bytes())

    def test_zero_padded_preallocated_partial_strips_holes_and_repairs(self):
        partial = self.path / 'prealloc.bin'
        prefix = len(DATA) // 2
        # 构造非零末尾前缀 + 全零预分配尾洞
        buf = bytearray(len(DATA))
        buf[:prefix] = DATA[:prefix]
        # 确保最后一个有效字节非零
        while prefix > 0 and buf[prefix - 1] == 0:
            prefix -= 1
        partial.write_bytes(bytes(buf))
        rc, res = self.call_repair('/file', partial)
        self.assertEqual(0, rc)
        self.assertEqual(0, res.error, res.message.decode())
        self.assertEqual(prefix, res.reused_bytes)
        self.assertEqual(len(DATA) - prefix, res.stripped_zero_tail)
        self.assertEqual(len(DATA) - prefix, res.repaired_bytes)
        self.assertEqual(DATA, partial.read_bytes())

    def test_corrupted_head_aborts_without_modifying_local_file(self):
        partial = self.path / 'wrong.bin'
        wrong = bytes([0xAA]) * 16384
        partial.write_bytes(wrong)
        rc, res = self.call_repair('/file', partial)
        self.assertEqual(0, rc)
        self.assertEqual(4, res.error)  # TD_ERROR_INTEGRITY
        self.assertEqual(wrong, partial.read_bytes())

    def test_cli_repair_subcommand_works_end_to_end(self):
        partial = self.path / 'cli-partial.bin'
        prefix = 65536
        partial.write_bytes(DATA[:prefix])
        cli = str(Path(os.environ['TD_ENGINE_LIBRARY']).parent / 'tdl-vnext.exe')
        proc = subprocess.run(
            [cli, 'repair', self.url + '/file', '-o', str(partial), '--allow-loopback-fixture'],
            capture_output=True, encoding='utf-8', timeout=15,
        )
        self.assertEqual(0, proc.returncode, proc.stderr + proc.stdout)
        out = json.loads(proc.stdout.splitlines()[-1])
        self.assertEqual('repair', out['mode'])
        self.assertEqual(prefix, out['reused_bytes'])
        self.assertEqual(len(DATA) - prefix, out['repaired_bytes'])
        self.assertEqual(DATA, partial.read_bytes())

    def test_repair_blocks_loopback_without_test_flag(self):
        partial = self.path / 'guard.bin'
        partial.write_bytes(DATA[:4096])
        rc, res = self.call_repair('/file', partial, flags=0)
        self.assertEqual(0, rc)
        self.assertEqual(10, res.error)  # TD_ERROR_POLICY


if __name__ == '__main__':
    unittest.main(verbosity=2)
