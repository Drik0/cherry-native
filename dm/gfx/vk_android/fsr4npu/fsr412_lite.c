// AMD FSR 4.1.2 Lite INT8 Pipeline (GPU DP4a + Hexagon HTP NPU)
//
// C99 command recording for Adreno (see android/NOTICE.md),
// using AMD's genuine FidelityFX SDK v2.4.0 FSR 4.1.2 Lite SPIR-V shaders (0000..0010, 0013)
// and genuine 27,392-byte weights.bin.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "fsr412_lite.h"
#include "fsr4_slot.h"
#include "fsr4_qnn.h"
#include "fsr_gpu_timer.h"

#include <android/log.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define L4_TAG "FSR412Lite"
#define L4_LOGI(...) __android_log_print(ANDROID_LOG_INFO, L4_TAG, __VA_ARGS__)
#define L4_LOGW(...) __android_log_print(ANDROID_LOG_WARN, L4_TAG, __VA_ARGS__)
#define L4_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, L4_TAG, __VA_ARGS__)

enum {
    L4_PASSES        = 11u,
    L4_SLOTS         = 2u * F4_PAIRS,
    L4_WEIGHTS_BYTES = 27392u,
    L4_VIEW_CACHE    = 64u,
    L4_IMG_HISTORY   = 0,
    L4_IMG_REPROJ    = 1,
    L4_IMG_RECURRENT = 2,
    L4_IMG_COUNTER   = 3,
    L4_IMG_MIP       = 4,
    L4_IMG_EXPOSURE  = 5,
    L4_IMG_OUT       = 6,
    L4_IMG_COUNT     = 7,
};

typedef struct {
    float inv_size[2];
    float scale[2];
    float inv_scale[2];
    float jitter[2];
    float mv_scale[2];
    float tex_size[2];
    float max_render_size[2];
    float motion_vector_jitter_cancellation[2];
    uint32_t width;
    uint32_t height;
    uint32_t reset;
    uint32_t width_lr;
    uint32_t height_lr;
    float pre_exposure;
    float previous_pre_exposure;
    uint32_t rcas_enabled;
    float rcas_sharpness;
    float padding;
} L4OptConsts;

typedef struct {
    uint32_t mips;
    uint32_t groups;
    uint32_t offset[2];
    float inverse_size[2];
    float pre_exposure;
    float pad;
} L4SpdConsts;

_Static_assert(sizeof(L4OptConsts) == 104, "L4OptConsts size");
_Static_assert(sizeof(L4SpdConsts) == 32, "L4SpdConsts size");

typedef struct {
    uint32_t binding;
    uint32_t type;
} L4Bind;

typedef struct {
    const char *spv_file;
    const char *entry;
    uint32_t ubo_binding;
    uint32_t ubo_size;
    uint32_t binding_count;
    L4Bind bindings[12];
} L4PassDesc;

// Exact AMD FidelityFX SDK v2.4.0 FSR 4.1.2 Lite 1080p tensor sizes (9 x uvec4 = 144 B)
static const L4PassDesc kL4Passes[L4_PASSES] = {
    // 0: Aux SPD exposure
    { "0010.spv", "main", 256u, 32u, 6u,
      {{320u,0u},{0u,2u},{128u,3u},{129u,3u},{130u,3u},{256u,6u}} },
    // 1: Prepass
    { "0000.spv", "fsr4_model_v07_fp8_no_scale_prepass", 257u, 104u, 11u,
      {{320u,0u},{0u,2u},{1u,2u},{2u,2u},{3u,2u},{4u,2u},{17u,2u},{21u,7u},{131u,3u},{141u,7u},{257u,6u}} },
    // 2: pass0_post (halo zero pad)
    { "0001.spv", "fsr4_model_v07_fp8_no_scale_pass0_post", 256u, 144u, 3u,
      {{320u,0u},{141u,7u},{256u,6u}} },
    // 3: pass1
    { "0002.spv", "fsr4_model_v07_fp8_no_scale_pass1", 257u, 0u, 3u,
      {{320u,0u},{21u,7u},{141u,7u}} },
    // 4: pass1_post A
    { "0003.spv", "fsr4_model_v07_fp8_no_scale_pass1_post", 256u, 144u, 3u,
      {{320u,0u},{141u,7u},{256u,6u}} },
    // 5: pass1_post B
    { "0004.spv", "fsr4_model_v07_fp8_no_scale_pass1_post", 256u, 144u, 3u,
      {{320u,0u},{141u,7u},{256u,6u}} },
    // 6: pass2
    { "0005.spv", "fsr4_model_v07_fp8_no_scale_pass2", 256u, 144u, 4u,
      {{320u,0u},{21u,7u},{141u,7u},{256u,6u}} },
    // 7: pass2_post
    { "0006.spv", "fsr4_model_v07_fp8_no_scale_pass2_post", 256u, 144u, 3u,
      {{320u,0u},{141u,7u},{256u,6u}} },
    // 8: pass3
    { "0007.spv", "fsr4_model_v07_fp8_no_scale_pass3", 256u, 144u, 4u,
      {{320u,0u},{21u,7u},{141u,7u},{256u,6u}} },
    // 9: pass3_post
    { "0008.spv", "fsr4_model_v07_fp8_no_scale_pass3_post", 256u, 144u, 3u,
      {{320u,0u},{141u,7u},{256u,6u}} },
    // 10: K1 Postpass
    { "0009.spv", "fsr4_model_v07_fp8_no_scale_postpass", 257u, 104u, 9u,
      {{320u,0u},{3u,2u},{9u,2u},{17u,2u},{129u,3u},{130u,3u},{134u,3u},{141u,7u},{257u,6u}} },
};

typedef struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint8_t *mapped;
    VkDeviceSize size;
} L4Buf;

typedef struct {
    VkImage img;
    VkDeviceMemory mem;
    VkImageView view;
    VkFormat fmt;
    uint32_t w, h;
} L4Img;

typedef struct {
    VkImage img;
    VkFormat fmt;
    VkImageAspectFlags aspect;
    VkImageView view;
} L4ViewEnt;

struct WlFsr412Lite {
    WlVkDispatch vk;
    F4Layout layout;
    int small, async;
    char dir[512];
    char power_mode[32];
    char fail_reason[64];
    int gpu_ready;
    int sg32;
    int initialized;
    int need_reset;
    int spd_was_run;
    int direct_out_logged;
    int skip_spd_logged;
    uint32_t mip_w, mip_h;

    VkDeviceSize ubo_stride;
    VkSampler sampler;
    VkDescriptorSetLayout dsl[L4_PASSES];
    VkPipelineLayout pl[L4_PASSES];
    VkPipeline pipe[L4_PASSES];
    VkPipeline pipe_k2;

    L4Img imgs[L4_IMG_COUNT];
    L4Buf scratch;
    L4Buf weights;
    L4Buf staging;
    L4Buf ubo;

    VkDescriptorPool dpool;
    VkDescriptorSet sets[L4_SLOTS][L4_PASSES];
    F4Pairs pairs;

    float prev_exposure;
    float prev_jx, prev_jy;
    int have_prev_j;
    uint64_t dispatches;
    WlGpuTimer timer;

    // Optional Hexagon HTP NPU offload for passes 3..9 (initialized lazily when NPU mode selected)
    volatile int npu_init_state; // 0=not started, 1=compiling, 2=ready, -1=failed
    int npu_init_started;
    pthread_t npu_init_thr;
    wl_fsr4_qnn *npu_qnn;
    int npu_vk_bound;
    int npu_ahb_staging;
    int foreign[2];
    VkEvent released[2];
    char npu_fail_reason[64];

    // Zero-copy AHB-backed scratch[0..1] for Hexagon HTP (ZERO pack/unpack shaders!)
    VkDeviceMemory npu_ahb_mem;
    uint8_t *npu_ahb_mapped;
    VkBuffer npu_scratch_buf[2];
    int npu_scratch_inited;
    L4Buf npu_retire_buf;
    L4Img npu_color_copy[2];
    L4OptConsts npu_prev_c[2];
    int npu_slot_meta_valid[2];
    uint32_t npu_slot_rw[2], npu_slot_rh[2];

    uint32_t diag_frames;
    int64_t diag_t0_ns;
    uint64_t diag_cpu_wait_us;
    uint64_t diag_htp_us;
    uint64_t diag_gpu_us;
    uint64_t total_wait_us;
    _Atomic uint64_t copy_us;
    uint32_t skipped, missed, submitted, consumed;
    int last_overlap, last_direct;
    pthread_mutex_t npu_mu;
    pthread_cond_t npu_cv;
    pthread_cond_t npu_done_cv;
    pthread_t npu_thr;
    int npu_thr_started;
    _Atomic int npu_stop;
    int npu_q_slot[4];
    uint32_t npu_q_seq[4];
    uint32_t npu_q_head;
    uint32_t npu_q_tail;
    int npu_slot_submitted[2];
    int npu_late;  // dispatch thread only
    F4Slot results[2];
    uint32_t npu_frame_idx;
    uint32_t last_htp_us;

    L4ViewEnt vcache[L4_VIEW_CACHE];
    int vcache_n;
};

static uint64_t l4_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + t.tv_nsec / 1000;
}

static uint32_t l4_find_mem(const WlVkDispatch *vk, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vk->GetPhysicalDeviceMemoryProperties(vk->phys_dev, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    }
    if (want == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if (bits & (1u << i)) return i;
    }
    return UINT32_MAX;
}

