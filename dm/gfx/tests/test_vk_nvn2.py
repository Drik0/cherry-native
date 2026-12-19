"""NVN2 stage constants and Vulkan storage-image reductions through the offline translator."""
import ast
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1] / 'tools'
sys.path.insert(0, str(TOOLS))
import dmsh_ampere
import dmsh_abi as abi
import vk_android_spv as spv

XLATE = os.environ.get('DMSH_TEST_XLATE')


def functions():
    ns = dict(os=os, struct=struct, dmsh_ampere=dmsh_ampere, FACTS={}, re=re, abi=abi,
              VK=dict(DIM_UINT=128, DIM_SINT=64, DIM_MASK=7))
    for file, names in [('dmsh_build.py', ('job_for', 'decode_ubo_tex')), ('vk_android_build.py', ('dim_byte',))]:
        tree = ast.parse((TOOLS / file).read_text())
        funcs = [n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name in names]
        exec(compile(ast.Module(funcs, []), file, 'exec'), ns)
    return ns


NS = functions()


def inst(hi, lo):
    return struct.pack('<QQ', lo, hi)


EXIT = inst(0x000fea0003800000, 0x794d)


class StageBanks(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.work = Path(folder.name)

    def job(self, stage, code=EXIT, words=0):
        ctl = bytearray(0xd8)
        struct.pack_into('<II', ctl, 0, dmsh_ampere.CTL_MAGIC, dmsh_ampere.CTL_VERSION)
        struct.pack_into('<I', ctl, 0x38, len(code))
        ctl[0xaa] = words
        ctl[0xb3] = 3
        ctl[0xba] = 0x40
        job, _ = NS['job_for']('k', stage, bytes(0x38) + code + ctl, self.work)
        job.update(ssbo_align=16, local=[32, 1, 1])
        return job

    def test_banks(self):
        for stage, bank in zip(('vs', 'hs', 'ds', 'gs', 'ps', 'ts', 'ms'), (25, 26, 27, 28, 29, 25, 26)):
            self.assertEqual(self.job(stage)['stage_bank'], bank)
        self.assertEqual(self.job('cs', words=6)['nvn2_cs'], [0, 0, 3, 64, 0, 0, 0, 24])
        self.assertEqual(NS['decode_ubo_tex']('cp_t_cb24_40', push=True), ((21, 256), (21, 256)))
        self.assertIsNone(NS['decode_ubo_tex']('cp_t_cb17_40', push=True))

    def translate(self, job):
        jobs = self.work / 'jobs.json'
        jobs.write_text(json.dumps([job]))
        r = subprocess.run([XLATE, jobs, self.work], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return spv.Module((self.work / 'k.spv').read_bytes())

    @unittest.skipUnless(XLATE, 'set DMSH_TEST_XLATE')
    def test_pixel_uldc(self):
        header = bytearray(0x80)
        struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
        struct.pack_into('<I', header, 18 * 4, 0xf)
        code = header + inst(0x000fe40000000a00, 0x0740000000047ab9) + EXIT
        self.translate(self.job('ps', code))

    @unittest.skipUnless(XLATE and shutil.which('spirv-val'), 'needs offline translator and spirv-val')
    def test_single_atomic_with_bounds_check(self):
        for op, expected in ((1, 237), (2, 239)):
            with self.subTest(op=op):
                code = inst(0x000fe2000010e000 | (2 << 9) | (op << 23), 0x60000c000400759f) + EXIT
                m = self.translate(self.job('cs', code))
                self.assertEqual(spv.wide_image_atomics(m), 1)
                self.assertEqual(spv.wide_image_atomics(m), 0)
                self.assertTrue({11, 12, 5016}.issubset(m.caps))
                atom, = [x for x in m.ins if x[0] & 0xffff in (237, 239)]
                self.assertEqual((atom[0] & 0xffff, m.int_type(atom[1])), (expected, (64, 0)))
                self.assertTrue(any(x[0] & 0xffff == 104 for x in m.ins))
                dim, = [r['dim'] for r in m.resources() if r['desc'] == spv.VK_STORAGE_IMAGE]
                self.assertEqual(NS['dim_byte'](json.loads(json.dumps(dim))), 1 | 64 | 128)
                spv.strip_unused_caps(m)
                subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', '-'], input=m.data(), check=True)

    @unittest.skipUnless(XLATE, 'set DMSH_TEST_XLATE')
    def test_only_paired_markers(self):
        base = 0x000fe2000010e000 | (2 << 23)
        def module(size):
            return self.translate(self.job('cs', inst(base | (size << 9), 0x60000c000400759f) + EXIT))
        m = module(0)
        data = m.data()
        self.assertEqual(spv.wide_image_atomics(m), 0)
        self.assertEqual(data, m.data())
        m = module(2)
        i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff == 239)
        del m.ins[i]
        with self.assertRaisesRegex(ValueError, 'unpaired'):
            spv.wide_image_atomics(m)
        m = module(2)
        i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff == 239)
        x = m.ins[i]
        m.ins.insert(i + 2, [4 << 16 | spv.OP_COPY_OBJECT, x[1], m.new_id(), x[2]])
        with self.assertRaisesRegex(ValueError, 'reused'):
            spv.wide_image_atomics(m)
