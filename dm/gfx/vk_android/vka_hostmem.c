// The driver's host memory and the replay's live Vulkan objects, counted (vka_hostmem.h; docs/reference/memory.md "Heap blocks and driver maps that grow at each area
// change (Android)"). vka_dev.c makes the instance and the device with vka_hostmem_callbacks() (NULL unless DM_VK_HOSTMEM=1) and calls vka_hostmem_install() right after it
// loads the device's entry points, before any object is made and before the other wrappers (FPCR, the shader module hook), which then call through these.
// The maps thread (vka_mem.c) logs both lines with its memory maps line: vka_hostmem_log
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_hostmem.h"
#include <malloc.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <dlfcn.h>
#include <pthread.h>
#include "vka_modmap.h"

static vkhm_stats g_hm;
static vko_stats g_vo;
static int g_hm_on = -1;

static void *VKAPI_CALL hm_alloc(void *u, size_t size, size_t align, VkSystemAllocationScope sc) { (void)u; return vkhm_alloc(&g_hm, size, align, (int)sc); }
static void *VKAPI_CALL hm_realloc(void *u, void *p, size_t size, size_t align, VkSystemAllocationScope sc) { (void)u; return vkhm_realloc(&g_hm, p, size, align, (int)sc); }
static void VKAPI_CALL hm_free(void *u, void *p) { (void)u; vkhm_free(&g_hm, p); }
static const VkAllocationCallbacks g_cb = {.pfnAllocation = hm_alloc, .pfnReallocation = hm_realloc, .pfnFree = hm_free};

// The arena of DM_VK_HOSTMEM_ARENA (vka_hostmem.h): one reserved range, never protected again, so one map whatever it holds
static vkhm_arena g_ar;
static void ar_release(void *p, size_t n) { madvise(p, n, MADV_DONTNEED); }
static void ar_setup(void) {
    size_t mb = (size_t)VKA_ENV("DM_VK_HOSTMEM_ARENA_MB", 8192); if (mb < 256) mb = 256;
    void *b = mmap(NULL, mb << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (b == MAP_FAILED) { VRED("DM_VK_HOSTMEM_ARENA: reserving %zu MiB failed (errno %d): the driver's blocks go to malloc", mb, errno); return; }
    prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, (unsigned long)b, mb << 20, (unsigned long)"nxnative driver arena");
    g_ar.base = b; g_ar.cap = mb << 20; g_ar.release = ar_release; vkhm_g_arena = &g_ar;
    VLOG("DM_VK_HOSTMEM_ARENA: the driver's blocks of 64 KiB to 1 MiB come from one %zu MiB range (one memory map) instead of a map each", mb);
}
// The allocator for vkCreateInstance: DM_VK_HOSTMEM=1 (restart only, read once), else NULL (the driver's own)
const VkAllocationCallbacks *vka_hostmem_callbacks(void) {
    if (g_hm_on < 0) { g_hm_on = VKA_ENV("DM_VK_HOSTMEM", 0) != 0; if (g_hm_on) VLOG("DM_VK_HOSTMEM: the driver's host memory goes through the replay's allocator and is counted by scope and size"); }
    return g_hm_on ? &g_cb : NULL;
}
// The allocator for vkCreateDevice, which the device's objects (its pipelines among them) take theirs from: the counting one with DM_VK_HOSTMEM=1, and the arena with
// DM_VK_HOSTMEM_ARENA (default 1 on Qualcomm's driver, driver ID 8, where the map-limit crashes were measured; 0 elsewhere), else NULL
const VkAllocationCallbacks *vka_hostmem_device_callbacks(int driver_id) {
    static int arena = -1;
    if (arena < 0) { arena = VKA_ENV("DM_VK_HOSTMEM_ARENA", driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) != 0; if (arena) ar_setup(); }
    return vka_hostmem_callbacks() || vkhm_g_arena ? &g_cb : NULL;
}

// ---------- The objects: a wrapper per create and destroy entry point, counting what succeeded ----------
#define NEXT(f) static PFN_##f nx_##f;
NEXT(vkCreateImage) NEXT(vkDestroyImage) NEXT(vkCreateImageView) NEXT(vkDestroyImageView) NEXT(vkCreateBuffer) NEXT(vkDestroyBuffer) NEXT(vkCreateBufferView)
NEXT(vkDestroyBufferView) NEXT(vkCreateSampler) NEXT(vkDestroySampler) NEXT(vkCreateGraphicsPipelines) NEXT(vkCreateComputePipelines) NEXT(vkDestroyPipeline)
NEXT(vkCreateShaderModule) NEXT(vkDestroyShaderModule) NEXT(vkCreateDescriptorPool) NEXT(vkDestroyDescriptorPool) NEXT(vkAllocateCommandBuffers) NEXT(vkAllocateMemory)
NEXT(vkFreeMemory)
#undef NEXT
// One made object of kind k (a create entry point with a single output)
#define ONE(f, k, T, CI) \
    static VkResult VKAPI_CALL w_##f(VkDevice d, const CI *ci, const VkAllocationCallbacks *a, T *o) { VkResult r = nx_##f(d, ci, a, o); if (!r) vko_made(&g_vo, k, 1); return r; }