static int l4_make_buf(const WlVkDispatch *vk, L4Buf *b, VkDeviceSize sz,
                       VkBufferUsageFlags usage, int host) {
    memset(b, 0, sizeof *b);
    b->size = sz;
    VkBufferCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sz, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (vk->CreateBuffer(vk->device, &ci, NULL, &b->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    vk->GetBufferMemoryRequirements(vk->device, b->buf, &mr);
    VkMemoryPropertyFlags want = host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
                                      : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t mt = l4_find_mem(vk, mr.memoryTypeBits, want);
    if (mt == UINT32_MAX) return 0;
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size, .memoryTypeIndex = mt,
    };
    if (vk->AllocateMemory(vk->device, &ai, NULL, &b->mem) != VK_SUCCESS) return 0;
    if (vk->BindBufferMemory(vk->device, b->buf, b->mem, 0) != VK_SUCCESS) return 0;
    if (host) {
        void *p = NULL;
        if (vk->MapMemory(vk->device, b->mem, 0, sz, 0, &p) != VK_SUCCESS || !p) return 0;
        b->mapped = (uint8_t *)p;
    }
    return 1;
}

static void l4_free_buf(const WlVkDispatch *vk, L4Buf *b) {
    if (b->mapped && b->mem) vk->UnmapMemory(vk->device, b->mem);
    if (b->buf) vk->DestroyBuffer(vk->device, b->buf, NULL);
    if (b->mem) vk->FreeMemory(vk->device, b->mem, NULL);
    memset(b, 0, sizeof *b);
}

static int l4_make_img(const WlVkDispatch *vk, L4Img *im, uint32_t w, uint32_t h,
                       VkFormat fmt, VkImageUsageFlags usage) {
    memset(im, 0, sizeof *im);
    im->w = w; im->h = h; im->fmt = fmt;
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = fmt, .extent = {w, h, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vk->CreateImage(vk->device, &ci, NULL, &im->img) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    vk->GetImageMemoryRequirements(vk->device, im->img, &mr);
    uint32_t mt = l4_find_mem(vk, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) return 0;
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size, .memoryTypeIndex = mt,
    };
    if (vk->AllocateMemory(vk->device, &ai, NULL, &im->mem) != VK_SUCCESS) return 0;
    if (vk->BindImageMemory(vk->device, im->img, im->mem, 0) != VK_SUCCESS) return 0;
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = im->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    if (vk->CreateImageView(vk->device, &vci, NULL, &im->view) != VK_SUCCESS) return 0;
    return 1;
}

static void l4_free_img(const WlVkDispatch *vk, L4Img *im) {
    if (im->view) vk->DestroyImageView(vk->device, im->view, NULL);
    if (im->img) vk->DestroyImage(vk->device, im->img, NULL);
    if (im->mem) vk->FreeMemory(vk->device, im->mem, NULL);
    memset(im, 0, sizeof *im);
}

static void l4_img_bar_asp(const WlVkDispatch *vk, VkCommandBuffer cb, VkImage img,
                           VkImageAspectFlags asp, VkImageLayout oldL, VkImageLayout newL,
                           VkPipelineStageFlags srcS, VkPipelineStageFlags dstS,
                           VkAccessFlags srcA, VkAccessFlags dstA) {
    VkImageMemoryBarrier b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = srcA, .dstAccessMask = dstA,
        .oldLayout = oldL, .newLayout = newL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img,
        .subresourceRange = { asp, 0, 1, 0, 1 },
    };
    vk->CmdPipelineBarrier(cb, srcS, dstS, 0, 0, NULL, 0, NULL, 1, &b);
}

static void l4_mem_bar(const WlVkDispatch *vk, VkCommandBuffer cb,
                       VkPipelineStageFlags srcS, VkPipelineStageFlags dstS,
                       VkAccessFlags srcA, VkAccessFlags dstA) {
    VkMemoryBarrier mb = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = srcA, .dstAccessMask = dstA,
    };
    vk->CmdPipelineBarrier(cb, srcS, dstS, 0, 1, &mb, 0, NULL, 0, NULL);
}

static VkImageAspectFlags l4_depth_aspect(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_D16_UNORM_S8_UINT:
        case VK_FORMAT_D24_UNORM_S8_UINT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT:
            return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        case VK_FORMAT_D16_UNORM:
        case VK_FORMAT_X8_D24_UNORM_PACK32:
        case VK_FORMAT_D32_SFLOAT:
            return VK_IMAGE_ASPECT_DEPTH_BIT;
        default:
            return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

static VkImageView l4_get_view(WlFsr412Lite *c, VkImage img, VkFormat fmt, VkImageAspectFlags asp) {
    for (int i = 0; i < c->vcache_n; i++) {
        if (c->vcache[i].img == img && c->vcache[i].fmt == fmt && c->vcache[i].aspect == asp)
            return c->vcache[i].view;
    }
    VkImageViewCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
        .subresourceRange = { asp, 0, 1, 0, 1 },
    };
    VkImageView v = VK_NULL_HANDLE;
    if (c->vk.CreateImageView(c->vk.device, &ci, NULL, &v) != VK_SUCCESS) return VK_NULL_HANDLE;
    if (c->vcache_n < L4_VIEW_CACHE) {
        c->vcache[c->vcache_n++] = (L4ViewEnt){ img, fmt, asp, v };
    }
    return v;
}

static uint8_t *l4_read_file(const char *path, size_t *out_sz) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0 || sz > 16L * 1024L * 1024L) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); return NULL;
    }
    fclose(f);
    *out_sz = (size_t)sz;
    return buf;
}

static VkPipeline l4_load_pipe(const WlVkDispatch *vk, const char *dir, int small, const char *file,
                               const char *entry, VkPipelineLayout layout, int sg32) {
    char path[640];
    snprintf(path, sizeof path, "%s/fsr412_lite/%s%s", dir, small ? "720_" : "", file);
    size_t sz = 0;
    uint8_t *code = l4_read_file(path, &sz);
    if (!code || (sz & 3u) != 0) {
        free(code);
        L4_LOGE("Missing FSR 4.1.2 Lite shader: %s", path);
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo sc = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sz, .pCode = (const uint32_t *)code,
    };
    VkShaderModule sm = VK_NULL_HANDLE;
    VkResult r = vk->CreateShaderModule(vk->device, &sc, NULL, &sm);
    free(code);
    if (r != VK_SUCCESS || !sm) {
        L4_LOGE("CreateShaderModule(%s) failed (%d)", file, r);
        return VK_NULL_HANDLE;
    }
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
        .requiredSubgroupSize = 32u,
    };
    VkComputePipelineCreateInfo pc = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = sg32 ? &rs : NULL,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = sm, .pName = entry,
        },
        .layout = layout,
    };
    VkPipeline p = VK_NULL_HANDLE;
    r = vk->CreateComputePipelines(vk->device, VK_NULL_HANDLE, 1, &pc, NULL, &p);
    vk->DestroyShaderModule(vk->device, sm, NULL);
    if (r != VK_SUCCESS) {
        L4_LOGE("CreateComputePipelines(%s:%s) failed (%d)", file, entry, r);
        return VK_NULL_HANDLE;
    }
    return p;
}

// ---- Optional Hexagon HTP NPU offload worker for FSR 4.1.2 Lite (Zero-Copy AHB Scratch) ----
static void *l4_npu_init_worker(void *arg) {
    WlFsr412Lite *c = (WlFsr412Lite *)arg;
    const uint64_t in_offs[2]  = {
        0u,
        (uint64_t)c->layout.stride
    };
    const uint64_t out_offs[2] = {
        (uint64_t)c->layout.output,
        (uint64_t)c->layout.stride + (uint64_t)c->layout.output
    };
    // Prefer pure native SFIXED_POINT_8 graph (0 Convert ops, saves ~33 MB/frame NPU DRAM traffic);
    // automatically fall back to U8-core zero-copy graph if HTP rejects any S8 op.
    const char *used_graph = "S8 (0 Convert ops)";
    wl_fsr4_qnn *q = wl_fsr4_qnn_init_wpack_layout(
        c->dir, c->small ? "fsr412_lite/720_fsr412_lite_zc_s8.wpack" : "fsr412_lite/fsr412_lite_zc_s8.wpack",
        c->small ? "720_fsr412_lite_zc_s8_cache.bin" : "fsr412_lite_zc_s8_cache.bin", "fsr412_lite_zc_s8",
        c->power_mode, (2u * c->layout.stride), in_offs, out_offs);
    if (!q) {
        L4_LOGW("FSR 4.1.2 Lite native S8 NPU graph failed (%s); falling back to ZC U8 graph", wl_fsr4_qnn_last_error());
        used_graph = "U8 fallback";
        q = wl_fsr4_qnn_init_wpack_layout(
            c->dir, c->small ? "fsr412_lite/720_fsr412_lite_zc_i8.wpack" : "fsr412_lite/fsr412_lite_zc_i8.wpack",
            c->small ? "720_fsr412_lite_zc_i8_cache.bin" : "fsr412_lite_zc_i8_cache.bin", "fsr412_lite_zc_i8",
            c->power_mode, (2u * c->layout.stride), in_offs, out_offs);
    }
    if (!q) {
        snprintf(c->npu_fail_reason, sizeof c->npu_fail_reason, "%s", wl_fsr4_qnn_last_error());
        L4_LOGW("FSR 4.1.2 Lite ZC NPU init failed (%s) — GPU DP4a path remains active", c->npu_fail_reason);
        __atomic_store_n(&c->npu_init_state, -1, __ATOMIC_RELEASE);
        return NULL;
    }
    c->npu_qnn = q;
    __atomic_store_n(&c->npu_init_state, 2, __ATOMIC_RELEASE);
    L4_LOGI("FSR 4.1.2 Lite INT8 Zero-Copy Hexagon HTP NPU graph READY [%s] (0 pack/unpack shaders)!", used_graph);
    return NULL;
}

static const char *l4_htp_gear_mode(int gear, const char *base_mode) {
    if (gear <= 0) return "async_eco";
    if (gear == 1) return "async_mid";
    return (base_mode && *base_mode) ? base_mode : "balanced";
}

static void wl_fsr4_pin_worker_non_prime(const char *worker_name) {
    long ncpus_l = sysconf(_SC_NPROCESSORS_CONF);
    int ncpus = (ncpus_l > 0 && ncpus_l <= 32) ? (int)ncpus_l : 8;
    if (ncpus < 4) return;

    long freqs[32];
    long max_freq = 0;
    int freq_count = 0;
    for (int i = 0; i < ncpus; i++) {
        freqs[i] = 0;
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
        FILE *f = fopen(path, "r");
        if (f) {
            long khz = 0;
            if (fscanf(f, "%ld", &khz) == 1 && khz > 0) {
                freqs[i] = khz;
                if (khz > max_freq) max_freq = khz;
                freq_count++;
            }
            fclose(f);
        }
    }

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    int pinned = 0;
    uint32_t mask = 0u;
    if (freq_count >= 4 && max_freq > 0) {
        for (int i = 0; i < ncpus; i++) {
            if (freqs[i] > 0 && freqs[i] < max_freq) {
                CPU_SET(i, &cpuset);
                mask |= (1u << i);
                pinned++;
            }
        }
    }
    // Fallback if cpufreq sysfs is unreadable on non-root / strict SELinux: exclude top 2 Prime CPUs on 8-core SoCs
    if (pinned < 2 && ncpus >= 8) {
        CPU_ZERO(&cpuset);
        pinned = 0;
        mask = 0u;
        int limit = ncpus - 2;
        if (limit > 6) limit = 6;
        for (int i = 0; i < limit; i++) {
            CPU_SET(i, &cpuset);
            mask |= (1u << i);
            pinned++;
        }
    }
    if (pinned >= 2) {
        if (sched_setaffinity(0, sizeof cpuset, &cpuset) == 0) {
            L4_LOGI("Pinned %s worker to %d non-Prime CPUs (mask=0x%x, max_prime=%ldkHz)",
                    worker_name ? worker_name : "npu", pinned, mask, max_freq);
        }
    }
}

