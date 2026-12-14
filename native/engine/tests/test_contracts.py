"""Executable boundary & invariant contract tests for TurboDL native C ABI."""
import ctypes
import json
import os
import pathlib
import sqlite3
import tempfile
import unittest


class EngineOptions(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("abi_version", ctypes.c_uint32),
        ("checkpoint_directory", ctypes.c_char_p),
        ("max_active_tasks", ctypes.c_uint32),
        ("max_total_connections", ctypes.c_uint32),
        ("buffer_budget_bytes", ctypes.c_uint64),
        ("flags", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32),
        ("global_speed_limit_bytes_per_second", ctypes.c_uint64),
    ]


class ResourceSnapshot(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("abi_version", ctypes.c_uint32),
        ("admitted_tasks", ctypes.c_uint64),
        ("reserved_connections", ctypes.c_uint64),
        ("admitted_payload_bytes", ctypes.c_uint64),
        ("external_transfers", ctypes.c_uint64),
        ("queued_tasks", ctypes.c_uint64),
    ]


class NativeBoundaryContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        lib_path = os.environ.get("TD_ENGINE_LIBRARY")
        if not lib_path:
            raise unittest.SkipTest("TD_ENGINE_LIBRARY is not set")
        if os.name == "nt":
            os.add_dll_directory(str(pathlib.Path(lib_path).resolve().parent))
        cls.lib = ctypes.CDLL(lib_path)
        cls.lib.td_abi_version.restype = ctypes.c_uint32
        cls.lib.td_engine_capabilities.restype = ctypes.c_char_p

    def test_abi_version_and_capabilities_contract(self):
        self.assertEqual(self.lib.td_abi_version(), 1)
        caps = json.loads(self.lib.td_engine_capabilities().decode("utf-8"))
        self.assertIsInstance(caps, dict)
        for key in ("http", "https"):
            self.assertIn(key, caps)

    def test_engine_create_rejects_out_of_bounds_parameters(self):
        with tempfile.TemporaryDirectory() as td:
            ckpt = td.encode("utf-8")
            eng = ctypes.c_void_p()
            cases = [
                # (struct_size, abi, tasks, conns, budget, flags)
                (4, 1, 2, 16, 4 * 1024 * 1024, 0),
                (ctypes.sizeof(EngineOptions), 999, 2, 16, 4 * 1024 * 1024, 0),
                (ctypes.sizeof(EngineOptions), 1, 0, 16, 4 * 1024 * 1024, 0),
                (ctypes.sizeof(EngineOptions), 1, 65, 16, 4 * 1024 * 1024, 0),
                (ctypes.sizeof(EngineOptions), 1, 2, 0, 4 * 1024 * 1024, 0),
                (ctypes.sizeof(EngineOptions), 1, 2, 4097, 4 * 1024 * 1024, 0),
                (ctypes.sizeof(EngineOptions), 1, 2, 16, 1024, 0),
                (ctypes.sizeof(EngineOptions), 1, 2, 16, 4 * 1024 * 1024, 0x8000),
            ]
            for sz, abi, tasks, conns, budget, flags in cases:
                opts = EngineOptions(sz, abi, ckpt, tasks, conns, budget, flags, 0, 0)
                rc = self.lib.td_engine_create(ctypes.byref(opts), ctypes.byref(eng))
                self.assertEqual(rc, 1, f"Expected TD_INVALID for {(sz, abi, tasks, conns, budget, flags)}")

    def test_checkpoint_db_schema_and_resource_release_invariants(self):
        with tempfile.TemporaryDirectory() as td:
            eng = ctypes.c_void_p()
            opts = EngineOptions(
                ctypes.sizeof(EngineOptions), 1, td.encode("utf-8"), 2, 16, 8 * 1024 * 1024, 1, 0, 0
            )
            self.assertEqual(self.lib.td_engine_create(ctypes.byref(opts), ctypes.byref(eng)), 0)
            db_path = pathlib.Path(td) / "checkpoints.sqlite3"
            self.assertTrue(db_path.is_file(), "Checkpoint database must be created on engine init")
            self.assertEqual(self.lib.td_engine_destroy(eng), 0)

            conn = sqlite3.connect(db_path)
            try:
                user_ver = conn.execute("PRAGMA user_version").fetchone()[0]
                journal_mode = conn.execute("PRAGMA journal_mode").fetchone()[0].lower()
                tables = {r[0] for r in conn.execute("SELECT name FROM sqlite_master WHERE type='table'")}
            finally:
                conn.close()
            self.assertEqual(user_ver, 1)
            self.assertEqual(journal_mode, "wal")
            self.assertTrue({"task_checkpoints", "block_digests"}.issubset(tables))

            snap = ResourceSnapshot()
            snap.struct_size = ctypes.sizeof(ResourceSnapshot)
            snap.abi_version = 1
            self.assertEqual(self.lib.td_engine_resources(ctypes.byref(snap)), 0)
            self.assertEqual(snap.admitted_tasks, 0)
            self.assertEqual(snap.reserved_connections, 0)
            self.assertEqual(snap.admitted_payload_bytes, 0)
            self.assertEqual(snap.queued_tasks, 0)

    def test_runtime_max_active_tasks_and_task_speed_limit_contracts(self):
        with tempfile.TemporaryDirectory() as td:
            eng = ctypes.c_void_p()
            opts = EngineOptions(
                ctypes.sizeof(EngineOptions), 1, td.encode("utf-8"), 2, 16, 8 * 1024 * 1024, 1, 0, 0
            )
            self.assertEqual(self.lib.td_engine_create(ctypes.byref(opts), ctypes.byref(eng)), 0)
            try:
                self.assertEqual(self.lib.td_engine_set_max_active_tasks(eng, ctypes.c_uint32(0)), 1)
                self.assertEqual(self.lib.td_engine_set_max_active_tasks(eng, ctypes.c_uint32(65)), 1)
                self.assertEqual(self.lib.td_engine_set_max_active_tasks(eng, ctypes.c_uint32(8)), 0)
                self.assertEqual(self.lib.td_engine_set_max_active_tasks(eng, ctypes.c_uint32(1)), 0)
                # Unknown task id returns TD_NOT_FOUND (2)
                self.assertEqual(
                    self.lib.td_task_set_speed_limit(eng, ctypes.c_uint64(9999), ctypes.c_uint64(1024 * 1024)), 2
                )
            finally:
                self.assertEqual(self.lib.td_engine_destroy(eng), 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
