#!/usr/bin/env python3
"""A loose zstd or gzip file that decodes past SPOOL_OUT goes through a temporary file (shader_split.py spooled, zstd_blocks, ungzip, unzs): the same bytes as decoded whole,
frames one after another and skippable frames included, and a cut file or one over the budget is still an error."""
import gzip, os, sys, tempfile, unittest
from pathlib import Path
from unittest import mock
R = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(R / 'gfx/tools'), str(R / 'tools'), str(R / 'games')]
os.environ.setdefault('DM_GAME', '040000B0196AA000' if (R / 'games/040000B0196AA000').is_dir() else '01007EF00011E000')
import shader_split as ss
try: Z = ss.zstd_mod()
except SystemExit: Z = None

DATA = os.urandom(1 << 20) + bytes(3 << 20) + os.urandom(12345)

class Spool(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory(); self.addCleanup(t.cleanup); self.p = os.path.join(t.name, 'a.zs')
        p = mock.patch.object(ss, 'SPOOL_OUT', 1 << 20); p.start(); self.addCleanup(p.stop)

    def test_gzip_is_mapped_and_equal(self):
        d = ss.ungzip(gzip.compress(DATA), 'x')
        self.assertNotIsInstance(d, bytes); self.assertEqual(d[:], DATA)
        self.assertIsInstance(ss.ungzip(gzip.compress(b'small'), 'x'), bytes)

    def test_gzip_over_budget_or_cut(self):
        z = gzip.compress(bytes(40 << 20))
        with mock.patch.object(ss, 'GZIP_FLOOR', 1 << 20), self.assertRaises(SystemExit): ss.ungzip(z, 'x')
        with self.assertRaises(SystemExit): ss.ungzip(gzip.compress(DATA)[:-9], 'x')

    @unittest.skipUnless(Z, 'no zstd module')
    def test_zstd(self):
        z = Z.compress(DATA) + b'\x50\x2a\x4d\x18\x04\0\0\0abcd' + Z.compress(b'tail')
        Path(self.p).write_bytes(z)
        d = ss.unzs(self.p)
        self.assertNotIsInstance(d, bytes); self.assertEqual(d[:], DATA + b'tail')
        Path(self.p).write_bytes(Z.compress(DATA)[:-9])
        with self.assertRaises(Z.ZstdError): ss.unzs(self.p)

    def test_marker_search_past_spool(self):
        """A marker is found in a mapped file as in bytes (a bare mmap answers False: Ocarina of Time lost its 51,741 model shaders)"""
        d = ss.spooled([bytes(1 << 20), b'xxBNSH\0\0\0\0', bytes(1 << 20)])
        self.assertNotIsInstance(d, bytes)
        self.assertTrue(b'BNSH\0\0\0\0' in d and ss.may_hold_shaders(d))
        self.assertFalse(b'BAHS' in d)


if __name__ == '__main__': unittest.main()