static void *l4_npu_exec_worker(void *arg) {
    WlFsr412Lite *c = (WlFsr412Lite *)arg;
    wl_fsr4_pin_worker_non_prime("fsr412_lite_npu");

    const int is_burst_override = (strcmp(c->power_mode, "burst") == 0);
    int htp_gear = is_burst_override ? 2 : 0; // Async starts in async_eco (0 -> async_mid -> balanced)
    int first_job = 1;
    int htp_is_idle = 0;
    double ema_frame_ms = 22.0;
    double ema_htp_ms = 0.0;
    int high_pressure_frames = 0;
    int low_pressure_frames = 0;
    int64_t last_dispatch_ns = 0;

    for (;;) {
        pthread_mutex_lock(&c->npu_mu);
        while (c->npu_q_head == c->npu_q_tail && !c->npu_stop) {
            if (!htp_is_idle && c->npu_qnn) {
                struct timespec dl;
                clock_gettime(CLOCK_MONOTONIC, &dl);
                dl.tv_nsec += 500000000L; // 500 ms idle drop-off -> release HTP/Bus/HMX vote
                if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
                int wrc = pthread_cond_clockwait(&c->npu_cv, &c->npu_mu, CLOCK_MONOTONIC, &dl);
                if (wrc == ETIMEDOUT && c->npu_q_head == c->npu_q_tail && !c->npu_stop) {
                    pthread_mutex_unlock(&c->npu_mu);
                    wl_fsr4_qnn_set_power_mode(c->npu_qnn, "idle");
                    htp_is_idle = 1;
                    pthread_mutex_lock(&c->npu_mu);
                }
            } else {
                pthread_cond_wait(&c->npu_cv, &c->npu_mu);
            }
        }
        if (c->npu_stop) {
            pthread_mutex_unlock(&c->npu_mu);
            break;
        }
        uint32_t qi = c->npu_q_head & 3u;
        int slot = c->npu_q_slot[qi];
        uint32_t seq = c->npu_q_seq[qi];
        c->npu_q_head++;
        pthread_mutex_unlock(&c->npu_mu);

        if (first_job || htp_is_idle) {
            wl_fsr4_qnn_set_power_mode(c->npu_qnn, l4_htp_gear_mode(htp_gear, c->power_mode));
            first_job = htp_is_idle = 0;
        }

        // Wait for GPU to finish prepass (0000.spv) directly into npu_scratch[slot]+0 (up to 250 ms)
        int gpu_ready = 0;
        for (int iter = 0; iter < 1000 && !c->npu_stop; iter++) {
            if (c->released[slot]) {
                VkResult status = c->vk.GetEventStatus(c->vk.device, c->released[slot]);
                if (status == VK_EVENT_SET) {
                    gpu_ready = c->vk.ResetEvent(c->vk.device, c->released[slot]) == VK_SUCCESS;
                    break;
                }
                if (status != VK_EVENT_RESET) break;
            } else {
                uint32_t *rp = (uint32_t *)c->npu_retire_buf.mapped;
                if (__atomic_load_n(&rp[slot], __ATOMIC_ACQUIRE) == seq) {
                    gpu_ready = 1;
                    break;
                }
            }
            struct timespec ts = { 0, (iter == 0) ? 1000000L : 250000L };
            clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, NULL);
        }

        int success = 0;
        uint32_t elapsed = 0;
        if (gpu_ready && c->npu_qnn &&
            (!c->npu_ahb_staging || (c->npu_ahb_mapped && wl_fsr4_qnn_mapped(c->npu_qnn)))) {
            const uint64_t off_in  = (uint64_t)slot * (uint64_t)c->layout.stride;
            const uint64_t off_out = off_in + (uint64_t)c->layout.output;
            if (c->npu_ahb_staging && c->npu_ahb_mapped) {
                uint8_t *qptr = (uint8_t *)wl_fsr4_qnn_mapped(c->npu_qnn);
                uint64_t begin = l4_us();
                memcpy(qptr + off_in, c->npu_ahb_mapped + off_in, c->layout.plane);
                c->copy_us += l4_us() - begin;
            }
            double ms = 0.0;
            if (wl_fsr4_qnn_exec_offsets_zc(c->npu_qnn, slot,
                                            off_in, c->layout.plane,
                                            off_out, c->layout.plane,
                                            !c->npu_ahb_staging, &ms)) {
                success = 1;
                elapsed = (uint32_t)(ms * 1000.0 + 0.5);
                if (c->npu_ahb_staging && c->npu_ahb_mapped) {
                    uint8_t *qptr = (uint8_t *)wl_fsr4_qnn_mapped(c->npu_qnn);
                    uint64_t begin = l4_us();
                    memcpy(c->npu_ahb_mapped + off_out, qptr + off_out, c->layout.plane);
                    c->copy_us += l4_us() - begin;
                }

                // Closed-loop adaptive HTP gear shifting in Async mode
                struct timespec ts_now;
                clock_gettime(CLOCK_MONOTONIC, &ts_now);
                int64_t now_ns = (int64_t)ts_now.tv_sec * 1000000000LL + (int64_t)ts_now.tv_nsec;
                if (last_dispatch_ns > 0) {
                    double dt_ms = (double)(now_ns - last_dispatch_ns) * 1e-6;
                    if (dt_ms >= 4.0 && dt_ms <= 250.0) {
                        ema_frame_ms = 0.85 * ema_frame_ms + 0.15 * dt_ms;
                    }
                }
                last_dispatch_ns = now_ns;
                ema_htp_ms = (ema_htp_ms <= 0.0) ? ms : (0.80 * ema_htp_ms + 0.20 * ms);

                if (!is_burst_override) {
                    if (ema_htp_ms > 0.68 * ema_frame_ms) {
                        high_pressure_frames++;
                        low_pressure_frames = 0;
                        if (high_pressure_frames >= 10 && htp_gear < 2) {
                            htp_gear++;
                            high_pressure_frames = 0;
                            const char *next_mode = l4_htp_gear_mode(htp_gear, c->power_mode);
                            L4_LOGI("Async HTP upshift -> '%s' (ema_htp=%.2fms > 68%% of frame=%.2fms)",
                                    next_mode, ema_htp_ms, ema_frame_ms);
                            wl_fsr4_qnn_set_power_mode(c->npu_qnn, next_mode);
                        }
                    } else if (ema_htp_ms < 0.42 * ema_frame_ms) {
                        low_pressure_frames++;
                        high_pressure_frames = 0;
                        if (low_pressure_frames >= 60 && htp_gear > 0) {
                            htp_gear--;
                            low_pressure_frames = 0;
                            const char *next_mode = l4_htp_gear_mode(htp_gear, c->power_mode);
                            L4_LOGI("Async HTP downshift -> '%s' (ema_htp=%.2fms < 42%% of frame=%.2fms)",
                                    next_mode, ema_htp_ms, ema_frame_ms);
                            wl_fsr4_qnn_set_power_mode(c->npu_qnn, next_mode);
                        }
                    } else {
                        high_pressure_frames = 0;
                        low_pressure_frames = 0;
                    }
                }
            }
        }

        pthread_mutex_lock(&c->npu_mu);
        f4_finish(&c->results[slot], seq, success, elapsed);
        pthread_cond_broadcast(&c->npu_done_cv);
        pthread_mutex_unlock(&c->npu_mu);
    }
    return NULL;
}

static void l4_free_npu_scratch(WlFsr412Lite *c) {
    const WlVkDispatch *vk = &c->vk;
    if (c->npu_ahb_mapped && c->npu_ahb_mem) {
        vk->UnmapMemory(vk->device, c->npu_ahb_mem);
        c->npu_ahb_mapped = NULL;
    }
    for (int s = 0; s < 2; s++) {
        if (c->released[s]) {
            vk->DestroyEvent(vk->device, c->released[s], NULL);
            c->released[s] = VK_NULL_HANDLE;
        }
        if (c->npu_scratch_buf[s]) {
            vk->DestroyBuffer(vk->device, c->npu_scratch_buf[s], NULL);
            c->npu_scratch_buf[s] = VK_NULL_HANDLE;
        }
    }
    if (c->npu_ahb_mem) {
        vk->FreeMemory(vk->device, c->npu_ahb_mem, NULL);
        c->npu_ahb_mem = VK_NULL_HANDLE;
    }
    c->npu_scratch_inited = 0;
}

// Both buffers must fit the graph's fixed slot offsets in a single allocation.
static uint32_t l4_slot_types(WlFsr412Lite *c, uint32_t types) {
    const WlVkDispatch *vk = &c->vk;
    for (int s = 0; s < 2; s++) {
        VkMemoryRequirements mr;
        vk->GetBufferMemoryRequirements(vk->device, c->npu_scratch_buf[s], &mr);
        if (!mr.alignment || mr.size > c->layout.stride || (s && c->layout.stride % mr.alignment)) return 0;
        types &= mr.memoryTypeBits;
    }
    return types;
}

// The worker may start only after the release event. An acquire is recorded
// only on initial use or after graphExecute has returned for that exact slot.
static void l4_ownership(WlFsr412Lite *c, VkCommandBuffer cb, int slot, int release) {
    if (c->npu_ahb_staging || c->foreign[slot] == release) return;
    const WlVkDispatch *vk = &c->vk;
    VkBufferMemoryBarrier transfer = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = release ? VK_ACCESS_MEMORY_WRITE_BIT : 0,
        .dstAccessMask = release ? 0 : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .srcQueueFamilyIndex = release ? vk->graphics_qf : VK_QUEUE_FAMILY_FOREIGN_EXT,
        .dstQueueFamilyIndex = release ? VK_QUEUE_FAMILY_FOREIGN_EXT : vk->graphics_qf,
        .buffer = c->npu_scratch_buf[slot], .size = VK_WHOLE_SIZE
    };
    vk->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           0, 0, NULL, 1, &transfer, 0, NULL);
    c->foreign[slot] = release;
}

