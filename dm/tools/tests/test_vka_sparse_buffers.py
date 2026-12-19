"""A virtual buffer has a GPU address even though Android cannot alias its pages for CPU reads."""
import subprocess
import tempfile
import unittest
from pathlib import Path

GFX = Path(__file__).resolve().parents[2] / "gfx"


def function(source, start):
    i = source.index(start)
    return source[i:source.index("\n}", i) + 2] + "\n"


class SparseBuffers(unittest.TestCase):
    def test_virtual_gpu_ranges(self):
        nvn = (GFX / "nvn/hle_nvn.c").read_text()
        mem, draw, replay = [(GFX / f"vk_android/vka_{name}.c").read_text() for name in ("mem", "draw", "exec")]
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#define die(...) abort()
#define VRED(...) (errors++)
#define VRED_ONCE VRED
typedef void pool_t;
typedef uint64_t VkBuffer, VkDeviceSize;
typedef struct { uint64_t buffer, offset, range; } VkDescriptorBufferInfo;
typedef struct { uint64_t src, dst, size; } VkBufferCopy;
static struct { uint64_t sb_range; } V = {65536};
static int errors, copies, g_cb = 1;
static uint64_t need, recorded, copied;
static void mtl_pool_need(const void *p, uint64_t n, const char *why) {
    assert(!pthread_mutex_trylock(&g_vp_mu));
    pthread_mutex_unlock(&g_vp_mu);
    need = (uintptr_t)p;
    recorded += n;
}
typedef struct { uintptr_t lo, hi; VkBuffer buf; uint32_t head; } seg_view;
static seg_view sg[2];
static const seg_view *lookup(uintptr_t a, seg_view *tmp) {
    for (int i = 0; i < 2; i++) if (sg[i].lo <= a && a < sg[i].hi) return sg + i;
    return NULL;
}
static void copy(int cb, VkBuffer a, VkBuffer b, int n, VkBufferCopy *c) {
    assert(a == 1 && b == 2 && n == 1 && c->src == copied);
    copied += c->size; copies++;
}
static uint64_t filled;
static void fill(int cb, VkBuffer b, uint64_t o, uint64_t n, uint32_t v) {
    assert(b == 2 && v == 42 && !(o & 3)); filled += n;
}
static struct {
    void (*vkCmdCopyBuffer)(int, VkBuffer, VkBuffer, int, VkBufferCopy *);
    void (*vkCmdFillBuffer)(int, VkBuffer, uint64_t, uint64_t, uint32_t);
} vk = {copy, fill};
typedef struct { uint8_t *ptr; uint64_t off, buf; } vka_span;
static uint8_t scratch[64];
static int vka_scratch(uint64_t n, int align, vka_span *s) {
    assert(n <= sizeof scratch); *s = (vka_span){scratch, 0, 1}; return 1;
}
#define vka_tex_gw_fill(d,n,v) (write_dst = (d))
#define vka_tex_gw_update(d,n,data) (write_dst = (d))
static uint64_t write_dst;
#define vka_tex_gw_copy(cb,s,d,n) (write_dst = (d))
// Cherry: vka_addr_run's sparse-pool and window fallbacks, and the transfer log, find nothing here
static uint64_t nvn_sparse_resolve(uint64_t a, uint64_t n) { (void)a; (void)n; return 0; }
static uint64_t vka_vwin_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) { (void)a; (void)n; (void)b; (void)o; return 0; }
#define vp_xfer_log(...) ((void)0)
"""
        structures = nvn[nvn.index("enum { NVRUN ="):nvn.index("static struct vpool *vpool_of(")]
        code = code.replace("typedef void pool_t;", "typedef void pool_t;\n" + structures)
        code += nvn[nvn.index("static const vpte *vpt_get("):nvn.index("static int vpool_map(")]
        code += function(nvn, "static struct vpool *vpool_at(")
        code += nvn[nvn.index("enum { BUF_REPLAY"):nvn.index("uint64_t nvn_sparse_buffer_run(")]
        code += function(nvn, "uint64_t nvn_sparse_buffer_run(")
        code += function(nvn, "static void sparse_buffer_place(uint64_t a, uint64_t n, int record) {")
        code += function(nvn, "static void sparse_buffer_need(uint64_t a,")
        code += function(mem, "uint64_t vka_addr_run(")
        code += function(mem, "uint64_t vka_buffer_run(")
        code += function((GFX / "vk_android/vka.h").read_text(), "static inline int vka_indirect_range(")
        code += function(draw, "static int mdi_ranges(")
        code += function(draw, "static int ssbo_desc(")
        code += function(replay, "static void buf_copy(")
        code += function(replay, "static void buf_fill(")
        code += function(replay, "static void buf_update(")
        code += r"""
