// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Small SPIR-V 1.0 storage-image pass. All three images are full-size rgba8.
// Workgroups tile 1920x1080 exactly. Read the real image after UI rendering,
// retaining those pixels over the prediction without interpolating the HUD.
//
// layout(local_size_x=8, local_size_y=8) in;
// layout(binding=0, rgba8) readonly uniform image2D clean;
// layout(binding=1, rgba8) readonly uniform image2D real;
// layout(binding=2, rgba8) writeonly uniform image2D prediction;
// void main() {
//     ivec2 p = ivec2(gl_GlobalInvocationID.xy);
//     vec4 c = imageLoad(real, p);
//     if (any(greaterThan(abs(c.rgb - imageLoad(clean, p).rgb), vec3(0.009765625))))
//         imageStore(prediction, p, c);
// }
#define FG_OP(words, opcode) (((words) << 16) | (opcode))
static const uint32_t vka_fsr4_fg_hud_spv[] = {
    0x07230203, 0x00010000, 0, 37, 0,
    FG_OP(2, 17), 1,                                        // Capability Shader
    FG_OP(6, 11), 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, // ExtInstImport GLSL.std.450
    FG_OP(3, 14), 0, 1,                                     // MemoryModel Logical GLSL450
    FG_OP(6, 15), 5, 19, 0x6e69616d, 0, 13,                // EntryPoint GLCompute
    FG_OP(6, 16), 19, 17, 8, 8, 1,                         // LocalSize
    FG_OP(4, 71), 13, 11, 28,                              // BuiltIn GlobalInvocationId
    FG_OP(4, 71), 14, 34, 0, FG_OP(4, 71), 14, 33, 0, FG_OP(3, 71), 14, 24,
    FG_OP(4, 71), 15, 34, 0, FG_OP(4, 71), 15, 33, 1, FG_OP(3, 71), 15, 24,
    FG_OP(4, 71), 16, 34, 0, FG_OP(4, 71), 16, 33, 2, FG_OP(3, 71), 16, 25,
    FG_OP(2, 19), 2, FG_OP(3, 33), 3, 2,                   // void, void()
    FG_OP(4, 21), 4, 32, 0,                                // uint
    FG_OP(4, 23), 5, 4, 3, FG_OP(4, 23), 6, 4, 2,          // uvec3, uvec2
    FG_OP(4, 32), 7, 1, 5,                                 // ptr Input uvec3
    FG_OP(3, 22), 8, 32, FG_OP(4, 23), 9, 8, 4,            // float, vec4
    FG_OP(9, 25), 10, 8, 1, 0, 0, 0, 2, 4,                 // image2D rgba8
    FG_OP(4, 32), 11, 0, 10,                               // ptr UniformConstant
    FG_OP(2, 20), 12,                                      // bool
    FG_OP(4, 59), 7, 13, 1,
    FG_OP(4, 59), 11, 14, 0, FG_OP(4, 59), 11, 15, 0, FG_OP(4, 59), 11, 16, 0,
    FG_OP(4, 23), 17, 12, 3, FG_OP(4, 23), 18, 8, 3,       // bvec3, vec3
    FG_OP(4, 43), 8, 20, 0x3c200000,
    FG_OP(6, 44), 18, 21, 20, 20, 20,                      // threshold
    FG_OP(5, 54), 2, 19, 0, 3, FG_OP(2, 248), 22,           // main
    FG_OP(4, 61), 5, 23, 13, FG_OP(7, 79), 6, 24, 23, 23, 0, 1,
    FG_OP(4, 61), 10, 25, 14, FG_OP(5, 98), 9, 26, 25, 24, // imageRead clean
    FG_OP(4, 61), 10, 27, 15, FG_OP(5, 98), 9, 28, 27, 24, // imageRead real
    FG_OP(5, 131), 9, 29, 28, 26,                           // FSub
    FG_OP(8, 79), 18, 30, 29, 29, 0, 1, 2,                 // rgb
    FG_OP(6, 12), 18, 31, 1, 4, 30,                         // FAbs
    FG_OP(5, 186), 17, 32, 31, 21, FG_OP(4, 154), 12, 33, 32, // FOrdGreaterThan, Any
    FG_OP(3, 247), 35, 0, FG_OP(4, 250), 33, 34, 35,        // SelectionMerge, BranchConditional
    FG_OP(2, 248), 34, FG_OP(4, 61), 10, 36, 16,
    FG_OP(4, 99), 36, 24, 28, FG_OP(2, 249), 35,            // imageWrite prediction
    FG_OP(2, 248), 35, FG_OP(1, 253), FG_OP(1, 56),
};
#undef FG_OP