static int l4_bind_npu_vk(WlFsr412Lite *c) {
    if (c->npu_vk_bound) return 1;
    const WlVkDispatch *vk = &c->vk;
    const VkDeviceSize slot_sz = (VkDeviceSize)c->layout.stride;
    const VkDeviceSize ahb_sz  = (VkDeviceSize)(2u * c->layout.stride);
    const VkBufferUsageFlags busage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    // Bind npu_scratch_buf[0] (+0) and npu_scratch_buf[1] (+slot_stride) directly onto
    // QNN's zero-copy AHardwareBuffer so 0000.spv writes and 0009.spv reads HTP memory directly!
    int imported = 0;
    struct AHardwareBuffer *ahb = c->npu_qnn ? (struct AHardwareBuffer *)wl_fsr4_qnn_ahb(c->npu_qnn) : NULL;
    if (ahb && vk->has_ext_ahb && vk->has_qf_foreign && vk->GetAndroidHardwareBufferPropertiesANDROID &&
        vk->CreateEvent && vk->DestroyEvent && vk->GetEventStatus && vk->ResetEvent && vk->CmdSetEvent) {
        VkEventCreateInfo event = {.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
        VkExternalMemoryBufferCreateInfo emci = {
            .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
        };
        VkBufferCreateInfo bci = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = &emci, .size = slot_sz, .usage = busage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        if (vk->CreateBuffer(vk->device, &bci, NULL, &c->npu_scratch_buf[0]) == VK_SUCCESS &&
            vk->CreateBuffer(vk->device, &bci, NULL, &c->npu_scratch_buf[1]) == VK_SUCCESS) {
            VkAndroidHardwareBufferPropertiesANDROID ahbp = {
                .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID
            };
            if (vk->GetAndroidHardwareBufferPropertiesANDROID(vk->device, ahb, &ahbp) == VK_SUCCESS &&
                ahbp.allocationSize >= ahb_sz) {
                uint32_t types = l4_slot_types(c, ahbp.memoryTypeBits);
                uint32_t mt = l4_find_mem(vk, types, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                if (mt != UINT32_MAX) {
                    VkImportAndroidHardwareBufferInfoANDROID imp = {
                        .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
                        .buffer = ahb,
                    };
                    VkMemoryAllocateInfo mai = {
                        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                        .pNext = &imp, .allocationSize = ahbp.allocationSize, .memoryTypeIndex = mt,
                    };
                    if (vk->CreateEvent(vk->device, &event, NULL, &c->released[0]) == VK_SUCCESS &&
                        vk->CreateEvent(vk->device, &event, NULL, &c->released[1]) == VK_SUCCESS &&
                        vk->AllocateMemory(vk->device, &mai, NULL, &c->npu_ahb_mem) == VK_SUCCESS &&
                        vk->BindBufferMemory(vk->device, c->npu_scratch_buf[0], c->npu_ahb_mem, 0u) == VK_SUCCESS &&
                        vk->BindBufferMemory(vk->device, c->npu_scratch_buf[1], c->npu_ahb_mem, slot_sz) == VK_SUCCESS) {
                        c->foreign[0] = c->foreign[1] = 1;
                        c->npu_ahb_staging = 0;
                        imported = 1;
                        L4_LOGI("FSR 4.1.2 Lite NPU: ZERO-COPY AHB scratch[0..1] bound (%llu B, stride=%llu B)",
                                (unsigned long long)ahb_sz, (unsigned long long)slot_sz);
                    }
                }
            }
            if (!imported) l4_free_npu_scratch(c);
        } else {
            l4_free_npu_scratch(c);
        }
    }
    if (!imported) {
        if (!wl_fsr4_qnn_mapped(c->npu_qnn)) return 0;
        VkBufferCreateInfo bci = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = slot_sz, .usage = busage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        if (vk->CreateBuffer(vk->device, &bci, NULL, &c->npu_scratch_buf[0]) != VK_SUCCESS ||
            vk->CreateBuffer(vk->device, &bci, NULL, &c->npu_scratch_buf[1]) != VK_SUCCESS) {
            l4_free_npu_scratch(c);
            return 0;
        }
        uint32_t mt = l4_find_mem(vk, l4_slot_types(c, UINT32_MAX),
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (mt == UINT32_MAX) {
            l4_free_npu_scratch(c);
            return 0;
        }
        VkMemoryAllocateInfo mai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = ahb_sz, .memoryTypeIndex = mt,
        };
        void *mp = NULL;
        if (vk->AllocateMemory(vk->device, &mai, NULL, &c->npu_ahb_mem) != VK_SUCCESS ||
            vk->BindBufferMemory(vk->device, c->npu_scratch_buf[0], c->npu_ahb_mem, 0u) != VK_SUCCESS ||
            vk->BindBufferMemory(vk->device, c->npu_scratch_buf[1], c->npu_ahb_mem, slot_sz) != VK_SUCCESS ||
            vk->MapMemory(vk->device, c->npu_ahb_mem, 0u, ahb_sz, 0u, &mp) != VK_SUCCESS || !mp) {
            l4_free_npu_scratch(c);
            return 0;
        }
        c->npu_ahb_mapped = (uint8_t *)mp;
        c->npu_ahb_staging = 1;
        L4_LOGI("FSR 4.1.2 Lite NPU: host-coherent scratch[0..1] bound (%llu B, 0 pack/unpack)",
                (unsigned long long)ahb_sz);
    }

    if (!imported && !l4_make_buf(vk, &c->npu_retire_buf, 64u, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1)) {
        l4_free_npu_scratch(c);
        return 0;
    }
    if (!imported) memset(c->npu_retire_buf.mapped, 0, 64u);

    if (pthread_create(&c->npu_thr, NULL, l4_npu_exec_worker, c) != 0) return 0;
    c->npu_thr_started = 1;
    c->npu_vk_bound = 1;
    return 1;
}

WlFsr412Lite *wl_fsr412_lite_create(const WlVkDispatch *vk, const char *fsr4_dir, const char *power_mode, int small, int async) {
    if (!vk || !vk->device || !fsr4_dir) return NULL;
    WlFsr412Lite *c = (WlFsr412Lite *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->vk = *vk;
    c->layout = f4_layout(small);
    c->small = small;
    c->async = async;
    snprintf(c->dir, sizeof c->dir, "%s", fsr4_dir);
    snprintf(c->power_mode, sizeof c->power_mode, "%s", (power_mode && *power_mode) ? power_mode : "balanced");
    pthread_mutex_init(&c->npu_mu, NULL);
    pthread_cond_init(&c->npu_cv, NULL);
    pthread_cond_init(&c->npu_done_cv, NULL);
    wl_gpu_timer_init(&c->timer, vk);

    if (!vk->has_f16 || !vk->has_int_dot || !vk->has_compute_derivs) {
        snprintf(c->fail_reason, sizeof c->fail_reason, "missing_vk_f16_%d_dot_%d_deriv_%d",
                 vk->has_f16, vk->has_int_dot, vk->has_compute_derivs);
        L4_LOGW("FSR 4.1.2 Lite unavailable on this driver (%s) — will fall back to FSR 3.1 GPU", c->fail_reason);
        return c;
    }

    // Load genuine 27,392-byte weights.bin
    char wpath[640];
    snprintf(wpath, sizeof wpath, "%s/fsr412_lite/weights.bin", fsr4_dir);
    size_t wsz = 0;
    uint8_t *wdata = l4_read_file(wpath, &wsz);
    if (!wdata || wsz != L4_WEIGHTS_BYTES) {
        free(wdata);
        snprintf(c->fail_reason, sizeof c->fail_reason, "missing_lite_weights");
        L4_LOGE("Missing or invalid FSR 4.1.2 Lite weights.bin (%s, %zu B)", wpath, wsz);
        return c;
    }

    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof props);
    if (vk->GetPhysicalDeviceProperties) vk->GetPhysicalDeviceProperties(vk->phys_dev, &props);
    VkDeviceSize align = props.limits.minUniformBufferOffsetAlignment ? props.limits.minUniformBufferOffsetAlignment : 256u;
    c->ubo_stride = ((256u + align - 1u) / align) * align;

    // Adreno offers subgroup 64/128. Leave sg32 = 0.
    c->sg32 = (vk->subgroup_min > 0u && vk->subgroup_min <= 32u && vk->subgroup_max >= 32u &&
               (vk->subgroup_req_stages & VK_SHADER_STAGE_COMPUTE_BIT)) ? 1 : 0;

    VkSamplerCreateInfo sci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxLod = VK_LOD_CLAMP_NONE,
    };
    if (vk->CreateSampler(vk->device, &sci, NULL, &c->sampler) != VK_SUCCESS) {
        free(wdata);
        snprintf(c->fail_reason, sizeof c->fail_reason, "lite_sampler_fail");
        return c;
    }

    // Build all 11 descriptor set layouts, pipeline layouts, and pipelines + K2 (0013.spv)
    for (uint32_t i = 0; i < L4_PASSES; i++) {
        const L4PassDesc *pd = &kL4Passes[i];
        VkDescriptorSetLayoutBinding bs[12];
        memset(bs, 0, sizeof bs);
        for (uint32_t k = 0; k < pd->binding_count; k++) {
            bs[k].binding = pd->bindings[k].binding;
            bs[k].descriptorType = (VkDescriptorType)pd->bindings[k].type;
            bs[k].descriptorCount = 1u;
            bs[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            if (bs[k].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER) {
                bs[k].pImmutableSamplers = &c->sampler;
            }
        }
        VkDescriptorSetLayoutCreateInfo dlci = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = pd->binding_count, .pBindings = bs,
        };
        if (vk->CreateDescriptorSetLayout(vk->device, &dlci, NULL, &c->dsl[i]) != VK_SUCCESS) {
            free(wdata); snprintf(c->fail_reason, sizeof c->fail_reason, "lite_dsl_%u", i); return c;
        }
        VkPipelineLayoutCreateInfo plci = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1u, .pSetLayouts = &c->dsl[i],
        };
        if (vk->CreatePipelineLayout(vk->device, &plci, NULL, &c->pl[i]) != VK_SUCCESS) {
            free(wdata); snprintf(c->fail_reason, sizeof c->fail_reason, "lite_pl_%u", i); return c;
        }
        // Verified via spirv-dis: passes 2..10 (0001.spv..0009.spv) have ZERO subgroup ops;
        // only 0010.spv (i==0) and 0000.spv (i==1) use quad subgroup ops and keep sg32.
        int pass_sg32 = (i <= 1u) ? c->sg32 : 0;
        c->pipe[i] = l4_load_pipe(vk, fsr4_dir, small, pd->spv_file, pd->entry, c->pl[i], pass_sg32);
        if (!c->pipe[i]) {
            free(wdata); snprintf(c->fail_reason, sizeof c->fail_reason, "lite_pipe_%u", i); return c;
        }
    }
    // 0013.spv (K2) uses only 4-lane OpGroupNonUniformQuadSwap (wave-width independent) —
    // drop forced sg32 here so Adreno can run native 64/128-wide waves (0000/0009 keep sg32!).
    c->pipe_k2 = l4_load_pipe(vk, fsr4_dir, small, "0013.spv", kL4Passes[10].entry, c->pl[10], 0);
    if (!c->pipe_k2) {
        free(wdata); snprintf(c->fail_reason, sizeof c->fail_reason, "lite_pipe_k2"); return c;
    }

    // Internal GPU images
    const VkImageUsageFlags iu = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!l4_make_img(vk, &c->imgs[L4_IMG_HISTORY],   c->layout.w, c->layout.h, VK_FORMAT_R16G16B16A16_SFLOAT, iu) ||
        !l4_make_img(vk, &c->imgs[L4_IMG_REPROJ],    c->layout.w, c->layout.h, VK_FORMAT_R16G16B16A16_SFLOAT, iu) ||
        !l4_make_img(vk, &c->imgs[L4_IMG_RECURRENT], c->layout.w, c->layout.h, VK_FORMAT_R8G8B8A8_UNORM, iu) ||
        !l4_make_img(vk, &c->imgs[L4_IMG_COUNTER],   1u, 1u, VK_FORMAT_R32_UINT, iu) ||
        !l4_make_img(vk, &c->imgs[L4_IMG_MIP],       (c->layout.w + 15u) / 16u, (c->layout.h + 15u) / 16u, VK_FORMAT_R32_SFLOAT, iu) ||
        !l4_make_img(vk, &c->imgs[L4_IMG_EXPOSURE],  2u, 1u, VK_FORMAT_R32_SFLOAT, iu | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !l4_make_img(vk, &c->imgs[L4_IMG_OUT],       c->layout.w, c->layout.h, VK_FORMAT_R16G16B16A16_SFLOAT, iu | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
        free(wdata); snprintf(c->fail_reason, sizeof c->fail_reason, "lite_img_alloc"); return c;
    }
    c->mip_w = (c->layout.w + 15u) / 16u;
    c->mip_h = (c->layout.h + 15u) / 16u;

    // Scratch (25,027,392 B), weights (27,392 B), staging, and UBO ring
    if (!l4_make_buf(vk, &c->scratch, c->layout.stride, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0) ||
        !l4_make_buf(vk, &c->weights, L4_WEIGHTS_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0) ||
        !l4_make_buf(vk, &c->staging, L4_WEIGHTS_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1) ||
        !l4_make_buf(vk, &c->ubo, c->ubo_stride * L4_PASSES * L4_SLOTS, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 1)) {
        free(wdata); snprintf(c->fail_reason, sizeof c->fail_reason, "lite_buf_alloc"); return c;
    }
    memcpy(c->staging.mapped, wdata, L4_WEIGHTS_BYTES);
    free(wdata);

    memset(c->ubo.mapped, 0, (size_t)(c->ubo_stride * L4_PASSES * L4_SLOTS));
    for (uint32_t s = 0; s < L4_SLOTS; s++) {
        for (uint32_t i = 2; i < 10; i++) {
            if (kL4Passes[i].ubo_size == 144u) {
                memcpy(c->ubo.mapped + (VkDeviceSize)(s * L4_PASSES + i) * c->ubo_stride,
                       c->layout.tensor, sizeof c->layout.tensor);
            }
        }
    }

    VkDescriptorPoolSize ps[5] = {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  16u * L4_SLOTS },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  16u * L4_SLOTS },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16u * L4_SLOTS },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32u * L4_SLOTS },
        { VK_DESCRIPTOR_TYPE_SAMPLER,        16u * L4_SLOTS },
    };
    VkDescriptorPoolCreateInfo dpci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = L4_PASSES * L4_SLOTS, .poolSizeCount = 5u, .pPoolSizes = ps,
    };
    if (vk->CreateDescriptorPool(vk->device, &dpci, NULL, &c->dpool) != VK_SUCCESS) {
        snprintf(c->fail_reason, sizeof c->fail_reason, "lite_dpool"); return c;
    }
    for (uint32_t s = 0; s < L4_SLOTS; s++) {
        VkDescriptorSetAllocateInfo dsai = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = c->dpool, .descriptorSetCount = L4_PASSES, .pSetLayouts = c->dsl,
        };
        if (vk->AllocateDescriptorSets(vk->device, &dsai, c->sets[s]) != VK_SUCCESS) {
            snprintf(c->fail_reason, sizeof c->fail_reason, "lite_dsets"); return c;
        }
    }

    c->gpu_ready = 1;
    c->need_reset = 1;
    L4_LOGI("AMD FSR 4.1.2 Lite INT8 GPU DP4a pipeline READY (12 passes, classic descriptors, sg32=%d, scratch=%u B)",
            c->sg32, c->layout.stride);
    return c;
}

