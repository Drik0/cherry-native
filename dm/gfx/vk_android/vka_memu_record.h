// SPDX-License-Identifier: GPL-3.0-or-later
// Recording state for emulated mesh draws. A built pipeline alone does not mean its dispatch made it into the command buffer.
#pragma once
#include <stdint.h>
enum { MEMU_NONE, MEMU_RECORDED, MEMU_WALK_FAILED, MEMU_BIND_FAILED, MEMU_OCC_FAILED, MEMU_SETS_FAILED };
static inline int memu_produced(int setup, int task, int dist, int needs_task) {
    return setup && (!needs_task || (task == MEMU_RECORDED && dist));
}
static inline int memu_draw_ready(int setup, int task, int dist, int needs_task, int mesh) {
    return mesh == MEMU_RECORDED && memu_produced(setup, task, dist, needs_task);
}
// Distribution reads counts for every task record in its range. Exclude holes without moving any record or changing its index.
static inline int memu_dist_range(const uint8_t *missing, int n, int *first) {
    while (*first < n && missing[*first]) ++*first;
    int end = *first;
    while (end < n && !missing[end]) ++end;
    return end - *first;
}