#define GONE(f, k, T) static void VKAPI_CALL w_##f(VkDevice d, T h, const VkAllocationCallbacks *a) { if (h) vko_gone(&g_vo, k); nx_##f(d, h, a); }
ONE(vkCreateImage, VKO_IMAGE, VkImage, VkImageCreateInfo)                 GONE(vkDestroyImage, VKO_IMAGE, VkImage)
ONE(vkCreateImageView, VKO_VIEW, VkImageView, VkImageViewCreateInfo)      GONE(vkDestroyImageView, VKO_VIEW, VkImageView)
ONE(vkCreateBuffer, VKO_BUFFER, VkBuffer, VkBufferCreateInfo)             GONE(vkDestroyBuffer, VKO_BUFFER, VkBuffer)
ONE(vkCreateBufferView, VKO_BVIEW, VkBufferView, VkBufferViewCreateInfo)  GONE(vkDestroyBufferView, VKO_BVIEW, VkBufferView)
ONE(vkCreateSampler, VKO_SAMPLER, VkSampler, VkSamplerCreateInfo)         GONE(vkDestroySampler, VKO_SAMPLER, VkSampler)
ONE(vkCreateShaderModule, VKO_SHADER, VkShaderModule, VkShaderModuleCreateInfo) GONE(vkDestroyShaderModule, VKO_SHADER, VkShaderModule)
ONE(vkCreateDescriptorPool, VKO_DPOOL, VkDescriptorPool, VkDescriptorPoolCreateInfo) GONE(vkDestroyDescriptorPool, VKO_DPOOL, VkDescriptorPool)
GONE(vkDestroyPipeline, VKO_PIPELINE, VkPipeline)
#undef ONE
#undef GONE

// ---------- Device memory by the code that asked for it (the return address of the vkAllocateMemory call), for the device memory line ----------
// The driver's own allocations (its shaders, command streams, scratch) never come here: the game's kgsl total (the runner's gpumem_mapped + gpumem_unmapped) less
// the GPU-only and host-visible bytes here is the driver's. Exported memory (the guest pools' alias) is kgsl's imported_mem, not its own pages
#define DMS_N 64
#define DMS_SIZE ((1ull << 48) - 1)
typedef struct { uintptr_t ra; int64_t n, bytes, peak; uint64_t made; uint32_t flags; } dms_site;   // flags: 1 host-visible, 2 exported
static dms_site g_dms[DMS_N];
static int g_dms_n;
static vka_modmap g_dmh;   // handle -> (site + 1) << 48 | size
static pthread_mutex_t g_dmu = PTHREAD_MUTEX_INITIALIZER;