int main(void) {
    uint8_t phys[0x5000], reservation[0x4000];
    const uint64_t va = (uintptr_t)reservation, pa = (uintptr_t)phys, src = 0x4000000000ull;
    vpte *pt[] = {NULL};
    struct vpool v = {.base=reservation, .len=sizeof reservation, .size=sizeof reservation, .pt=pt};
    struct vpool *pool = &v; g_vp = &pool; g_nvp = 1;
    sg[0] = (seg_view){src, src + 0x4000, 1, 0}; sg[1] = (seg_view){pa, pa + sizeof phys, 2, 0};
    vpt_set(&v, 0, 0x2000, phys + 0x1000);
    vpt_set(&v, 0x2000, 0x1000, phys);
    uint64_t p, b, o, cb, co;
    assert(!vka_addr_run(va, 4, &b, &o));  // no CPU alias
    assert(!nvn_sparse_buffer_run(va, 0, &p));
    assert(nvn_sparse_buffer_run(va + 0xff0, 0x3000, &p) == 0x1010 && p == pa + 0x1ff0);
    assert(!nvn_sparse_buffer_run(va + 0x3000, 4, &p));
    sparse_buffer_need(va + 0x180, 48);
    assert(need == pa + 0x1180 && recorded == 48);
    buf_copy(src, va + 0x180, 48);
    assert(copied == 48 && copies == 1 && write_dst == pa + 0x1180);
    copied = copies = 0;
    buf_copy(src, va + 0x1ff0, 48);
    assert(copied == 48 && copies == 2 && write_dst == pa);
    VkDescriptorBufferInfo bi;
    assert(ssbo_desc(va + 0xff0, 48, &bi, &p) && bi.buffer == 2 && bi.offset == 0x1ff0 && bi.range == 48);
    assert(mdi_ranges(va + 0xff0, va, 3, 20, 20, &b, &o, &cb, &co) && o == 0x1ff0 && co == 0x1000);
    assert(!mdi_ranges(va + 0x1ff0, va, 3, 20, 20, &b, &o, &cb, &co));
    assert(!mdi_ranges(va + 1, va, 1, 16, 16, &b, &o, &cb, &co));
    assert(!mdi_ranges(va, va + 1, 1, 16, 16, &b, &o, &cb, &co));
    buf_copy(pa + 0x1000, va, 48);  // identical physical range
    assert(copies == 2 && !errors);
    buf_copy(pa + 0x1008, va, 48);  // overlapping aliases
    assert(copies == 2 && errors == 1);
    buf_fill(va + 0x1ff0, 48, 42);
    assert(filled == 48 && write_dst == pa);
    copied = copies = 0;
    buf_update(phys, va + 0x1ff0, 48);
    assert(copied == 48 && copies == 2 && write_dst == pa);
    assert(!ssbo_desc(va + 0x1ff0, 48, &bi, &p));
    assert(errors == 2);
    sparse_buffer_need(va + 0x1ff0, 48);
    assert(recorded == 96 && need == pa);
    vpt_set(&v, 0, 0x1000, phys + 0x4000);
    assert(ssbo_desc(va, 64, &bi, &p) && bi.offset == 0x4000);
    sg[1].head = 0x100;
    assert(ssbo_desc(va, 64, &bi, &p) && bi.offset == 0x4100 && p == pa + 0x4000);
    sg[1].head = 0;
    vpt_set(&v, 0, 0x1000, NULL);
    assert(!ssbo_desc(va, 64, &bi, &p));
    assert(ssbo_desc(pa, 64, &bi, &p) && bi.offset == 0);
    assert(p == pa);
    sparse_buffer_need(va + 0x3000, 64);  // recorded before mapping
    assert(recorded == 96);
    vpt_set(&v, 0x3000, 0x1000, phys + 0x3000);
    sparse_buffer_place(va + 0x3000, 0x1000, 0);
    assert(need == pa + 0x3000 && recorded == 96 + 0x1000);
    vpt_set(&v, 0, 0x1000, phys + 0x4000);
    sparse_buffer_place(va, 0x1000, 0);
    assert(need == pa + 0x4000 && recorded == 96 + 0x2000);
    v.len = 0x1800;
    assert(nvn_sparse_buffer_run(va + 0x1000, 0x1000, &p) == 0x800);
    assert(!nvn_sparse_buffer_run(va + 0x1800, 1, &p));
    // An untouched page of the same virtual pool never triggers placement on a new mapping.
    v.len = sizeof reservation;
    v.buffer_pages[0] = 1u << 1;
    vpt_set(&v, 0, 0x4000, phys);
    sparse_buffer_place(va, 0x4000, 0);
    assert(need == pa + 0x1000 && recorded == 96 + 0x3000);
    g_nvp = 0;
    assert(!nvn_sparse_buffer_run(va + 0x1000, 4, &p));
    free(v.buffer_pages);
    free(pt[0]);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "sparse.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                            "-pthread", source, "-o", exe], check=True)
            subprocess.run([exe], check=True)
