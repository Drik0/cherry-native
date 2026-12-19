"""A pixel shader's subgroup operations rewritten for a device with none in the fragment stage (vka_spvpatch.c vka_spv_subgroup_single): the quad as a subgroup of four.
The rewrite is run on a GLSL pixel shader with shuffles (an index per lane, xor 1 / 2 / 3, on floats and ints), ballot, elect, all / any / all-equal, broadcast-first and
the masks; the result is checked with spirv-val, then drawn on this Mac's GPU (spirv-cross to MSL) into an 8x8 target and every pixel's outputs compared with what a subgroup
of four (the pixel's 2x2 quad, its id (x & 1) | (y & 1) << 1) gives, bit for bit. It covers the three cases of the #829 review: lanes asking for different columns, values
whose difference float32 cannot hold (0.25 beside 16777216, a NaN's payload, a denormal), and the id agreeing with the size, the ballot and elect."""
from pathlib import Path
import ctypes
import shutil
import struct
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parents[0] / 'tools'
SPIRV_CROSS = TOOLS / 'spirv_cross_bin' / 'spirv-cross'
PATCH_C = HERE.parents[0] / 'vk_android' / 'vka_spvpatch.c'

SHADER = '''#version 450
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_shuffle : require
#extension GL_KHR_shader_subgroup_ballot : require
#extension GL_KHR_shader_subgroup_vote : require
layout(location = 0) out uvec4 o0;
layout(location = 1) out uvec4 o1;
layout(location = 2) out uvec4 o2;
layout(location = 3) out uvec4 o3;
void main() {
    uvec2 p = uvec2(gl_FragCoord.xy);
    uint q = (p.x & 1u) | (p.y & 1u) << 1;           // the pixel's place in its quad
    uint quad = (p.y >> 1) * 4u + (p.x >> 1);        // which quad
    float v = float(10u * (q + 1u) + 100u * quad);   // 10, 20, 30, 40 (+ 100 a quad)
    const uint tricky[4] = uint[4](0x3e800000u, 0x4b800000u, 0x7fc00001u, 0x00000001u);   // 0.25, 16777216, a NaN with a payload, a denormal
    float t = uintBitsToFloat(tricky[q]);
    uint src = gl_SubgroupInvocationID < 2u ? 3u : 2u;   // the review's case: lanes asking for (3, 3, 2, 2)
    o0 = uvec4(floatBitsToUint(subgroupShuffle(v, src)), floatBitsToUint(subgroupShuffleXor(t, 1u)),
               floatBitsToUint(subgroupShuffleXor(t, 2u)), floatBitsToUint(subgroupShuffleXor(t, 3u)));
    o1 = uvec4(gl_SubgroupInvocationID, gl_SubgroupSize, subgroupBallot(q != 1u).x, subgroupElect() ? 1u : 0u);
    o2 = uvec4(gl_SubgroupEqMask.x, gl_SubgroupLtMask.x, gl_SubgroupGeMask.x, uint(subgroupShuffleXor(-3 - 7 * int(quad * 4u + q), 2u)));
    o3 = uvec4(subgroupAll(q != 3u) ? 1u : 0u, subgroupAny(q == 2u) ? 1u : 0u, (subgroupAllEqual(quad) ? 1u : 0u) | (subgroupAllEqual(q) ? 2u : 0u),
               floatBitsToUint(subgroupBroadcastFirst(v)));
}
'''

VERTEX = '''#include <metal_stdlib>
using namespace metal;
vertex float4 vmain(uint vid [[vertex_id]]) { float2 p = float2((vid << 1) & 2, vid & 2); return float4(p * 2.0 - 1.0, 0.0, 1.0); }
'''

RUNNER = r'''#import <Metal/Metal.h>
#include <stdio.h>
int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { printf("no Metal device"); return 2; }
        NSError *e = nil;
        id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(argv[1])] error:&e];
        if (!lib) { printf("library: %s", e.description.UTF8String); return 1; }
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [lib newFunctionWithName:@"vmain"]; pd.fragmentFunction = [lib newFunctionWithName:@"frag"];
        for (int i = 0; i < 4; i++) pd.colorAttachments[i].pixelFormat = MTLPixelFormatRGBA32Uint;
        id<MTLRenderPipelineState> ps = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
        if (!ps) { printf("pipeline: %s", e.description.UTF8String); return 1; }
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Uint width:8 height:8 mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget; td.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex[4]; MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
        for (int i = 0; i < 4; i++) {
            tex[i] = [dev newTextureWithDescriptor:td];
            rp.colorAttachments[i].texture = tex[i]; rp.colorAttachments[i].loadAction = MTLLoadActionClear; rp.colorAttachments[i].storeAction = MTLStoreActionStore;
        }
        id<MTLCommandQueue> q = [dev newCommandQueue]; id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
        [en setRenderPipelineState:ps]; [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [en endEncoding];
        [cb commit]; [cb waitUntilCompleted];
        if (cb.error) { printf("gpu: %s", cb.error.description.UTF8String); return 1; }
        static uint32_t px[8 * 8 * 4];
        for (int i = 0; i < 4; i++) {
            [tex[i] getBytes:px bytesPerRow:8 * 16 fromRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0];
            fwrite(px, 4, 8 * 8 * 4, stdout);
        }
    }
    return 0;
}
'''

