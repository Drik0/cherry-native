"""Ampere control flow through the Android SPIR-V path."""
import os
import struct
import unittest

from test_dmsh_android_inputs import instructions, translate
from test_dmsh_ampere_alu import EXIT, inst
from test_dmsh_control_flow import WORK, bra, branch, ldc


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class ShaderPerf(unittest.TestCase):
    def shader(self, program, targets=()):
        code = b''.join(inst(*op) for op in [*program, EXIT])
        table = b''.join(struct.pack('<i', (t - 2) * 16) for t in targets)
        spv = translate(self, code, arch='sm86', nvn2_cs=[0, 0, 3, 0x40, 0], c1=table.hex(),
                        subgroup_size=64, ssbo_align=64, gs_passthrough=False)
        ops = list(instructions(spv))
        return ops

    def test_switch_loop(self):
        add = (0x000fc80007ffe0ff, 0x000000010c0c7810)
        compare = (0x000fda0003f06270, 0x000001000c00780c)
        ops = self.shader([ldc(1, 2, 0), branch(0x949, 0, ra=1), WORK, bra(3, 7), WORK, bra(5, 7),
                     WORK, add, compare, bra(9, 0, pred=0)], (2, 4, 6))
        codes = [op for op, _ in ops]
        self.assertEqual(codes.count(234), 3)  # One atomic add per target.
        self.assertEqual(codes.count(246), 1)  # One loop.
        self.assertLessEqual(codes.count(250), 6)  # Three bounds checks, two cases and the loop.

    def test_switch_fallthrough(self):
        ops = self.shader([ldc(1, 2, 0), branch(0x949, 0, ra=1), WORK, WORK, bra(4, 6), WORK], (3, 2, 5))
        # Target 3 has a second predecessor. Compare 5 and 3 first so 2 can fall through to 3.
        constants = {a[1]: a[2] for op, a in ops if op == 43}
        self.assertEqual([constants.get(a[-1]) for op, a in ops if op == 170], [80, 48])
        self.assertEqual(sum(op == 234 for op, _ in ops), 3)
