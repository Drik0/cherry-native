// SPDX-License-Identifier: MIT
// Clean-room Vulkan + Qualcomm QNN HTP integration for FSR 4.0.2 ML frame generation.
// Replay captures pre-UI colour and dilates actual game motion against depth.
// Present submits the two tensor exchanges and a final blend on the same queue.
#include "vka_mlfg.h"
#if VKA_MLFG
#include "vka_fsr4_qnn.h"
#include "vka_fsr4_fg_spv.h"
#include "vka_fsr4_fg_hud.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    F4FG_W8 = 240u, F4FG_H8 = 135u, F4FG_H8_PAD = 144u,
    F4FG_W4 = 480u, F4FG_H4 = 270u, F4FG_H4_PAD = 272u,
    F4FG_S2_W = 960u, F4FG_S2_H = 540u,
    F4FG_DEPTH_BYTES = F4FG_S2_W * F4FG_S2_H * 4u,   // 2,073,600 B per uint32 depth buffer
};

enum {
    P_S1_PRE = 0,
    P_S1_UNPACK,
    P_S2_DILATE,
    P_S2_SPLAT_D,
    P_S2_SPLAT_M,
    P_S3_PRE,
    P_S3_UNPACK,
    P_S3_BLEND,
    P_HUD,
    P_COUNT
};

typedef struct {
    VkImage img;
    VkDeviceMemory mem;
    VkImageView view;
    uint32_t w, h;
    VkFormat fmt;
} f4fg_img;

typedef struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    VkDeviceSize size;
} f4fg_buf;

typedef struct {
    VkDescriptorSetLayout dsl;
    VkPipelineLayout lay;
    VkPipeline pipe;
} f4fg_pipe;


enum { WIDTH = 1920, HEIGHT = 1080, SLOTS = 3, ROWS = 16 };

// Sample complete scanlines at fixed offsets. The transfer finishes with
// stage 1 preparation, before the host lets the HTP consume either tensor.
typedef struct {
    uint8_t clean[ROWS][WIDTH][4], real[ROWS][WIDTH][4];
    uint16_t motion[ROWS][F4FG_S2_W][4];
    uint32_t depth[ROWS][F4FG_S2_W];
} probes;

typedef struct {
    f4fg_img clean, mv;
    f4fg_buf depth;
    VkImage window;
    uint64_t serial, fence, filled_ns, sequence, frame, net;
    uint32_t flags, iw, ih;
    float mx, my;
    int mode;
    VkFormat fmt;
    enum { FREE_SLOT, RECORDING, SUBMITTED, SEALED, PINNED } state;
} capture;

// Only replay and present fill change the producer. The consumer pins slots
// until the last command reading them is queued. Even a discarded submission
// must be committed or abandoned before its allocations can be retired.
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int watching;
static struct {
    int ready, candidate;
    unsigned evals;
    uint64_t sequence;
    capture *producer;
} C;

static struct {
    int state;
    char unavail_reason[160];
    vka_fsr4_qnn_fg *qnn;
    f4fg_buf zc_buf, probe_buf;
    probes *probe;
    VkSampler lin, near;
    f4fg_pipe p[P_COUNT];
    f4fg_img flow_img, mv_0to1, mv_0to05, mv_1to05, w_img;
    f4fg_buf f0_d, mid0_d, mid1_d;
    capture slots[SLOTS], *prev;
    vka_img *out, *real;
    VkImageView out_view, real_view;
    VkCommandPool pool;
    VkCommandBuffer cb, splat, final;
    VkFence done;
    uint8_t prev_rgb[ROWS][WIDTH][4];
    double interval;
    uint64_t generated;
} G;

static uint32_t div_up(uint32_t v, uint32_t d) { return (v + d - 1u) / d; }

static int img_make(uint32_t w, uint32_t h, VkFormat fmt, f4fg_img *o) {
    memset(o, 0, sizeof *o);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageCreateInfo ci = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
        .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vk.vkCreateImage(V.dev, &ci, NULL, &o->img) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    vk.vkGetImageMemoryRequirements(V.dev, o->img, &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (mt == UINT32_MAX) { vk.vkDestroyImage(V.dev, o->img, NULL); memset(o, 0, sizeof *o); return 0; }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    if (vk.vkAllocateMemory(V.dev, &ai, NULL, &o->mem) != VK_SUCCESS ||
        vk.vkBindImageMemory(V.dev, o->img, o->mem, 0) != VK_SUCCESS) {
        if (o->mem) vk.vkFreeMemory(V.dev, o->mem, NULL);
        vk.vkDestroyImage(V.dev, o->img, NULL);
        memset(o, 0, sizeof *o);
        return 0;
    }
    VkImageViewCreateInfo vi = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = o->img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    if (vk.vkCreateImageView(V.dev, &vi, NULL, &o->view) != VK_SUCCESS) {
        vk.vkDestroyImage(V.dev, o->img, NULL);
        vk.vkFreeMemory(V.dev, o->mem, NULL);
        memset(o, 0, sizeof *o);
        return 0;
    }
    o->w = w; o->h = h; o->fmt = fmt;
    return 1;
}

static void img_free(f4fg_img *o) {
    if (o->view) vk.vkDestroyImageView(V.dev, o->view, NULL);
    if (o->img) vk.vkDestroyImage(V.dev, o->img, NULL);
    if (o->mem) vk.vkFreeMemory(V.dev, o->mem, NULL);
    memset(o, 0, sizeof *o);
}

static int buf_make(VkDeviceSize sz, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties, f4fg_buf *o) {
    memset(o, 0, sizeof *o);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &o->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    vk.vkGetBufferMemoryRequirements(V.dev, o->buf, &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, properties, 0);
    if (mt == UINT32_MAX) { vk.vkDestroyBuffer(V.dev, o->buf, NULL); memset(o, 0, sizeof *o); return 0; }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    if (vk.vkAllocateMemory(V.dev, &ai, NULL, &o->mem) != VK_SUCCESS ||
        vk.vkBindBufferMemory(V.dev, o->buf, o->mem, 0) != VK_SUCCESS) {
        if (o->mem) vk.vkFreeMemory(V.dev, o->mem, NULL);
        vk.vkDestroyBuffer(V.dev, o->buf, NULL);
        memset(o, 0, sizeof *o);
        return 0;
    }
    o->size = sz;
    return 1;
}

static void buf_free(f4fg_buf *o) {
    if (o->buf) vk.vkDestroyBuffer(V.dev, o->buf, NULL);
    if (o->mem) vk.vkFreeMemory(V.dev, o->mem, NULL);
    memset(o, 0, sizeof *o);
}

static vka_img *out_new(VkExtent2D e, int idx, VkImageView *view) {
    vka_img *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->serial = 0xF6480000ull + (uint64_t)idx;
    im->refs = 1; im->inited = 1; im->gpu_owned = 1;
    im->f = (vka_fmt){VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, 0, 0, 4, 1, 1};
    im->d.target = NVN_TEXTURE_TARGET_2D;
    im->d.width = e.width; im->d.height = e.height;
    im->usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    im->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    im->w = e.width; im->h = e.height;
    im->depth = im->layers = im->levels = im->samples = 1;
    VkImageCreateInfo ci = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = im->f.vk,
        .extent = {e.width, e.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = im->usage,
    };
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    VkMemoryRequirements mr = {0};
    if (!r) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
        .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0),
    };
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    // Present owns these allocations independently of the replay image arena.
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &im->m.dm);
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->m.dm, 0);
    VkImageViewCreateInfo vi = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = im->f.vk, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, view);
    if (r) { VRED("FSR4 FG: output image %ux%u: %d", e.width, e.height, r); *view = VK_NULL_HANDLE; vka_tex_drop(im); return NULL; }
    return im;
}