TRICKY = (0x3e800000, 0x4b800000, 0x7fc00001, 0x00000001)


def expected(x, y):
    """A pixel's four outputs in a subgroup of four (its quad)."""
    q = (x & 1) | (y & 1) << 1
    quad = (y >> 1) * 4 + (x >> 1)
    v = lambda k: struct.unpack('<I', struct.pack('<f', float(10 * (k + 1) + 100 * quad)))[0]
    src = 3 if q < 2 else 2
    o0 = (v(src), TRICKY[q ^ 1], TRICKY[q ^ 2], TRICKY[q ^ 3])
    ballot = sum(1 << k for k in range(4) if k != 1)
    o1 = (q, 4, ballot, 1 if q == 0 else 0)
    o2 = (1 << q, (1 << q) - 1, 15 & ~((1 << q) - 1), (-3 - 7 * (quad * 4 + (q ^ 2))) & 0xffffffff)
    o3 = (0, 1, 1, v(0))   # not all lanes have q != 3; lane 2 has q == 2; quad is equal across the quad, q is not
    return o0, o1, o2, o3


def rewrite(spv):
    d = tempfile.mkdtemp()
    so = Path(d) / 'libspvpatch.dylib'
    subprocess.run(['clang', '-O1', '-shared', '-fPIC', '-o', str(so), str(PATCH_C)], check=True)
    f = ctypes.CDLL(str(so)).vka_spv_subgroup_single
    f.restype = ctypes.POINTER(ctypes.c_uint32)
    f.argtypes = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_int), ctypes.c_char_p, ctypes.c_size_t]
    w = (ctypes.c_uint32 * (len(spv) // 4)).from_buffer_copy(spv)
    on, ch, err = ctypes.c_size_t(), ctypes.c_int(), ctypes.create_string_buffer(256)
    r = f(w, len(w), ctypes.byref(on), ctypes.byref(ch), err, 256)
    if not r: raise AssertionError(f'not rewritten: {err.value.decode()}')
    return bytes(ctypes.string_at(r, on.value * 4))


def compile_shader(d):
    (d / 's.frag').write_text(SHADER)
    subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', str(d / 's.frag'), '-o', str(d / 's.spv')], check=True, capture_output=True)
    return (d / 's.spv').read_bytes()


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val') and shutil.which('clang'), 'needs glslang, SPIRV-Tools and clang')
class QuadLanes(unittest.TestCase):
    def test_rewritten_and_valid(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); out = rewrite(compile_shader(d))
            (d / 'r.spv').write_bytes(out)
            r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(d / 'r.spv')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            w = struct.unpack(f'<{len(out) // 4}I', out)
            ops, i = set(), 5
            while i < len(w): ops.add(w[i] & 0xffff); i += w[i] >> 16
            self.assertFalse(ops & set(range(333, 367)), 'no subgroup instruction left')
            self.assertTrue({210, 211} <= ops, 'quad reads through fine derivatives')


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('xcrun') and shutil.which('clang') and SPIRV_CROSS.exists(), 'needs glslang, Xcode and spirv-cross')
class QuadLanesOnGpu(unittest.TestCase):
    def test_each_pixel_as_a_subgroup_of_four(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); (d / 'r.spv').write_bytes(rewrite(compile_shader(d)))
            subprocess.run([str(SPIRV_CROSS), str(d / 'r.spv'), '--msl', '--msl-version', '20300', '--rename-entry-point', 'main', 'frag', 'frag',
                            '--output', str(d / 'f.metal')], check=True)
            (d / 'v.metal').write_text(VERTEX)
            for n in ('f', 'v'): subprocess.run(['xcrun', '-sdk', 'macosx', 'metal', '-c', '-O1', str(d / f'{n}.metal'), '-o', str(d / f'{n}.air')], check=True)
            subprocess.run(['xcrun', '-sdk', 'macosx', 'metallib', str(d / 'f.air'), str(d / 'v.air'), '-o', str(d / 's.metallib')], check=True)
            (d / 'run.m').write_text(RUNNER)
            subprocess.run(['clang', '-fobjc-arc', '-O1', str(d / 'run.m'), '-framework', 'Metal', '-framework', 'Foundation', '-o', str(d / 'run')], check=True)
            r = subprocess.run([str(d / 'run'), str(d / 's.metallib')], capture_output=True)
            if r.returncode == 2: self.skipTest(r.stdout.decode().strip())
            self.assertEqual(r.returncode, 0, r.stdout[:300])
            got = struct.unpack(f'<{4 * 64 * 4}I', r.stdout)
            bad = []
            for y in range(8):
                for x in range(8):
                    want = expected(x, y)
                    for a in range(4):
                        have = got[a * 256 + (y * 8 + x) * 4: a * 256 + (y * 8 + x) * 4 + 4]
                        if tuple(have) != want[a]: bad.append(f'({x},{y}) o{a}: {[hex(h) for h in have]} != {[hex(h) for h in want[a]]}')
            self.assertEqual(bad, [], f'{len(bad)} outputs differ, first: {bad[:4]}')


if __name__ == '__main__':
    unittest.main()
