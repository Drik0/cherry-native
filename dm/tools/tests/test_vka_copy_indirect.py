"""Exercise replay command selection without an Android device."""
from pathlib import Path
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[2]
VK = DM / "gfx/vk_android"


def run_fixture(source):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "fixture.c"
        path.write_text(source)
        exe = path.with_suffix("")
        subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                        "-I", VK, "-I", DM / "third_party/vulkan-headers/include",
                        "-I", DM / "gfx/nvn", "-I", DM / "gfx/nvn/include",
                        path, "-o", exe], check=True)
        subprocess.run([exe], check=True)


class ReplaySwitches(unittest.TestCase):
    def test_layered_conversion_and_scratch_extents(self):
        replay = (VK / "vka_exec.c").read_text()
        start = replay.index("static vka_fmt t2t_format(")
        end = replay.index("\n}", replay.index("static void copy_t2t(", start)) + 2
        run_fixture(r"""
#include <assert.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#include "vka_t2tpath.h"
typedef struct { VkFormat vk, view; unsigned kind, srgb, bpb, bw, bh; } vka_fmt;
typedef struct { VkImage img; nvn_texdesc d; vka_fmt f; unsigned aspect, depth, layers, samples, block_wrote, block_writer; uint8_t half; } vka_img;
typedef int vka_imem;
static vka_img images[2];
static tex_t src_tex, dst_tex;
static int g_copy_fmt, g_stat_ops, fail_alloc, phase, layers, raw, barriers;
static unsigned width, format_lookups, feature_queries;
static VkFormatFeatureFlags blit_features = ~0u;
static int backing_blits;
static VkImageBlit backing_region;
static int fit = 1, resolves, stores;
static VkImageResolve resolved;
static VkRect2D stored;
static void resolve(const VkImageResolve *r) { resolved = *r; resolves++; }
static uint64_t fence, retired;
#define FMT VK_FORMAT_B10G11R11_UFLOAT_PACK32
#define SRGB VK_FORMAT_R8G8B8A8_SRGB
#define UNORM VK_FORMAT_R8G8B8A8_UNORM
typedef struct { VkFormat fmt; unsigned width, height; uint64_t last_use; } image_info;
static image_info scratch[64]; static unsigned created;
static int create(const VkImageCreateInfo *ci, VkImage *img) {
    if (fail_alloc) return 1;
    assert(created < 64);
    image_info *info = &scratch[created++];
    *info = (image_info){ci->format, ci->extent.width, ci->extent.height};
    *img = (VkImage)info;
    return 0;
}
static void copy(VkImage src, VkImage dst, const VkImageCopy *r) {
    if (src == images[0].img && dst == images[1].img) {
        assert(r->srcSubresource.layerCount == 2 && r->dstSubresource.layerCount == 2);
        raw++; return;
    }
    assert(r->srcSubresource.layerCount == 1 && r->dstSubresource.layerCount == 1);
    if (!phase) {
        assert(src == images[0].img && r->srcSubresource.baseArrayLayer == 1u + layers);
        assert(((image_info *)dst)->fmt == FMT && !r->dstSubresource.baseArrayLayer);
        if (layers) assert(barriers);
        phase = 1;
    } else {
        assert(phase == 2 && barriers && dst == images[1].img && r->dstSubresource.baseArrayLayer == 2u + layers);
        assert(((image_info *)src)->fmt == SRGB && !r->srcSubresource.baseArrayLayer);
        phase = 0; layers++;
    }
    barriers = 0;
}
static void blit(VkImage src, VkImage dst, const VkImageBlit *r, VkFilter fl) {
    if (fail_alloc) {
        assert(src == images[0].img && dst == images[1].img && fl == VK_FILTER_LINEAR);
        assert(r->srcSubresource.baseArrayLayer == 1 && r->dstSubresource.baseArrayLayer == 2);
        backing_region = *r;
        backing_blits++; return;
    }
    image_info *in = (image_info *)src, *out = (image_info *)dst;
    assert(phase == 1 && barriers && fl == VK_FILTER_LINEAR && in->fmt == FMT && out->fmt == SRGB);
    assert(in->width == width && in->height == width);
    if (in->last_use < fence) in->last_use = fence;
    if (out->last_use < fence) out->last_use = fence;
    assert(r->srcOffsets[0].x == (int)width && r->srcOffsets[1].x == 0);
    assert(r->dstOffsets[0].x == 0 && r->dstOffsets[1].x == (int)(width * 2));
    phase = 2; barriers = 0;
}
static void ignore(void) {}
static void features(VkFormat fmt, VkFormatProperties *p) {
    feature_queries++;
    p->optimalTilingFeatures = fail_alloc && (fmt == FMT || fmt == SRGB) ? 0 : blit_features;
}
static struct {
    typeof(create) *create;
    typeof(copy) *copy;
    typeof(blit) *blit;
    typeof(features) *features;
    typeof(ignore) *ignore;
    typeof(resolve) *resolve;
} vk = {create, copy, blit, features, ignore, resolve};
#define vkCreateImage(dev,ci,alloc,img) create(ci,img)
#define vkDestroyImage(...) ignore()
#define vkGetImageMemoryRequirements(...) ignore()
#define vkGetPhysicalDeviceFormatProperties(pd,fmt,p) features(fmt,p)
#define vkCmdCopyImage(cb,s,sl,d,dl,n,r) copy(s,d,r)
#define vkCmdBlitImage(cb,s,sl,d,dl,n,r,fl) blit(s,d,r,fl)
#define vkCmdResolveImage(cb,s,sl,d,dl,n,r) resolve(r)
static uint64_t vka_rp_fence(void) { return fence; }
#define vka_imem_free(m) ((void)0)
#define vka_mem_type(...) 0u
#define vka_imem_bind(...) 0
#define vka_img_barrier(...) ((void)0)
#define vka_after(f, fn, arg) do { assert((f) == ((image_info *)(arg)->img)->last_use); retired++; fn(arg); } while (0)
#define vka_barrier(cb) (++barriers)
#define vka_tex_get(t, cb) (&images[(t) == &dst_tex])
#define vka_tex_own(...) ((void)0)
#define vka_tex_soft_copy(...) ((void)0)
#define vka_img_lv(...) 1
#define level_size(im,lv,w,h) (*(w)=(im)->d.width >> (lv), *(h)=(im)->d.height >> (lv))
#define VRED_ONCE(...) ((void)0)
#define VKA_ENV(k,d) fit
#define t2t_depth_draw(...) 0
static int reads;
#define vka_img_read(s) (assert((s)==&images[0]), reads++)
#define vka_img_written(...) assert(reads == g_stat_ops + 1)
#define vka_block_store(cb,d,lv,z,n,r) (stored_rect(r))
static void stored_rect(VkRect2D r) { stored = r; stores++; }
static int vka_fmt_of(int fmt, vka_fmt *f) { format_lookups++; *f = (vka_fmt){FMT,FMT,0,0,4,1,1}; return 1; }
PRODUCTION
int main(void) {
    src_tex.d.format = 1; dst_tex.d.format = 2;
    images[0] = (vka_img){.img=(VkImage)&src_tex, .f={UNORM,UNORM,0,0,4,1,1}, .layers=4, .depth=1, .samples=1, .aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    images[1] = images[0]; images[1].img=(VkImage)&dst_tex; images[1].d=dst_tex.d;
    images[0].d.width = images[0].d.height = images[1].d.width = images[1].d.height = 256;
    images[1].f.view=SRGB; images[1].f.srgb=1;
    p_copy_t2t c = {.src=&src_tex, .dst=&dst_tex, .sr={2,3,1,8,8,2}, .dr={1,2,2,8,8,2}};
    // The image is resolved by the fixture. An off-path copy needs no further guest format read.
    void *guard = mmap(NULL, getpagesize(), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(guard != MAP_FAILED); c.src = guard;
    copy_t2t(&c); assert(raw == 1 && !created && !format_lookups && !feature_queries && g_stat_ops == 1);
    c.src = &src_tex; assert(!munmap(guard, getpagesize()));
    g_copy_fmt = 1; c.flags = NVN_COPY_FLAGS_LINEAR_FILTER_BIT | NVN_COPY_FLAGS_MIRROR_X_BIT;
    for (unsigned i = 0; i < 12; i++) {
        width = i == 0 ? 16 : i + 2;
        c.sr.width=c.sr.height=width; c.dr.width=c.dr.height=width*2;
        layers = 0; fence++; copy_t2t(&c);
        assert(layers == 2 && !phase && g_stat_ops == (int)i + 2);
    }
    assert(created > 8 && retired == created - 8);
    fail_alloc = 1; c.sr.width = c.sr.height = 200; c.dr.width = c.dr.height = 400;
    layers = 0; copy_t2t(&c); assert(backing_blits == 1 && !phase && g_stat_ops == 14);
    assert(backing_region.srcOffsets[0].x == 2 + 200 && backing_region.dstOffsets[1].x == 1 + 400);
    c.sr.width = c.sr.height = 13; copy_t2t(&c);   // only source scratch is cached
    c.sr.width = c.sr.height = 200; c.dr.width = c.dr.height = 26; copy_t2t(&c);   // only destination scratch
    assert(backing_blits == 3 && !phase && g_stat_ops == 16);
    blit_features = VK_FORMAT_FEATURE_BLIT_DST_BIT; copy_t2t(&c);
    blit_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT; copy_t2t(&c);
    assert(backing_blits == 3 && g_stat_ops == 16);
    blit_features = ~0u;
    images[0].samples = 4; images[0].d.width = 1920; images[0].d.height = 1080;
    images[1].block_writer = 1; images[1].d.width = 1280; images[1].d.height = 720;
    c = (p_copy_t2t){.src=&src_tex, .dst=&dst_tex, .flags=DM_COPY_RESOLVE, .sr={0,0,0,1920,1080,1}, .dr={0,0,0,1280,720,1}};
    copy_t2t(&c);
    assert(resolves == 1 && stores == 1 && resolved.extent.width == 1280 && resolved.extent.height == 720);
    assert(stored.extent.width == 1280 && stored.extent.height == 720);
    c.has_sv = c.has_dv = c.sv.set_levels = c.dv.set_levels = 1;
    c.sv.base_level = 2; c.dv.base_level = 1;
    c.sr.xoffset = -4; c.sr.yoffset = 250; c.dr.xoffset = 600; c.dr.yoffset = -3;
    copy_t2t(&c);
    assert(resolves == 2 && stores == 2 && resolved.srcOffset.x == 0 && resolved.srcOffset.y == 253);
    assert(resolved.dstOffset.x == 604 && resolved.dstOffset.y == 0 && resolved.extent.width == 36 && resolved.extent.height == 17);
    assert(stored.offset.x == 604 && stored.offset.y == 0 && stored.extent.width == 36 && stored.extent.height == 17);
    c.dr.xoffset = 640; copy_t2t(&c); assert(resolves == 2 && stores == 2);
    fit = 0; copy_t2t(&c);
    assert(resolves == 3 && stores == 3 && resolved.extent.width == 1920 && resolved.extent.height == 1080);
    assert(stored.offset.x == 640 && stored.extent.width == 1280);
    images[0].samples = 1;
    images[0].d.format = src_tex.d.format;
    images[0].f = (vka_fmt){VK_FORMAT_R32_UINT,VK_FORMAT_R32_UINT,1,0,4,1,1};
    images[1].f = (vka_fmt){VK_FORMAT_R32_SFLOAT,VK_FORMAT_R32_SFLOAT,0,0,4,1,1};
    c = (p_copy_t2t){.src=&src_tex, .dst=&dst_tex, .sr={0,0,1,8,8,2}, .dr={0,0,2,8,8,2}};
    copy_t2t(&c); assert(raw == 2);
    images[0].f = (vka_fmt){UNORM,UNORM,0,0,4,1,1};
    blit_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT; copy_t2t(&c); assert(raw == 3);
    blit_features = VK_FORMAT_FEATURE_BLIT_DST_BIT; copy_t2t(&c); assert(raw == 4);
    blit_features = ~0u; images[0].f.view = SRGB; images[0].f.srgb = 1;
    c.sr.width = c.dr.width = 256; copy_t2t(&c); assert(raw == 5);  // scratch allocation still fails
}
""".replace("PRODUCTION", replay[start:end]))


if __name__ == "__main__":
    unittest.main()
