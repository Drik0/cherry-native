// SPDX-License-Identifier: MIT
#pragma once

#if defined(__ANDROID__) && !defined(NX_LINUX) && defined(NX_FSR4_NPU) && NX_FSR4_NPU
#define VKA_MLFG 1
#include "vka.h"

// Present thread. gen[0] is borrowed through the next present. A non-null
// snapshot transfers one vka_tex_ref to the caller on success.
int vka_mlfg_frame(vka_img *window, uint64_t serial, const int *crop, double period, uint64_t fence,
                   int format, vka_img **gen, double *hold, double *out_period, double game_t, vka_img **snapshot);
// Call on switch-off and again after replay drains before device destruction.
void vka_mlfg_stop(void);
int vka_mlfg_failed(void);

// In vka_present_fill just after g_filled[tk % PRING].ns is assigned, before
// publishing the ticket. Always call this for every fill, including repeats.
void vka_mlfg_present(vka_img *window, uint64_t serial, uint64_t fence, uint64_t filled_ns);

// Replay thread. A capture belongs to its recording until commit.
int vka_mlfg_eval(void);
int vka_mlfg_capture(VkCommandBuffer cb, const p_dlss *op, vka_img *color, vka_img *clean,
                     vka_img *depth, vka_img *motion, int mode, uint64_t frame, uint64_t write_frame);
void vka_mlfg_commit(uint64_t fence);
#else
#define VKA_MLFG 0
#endif