static int pipe_make(f4fg_pipe *p, const uint32_t *code, size_t code_bytes,
                     const VkDescriptorType *types, uint32_t nbind, uint32_t push_bytes) {
    memset(p, 0, sizeof *p);
    VkDescriptorSetLayoutBinding b[8];
    for (uint32_t i = 0; i < nbind; i++) {
        b[i] = (VkDescriptorSetLayoutBinding){i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    }
    VkDescriptorSetLayoutCreateInfo dl = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
        .bindingCount = nbind, .pBindings = b,
    };
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &p->dsl);
    VkPipelineLayoutCreateInfo li = {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &p->dsl,
        .pushConstantRangeCount = push_bytes ? 1u : 0u, .pPushConstantRanges = push_bytes ? &pc : NULL,
    };
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &p->lay);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = code_bytes, .pCode = code};
    VkShaderModule mod = VK_NULL_HANDLE;
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &mod);
    VkComputePipelineCreateInfo ci = {
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"},
        .layout = p->lay,
    };
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p->pipe);
    if (mod) vk.vkDestroyShaderModule(V.dev, mod, NULL);
    return r == VK_SUCCESS;
}

static void pipe_free(f4fg_pipe *p) {
    if (p->pipe) vk.vkDestroyPipeline(V.dev, p->pipe, NULL);
    if (p->lay) vk.vkDestroyPipelineLayout(V.dev, p->lay, NULL);
    if (p->dsl) vk.vkDestroyDescriptorSetLayout(V.dev, p->dsl, NULL);
    memset(p, 0, sizeof *p);
}

static void img_to_general(VkCommandBuffer cb, VkImage img) {
    VkImageMemoryBarrier b = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}


// Neither present nor the NPU thread participates in replay's barrier profiler.
static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}

// Leave the entire imported BLOB with FOREIGN between exchanges, including
// when a cut rejects the pair after stage 1 preparation.
static void exchange(VkCommandBuffer cb, int acquire) {
    VkAccessFlags accesses = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    VkBufferMemoryBarrier b = {
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = acquire ? 0 : accesses, .dstAccessMask = acquire ? accesses : 0,
        .srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_FOREIGN_EXT : V.qf,
        .dstQueueFamilyIndex = acquire ? V.qf : VK_QUEUE_FAMILY_FOREIGN_EXT,
        .buffer = G.zc_buf.buf, .size = VKA_FSR4_FG_AHB_BYTES,
    };
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 1, &b, 0, NULL);
}

static void all_cleanup(void) {
    if (G.done) vk.vkDestroyFence(V.dev, G.done, NULL);
    if (G.pool) vk.vkDestroyCommandPool(V.dev, G.pool, NULL);
    for (int i = 0; i < P_COUNT; ++i) pipe_free(&G.p[i]);
    if (G.lin) vk.vkDestroySampler(V.dev, G.lin, NULL);
    if (G.near) vk.vkDestroySampler(V.dev, G.near, NULL);
    for (int i = 0; i < SLOTS; ++i) {
        img_free(&G.slots[i].clean);
        img_free(&G.slots[i].mv);
        buf_free(&G.slots[i].depth);
    }
    if (G.out_view) vk.vkDestroyImageView(V.dev, G.out_view, NULL);
    if (G.real_view) vk.vkDestroyImageView(V.dev, G.real_view, NULL);
    vka_tex_drop(G.out);
    vka_tex_drop(G.real);
    img_free(&G.flow_img);
    img_free(&G.mv_0to1);
    img_free(&G.mv_0to05);
    img_free(&G.mv_1to05);
    img_free(&G.w_img);
    buf_free(&G.f0_d);
    buf_free(&G.mid0_d);
    buf_free(&G.mid1_d);
    if (G.probe) vk.vkUnmapMemory(V.dev, G.probe_buf.mem);
    buf_free(&G.probe_buf);
    buf_free(&G.zc_buf);
    vka_fsr4_qnn_fg_free(G.qnn);
    memset(&G, 0, sizeof G);
}

// Cold model loading can take seconds. Only present touches opening and G.
// The job owns its arguments and result until present takes them or cancels.
typedef struct {
    char *dir;
    char power[32];
    vka_fsr4_qnn_fg *result;
    atomic_int done;
} GraphOpen;
static GraphOpen *opening;

