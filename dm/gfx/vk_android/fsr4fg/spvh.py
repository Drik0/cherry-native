# SPDX-License-Identifier: MIT
import sys, struct
out = [
    '// SPDX-License-Identifier: MIT',
    '// SPIR-V of the clean-room FSR 4 NPU frame generation compute shaders (vka_fsr4_fg.c),',
    '// made from fsr4fg/*.comp by glslc --target-env=vulkan1.1 -O. Regenerate after editing the GLSL.',
    '#pragma once',
    '#include <stdint.h>',
]
for n in sys.argv[1:]:
    b = open(n + '.spv', 'rb').read()
    w = struct.unpack('<%dI' % (len(b) // 4), b)
    out.append('static const uint32_t vka_fsr4_fg_%s_spv[%d] = {' % (n, len(w)))
    for i in range(0, len(w), 12):
        out.append('    ' + ', '.join('0x%08x' % x for x in w[i:i + 12]) + ',')
    out.append('};')
open('../vka_fsr4_fg_spv.h', 'w', newline='\n').write('\n'.join(out) + '\n')
