"""Exercise the renderer's raw-memory log allocation, fence sealing, and GPU-written results."""
import subprocess
import tempfile
import unittest
from pathlib import Path

DM = Path(__file__).resolve().parents[2]
VK = DM / 'gfx/vk_android'


class RawWriteLogs(unittest.TestCase):
    def test_many_writers_and_changing_pool_tables(self):
        tex = (VK / 'vka_tex.c').read_text()
        draw = (VK / 'vka_draw.c').read_text()
        fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vka_gml.h"
typedef struct { VkBuffer buf; uint8_t *ptr; VkDeviceSize off; } vka_span;
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static struct { unsigned sb_align; int ub_join, ub_shadows; } V = {.ub_shadows = 1};
static uint64_t done;
static unsigned differs;
static int buffers, deny, mip_moves;
static uint64_t vka_done(void) { return done; }
static unsigned vka_shader_lib_differs(void) { return differs; }
#define VRED_ONCE(...) ((void)0)
static int vka_static(size_t size, unsigned align, vka_span *s) {
    if (deny) return 0;
    s->ptr = calloc(1, size);
    assert(s->ptr);
    s->buf = (VkBuffer)s->ptr;
    buffers++;
    return 1;
}
PRODUCTION
enum { VKA_R_GMEM_MAP, VKA_R_GMEM_LOG };
static struct { vka_span s; int count; } g_gm;
static int map_calls, fail_map;
static uint64_t table_words[2][4] = {{0}, {0xc000, 0xd000}};
static int gmem_map(VkDescriptorBufferInfo *bi) {
    map_calls++;
    if (fail_map) return 0;
    g_gm.s.ptr = (uint8_t *)table_words; g_gm.count = 1;
    *bi = (VkDescriptorBufferInfo){(VkBuffer)table_words, 0, sizeof table_words};
    return 1;
}
static int gmem_log(VkDescriptorBufferInfo *bi, const uint8_t *table, int count) {
    assert(table == (uint8_t *)table_words && count == 1);
    return vka_tex_gml_take(bi, table, count);
}
static void bind_stage(int first_kind) {
    struct {int what;} r[2] = {{first_kind}, {1-first_kind}};
    MAP_LOCALS
    map_calls = 0;
    for (int i = 0; i < 2; i++) {
        VkDescriptorBufferInfo b = {0}, *bi = &b;
        int ok = 1;
        switch (r[i].what) {
        MAP_CASE
        }
        assert(ok == !fail_map);
        if (ok && r[i].what == VKA_R_GMEM_MAP) assert(bi->buffer == (VkBuffer)table_words);
        if (ok && r[i].what == VKA_R_GMEM_LOG) ((uint32_t *)bi->buffer)[0] = 1u << 1;
    }
    assert(map_calls == 1);
}
static int seen(uint64_t address, uint64_t fence) {
    for (int i = 0; i < g_ngw; i++)
        if (g_gw[i].lo == address && g_gw[i].hi == address + 4096 && g_gw[i].fence == fence) return 1;
    return 0;
}
int main(void) {
    uint64_t old[3][4] = {{0}, {0x1000,0x2000}, {0x4000,0x5000}};
    uint64_t newer[2][4] = {{0}, {0x9000,0xa000}};
    VkDescriptorBufferInfo bi, first;
    assert(vka_tex_gml_take(&first, (uint8_t *)old, 2));
    ((uint32_t *)first.buffer)[0] = 1u << 1;
    for (int i = 1; i < 512; i++) {
        assert(vka_tex_gml_take(&bi, (uint8_t *)old, 2));
        assert(bi.range == VKA_GML_BITMAP_BYTES && bi.buffer != first.buffer);
        assert(g_gml_pending->map->refs == (size_t)i + 1);
    }
    ((uint32_t *)bi.buffer)[0] = 1u << 2;   // the last draw's write was previously discarded
    assert(vka_tex_gml_take(&bi, (uint8_t *)newer, 1));
    ((uint32_t *)bi.buffer)[0] = 1u << 1;
    memset(newer, 0, sizeof newer);   // disturb the backing table before polling
    vka_tex_gw_commit(16);
    old[1][0] = 0x3000; old[1][1] = 0x4000;   // same scratch address, new submission
    assert(vka_tex_gml_take(&bi, (uint8_t *)old, 2));
    ((uint32_t *)bi.buffer)[0] = 1u << 1;
    vka_tex_gw_commit(17);
    done = 15; gml_poll(); assert(g_ngw == 0);
    done = 16; gml_poll();
    assert(g_ngw == 3 && seen(0x1000, 16) && seen(0x4000, 16) && seen(0x9000, 16));
    done = 17; gml_poll(); assert(g_ngw == 4 && seen(0x3000, 17));
    assert(vka_ub_write_epoch() == 2);
    int before = buffers;
    assert(vka_tex_gml_take(&bi, (uint8_t *)old, 2));
    assert(buffers == before && !((uint32_t *)bi.buffer)[0]);
    vka_tex_gw_commit(18);
    differs = VKA_ABI_LOG_PAGES;
    deny = 1; assert(!vka_tex_gml_take(&bi, NULL, 0)); deny = 0;
    for (int i = 0; i < 300; i++) {
        assert(vka_tex_gml_take(&bi, NULL, 0) && bi.range == VKA_GML_PAGES_BYTES);
        uint32_t *words = (uint32_t *)bi.buffer;
        words[1] = 0x100 + i;
        words[0] = i == 299;
    }
    assert(buffers == before + 300);
    vka_tex_gw_commit(19);
    done = 18; gml_poll(); assert(g_ngw == 4);
    done = 19; gml_poll();
    for (int i = 0; i < 300; i++) assert(seen((uint64_t)(0x100 + i) << 12, 19));
    assert(g_gml_full == 1 && g_gml_none == 1 && !g_gml_pending);
    differs = 0;
    for (fail_map = 0; fail_map <= 1; fail_map++) {
        bind_stage(VKA_R_GMEM_MAP);
        bind_stage(VKA_R_GMEM_LOG);
    }
    mip_moves = 1;
    vka_tex_gw_commit(20);
    assert(!mip_moves);   // A new submission cannot reuse the last one's mip snapshots.
    done = 20; gml_poll(); assert(seen(0xc000, 20));
}
'''
        parts = [tex[tex.index('enum { GW_COPY'):tex.index('static void gw_add')],
                 tex[tex.index('typedef struct {\n    const uint8_t *table;'):tex.index('static int img_by_mem')],
                 tex[tex.index('static void gw_grow'):tex.index('// DM_VK_NANSCAN storage watch')]]
        commit = tex.index('void vka_tex_gw_commit')
        parts.append(tex[commit:tex.index('\n}', commit) + 2])
        stage = draw[draw.index('int stage_write_descriptors('):]
        locals_ = stage[stage.index('    VkDescriptorBufferInfo map'):stage.index('    VkFormat paired')]   # the raw-memory locals; the sampler ones after them are not used here
        cases = stage[stage.index('case VKA_R_GMEM_MAP:'):stage.index('case VKA_R_SHARED_SPILL:')]
        fixture = fixture.replace('MAP_LOCALS', locals_).replace('MAP_CASE', cases)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, 'logs.c')
            path.write_text(fixture.replace('PRODUCTION', '\n'.join(parts)))
            exe = Path(tmp, 'logs')
            subprocess.run(['clang', '-fsanitize=address,undefined', '-Werror', '-I', str(VK),
                            '-I', str(DM / 'third_party/vulkan-headers/include'), str(path), '-pthread', '-o', str(exe)],
                           check=True)
            subprocess.run([exe], check=True)


if __name__ == '__main__':
    unittest.main()
