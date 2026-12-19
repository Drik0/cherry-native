"""Host-side storage view selection for 64-bit image atomics."""
import tempfile
import unittest

from dm.tools.tests.test_vka_texture_replay import DM, run_fixture, section


class WideImageViews(unittest.TestCase):
    def test_wide_storage_format_learning_and_usage(self):
        code = r"""
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <vulkan/vulkan_core.h>
#include "nvn_tex.h"
#include "vka_bind.h"
#include "vka_fmtlist.h"
#define VKA_ENV(name,initial) (initial)
#define VRED(...) ((void)0)
#define VLOGQ(...) ((void)0)
#define compressed(f) 0
static VkFormatFeatureFlags feats(VkFormat fmt) { return VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT; }
static struct { int image_atomic64; VkDevice dev; } V;
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
typedef struct {
    struct { VkFormat vk; int kind, bpb; } f;
    vkfl fl;
    VkImage img;
    VkImageUsageFlags usage;
    VkImageAspectFlags aspect;
    int par, nkids, no_storage, rs;
} vka_img;
typedef struct { struct { int serial; nvn_texdesc d; } t; } treg_ent;
typedef struct { vka_img *im; } smap_ent;
static treg_ent te1 = {.t.serial = 1};
static smap_ent entry;
#define direct_texture(id) (&te1)
#define map_get(serial) (&entry)
#define NVN_TEXTURE_TARGET_BUFFER 99
static VkImageUsageFlags usage;
static VkResult create(VkDevice dev, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *alloc, VkImageView *out) {
    const VkImageViewUsageCreateInfo *vu = ci->pNext;
    usage = vu ? vu->usage : 0;
    return VK_SUCCESS;
}
static struct { PFN_vkCreateImageView vkCreateImageView; } vk = {create};
"""
        code += section("typedef struct { VkFormat vk; uint8_t kind, srgb;", "static VkFormatFeatureFlags feats(")
        code += section("static int img_lists(", "static int vl_learn(")
        code += section("typedef struct { VkFormat a, b;", "static VkImageViewType view_type(")
        code += section("static VkFormat img_view_learn_fmt(", "static vka_fmt view_fmt(")
        code += section("static int storage_able(", "// A texture made without")
        code += section("static int tex_id_pending(int id, uint8_t dim) {", "VkSampler vka_samp_id(")
        code += section("static VkResult image_create_view(", "// Block drain")
        code += r"""
int main(int argc, char **argv) {
    assert(argc == 2 && setenv("DM_TEMP", argv[1], 1) == 0);
    VkFormat own = VK_FORMAT_R32G32_UINT, wide = VK_FORMAT_R64_UINT, list[VKFL_MAX];
    vka_img im = {.f = {own, 1, 8}, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
                  .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    entry.im = &im;
    uint8_t dim = 1 | DMSH_VK_DIM_UINT | DMSH_VK_DIM_SINT;
    assert(!tex_id_pending(1, dim));
    assert(!vl_pair_ok(own, wide));
    V.image_atomic64 = 1;
    assert(tex_id_pending(1, dim));
    assert(!vka_tex_id_pending(1) && !tex_id_pending(1, 1 | DMSH_VK_DIM_UINT) && !tex_id_pending(1, 1 | DMSH_VK_DIM_SINT));
    im.f.bpb = 4;
    assert(!tex_id_pending(1, dim));
    im.f.bpb = 8;
    assert(!vl_pair_ok(VK_FORMAT_R32_UINT, wide));
    assert(!vl_pair_ok(VK_FORMAT_D32_SFLOAT_S8_UINT, wide));
    assert(!vl_pair_ok(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, wide));
    assert(img_view_learn_fmt(wide, &im) == wide);
    assert(!vl_formats(own, 128, 32, 0, list, VKFL_MAX));
    assert(vl_formats(own, 128, 32, 1, list, VKFL_MAX) == 1 && list[0] == wide);
    im.fl.x[im.fl.nx++] = list[0];
    assert(img_lists(&im, wide) && !img_view_learn_fmt(wide, &im));
    assert(!tex_id_pending(1, dim));
    VkComponentMapping swizzle = {0};
    VkImageView view;
    assert(!image_create_view(&im, wide, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, &swizzle, &view));
    assert(usage == VK_IMAGE_USAGE_STORAGE_BIT);
    assert(!image_create_view(&im, own, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, &swizzle, &view));
    assert(!usage);  // ordinary views inherit the original usage
    g_vl_loaded = g_nvl = 0;
    assert(vl_formats(own, 64, 16, 1, list, VKFL_MAX) == 1 && list[0] == wide);
    g_vl_loaded = g_nvl = V.image_atomic64 = 0;
    assert(!vl_formats(own, 64, 16, 1, list, VKFL_MAX));  // driver changed
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as cache:
            run_fixture(code, DM / "gfx/nvn/nvn_tex.c", args=((cache,),))
