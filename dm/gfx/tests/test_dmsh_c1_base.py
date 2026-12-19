#!/usr/bin/env python3
"""A storage buffer address plus a word of the shader's own constants (c[1]): the base is the address, never the c[1] word (GlobalToStorage.cs CanHoldBaseAddress).
Needs DMSH_TEST_XLATE (the translator)."""
import json, os, struct, subprocess, tempfile, unittest
from pathlib import Path

CODE = ((0x000fe20000000f00, 0x0600000000027a02),   # hi, lo: R2 = c24[0]
        (0x000fe20000000f00, 0x0600010000037a02),   # R3 = c24[4]
        (0x000fe20007ffe0ff, 0x0040000002027a10),   # R2 = R2 + c1[0]
        (0x000ea200001e1900, 0x0000000002047981),   # LDG R4, [R2]
        (0x0001e20000100900, 0x0000040402007986),   # STG [R2 + 4], R4
        (0x000fea0003800000, 0x000000000000794d))   # EXIT


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class ShaderConstantsBase(unittest.TestCase):
    def test_push_address_is_the_base(self):
        with tempfile.TemporaryDirectory(prefix='c1_base_') as d:
            work = Path(d); (work / 'k.bin').write_bytes(b''.join(struct.pack('<QQ', lo, hi) for hi, lo in CODE))
            (work / 'jobs.json').write_text(json.dumps([dict(key='k', stage='cs', arch='sm86', code=str(work / 'k.bin'), tex={}, img={}, attr={}, fout={}, local=[1, 1, 1],
                                                             ssbo_align=64, c1='70000000' + '00' * 12, nvn2_cs=[0, 0, 3, 0x40, 0])]))
            r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            sbufs = json.loads((work / 'k.res.json').read_text())['sbufs']
        self.assertEqual([(b['cb_slot'], b['cb_offset']) for b in sbufs], [(24, 0)])


if __name__ == '__main__':
    unittest.main()
