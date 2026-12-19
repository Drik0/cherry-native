"""vka_spvpatch.c vka_spv_rect_norm / vka_spv_tex_variant: the module of a pipeline that binds rectangle textures (texel coordinates). Assembles small modules, rewrites them with
the replay's own code, validates the result and evaluates what coordinate each sample gets. Needs clang, spirv-as, spirv-val, spirv-dis (skipped without them).
    python3 dm/gfx/tests/test_vk_rect_norm.py"""
import os, re, shutil, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__)); VKA = os.path.join(HERE, '..', 'vk_android')
DRIVER = r'''
#include "vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
int main(int c, char **v) {   // in out base umask smask scale
    (void)c; FILE *f = fopen(v[1], "rb"); static uint32_t w[1 << 20]; size_t n = fread(w, 4, 1 << 20, f), on = 0; fclose(f); char err[256] = "";
    uint32_t *o = vka_spv_tex_variant(w, n, (uint32_t)atoi(v[3]), strtoull(v[4], 0, 0), strtoull(v[5], 0, 0), (float)atof(v[6]), &on, err, sizeof err);
    if (!o) { puts(err); return 3; }
    f = fopen(v[2], "wb"); fwrite(o, 4, on, f); fclose(f); free(o); return 0;
}
'''
HEAD = '''OpCapability Shader
%caps%%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %in %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %in Location 0
OpDecorate %out Location 0
OpDecorate %t0 DescriptorSet 0
OpDecorate %t0 Binding 256
OpDecorate %t1 DescriptorSet 0
OpDecorate %t1 Binding 257
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f = OpTypeFloat 32
%v3 = OpTypeVector %f 3
%v4 = OpTypeVector %f 4
%types%%img = OpTypeImage %f 2D 0 0 0 1 Unknown
%si = OpTypeSampledImage %img
%psi = OpTypePointer UniformConstant %si
%pin = OpTypePointer Input %v4
%pout = OpTypePointer Output %v4
%in = OpVariable %pin Input
%out = OpVariable %pout Output
%t0 = OpVariable %psi UniformConstant
%t1 = OpVariable %psi UniformConstant
%fl0 = OpConstant %f 0
%main = OpFunction %void None %fn
%b = OpLabel
%i = OpLoad %v4 %in
%s0 = OpLoad %si %t0
%s1 = OpLoad %si %t1
'''
TAIL = 'OpStore %out %r\nOpReturn\nOpFunctionEnd\n'
V2 = '%v2 = OpTypeVector %f 2\n'
XY = '%c = OpVectorShuffle %v2 %i %i 0 1\n'
INT = '%int = OpTypeInt 32 1\n%i2 = OpTypeVector %int 2\n%iz = OpConstant %int 0\n%i5 = OpConstant %int 5\n'
CASES = {   # name: (caps, types, body, what the disassembly must hold)
    'implicit': ('', V2, XY + '%r = OpImageSampleImplicitLod %v4 %s0 %c\n', {'OpFDiv': 1, 'OpImageQuerySizeLod': 1}),
    'other binding untouched': ('', V2, XY + '%a = OpImageSampleImplicitLod %v4 %s1 %c\n%b0 = OpImageSampleExplicitLod %v4 %s0 %c Lod %fl0\n%r = OpFAdd %v4 %a %b0\n', {'OpFDiv': 1}),
    'gradients': ('', V2, XY + '%g = OpVectorShuffle %v2 %i %i 2 3\n%r = OpImageSampleExplicitLod %v4 %s0 %c Grad %g %g\n', {'OpFDiv': 3}),
    'projective, no vec2 type': ('', '', '%c = OpVectorShuffle %v3 %i %i 0 1 3\n%r = OpImageSampleProjImplicitLod %v4 %s0 %c\n', {'OpFDiv': 1, 'OpVectorShuffle': 3}),
    'projective vec4': ('', V2, '%r = OpImageSampleProjImplicitLod %v4 %s0 %i\n', {'OpFDiv': 1}),
    'gather': ('', V2 + INT, XY + '%r = OpImageGather %v4 %s0 %c %iz\n', {'OpFDiv': 1}),
    'lowered offset': ('OpCapability ImageQuery\n', V2 + INT, XY + '''%im = OpImage %img %s0
%sz = OpImageQuerySizeLod %i2 %im %iz
%x = OpCompositeExtract %f %c 0
%y = OpCompositeExtract %f %c 1
%sx = OpCompositeExtract %int %sz 0
%sy = OpCompositeExtract %int %sz 1
%o = OpConvertSToF %f %i5
%fx = OpConvertSToF %f %sx
%fy = OpConvertSToF %f %sy
%dx = OpFDiv %f %o %fx
%dy = OpFDiv %f %o %fy
%ax = OpFAdd %f %x %dx
%ay = OpFAdd %f %y %dy
%n = OpCompositeConstruct %v2 %ax %ay
%r = OpImageSampleImplicitLod %v4 %s0 %n
''', {'OpFDiv': 3, 'OpFAdd': 3}),
    'fetch untouched': ('OpCapability ImageQuery\n', V2 + INT, '%im = OpImage %img %s0\n%ic = OpCompositeConstruct %i2 %i5 %i5\n%r = OpImageFetch %v4 %im %ic Lod %iz\n', {'OpFDiv': 0}),
}
bad = 0
def check(ok, what):
    global bad
    if not ok: bad += 1; print('FAIL', what)
