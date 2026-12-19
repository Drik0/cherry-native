"""The boot predictor's rules (DM_VK_PREDICT; dm/gfx/vk_android/vka_prediction.inc), checked on the real source with small stubs: the prediction store's index, loads,
failures and restarts, a late draw's load made before the gate, the hold's end, and a failed prediction leaving the shared maps (layouts, shader table) as if it never ran.
The file formats and the declaration table are checked in dm/host/tests/t_android_libsahead.c"""
from pathlib import Path
import subprocess
import tempfile
import unittest

VK = Path(__file__).resolve().parents[2] / 'gfx/vk_android'
REPO = Path(__file__).resolve().parents[3]


def section(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def hold_fixture():
    """The boot hold, the gate and the hold work's parts of vka_pso.c / vka_prediction.inc with small stubs (the hold and compute tests)"""
    pso, inc = ((VK / n).read_text() for n in ('vka_pso.c', 'vka_prediction.inc'))
    fixture = r'''
#include "vka_psogate.h"
#include "vka_pwbusy.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
static int stop_ms = 300;
#define VKA_ENV(key, value) (!strcmp(key, "DM_VK_PREDICT_STOP_MS") ? stop_ms : !strcmp(key, "DM_VK_PREPARE_SHOW_MS") ? 0 : (value))
#define VLOG(...) ((void)0)
#define VLOGQ(...) ((void)0)
#define VRED(...) ((void)0)
static pid_t reniced;
#define setpriority(which, who, prio) (reniced = (pid_t)(who), 0)
static pid_t gettid(void) { uint64_t t; pthread_threadid_np(NULL, &t); return (pid_t)(t & 0x7fffffff) + 1; }
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static int vka_hung(void) { return 0; }
static pthread_mutex_t g_prep_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_prep_cv = PTHREAD_COND_INITIALIZER;
static _Atomic int g_prep, g_gate_t, g_pso_paused; static uint64_t g_prep_t0;
static _Atomic unsigned g_pw_checked, g_pw_made, g_pw_had, g_pw_bad, g_pw_left, g_pw_done; static unsigned g_pw_target; static int g_pw_threads = 1;
static void prep_clock(int on) { (void)on; }
static void prep_arm(void) { static int armed; if (armed++) return; atomic_store(&g_prep, 1); g_prep_t0 = now_ns(); }   // (main arms it; the hold's own pthread_once call finds it armed)
static int prep_state(int on) { (void)on; return VKPG_HOLD_ON; }   // (the prewarm thread is still in its predictions)
static void vka_pso_pause(int on) { (void)on; }
static pthread_mutex_t g_unf_mu = PTHREAD_MUTEX_INITIALIZER; static vkpb_set g_pbusy, g_punf; static char g_pbusy_path[] = "p.busy", g_punf_path[] = "p.unfinished";
static int g_spec_exiting;
static vkpb_set g_busy;
static char g_busy_path[] = "c.busy";
static void unf_write(const char *path, const vkpb_set *s) {
    FILE *f = fopen(path, "w"); assert(f); for (int i = 0; i < s->n; ++i) fprintf(f, "%016llx\n", (unsigned long long)s->k[i]); fclose(f);
}
static void pause_point(void) {}
static uint64_t pso_heavy_ns(void) { return 1000000000ull; }
static int heavy_has(uint64_t k) { (void)k; return 0; }
static int slots = 1;   // (one compile at a time: Turnip's default in play)
static int gate_slots(void) { return slots; }
static _Atomic int g_gate_slots_cs = 1; static _Thread_local int g_gate_cs;   // (the slots of compute compiles)
#define M_PURGE 0
static int mallopt(int what, int v) { (void)what; (void)v; return 1; }   // (bionic's, not on the Mac)
static int pso_overlap(void) { return 0; }
static struct { int cache_ctl; } V;
static pthread_mutex_t g_gate_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_gate_cv = PTHREAD_COND_INITIALIZER;
static vkpg_state g_gate; static _Atomic int g_gate_maps = -1, g_gate_mx; static _Atomic uint64_t g_gate_spec_held, g_gate_spec_since, g_gate_spec_cached, g_gate_frame_wait_ns, g_gate_spec_wait_ns;
'''
    fixture += section(pso, 'enum { NBUILD = 16 };', '\n') + '\n'
    fixture += section(pso, 'static struct { _Atomic pid_t tid; _Atomic uint64_t t0, vs, fs; const char *_Atomic what; } g_build[NBUILD];', '\n') + '\n'
    fixture += section(pso, 'enum { HW_MAX = 16 };', "// The background compiles' gate")
    fixture += section(pso, 'static void spec_since(int over)', "// A job's shaders against the .heavy list")
    fixture += section(pso, 'static _Atomic int g_pred_busy, g_pred_stop', '// Why vkpg_hold let the game go')
    fixture += section(pso, 'static const char *const PREP_WHY[]', ';') + ';\n'
    fixture += section(pso, 'int dm_guest_suspended(void)', '// For the launcher')
    fixture += section(pso, '// The library\'s compute pass in the hold (hold_compute, before pw_main)', '// After the first submission decided')
    fixture += section(inc, 'static int pred_live(void)', '\n') + '\n'
    fixture += section(inc, '// <cache>.pred.busy: a prediction', '// Under g_save_mu (save_now, the saver)')
    fixture += section(inc, 'static int pred_enter(void)', 'static int pred_drop(')
    return fixture


class Predict(unittest.TestCase):
    def test_game_setting_reaches_the_game(self):
        # the Speed toggle stores DM_VK_PREDICT as the game's Advanced value; its row is owned (docs/advanced_settings.tsv), and AdvancedSettings.active leaves owned rows
        # out, so GameActivity must pass it itself (until aw198 it did not: the toggle did nothing)
        tsv = (REPO / 'docs/advanced_settings.tsv').read_text(encoding='utf-8')
        row = next(l.split('\t') for l in tsv.splitlines() if l.startswith('DM_VK_PREDICT\t'))
        self.assertTrue(row[10], 'the row is owned by the toggle')
        src = REPO / 'android/app/src/main/java/dev/nxnative/android'
        prefs = (src / 'Prefs.java').read_text(encoding='utf-8')
        getter = section(prefs, 'static boolean predictPipelines(Context c, String titleId)', '\n    }')
        self.assertIn('AdvancedSettings.effective(c, "DM_VK_PREDICT", titleId)', getter)
        self.assertIn('value == null ? Recommend.bool(rec(c, titleId, Recommend.PREDICT_PIPELINES), false) : "1".equals(value)', getter)
        ga = (src / 'GameActivity.java').read_text(encoding='utf-8')
        self.assertIn('if (Prefs.predictPipelines(this, id)) env.add("DM_VK_PREDICT=1");', ga)

    def test_off_path_unchanged(self):
        """Off (no store entries) the draw and lookup paths are the original code: no hook in the draw path, nothing in the map's entry, the store asked only on a miss"""
        draw, pso = (VK / 'vka_draw.c').read_text(), (VK / 'vka_pso.c').read_text()
        self.assertNotIn('vka_pso_pend', draw)
        self.assertNotIn('pred', section(pso, 'typedef struct gval {', '\n'))
        self.assertNotIn('pred', section(pso, 'static void pw_used(', '\n}'))
        obtain = section(pso, 'const vka_gkey *k, int prewarm, int *made) {\n', '\n}')
        self.assertEqual(obtain.count('ps_has('), 1)
        self.assertEqual(obtain.count('ps_obtain('), 2)
        self.assertLess(obtain.index('km_put(&g_gfx'), obtain.index('ps_has('))   # (a miss only: a map hit returns before)

    def test_store(self):
        """The store's real code (vka_prediction.inc ps_*) over a file, with a stub driver whose cache gives a pipeline only for the exact blob of its create info"""
        pso, inc = ((VK / n).read_text() for n in ('vka_pso.c', 'vka_prediction.inc'))
        fixture = r"""
#include "vka_predict.h"
#include "vka_memu_spv.h"
#include "vka_cachefile.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define VKA_NSTAGE 8
typedef void *VkPipeline, *VkPipelineLayout, *VkPipelineCache, *VkDevice;
typedef int VkResult;
#define VK_NULL_HANDLE NULL
#define VK_SUCCESS 0
#define VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO 17
#define VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT 0x100
typedef struct { int sType; const void *pNext; unsigned flags; size_t initialDataSize; const void *pInitialData; } VkPipelineCacheCreateInfo;
typedef struct { unsigned flags; int stage; } entry;
typedef struct vka_shader { uint64_t key; const entry *e; int max_v, memu; } vka_shader;
typedef struct { VkPipelineLayout layout; } vka_layout;
static int vka_shader_is_variant(const vka_shader *s) { (void)s; return 0; }
static int mb = 256, soa_on = 1;
#define VKA_ENV(key, value) (!strcmp(key, "DM_VK_PREDICT_MB") ? mb : !strcmp(key, "DM_VK_MESH_EMU_SOA") ? soa_on : (value))
#define VLOGQ(category, ...) do { if (0) printf(__VA_ARGS__); } while (0)
#define VRED(...) ((void)0)
static uint64_t now_ns(void) { return 0; }
typedef struct { size_t n; uint8_t d[512]; } stub_cache;
static int caches, refuse, fromcache, made_flags;
static VkResult create_cache(VkDevice d, const VkPipelineCacheCreateInfo *ci, const void *a, VkPipelineCache *c) {
    (void)d; (void)a; stub_cache *s = calloc(1, sizeof *s); assert(ci->initialDataSize <= sizeof s->d);
    s->n = ci->initialDataSize; memcpy(s->d, ci->pInitialData, s->n); *c = s; caches++; return VK_SUCCESS;
}
static void destroy_cache(VkDevice d, VkPipelineCache c, const void *a) { (void)d; (void)a; free(c); caches--; }
static struct { VkResult (*vkCreatePipelineCache)(VkDevice, const VkPipelineCacheCreateInfo *, const void *, VkPipelineCache *); void (*vkDestroyPipelineCache)(VkDevice, VkPipelineCache, const void *); } vk = {create_cache, destroy_cache};
static struct { VkDevice dev; struct { uint8_t pipelineCacheUUID[16]; struct { uint32_t maxDrawIndexedIndexValue; } limits; } props; } V;
static uint64_t g_pc_lib = 77;
static uint64_t g_pc_carried_from;
static int g_pred_fresh;
static char g_ps_path[1100];
static void blob_for(vka_shader *const sh[VKA_NSTAGE], const vka_gkey *k, uint8_t out[32]) {   // the driver's cache data for this create info
    uint64_t h = vka_pw_fnv(k, sizeof *k, sh[0]->key * 31 + (sh[1] ? sh[1]->key : 0));
    for (int i = 0; i < 4; i++) memcpy(out + 8 * i, &h, 8);
}
static VkPipeline graphics_from_cache(VkPipelineCache c, unsigned flags, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {
    (void)lay; fromcache++; made_flags = flags; stub_cache *s = c; uint8_t want[32]; blob_for(sh, k, want);
    return !refuse && s->n == 32 && !memcmp(s->d, want, 32) ? (VkPipeline)0x1234 : NULL;   // (FAIL_ON: compiles nothing, so another blob gives none)
}
// The stub driver's compute blob identifies both the shader module and the descriptor layout.
enum { CS_FRAME, CS_ASYNC, CS_PREP, CS_PATHS, VK_ERROR_FEATURE_NOT_PRESENT = -1 };
typedef struct { VkPipeline p; int result, fb; unsigned subgroup; uint64_t driver_ns; } cs_result;
static int sync_builds, g_pred_on = 1;
static uint64_t g_ncs_over, g_ncs, g_nfail;
static stub_cache main_cache;
static VkPipelineCache g_pc = &main_cache;
static void pc_open(void) {}
static void cs_measure(unsigned path, int fb, int result, uint64_t ns, int typed) {}
static const char *cs_cache_status(int fb) { return "hit"; }
static void vka_pso_save(int force) {}
static cs_result cs_create(VkPipelineCache c, unsigned flags, vka_shader *cs, const vka_layout *lay, uint64_t u, uint64_t s, int track) {
    uint64_t bytes[] = {cs->key, (uintptr_t)lay->layout}; stub_cache *cache = c;
    assert(!u && !s);
    if (track) { assert(c == g_pc && !flags); sync_builds++; }
    if (!flags) { cache->n = sizeof bytes; memcpy(cache->d, bytes, sizeof bytes); }
    else assert(flags == VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
    return (cs_result){(!flags || !refuse) && cache->n == sizeof bytes && !memcmp(cache->d, bytes, sizeof bytes) ? (VkPipeline)1 : NULL};
}
static vkpr_decls g_decls;
static _Atomic int g_pred_planned; static int g_prep_floor, zero, private_modules;
static uint8_t *g_pred_buf, *g_pw_load; static size_t *g_pred_off, g_pw_load_len; static unsigned g_pred_n;
enum { DMSH_VK_STAGE_MS = 7 };
static const entry gl_entry = {1, 7}, task_entry = {1, 6};
#define DMSH_VK_F_GL_DEPTH 1
static vka_shader parents[] = {{0x6218f01c6a85975e, &gl_entry, 4}, {0x989ed4ce491746ca, &gl_entry, 32}, {33, &task_entry, 1}, {44, &gl_entry, 32}};
static vka_shader *vka_shader_by_key(uint64_t key) {
    for (size_t i = 0; i < sizeof parents / sizeof parents[0]; i++) if (parents[i].key == key) return &parents[i];
    return NULL;
}
static int vka_predict_stage(uint64_t key) { vka_shader *s = vka_shader_by_key(key); return s ? s->e->stage : -1; }
struct vka_lyh;
static int borrows;
static vka_shader *vka_memu_parent_open(uint64_t key, struct vka_lyh **held) { *held = NULL; borrows++; return vka_shader_by_key(key); }
static void vka_memu_parent_close(vka_shader *s, struct vka_lyh *held) { borrows--; }
typedef struct { int state; vka_memu_layout L; } vka_memu_sh;
static void memu_describe(vka_shader *s, vka_memu_sh *d, char *err, size_t n) {
    d->state = 1; d->L = (vka_memu_layout){.task = s->e->stage == 6, .indexed = 1, .vw = 4, .max_v = s->max_v};
}
static void arena_limits(uint32_t *start, uint32_t *end) { *start = 16; *end = 128; }
static int vka_depth_zero(void) { return zero; }
static int pred_live(void) { return 1; }
static void vka_shader_trial(int on) {}
static int prep_low_memory(uint64_t av) { return 0; }
static uint64_t mem_avail_mb(void) { return 4096; }
static int cs_shared_over(const vka_shader *s) { return 0; }
static int layout_slow(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *lay, int keep_fail) {
    assert(compute && !keep_fail && sh[5]); lay->layout = (void *)1; return 1;
}
static pthread_mutex_t g_pw_mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { struct { uint64_t hash; } cost; } pw_entry;
static pw_entry recorded;
static pw_entry *pw_slot(uint64_t h) { return h == recorded.cost.hash ? &recorded : NULL; }
"""
        fixture += section((VK / 'vka_memu.h').read_text(), '#define VKA_MEMU_KEY_CS', 'vka_memu_sh *vka_memu_of')
        fixture += section((VK / 'vka_memu.c').read_text(), 'unsigned vka_memu_orders(', 'int vka_memu_arena(')
        fixture += section(inc, 'enum { PRED_MESH_MAX', "// The prediction store's index")
        fixture += r"""
static vka_shader *vka_memu_trial_cs(vka_shader *s, int form) {
    private_modules++; vka_shader *v = malloc(sizeof *v); *v = *s; v->key ^= vka_memu_tag(form); return v;
}
static void vka_memu_free_cs(vka_shader *s) { private_modules--; free(s); }
"""
        fixture += section(pso, 'typedef struct gval {', '\n') + '\n'
        fixture += section(pso, 'typedef struct { vka_shader *sh[VKA_NSTAGE]; VkPipelineLayout layout; vka_gkey k; } gkey_full;', '\n') + '\n'
        fixture += r"""
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_busy_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_ngfx, g_made, g_frame_made, g_create_ns; static double g_create_ms;
static _Atomic uint32_t g_ps_loads, g_ps_failed;
static int noted; static pwrec noted_r; static uint32_t noted_klen;
static void pw_note(int kind, vka_shader *const sh[5], const void *kb, uint32_t klen, uint64_t cost_ns) {   // the frame path's record: .keys at the next save
    (void)kb; (void)cost_ns; noted++; memset(&noted_r, 0, sizeof noted_r); noted_r.kind = (uint8_t)kind; noted_klen = klen;
    for (int i = 0; i < 5; i++) noted_r.key[i] = sh[i] ? sh[i]->key : 0;
}
"""
        fixture += section(inc, "// The prediction store's index", 'int vka_predict_on(void)')
        fixture += section(inc, '// The store at a start (pred_files_load)', '// Once (pred_files_load_once')
        fixture += section(inc, 'static int pred_append(', 'static int pred_plan(void)')
        fixture += section(inc, 'static VkPipeline pred_mesh_build(', '// Recipe i of the plan')
        fixture += inc[inc.index('// ---------- Play: a map miss made from the store'):]
        fixture += section(pso, 'static void pw_note_cs(', '// The records of one list')
        fixture += section(pso[pso.index('// A new compute entry g'):], 'static void cs_build(', 'VkPipeline vka_cs_pipeline(')
        fixture += r"""
static vka_gkey key(int n) { vka_gkey k; memset(&k, 0, sizeof k); k.ncolor = 1; k.samples = 1; k.cfmt[0] = 37 + n; return k; }
static const size_t LEN = offsetof(gkey_full, k) + sizeof(vka_gkey);
static void put(vka_shader *const sh[VKA_NSTAGE], const vka_gkey *k, int good) {   // as pred_one: the recipe and its small cache's data
    uint8_t rec[VKPS_RMAX], blob[32]; uint64_t h;
    assert(ps_recipe(sh, k, sizeof *k, rec, &h));
    blob_for(sh, k, blob); if (!good) blob[0] ^= 1;
    assert(ps_append(rec, sizeof(pwrec) + sizeof *k, blob, sizeof blob) == 1);
}
static void reopen(void) { if (g_ps_fd >= 0) close(g_ps_fd); free(g_ps); g_ps = NULL; free(g_ps_slot); g_ps_slot = NULL; g_ps_fd = -1; atomic_store(&g_ps_n, 0); ps_open(); }
static long size(void) { return lseek(g_ps_fd, 0, SEEK_END); }
static int obtain(vka_shader *const sh[VKA_NSTAGE], const vka_gkey *k, gval *g) { memset(g, 0, sizeof *g); g->busy = 1; return ps_obtain(g, LEN, sh, NULL, k, 0, 0); }
int main(int argc, char **argv) {
    (void)argc; snprintf(g_ps_path, sizeof g_ps_path, "%s", argv[1]); V.props.pipelineCacheUUID[0] = 1;
    vka_shader vs = {0xa1}, fs = {0xf1}, fs2 = {0xf2}; vka_shader *A[VKA_NSTAGE] = {&vs, &fs}, *B[VKA_NSTAGE] = {&vs, &fs2};
    vka_gkey k0 = key(0), k1 = key(1); gval g;
    // Off: no store, nothing asked of the driver, nothing published or recorded
    assert(!ps_has(A, &k0, LEN) && !obtain(A, &k0, &g) && g.busy && !fromcache && !noted && !g_ps_loads);
    // A new store: its header only. Two entries, read back after a restart
    ps_open(); assert(g_ps_fd >= 0 && atomic_load(&g_ps_n) == 0 && size() == sizeof(vkps_hdr));
    put(A, &k0, 1); put(B, &k1, 0);
    reopen(); assert(atomic_load(&g_ps_n) == 2);
    pred_store_uncache(); reopen(); assert(atomic_load(&g_ps_n) == 2);   // (the hold's end: written out and dropped from the page cache, the entries all there)
    assert(ps_has(A, &k0, LEN) && ps_has(B, &k1, LEN) && !ps_has(A, &k1, LEN));
    // A library update kept the driver's stamped cache. Retain predictions as candidates
    // without reading blobs at boot. A new process sees the new stamp. A changed shader
    // with the same recipe keys (B below) still has to pass the driver's cache-only test.
    long stored = size();
    g_pc_carried_from = g_pc_lib; g_pc_lib++;
    reopen(); assert(atomic_load(&g_ps_n) == 2 && size() == stored && !fromcache);
    g_pc_carried_from = 0;
    reopen(); assert(atomic_load(&g_ps_n) == 2 && size() == stored && !fromcache);
    assert(ps_holds(g_ps[0].h, sizeof(pwrec) + sizeof k0));
    // A load: the pipeline from that blob alone with FAIL_ON, the small cache destroyed, published, recorded as a frame-path pipeline (promotion), counted
    assert(obtain(A, &k0, &g) && g.p == (VkPipeline)0x1234 && !g.busy && caches == 0 && made_flags == VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
    assert(noted == 1 && noted_r.kind == VKA_PW_GFX && noted_r.key[0] == 0xa1 && noted_r.key[1] == 0xf1 && noted_klen == sizeof k0 && g_ps_loads == 1 && g_frame_made == 1);
    // A failed load (the driver gives nothing for that blob): 0, the entry bad, not asked again; the caller's normal path follows
    int before = fromcache;
    assert(!obtain(B, &k1, &g) && g.busy && !g.p && g_ps_failed == 1 && atomic_load(&g_ps[1].bad) && caches == 0 && noted == 1);
    assert(!ps_has(B, &k1, LEN) && !obtain(B, &k1, &g) && fromcache == before + 1);
    // A changed byte on disk (the checksum): bad, the driver not asked
    reopen(); { uint8_t x; pread(g_ps_fd, &x, 1, (off_t)(g_ps[0].off + sizeof(vkps_ent) + g_ps[0].rlen + 5)); x ^= 1; pwrite(g_ps_fd, &x, 1, (off_t)(g_ps[0].off + sizeof(vkps_ent) + g_ps[0].rlen + 5)); }
    before = fromcache;
    assert(!obtain(A, &k0, &g) && fromcache == before && atomic_load(&g_ps[0].bad) && g_ps_failed == 2);
    // A hash shared with another recipe: the whole recipe compared, so the other's blob is never used, and the entry stays good
    reopen(); put(A, &k0, 1); assert(atomic_load(&g_ps_n) == 3);
    g_ps[2].h = g_ps[1].h;   // (B's hash on A's entry, its slot walked to from that hash as a real one's would be)
    memset(g_ps_slot, 0, VKPR_SLOTS * sizeof *g_ps_slot); for (uint32_t i = 0; i < 3; i++) ps_slot_put(i);
    { uint8_t rec[VKPS_RMAX]; uint64_t h; ps_recipe(B, &k1, sizeof k1, rec, &h); assert(h == g_ps[1].h); }
    atomic_store(&g_ps[1].bad, 1); before = fromcache;
    assert(ps_has(B, &k1, LEN) && !obtain(B, &k1, &g) && fromcache == before && !atomic_load(&g_ps[2].bad) && g_ps_failed == 2);
    // A partial entry at the end (the process ended while appending): cut off at the next start
    reopen(); long whole = size(); assert(atomic_load(&g_ps_n) == 3);
    put(B, &k0, 1); assert(ftruncate(g_ps_fd, size() - 7) == 0);
    reopen(); assert(atomic_load(&g_ps_n) == 3 && size() == whole);
    // Full: DM_VK_PREDICT_MB counts the bytes on disk
    mb = 0; { uint8_t rec[VKPS_RMAX], blob[32] = {0}; uint64_t h; ps_recipe(B, &k0, sizeof k0, rec, &h); assert(ps_append(rec, sizeof(pwrec) + sizeof k0, blob, sizeof blob) == -1 && ps_full()); } mb = 256;
    // The index: three entries of one hash in the last slot, all found by walking on past the end of the slots to the start; a free slot ends a walk
    { uint32_t n = atomic_load(&g_ps_n), s = VKPR_SLOTS - 1, found = 0;
      for (uint32_t i = n; i < n + 3; i++) { g_ps[i].h = VKPR_SLOTS - 1; g_ps[i].rlen = 99; ps_slot_put(i); }
      while (ps_next(VKPR_SLOTS - 1, 99, &s)) found++;
      assert(found == 3 && ps_holds(VKPR_SLOTS - 1, 99) && !ps_holds(2 * VKPR_SLOTS - 1, 99) && ps_has(A, &k0, LEN)); }
    // No linked cache stamp, a different prior library, changed layout, UUID, or a cold driver must start empty.
    g_pc_lib++; reopen(); assert(!atomic_load(&g_ps_n) && size() == sizeof(vkps_hdr));
    put(A, &k0, 1); g_pc_carried_from = 1234; g_pc_lib++;
    reopen(); assert(!atomic_load(&g_ps_n) && size() == sizeof(vkps_hdr));
    put(A, &k0, 1); g_pc_carried_from = g_pc_lib++;
    { vkps_hdr h; assert(pread(g_ps_fd, &h, sizeof h, 0) == sizeof h); h.layout++;
      assert(pwrite(g_ps_fd, &h, sizeof h, 0) == sizeof h); }
    reopen(); assert(!atomic_load(&g_ps_n) && size() == sizeof(vkps_hdr));
    put(A, &k0, 1); g_pc_carried_from = g_pc_lib++;
    V.props.pipelineCacheUUID[0] = 2; reopen(); assert(atomic_load(&g_ps_n) == 0 && size() == sizeof(vkps_hdr));
    put(A, &k0, 1); reopen(); assert(atomic_load(&g_ps_n) == 1);
    g_pc_carried_from = g_pc_lib++; g_pred_fresh = 1; reopen(); assert(atomic_load(&g_ps_n) == 0 && size() == sizeof(vkps_hdr));
    g_pred_fresh = 0;
    V.props.limits.maxDrawIndexedIndexValue = 1024; assert(vka_memu_orders(&parents[0]) == 2);
    V.props.limits.maxDrawIndexedIndexValue = 100; assert(vka_memu_orders(&parents[0]) == 3);
    soa_on = 0; assert(vka_memu_orders(&parents[0]) == 1); soa_on = 1;
    // Two declarations share a mesh, the second mesh is vertex-major only, and the task has one form.
    vkpr_declare(&g_decls, (uint64_t[5]){11, parents[0].key, 33});
    vkpr_declare(&g_decls, (uint64_t[5]){parents[0].key, 22});
    vkpr_declare(&g_decls, (uint64_t[5]){parents[1].key, 44});
    pwrec prior = mesh_recipe(parents[3].key ^ vka_memu_tag(1));
    g_pw_load = (uint8_t *)&prior; g_pw_load_len = sizeof prior; recorded.cost.hash = vka_pw_hash(&prior, NULL);
    uint8_t plan[8 * sizeof(pwrec)]; size_t offs[8], len = 0;
    g_pred_buf = plan; g_pred_off = offs;
    pred_mesh_plan(3, &len);
    uint64_t want[] = {0x2f5dbd49728af531, 33 ^ VKA_MEMU_KEY_CS, 0xd5db999b511824a5, 0x2f5dbd49728af531 ^ VKA_MEMU_KEY_SOA};
    assert(g_mesh_n == 4 && g_pred_n == 4 && g_mesh_skip == 1 && len == sizeof(pwrec) * 4);
    for (unsigned i = 0; i < g_mesh_n; i++) {
        pwrec r; memcpy(&r, plan + offs[i], sizeof r);
        assert(r.kind == VKA_PW_CS && !r.klen && r.key[0] == want[i]);
        stub_cache c = {0};
        assert(pred_mesh_build(r.key[0], g_mesh_form[i], &c) && !private_modules && !borrows);
        assert(ps_append((uint8_t *)&r, sizeof r, c.d, c.n) == 1);
    }
    reopen(); g_pred_planned = 1;
    vka_layout lay = {(void *)1};
    for (unsigned i = 0; i < g_mesh_n; i++) {
        vka_shader draw = {.key = want[i], .memu = i == 1 ? 3 : 1}; g = (gval){.busy = 1};
        cs_build(&g, &draw, &lay, 0, 0, 0, 0);
        assert(g.p && !g.busy && !caches && !sync_builds);
        assert(noted_r.kind == VKA_PW_CS && noted_r.key[0] == want[i] && !noted_klen);
    }
    refuse = 1;
    vka_shader miss = {.key = want[0], .memu = 1}; g = (gval){.busy = 1};
    cs_build(&g, &miss, &lay, 0, 0, 0, 0);
    assert(g.p && !g.busy && !caches && sync_builds == 1);
    miss.key = 77; g = (gval){.busy = 1};
    cs_build(&g, &miss, &lay, 0, 0, 0, 0); assert(g.p && !g.busy && sync_builds == 2);
    g_mesh_n = g_mesh_skip = g_pred_n = len = 0;
    pred_mesh_plan(3, &len); assert(!g_mesh_n && g_mesh_skip == 5);
    zero = 1; pred_mesh_plan(3, &len); assert(g_mesh_n == 4 && !vka_memu_tag_gl(g_mesh_form[0]));
    puts("mesh compute: both reported keys, one task and one alternate order loaded; refused and absent blobs built synchronously");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'store'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-unused-result', '-fsanitize=address,undefined', '-I', VK, '-x', 'c', '-', '-pthread', '-o', exe],
                           input=fixture, text=True, check=True)
            subprocess.run([exe, Path(td) / 'x.pstore'], check=True)

    def test_blended_load_not_gated(self):
        """A late draw's store load on the background thread (as_main) is made before the gate, so it never waits behind a compile holding the slot; one that fails is
        compiled through the gate as before"""
        pso = (VK / 'vka_pso.c').read_text()
        fixture = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define VKA_NSTAGE 8
typedef struct vka_shader { uint64_t key; } vka_shader;
typedef struct { int set; } vka_layout;
typedef struct { int x; } vka_gkey;
typedef struct gval { void *p; } gval;
#define pthread_setname_np(t, n) ((void)(t), (void)(n))
#define setpriority(a, b, c) 0
static void vka_fp_host(const char *n) { (void)n; }
static void pause_point(void) {}
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static int vkpg_take_oldest(uint64_t a, uint64_t b, int64_t c) { (void)a; (void)b; (void)c; return 1; }
static pthread_mutex_t gate_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t gate_cv = PTHREAD_COND_INITIALIZER; static int gate_busy = 1; static _Atomic int entered, built, loads;
static int gate_enter(int frame, int heavy, void *x) { (void)frame; (void)heavy; (void)x; entered++; pthread_mutex_lock(&gate_mu); while (gate_busy) pthread_cond_wait(&gate_cv, &gate_mu); pthread_mutex_unlock(&gate_mu); return 1; }
static int gate_heavy(const vka_shader *a, const vka_shader *b) { (void)a; (void)b; return 0; }
static void gate_hold(int tok, uint64_t k) { (void)tok; (void)k; }
static void gate_leave(int tok) { (void)tok; }
static void cs_build(gval *g, vka_shader *s, const vka_layout *l, uint64_t u, uint64_t m, int a, int b) { (void)g; (void)s; (void)l; (void)u; (void)m; (void)a; (void)b; }
static void gfx_build(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int pw, int as, uint64_t t) { (void)len; (void)sh; (void)lay; (void)k; (void)pw; (void)as; (void)t; g->p = (void *)2; built++; }
static int store_ok = 1;
"""
        fixture += section(pso, 'typedef struct as_job {', '\n') + '\n'
        fixture += section(pso, 'static as_job *g_as_head', '\n') + '\n'
        fixture += section(pso, 'static _Atomic uint64_t g_as_queued', '\n') + '\n'
        fixture += section(pso, 'static int g_as_order = -1;', '\n') + '\n'
        fixture += r"""
static int ps_obtain(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, uint64_t t, int bg) { (void)len; (void)sh; (void)lay; (void)k; (void)t; assert(bg); loads++; if (store_ok) g->p = (void *)1; return store_ok; }
static int ps_has(vka_shader *const sh[VKA_NSTAGE], const vka_gkey *k, size_t len) { (void)sh; (void)k; (void)len; return 1; }
"""
        fixture += section(pso, 'static void *as_main(void *a) {', '\nstatic int g_as_n;')
        fixture += section(pso, 'static void as_queue(gval *g', '\n}') + '\n}\n'
        fixture += r"""
static int as_cost(vka_shader *const sh[VKA_NSTAGE]) { (void)sh; return 1; }
static int wait_for(_Atomic int *v, int want) { for (int i = 0; i < 2000 && atomic_load(v) < want; i++) usleep(1000); return atomic_load(v) >= want; }
int main(void) {
    pthread_t t; pthread_create(&t, NULL, as_main, NULL);
    vka_shader vs = {1}; vka_shader *sh[VKA_NSTAGE] = {&vs}; vka_layout lay = {0}; vka_gkey k = {0};
    gval g1 = {0}, g2 = {0};
    // A compile holds the gate (gate_busy): a load is made anyway, the gate not entered
    as_queue(&g1, 8, sh, &lay, &k, now_ns(), 1);
    while (atomic_load(&g_as_depth)) usleep(1000);
    assert(g1.p == (void *)1 && loads == 1 && entered == 0 && built == 0);
    // A load that fails: compiled through the gate as any miss, once the slot is free
    store_ok = 0; as_queue(&g2, 8, sh, &lay, &k, now_ns(), 1);
    assert(wait_for(&entered, 1) && loads == 2 && !built);
    pthread_mutex_lock(&gate_mu); gate_busy = 0; pthread_cond_broadcast(&gate_cv); pthread_mutex_unlock(&gate_mu);
    assert(wait_for(&built, 1) && g2.p == (void *)2);
    return 0;
}
"""
        fixture = fixture.replace('static void *as_main(void *a) {', 'static int as_cost(vka_shader *const sh[VKA_NSTAGE]);\nstatic void *as_main(void *a) {', 1)
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'blend'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', '-x', 'c', '-', '-pthread', '-o', exe],
                           input=fixture, text=True, check=True)
            subprocess.run([exe], check=True, timeout=30)

    def test_refused_module_skips_driver_compile(self):
        pso = (VK / 'vka_pso.c').read_text()
        make = section(pso, 'static pthread_rwlock_t g_pc_access', 'static vka_save_queue g_save_queue')
        make += section(pso, 'static VkPipeline graphics_from_cache(', '// A speculative build over the maps')
        test = r"""
#include <assert.h>
#include <stdlib.h>
#include <pthread.h>
enum { VK_SUCCESS=0, VKA_NSTAGE=8, VK_DRIVER_ID_MESA_TURNIP=18 };
typedef int VkResult;
typedef void *VkPipeline;
typedef int VkPipelineCache, VkPipelineCreateFlags, vka_shader, vka_layout, vka_gkey;
#define VK_NULL_HANDLE NULL
typedef struct { unsigned flags; } info, VkGraphicsPipelineCreateInfo;
typedef struct { info ci; } pstate;
static int bad, calls;
static int vka_shader_trial_bad(void) { return bad; }
static int pstate_fill(pstate *p, vka_shader *const *s, const vka_layout *l, const vka_gkey *k) {
    (void)p; (void)s; (void)l; bad = *k; return 1;
}
static void pstate_free(pstate *p) { free(p); }
static struct { int dev, driver_id, pc_merge; } V;
static VkPipelineCache g_pc = 1;
static pthread_rwlock_t g_pc_access;
static int create(int d, int c, int n, const info *i, void *a, VkPipeline *p) {
    (void)d; (void)c; (void)n; (void)i; (void)a;
    assert(pthread_rwlock_trywrlock(&g_pc_access) != 0);   // merge excluded inside the driver
    calls++; *p = &calls; return VK_SUCCESS;
}
static struct { int (*vkCreateGraphicsPipelines)(int, int, int, const info *, void *, VkPipeline *); } vk = {create};
MAKE
int main(void) {
    vka_gkey refused = 1, valid = 0;
    assert(!graphics_from_cache(0, 0, NULL, NULL, &refused) && calls == 0);
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP;
    assert(pc_host_sync() && graphics_from_cache(1, 0, NULL, NULL, &valid) && calls == 1);
    assert(!pthread_rwlock_trywrlock(&g_pc_access));   // merge admitted after the call
    pthread_rwlock_unlock(&g_pc_access);
    V.pc_merge = 1; assert(!pc_host_sync());
}
"""
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'refusal'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=test.replace('MAKE', make), text=True, check=True)
            subprocess.run([exe], cwd=td, check=True)

    def test_failed_prediction_leaves_no_trace(self):
        """A failed prediction leaves the shared maps (layouts, shader table) as if it never ran"""
        pso, shc = ((VK / n).read_text() for n in ('vka_pso.c', 'vka_shader.c'))
        fixture = r"""
#include "vka_pwlist.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#define VKA_NSTAGE 8
typedef void *VkPipeline, *VkPipelineLayout, *VkShaderModule;
#define VK_NULL_HANDLE NULL
typedef struct vka_shlib vka_shlib;
typedef struct vka_shader { uint64_t key; int bad, memu; uint8_t pred_only; VkShaderModule mods[1]; } vka_shader;
typedef struct { VkPipelineLayout layout; unsigned ndesc; } vka_layout;
static void destroy(void *d, void *p, void *a) { (void)d; (void)p; (void)a; }
static struct { void (*vkDestroyPipeline)(void *, void *, void *), (*vkDestroyShaderModule)(void *, void *, void *); } vk = {destroy, destroy};
static struct { void *dev; } V;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t fnv(const void *p, size_t n, uint64_t h) { return vka_pw_fnv(p, n, h); }
typedef struct { size_t klen, n; uint8_t key[8][4096]; void *val[8]; } kmap;
static void *km_get(kmap *m, const void *key, uint64_t h) { (void)h; for (size_t i = 0; i < m->n; i++) if (!memcmp(m->key[i], key, m->klen)) return m->val[i]; return NULL; }
static void km_put(kmap *m, const void *key, uint64_t h, void *v) { (void)h; assert(m->n < 8); memcpy(m->key[m->n], key, m->klen); m->val[m->n++] = v; }
"""
        fixture += section(pso, 'typedef struct { vka_shader *sh[VKA_NSTAGE]; uint64_t compute; } skey;', '\n') + '\n'
        fixture += r"""
static kmap g_lshort = {.klen = sizeof(skey)};
static int slow_ok;   // the layout the driver gives: 0 refused
static int layout_slow(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out, int keep_fail) { (void)sh; (void)compute; (void)keep_fail; out->layout = slow_ok ? (void *)1 : NULL; return slow_ok; }
"""
        fixture += section(pso, 'static int layout_get(', 'int vka_layout_of(')
        fixture += r"""
typedef struct { uint64_t key; vka_shader *sh; const vka_shlib *lib; uint64_t ch; } shent;
static shent table[8]; static int ntable;
static shent *sh_find(uint64_t key, const vka_shlib *tag, uint64_t ch) { for (int i = 0; i < ntable; i++) if (table[i].key == key && table[i].lib == tag && table[i].ch == ch) return &table[i]; return NULL; }
static void sh_put(uint64_t key, const vka_shlib *tag, uint64_t ch, vka_shader *s) { table[ntable++] = (shent){key, s, tag, ch}; }
static void vka_shlib_close(vka_shlib *l) { (void)l; }
static int next_bad;
static vka_shader *make_new(const vka_shlib *L, uint64_t key, int private_parent) { (void)L; vka_shader *s = calloc(1, sizeof *s); s->key = key; s->bad = next_bad; return s; }
"""
        fixture += section(shc, 'static _Thread_local int g_trial, g_trial_bad;', '\n') + '\n'
        fixture += section(shc, 'void vka_shader_trial(int on)', '// A shader of the run-time layer LY')
        fixture += r"""
int main(void) {
    // A layout the driver refuses: not remembered for a prediction (keep_fail 0), remembered as before for a draw
    vka_shader a = {.key = 1}; vka_shader *sh[VKA_NSTAGE] = {&a}; vka_layout lay;
    slow_ok = 0;
    assert(!layout_get(sh, 0, &lay, 0) && g_lshort.n == 0);
    slow_ok = 1;
    assert(layout_get(sh, 0, &lay, 0) && g_lshort.n == 1);   // (a later draw makes it)
    vka_shader b = {.key = 2}; sh[0] = &b; slow_ok = 0;
    assert(!layout_get(sh, 0, &lay, 1) && g_lshort.n == 2);   // the draw path, unchanged
    // A shader refused under a prediction's trial: not in the table (a draw decides it later); one made is marked pred_only (out of the cache stamp)
    vka_shlib *L = (vka_shlib *)&a;
    vka_shader_trial(1); next_bad = 1;
    assert(!vka_shader_make(L, 100) && vka_shader_trial_bad() && ntable == 0);
    vka_shader_trial(1); next_bad = 0;
    vka_shader *made = vka_shader_make(L, 101);
    assert(made && !vka_shader_trial_bad() && ntable == 1 && made->pred_only);
    vka_shader_trial(0);
    next_bad = 1; assert(!vka_shader_make(L, 102) && ntable == 2);   // outside a trial a refusal is kept, as before
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'predict'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', '-I', VK, '-x', 'c', '-', '-pthread', '-o', exe],
                           input=fixture, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_hold_end_with_prediction_in_flight(self):
        # a first Skip (or the hold's end) waits for the builds compiling: the hold ends when they return, or DM_VK_PREDICT_STOP_MS later (300 ms here);
        # "forced": a second Skip (Start now) ends it at once and hands the late build's gate slot back, so a frame's compile is admitted and not held by it
        fixture = hold_fixture() + r'''
int dm_guest_suspended(void) { return 0; }
static int compile_ms;   // how long the prediction's compile takes
static void *predict(void *a) {
    (void)a;
    assert(pred_busy_take(77) && !pred_busy_take(77));   // one build of a shader at a time among predictions
    assert(pred_enter());
    usleep(compile_ms * 1000);
    int late = !atomic_load(&g_prep);
    pred_busy_give(77, late);
    pred_leave();
    return (void *)(intptr_t)late;
}
static _Atomic int building, checked, admitted, frame_go;
static pid_t pred_tid;
static void *late_prediction(void *a) {   // pred_one's shape: the gate token, the hold of a shader, then the compile under pred_enter
    (void)a;
    int cached = 1, tok = hw_enter(0, &cached);
    assert(tok == 0 && !cached && hw_hold(tok, 77) && pred_enter());
    pred_tid = gettid();
    atomic_store(&g_build[0].vs, 77); atomic_store(&g_build[0].t0, now_ns()); atomic_store(&g_build[0].tid, pred_tid);   // (build_begin)
    atomic_store(&building, 1);
    while (!atomic_load(&checked)) usleep(1000);   // compiling until main has looked
    int late = !atomic_load(&g_prep);
    atomic_store(&g_build[0].tid, 0);   // (build_end)
    pred_leave();
    hw_leave(tok);
    return (void *)(intptr_t)late;
}
static void *frame_compile(void *a) {   // an asynchronous thread's compile that a draw waits for (as_main): gate_enter(1) and gate_hold
    (void)a;
    int tok = gate_enter(1, 0, NULL);
    assert(!pw_heavy_hold(77, UINT64_MAX));   // the released build of the same shader does not hold it
    atomic_store(&admitted, 1);
    while (!atomic_load(&frame_go)) usleep(1000);
    gate_leave(tok);
    return NULL;
}
static void status(int *f) { char b[96]; nxhost_pso_prepare_status(b, sizeof b); if (!b[0]) { f[0] = -9; return; } assert(sscanf(b, "%d %d %d %d %d", f, f + 1, f + 2, f + 3, f + 4) == 5); }
static int forced(void) {
    g_pw_target = 10; atomic_store(&g_pred_total, 5);
    prep_arm();
    pthread_t th, fr; assert(!pthread_create(&th, NULL, late_prediction, NULL));
    while (!atomic_load(&building)) usleep(1000);
    int st[5]; status(st); assert(st[0] == -9);                               // nothing shown before the hold's whole count is known (hold_plan)
    atomic_store(&g_hold_planned, 1);
    status(st); assert(st[1] == 15 && st[3] == 0 && st[4] == 0);              // one total from the start (10 recorded + 5 predicted), the first step, nothing being finished
    nxhost_pso_prepare_skip();                                                // the first Skip: stops new work, waits for the build
    assert(atomic_load(&g_prep) && atomic_load(&g_pred_stop) && !atomic_load(&g_pred_force) && !pred_enter());
    status(st); assert(st[4] == 1);                                          // one build being finished (the screen: Start now)
    assert(pw_heavy_hold(77, UINT64_MAX));                                   // (before the forced end the build holds a frame build of its shader)
    assert(!pthread_create(&fr, NULL, frame_compile, NULL));
    usleep(100000); assert(!atomic_load(&admitted));                         // the hold's build has the only slot
    uint64_t t0 = now_ns();
    nxhost_pso_prepare_skip();                                               // the second Skip, Start now: the game goes on at once
    assert(!atomic_load(&g_prep)); status(st); assert(st[0] == -9);
    while (!atomic_load(&admitted)) { assert(now_ns() - t0 < 100000000ull); usleep(1000); }   // the frame's compile admitted at once
    assert(g_gate.busy == 1 && reniced == pred_tid);                         // only the frame's compile counts; the late build at nice 19
    atomic_store(&checked, 1);
    void *late; pthread_join(th, &late); assert(late);
    atomic_store(&frame_go, 1); pthread_join(fr, NULL);
    assert(g_gate.busy == 0 && g_gate.heavy_busy == 0);                      // the late build's own leave gave nothing back twice
    printf("forced end: the frame's compile admitted after %.1f ms\n", (now_ns() - t0) / 1e6);
    return 0;
}
int main(int argc, char **argv) {
    assert(argc == 2);
    // Each boot gets one shared prediction window. A late worker cannot extend it.
    assert(pred_seconds_left(0) == -1);
    pred_begin_window(1000);
    pred_begin_window(5000001000ull);
    assert(pred_seconds_left(1000) == 10 && pred_seconds_left(9000001001ull) == 1);
    assert(pred_seconds_left(10000001000ull) == 0);
    atomic_store(&g_pred_until_ns, 0);
    assert(pred_heavy_take() && pred_heavy_take() && !pred_heavy_take());   // .heavy predictions: two at once (DM_VK_PREDICT_HEAVY)
    pred_heavy_give(1); assert(pred_heavy_take()); pred_heavy_give(1); pred_heavy_give(1); pred_heavy_give(0); assert(atomic_load(&g_pred_heavy_n) == 0);
    if (!strcmp(argv[1], "clean")) {
        assert(vkpb_add(&g_busy, 3)); unf_write(g_busy_path, &g_busy);
        assert(pred_busy_take(7) && pred_busy_take(11));
        assert(!access(g_busy_path, F_OK) && !access(g_pbusy_path, F_OK));
        vka_pso_clean_exit();
        pred_busy_give(7, 1);
        assert(pred_busy_take(19));
        assert(access(g_busy_path, F_OK) && access(g_pbusy_path, F_OK) && !g_punf.n);
        return 0;
    }
    if (!strcmp(argv[1], "forced")) return forced();
    compile_ms = atoi(argv[1]);
    prep_arm();
    pthread_t th; assert(!pthread_create(&th, NULL, predict, NULL));
    while (!atomic_load(&g_pred_busy)) usleep(1000);
    uint64_t t0 = now_ns();
    prep_end("the player skipped the rest");          // Skip, from the launcher's thread: never blocks
    assert(now_ns() - t0 < 50000000ull && atomic_load(&g_prep) && atomic_load(&g_pred_stop));
    assert(!pred_enter());                             // no new prediction after the stop
    vka_pso_prepare_hold();                            // the game's thread
    uint64_t ms = (now_ns() - t0) / 1000000;
    void *late; pthread_join(th, &late);
    if (compile_ms < stop_ms) assert(!late && ms < (uint64_t)compile_ms + 200 && !vkpb_has(&g_punf, 77));   // the compile returned: the hold ended with it
    else assert(late && ms >= (uint64_t)stop_ms && ms < (uint64_t)stop_ms + 200 && vkpb_has(&g_punf, 77));   // the bound, then the late result blacklisted
    assert(!atomic_load(&g_prep) && !g_pbusy.n);
    printf("compile %d ms: hold ended after %llu ms, late %d\n", compile_ms, (unsigned long long)ms, late != NULL);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'hold'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', '-I', VK, '-x', 'c', '-', '-pthread', '-o', exe],
                           input=fixture, text=True, check=True)
            for compile_ms in ('50', '900', 'forced', 'clean'):   # returns inside the bound (300 ms here), after it, or a second Skip
                subprocess.run([exe, compile_ms], cwd=td, check=True)


    def test_hold_compute_record(self):
        # the library's compute pass in the boot hold (vka_pso.c hold_compute, vka_shader.c vka_compute_pass_list / vka_compute_pass_done): it runs while the import's
        # record is not complete for this driver and cache, and writes it complete only when every entry was made or skipped, none failed, nothing stopped, the cache saved
        pso, shc = ((VK / n).read_text() for n in ('vka_pso.c', 'vka_shader.c'))
        game = (VK.parents[2] / 'android/app/src/main/java/dev/nxnative/android/GameActivity.java').read_text()
        self.assertIn('env.add("DM_VK_IMPORT_PROGRESS=" + ComputeProgress.file(this, temp, id));', game)   # the record the import service writes (GpuPrepareService)
        self.assertIn('hold_compute();   // (the library', pso)
        fixture = hold_fixture() + r"""