static void drop_open(GraphOpen *job) {
    if (job->result) vka_fsr4_qnn_fg_free(job->result);
    free(job->dir);
    free(job);
}

static void *open_graph(void *p) {
    GraphOpen *job = p;
    job->result = vka_fsr4_qnn_fg_init(job->dir, job->power);
    // Whichever side finishes last has sole ownership.
    if (atomic_exchange(&job->done, 1)) drop_open(job);
    return NULL;
}

// 0 pending, 1 finished (including load failure).
static int poll_graph(void) {
    if (!opening) {
        const char *dir = getenv("DM_FSR4_DIR");
        if (!dir || !*dir) return 1;
        GraphOpen *job = calloc(1, sizeof *job);
        if (!job) return 1;
        atomic_init(&job->done, 0);
        job->dir = strdup(dir);
        strcpy(job->power, "turbo");
        vka_env_str("DM_VK_FSR4_POWER", job->power, sizeof job->power);
        pthread_t thread;
        if (!job->dir || pthread_create(&thread, NULL, open_graph, job)) {
            drop_open(job);
            return 1;
        }
        pthread_detach(thread);
        opening = job;
    }
    if (!atomic_load(&opening->done)) return 0;
    G.qnn = opening->result;
    opening->result = NULL;
    drop_open(opening);
    opening = NULL;
    return 1;
}

static int init_now(void) {
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_ahb = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)
        vk.vkGetDeviceProcAddr(V.dev, "vkGetAndroidHardwareBufferPropertiesANDROID");
    if (!V.fsr_ahb || !V.push_desc || !vk.vkCmdPushDescriptorSetKHR || !get_ahb) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "need AHB import, foreign ownership and push descriptors");
        return 0;
    }
    VkFormat fmts[2] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT};
    for (int i = 0; i < 2; i++) {
        VkFormatProperties fp;
        vk.vkGetPhysicalDeviceFormatProperties(V.pd, fmts[i], &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ||
            !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) {
            snprintf(G.unavail_reason, sizeof G.unavail_reason, "GPU lacks RGBA8 or RGBA16F storage/linear format support");
            return 0;
        }
    }
    if (!G.qnn) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "missing or incompatible graphs or HTP runtime");
        return 0;
    }

    struct AHardwareBuffer *ahb = (struct AHardwareBuffer *)vka_fsr4_qnn_fg_ahb(G.qnn);
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    if (!ahb || get_ahb(V.dev, ahb, &ap) != VK_SUCCESS || ap.allocationSize < VKA_FSR4_FG_AHB_BYTES) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "vkGetAndroidHardwareBufferPropertiesANDROID failed");
        return 0;
    }
    VkExternalMemoryBufferCreateInfo emb = {
        VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
    };
    VkBufferCreateInfo zbi = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &emb, .size = VKA_FSR4_FG_AHB_BYTES,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (vk.vkCreateBuffer(V.dev, &zbi, NULL, &G.zc_buf.buf) != VK_SUCCESS) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "zero-copy VkBuffer create failed");
        return 0;
    }
    VkMemoryRequirements mr;
    vk.vkGetBufferMemoryRequirements(V.dev, G.zc_buf.buf, &mr);
    uint32_t bits = ap.memoryTypeBits & mr.memoryTypeBits;
    uint32_t mt = vka_mem_type(bits, 0, 0);
    VkImportAndroidHardwareBufferInfoANDROID ia = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .buffer = ahb};
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ia, .allocationSize = ap.allocationSize, .memoryTypeIndex = mt};
    if (mr.size > ap.allocationSize || mt == UINT32_MAX || vk.vkAllocateMemory(V.dev, &mai, NULL, &G.zc_buf.mem) != VK_SUCCESS ||
        vk.vkBindBufferMemory(V.dev, G.zc_buf.buf, G.zc_buf.mem, 0) != VK_SUCCESS) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "zero-copy AHB import/bind failed");
        return 0;
    }
    G.zc_buf.size = VKA_FSR4_FG_AHB_BYTES;

    VkSamplerCreateInfo sli = {
        VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxAnisotropy = 1.0f,
    };
    VkSamplerCreateInfo sni = sli;
    sni.magFilter = VK_FILTER_NEAREST; sni.minFilter = VK_FILTER_NEAREST;
    if (vk.vkCreateSampler(V.dev, &sli, NULL, &G.lin) != VK_SUCCESS ||
        vk.vkCreateSampler(V.dev, &sni, NULL, &G.near) != VK_SUCCESS) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "sampler create failed");
        return 0;
    }

    static const VkDescriptorType t_s1_pre[]   = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    static const VkDescriptorType t_s1_unp[]   = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    static const VkDescriptorType t_s2_dil[]   = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    static const VkDescriptorType t_s2_sd[]    = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    static const VkDescriptorType t_s2_sm[]    = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    static const VkDescriptorType t_s3_pre[]   = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    static const VkDescriptorType t_s3_unp[]   = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    static const VkDescriptorType t_s3_blend[] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                  VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};

    static const VkDescriptorType t_hud[] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    int pok = pipe_make(&G.p[P_S1_PRE],     vka_fsr4_fg_s1_pre_spv,         sizeof vka_fsr4_fg_s1_pre_spv,         t_s1_pre,   3, 0) &&
              pipe_make(&G.p[P_S1_UNPACK],  vka_fsr4_fg_s1_unpack_spv,      sizeof vka_fsr4_fg_s1_unpack_spv,      t_s1_unp,   2, 0) &&
              pipe_make(&G.p[P_S2_DILATE],  vka_fsr4_fg_s2_dilate_spv,      sizeof vka_fsr4_fg_s2_dilate_spv,      t_s2_dil,   4, 32) &&
              pipe_make(&G.p[P_S2_SPLAT_D], vka_fsr4_fg_s2_splat_depth_spv, sizeof vka_fsr4_fg_s2_splat_depth_spv, t_s2_sd,    3, 8) &&
              pipe_make(&G.p[P_S2_SPLAT_M], vka_fsr4_fg_s2_splat_mv_spv,    sizeof vka_fsr4_fg_s2_splat_mv_spv,    t_s2_sm,    4, 8) &&
              pipe_make(&G.p[P_S3_PRE],     vka_fsr4_fg_s3_pre_spv,         sizeof vka_fsr4_fg_s3_pre_spv,         t_s3_pre,   6, 4) &&
              pipe_make(&G.p[P_S3_UNPACK],  vka_fsr4_fg_s3_unpack_spv,      sizeof vka_fsr4_fg_s3_unpack_spv,      t_s3_unp,   2, 0) &&
              pipe_make(&G.p[P_S3_BLEND],   vka_fsr4_fg_s3_blend_spv,       sizeof vka_fsr4_fg_s3_blend_spv,       t_s3_blend, 7, 12) &&
              pipe_make(&G.p[P_HUD],         vka_fsr4_fg_hud_spv,            sizeof vka_fsr4_fg_hud_spv,           t_hud,      3, 0);
    if (!pok) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "compute pipeline creation failed");
        return 0;
    }

    int rok = img_make(F4FG_W8, F4FG_H8, VK_FORMAT_R16G16B16A16_SFLOAT, &G.flow_img) &&
              img_make(F4FG_S2_W, F4FG_S2_H, VK_FORMAT_R16G16B16A16_SFLOAT, &G.mv_0to1) &&
              img_make(F4FG_S2_W, F4FG_S2_H, VK_FORMAT_R16G16B16A16_SFLOAT, &G.mv_0to05) &&
              img_make(F4FG_S2_W, F4FG_S2_H, VK_FORMAT_R16G16B16A16_SFLOAT, &G.mv_1to05) &&
              img_make(F4FG_W4, F4FG_H4, VK_FORMAT_R16G16B16A16_SFLOAT, &G.w_img) &&
              buf_make(F4FG_DEPTH_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &G.f0_d) &&
              buf_make(F4FG_DEPTH_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &G.mid0_d) &&
              buf_make(F4FG_DEPTH_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &G.mid1_d);
    for (int i = 0; rok && i < SLOTS; ++i) {
        capture *c = &G.slots[i];
        rok = img_make(WIDTH, HEIGHT, VK_FORMAT_R8G8B8A8_UNORM, &c->clean) &&
              img_make(F4FG_S2_W, F4FG_S2_H, VK_FORMAT_R16G16B16A16_SFLOAT, &c->mv) &&
              buf_make(F4FG_DEPTH_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &c->depth);
    }
    VkExtent2D e = {WIDTH, HEIGHT};
    void *mapped = NULL;
    if (!rok || !(G.out = out_new(e, 0, &G.out_view)) || !(G.real = out_new(e, 1, &G.real_view)) ||
        !buf_make(sizeof(probes), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &G.probe_buf) ||
        vk.vkMapMemory(V.dev, G.probe_buf.mem, 0, sizeof(probes), 0, &mapped) != VK_SUCCESS) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "working image/buffer allocation failed");
        return 0;
    }

    G.probe = mapped;
    VkCommandPoolCreateInfo pi = {
        VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf,
    };
    VkCommandBuffer cbs[3] = {0};
    VkResult r = vk.vkCreateCommandPool(V.dev, &pi, NULL, &G.pool);
    VkCommandBufferAllocateInfo cai = {
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = G.pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 3,
    };
    if (!r) r = vk.vkAllocateCommandBuffers(V.dev, &cai, cbs);
    G.cb = cbs[0]; G.splat = cbs[1]; G.final = cbs[2];
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (!r) r = vk.vkCreateFence(V.dev, &fi, NULL, &G.done);
    if (r) {
        snprintf(G.unavail_reason, sizeof G.unavail_reason, "command buffer/fence creation failed (%d)", r);
        return 0;
    }
    VLOG("FSR4 FG: ready, %u bytes shared", VKA_FSR4_FG_AHB_BYTES);
    return 1;
}