def main():
    if any(not shutil.which(x) for x in ('clang', 'spirv-as', 'spirv-val', 'spirv-dis')): print('skipped: needs clang and the SPIR-V tools'); return 0
    with tempfile.TemporaryDirectory() as d:
        p = lambda n: os.path.join(d, n); run = lambda *a: subprocess.run(a, capture_output=True, text=True)
        open(p('d.c'), 'w').write('#include <stdint.h>\n' + DRIVER)
        r = run('clang', '-O1', '-g', '-fsanitize=address,undefined', '-Wall', '-Wno-unused-function', '-I', VKA, '-o', p('d'), p('d.c'), os.path.join(VKA, 'vka_spvpatch.c'))
        if r.returncode: print(r.stderr[:2000]); return 1
        BOTH, SC = 1, 1 << 63
        for name, (caps, types, body, want) in CASES.items():
            open(p('a.spvasm'), 'w').write(HEAD.replace('%caps%', caps).replace('%types%', types) + body + TAIL)
            r = run('spirv-as', '--target-env', 'vulkan1.1', '-o', p('a.spv'), p('a.spvasm')); check(not r.returncode, f'{name}: assembled {r.stderr[:200]}')
            r = run('spirv-val', '--target-env', 'vulkan1.1', p('a.spv')); check(not r.returncode, f'{name}: the source is valid {r.stderr[:200]}')
            for scale in (1, 0.5):
                m = BOTH | (SC if scale != 1 else 0)
                r = run(p('d'), p('a.spv'), p('o.spv'), '256', str(m), str(m), str(scale)); check(not r.returncode, f'{name}: rewritten {r.stdout[:200]}{r.stderr[:600]}')
                if r.returncode: continue
                r = run('spirv-val', '--target-env', 'vulkan1.1', p('o.spv')); check(not r.returncode, f'{name} x{scale}: valid {r.stderr[:300]}')
                t = run('spirv-dis', '--no-color', p('o.spv')).stdout; n = lambda o: len(re.findall(r'\b' + o + r'\b', t))
                for o, k in want.items(): check(n(o) == k + (0 if name != 'lowered offset' or o != 'OpImageQuerySizeLod' else 1), f'{name} x{scale}: {o} {n(o)}, not {k}')
                check((n('OpVectorTimesScalar') > 0) == (scale != 1 and want.get('OpFDiv', 0) > 0), f'{name} x{scale}: the scale')
            # an integer retype of the other texture beside it
            r = run(p('d'), p('a.spv'), p('o.spv'), '256', '3', '1', '1'); check(not r.returncode, f'{name}: with a retype {r.stdout[:200]}{r.stderr[:300]}')
            if not r.returncode: r = run('spirv-val', '--target-env', 'vulkan1.1', p('o.spv')); check(not r.returncode, f'{name}: with a retype, valid {r.stderr[:300]}')
        r = run(p('d'), p('a.spv'), p('o.spv'), '256', '4', '4', '1'); check(r.returncode == 3, 'a binding the module does not have is refused')
    print('test_vk_rect_norm:', 'FAILED %d' % bad if bad else 'ok'); return bad != 0
if __name__ == '__main__': sys.exit(main())
