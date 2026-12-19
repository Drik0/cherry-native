"""Capture the driver-visible compute set list before and after the first guest submission."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

DM = Path(__file__).resolve().parents[2]
VK = DM / 'gfx/vk_android'


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]


class ComputeLayout(unittest.TestCase):
    def test_parallel_import_drains_before_checkpoint(self):
        code = (VK / 'vka_shader.c').read_text()
        source = r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include "vka_psogate.h"
#include "../nvn/dmsh_abi_vk.h"
#define VLOGQ(...)
#define VKA_NSTAGE 6
typedef struct { uint64_t key; } vka_shader;
typedef int vka_layout;
static dmsh_vk_header header = {.entry_count = 107};
static dmsh_vk_entry entries[107];
static struct { dmsh_vk_header *h; dmsh_vk_entry *ent; } g_lib = {&header, entries};
static int g_lib_empty;
static vka_shader shaders[107];
static pthread_t caller;
static int samples, stop, fail, saved, write_error;
static _Atomic int active, seen[107], started;
static void vka_fp_host(const char *who) {}
static int vka_init(void) { return 1; }
static int lib_ready(void) { return 1; }
static void vka_compute_report_log(void) {}
static uint64_t vka_compute_cache_id(int *ok) { *ok = 1; return 42; }
static int vka_pso_prep_slots(int n) { return n; }
static int limit(void *unused) {
    assert(pthread_equal(caller, pthread_self()) && active == 0);
    samples++;
    if (stop && samples == 2) return 0;
    return samples == 3 ? 1 : 7;
}
static int vka_pso_prep_heavy(uint64_t k) { return k == 20; }
static int vka_pso_prep_skip(uint64_t k) { return k == 22; }
static int group;
static void vka_pso_prep_begin(const uint64_t *keys, int n) { group = n; }
static void vka_pso_prep_end(const uint64_t *keys, int n) {
    assert(active == 0);
    for (int i = 0; i < n; i++) assert(seen[keys[i]]);
}
static int vka_compiler_thread(pthread_t *th, void *(*fn)(void *), void *arg) {
    return pthread_create(th, NULL, fn, arg);
}
static vka_shader *vka_shader_make(void *lib, uint64_t k) {
    assert(!active);
    shaders[k].key = k;
    return &shaders[k];
}
static int vka_layout_of(vka_shader **sh, int cs, int *out) { *out = sh[5]->key; return 1; }
static int vka_prepare_compute_pipeline(vka_shader *s, int *layout) {
    int k = s->key;
    assert(k == *layout && k != 22 && !atomic_exchange(&seen[k], 1));
    atomic_fetch_add(&active, 1);
    if (k <= 7) {
        atomic_fetch_add(&started, 1);
        while (started < 7) {}
    }
    if (k == 8 || k == 12 || k == 20) assert(active == 1 && group == 1);
    atomic_fetch_sub(&active, 1);
    return fail == k ? -1 : 1;
}
static int vka_pso_checkpoint(void) {
    assert(!active);
    saved = 0;
    for (int k = 1; k <= 106 && (seen[k] || k == 22); k++) saved++;
    return !write_error;
}
static int vka_cache_replace(const char *path, const char *data, size_t n) {
    unsigned done;
    assert(sscanf(data, "1 %*x %u", &done) == 1 && done <= saved);
    FILE *f = fopen(path, "w");
    assert(f && fwrite(data, 1, n, f) == n);
    return fclose(f) == 0;
}
'''
        source += code[code.index('// Keep shader and layout creation'):code.index("// For the boot hold's compute pass")]
        source += r'''
int main(int argc, char **argv) {
    caller = pthread_self();
    setenv("DM_VK_IMPORT_PROGRESS", argv[1], 1);
    for (int k = 1; k <= 106; k++) {
        entries[k].key = k;
        entries[k].stage = DMSH_VK_STAGE_CS;
    }
    entries[12].flags = DMSH_VK_F_HMMA;
    unsigned skipped = 0;
    stop = 1;
    assert(nxhost_vk_prepare_compute(limit, NULL) == 1 && saved == 7);
    stop = 0;
    fail = atoi(argv[2]);
    write_error = atoi(argv[3]);
    int rc = nxhost_vk_prepare_compute(limit, NULL);
    unsigned cursor = compute_cursor_read(argv[1], 42, 106, &skipped);
    if (write_error) assert(rc == -3 && cursor == 7 && saved == 100);
    else if (fail) assert(rc == -2 && cursor == 100);
    else assert(rc == 0 && cursor == 106 && skipped == 1);
}
'''
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp, 'import.c')
            path.write_text(source)
            exe = Path(temp, 'import')
            subprocess.run(['clang', '-std=gnu11', '-Werror', '-I', str(VK), '-o', str(exe),
                            str(path), '-pthread'], check=True)
            for error, save in [('0', '0'), ('104', '0'), ('0', '1')]:
                subprocess.run([exe, Path(temp, error + save), error, save], check=True, timeout=10)

    def test_import_and_guest_layouts_and_cursor(self):
        device = (VK / 'vka_dev.c').read_text()
        tex = (VK / 'vka_tex.c').read_text()
        pso = (VK / 'vka_pso.c').read_text()
        importer = function((VK / 'vka_shader.c').read_text(), 'int nxhost_vk_prepare_compute(')
        replay = function((VK / 'vka_exec.c').read_text(), 'void vka_rp_sub_begin(void)')
        self.assertLess(importer.index('vka_init()'), importer.index('vka_layout_of('))
        self.assertLess(replay.index('vka_init()'), replay.index('vka_tex_prepare('))
        init = function(device, 'static int init_once(void)')
        prepare = function(tex, 'void vka_tex_prepare(')
        # Extract the actual layout initialization calls from both paths. Moving one
        # back to guest replay yields a short layout in the headless invocation.
        def pool_calls(body):
            return '\n'.join(re.findall(r'^\s*((?:vka_)?bindless_init\(\);|vka_tex_pfb_flags\(\);)', body, re.M))
        layout = function(pso, 'static int layout_make(')
        driver_call = layout[layout.index('VkDescriptorSetLayout sets['):layout.index('\n    }', layout.index('VkDescriptorSetLayout sets['))]
        source = r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <vulkan/vulkan_core.h>
#include "vka_pwlist.h"
#include "vka_memu_abi.h"
#include "../nvn/dmsh_abi_vk.h"
static struct { VkDevice dev; VkPhysicalDeviceProperties props; } V;
static int bindless, feedback, subgroup = 64;
static VkDescriptorSetLayout pool, bitmap;
static void vka_bindless_init(void) { if (bindless) pool = (VkDescriptorSetLayout)2; }
static unsigned vka_tex_pfb_flags(void) { if (feedback) bitmap = (VkDescriptorSetLayout)3; return feedback; }
static VkDescriptorSetLayout vka_bindless_layout(void) { return pool; }
static VkDescriptorSetLayout vka_pfb_layout(void) { return bitmap; }
static uint32_t vka_shader_sg_pin(int stage) { assert(stage == DMSH_VK_STAGE_CS); return subgroup; }
static void pc_open(void) {}
static int g_pc_persisted = 1;
static pthread_mutex_t g_save_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_pc_lib = 123;
#define fnv vka_pw_fnv
IDENTITY
static int observed;
static VkResult capture(VkDevice dev, const VkPipelineLayoutCreateInfo *info,
                        const VkAllocationCallbacks *alloc, VkPipelineLayout *out) {
    observed = info->setLayoutCount;
    for (int i = 0; i < observed; i++) assert(info->pSetLayouts[i] == (VkDescriptorSetLayout)(uintptr_t)(i + 1));
    *out = (VkPipelineLayout)1;
    return VK_SUCCESS;
}
static struct { PFN_vkCreatePipelineLayout vkCreatePipelineLayout; } vk = {capture};
static void capture_layout(void) {
    struct { VkDescriptorSetLayout set0; VkPipelineLayout layout; } instance = {(VkDescriptorSetLayout)1}, *L = &instance;
    struct { uint32_t pc; } k = {0};
    VkResult r;
    VkDevice dev = V.dev;
    typeof(vk) *fn = &vk;
    struct { VkDescriptorSetLayout pool, bitmap; } *target = NULL;
    DRIVER_CALL
    assert(r == VK_SUCCESS && L->layout);
}
int main(int argc, char **argv) {
    assert(argc == 4);
    bindless = atoi(argv[1]); feedback = atoi(argv[2]); subgroup = atoi(argv[3]);
    DEVICE_INIT
    int accepted = 0;
    uint64_t legacy = fnv(V.props.pipelineCacheUUID, VK_UUID_SIZE, g_pc_lib);
    uint64_t offline = vka_compute_cache_id(&accepted);
    assert(accepted && offline != legacy);
    capture_layout();
    assert(observed == 1 + bindless + feedback);
    GUEST_PREPARE
    capture_layout();
    assert(observed == 1 + bindless + feedback && vka_compute_cache_id(&accepted) == offline);
    g_pc_persisted = 0;
    assert(vka_compute_cache_id(&accepted) == offline && !accepted);
    printf("%llu\n", (unsigned long long)offline);
}
'''
        source = source.replace('IDENTITY', function(pso, 'uint64_t vka_compute_cache_id(int *accepted)'))
        source = source.replace('DRIVER_CALL', driver_call)
        source = source.replace('DEVICE_INIT', pool_calls(init)).replace('GUEST_PREPARE', pool_calls(prepare))
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp, 'layout.c')
            path.write_text(source)
            exe = Path(temp, 'layout')
            subprocess.run(['clang', '-std=gnu11', '-Werror', '-I', str(DM / 'third_party/vulkan-headers/include'),
                            '-I', str(VK), '-o', str(exe), str(path), '-pthread'], check=True)
            identities = [subprocess.check_output([exe, *args]) for args in
                          [('0', '0', '64'), ('1', '0', '64'), ('1', '1', '64'), ('1', '1', '32')]]
            self.assertEqual(len(set(identities)), len(identities))


if __name__ == '__main__':
    unittest.main()
