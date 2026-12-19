"""Legacy pak v4, v5, v7 and v8 footer and relative compression blocks."""
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'gfx/tools'))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import uepak


def fstr(s):
    b = s.encode() + b'\0'
    return struct.pack('<i', len(b)) + b


class PakV7(unittest.TestCase):
    def test_streamed_nup_reads_payload_once_in_order_and_stages_only_on_rewind(self):
        from test_nup import have_zstd, write_nup
        if not have_zstd(): self.skipTest('no zstd')
        from test_split_shared import inline, pixel, split
        from test_uepak_v9 import BLOCK, build_data, legacy_index
        import nup
        for reverse, space, worker in ((False, True, False), (True, True, False), (True, False, False), (True, True, True)):
            with self.subTest(reverse=reverse, space=space, worker=worker), tempfile.TemporaryDirectory() as tmp, patch.object(split, 'LARGE_LOCK', object() if worker else None):
                # Many small Zlib blocks inside the same outer zstd frame. The first
                # shader is repeated so the selected source still has to be A.
                root = Path(tmp)
                path = root / 'base/romfs/Game.pak'
                path.parent.mkdir(parents=True)
                body = bytes(4 * BLOCK) + inline(pixel(3))
                files = {name + '.uexp': (body, 1) for name in ('DCBA' if reverse else 'ABCD')}
                data, entries = build_data(files)
                idx = legacy_index('../../../', entries)
                foot = struct.pack('<BIIQQ20x', 0, uepak.PAK_MAGIC, 5, len(data), len(idx))
                path.write_bytes(data + idx + foot)
                source = f"{write_nup(root, root / 'Game.nup')}:base/romfs/Game.pak"
                with patch.object(nup, 'SMALL', 1), patch.dict(split._PAKS, clear=True):
                    jobs, _ = split.ue_legacy_jobs([(source, path.name)], parts=4)
                    # Open the index first so we only count payload reads.
                    out = split.Shaders()
                    split.ue_legacy_shaders(source, path.name, (), out)
                    pk = split._PAKS[source]
                    z = nup.zstd()
                    with pk.f, patch.object(z, 'ZstdFile', wraps=z.ZstdFile) as streams, patch.object(uepak.shutil, 'disk_usage') as usage:
                        usage.return_value.free = 1 << 30 if space else 0
                        self.assertIsInstance(pk.f.raw, nup._Zstd)
                        for _, rel, (_, names) in jobs:
                            self.assertIsNone(split.ue_legacy_shaders(source, rel, names, out))
                        self.assertEqual(len(out), 4)
                        self.assertEqual(len(out.uniq), 1)
                        self.assertEqual(next(iter(out.uniq.values()))[0], f'/Game.pak#A.uexp#UE{4 * BLOCK + 4:x}')
                        if space and not worker: self.assertLessEqual(streams.call_count, 2 if reverse else 1)
                        self.assertEqual(pk.f.raw.tmp is not None, reverse and space and not worker)
                        self.assertEqual(usage.call_count, int(reverse and not worker))
                        empty = root / 'empty.dat'
                        empty.write_bytes(b'')
                        split.scan_file_in((str(empty), empty.name))
                        self.assertTrue(pk.f.closed)

    def test_legacy_entries(self):
        for version in (4, 5, 7, 8):
            for compressed in (False, True):
                with self.subTest(version=version, compressed=compressed):
                    raw = b'LSLG-test-shader' * 64
                    data = zlib.compress(raw) if compressed else raw
                    off = 128
                    head = 73 if compressed else 53

                    entry = struct.pack(
                        '<qqqi', off, len(data), len(raw),
                        int(compressed)
                    ) + hashlib.sha1(data).digest()

                    if compressed:
                        start = head + (off if version < 5 else 0)
                        entry += struct.pack(
                            '<iqq', 1, start, start + len(data)
                        )

                    entry += struct.pack('<BI', 0, len(raw))
                    body = bytes(off) + entry + data
                    shared = version == 5 and compressed
                    member = 'test.ushaderbytecode' if shared else 'test.bin'
                    index = (
                        fstr('../../../') +
                        struct.pack('<i', 1) +
                        fstr(member) + entry
                    )
                    footer = struct.pack(
                        '<BIIQQ', 0, uepak.PAK_MAGIC,
                        version, len(body), len(index)
                    ) + hashlib.sha1(index).digest()
                    if version == 8:
                        footer = bytes(16) + footer + b'Zlib' + bytes(156)

                    with tempfile.TemporaryDirectory() as tmp:
                        p = Path(tmp) / 'test.pak'
                        p.write_bytes(body + index + footer)
                        pak = uepak.Pak(str(p))
                        try:
                            self.assertEqual(pak.version, version)
                            self.assertEqual(pak.count, 1)
                            self.assertEqual(pak.read(member), raw)
                            self.assertIs(uepak.inline_shaders(p), not shared)
                        finally:
                            pak.f.close()


if __name__ == '__main__':
    unittest.main()