static VkResult VKAPI_CALL w_vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *o) {
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    VkResult r = nx_vkAllocateMemory(d, ai, a, o);
    if (r) return r;
    vko_made(&g_vo, VKO_MEMORY, 1);
    uint32_t fl = ai->memoryTypeIndex < V.memp.memoryTypeCount && (V.memp.memoryTypes[ai->memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    for (const VkBaseInStructure *p = ai->pNext; p; p = p->pNext) if (p->sType == VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO) fl |= 2;
    pthread_mutex_lock(&g_dmu);
    int k = 0;
    while (k < g_dms_n && (g_dms[k].ra != ra || g_dms[k].flags != fl)) k++;
    if (k == g_dms_n && k < DMS_N) g_dms[g_dms_n++] = (dms_site){.ra = ra, .flags = fl};
    if (k < DMS_N) {   // ponytail: past 64 call sites the rest go uncounted (about 40 exist)
        dms_site *s = &g_dms[k];
        s->n++; s->made++; s->bytes += (int64_t)ai->allocationSize; if (s->bytes > s->peak) s->peak = s->bytes;
        vka_modmap_add(&g_dmh, (uint64_t)(uintptr_t)*o, (uint64_t)(k + 1) << 48 | (ai->allocationSize & DMS_SIZE));
    }
    pthread_mutex_unlock(&g_dmu);
    return r;
}
static void VKAPI_CALL w_vkFreeMemory(VkDevice d, VkDeviceMemory h, const VkAllocationCallbacks *a) {
    if (h) {
        vko_gone(&g_vo, VKO_MEMORY);
        pthread_mutex_lock(&g_dmu);
        uint64_t id = vka_modmap_get(&g_dmh, (uint64_t)(uintptr_t)h);
        if (id) { dms_site *s = &g_dms[(id >> 48) - 1]; s->n--; s->bytes -= (int64_t)(id & DMS_SIZE); vka_modmap_del(&g_dmh, (uint64_t)(uintptr_t)h); }
        pthread_mutex_unlock(&g_dmu);
    }
    nx_vkFreeMemory(d, h, a);
}
// "device memory by caller": totals by kind, then the 16 largest call sites by live bytes as library+offset (addr2line on the unstripped library, offset - 4)
static void dms_log(void) {
    dms_site s[DMS_N];
    pthread_mutex_lock(&g_dmu); int n = g_dms_n; memcpy(s, g_dms, sizeof s); pthread_mutex_unlock(&g_dmu);
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && s[j].bytes > s[j - 1].bytes; j--) { dms_site t = s[j]; s[j] = s[j - 1]; s[j - 1] = t; }
    int64_t tot[4] = {0};
    for (int i = 0; i < n; i++) tot[s[i].flags & 3] += s[i].bytes;
    char b[2600]; size_t o = 0;
    o += (size_t)snprintf(b, sizeof b, "device memory by caller: GPU-only %.1f MiB, host-visible %.1f MiB, exported %.1f MiB;", tot[0] / 1048576.0, tot[1] / 1048576.0,
                          (tot[2] + tot[3]) / 1048576.0);
    for (int i = 0; i < n && i < 16 && o < sizeof b; i++) {
        Dl_info di; const char *lib = "?"; uintptr_t off = s[i].ra;
        if (dladdr((void *)s[i].ra, &di) && di.dli_fbase) { lib = di.dli_fname ? (strrchr(di.dli_fname, '/') ? strrchr(di.dli_fname, '/') + 1 : di.dli_fname) : "?"; off -= (uintptr_t)di.dli_fbase; }
        o += (size_t)snprintf(b + o, sizeof b - o, " %s+%#lx%s %lld (%.1f MiB, peak %.1f, made %llu)", lib, (unsigned long)off,
                              s[i].flags & 2 ? " exported" : s[i].flags & 1 ? " host-visible" : "", (long long)s[i].n, s[i].bytes / 1048576.0, s[i].peak / 1048576.0,
                              (unsigned long long)s[i].made);
    }
    VLOGQ(mem, "%s", b);
}
static void pipes_made(uint32_t n, const VkPipeline *p) { int64_t k = 0; for (uint32_t i = 0; i < n; i++) k += p[i] != VK_NULL_HANDLE; vko_made(&g_vo, VKO_PIPELINE, k); }
static VkResult VKAPI_CALL w_vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r = nx_vkCreateGraphicsPipelines(d, c, n, ci, a, p); if (r >= 0) pipes_made(n, p); return r; }   // (a failed one is VK_NULL_HANDLE; PIPELINE_COMPILE_REQUIRED is > 0)
static VkResult VKAPI_CALL w_vkCreateComputePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r = nx_vkCreateComputePipelines(d, c, n, ci, a, p); if (r >= 0) pipes_made(n, p); return r; }
static VkResult VKAPI_CALL w_vkAllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *o) {
    VkResult r = nx_vkAllocateCommandBuffers(d, ai, o); if (!r) vko_made(&g_vo, VKO_CMDBUF, ai->commandBufferCount); return r; }
void vka_hostmem_cmdbuf_gone(int64_t n) { if (nx_vkAllocateCommandBuffers) vko_gone_n(&g_vo, VKO_CMDBUF, n); }

void vka_hostmem_install(void) {   // vka_dev.c, once, right after the device's entry points are loaded
    if (!VKA_ENV("DM_VK_OBJCOUNT", 1)) return;
#define W(f) if (vk.f) { nx_##f = vk.f; vk.f = w_##f; }
    W(vkCreateImage) W(vkDestroyImage) W(vkCreateImageView) W(vkDestroyImageView) W(vkCreateBuffer) W(vkDestroyBuffer) W(vkCreateBufferView) W(vkDestroyBufferView)
    W(vkCreateSampler) W(vkDestroySampler) W(vkCreateGraphicsPipelines) W(vkCreateComputePipelines) W(vkDestroyPipeline) W(vkCreateShaderModule) W(vkDestroyShaderModule)
    W(vkCreateDescriptorPool) W(vkDestroyDescriptorPool) W(vkAllocateCommandBuffers) W(vkAllocateMemory) W(vkFreeMemory)
#undef W
}

// The lines: the objects (when counted), the driver's host memory (DM_VK_HOSTMEM=1), and malloc's own total for the whole process (host, driver, its compiler)
void vka_hostmem_log(void) {
    char b[1600];
    if (nx_vkCreateImage) { vko_line(&g_vo, b, sizeof b); VLOGQ(mem, "%s", b); dms_log(); }
    if (g_hm_on > 0) { vkhm_line(&g_hm, b, sizeof b); VLOG("%s", b); }
    if (g_ar.base) VLOG("driver arena: %lld blocks live, %.1f of %zu MiB carved, %lld carved and %lld reused so far, %lld refused (range full: malloc)",
                        (long long)atomic_load(&g_ar.live), g_ar.top / 1048576.0, g_ar.cap >> 20, (long long)atomic_load(&g_ar.carved),
                        (long long)atomic_load(&g_ar.reused), (long long)atomic_load(&g_ar.full));
    struct mallinfo mi = mallinfo();
    VLOGQ(mem, "malloc in use: %.1f MiB in all of the process (host, driver, the driver's compiler; mallinfo), %.1f MiB mapped by the allocator",
         mi.uordblks / 1048576.0, mi.hblkhd / 1048576.0);
}
#endif