typedef struct {
    VkDescriptorImageInfo image;
    VkDescriptorBufferInfo buffer;
} binding;

static binding sampled(VkSampler sampler, VkImageView view) {
    return (binding){.image = {sampler, view, VK_IMAGE_LAYOUT_GENERAL}};
}

static binding storage(VkImageView view) { return sampled(VK_NULL_HANDLE, view); }

static binding buffer(VkBuffer buf, VkDeviceSize offset, VkDeviceSize size) {
    return (binding){.buffer = {buf, offset, size}};
}

static void dispatch(VkCommandBuffer cb, int pass, uint32_t w, uint32_t h, const void *pc, uint32_t size,
                     const binding *b, uint32_t count) {
    const f4fg_pipe *p = &G.p[pass];
    VkWriteDescriptorSet wr[8];
    for (uint32_t i = 0; i < count; ++i) {
        wr[i] = (VkWriteDescriptorSet){
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1,
            .descriptorType = b[i].buffer.buffer ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER :
                              b[i].image.sampler ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = &b[i].image, .pBufferInfo = &b[i].buffer,
        };
    }
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->lay, 0, count, wr);
    if (size) vk.vkCmdPushConstants(cb, p->lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, size, pc);
    uint32_t local = pass == P_HUD ? 8 : 16;
    vk.vkCmdDispatch(cb, div_up(w, local), div_up(h, local), 1);
}

static int whole(const vka_img *im, uint32_t w, uint32_t h, VkImageUsageFlags use) {
    return im && im->img && !im->par && !im->base && !im->half && im->w == w && im->h == h &&
           im->depth == 1 && im->layers == 1 && im->samples == 1 && (im->usage & use) == use;
}

static int fresh(const vka_img *im, uint64_t frame) {
    return im->inited && im->gpu_owned && im->wr_frame == frame && im->gpu_first;
}

