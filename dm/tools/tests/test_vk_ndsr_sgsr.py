"""Packed UNORM SGSR and Lite eligibility and the embedded shader's RGB/alpha store."""
from pathlib import Path
import math
import operator
import re
import shutil
import struct
import subprocess
import tempfile
import unittest


DM = Path(__file__).resolve().parents[2]
VK = DM / "gfx/vk_android"


class PackedUnormSgsr(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "C compiler needed")
    def test_geometry_formats_and_device_features(self):
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>
#include "nvn.h"

typedef struct {
    VkImage img;
    struct { VkFormat vk; } f;
    struct { int target; } d;
    VkImageAspectFlags aspect;
    VkImageUsageFlags usage;
    uint32_t samples, levels, layers, w, h;
} vka_img;
#include "vka_ndsr_sgsr_format.h"

int main(void) {
    assert(vka_ndsr_srgb_opaque(UINT64_C(0x8e1f2bfeed153d12)));
    assert(!vka_ndsr_srgb_opaque(UINT64_C(0x8e1f2bfeed153d13)));
    const VkFormat rgb10a2 = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    vka_img src = {.img = (VkImage)(uintptr_t)1, .f = {rgb10a2}, .d = {NVN_TEXTURE_TARGET_2D},
                   .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
                   .samples = 1, .levels = 1, .layers = 1, .w = 1536, .h = 864};
    vka_img dst = src;
    dst.img = (VkImage)(uintptr_t)2;
    dst.w = 1920;
    dst.h = 1080;
    assert(vka_ndsr_rgb10a2_pair(&src, &dst, rgb10a2, rgb10a2));
    assert(!vka_ndsr_rgb10a2_pair(&src, &src, rgb10a2, rgb10a2));
    assert(!vka_ndsr_rgb10a2_pair(&src, &dst, rgb10a2, VK_FORMAT_A2R10G10B10_UNORM_PACK32));
    assert(!vka_ndsr_rgb10a2_pair(&src, &dst, VK_FORMAT_B10G11R11_UFLOAT_PACK32, rgb10a2));
    dst.f.vk = VK_FORMAT_R32_UINT;
    assert(!vka_ndsr_rgb10a2_pair(&src, &dst, rgb10a2, rgb10a2));

    assert(vka_ndsr_sgsr_unorm_geometry(&src, &dst, 0));
    assert(!vka_ndsr_sgsr_unorm_geometry(&src, &dst, 1));
    assert(!vka_ndsr_sgsr_unorm_geometry(&dst, &src, 0));
    assert(!vka_ndsr_sgsr_unorm_geometry(&src, &src, 0));
    dst.samples = 2;
    assert(!vka_ndsr_sgsr_unorm_geometry(&src, &dst, 0));
    dst.samples = 1;
    dst.levels = 2;
    assert(!vka_ndsr_sgsr_unorm_geometry(&src, &dst, 0));
    dst.levels = 1;
    src.layers = 2;
    assert(!vka_ndsr_sgsr_unorm_geometry(&src, &dst, 0));

    const VkFormatFeatureFlags all = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                     VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                     VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    assert(vka_ndsr_sgsr_unorm_support(all, VK_TRUE, 1));
    assert(!vka_ndsr_sgsr_unorm_support(all, VK_FALSE, 1));
    assert(!vka_ndsr_sgsr_unorm_support(all, VK_TRUE, 0));
    for (VkFormatFeatureFlags bits = all; bits; bits &= bits - 1)
        assert(!vka_ndsr_sgsr_unorm_support(all ^ (bits & -bits), VK_TRUE, 1));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "formats"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Werror", "-x", "c", "-",
                "-I", str(DM / "third_party/vulkan-headers/include"),
                "-I", str(DM / "gfx/nvn/include"), "-I", str(VK), "-o", str(exe),
            ], input=harness, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    @unittest.skipUnless(shutil.which("spirv-val") and shutil.which("spirv-dis"), "SPIRV-Tools needed")
    def test_embedded_shaders_decode_once_and_store_opaque_alpha(self):
        self.check_shader("sgsr", "sgsr_unorm", 2)
        self.check_shader("fsr", "rcas_unorm", 1)
        for transfer in (0, 1, 2):
            self.check_shader("fsr4in", "fsr4in", 1, transfer)

    def check_shader(self, header, name, count, transfer=None):
        source = (VK / f"vka_ndsr_{header}.h").read_text()
        array = source.split(f"vka_ndsr_{name}[] = {{", 1)[1].split("};", 1)[0]
        words = [int(word, 16) for word in re.findall(r"0x[0-9a-f]{8}", array)]
        with tempfile.TemporaryDirectory() as tmp:
            spv = Path(tmp) / "unorm.spv"
            spv.write_bytes(struct.pack(f"<{len(words)}I", *words))
            subprocess.run(["spirv-val", "--target-env", "vulkan1.1", str(spv)], check=True)
            asm = subprocess.check_output(["spirv-dis", str(spv)], text=True)

        if transfer is None:
            self.assertIn("OpCapability StorageImageExtendedFormats", asm)
            self.assertRegex(asm, r"OpTypeImage %float 2D 0 0 0 2 Rgb10A2\b")
        else:
            self.assertRegex(asm, r"OpTypeImage %float 2D 0 0 0 2 Rgba16f\b")
        # Evaluate shipped stores. Lite decodes before reconstruction and
        # writes linear values. SGSR decodes after reconstruction.
        defs = {result: expr.split() for result, expr in
                re.findall(r"^\s*(%\w+) = (.+)$", asm, flags=re.M)}
        stores = re.findall(r"OpImageWrite %\w+ %\w+ (%\w+)", asm)
        self.assertEqual(len(stores), count)
        fixture = (
            ((0.0, 0.5, 1.0), (0.0, 0.21404114, 1.0)),
            ((0.02, 0.04044, 0.04046), (0.001547988, 0.003130031, 0.003131595)),
            ((-0.2, 1.2, float("nan")), (0.0, 1.0, 0.0)),
        )
        if name == "rcas_unorm":
            fixture = ((fixture[0][0], fixture[0][0]), fixture[2])
        elif transfer is not None:
            fixture = fixture[:2]  # UNORM samples are finite and in range
            if transfer != 2:
                fixture = [(rgb, tuple(x ** (transfer + 1) for x in rgb)) for rgb, _ in fixture]
        operations = {"FMax": max, "FMin": min, "OpFMul": operator.mul, "OpFAdd": operator.add,
                      "OpFOrdGreaterThanEqual": operator.ge, "Pow": operator.pow,
                      "OpIsNan": math.isnan, "FClamp": lambda x, lo, hi: min(max(x, lo), hi),
                      "OpSelect": lambda flag, yes, no: yes if flag else no}

        if transfer is not None:
            # Identify the selected incoming block for each transfer branch.
            branches = {yes: cond for cond, yes in re.findall(r"OpBranchConditional (%\w+) (%\w+)", asm)}

        for rgb, expected in fixture:
            values = {expr[4]: rgb for expr in defs.values()
                      if expr[:2] == ["OpExtInst", "%v3float"] and expr[3] == ("FClamp" if transfer is None else "FMax")}

            def evaluate(result):
                if result in values:
                    return values[result]
                op, _, *args = defs[result]
                if op == "OpPhi":
                    unchanged, _, converted, block = args
                    condition = defs[branches[block]]
                    self.assertEqual(condition[0], "OpIEqual")
                    return evaluate(converted if transfer == evaluate(condition[-1]) else unchanged)
                if op == "OpConstant":
                    return float(args[0])
                if op in ("OpConstantComposite", "OpCompositeConstruct"):
                    return tuple(map(evaluate, args))
                if op == "OpCompositeExtract":
                    return evaluate(args[0])[int(args[1])]
                if op == "OpExtInst":
                    _, op, *args = args
                return tuple(map(operations[op], *map(evaluate, args)))

            for store in stores:
                actual = evaluate(store)
                for x, want in zip(actual[:3], expected):
                    self.assertAlmostEqual(x, want, delta=1e-6)
                self.assertEqual(actual[3], 1.0)
