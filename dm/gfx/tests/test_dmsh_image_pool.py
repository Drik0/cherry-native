#!/usr/bin/env python3
"""Ampere image instructions whose handle the translator cannot trace to a slot (dmsh_xlate, arch sm86): they index the image table of descriptor set 1 by texture ID
(dmsh_abi_vk.h DMSH_VK_KIND_IMG_POOL), also through a uniform register (SULD 0xf97, SUST 0xf9b). The programs are upstream seedds/nxnative's; the checks read the SPIR-V the
Android library is built from. Needs DMSH_TEST_XLATE (the translator). vk_android_spv.py adds the format-less image
capabilities later, so these modules are not validated here."""
import json, os, struct, subprocess, tempfile, unittest
from pathlib import Path

EXIT = (0x000fea0003800000, 0x000000000000794d)   # hi, lo: EXIT
MOV_R12_C4 = (0x000fe20000000f00, 0x01000000000c7a02)   # R12 = c4[0]
AND_R12 = (0x000fe400078ec0ff, 0x00007fff0c0c7812)      # R12 = R12 & 0x7fff: a computed handle
R2UR = (0x000fe20000000000, 0x000000000c0473c2)         # R2UR UR4, R12
SULD_UR = (0x000f6200081e0f00, 0x6000040002047f97)      # SULD.P.2D.IGN R4, [R2], UR4
USE_R4 = (0x020ea200001ee000, 0x00000c04030c7593)       # SUATOM: R4 added into a bound image after the load's barrier
SUST_UR = (0x0001e20008100f00, 0x6000040402007f9b)      # SUST.P.2D.IGN [R2], R4, UR4
SUST_3D = (0x000fe20000000f0c, (5 << 61) | (4 << 32) | 0x799c)    # SUST.P.3D [R0], R4, R12
SUST_BUF = (0x000fe20000000f0c, (1 << 61) | (4 << 32) | 0x799c)   # SUST.P.1D_BUFFER [R0], R4, R12
OP_NAME, OP_CONSTANT, OP_TYPE_ARRAY, OP_TYPE_POINTER, OP_VARIABLE = 5, 43, 28, 32, 59


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class ImagePool(unittest.TestCase):
    def arrays(self, *code):
        """→ {name: array length} of the module's image arrays"""
        with tempfile.TemporaryDirectory(prefix='image_pool_') as d:
            work = Path(d); (work / 'k.bin').write_bytes(b''.join(struct.pack('<QQ', lo, hi) for hi, lo in code + (EXIT,)))
            (work / 'jobs.json').write_text(json.dumps([dict(key='k', stage='cs', arch='sm86', code=str(work / 'k.bin'), tex={}, img={}, attr={}, fout={}, local=[32, 1, 1], debug=True,
                                                             nvn2_cs=[0, 0, 3, 0x40, 0])]))
            r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            data = (work / 'k.spv').read_bytes()
        w, i = struct.unpack(f'<{len(data) // 4}I', data), 5
        names, const, arr, ptr, var = {}, {}, {}, {}, {}
        while i < len(w):
            n, op, a = w[i] >> 16, w[i] & 0xffff, w[i + 1:i + (w[i] >> 16)]
            if op == OP_NAME: names[a[0]] = struct.pack(f'<{len(a) - 1}I', *a[1:]).split(b'\0')[0].decode()
            elif op == OP_CONSTANT: const[a[1]] = a[2]
            elif op == OP_TYPE_ARRAY: arr[a[0]] = a[2]
            elif op == OP_TYPE_POINTER: ptr[a[0]] = a[2]
            elif op == OP_VARIABLE: var[a[1]] = a[0]
            i += n
        return {names.get(v, ''): const[arr[ptr[t]]] for v, t in var.items() if ptr[t] in arr and names.get(v, '').startswith('cp_i')}

    def test_load_through_a_uniform_register(self):
        self.assertEqual(self.arrays(MOV_R12_C4, AND_R12, R2UR, SULD_UR, USE_R4), {'cp_i2d_cb0_40000000_': 1 << 16})

    def test_store_through_a_uniform_register(self):
        self.assertEqual(self.arrays(MOV_R12_C4, AND_R12, R2UR, SUST_UR), {'cp_i2d_cb0_40000000_': 1 << 16})

    def test_computed_3d_store(self):
        self.assertEqual(self.arrays(MOV_R12_C4, AND_R12, SUST_3D), {'cp_i3d_cb0_40000000_': 1 << 16})

    def test_buffer_image_is_not_in_the_table(self):   # the table holds STORAGE_IMAGE descriptors only
        self.assertNotIn(1 << 16, self.arrays(MOV_R12_C4, AND_R12, SUST_BUF).values())


if __name__ == '__main__':
    unittest.main()