void wl_fsr412_lite_reset(WlFsr412Lite *c) {
    if (!c) return;
    c->need_reset = 1;
    c->have_prev_j = 0;
    c->npu_slot_meta_valid[0] = 0;
    c->npu_slot_meta_valid[1] = 0;
}

int wl_fsr412_lite_is_gpu_ready(const WlFsr412Lite *c) { return c && c->gpu_ready; }
// Called only on the dispatch thread.
int wl_fsr412_lite_prepare_npu(WlFsr412Lite *c) {
    if (!c || !c->gpu_ready) return 0;
    int st = __atomic_load_n(&c->npu_init_state, __ATOMIC_ACQUIRE);
    if (st == 0 && !c->npu_init_started) {
        c->npu_init_started = 1;
        __atomic_store_n(&c->npu_init_state, 1, __ATOMIC_RELEASE);
        if (pthread_create(&c->npu_init_thr, NULL, l4_npu_init_worker, c) != 0) {
            c->npu_init_started = 0;
            snprintf(c->npu_fail_reason, sizeof c->npu_fail_reason, "init thread");
            __atomic_store_n(&c->npu_init_state, -1, __ATOMIC_RELEASE);
        }
    }
    return st == 2;
}

int wl_fsr412_lite_is_npu_ready(const WlFsr412Lite *c) {
    return c && c->gpu_ready && __atomic_load_n(&c->npu_init_state, __ATOMIC_ACQUIRE) == 2;
}
const char *wl_fsr412_lite_npu_state(const WlFsr412Lite *c) {
    if (!c) return "standby";
    int st = __atomic_load_n(&c->npu_init_state, __ATOMIC_ACQUIRE);
    if (st == 2) return "ready";
    if (st == 1) return "compiling";
    if (st < 0) return c->npu_fail_reason[0] ? c->npu_fail_reason : "failed";
    return "standby";
}
const char *wl_fsr412_lite_fail_reason(const WlFsr412Lite *c) {
    return (c && c->fail_reason[0]) ? c->fail_reason : "ok";
}

static int l4_fmt_storage_ok(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        case VK_FORMAT_R32G32B32A32_SFLOAT:
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
            return 1;
        default:
            return 0;
    }
}

static void l4_write_sets(WlFsr412Lite *c, uint32_t slot, VkBuffer scratch_buf,
                          VkImageView vcol, VkImageView vdep, VkImageView vmv,
                          VkImageView vout, VkImageView vpost_col, VkImageLayout post_col_lay,
                          uint32_t pass_mask) {
    VkWriteDescriptorSet ws[80];
    VkDescriptorImageInfo ii[48];
    VkDescriptorBufferInfo bi[48];
    uint32_t nw = 0, ni = 0, nb = 0;

    for (uint32_t i = 0; i < L4_PASSES; i++) {
        if ((pass_mask & (1u << i)) == 0u) continue;
        const L4PassDesc *pd = &kL4Passes[i];
        for (uint32_t k = 0; k < pd->binding_count; k++) {
            uint32_t bn = pd->bindings[k].binding;
            VkDescriptorType ty = (VkDescriptorType)pd->bindings[k].type;
            if (ty == VK_DESCRIPTOR_TYPE_SAMPLER) continue;
            VkWriteDescriptorSet *w = &ws[nw++];
            memset(w, 0, sizeof *w);
            w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w->dstSet = c->sets[slot][i];
            w->dstBinding = bn;
            w->descriptorCount = 1u;
            w->descriptorType = ty;
            if (ty == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                bi[nb] = (VkDescriptorBufferInfo){ (bn == 21u) ? c->weights.buf : scratch_buf, 0u, VK_WHOLE_SIZE };
                w->pBufferInfo = &bi[nb++];
            } else if (ty == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
                bi[nb] = (VkDescriptorBufferInfo){ c->ubo.buf, (VkDeviceSize)(slot * L4_PASSES + i) * c->ubo_stride, pd->ubo_size };
                w->pBufferInfo = &bi[nb++];
            } else {
                VkImageView v = VK_NULL_HANDLE;
                VkImageLayout lay = VK_IMAGE_LAYOUT_GENERAL;
                if (i == 0u) {
                    if (bn == 0u) { v = vcol; lay = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; }
                    else if (bn == 128u) v = c->imgs[L4_IMG_COUNTER].view;
                    else if (bn == 129u) v = c->imgs[L4_IMG_MIP].view;
                    else if (bn == 130u) v = c->imgs[L4_IMG_EXPOSURE].view;
                } else if (i == 1u) {
                    switch (bn) {
                        case 0u:   v = c->imgs[L4_IMG_HISTORY].view; break;
                        case 1u:   v = vmv; lay = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; break;
                        case 2u:   v = vdep; lay = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; break;
                        case 3u:   v = vcol; lay = post_col_lay; break; // prepass always binds the same colour as its postpass
                        case 4u:   v = c->imgs[L4_IMG_RECURRENT].view; break;
                        case 17u:  v = c->imgs[L4_IMG_EXPOSURE].view; break;
                        case 131u: v = c->imgs[L4_IMG_REPROJ].view; break;
                        default: break;
                    }
                } else if (i == 10u) {
                    switch (bn) {
                        case 3u:   v = vpost_col; lay = post_col_lay; break;
                        case 9u:   v = c->imgs[L4_IMG_REPROJ].view; break;
                        case 17u:  v = c->imgs[L4_IMG_EXPOSURE].view; break;
                        case 129u: v = c->imgs[L4_IMG_HISTORY].view; break;
                        case 130u: v = vout; break;
                        case 134u: v = c->imgs[L4_IMG_RECURRENT].view; break;
                        default: break;
                    }
                }
                ii[ni] = (VkDescriptorImageInfo){ VK_NULL_HANDLE, v, lay };
                w->pImageInfo = &ii[ni++];
            }
        }
    }
    c->vk.UpdateDescriptorSets(c->vk.device, nw, ws, 0u, NULL);
}

