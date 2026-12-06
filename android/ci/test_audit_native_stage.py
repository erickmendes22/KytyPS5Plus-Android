"""Synthetic executable tests of the pre-packaging checkpoint audit."""
import json
from pathlib import Path
import struct
import tempfile
import unittest
import native_cache
from audit_native_stage import audit

KEY = "a" * 64

class StageTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.stage = Path(self.tmp.name)
        elf = bytearray(64)
        elf[:6] = b"\x7fELF\x02\x01"
        struct.pack_into("<H", elf, 18, 183)
        for name, relative in native_cache.LIBRARIES.items():
            p = self.stage / relative
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(elf + (b"FEXCore spvtools avcodec_ ZArchiveReader SDL_main" if name == "libmain.so" else b""))
        self.seal()
    def tearDown(self):
        self.tmp.cleanup()
    def seal(self):
        (self.stage / "native-cache.json").write_text(json.dumps({
            "compatibility_key": KEY, "source_commit": "a" * 40,
            "libraries": native_cache.library_hashes(self.stage)}))
    def test_good(self):
        self.assertEqual(audit(self.stage, KEY, lambda p: "Shared library: [libc.so]")["source_commit"], "a" * 40)
    def test_bad_hash(self):
        with (self.stage / "libmain.so").open("ab") as out:
            out.write(b"changed")
        with self.assertRaises(ValueError):
            audit(self.stage, KEY, lambda p: "")
    def test_bad_key(self):
        with self.assertRaises(ValueError):
            audit(self.stage, "b" * 64, lambda p: "")
    def test_missing_dep(self):
        with self.assertRaises(ValueError):
            audit(self.stage, KEY, lambda p: "Shared library: [libmissing.so]")
    def test_missing_component(self):
        p = self.stage / "libmain.so"
        p.write_bytes(p.read_bytes().replace(b"FEXCore", b"XXXXXXX"))
        self.seal()
        with self.assertRaises(ValueError):
            audit(self.stage, KEY, lambda p: "")

if __name__ == "__main__":
    unittest.main()
