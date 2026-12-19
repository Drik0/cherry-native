// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <android/NeuralNetworks.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// Treat a driver name as a label only.
static inline ANeuralNetworksDevice *dm_accelerator(uint32_t index) {
    ANeuralNetworksDevice *dev = NULL;
    int32_t type;
    if (ANeuralNetworks_getDevice(index, &dev) || !dev ||
        ANeuralNetworksDevice_getType(dev, &type) || type != ANEURALNETWORKS_DEVICE_ACCELERATOR)
        return NULL;
    return dev;
}

// Bind the single addition operation to just this device.
static inline int dm_compile_one(ANeuralNetworksModel *model, const ANeuralNetworksDevice *dev,
                                 ANeuralNetworksCompilation **out) {
    bool supported = false;
    const ANeuralNetworksDevice *devices[] = {dev};
    if (ANeuralNetworksModel_getSupportedOperationsForDevices(model, devices, 1, &supported) || !supported ||
        ANeuralNetworksCompilation_createForDevices(model, devices, 1, out)) return 0;
    return 1;
}

// The test tensors use the same scale and a zero point of 128, with no saturation.
static inline int dm_npu_add_ok(const uint8_t *x, const uint8_t *y, const uint8_t *z, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (z[i] != x[i] + y[i] - 128) return 0;
    return 1;
}