int dm_guest_suspended(void) { return 0; }
#undef VLOGQ
#define VLOGQ(tag, ...) printf(__VA_ARGS__), printf("\n")
#include <stdlib.h>
typedef struct vka_shader { uint64_t key; } vka_shader;
enum { VKA_NSTAGE = 8, DMSH_VK_STAGE_CS = 5 };
typedef struct { int set; } vka_layout;
typedef struct { unsigned entry_count; } dmsh_vk_header;
typedef struct { int stage; uint64_t key; } dmsh_vk_entry;
static const dmsh_vk_header H = {6};
static const dmsh_vk_entry E[6] = {{5, 1}, {0, 2}, {5, 3}, {5, 4}, {4, 5}, {5, 6}};   // compute entries 1, 3, 4 and 6
static struct { const dmsh_vk_header *h; const dmsh_vk_entry *ent; } g_lib = {&H, E};
static int g_lib_empty, accepted_now = 1, checkpoint_ok = 1, fail_key, stop_key, built;
static int lib_ready(void) { return 1; }
static uint64_t vka_compute_cache_id(int *a) { *a = accepted_now; return 0x1234567890abcdefull; }
static int stop_save;
static int vka_pso_checkpoint(void) {
    if (stop_save) prep_end("the player skipped the rest");
    if (checkpoint_ok) accepted_now = 1;
    return checkpoint_ok;
}
static int vka_cache_replace(const char *path, const void *b, size_t n) { FILE *f = fopen(path, "w"); if (!f) return 0; fwrite(b, 1, n, f); fclose(f); return 1; }
static vka_shader shaders[8];
static vka_shader *vka_shader_by_key(uint64_t k) { shaders[k].key = k; return &shaders[k]; }
static int vka_layout_of(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out) { (void)sh; (void)compute; out->set = 1; return 1; }
static int vka_is_ndve_key(uint64_t k) { return k == 4; }   // one this renderer never makes
static void vka_pso_save(int force) { (void)force; }
static unsigned g_pw_load_n;
static int g_pred_on, planned, g_prep_guard = 1, g_prep_floor = 1024;
static int low_mem, interrupted, floor_stop, reuse;
static _Atomic int g_prep_low;
static uint64_t mem_avail_mb(void) { return low_mem ? 512 : 4096; }
static int prep_low_memory(uint64_t mb) { return g_prep_low = mb < (unsigned)g_prep_floor || (floor_stop && built); }
static int unf_has(uint64_t key) { return interrupted && key == 3; }
static uint64_t active_key;
static void spec_begin(uint64_t key) { assert(!active_key); active_key = key; }
static void spec_end(uint64_t key) { assert(active_key == key); active_key = 0; }
static int pred_plan_once(void) { planned++; return 0; }
static int use_private, mergefail, finished;
static int vka_prepare_compute_pipeline(vka_shader *cs, const vka_layout *lay) {
    (void)lay; assert(g_gate.busy == 1 && atomic_load(&g_pred_busy) == 1);   // through the gate, as hold work
    built++;
    if (cs->key == (uint64_t)stop_key) prep_end("the player skipped the rest");   // a Skip while it compiles: this one finishes, no other starts
    return cs->key == (uint64_t)fail_key ? -1 : 1;
}
"""
        fixture += section(shc, 'static int compute_cursor_save(', '\n__attribute__')
        fixture += section(shc, "// For the boot hold's compute pass", '\n// ---------- Programs')
        fixture += section(pso, '// After the first submission decided', '\nstatic void *pw_main(')
        fixture += r"""
