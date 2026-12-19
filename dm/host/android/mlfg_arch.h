// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>
#include <string.h>

// Only the v75 runtime can use a graph built for a different target (v73).
static inline int mlfg_arch(int soc_id, const char *model) {
    switch (soc_id) {
    case 519: case 536: case 603: return 73;
    case 557: case 577: case 657: case 658: case 682: return 73;
    case 618: case 639: case 706: return 79;
    case 660: case 661: return 81;
    }
    // Android may hide soc_id. Accept an exact chip ID, never a product name.
    if (soc_id > 0 || !model) return 0;
    if (!strcmp(model, "SM8550") || !strcmp(model, "SM8650")) return 73;
    if (!strcmp(model, "SM8750")) return 79;
    if (!strcmp(model, "SM8850")) return 81;
    return 0;
}

#ifdef __ANDROID__
#include <sys/system_properties.h>
static inline int mlfg_device_arch(void) {
    int id = -1;
    FILE *f = fopen("/sys/devices/soc0/soc_id", "re");
    if (f) {
        if (fscanf(f, "%d", &id) != 1) id = -1;
        fclose(f);
    }
    char model[PROP_VALUE_MAX] = {0};
    if (id <= 0) __system_property_get("ro.soc.model", model);
    return mlfg_arch(id, model);
}
#endif