static void l4_run_pass(WlFsr412Lite *c, VkCommandBuffer cb, VkPipeline pipe,
                        uint32_t pass, uint32_t slot, uint32_t rw, uint32_t rh, int need_bar) {
    if (need_bar) {
        l4_mem_bar(&c->vk, cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    const char *nd = getenv("DM_VK_FSR4_NODISP");   // debug: 1 barrier only, 2 + the pipeline, 3 + the sets, none: all
    int ndl = nd ? atoi(nd) : 9;
    if (ndl < 2) return;
    c->vk.CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    if (ndl < 3) return;
    c->vk.CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->pl[pass], 0u, 1u, &c->sets[slot][pass], 0u, NULL);
    if (ndl < 4) return;
    if (pass == 0u) {
        c->vk.CmdDispatch(cb, (rw + 63u) / 64u, (rh + 63u) / 64u, 1u);
    } else {
        const uint32_t *g = c->layout.groups[pass];
        c->vk.CmdDispatch(cb, g[0], g[1], 1u);
    }
}

// A previous command buffer can still sample the saved color during a resolution change.
extern uint64_t vka_rp_fence(void);
extern uint64_t vka_done(void);
extern void vka_after(uint64_t fence, void (*fn)(void *), void *arg);
typedef struct { WlVkDispatch vk; L4Img image; } L4Retired;
static void l4_retire_copy(void *data) {
    L4Retired *old = data;
    l4_free_img(&old->vk, &old->image);
    free(old);
}

static int l4_ensure_color_copy(WlFsr412Lite *c, VkCommandBuffer cb, int s, VkFormat fmt, uint32_t rw, uint32_t rh) {
    if (c->npu_color_copy[s].img && c->npu_color_copy[s].fmt == fmt &&
        c->npu_color_copy[s].w == rw && c->npu_color_copy[s].h == rh) {
        return 1;
    }
    if (c->npu_color_copy[s].img) {
        L4Retired *old = malloc(sizeof *old);
        if (!old) return 0;
        *old = (L4Retired){c->vk, c->npu_color_copy[s]};
        memset(&c->npu_color_copy[s], 0, sizeof(L4Img));
        vka_after(vka_rp_fence(), l4_retire_copy, old);
    }
    if (l4_make_img(&c->vk, &c->npu_color_copy[s], rw, rh, fmt,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        l4_img_bar_asp(&c->vk, cb, c->npu_color_copy[s].img, VK_IMAGE_ASPECT_COLOR_BIT,
                       VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       0, VK_ACCESS_TRANSFER_WRITE_BIT);
        return 1;
    }
    l4_free_img(&c->vk, &c->npu_color_copy[s]);
    return 0;
}

int wl_fsr412_lite_dispatch(WlFsr412Lite *c, VkCommandBuffer cb,
                            const WlFsr4FrameDesc *frame,
                            VkImage color_img, VkFormat color_fmt, uint32_t cw, uint32_t ch,
                            VkImage depth_img, VkFormat depth_fmt,
                            VkImage motion_img, VkFormat motion_fmt,
                            VkImage exp_img, VkFormat exp_fmt,
                            VkImage out_img, VkFormat out_fmt, VkImageUsageFlags out_usage,
                            uint32_t ow, uint32_t oh,
                            int use_npu, float sharpness,
                            int *out_used_npu,
                            uint32_t *out_gpu_us,
                            uint32_t *out_htp_us,
                            uint64_t *out_dispatches,
                            const char **out_reason) {
    (void)cw; (void)ch;
    if (out_used_npu) *out_used_npu = 0;
    if (!c || !c->gpu_ready || !frame || !color_img || !depth_img || !motion_img || !out_img) {
        if (out_reason) *out_reason = (c && c->fail_reason[0]) ? c->fail_reason : "lite_unavailable";
        return 0;
    }

    const WlVkDispatch *vk = &c->vk;
    uint32_t rw = frame->render_w, rh = frame->render_h;
    if (!f4_render_size(rw, rh) || (c->small && !f4_small_target(rw, rh, ow, oh))) {
        wl_fsr412_lite_reset(c);
        if (out_reason) *out_reason = "lite_res_unsupported";
        return 0;
    }

    // Lazily start background HTP compilation if NPU mode was requested
    int active_npu = 0;
    if (use_npu) {
        if (wl_fsr412_lite_prepare_npu(c)) {
            if (l4_bind_npu_vk(c)) active_npu = 1;
            else {
                // No submission or execution thread exists before the first successful bind.
                l4_free_npu_scratch(c);
                l4_free_buf(vk, &c->npu_retire_buf);
                wl_fsr4_qnn_free(c->npu_qnn);
                c->npu_qnn = NULL;
                snprintf(c->npu_fail_reason, sizeof c->npu_fail_reason, "Vulkan binding");
                __atomic_store_n(&c->npu_init_state, -1, __ATOMIC_RELEASE);
            }
        }
    }

    VkImageView vcol = frame->color.vk_view ? (VkImageView)(uintptr_t)frame->color.vk_view
                                            : l4_get_view(c, color_img, color_fmt, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageView vdep = frame->depth.vk_view ? (VkImageView)(uintptr_t)frame->depth.vk_view
                                            : l4_get_view(c, depth_img, depth_fmt, VK_IMAGE_ASPECT_DEPTH_BIT);
    VkImageView vmv  = frame->motion.vk_view ? (VkImageView)(uintptr_t)frame->motion.vk_view
                                             : l4_get_view(c, motion_img, motion_fmt, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!vcol || !vdep || !vmv) {
        wl_fsr412_lite_reset(c);
        if (out_reason) *out_reason = "lite_view_fail";
        return 0;
    }

    // Tier 1.1: Direct output write from 0013.spv straight into game's out_img (skip CmdBlitImage!)
    int direct_out = (ow == c->layout.w && oh == c->layout.h &&
                      (out_usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0u &&
                      l4_fmt_storage_ok(out_fmt) &&
                      frame->output.subrect_x == 0u && frame->output.subrect_y == 0u);
    VkImageView vout_target = c->imgs[L4_IMG_OUT].view;
    if (direct_out) {
        VkImageView vdir = frame->output.vk_view ? (VkImageView)(uintptr_t)frame->output.vk_view
                                                 : l4_get_view(c, out_img, out_fmt, VK_IMAGE_ASPECT_COLOR_BIT);
        if (vdir) {
            vout_target = vdir;
            if (!c->direct_out_logged) {
                c->direct_out_logged = 1;
                L4_LOGI("Tier 1.1 active: direct 0013.spv output write -> game out_img (fmt=%d, 0 blit)", (int)out_fmt);
            }
        } else {
            direct_out = 0;
        }
    }

    VkImageLayout c_old = frame->color.vk_layout  ? (VkImageLayout)frame->color.vk_layout  : VK_IMAGE_LAYOUT_GENERAL;
    VkImageLayout d_old = frame->depth.vk_layout  ? (VkImageLayout)frame->depth.vk_layout  : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkImageLayout m_old = frame->motion.vk_layout ? (VkImageLayout)frame->motion.vk_layout : VK_IMAGE_LAYOUT_GENERAL;
    VkImageLayout o_old = frame->output.vk_layout ? (VkImageLayout)frame->output.vk_layout : VK_IMAGE_LAYOUT_GENERAL;
    VkImageLayout e_old = frame->exposure.vk_layout ? (VkImageLayout)frame->exposure.vk_layout : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkImageAspectFlags dep_asp = l4_depth_aspect(depth_fmt);

    int first = f4_reserve_pair(&c->pairs, vka_rp_fence(), vka_done());
    if (first < 0) {
        wl_fsr412_lite_reset(c);
        if (out_reason) *out_reason = "lite_descriptors_busy";
        return 0;
    }
    uint32_t slot = (uint32_t)first;
    uint32_t tslot = wl_gpu_timer_begin(&c->timer, vk, cb);

    // One-time GPU resource zero-init & weights upload
    if (!c->initialized) {
        VkClearColorValue zero;
        memset(&zero, 0, sizeof zero);
        VkClearColorValue ones = { .float32 = { 1.0f, 1.0f, 1.0f, 1.0f } };
        VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        for (int i = 0; i < L4_IMG_COUNT; i++) {
            l4_img_bar_asp(vk, cb, c->imgs[i].img, VK_IMAGE_ASPECT_COLOR_BIT,
                           VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                           VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, VK_ACCESS_TRANSFER_WRITE_BIT);
            vk->CmdClearColorImage(cb, c->imgs[i].img, VK_IMAGE_LAYOUT_GENERAL,
                                   (i == L4_IMG_EXPOSURE) ? &ones : &zero, 1, &rng);
        }
        vk->CmdFillBuffer(cb, c->scratch.buf, 0, VK_WHOLE_SIZE, 0u);
        VkBufferCopy cp = { 0, 0, L4_WEIGHTS_BYTES };
        vk->CmdCopyBuffer(cb, c->staging.buf, c->weights.buf, 1, &cp);
        l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        c->initialized = 1;
        c->need_reset = 1;
        c->spd_was_run = 0;
    }

    // One-time clear of zero-copy NPU scratch buffers so halo/padding bytes start at 0
    if (active_npu && !c->npu_scratch_inited) {
        l4_ownership(c, cb, 0, 0);
        l4_ownership(c, cb, 1, 0);
        vk->CmdFillBuffer(cb, c->npu_scratch_buf[0], 0, VK_WHOLE_SIZE, 0u);
        vk->CmdFillBuffer(cb, c->npu_scratch_buf[1], 0, VK_WHOLE_SIZE, 0u);
        l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        c->npu_scratch_inited = 1;
    }

    // Transition game inputs -> SHADER_READ_ONLY_OPTIMAL
    if (c_old != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        l4_img_bar_asp(vk, cb, color_img, VK_IMAGE_ASPECT_COLOR_BIT, c_old, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    if (d_old != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        l4_img_bar_asp(vk, cb, depth_img, dep_asp, d_old, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    if (m_old != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        l4_img_bar_asp(vk, cb, motion_img, VK_IMAGE_ASPECT_COLOR_BIT, m_old, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    if (direct_out) {
        l4_img_bar_asp(vk, cb, out_img, VK_IMAGE_ASPECT_COLOR_BIT, o_old, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    }

    // Only the colour-only game hook can drop history and overlap jobs.
    int overlap = f4_can_overlap(c->async, c->small, active_npu, c->npu_ahb_staging) &&
                  (frame->flags & WLFSR4_FLAG_COLOR_ONLY);
    c->last_overlap = overlap;
    c->last_direct = direct_out;
    int prev_ready = 0, gpu_previous = 0;
    int previous = (int)((c->npu_frame_idx & 1u) ^ 1u);
    if (active_npu && c->npu_slot_submitted[previous]) {
        uint64_t before = l4_us();
        pthread_mutex_lock(&c->npu_mu);
        if (!overlap) {
            struct timespec dl;
            clock_gettime(CLOCK_MONOTONIC, &dl);
            dl.tv_nsec += (frame->flags & WLFSR4_FLAG_COLOR_ONLY) ? 12000000L : 2000000L;
            if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
            while (!c->npu_late && !c->results[previous].done && !c->npu_stop) {
                if (pthread_cond_clockwait(&c->npu_done_cv, &c->npu_mu, CLOCK_MONOTONIC, &dl)) break;
            }
        }
        F4Slot result = c->results[previous], reuse = c->results[previous ^ 1];
        pthread_mutex_unlock(&c->npu_mu);
        uint64_t wait = l4_us() - before;
        c->diag_cpu_wait_us += wait;
        c->total_wait_us += wait;
        F4Result state;
        if (overlap) {
            state = f4_overlap(result, c->npu_frame_idx, reuse, c->npu_slot_submitted[previous ^ 1]);
            c->npu_late = 0;
        } else {
            state = f4_collect(result, c->npu_frame_idx, &c->npu_late);
        }
        int paired = !c->need_reset && !(frame->flags & WLFSR4_FLAG_RESET) &&
            c->npu_slot_meta_valid[previous] && c->npu_color_copy[previous].view &&
            c->npu_slot_rw[previous] == rw && c->npu_slot_rh[previous] == rh;
        if (state == F4_ERROR) {
            snprintf(c->npu_fail_reason, sizeof c->npu_fail_reason, "inference failed");
            __atomic_store_n(&c->npu_init_state, -1, __ATOMIC_RELEASE);
            active_npu = 0;
            c->need_reset = 1;
        } else if (state == F4_BUSY || state == F4_DISCARD) {
            // A late result still owns its tensors. Use the independent GPU copy
            // of N-1 when queuing N, or we would show N twice if it finishes.
            gpu_previous = overlap && paired && state == F4_DISCARD;
            if (state == F4_BUSY) c->skipped++;
            else c->missed++;
            c->npu_slot_meta_valid[previous] = 0;
            c->need_reset = 1;
            active_npu = state == F4_DISCARD;
        } else {
            c->last_htp_us = result.us;
            prev_ready = paired;
        }
    }

    if (active_npu && !l4_ensure_color_copy(c, cb, c->npu_frame_idx & 1u, color_fmt, rw, rh)) {
        snprintf(c->npu_fail_reason, sizeof c->npu_fail_reason, "color history");
        __atomic_store_n(&c->npu_init_state, -1, __ATOMIC_RELEASE);
        active_npu = prev_ready = 0;
        c->need_reset = 1;
    }

    // Build OptimizedConstants (104 B) & SPD constants (32 B)
    int do_reset = c->need_reset || ((frame->flags & WLFSR4_FLAG_RESET) != 0);
    c->need_reset = 0;

    int disp_res_mv = (frame->flags & WLFSR4_FLAG_DISPLAY_RES_MV) != 0;
    float mv_w = (float)(disp_res_mv ? ow : rw);
    float mv_h = (float)(disp_res_mv ? oh : rh);
    float mvsx = (frame->mv_scale_x != 0.0f ? frame->mv_scale_x : 1.0f) / mv_w;
    float mvsy = (frame->mv_scale_y != 0.0f ? frame->mv_scale_y : 1.0f) / mv_h;

    float jcx = 0.0f, jcy = 0.0f;
    if ((frame->flags & WLFSR4_FLAG_MV_JITTERED) && c->have_prev_j && !do_reset) {
        jcx = (c->prev_jx - frame->jitter_x) / (float)rw;
        jcy = (c->prev_jy - frame->jitter_y) / (float)rh;
    }
    c->prev_jx = frame->jitter_x;
    c->prev_jy = frame->jitter_y;
    c->have_prev_j = 1;

    float pe = (isfinite(frame->pre_exposure) && frame->pre_exposure > 1e-4f) ? frame->pre_exposure : 1.0f;
    float sh = sharpness;
    if (!isfinite(sh) || sh < 0.0f) sh = (isfinite(frame->sharpness) && frame->sharpness > 0.01f) ? frame->sharpness : 0.55f;
    if (sh > 1.0f) sh = 1.0f;

    // Tier 1.2: Skip 0010.spv Auto-Exposure SPD when the game supplies ExposureTexture,
    // explicit pre_exposure, or LDR input (saving ~0.2-0.3 ms GPU every frame!),
    // UNLESS per-game compatibility quirks explicitly force Auto-Exposure ON.
    int force_auto_exp = (frame->flags & WLFSR4_FLAG_AUTO_EXPOSURE) != 0u;
    int have_ext_exp  = !force_auto_exp && (exp_img != VK_NULL_HANDLE && exp_fmt != VK_FORMAT_UNDEFINED);
    int is_hdr        = (frame->flags & WLFSR4_FLAG_HDR) != 0u;
    int has_custom_pe = (isfinite(frame->pre_exposure) && frame->pre_exposure > 1e-4f && fabsf(frame->pre_exposure - 1.0f) > 1e-3f);
    int run_spd       = force_auto_exp || !(have_ext_exp || !is_hdr || has_custom_pe);

    if (have_ext_exp) {
        // Shift previous exposure (0,0)->(1,0) and copy current game ExposureTexture -> (0,0)
        l4_img_bar_asp(vk, cb, exp_img, VK_IMAGE_ASPECT_COLOR_BIT, e_old, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        if (!do_reset) {
            l4_img_bar_asp(vk, cb, c->imgs[L4_IMG_EXPOSURE].img, VK_IMAGE_ASPECT_COLOR_BIT,
                           VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
            VkImageCopy shift = {
                .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .srcOffset = { 0, 0, 0 },
                .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .dstOffset = { 1, 0, 0 },
                .extent = { 1, 1, 1 },
            };
            vk->CmdCopyImage(cb, c->imgs[L4_IMG_EXPOSURE].img, VK_IMAGE_LAYOUT_GENERAL,
                             c->imgs[L4_IMG_EXPOSURE].img, VK_IMAGE_LAYOUT_GENERAL, 1, &shift);
        }
        VkImageBlit eblit = {
            .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .srcOffsets = { {0, 0, 0}, {1, 1, 1} },
            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .dstOffsets = { {0, 0, 0}, { do_reset ? 2 : 1, 1, 1 } },
        };
        vk->CmdBlitImage(cb, exp_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         c->imgs[L4_IMG_EXPOSURE].img, VK_IMAGE_LAYOUT_GENERAL, 1, &eblit, VK_FILTER_NEAREST);
        l4_img_bar_asp(vk, cb, exp_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e_old,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
        l4_img_bar_asp(vk, cb, c->imgs[L4_IMG_EXPOSURE].img, VK_IMAGE_ASPECT_COLOR_BIT,
                       VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        c->spd_was_run = 1;
        if (!c->skip_spd_logged) {
            c->skip_spd_logged = 1;
            L4_LOGI("Tier 1.2 active: skipped 0010.spv SPD using game ExposureTexture");
        }
    } else if (!run_spd) {
        if (c->spd_was_run) {
            VkClearColorValue ones = { .float32 = { 1.0f, 1.0f, 1.0f, 1.0f } };
            VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vk->CmdClearColorImage(cb, c->imgs[L4_IMG_EXPOSURE].img, VK_IMAGE_LAYOUT_GENERAL, &ones, 1, &rng);
            l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
            c->spd_was_run = 0;
        }
        if (!c->skip_spd_logged) {
            c->skip_spd_logged = 1;
            L4_LOGI("Tier 1.2 active: skipped 0010.spv SPD (hdr=%d pre_exp=%.3f)", is_hdr, pe);
        }
    } else {
        c->spd_was_run = 1;
    }

    L4OptConsts k;
    memset(&k, 0, sizeof k);
    k.inv_size[0] = 1.0f / (float)c->layout.w; k.inv_size[1] = 1.0f / (float)c->layout.h;
    k.scale[0] = (float)c->layout.w / (float)rw; k.scale[1] = (float)c->layout.h / (float)rh;
    k.inv_scale[0] = 1.0f / k.scale[0]; k.inv_scale[1] = 1.0f / k.scale[1];
    k.jitter[0] = frame->jitter_x; k.jitter[1] = frame->jitter_y;
    k.mv_scale[0] = mvsx; k.mv_scale[1] = mvsy;
    k.tex_size[0] = (float)c->layout.w; k.tex_size[1] = (float)c->layout.h;
    k.max_render_size[0] = (float)rw; k.max_render_size[1] = (float)rh;
    k.motion_vector_jitter_cancellation[0] = jcx;
    k.motion_vector_jitter_cancellation[1] = jcy;
    k.width = c->layout.w; k.height = c->layout.h;
    // Reset the shader's reprojection only. Keep sequence checks and the
    // paired previous colour/HTP output independent of temporal accumulation.
    k.reset = (do_reset || (frame->flags & WLFSR4_FLAG_COLOR_ONLY)) ? 1u : 0u;
    k.width_lr = rw; k.height_lr = rh;
    k.pre_exposure = pe;
    k.previous_pre_exposure = (do_reset || c->prev_exposure <= 0.0f) ? pe : c->prev_exposure;
    // CRITICAL: 0013.spv (K2) skips inverse Mu-Law de-log when rcas_enabled != 0, leaving raw log-space (grey filter)!
    // Always keep rcas_enabled = 0 so 0013.spv converts Mu-Law back to true linear HDR RGB.
    k.rcas_enabled = 0u;
    k.rcas_sharpness = 0.0f;
    (void)sh;
    c->prev_exposure = pe;

    uint32_t gx = (rw + 63u) / 64u, gy = (rh + 63u) / 64u;
    uint32_t mips = (uint32_t)floor(log2((double)(rw > rh ? rw : rh)));
    if (mips > 12u) mips = 12u;
    L4SpdConsts spd = { mips, gx * gy, {0u, 0u}, {1.0f / (float)rw, 1.0f / (float)rh}, pe, 0.0f };

    uint8_t *ub = c->ubo.mapped + (VkDeviceSize)(slot * L4_PASSES) * c->ubo_stride;
    memcpy(ub + 0u * c->ubo_stride, &spd, sizeof spd);
    memcpy(ub + 1u * c->ubo_stride, &k, sizeof k);
    memcpy(ub + 10u * c->ubo_stride, &k, sizeof k);

    int wrote_out = 0;
    if (active_npu) {
        int cur = (int)(c->npu_frame_idx & 1u);
        int prev = cur ^ 1;
        uint32_t seq = ++c->npu_frame_idx;
        l4_ownership(c, cb, cur, 0);
        if (prev_ready && c->npu_color_copy[prev].view) {
            c->consumed++;
            l4_ownership(c, cb, prev, 0);
            uint32_t pslot = slot + 1u;
            uint8_t *pub = c->ubo.mapped + (VkDeviceSize)(pslot * L4_PASSES) * c->ubo_stride;
            memcpy(pub + 10u * c->ubo_stride, &c->npu_prev_c[prev], sizeof(L4OptConsts));
            l4_write_sets(c, pslot, c->npu_scratch_buf[prev], vcol, vdep, vmv, vout_target,
                          c->npu_color_copy[prev].view, VK_IMAGE_LAYOUT_GENERAL, (1u << 10));

            // K1 reads both the host's HTP result and the previous GPU copy of the input.
            l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            l4_run_pass(c, cb, c->pipe[10], 10u, pslot, c->npu_slot_rw[prev], c->npu_slot_rh[prev], 0);
            l4_run_pass(c, cb, c->pipe_k2,  10u, pslot, c->npu_slot_rw[prev], c->npu_slot_rh[prev], 1);
            wrote_out = 1;
        }

        // 2. Run prepass(N) directly into npu_scratch_buf[cur]+0 (NO 0001.spv, NO pack!) + save color_copy[cur]
        uint32_t pre_mask = (run_spd ? (1u << 0) : 0u) | (1u << 1);
        l4_write_sets(c, slot, c->npu_scratch_buf[cur], vcol, vdep, vmv, vout_target,
                      vcol, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, pre_mask);
        l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        if (run_spd) l4_run_pass(c, cb, c->pipe[0], 0u, slot, rw, rh, 0);
        l4_run_pass(c, cb, c->pipe[1], 1u, slot, rw, rh, run_spd ? 1 : 0);

        if (c->released[cur]) {
            l4_ownership(c, cb, cur, 1);
            vk->CmdSetEvent(cb, c->released[cur], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        } else {
            l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            vk->CmdFillBuffer(cb, c->npu_retire_buf.buf, (VkDeviceSize)cur * 4u, 4u, seq);
            l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                       VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT);
        }

        // Save frame N's native color for next frame's K1/K2
        {
            l4_img_bar_asp(vk, cb, color_img, VK_IMAGE_ASPECT_COLOR_BIT,
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            VkImageCopy ic = {
                .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .extent = { rw, rh, 1 },
            };
            vk->CmdCopyImage(cb, color_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             c->npu_color_copy[cur].img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
            l4_img_bar_asp(vk, cb, color_img, VK_IMAGE_ASPECT_COLOR_BIT,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
        }
        c->npu_prev_c[cur] = k;
        c->npu_slot_rw[cur] = rw;
        c->npu_slot_rh[cur] = rh;
        c->npu_slot_meta_valid[cur] = 1;

        pthread_mutex_lock(&c->npu_mu);
        c->submitted++;
        c->npu_slot_submitted[cur] = 1;
        c->results[cur] = (F4Slot){.seq = seq};
        {
            uint32_t qi = c->npu_q_tail & 3u;
            c->npu_q_slot[qi] = cur;
            c->npu_q_seq[qi] = seq;
            c->npu_q_tail++;
        }
        pthread_cond_signal(&c->npu_cv);
        pthread_mutex_unlock(&c->npu_mu);

        if (!wrote_out) {
            // Warmup uses the current colour. A missed overlapping job uses its saved colour.
            // In either case the GPU must never touch tensors still owned by HTP.
            VkImageView source = gpu_previous ? c->npu_color_copy[prev].view : vcol;
            VkImageLayout layout = gpu_previous ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            const L4OptConsts *params = gpu_previous ? &c->npu_prev_c[prev] : &k;
            if (gpu_previous)
                l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
            uint32_t wslot = slot + 1u;
            uint8_t *wub = c->ubo.mapped + (VkDeviceSize)(wslot * L4_PASSES) * c->ubo_stride;
            memcpy(wub + 1u * c->ubo_stride, params, sizeof k);
            memcpy(wub + 10u * c->ubo_stride, params, sizeof k);
            l4_write_sets(c, wslot, c->scratch.buf, source, vdep, vmv, vout_target,
                          source, layout, ~0u & ~1u);
            for (uint32_t p = 1u; p <= 10u; p++) l4_run_pass(c, cb, c->pipe[p], p, wslot, rw, rh, 1);
            l4_run_pass(c, cb, c->pipe_k2, 10u, wslot, rw, rh, 1);
            wrote_out = 1;
        }
        if (out_used_npu) *out_used_npu = prev_ready;
    } else {
        // ---- FSR 4.1.2 Lite INT8 GPU (PURE ADRENO DP4a — Tier 1.1 direct-out + Tier 1.2 SPD skip + wave64/128!) ----
        c->npu_slot_meta_valid[0] = 0;
        c->npu_slot_meta_valid[1] = 0;
        uint32_t gpu_mask = run_spd ? ~0u : (~0u & ~1u);
        l4_write_sets(c, slot, c->scratch.buf, vcol, vdep, vmv, vout_target,
                      vcol, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, gpu_mask);
        l4_mem_bar(vk, cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        uint32_t p0 = run_spd ? 0u : 1u;
        const char *dbg_np = getenv("DM_VK_FSR4_PASSES");   // debug: run only the first N passes (bisecting a GPU hang)
        uint32_t np = dbg_np ? (uint32_t)atoi(dbg_np) : L4_PASSES + 1u;
        const char *dbg_only = getenv("DM_VK_FSR4_ONLY");   // debug: bit mask of the passes to run (bit 11 = the last pass)
        uint32_t only = dbg_only ? (uint32_t)strtoul(dbg_only, NULL, 0) : ~0u;
        for (uint32_t p = p0; p < L4_PASSES && p < np; p++) {
            if (!((only >> p) & 1u)) continue;
            l4_run_pass(c, cb, c->pipe[p], p, slot, rw, rh, (p == p0) ? 0 : 1);
        }
        if (np > L4_PASSES && ((only >> 11) & 1u)) l4_run_pass(c, cb, c->pipe_k2, 10u, slot, rw, rh, 1);
        wrote_out = 1;
    }

    // Transition game output back to o_old (or blit from L4_IMG_OUT when direct_out wasn't eligible)
    if (direct_out) {  // restore the layout even when the game will produce the output
        l4_img_bar_asp(vk, cb, out_img, VK_IMAGE_ASPECT_COLOR_BIT,
                       VK_IMAGE_LAYOUT_GENERAL, o_old,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    } else if (wrote_out) {
        l4_img_bar_asp(vk, cb, c->imgs[L4_IMG_OUT].img, VK_IMAGE_ASPECT_COLOR_BIT,
                       VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        l4_img_bar_asp(vk, cb, out_img, VK_IMAGE_ASPECT_COLOR_BIT,
                       o_old, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageBlit blit = {
            .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .srcOffsets = { {0, 0, 0}, {(int32_t)c->layout.w, (int32_t)c->layout.h, 1} },
            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .dstOffsets = { {0, 0, 0}, {(int32_t)ow, (int32_t)oh, 1} },
        };
        VkFilter filt = (ow == c->layout.w && oh == c->layout.h) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        vk->CmdBlitImage(cb, c->imgs[L4_IMG_OUT].img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         out_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filt);
        l4_img_bar_asp(vk, cb, c->imgs[L4_IMG_OUT].img, VK_IMAGE_ASPECT_COLOR_BIT,
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        l4_img_bar_asp(vk, cb, out_img, VK_IMAGE_ASPECT_COLOR_BIT,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, o_old,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    }

    // Restore game input layouts
    if (c_old != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        l4_img_bar_asp(vk, cb, color_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, c_old,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    }
    if (d_old != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        l4_img_bar_asp(vk, cb, depth_img, dep_asp, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, d_old,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    }
    if (m_old != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        l4_img_bar_asp(vk, cb, motion_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, m_old,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    }

    wl_gpu_timer_end(&c->timer, vk, cb, tslot);

    c->dispatches++;
#ifdef WL_FSR4_DIAG
    if (active_npu) {
        if (c->diag_frames == 0u) {
            struct timespec dts;
            clock_gettime(CLOCK_MONOTONIC, &dts);
            c->diag_t0_ns = (int64_t)dts.tv_sec * 1000000000LL + (int64_t)dts.tv_nsec;
        }
        c->diag_frames++;
        c->diag_htp_us += c->last_htp_us;
        c->diag_gpu_us += c->timer.last_us;
        if (c->diag_frames >= 120u) {
            struct timespec dts;
            clock_gettime(CLOCK_MONOTONIC, &dts);
            int64_t dt_ns = ((int64_t)dts.tv_sec * 1000000000LL + (int64_t)dts.tv_nsec) - c->diag_t0_ns;
            double fps = (dt_ns > 0) ? ((double)c->diag_frames * 1e9 / (double)dt_ns) : 0.0;
            L4_LOGI("DIAG(async,stg=%d,dir=%d,%ux%u->%ux%u): fps=%.1f cpuWait=%.2fms htp=%.2fms gpuUp=%.2fms",
                    c->npu_ahb_staging, direct_out, rw, rh, ow, oh, fps,
                    (double)c->diag_cpu_wait_us / (1000.0 * c->diag_frames),
                    (double)c->diag_htp_us / (1000.0 * c->diag_frames),
                    (double)c->diag_gpu_us / (1000.0 * c->diag_frames));
            c->diag_frames = 0u;
            c->diag_cpu_wait_us = 0u;
            c->diag_htp_us = 0u;
            c->diag_gpu_us = 0u;
        }
    }
#endif
    if (out_gpu_us) *out_gpu_us = c->timer.last_us;
    if (out_htp_us) *out_htp_us = prev_ready ? c->last_htp_us : 0u;
    if (out_dispatches) *out_dispatches = c->dispatches;
    if (out_reason) {
        if (prev_ready) *out_reason = "ok_fsr412_lite_npu_async";
        else if (c->npu_late) *out_reason = "gpu_while_npu_late";
        else if (use_npu) *out_reason = "gpu_while_npu_pending";
        else *out_reason = "ok_fsr412_lite_gpu";
    }
    return wrote_out ? 2 : active_npu ? 1 : 0;
}

void wl_fsr412_lite_stats(const WlFsr412Lite *c, char *out, size_t size) {
    snprintf(out, size, "target %u direct %d memory %s overlap %d submitted %u consumed %u missed %u skipped %u collect_us %llu copy_us %llu",
             c->layout.h, c->last_direct, !c->npu_vk_bound ? "unbound" : c->npu_ahb_staging ? "staged" : "shared",
             c->last_overlap, c->submitted, c->consumed, c->missed, c->skipped,
             (unsigned long long)c->total_wait_us, (unsigned long long)c->copy_us);
}

void wl_fsr412_lite_destroy(WlFsr412Lite *c) {
    if (!c) return;
    const WlVkDispatch *vk = &c->vk;
    if (c->npu_thr_started) {
        pthread_mutex_lock(&c->npu_mu);
        c->npu_stop = 1;
        pthread_cond_broadcast(&c->npu_cv);
        pthread_cond_broadcast(&c->npu_done_cv);
        pthread_mutex_unlock(&c->npu_mu);
        pthread_join(c->npu_thr, NULL);
    }
    if (c->npu_init_started) {
        pthread_join(c->npu_init_thr, NULL);
    }
    l4_free_npu_scratch(c);
    if (c->npu_qnn) wl_fsr4_qnn_free(c->npu_qnn);
    l4_free_buf(vk, &c->npu_retire_buf);
    l4_free_img(vk, &c->npu_color_copy[0]);
    l4_free_img(vk, &c->npu_color_copy[1]);

    wl_gpu_timer_destroy(&c->timer, vk);
    for (int i = 0; i < c->vcache_n; i++) {
        if (c->vcache[i].view) vk->DestroyImageView(vk->device, c->vcache[i].view, NULL);
    }
    if (c->dpool) vk->DestroyDescriptorPool(vk->device, c->dpool, NULL);
    l4_free_buf(vk, &c->scratch);
    l4_free_buf(vk, &c->weights);
    l4_free_buf(vk, &c->staging);
    l4_free_buf(vk, &c->ubo);
    for (int i = 0; i < L4_IMG_COUNT; i++) l4_free_img(vk, &c->imgs[i]);
    if (c->pipe_k2) vk->DestroyPipeline(vk->device, c->pipe_k2, NULL);
    for (uint32_t i = 0; i < L4_PASSES; i++) {
        if (c->pipe[i]) vk->DestroyPipeline(vk->device, c->pipe[i], NULL);
        if (c->pl[i]) vk->DestroyPipelineLayout(vk->device, c->pl[i], NULL);
        if (c->dsl[i]) vk->DestroyDescriptorSetLayout(vk->device, c->dsl[i], NULL);
    }
    if (c->sampler) vk->DestroySampler(vk->device, c->sampler, NULL);
    pthread_mutex_destroy(&c->npu_mu);
    pthread_cond_destroy(&c->npu_cv);
    pthread_cond_destroy(&c->npu_done_cv);
    free(c);
}