static int can_copy(VkFormat fmt) {
    if (fmt == VK_FORMAT_R8G8B8A8_UNORM) return 1;
    if (fmt != VK_FORMAT_B8G8R8A8_UNORM && fmt != VK_FORMAT_A8B8G8R8_UNORM_PACK32 &&
        fmt != VK_FORMAT_R16G16B16A16_SFLOAT && fmt != VK_FORMAT_B10G11R11_UFLOAT_PACK32) return 0;
    VkFormatProperties src, dst;
    vk.vkGetPhysicalDeviceFormatProperties(V.pd, fmt, &src);
    vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R8G8B8A8_UNORM, &dst);
    return (src.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) &&
           (dst.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
}

static void copy_color(VkCommandBuffer cb, const vka_img *src, VkImage dst) {
    VkImageSubresourceLayers color = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    img_to_general(cb, dst);
    if (src->f.vk == VK_FORMAT_R8G8B8A8_UNORM) {
        VkImageCopy r = {color, {0}, color, {0}, {WIDTH, HEIGHT, 1}};
        vk.vkCmdCopyImage(cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else {
        VkImageBlit r = {color, {{0}, {WIDTH, HEIGHT, 1}}, color, {{0}, {WIDTH, HEIGHT, 1}}};
        vk.vkCmdBlitImage(cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST);
    }
}

// An unrecognized or failed second evaluation invalidates the first too.
int vka_mlfg_eval(void) {
    if (!atomic_load(&watching)) return 0;
    pthread_mutex_lock(&mu);
    int first = ++C.evals == 1 && !C.producer;
    pthread_mutex_unlock(&mu);
    return first;
}

int vka_mlfg_capture(VkCommandBuffer cb, const p_dlss *op, vka_img *color, vka_img *clean,
                     vka_img *depth, vka_img *motion, int mode, uint64_t frame, uint64_t write_frame) {
    if (!cb || !op->net || op->reset || (op->flags & (1u | 4u)) || op->ow != WIDTH || op->oh != HEIGHT ||
        op->iw <= 0 || op->ih <= 0 || op->iw > WIDTH || op->ih > HEIGHT ||
        !whole(clean, WIDTH, HEIGHT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !whole(color, op->iw, op->ih, VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !whole(depth, op->iw, op->ih, VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !whole(motion, op->iw, op->ih, VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !(depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || motion->f.vk != VK_FORMAT_R16G16_SFLOAT ||
        clean->img == color->img || clean->img == motion->img || !fresh(color, write_frame) ||
        !fresh(motion, write_frame) || !fresh(depth, write_frame) || !can_copy(clean->f.vk)) return 0;
    for (int i = 0; i < 2; ++i)
        if (!isfinite(op->mv[i]) || !op->mv[i] || !isfinite(op->jitter[i]) || op->base[DLSS_COLOR][i] ||
            op->base[DLSS_DEPTH][i] || op->base[DLSS_MOTION][i] || op->base[DLSS_OUTPUT][i]) return 0;

    pthread_mutex_lock(&mu);
    C.candidate = 1;
    capture *c = NULL;
    if (C.ready && C.evals == 1 && !C.producer) {
        for (int i = 0; i < SLOTS; ++i) {
            capture *s = &G.slots[i];
            if (s->state == FREE_SLOT) { c = s; break; }
            if (s->state == SEALED && (!c || s->sequence < c->sequence)) c = s;
        }
    }
    if (c) {
        c->sequence = C.sequence;
        c->state = RECORDING;
        C.producer = c;
    }
    pthread_mutex_unlock(&mu);
    if (!c) return 0;

    VkImageView m = vka_view(motion, motion->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView z = vka_view(depth, depth->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1, NULL);
    if (!m || !z) { vka_mlfg_commit(0); return 0; }
    c->frame = frame; c->net = op->net; c->flags = op->flags; c->mode = mode; c->fmt = clean->f.vk;
    c->iw = op->iw; c->ih = op->ih; c->mx = op->mv[0]; c->my = op->mv[1];

    // Snapshot the game inputs directly into the working set. Later rendering
    // may overwrite any of the guest textures, including the upscaled colour.
    vka_barrier(cb);
    copy_color(cb, clean, c->clean.img);
    img_to_general(cb, c->mv.img);
    struct { uint32_t iw, ih, dw, dh; float mx, my; uint32_t has_depth, inverted; } pc = {
        c->iw, c->ih, c->iw, c->ih, c->mx, c->my, 1, !!(op->flags & 8u),
    };
    binding b[] = {sampled(G.near, m), sampled(G.near, z), storage(c->mv.view), buffer(c->depth.buf, 0, F4FG_DEPTH_BYTES)};
    dispatch(cb, P_S2_DILATE, F4FG_S2_W, F4FG_S2_H, &pc, sizeof pc, b, 4);
    vka_compute_push_invalidate();
    vka_dyn_invalidate();
    vka_img_read(clean);
    vka_barrier(cb);
    return 1;
}

void vka_mlfg_commit(uint64_t fence) {
    pthread_mutex_lock(&mu);
    capture *c = C.producer;
    if (c && c->state == RECORDING) {
        if (!fence || !C.ready || C.evals != 1 || c->sequence != C.sequence) {
            c->state = FREE_SLOT;
            C.producer = NULL;
        } else {
            c->fence = fence;
            c->state = SUBMITTED;
        }
    }
    pthread_mutex_unlock(&mu);
}

void vka_mlfg_present(vka_img *window, uint64_t serial, uint64_t fence, uint64_t filled_ns) {
    if (!atomic_load(&watching)) return;
    pthread_mutex_lock(&mu);
    capture *c = C.producer;
    ++C.sequence;
    // A newer fill may have reused a queued window before its turn to present.
    if (C.ready && window) {
        for (int i = 0; i < SLOTS; ++i) {
            capture *older = &G.slots[i];
            if (older->window != window->img) continue;
            if (older->state == SEALED) older->state = FREE_SLOT;
            if (older->state == PINNED) older->window = VK_NULL_HANDLE;
        }
    }
    if (c && c->state == SUBMITTED) {
        if (C.evals == 1 && window && serial && filled_ns && c->fence <= fence) {
            c->window = window->img;
            c->serial = serial;
            c->fence = fence;
            c->filled_ns = filled_ns;
            c->sequence = C.sequence;
            c->state = SEALED;
        } else c->state = FREE_SLOT;
        C.producer = NULL;
    }
    C.evals = 0;
    pthread_mutex_unlock(&mu);
}

// game_t is made from this very timestamp. A zero fence denotes ordered
// submission, but never removes the timestamp and image identity checks.
static capture *take(vka_img *window, uint64_t serial, uint64_t fence, double game_t) {
    capture *found = NULL;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < SLOTS; ++i) {
        capture *c = &G.slots[i];
        if (c->state != SEALED || c->filled_ns / 1e9 != game_t) continue;
        if (c->window == window->img && c->serial == serial && (!fence || fence == c->fence)) {
            c->state = PINNED;
            found = c;
        } else c->state = FREE_SLOT;
        break;
    }
    pthread_mutex_unlock(&mu);
    return found;
}

static void history(capture *keep) {
    pthread_mutex_lock(&mu);
    for (int i = 0; i < SLOTS; ++i) {
        capture *c = &G.slots[i];
        if (c != keep && c->state == PINNED) c->state = FREE_SLOT;
    }
    G.prev = keep;
    pthread_mutex_unlock(&mu);
}

static int consecutive(const capture *a, const capture *b) {
    return a && b->sequence == a->sequence + 1 && b->frame == a->frame + 1 &&
           b->fence > a->fence && b->filled_ns > a->filled_ns && b->filled_ns - a->filled_ns <= 100000000 &&
           b->net == a->net && b->mode == a->mode && b->flags == a->flags && b->fmt == a->fmt &&
           b->iw == a->iw && b->ih == a->ih && b->mx == a->mx && b->my == a->my;
}

static int begin(VkCommandBuffer cb) {
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vka_hung() || vk.vkResetCommandBuffer(cb, vka_cb_reset_flags()) || vk.vkBeginCommandBuffer(cb, &bi)) return 0;
    barrier(cb);
    return 1;
}

// The fill hook has already verified the replay submission is on this queue.
// No wait-before-signal on V.q. Only wait on the host for shared tensor access.
static int submit(VkCommandBuffer cb, int wait) {
    if (vk.vkEndCommandBuffer(cb) || (wait && vk.vkResetFences(V.dev, 1, &G.done))) return 0;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    pthread_mutex_lock(&V.qmu);
    VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, wait ? G.done : VK_NULL_HANDLE);
    pthread_mutex_unlock(&V.qmu);
    if (!r && wait) r = vk.vkWaitForFences(V.dev, 1, &G.done, VK_TRUE, vka_hang_ns());
    if (r) VRED_ONCE("FSR4 FG: queue or fence error %d", r);
    return r == VK_SUCCESS;
}

static void read_rows(VkCommandBuffer cb, VkImage image, uint32_t w, uint32_t h, unsigned bytes, size_t offset) {
    VkBufferImageCopy r[ROWS];
    for (unsigned i = 0; i < ROWS; ++i) {
        r[i] = (VkBufferImageCopy){
            .bufferOffset = offset + i * w * bytes,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageOffset = {0, (int32_t)((2 * i + 1) * h / (2 * ROWS)), 0}, .imageExtent = {w, 1, 1},
        };
    }
    vk.vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_GENERAL, G.probe_buf.buf, ROWS, r);
}

static int prepare(const vka_img *window, const capture *cur, int pair) {
    VkCommandBuffer cb = G.cb;
    if (!begin(cb)) return 0;
    copy_color(cb, window, G.real->img);
    barrier(cb);
    read_rows(cb, cur->clean.img, WIDTH, HEIGHT, 4, offsetof(probes, clean));
    read_rows(cb, G.real->img, WIDTH, HEIGHT, 4, offsetof(probes, real));
    read_rows(cb, cur->mv.img, F4FG_S2_W, F4FG_S2_H, 8, offsetof(probes, motion));
    VkBufferCopy r[ROWS];
    for (unsigned i = 0; i < ROWS; ++i) {
        uint32_t y = (2 * i + 1) * F4FG_S2_H / (2 * ROWS);
        size_t stride = sizeof G.probe->depth[0];
        r[i] = (VkBufferCopy){y * stride, offsetof(probes, depth) + i * stride, stride};
    }
    vk.vkCmdCopyBuffer(cb, cur->depth.buf, G.probe_buf.buf, ROWS, r);
    VkMemoryBarrier host = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);

    if (pair) {
        exchange(cb, 1);
        binding b[] = {sampled(G.lin, G.prev->clean.view), sampled(G.lin, cur->clean.view),
                       buffer(G.zc_buf.buf, VKA_FSR4_FG_S1_IN_OFF, VKA_FSR4_FG_S1_IN_BYTES)};
        dispatch(cb, P_S1_PRE, F4FG_W8, F4FG_H8_PAD, NULL, 0, b, 3);
        exchange(cb, 0);
    }
    return submit(cb, 1);
}

// A broad mismatch means the upscaler output cannot serve as this window's
// pre-UI image. Reject invalid motion, a clear depth plane, and scene changes
// before executing either graph. A cut can seed the next pair.
enum { INVALID_INPUT, SEED, INTERPOLATE };
static int inspect(int pair) {
    const probes *p = G.probe;
    unsigned valid = 0, moving = 0, geometry = 0, overlays = 0, jumps = 0, changed = 0;
    uint32_t zmin = UINT32_MAX, zmax = 0;
    uint64_t sad = 0;
    for (unsigned y = 0; y < ROWS; ++y) {
        for (unsigned x = 0; x < F4FG_S2_W; ++x) {
            const uint16_t *m = p->motion[y][x];
            uint32_t z = p->depth[y][x];
            // s2_dilate stores the validity bit as fp16 1, and a positive
            // float depth key (1 denotes far, 0 denotes invalid).
            if (m[2] != 0x3c00 || !z || z > 0x3f800000u) continue;
            ++valid;
            if ((m[0] & 0x7fffu) || (m[1] & 0x7fffu)) ++moving;
            if (z > 1 && z < 0x3f800000u) ++geometry;
            if (z < zmin) zmin = z;
            if (z > zmax) zmax = z;
        }
        for (unsigned x = 0; x < WIDTH; ++x) {
            const uint8_t *rgb = p->clean[y][x], *real = p->real[y][x], *old = G.prev_rgb[y][x];
            unsigned delta = 0;
            int hud = 0;
            for (int k = 0; k < 3; ++k) {
                hud |= abs(rgb[k] - real[k]) > 2;
                delta += abs(rgb[k] - old[k]);
            }
            overlays += hud;
            changed += delta > 3;
            jumps += delta > 3 * 48;
            sad += delta;
        }
    }
    const unsigned pixels = WIDTH * ROWS, vectors = F4FG_S2_W * ROWS;
    if (valid < vectors * 9 / 10 || geometry < vectors / 100 || zmin == zmax || overlays > pixels / 4) return INVALID_INPUT;
    if (!pair || moving < vectors / 1000 || changed < pixels / 1000 || jumps > pixels / 3 || sad > pixels * 3 * 32) return SEED;
    return INTERPOLATE;
}

static void record_splat(VkCommandBuffer cb, const f4fg_img *mv, const f4fg_buf *depth,
                         const f4fg_buf *dst, const f4fg_img *out, float pos, float val, int second) {
    float pc[] = {pos, val};
    binding b[] = {sampled(G.near, mv->view), buffer(depth->buf, 0, F4FG_DEPTH_BYTES),
                   buffer(dst->buf, 0, F4FG_DEPTH_BYTES), storage(out->view)};
    dispatch(cb, second ? P_S2_SPLAT_M : P_S2_SPLAT_D, F4FG_S2_W, F4FG_S2_H, pc, sizeof pc, b, second ? 4 : 3);
}

static int splat(const capture *cur) {
    VkCommandBuffer cb = G.splat;
    if (!begin(cb)) return 0;
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue zero = {0};
    VkImage images[] = {G.mv_0to1.img, G.mv_0to05.img, G.mv_1to05.img};
    VkBuffer depths[] = {G.f0_d.buf, G.mid0_d.buf, G.mid1_d.buf};
    for (int i = 0; i < 3; ++i) {
        img_to_general(cb, images[i]);
        vk.vkCmdClearColorImage(cb, images[i], VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
        vk.vkCmdFillBuffer(cb, depths[i], 0, F4FG_DEPTH_BYTES, 0);
    }
    for (int pass = 0; pass < 2; ++pass) {
        barrier(cb);
        record_splat(cb, &cur->mv, &cur->depth, &G.f0_d, &G.mv_0to1, 1, -1, pass);
    }
    for (int pass = 0; pass < 2; ++pass) {
        barrier(cb);
        record_splat(cb, &G.mv_0to1, &G.f0_d, &G.mid0_d, &G.mv_0to05, 0.5f, 0.5f, pass);
        record_splat(cb, &cur->mv, &cur->depth, &G.mid1_d, &G.mv_1to05, 0.5f, 0.5f, pass);
    }
    return submit(cb, 0);
}

static int interpolate(const capture *cur) {
    // prepare() waited for this queue, including last frame's final submission.
    // Overlap the depth splats with the first execution on the HTP.
    double flow_ms, fuse_ms;
    if (!splat(cur) || !vka_fsr4_qnn_fg_exec(G.qnn, VKA_FSR4_FG_STAGE_FLOW, &flow_ms)) return 0;
    VkCommandBuffer cb = G.cb;
    if (!begin(cb)) return 0;
    exchange(cb, 1);
    img_to_general(cb, G.flow_img.img);
    binding flow[] = {buffer(G.zc_buf.buf, VKA_FSR4_FG_S1_OUT_OFF, VKA_FSR4_FG_S1_OUT_BYTES), storage(G.flow_img.view)};
    dispatch(cb, P_S1_UNPACK, F4FG_W8, F4FG_H8, NULL, 0, flow, 2);
    barrier(cb);
    uint32_t use_gm = 1;
    binding in[] = {sampled(G.lin, G.prev->clean.view), sampled(G.lin, cur->clean.view), sampled(G.lin, G.flow_img.view),
                    sampled(G.lin, G.mv_0to05.view), sampled(G.lin, G.mv_1to05.view),
                    buffer(G.zc_buf.buf, VKA_FSR4_FG_S3_IN_OFF, VKA_FSR4_FG_S3_IN_BYTES)};
    dispatch(cb, P_S3_PRE, F4FG_W4, F4FG_H4_PAD, &use_gm, sizeof use_gm, in, 6);
    exchange(cb, 0);
    if (!submit(cb, 1) || !vka_fsr4_qnn_fg_exec(G.qnn, VKA_FSR4_FG_STAGE_FUSE, &fuse_ms)) return 0;

    cb = G.final;
    if (!begin(cb)) return 0;
    exchange(cb, 1);
    img_to_general(cb, G.w_img.img);
    binding weights[] = {buffer(G.zc_buf.buf, VKA_FSR4_FG_S3_OUT_OFF, VKA_FSR4_FG_S3_OUT_BYTES), storage(G.w_img.view)};
    dispatch(cb, P_S3_UNPACK, F4FG_W4, F4FG_H4, NULL, 0, weights, 2);
    exchange(cb, 0);
    img_to_general(cb, G.out->img);
    barrier(cb);
    uint32_t pc[] = {WIDTH, HEIGHT, use_gm};
    binding blend[] = {in[0], in[1], in[2], in[3], in[4], sampled(G.lin, G.w_img.view), storage(G.out_view)};
    dispatch(cb, P_S3_BLEND, WIDTH, HEIGHT, pc, sizeof pc, blend, 7);
    barrier(cb);
    binding hud[] = {storage(cur->clean.view), storage(G.real_view), storage(G.out_view)};
    dispatch(cb, P_HUD, WIDTH, HEIGHT, NULL, 0, hud, 3);
    barrier(cb);
    if (!submit(cb, 0)) return 0;
    if (++G.generated == 1 || G.generated % 600 == 0)
        VLOG("FSR4 FG: %llu generated, flow %.2f ms, fusion %.2f ms", (unsigned long long)G.generated, flow_ms, fuse_ms);
    return 1;
}

static void disarm(void) {
    atomic_store(&watching, 0);
    pthread_mutex_lock(&mu);
    C.ready = C.candidate = 0;
    C.evals = 0;
    if (C.producer && C.producer->state != RECORDING) C.producer = NULL;
    pthread_mutex_unlock(&mu);
}

int vka_mlfg_failed(void) { return G.state == -1; }

void vka_mlfg_stop(void) {
    disarm();
    if (opening) {
        if (atomic_exchange(&opening->done, 1)) drop_open(opening);
        opening = NULL;
    }
    if (!G.pool) { G.state = 0; return; }
    // During a live switch the replay may still be recording into a slot.
    // Defer retirement until the next stop or activation after its commit.
    pthread_mutex_lock(&mu);
    int busy = C.producer != NULL;
    pthread_mutex_unlock(&mu);
    G.state = -2;
    if (busy || !vka_queue_idle()) return;
    all_cleanup();
}

static int ready(void) {
    if (G.state == -2) vka_mlfg_stop();
    if (G.state) return G.state > 0;
    atomic_store(&watching, 1);
    pthread_mutex_lock(&mu);
    int candidate = C.candidate;
    pthread_mutex_unlock(&mu);
    if (!candidate) return 0;

    // Keep presenting real frames while the graph is being loaded.
    if (!poll_graph()) return 0;
    vka_gate_host_stall(1);
    int ok = init_now();
    if (!ok) {
        VRED("FSR4 FG: %s", G.unavail_reason);
        disarm();
        all_cleanup();
    } else {
        pthread_mutex_lock(&mu);
        C.ready = 1;
        pthread_mutex_unlock(&mu);
    }
    vka_gate_host_stall(0);
    G.state = ok ? 1 : -1;
    return 0;  // Start with a capture recorded after init.
}

int vka_mlfg_frame(vka_img *window, uint64_t serial, const int *crop, double period, uint64_t fence,
                   int format, vka_img **gen, double *hold, double *out_period, double game_t, vka_img **snapshot) {
    *hold = *out_period = 0;
    gen[0] = NULL;
    *snapshot = NULL;
    char engine[32];
    if (!vka_env_str("DM_FG_ENGINE", engine, sizeof engine) || strcmp(engine, "fsr4")) {
        if (G.state || atomic_load(&watching)) vka_mlfg_stop();
        return 0;
    }
    if (vka_hung() || !ready()) return 0;

    vka_fmt wf;
    if (!whole(window, WIDTH, HEIGHT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !vka_fmt_of(format, &wf) || wf.vk != window->f.vk ||
        (wf.vk != VK_FORMAT_R8G8B8A8_UNORM && wf.vk != VK_FORMAT_B8G8R8A8_UNORM &&
         wf.vk != VK_FORMAT_A8B8G8R8_UNORM_PACK32) || !can_copy(wf.vk) ||
        (crop && (crop[0] || crop[1] || ((crop[2] || crop[3]) && (crop[2] != WIDTH || crop[3] != HEIGHT)))) ||
        !isfinite(period) || period < 0 || period > 0.1 || !isfinite(game_t) || game_t <= 0 ||
        now_ns() / 1e9 - game_t > 0.1) {
        history(NULL);
        return 0;
    }
    capture *cur = take(window, serial, fence, game_t);
    if (!cur) { history(NULL); return 0; }
    int pair = consecutive(G.prev, cur);
    double dt = pair ? (cur->filled_ns - G.prev->filled_ns) * 1e-9 : 0;
    if (pair && G.interval > 0 && dt > 2.5 * G.interval) pair = 0;
    G.interval = !pair ? 0 : G.interval > 0 ? 0.875 * G.interval + 0.125 * dt : dt;
    double spacing = fmax(period, G.interval) * 0.5;
    uint64_t refresh = VKA_ENV("DM_VK_FG_REFRESH_CAP", 1) ? vka_refresh_ns() : 0;
    // Ask for the doubled rate even while a slower panel still caps generation.
    double requested = period > 0 ? period * 0.5 : spacing;
    if (refresh && spacing * 1e9 < 0.95 * (double)refresh) pair = 0;
    if (!prepare(window, cur, pair)) goto failed;
    // Reject reuse between pinning the ticket and finishing the window copy.
    // After that point G.real and the replay snapshots are independent.
    pthread_mutex_lock(&mu);
    int current = cur->window == window->img;
    pthread_mutex_unlock(&mu);
    int verdict = current ? inspect(pair) : INVALID_INPUT;
    if (verdict == INVALID_INPUT || now_ns() / 1e9 - game_t > 0.1) {
        history(NULL);
        return 0;
    }
    memcpy(G.prev_rgb, G.probe->clean, sizeof G.prev_rgb);
    *out_period = requested;
    if (verdict == SEED) {
        history(cur);
        return 0;
    }
    if (!interpolate(cur)) goto failed;
    history(cur);
    if (now_ns() / 1e9 - game_t > 0.1) { history(NULL); return 0; }
    gen[0] = G.out;
    *snapshot = vka_tex_ref(G.real);
    *hold = spacing;
    return 1;

failed:
    *out_period = 0;
    // No command buffer reuse after an uncertain submission or failed graph.
    disarm();
    G.state = -1;
    VRED_ONCE("FSR4 FG: stopped after a GPU or HTP error");
    return 0;
}
#endif