static void hc_start(void) { g_hc_private = use_private; }
static int hc_present(uint64_t key) { return reuse && key == 3; }
static int hc_build(unsigned i) {
    assert(use_private && active_key == g_hc_keys[i]);
    return vka_prepare_compute_pipeline(vka_shader_by_key(active_key), NULL);
}
typedef struct { void *stamp; } hc_device;
typedef struct { int fd; } vka_cache_snapshot;
static hc_device g_hc;
static double hc_unmapped(void) { return 0; }
static int hc_export(hc_device *h, vka_cache_snapshot *s) { assert(use_private && !finished); return 1; }
static void hc_destroy(hc_device *h) { assert(!finished++ && atomic_load(&g_pred_busy)); }
static int transferred;
static int hc_merge(vka_cache_snapshot *s, unsigned made) { assert(finished && made); transferred = made; return !mergefail; }
static void vka_cache_snapshot_close(vka_cache_snapshot *s) {}
"""
        fixture += section(pso, 'static int hc_finish(unsigned made) {', '#include "vka_prediction.inc"')
        fixture += r"""
static const char *rec;
static void record(const char *s) { FILE *f = fopen(rec, "w"); fputs(s, f); fclose(f); }
static int has(const char *want) { char b[128] = {0}; FILE *f = fopen(rec, "r"); if (!f) return !want; size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0; return want && !strcmp(b, want); }
int main(int argc, char **argv) {
    assert(argc == 3); rec = argv[2];
    const char *mode = argv[1];
    uint64_t *k = NULL; unsigned resume, skipped;
    if (!strcmp(mode, "list")) {
        assert(!vka_compute_pass_list(&k, &resume, &skipped));                            // no record asked for: nothing
        setenv("DM_VK_IMPORT_PROGRESS", rec, 1);
        assert(vka_compute_pass_list(&k, &resume, &skipped) == 4 && k[0] == 1 && k[1] == 3 && k[2] == 4 && k[3] == 6); free(k);   // none yet: the library's compute entries in order
        record("1 1234567890abcdef 4 4 1\n");  assert(!vka_compute_pass_list(&k, &resume, &skipped));          // complete for this driver and cache
        accepted_now = 0; assert(vka_compute_pass_list(&k, &resume, &skipped) == 4); free(k); accepted_now = 1;   // a cache not read as saved (a driver change): again
        record("1 1234567890abcdef 3 4 1\n");  assert(vka_compute_pass_list(&k, &resume, &skipped) == 1 && resume == 3 && skipped == 1 && k[0] == 6); free(k);   // the import stopped part way
        record("1 0000000000000001 4 4 1\n");  assert(vka_compute_pass_list(&k, &resume, &skipped) == 4); free(k);   // another driver or library
        record("1 1234567890abcdef 5 5 1\n");  assert(vka_compute_pass_list(&k, &resume, &skipped) == 4); free(k);   // another entry count
        return 0;
    }
    setenv("DM_VK_IMPORT_PROGRESS", rec, 1); unlink(rec);
    low_mem = !strcmp(mode, "lowmem"); interrupted = !strcmp(mode, "interrupted");
    mergefail = !strcmp(mode, "mergefail");
    checkpoint_ok = strcmp(mode, "savefail") != 0; stop_save = !strcmp(mode, "stop_save");
    floor_stop = !strcmp(mode, "floor"); reuse = !strcmp(mode, "reuse");
    int resumed = !strcmp(mode, "resume");
    if (resumed) record("1 1234567890abcdef 3 4 1\n");
    use_private = !checkpoint_ok || stop_save || mergefail || floor_stop || reuse || resumed || !strcmp(mode, "filtered") || !strcmp(mode, "stop");
    if (!strcmp(mode, "fail")) fail_key = 6;
    if (!strcmp(mode, "stop")) stop_key = 3;
    prep_arm(); g_prep_decided = 1;
    g_pw_load_n = 1; g_pw_target = strcmp(mode, "filtered") != 0;   // RAM saver can defer every recipe
    g_pred_on = 1; hold_plan();   // the hold's start: its whole count before anything is built
    unsigned remaining = resumed ? 1 : 4;
    assert(atomic_load(&g_hold_planned) && atomic_load(&g_hc_total) == remaining && planned == 1 && !built);
    hold_compute();
    printf("%s: %d built, %u of %u checked\n", mode, built, atomic_load(&g_hc_checked), atomic_load(&g_hc_total));
    assert(atomic_load(&g_hc_total) == remaining && g_gate.busy == 0 && !atomic_load(&g_pred_busy));
    if (!strcmp(mode, "all") || !strcmp(mode, "filtered")) assert(built == 3 && has("1 1234567890abcdef 4 4 1\n") && atomic_load(&g_prep));   // NDVE skipped, the rest made
    else if (low_mem) assert(!built && !has("1 1234567890abcdef 4 4 1\n"));
    else if (interrupted) assert(built == 2 && has("1 1234567890abcdef 1 4 0\n"));   // success beyond the hole does not count
    else if (mergefail || !checkpoint_ok) assert(transferred == 3 && has(NULL));
    else if (stop_save) assert(transferred == 3 && has("1 1234567890abcdef 3 4 1\n") && !atomic_load(&g_prep));
    else if (resumed || reuse) assert(built == (resumed ? 1 : 2) && transferred == built && has("1 1234567890abcdef 4 4 1\n"));
    else if (fail_key) assert(built == 3 && has("1 1234567890abcdef 3 4 1\n"));
    else {
        unsigned prefix = floor_stop ? 1 : 2;
        assert(transferred == prefix && atomic_load(&g_hc_checked) == prefix);
        assert(floor_stop ? has("1 1234567890abcdef 1 4 0\n") : has("1 1234567890abcdef 2 4 0\n") && !atomic_load(&g_prep));
        assert(vka_compute_pass_list(&k, &resume, &skipped) == 4 - prefix && resume == prefix && !skipped && k[0] == (floor_stop ? 3 : 4));
        free(k);
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'compute'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', '-I', VK, '-x', 'c', '-', '-pthread', '-o', exe],
                           input=fixture, text=True, check=True)
            for mode in ('list', 'all', 'filtered', 'fail', 'mergefail', 'savefail', 'stop_save', 'stop', 'floor', 'resume', 'reuse', 'lowmem', 'interrupted'):
                subprocess.run([exe, mode, Path(td) / (mode + '.progress')], check=True)

if __name__ == '__main__':
    unittest.main()
