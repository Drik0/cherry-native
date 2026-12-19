"""Full Prepare cache boundaries, interrupted writes and shader dependencies."""
import concurrent.futures
import json
from pathlib import Path
import os
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

REPO = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(REPO / 'dm/gfx/tools'), str(REPO / 'scripts')]
with patch.dict(os.environ, DM_GAME='0400486024DEC000'):
    import prepare_shaders as shaders
    import prepare_split
    import pack_android


class Prepare(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_decode_bounds_and_multiple_frames(self):
        scan = prepare_split.PrepareScan(None, 1, None)
        zstd = prepare_split.split.zstd_mod()
        frame = zstd.compress(b'hello')
        self.assertEqual(scan.decode(frame, None), b'hello')
        self.assertIsNone(scan.decode(frame[:-1], None))
        self.assertIsNone(scan.decode(frame + frame, None))
        with patch.object(prepare_split, 'OUTPUT_LIMIT', 3):
            self.assertIsNone(scan.decode(frame, None))
        path = self.root / 'p.zs'
        path.write_bytes(frame)
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            scan = prepare_split.PrepareScan(pool, 2, None)
            self.assertIsNone(scan.submit((str(path), 'p.zs', ('range',))))
            with patch.object(prepare_split, 'INPUT_LIMIT', 1):
                self.assertIsNone(scan.submit((str(path), 'p.zs')))

    def test_split_cache_replaces_changed_content_and_rejects_a_torn_entry(self):
        from dm.tools.tests.test_split_targeted import bnsh, ps, vs
        scan = prepare_split.PrepareScan(None, 1, self.root)
        split = prepare_split.split
        def read(n):
            return scan.buffer(bnsh(vs(1), ps(n)), 'shader.zs', 'shader.zs', split.ZSTD_MAGIC, split.Shaders(), {})
        original = read(1)
        self.assertEqual(read(1), original)
        self.assertEqual(scan.hits, 1)
        changed = read(2)
        self.assertNotEqual(changed, original)
        slot, = self.root.iterdir()
        slot.write_bytes(slot.read_bytes()[:-1])
        self.assertEqual(read(2), changed)
        self.assertEqual(scan.hits, 1)
        self.assertEqual(read(2), changed)
        self.assertEqual(scan.hits, 2)

    def test_masked_control_bytes_are_still_translation_inputs(self):
        split = prepare_split.split
        ctl = bytearray(0x880)
        struct.pack_into('<I', ctl, 0x20, len(ctl))
        code = b'code'
        with patch.object(split, 'KEY_SKIP', (0x770, 4)):
            key = split.skey(bytes(ctl), code)
            path = self.root / 'ps_test.bin'
            rows = {(path.name, 0): [path.name, '0', 'pixel', key, '/source']}
            path.write_bytes(split.package_record(ctl, code))
            first = shaders.record_hashes(self.root, rows)
            self.assertIn(key, first)
            ctl[0x770] = 9
            self.assertEqual(split.skey(bytes(ctl), code), key)
            path.write_bytes(split.package_record(ctl, code))
            self.assertNotEqual(shaders.record_hashes(self.root, rows)[key], first[key])
            path.write_bytes(split.EMPTY_RECORD)
            self.assertFalse(shaders.record_hashes(self.root, rows))

    def result(self, key):
        h = json.dumps(dict(key=key, inputs='old', st='ok', modules=[[0, 3, 3, 0]])).encode()
        p = self.root / (key + '.r')
        p.write_bytes(b'DMVKRES1' + struct.pack('<I', len(h)) + h + b'abc')
        return p

    def test_only_whole_matching_results_and_their_dependents_survive(self):
        keys = ['pixel', 'vertex', 'compute', 'changed', 'interrupted']
        files = {k: self.result(k) for k in keys}
        proofs = {k: k for k in keys}
        old = dict(keys=proofs, inputs='old', results={k: shaders.file_hash(p) for k, p in files.items()})
        (self.root / 'proofs.json').write_text(json.dumps(old))
        files['pixel'].write_bytes(files['pixel'].read_bytes()[:-1] + b'x')
        files['interrupted'].write_bytes(files['interrupted'].read_bytes()[:6])
        proofs['changed'] = 'new record'
        self.assertEqual(shaders.retained_results(self.root, proofs, {'vertex': {'pixel'}}, 'new'), 1)
        self.assertEqual([p.stem for p in self.root.glob('*.r')], ['compute'])
        self.assertIn(b'"inputs":"new"', files['compute'].read_bytes())
        self.assertTrue(files['compute'].read_bytes().endswith(b'abc'))

    def test_index_needs_exact_inputs_and_complete_pixel_dependencies(self):
        vs, ps, cs = ['%016x' % i for i in (1, 2, 3)]
        proofs = {k: k * 4 for k in (vs, ps, cs)}
        path = self.root / 'build.tsv'
        shaders.save_index(path, proofs, {vs: {ps}}, {vs: vs, cs: cs})
        self.assertEqual(shaders.indexed_hashes(self.root, proofs), {cs: cs})
        outputs = {k: k for k in proofs}
        shaders.save_index(path, proofs, {vs: {ps}}, outputs)
        self.assertEqual(shaders.indexed_hashes(self.root, proofs), outputs)
        self.assertEqual(shaders.indexed_hashes(self.root, {vs: 'changed', cs: proofs[cs]}), {cs: cs})
        path.write_bytes(path.read_bytes()[:-2])
        self.assertEqual(shaders.indexed_hashes(self.root, proofs), {vs: vs, ps: ps})

    def test_only_a_checked_previous_result_can_migrate(self):
        keys = ('verified', 'changed', 'damaged', 'other')
        files = {}
        for key in keys:
            path = self.result(key)
            raw = path.read_bytes()
            head = json.loads(raw[12:-3])
            head['vk'] = 'ffef6249a256' if key != 'other' else 'unknown'
            h = json.dumps(head).encode()
            path.write_bytes(raw[:8] + struct.pack('<I', len(h)) + h + raw[-3:])
            files[key] = path
        old = dict(keys=dict.fromkeys(keys, 'before'), inputs='old', results={k: shaders.file_hash(p) for k, p in files.items()})
        (self.root / 'proofs.json').write_text(json.dumps(old))
        files['damaged'].write_bytes(files['damaged'].read_bytes()[:-1] + b'x')
        def migrate(v):
            return {**old['keys'], 'changed': 'different'} if v == 'ffef6249a256' else {}
        self.assertEqual(shaders.retained_results(self.root, dict.fromkeys(keys, 'after'), {}, 'new', migrate), 1)
        self.assertEqual([p.stem for p in self.root.glob('*.r')], ['verified'])
        self.assertEqual(json.loads(files['verified'].read_bytes()[12:-3])['vk'], '88438aab141a')

    def test_a_same_output_tool_change_keeps_the_cache(self):
        apk = self.root / 'a.apk'
        with zipfile.ZipFile(apk, 'w') as z:
            for n in ('assets/pack/python.zip', 'lib/arm64-v8a/libpython3.14.so', 'lib/arm64-v8a/libdmsh_xlate.so', 'lib/arm64-v8a/libSPIRV-Tools-shared.so'): z.writestr(n, n)
        real = shaders.file_hash
        def tool_id(**edited):   # the APK's tools with these files' contents changed
            with patch.object(shaders, 'file_hash', lambda p: edited.get(p.name) or real(p)), \
                 patch.dict(os.environ, XLATE='libdmsh_xlate.so', SPIRV_VAL='libSPIRV-Tools-shared.so'):
                return shaders.tool_id(str(apk))
        base = tool_id()
        self.assertEqual(tool_id(**{'vk_android_build.py': 'edited', 'shader_split.py': 'edited', 'vk_android_same.tsv': 'a new row'}), base)
        self.assertNotEqual(tool_id(**{'dmsh_chain_vk.h': 'another library version'}), base)
        self.assertNotEqual(tool_id(**{'prepare_shaders.py': 'edited'}), base)

    def test_variant_promotes_only_an_equivalent_key_with_its_own_suffix(self):
        out = self.root / '43'
        out.mkdir()
        (out / 'main.patched.bin').write_bytes(b'code')
        marker = out / 'main.android.key'
        marker.write_text('old variant=43\n')
        with patch.object(pack_android, 'variants', return_value=[('43', ['main'])]), \
             patch.object(pack_android, 'shared_patches_only', return_value='0'), \
             patch.object(pack_android, 'rewrite_keys', return_value=['new', 'old']):
            pack_android.rewrite_variants(None, {'main': None}, self.root, None, reuse='1')
        self.assertEqual(marker.read_text(), 'new variant=43\n')


if __name__ == '__main__':
    unittest.main()
