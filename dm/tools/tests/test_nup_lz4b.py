"""nup.py codec 2 (LZ4B: a container of LZ4 blocks) in the layout of the packers that write it (extents after the superblock, the TOC last), and the shader
split's handling of large files. A .nup of nup_pack.py is rewritten to that layout. No game files needed."""
import contextlib
import hashlib
import io
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(REPO / 'dm/tools'), str(REPO / 'dm/gfx/tools'), str(REPO / 'dm/tools/tests')]
os.environ.setdefault('DM_GAME', '0100000000010000')
import nup
import romfs
import shader_split as ss
import test_nup
import lz4.block

BS = 1 << 16
NOISE = b''.join(hashlib.sha256(b'%d' % i).digest() for i in range(BS // 32))   # a block LZ4 cannot shrink: stored raw
DATA = bytes(range(256)) * 600 + NOISE * 2 + b'tail' * 5000


def lz4b(data):
    blocks = []
    for i in range(0, len(data), BS):
        b = data[i:i + BS]; c = lz4.block.compress(b, store_size=False); blocks.append(c if len(c) < len(b) else b)
    at = 16 + 8 * (len(blocks) + 1); offs = [at]
    for b in blocks: at += len(b); offs.append(at)
    return struct.pack('<4sIQ', b'LZ4B', 16, len(blocks)) + struct.pack(f'<{len(offs)}Q', *offs) + b''.join(blocks)


def repack(src, out):
    """src (raw extents, the TOC first) as codec 2 with the TOC last"""
    n = nup.open_nup(src); toc = bytearray(n.toc); body = bytearray()
    for i in range(n.nf):
        at = n.o_file + nup.FILE.size * i; r = list(nup.FILE.unpack_from(toc, at))
        if not r[2]: continue
        ext = lz4b(n.read(n.nd + i)); body += bytes(-len(body) % 16)
        r[3], r[4], r[6] = nup.SB.size + len(body), len(ext), nup.LZ4B; body += ext
        nup.FILE.pack_into(toc, at, *r)
    body += bytes(-len(body) % 16); sb = list(nup.SB.unpack(src.read_bytes()[:nup.SB.size])); off = nup.SB.size + len(body)
    sb[3], sb[4], sb[5], sb[6], sb[7] = off, len(toc), hashlib.sha256(toc).digest(), off + len(toc), sum(n.file_size(n.nd + i) for i in range(n.nf))
    out.write_bytes(nup.SB.pack(*sb) + body + toc)
    return out


class Lz4b(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.td = tempfile.TemporaryDirectory(); root = Path(cls.td.name).resolve(); cls.dump = root / 'Game'; test_nup.dump(cls.dump)
        (cls.dump / 'base/romfs/big').write_bytes(DATA)
        cls.nup = repack(test_nup.write_nup(cls.dump, root / 'raw.nup', '--raw'), root / 'Game.nup')

    @classmethod
    def tearDownClass(cls): cls.td.cleanup()

    def test_every_file_reads_as_the_dump(self):
        top = romfs.Path(str(self.nup) + ':base/romfs'); want = self.dump / 'base/romfs'; seen = 0
        for p in want.rglob('*'):
            if p.is_file(): self.assertEqual((top / p.relative_to(want).as_posix()).read_bytes(), p.read_bytes(), p); seen += 1
        self.assertGreater(seen, 5)

    def test_reads_at_any_place(self):
        n = nup.open_nup(self.nup); k = n.node('base/romfs/big'); self.assertEqual(n.record(k)[4], nup.LZ4B)
        with n.open(k) as f:
            for at, ln in ((0, 10), (BS - 3, 6), (BS * 2 - 1, BS + 2), (len(DATA) - 5, 50), (len(DATA) + 9, 4), (7, len(DATA))):
                f.seek(at); self.assertEqual(f.read(ln), DATA[at:at + ln])
            f.seek(100); self.assertEqual(f.read(), DATA[100:])
            f.seek(BS + 1); self.assertEqual(os.read(f.fileno(), 4) if f.seek(0) else os.fstat(f.fileno()).st_size, len(DATA))   # fileno(): the plain content
            self.assertEqual(f.read(), DATA)

    def test_a_damaged_block_is_named(self):
        n = nup.open_nup(self.nup); off = n.record(n.node('base/romfs/big'))[1]; bad = Path(self.td.name) / 'bad.nup'; d = bytearray(self.nup.read_bytes())
        first, second = struct.unpack_from('<2Q', d, off + 16); d[off + first:off + second] = b'\xff' * (second - first); bad.write_bytes(d)
        m = nup.open_nup(bad)
        with m.open(m.node('base/romfs/big')) as f, self.assertRaisesRegex(nup.Error, 'LZ4B block 0 .*damaged'): f.read()


class LargeFiles(unittest.TestCase):
    def scan(self, data, name='assets.bin'):
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()):
            p = Path(t) / name; p.write_bytes(data)
            with mock.patch.object(ss, 'STREAM_FILE', 1 << 20), mock.patch.object(ss, 'whole_bytes', side_effect=MemoryError): return ss.scan_file((str(p), name))

    def test_one_without_a_control_section_is_not_read_whole(self):
        self.assertEqual(self.scan(bytes(16) + b'asset data' * 300000)[1:], ({}, set(), {}))

    def test_a_control_section_is_found_across_pieces(self):
        piece = 8 << 20
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()):
            p = Path(t) / 'a'
            for at in (64, piece - 5, piece - 1, piece + 1, 2 * piece - 3):
                d = bytearray(2 * piece + 64); d[at:at + 8] = ss.CTL_MAGIC + b'\1\0\0\0'; p.write_bytes(d)
                self.assertTrue(ss.holds_control(str(p), 'a'), at)
            p.write_bytes(bytes(2 * piece + 64)); self.assertFalse(ss.holds_control(str(p), 'a'))


if __name__ == '__main__': unittest.main()
