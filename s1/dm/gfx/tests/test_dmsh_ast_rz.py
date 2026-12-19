#!/usr/bin/env python3
"""A vector attribute store whose source register runs into RZ, through the offline translator: every component from RZ on stores 0, as the hardware reads RZ.
The translator stopped at RZ, so AST.128 a[0x80], RZ stored only x and left y, z and w as they were: in a geometry shader that emits in a loop, the values of
the previous emit or undefined ones (Xenoblade Chronicles 3 - Nintendo Switch 2 Edition's particle spawn, captured by transform feedback). The Android job options,
a vertex stage with a zero SPH. Set DMSH_TEST_XLATE to the offline translator."""
import json, os, struct, subprocess, tempfile, unittest
from pathlib import Path

EXIT = (0x000fea0003800000, 0x000000000000794d)   # hi, lo: EXIT
AST128_RZ = (0x000fe80000000c00, 0x000080ffff007322)   # AST.128 a[0x80], RZ (Xenoblade Chronicles 3's 3bbe5e30a4eb784a has it at a[0xc0], 0x9a0)
AST96_RZ = (0x000fe20000000800, 0x000080ffff007322)    # AST.96 a[0x80], RZ (the same shader at 0x940)


def inst(hi, lo): return struct.pack('<QQ', lo, hi)
def program(*code): return bytes(0x80) + b''.join(inst(*i) for i in code) + inst(*EXIT)   # a zero SPH (no local memory), as the code area of a graphics stage


def zero_stores(spv):
    """The components of the Location 0 output that a store of the constant 0 writes (through OpAccessChain with a constant index)"""
    w = struct.unpack(f'<{len(spv) // 4}I', spv); i = 5; loc0 = set(); consts = {}; zero = set(); chains = {}; out = set()
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xffff
        if op == 71 and w[i + 2] == 30 and w[i + 3] == 0: loc0.add(w[i + 1])             # OpDecorate <id> Location 0
        elif op == 43: consts[w[i + 2]] = w[i + 3]                                         # OpConstant <type> <id> <value>
        elif op == 46: zero.add(w[i + 2])                                                  # OpConstantNull
        elif op == 124 and consts.get(w[i + 3]) == 0: zero.add(w[i + 2])                   # OpBitcast of a 0 constant
        elif op == 65 and n == 5: chains[w[i + 2]] = (w[i + 3], w[i + 4])                  # OpAccessChain <type> <id> <base> <index>
        elif op == 62:                                                                     # OpStore <pointer> <object>
            p, v = w[i + 1], w[i + 2]
            if p in chains and chains[p][0] in loc0 and (v in zero or consts.get(v) == 0): out.add(consts.get(chains[p][1]))
        i += n
    return out


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class VectorStoreFromRz(unittest.TestCase):
    ANDROID = dict(subgroup_size=64, ssbo_align=64, gs_passthrough=False)

    def stores(self, *code):
        with tempfile.TemporaryDirectory(prefix='ast_rz_') as d:
            work = Path(d); (work / 'k.bin').write_bytes(program(*code))
            job = dict(key='k', stage='vs', code=str(work / 'k.bin'), arch='sm86', tex={}, img={}, attr={}, fout={}, debug=True, **self.ANDROID)
            (work / 'jobs.json').write_text(json.dumps([job]))
            r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            return zero_stores((work / 'k.spv').read_bytes())

    def test_ast128_from_rz_stores_four_zeros(self): self.assertEqual(self.stores(AST128_RZ), {0, 1, 2, 3})
    def test_ast96_from_rz_stores_three_zeros(self): self.assertEqual(self.stores(AST96_RZ), {0, 1, 2})


if __name__ == '__main__': unittest.main()
