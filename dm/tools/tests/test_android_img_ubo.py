"""Images whose handle the game keeps in its own uniform buffer (dmsh_abi_vk.h DMSH_VK_KIND_IMG_UBO; Unreal Engine 5.6 on the Switch 2: Orbitals' compute shaders read every
image's handle from c[3]): the binding name the translator gives them decodes to the uniform slot and byte offset (vk_android_build.py ubo_img), and only those names do.
The function is taken from the tool's source by name, as the delta tests take theirs; the tool itself sets up a game at import."""
import ast
from pathlib import Path
import re
import sys
import unittest

REPO = Path(__file__).resolve().parents[3]


sys.path.insert(0, str(REPO / 'dm/gfx/tools'))
import dmsh_abi as abi


def tool_function(name):
    src = (REPO / 'dm/gfx/tools/vk_android_build.py').read_text(encoding='utf-8')
    node = next(n for n in ast.parse(src).body if isinstance(n, ast.FunctionDef) and n.name == name)
    ns = {'re': re, 'abi': abi}
    exec(compile(ast.Module([node], []), 'vk_android_build.py', 'exec'), ns)
    return ns[name]


class UboImg(unittest.TestCase):
    ubo_img = staticmethod(tool_function('ubo_img'))

    def test_orbitals_names(self):   # cp_i_cb3_<handle>_: c[3] (uniform slot 0), the handle's word
        self.assertEqual(self.ubo_img('cp_i_cb3_0_'), (0, 0))
        self.assertEqual(self.ubo_img('cp_i_cb3_E_'), (0, 0x38))
        self.assertEqual(self.ubo_img('fp_i_cb3_4_'), (0, 0x10))

    def test_pushed_image(self):
        self.assertEqual(self.ubo_img('cp_i_cb24_40_rg32ui'), (abi.PUSH_BANK - 3, abi.PUSH_SIZE))

    def test_other_uniform_slots(self):
        self.assertEqual(self.ubo_img('cp_i2d_cb7_2A'), (4, 0xA8))
        self.assertEqual(self.ubo_img('vp_i_cb16_1'), (13, 4))

    def test_not_an_image_in_a_uniform_buffer(self):
        self.assertIsNone(self.ubo_img('cp_i_cb2_10'))         # bank 2: the driver's image slots (dmsh_build.decode_tex)
        self.assertIsNone(self.ubo_img('cp_t_cb3_0'))          # a texture: tex_ubo's (decode_ubo_tex)
        self.assertIsNone(self.ubo_img('cp_i_cb17_0'))         # past the 14 uniform slots
        self.assertIsNone(self.ubo_img('cp_i_cb3_1000000A'))   # a handle that is not one word (type 1)
        self.assertIsNone(self.ubo_img('cp_s3'))


class ImgPool(unittest.TestCase):
    """An image handle picked at run time (The Witcher 3 on the Switch 2 reads it from a storage buffer) indexes the image table of set 1"""

    def classify(self, name, count, desc):
        import vk_android_spv as spv
        src = (REPO / 'dm/gfx/tools/vk_android_build.py').read_text(encoding='utf-8')
        parts = [n for n in ast.parse(src).body if (isinstance(n, ast.FunctionDef) and n.name in ('classify', 'ubo_img')) or
                 (isinstance(n, ast.Assign) and getattr(n.targets[0], 'id', '') == 'POOL_SUFFIX')]
        none = lambda *a, **k: None
        ns = {'re': re, 'abi': abi, 'spv': spv, 'NS': {'decode_ubo_tex': none, 'c2_array': none, 'decode_tex': none}}
        exec(compile(ast.Module(parts, []), 'vk_android_build.py', 'exec'), ns)
        return ns['classify']('cs', {'name': name, 'desc': getattr(spv, desc), 'count': count, 'dim': None, 'id': 1, 'binding': 0}, {}, None)['kind']

    def test_kinds(self):
        for n in ('cp_i2d_cb0_40000000_', 'cp_i2da_cb0_40000000_', 'cp_i2d_cb0_40000000_r32ui'):
            self.assertEqual(self.classify(n, 1 << 16, 'VK_STORAGE_IMAGE'), abi.KIND_IMG_POOL)
        self.assertNotEqual(self.classify('cp_ib_cb0_40000000_', 32, 'VK_STORAGE_TEXEL'), abi.KIND_IMG_POOL)   # buffer images keep set 0's arrays


if __name__ == '__main__':
    unittest.main()
