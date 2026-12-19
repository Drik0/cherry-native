"""Inspect the real replay's sampled view ranges for NVN textures sharing mip storage."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


DM = Path(__file__).resolve().parents[2]
VK = DM / "gfx/vk_android"
NVN = DM / "gfx/nvn"


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class MipViews(unittest.TestCase):
    def test_child_ranges_and_attached_mips(self):
        tex = (VK / "vka_tex.c").read_text()
        header = (VK / "vka.h").read_text()
        replay = [
            header.split("} vka_img;", 1)[1].split("// The layers", 1)[0],
            tex[tex.index("static VkImageViewType view_type("):tex.index("uint64_t nvn_pool_fin(")],
            tex[tex.index("static VkComponentSwizzle swz1("):tex.index("// DM_VK_IMG_UPGRADE")],
            tex[tex.index("static int in_fb_image("):tex.index("// Texture ID id stands for an image")],
            tex[tex.index("typedef struct { int id; uint8_t dim, bucket; uint32_t ver, gen;"):tex.index("int vka_tex_id_in_pass_rec(")],
            tex[tex.index("int vka_img_samp_rec("):tex.index("// The Vulkan format texture ID")],
            tex[tex.index("void vka_tex_drop_pool("):tex.index("static _Thread_local int t_view_strict")],
            tex[tex.index("static void redirty_id("):tex.index("static int img_rebase(")],
        ]
        harness = r'''
#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#include "vka_soft.h"
#define VLOG(...) ((void)0)
#define VLOGQ(g, ...) ((void)0)
#define LOGQ(g, ...) ((void)0)
#define LOG_ON(g) 0
typedef struct { VkFormat vk, view; } vka_fmt;
typedef struct vka_img {
    struct vka_img *par;
    VkImage img; VkImageAspectFlags aspect; vka_fmt f; nvn_texdesc d;
    uint32_t base, levels, lvk, vtrack, vmin, layers, w, h, samples;
    int pdead, track; struct { uint64_t size; } m;
    uint64_t serial, last_frame, last_fence; uint32_t smap_n; const void *pool;
} vka_img;
typedef struct { tex_t t; view_t v; uint8_t has_v, img; } treg_ent;
#define VKA_SMAP_IM vka_img
#include "vka_smap.h"
static vksm_epochs g_map_epochs;
static vksm g_smap;
static vka_img *g_live[1]; static int g_nlive;
static int park_drop_locked(vka_img *im) { return 0; }
static void live_del(vka_img *im) { assert(g_nlive == 1 && g_live[0] == im); --g_nlive; }
static void unref_locked(vka_img *im) { assert(im->pdead); }
static struct { int replay_hot, scoped_map, descriptor_join; } V;
static smap_ent mapped[4];
static smap_ent *map_get(uint64_t serial) { return &mapped[serial]; }
static treg_ent g_treg[4]; static int g_ntreg=4, *g_tdirty, g_ntd, g_tdcap; static uint8_t *g_tdflag;
static _Atomic uint32_t versions[4], *g_tver=versions, g_tgen;
enum { TEX_IDS = 4, SAMP_IDS = 4 };
static _Atomic uint32_t samp_versions[SAMP_IDS], *g_sver=samp_versions;
static unsigned sampler_calls, fence_calls;
static int buffer_id = -1, sampler_missing;
static uint64_t recording_fence = 20;
#define VKA_ENV(k, d) (d)
static int vka_tex_id_is_buffer(int id) { return id == buffer_id; }
static uint64_t vka_frame(void) { return 12; }
static int reads, vka_grid_enabled;
static vka_img *grid_image;
static void grid_bound(vka_img *im) { grid_image = im; }
static void gpu_read(vka_img *im, uint64_t frame, uint64_t fence) { assert(im && frame == 12 && !fence); reads++; }
static uint64_t vka_rp_fence(void) { ++fence_calls; return recording_fence; }
static VkSampler vka_samp_id_rec(int id) { ++sampler_calls; return sampler_missing ? VK_NULL_HANDLE : (VkSampler)(uintptr_t)2; }
static VkSampler vka_samp_view_rec(int id, const VkFormat *fmt, int count) {
    assert(count == 1 && *fmt == VK_FORMAT_R8_UINT);
    ++sampler_calls; return (VkSampler)(uintptr_t)3;
}
static VkSampler vka_samp_default(void) { return (VkSampler)(uintptr_t)4; }
static void dirty(int **ids, int *n, int *cap, uint8_t **flag, int max, int id) { ++*n; }
static int vka_fmt_of(int f, vka_fmt *out) { return 0; }
static uint32_t view_start, view_count;
static VkImageView image_view(vka_img *i, VkFormat f, VkImageViewType type, VkImageAspectFlags asp,
                              uint32_t lv, uint32_t nl, uint32_t a, uint32_t na, const VkComponentMapping *m,
                              VkFormat *actual) {
    view_start=lv; view_count=nl; return (VkImageView)(uintptr_t)1;
}
REPLAY
static void expect_view(vka_img *im, int base, int count, unsigned start, unsigned levels) {
    treg_ent e = {0};
    e.t.d=im->d;
    if (base >= 0) { e.has_v=1; e.v.set_levels=1; e.v.base_level=base; e.v.nlevels=count; }
    VkImageView v=view_of(&e, im, VK_IMAGE_VIEW_TYPE_2D, 0, VK_FORMAT_UNDEFINED, NULL);
    assert((v != VK_NULL_HANDLE) == (levels > 0));
    if (levels) { assert(view_start == start); assert(view_count == levels); }
}
int main(void) {
    vka_img p={.img=(VkImage)(uintptr_t)1,.aspect=VK_IMAGE_ASPECT_DEPTH_BIT,.levels=4,.layers=1};
    p.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_2D,.format=0x33,.flags=0xc,.samples=1,
                      .width=7168,.height=7168,.depth=1,.levels=4};
    vka_img c=p;
    c.par=&p; c.d.width/=2; c.d.height/=2; c.d.levels=1;
    unsigned k=0; assert(nvn_tex_level_of(&p.d,&c.d,nvn_tex_parent_off(&c.d,1),&k) && k==1);
    c.lvk=k;
    expect_view(&p,-1,0,0,4);
    expect_view(&c,-1,0,1,1);
    expect_view(&c,0,3,1,1);
    expect_view(&c,1,1,0,0);
    uint32_t level=0; assert(vka_img_lv(&c,&level) && level==1);
    level=1; assert(!vka_img_lv(&c,&level));
    c.d.levels=2;
    assert(nvn_tex_level_of(&p.d,&c.d,nvn_tex_parent_off(&c.d,1),&k));
    expect_view(&c,-1,0,1,2); expect_view(&c,1,0,2,1);
    vka_img *attachment=&c;
    level=0; assert(vka_img_lv(&c,&level));
    vka_tex_feedback(&attachment,&level,1);
    V.replay_hot = 1; vka_tex_feedback(&attachment,&level,1);
    assert(in_fb(&p)); expect_view(&p,-1,0,0,1);
    vka_img other={.img=(VkImage)(uintptr_t)2}, outside={.img=(VkImage)(uintptr_t)65};
    vka_img *two[2]={&other,&c}; uint32_t levels[2]={0,level};
    vka_tex_feedback(two,levels,2);
    assert(in_fb(&p) && in_fb(&other) && !in_fb(&outside));
    vka_tex_feedback(NULL,NULL,0);
    assert(!in_fb(&p)); expect_view(&p,-1,0,0,4);
    p.base=2; p.levels=2; expect_view(&p,-1,0,0,2); expect_view(&p,0,1,0,1);
    p.vtrack=1; p.vmin=3; expect_view(&p,-1,0,1,1);
    g_treg[1].t.serial=1; g_treg[2].t.serial=1; g_treg[3].t.serial=3;
    mapped[1].im=&p; mapped[3].im=&c;
    vmemo old={.id=1,.dim=1,.im=&p}, alias={.id=2,.dim=1,.im=&p}, unrelated={.id=3,.dim=1,.im=&c};
    assert(vm_hit(&old,1,1) && vm_hit(&alias,2,1));
    p.vmin=2;
    assert(redirty_ids(&p)==2 && g_ntd==2);
    assert(!vm_hit(&old,1,1) && !vm_hit(&alias,2,1) && vm_hit(&unrelated,3,1));
    expect_view(&p,-1,0,0,2);
    V.scoped_map = 1;
    vksm map = {0};
    assert(vksm_put(&map, 3, &c));
    unrelated.bucket = vksm_epoch_bucket(3); unrelated.epoch = vksm_stamp_of(g_map_epochs, 3).value;
    assert(vm_hit(&unrelated,3,1));
    vksm_del_scoped(&map,g_map_epochs,3);
    assert(!vm_hit(&unrelated,3,1));
    VkImageView view;
    VkSampler sampler;
    uint64_t frame = 0, fence = UINT64_MAX;
    vmemo *slot = vm_slot(3, 1);
    assert(!vka_img_samp_rec(3, 1, 1, 1, &frame, &fence, &view, &sampler) && !fence_calls);
    *slot = (vmemo){.id=3,.dim=1,.im=&c,.v=(VkImageView)(uintptr_t)5,.fmt=VK_FORMAT_R8_UINT,
                    .bucket=vksm_epoch_bucket(3),.epoch=vksm_stamp_of(g_map_epochs,3).value};
    c.last_fence = 21;
    assert(vka_img_samp_rec(3, 1, 1, 1, &frame, &fence, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)3 && view == slot->v && fence_calls == 1);
    assert(c.last_frame == 12 && c.last_fence == 21 && reads == 1 && !grid_image);
    slot->id = 0;
    assert(vka_img_samp_rec(3, 1, 1, 1, &frame, &fence, &view, &sampler));
    assert(sampler_calls == 1 && fence_calls == 1);
    ++samp_versions[1];
    assert(!vka_img_samp_rec(3, 1, 1, 1, &frame, &fence, &view, &sampler));
    slot->id = 3;
    vka_grid_enabled = 1;
    assert(vka_img_samp_rec(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    assert(sampler_calls == 2 && sampler == (VkSampler)(uintptr_t)2);
    assert(grid_image == &c);
    vka_grid_enabled = 0;
    assert(vka_img_samp_rec(3, 0, 1, 0, &frame, &fence, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)4);
    attachment = &p;
    vka_tex_feedback(&attachment,&level,1);
    assert(!vka_img_samp_rec(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    vka_tex_feedback(NULL,NULL,0);
    assert(vksm_put(&map,3,&c));
    vksm_del_scoped(&map,g_map_epochs,3);
    assert(!vka_img_samp_rec(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    slot->epoch = vksm_stamp_of(g_map_epochs,3).value;
    buffer_id = 3;
    assert(!vka_img_samp_rec(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    buffer_id = -1;
    assert(vka_img_samp_rec(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    sampler_missing = 1;
    assert(!vka_img_samp_rec(3, 2, 1, 0, &frame, &fence, &view, &sampler));
    sampler_missing = 0;
    recording_fence = 22; fence = UINT64_MAX;
    assert(vka_img_samp_rec(3, 2, 1, 0, &frame, &fence, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)2 && c.last_fence == recording_fence);
    V.scoped_map = 0; V.descriptor_join = 1;
    c.pool = &c; g_live[0] = &c; g_nlive = 1;
    vka_tex_drop_pool(c.pool);
    assert(c.pdead && !g_nlive);
    assert(!vka_img_samp_rec(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    free(map.e);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / "views.c"
            exe = Path(tmp) / "views"
            c.write_text(harness.replace("REPLAY", "\n".join(replay)))
            subprocess.run(["cc", "-std=gnu11", "-I", str(DM / "third_party/vulkan-headers/include"),
                            "-I", str(VK), "-I", str(NVN), "-I", str(NVN / "include"),
                            str(c), str(NVN / "nvn_tex.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
