#include <unistd.h>
#include <stdarg.h>
// ---------- FSR 4.1 Lite in place of a game's neural upscaler (DM_VK_NDSR=5) ----------   (included by vka_draw.c after ndsr_sgsr; GPL-3.0-or-later)
// AMD's FSR 4.1.2 Lite (FidelityFX SDK 2.4.0, INT8) (dm/gfx/vk_android/fsr4npu): its passes as compute on the GPU, and the network in
// the middle on the phone's Hexagon NPU (Qualcomm QNN HTP) once its graph is compiled (the first run: the GPU's DP4a path meanwhile). The game's upscaler gives it the scene's colour
// only. Without depth, motion or jitter, use a spatial pass and disable accumulation across frames.
// The network normally works at 1920x1080. An exact 720p window can use a smaller NPU graph. 0 = not done: the caller runs SGSR 1
#include "vka_ndsr_fsr4in.h"
#include "fsr4npu/fsr412_lite.h"
enum { F4_IN, F4_DEPTH, F4_MV, F4_OUT, F4_N };
static struct { int state, has_small; WlVkDispatch d; WlFsr412Lite *lite, *tier[2]; char dir[600]; VkPipeline pin; int pin_bad;
                VkImage img[F4_N]; VkDeviceMemory mem[F4_N]; VkImageView view[F4_N]; uint32_t iw, ih, ow, oh; int cleared; uint64_t frames; int last_rc; const char *inactive; } g_f4;
// What the launcher's overlay shows (nxhost_fsr4_status, Native.fsr4Status): whether the NPU or the GPU runs the network, or why the mode is not running; empty = not in use
// Snapshot dimensions and backend together. A submitted inference may never reach the game.
static pthread_mutex_t f4_mu = PTHREAD_MUTEX_INITIALIZER;
enum f4_backend { F4_GPU, F4_NPU, F4_SGSR, F4_GAME };
static struct {
    uint64_t at;
    char msg[96];
    uint32_t iw, ih, ow, oh, htp_us;
    enum f4_backend backend;
    const char *failure;   // terminal failures persist even if no further work reaches the upscaler
} f4_status;

static void f4_failure(const char *reason) {
    pthread_mutex_lock(&f4_mu);
    f4_status.failure = reason;
    f4_status.at = 0;
    pthread_mutex_unlock(&f4_mu);
}

static void f4_msg(const char *fmt, ...) {
    pthread_mutex_lock(&f4_mu);
    va_list ap; va_start(ap, fmt); vsnprintf(f4_status.msg, sizeof f4_status.msg, fmt, ap); va_end(ap);
    f4_status.iw = 0;   // no completed output for this message
    f4_status.at = ss_now();
    pthread_mutex_unlock(&f4_mu);
}

static void f4_done(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh, enum f4_backend backend, uint32_t us, const char *state) {
    pthread_mutex_lock(&f4_mu);
    f4_status.iw = iw; f4_status.ih = ih; f4_status.ow = ow; f4_status.oh = oh;
    f4_status.htp_us = us; f4_status.at = ss_now();
    f4_status.backend = backend;
    if (backend == F4_GPU) snprintf(f4_status.msg, sizeof f4_status.msg, "%s", state);
    pthread_mutex_unlock(&f4_mu);
}


__attribute__((visibility("default"))) int nxhost_fsr4_status(char *buf, int n, int mode, int time, int size) {
    if (!buf || n < 2) return 0;
    buf[0] = 0;
    if (VKA_ENV("DM_VK_NDSR", 4) != 5 && VKA_ENV("DM_VK_DLSS", 3) != 5) return 0;
    pthread_mutex_lock(&f4_mu);
    int npu = f4_status.backend == F4_NPU;
    if (!f4_status.at || ss_now() - f4_status.at > 3000000000ull) {
        if (mode) snprintf(buf, (size_t)n, "FSR4.1 Lite: %s", f4_status.failure ? f4_status.failure : "idle (no recent pass)");
    } else if (!f4_status.iw) {
        if (mode) snprintf(buf, (size_t)n, "FSR4.1 Lite: %s", f4_status.msg);
    } else if (mode || size || (time && npu)) {
        char timing[32] = "", dimensions[56] = "", reason[112] = "";
        if (time && npu) snprintf(timing, sizeof timing, " %.1f ms", f4_status.htp_us / 1000.0);
        if (size) snprintf(dimensions, sizeof dimensions, " %ux%u -> %ux%u", f4_status.iw, f4_status.ih, f4_status.ow, f4_status.oh);
        static const char *const labels[] = {" GPU", " NPU", " SGSR 1 (RGB10A2)", " game network (RGB10A2)"};
        if (mode && f4_status.backend == F4_GPU) snprintf(reason, sizeof reason, " (NPU: %s)", f4_status.msg);
        snprintf(buf, (size_t)n, "FSR4.1 Lite:%s%s%s%s", mode ? labels[f4_status.backend] : "", timing, dimensions, reason);
    }
    pthread_mutex_unlock(&f4_mu);
    return buf[0] != 0;
}
static void f4_free(void *p) { VkImage *a = p; for (int i = 0; i < F4_N; i++) { vk.vkDestroyImageView(V.dev, (VkImageView)(uintptr_t)a[F4_N + i], NULL); vk.vkDestroyImage(V.dev, a[i], NULL);
                                  vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)a[2 * F4_N + i], NULL); } free(p); }
// Launch policy is fixed until restart. Only an enabled graph can be on standby.
static const char *f4_npu_state(void) {
    return g_f4.inactive ? g_f4.inactive : wl_fsr412_lite_npu_state(g_f4.lite);
}
static int g_f4_quad;   // subgroup quad operations in compute shaders: the passes' quads (their SPIR-V has the derivative-group capability, execution mode and extension taken out: no derivative is taken in them)
// CmdSetEvent is not one of the encoder's wrapped calls. Record it after
// the queued prepass and foreign ownership release on the same thread.
typedef struct { VkCommandBuffer cb; VkEvent event; VkPipelineStageFlags stages; } F4Signal;
static void f4_signal_cmd(const void *data) {
    const F4Signal *s = data;
    vk.vkCmdSetEvent(s->cb, s->event, s->stages);
}
static void VKAPI_CALL f4_signal(VkCommandBuffer cb, VkEvent event, VkPipelineStageFlags stages) {
    F4Signal s = {cb, event, stages};
    if (!vka_enc_call(f4_signal_cmd, &s, sizeof s)) f4_signal_cmd(&s);
}
static void f4_fill(WlVkDispatch *d) {
    memset(d, 0, sizeof *d);
    d->instance = V.inst; d->phys_dev = V.pd; d->device = V.dev; d->graphics_qf = V.qf;
#define F4I(n) d->n = (PFN_vk##n)vk.vkGetInstanceProcAddr(V.inst, "vk" #n);
#define F4D(n) d->n = (PFN_vk##n)vk.vkGetDeviceProcAddr(V.dev, "vk" #n);
    F4I(GetPhysicalDeviceProperties) F4I(GetPhysicalDeviceProperties2) F4I(GetPhysicalDeviceMemoryProperties) F4I(GetPhysicalDeviceFormatProperties) F4I(GetPhysicalDeviceQueueFamilyProperties)
    d->GetDeviceProcAddr = vk.vkGetDeviceProcAddr;
    F4D(CreateBuffer) F4D(DestroyBuffer) F4D(GetBufferMemoryRequirements) F4D(BindBufferMemory) F4D(GetBufferDeviceAddress) F4D(AllocateMemory) F4D(FreeMemory) F4D(MapMemory) F4D(UnmapMemory)
    F4D(CreateImage) F4D(DestroyImage) F4D(GetImageMemoryRequirements) F4D(BindImageMemory) F4D(CreateImageView) F4D(DestroyImageView) F4D(CreateSampler) F4D(DestroySampler)
    F4D(CreateShaderModule) F4D(DestroyShaderModule) F4D(CreateDescriptorSetLayout) F4D(DestroyDescriptorSetLayout) F4D(CreateDescriptorPool) F4D(DestroyDescriptorPool)
    F4D(AllocateDescriptorSets) F4D(UpdateDescriptorSets) F4D(CmdBindDescriptorSets) F4D(CreatePipelineLayout) F4D(DestroyPipelineLayout) F4D(CreateComputePipelines) F4D(DestroyPipeline)
    F4D(CmdBindPipeline) F4D(CmdPushConstants) F4D(CmdDispatch) F4D(CmdPipelineBarrier) F4D(CmdPipelineBarrier2) F4D(CmdClearColorImage) F4D(CmdFillBuffer) F4D(CmdCopyBuffer)
    F4D(CmdCopyImageToBuffer) F4D(CmdCopyBufferToImage) F4D(CmdBlitImage) F4D(CmdCopyImage) F4D(DeviceWaitIdle) F4D(CreateEvent) F4D(DestroyEvent) F4D(SetEvent) F4D(ResetEvent)
    F4D(GetEventStatus) F4D(CmdSetEvent) F4D(CmdResetEvent) F4D(CmdWaitEvents) F4D(CreateQueryPool) F4D(DestroyQueryPool) F4D(CmdResetQueryPool) F4D(CmdWriteTimestamp) F4D(GetQueryPoolResults)
    if (V.fsr_ahb && VKA_ENV("DM_VK_FSR4_AHB", 1)) {
        F4D(GetAndroidHardwareBufferPropertiesANDROID)
        d->has_ext_ahb = d->has_qf_foreign = d->GetAndroidHardwareBufferPropertiesANDROID != NULL;
    }
#undef F4I
#undef F4D
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11};
    vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);
    d->has_bda = f12.bufferDeviceAddress; d->has_f16 = f12.shaderFloat16; d->has_i8 = f12.shaderInt8; d->has_int_dot = f13.shaderIntegerDotProduct; d->has_sync2 = f13.synchronization2;
    d->has_8bit_storage = f12.storageBuffer8BitAccess; d->has_16bit_storage = f11.storageBuffer16BitAccess; d->has_compute_derivs = V.cs_deriv || g_f4_quad;
    // The host's own recording functions (its table's vkCmd*: not the driver's, which the host wraps) for every command the pipeline records
#define F4C(n) if (vk.vkCmd##n) d->Cmd##n = vk.vkCmd##n;
    F4C(BindPipeline) F4C(PushConstants) F4C(Dispatch) F4C(PipelineBarrier) F4C(ClearColorImage) F4C(FillBuffer) F4C(CopyBuffer) F4C(CopyImageToBuffer) F4C(CopyBufferToImage) F4C(BlitImage) F4C(CopyImage) F4C(WaitEvents) F4C(BindDescriptorSets) F4C(ResetEvent) F4C(PipelineBarrier2) F4C(WriteTimestamp) F4C(ResetQueryPool)
    d->CmdSetEvent = vk.vkCmdSetEvent ? f4_signal : NULL;
    if (vk.vkResetEvent) d->ResetEvent = vk.vkResetEvent;   // (the host table's own, loaded before the host's hooks: the GetDeviceProcAddr answers after them are not what the host's command buffers take)
    if (vk.vkGetEventStatus) d->GetEventStatus = vk.vkGetEventStatus;
    if (vk.vkSetEvent) d->SetEvent = vk.vkSetEvent;
    if (vk.vkCreateEvent) d->CreateEvent = vk.vkCreateEvent;
    if (vk.vkDestroyEvent) d->DestroyEvent = vk.vkDestroyEvent;
#undef F4C
    VkPhysicalDeviceVulkan13Properties p13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
    VkPhysicalDeviceProperties2 pp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p13};
    vk.vkGetPhysicalDeviceProperties2(V.pd, &pp);
    d->subgroup_req_stages = p13.requiredSubgroupSizeStages; d->subgroup_min = p13.minSubgroupSize; d->subgroup_max = p13.maxSubgroupSize;
}
static int f4_init(void) {
    if (g_f4.state) return g_f4.state > 0;
    g_f4.state = -1;
    { VkPhysicalDeviceVulkan11Properties q11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES}; VkPhysicalDeviceProperties2 qp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &q11};
      vk.vkGetPhysicalDeviceProperties2(V.pd, &qp);
      g_f4_quad = (q11.subgroupSupportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT) && (q11.subgroupSupportedStages & VK_SHADER_STAGE_COMPUTE_BIT);
      VLOG("NDSR FSR 4.1 Lite: compute derivatives extension %s, subgroup quads in compute %s (operations %#x, stages %#x, in all stages %d)", V.cs_deriv ? "on" : "not on this device", g_f4_quad ? "yes" : "no", q11.subgroupSupportedOperations, q11.subgroupSupportedStages, (int)q11.subgroupQuadOperationsInAllStages);
      if (!V.cs_deriv && !g_f4_quad) { VRED("NDSR FSR 4.1 Lite: no subgroup quad operations in compute shaders: SGSR 1 instead"); f4_failure("no quad ops, SGSR 1"); return 0; } }
    const char *e = getenv("DM_FSR4_DIR");
    if (!e || !*e) { f4_failure("files missing"); return 0; }
    snprintf(g_f4.dir, sizeof g_f4.dir, "%s", e);
    if (access(g_f4.dir, R_OK)) { VRED("NDSR FSR 4.1 Lite: no %s (the pipeline's SPIR-V, weights and the NPU's files): SGSR 1 instead", g_f4.dir); f4_failure("files missing, SGSR 1"); return 0; }
    f4_fill(&g_f4.d);
    int npu = VKA_ENV("DM_VK_FSR4_NPU", 0) != 0;
    if (npu && VKA_ENV("DM_VK_FSR4_720", 1)) {
        // The packager validates all 14 files as a unit. Older packs only have the full tier.
        char pack[680];
        snprintf(pack, sizeof pack, "%s/fsr412_lite/720_0000.spv", g_f4.dir);
        g_f4.has_small = !access(pack, R_OK);
    }
    g_f4.inactive = npu ? NULL :
                    getenv("DM_FSR4_NPU_UNAVAILABLE") ? "unavailable" : "off";
    g_f4.state = 1;
    return 1;
}
static int f4_ready(int small) {
    if (!f4_init()) return 0;
    // Output size can change while another command buffer is using the old tier.
    // Create each graph on demand, and invalidate its history whenever we return.
    small = small && g_f4.has_small;
    if (g_f4.tier[small]) {
        if (g_f4.lite != g_f4.tier[small]) {
            g_f4.lite = g_f4.tier[small];
            wl_fsr412_lite_reset(g_f4.lite);
        }
        if (wl_fsr412_lite_is_gpu_ready(g_f4.lite)) return 1;
        f4_msg("GPU pipeline unavailable");
        return 0;
    }
    char pw[32]; if (vka_env_str("DM_VK_FSR4_POWER", pw, sizeof pw) <= 0) snprintf(pw, sizeof pw, "turbo");
    int async = small && g_f4.d.has_ext_ahb && VKA_ENV("DM_VK_FSR4_ASYNC", 1);
    g_f4.lite = g_f4.tier[small] = wl_fsr412_lite_create(&g_f4.d, g_f4.dir, pw, small, async);
    VLOG("FSR4 path | target %u, shared capable %d, async requested %d", small ? 720u : 1080u, g_f4.d.has_ext_ahb, async);
    if (!g_f4.lite || !wl_fsr412_lite_is_gpu_ready(g_f4.lite)) { VRED("NDSR FSR 4.1 Lite: not available (%s): SGSR 1 instead", g_f4.lite ? wl_fsr412_lite_fail_reason(g_f4.lite) : "no context");
        f4_msg("unavailable (%s), SGSR 1", g_f4.lite ? wl_fsr412_lite_fail_reason(g_f4.lite) : "no context"); return 0; }
    VLOG("NDSR FSR 4.1 Lite: pipeline ready from %s (power %s); NPU %s", g_f4.dir, pw, g_f4.inactive ? g_f4.inactive : "requested (the GPU runs it until its graph is compiled)");
    return 1;
}
static int f4_images(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {   // RGBA16F input, constant depth and zero motion at the render size, RGBA16F output at the output size; made on a size change
    if (g_f4.img[0] && g_f4.iw == iw && g_f4.ih == ih && g_f4.ow == ow && g_f4.oh == oh) return 1;
    if (g_f4.img[0]) {
        VkImage *a = malloc(3 * F4_N * sizeof *a);
        if (!a) return 0;
        for (int i = 0; i < F4_N; i++) {
            a[i] = g_f4.img[i];
            a[F4_N + i] = (VkImage)(uintptr_t)g_f4.view[i];
            a[2 * F4_N + i] = (VkImage)(uintptr_t)g_f4.mem[i];
        }
        // A second size in this command buffer can still reference the old images.
        // Inline replay assigns the current fence only at commit.
        uint64_t last = vka_fence_last(), recording = vka_rp_fence();
        vka_after(recording > last ? recording : last, f4_free, a);
    }
    memset(g_f4.img, 0, sizeof g_f4.img); memset(g_f4.view, 0, sizeof g_f4.view); memset(g_f4.mem, 0, sizeof g_f4.mem); g_f4.cleared = 0;
    static const VkFormat fmt[F4_N] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT};
    const uint32_t w[F4_N] = {iw, iw, iw, ow}, h[F4_N] = {ih, ih, ih, oh};
    static const VkImageUsageFlags use[F4_N] = {VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkResult r = VK_SUCCESS;
    for (int i = 0; i < F4_N && !r; i++) {
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt[i], .extent = {w[i], h[i], 1}, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = use[i]};
        r = vk.vkCreateImage(V.dev, &ci, NULL, &g_f4.img[i]);
        VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, g_f4.img[i], &mr);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &g_f4.mem[i]);
        if (!r) r = vk.vkBindImageMemory(V.dev, g_f4.img[i], g_f4.mem[i], 0);
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_f4.img[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt[i], .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_f4.view[i]);
    }
    if (r) { VRED_ONCE("NDSR FSR 4.1 Lite: images %ux%u -> %ux%u: %d", iw, ih, ow, oh, r); g_f4.state = -1; f4_failure("image allocation failed"); return 0; }
    g_f4.iw = iw; g_f4.ih = ih; g_f4.ow = ow; g_f4.oh = oh; return 1;
}
static int ndsr_fsr4(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int transfer) {
    // transfer 0/1: linear/sqrt float. Only the verified sRGB shader and typed views pass 2.
    int unorm = transfer == 2;
    if (g_f4.state < 0 || !nf_ready() || fb != (unorm ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_B10G11R11_UFLOAT_PACK32) || !(a->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    if (!f4_render_size(a->w, a->h)) {
        f4_msg("unsupported input size");
        VRED_ONCE("NDSR FSR 4.1 Lite: unsupported input %ux%u", a->w, a->h);
        return 0;
    }
    if (!f4_ready(f4_small_target(a->w, a->h, b->w, b->h))) return 0;
    static int st_ok = -1;
    if (!unorm && st_ok < 0) { VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fb, &fp); st_ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0; }
    int packed = !unorm && !st_ok;
    VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la);
    VkImageView vb = packed ? vka_tex_id_view_bits(tout, g_cb, &lb) : vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);
    if (!va || !vb) { VRED_ONCE("NDSR FSR 4.1 Lite: no %s view (texture IDs %d -> %d)", va ? "output" : "input", tin, tout); return 0; }
    if (!g_f4.pin && !g_f4.pin_bad) {
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_ndsr_fsr4in, .pCode = vka_ndsr_fsr4in}; VkShaderModule m = VK_NULL_HANDLE;
        VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                          .module = m, .pName = "main"}, .layout = g_nf.lay};
        if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_f4.pin);
        if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
        if (r) { g_f4.pin = VK_NULL_HANDLE; g_f4.pin_bad = 1; VRED("NDSR FSR 4.1 Lite: input pipeline: %d", r); }
    }
    VkPipeline pr = nf_pipe(unorm ? NF_RCAS_UNORM : packed ? NF_RCAS_PACKED : NF_RCAS, 0, 0);
    if (!g_f4.pin || !pr || !f4_images(a->w, a->h, b->w, b->h)) return 0;
    // The constant inputs, once per set of images: depth 0.5 and zero motion, then read-only for good
    if (!g_f4.cleared) {
        VkClearColorValue dz = {.float32 = {0.5f, 0, 0, 0}}, mz = {.float32 = {0, 0, 0, 0}}; VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vka_img_barrier(g_cb, g_f4.img[F4_IN], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        vka_img_barrier(g_cb, g_f4.img[F4_OUT], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        vka_img_barrier(g_cb, g_f4.img[F4_DEPTH], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vka_img_barrier(g_cb, g_f4.img[F4_MV], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vk.vkCmdClearColorImage(g_cb, g_f4.img[F4_DEPTH], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dz, 1, &rg);
        vk.vkCmdClearColorImage(g_cb, g_f4.img[F4_MV], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &mz, 1, &rg);
        vka_img_barrier(g_cb, g_f4.img[F4_DEPTH], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vka_img_barrier(g_cb, g_f4.img[F4_MV], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        g_f4.cleared = 1; g_f4.frames = 0;
    }
    uint32_t pc[18] = {0}; pc[0] = a->w; pc[1] = a->h; pc[2] = (uint32_t)transfer;
    vka_barrier(g_cb);
    nf_pass(g_f4.pin, va, la, g_f4.view[F4_IN], VK_IMAGE_LAYOUT_GENERAL, pc, a->w, a->h);
    vka_barrier(g_cb);
    WlFsr4FrameDesc fd; memset(&fd, 0, sizeof fd);
    fd.seq = ++g_f4.frames; fd.render_w = a->w; fd.render_h = a->h; fd.output_w = b->w; fd.output_h = b->h; fd.pre_exposure = 1.0f; fd.mv_scale_x = fd.mv_scale_y = 1.0f;
    // Never display an old job after a menu, scene gap or live upscaler change.
    uint64_t vka_rp_frame(void);
    static uint64_t last_frame = UINT64_MAX;
    static int last_transfer;
    uint64_t frame = vka_rp_frame();
    fd.flags = WLFSR4_FLAG_COLOR_ONLY;
    if (g_f4.frames == 1 || last_frame == UINT64_MAX || frame != last_frame + 1 || transfer != last_transfer)
        fd.flags |= WLFSR4_FLAG_RESET;
    last_frame = frame;
    last_transfer = transfer;
    fd.color = (WlFsr4ImageRef){.vk_image = (uint64_t)(uintptr_t)g_f4.img[F4_IN], .vk_view = (uint64_t)(uintptr_t)g_f4.view[F4_IN], .vk_format = VK_FORMAT_R16G16B16A16_SFLOAT, .vk_layout = VK_IMAGE_LAYOUT_GENERAL, .width = a->w, .height = a->h, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    fd.depth = (WlFsr4ImageRef){.vk_image = (uint64_t)(uintptr_t)g_f4.img[F4_DEPTH], .vk_view = (uint64_t)(uintptr_t)g_f4.view[F4_DEPTH], .vk_format = VK_FORMAT_R32_SFLOAT, .vk_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .width = a->w, .height = a->h, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    fd.motion = (WlFsr4ImageRef){.vk_image = (uint64_t)(uintptr_t)g_f4.img[F4_MV], .vk_view = (uint64_t)(uintptr_t)g_f4.view[F4_MV], .vk_format = VK_FORMAT_R16G16_SFLOAT, .vk_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .width = a->w, .height = a->h, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    fd.output = (WlFsr4ImageRef){.vk_image = (uint64_t)(uintptr_t)g_f4.img[F4_OUT], .vk_view = (uint64_t)(uintptr_t)g_f4.view[F4_OUT], .vk_format = VK_FORMAT_R16G16B16A16_SFLOAT, .vk_layout = VK_IMAGE_LAYOUT_GENERAL, .width = b->w, .height = b->h, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    int used_npu = 0; uint32_t gpu_us = 0, htp_us = 0; uint64_t nd = 0; const char *why = NULL;
    float sh = VKA_ENVF("DM_VK_FSR4_SHARP", 0.0);
    int rc = wl_fsr412_lite_dispatch(g_f4.lite, g_cb, &fd, g_f4.img[F4_IN], VK_FORMAT_R16G16B16A16_SFLOAT, a->w, a->h, g_f4.img[F4_DEPTH], VK_FORMAT_R32_SFLOAT, g_f4.img[F4_MV], VK_FORMAT_R16G16_SFLOAT,
                                     VK_NULL_HANDLE, VK_FORMAT_UNDEFINED, g_f4.img[F4_OUT], VK_FORMAT_R16G16B16A16_SFLOAT,
                                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, b->w, b->h, (int)VKA_ENV("DM_VK_FSR4_NPU", 0), sh, &used_npu, &gpu_us, &htp_us, &nd, &why);
    vka_compute_push_invalidate();   // the pipeline bound its own sets and pipelines: the next game dispatch pushes and binds again
    if (rc != g_f4.last_rc || (g_f4.frames % 600) == 1) { g_f4.last_rc = rc;
        VLOG("NDSR FSR 4.1 Lite: frame %llu %ux%u -> %ux%u rc %d (2 active, 1 warm-up, 0 unavailable) %s%s%s; NPU %s%s", (unsigned long long)g_f4.frames, a->w, a->h, b->w, b->h, rc, rc < 2 ? "no FSR output" : used_npu ? "on the NPU" : "on the GPU",
             why ? ", " : "", why ? why : "", f4_npu_state(), unorm ? ", RGB10A2" : ""); }
    if (rc < 2) { f4_msg("no FSR output, SGSR 1 (NPU: %s)", f4_npu_state()); return 0; }
    // Sharpen linear colour and write the game's output format.
    vka_barrier(g_cb);
    memset(pc, 0, 64); pc[0] = nf_bits(exp2f(-VKA_ENVF("DM_VK_FSR4_RCAS", 2.0))); pc[16] = b->w; pc[17] = b->h;
    nf_pass(pr, g_f4.view[F4_OUT], VK_IMAGE_LAYOUT_GENERAL, vb, lb, pc, b->w, b->h);
    if (g_f4.frames % 120 == 0 || g_f4.frames == 1) {
        char stats[240];
        wl_fsr412_lite_stats(g_f4.lite, stats, sizeof stats);
        VLOG("FSR4 | %s", stats);
    }
    f4_done(a->w, a->h, b->w, b->h, used_npu ? F4_NPU : F4_GPU, htp_us, f4_npu_state());
    vka_barrier(g_cb);
    return 1;
}

// FSR 4.1 Lite for NVN2's DLSS (DM_VK_DLSS=5, vka_exec.c dlss_eval): the game's own depth, motion vectors and jitter go in (the evaluation is temporal), the 1920x1080 result is
// scaled into the game's output rectangle by the stand-in's copy (which sRGB-encodes and keeps the colour's alpha). 0 = not done: GSR 2 runs
int vka_dlss_fsr4(const p_dlss *o, vka_img *s, uint32_t sl, VkFormat sfmt, int sx, int sy, int iw, int ih, vka_img *d, uint32_t dl, int enc, int dx, int dy, int ow, int oh, vka_img *z, vka_img *m) {
    if (g_f4.state < 0 || !nf_ready() || !vka_dlss_ready()) return 0;
    if (!z || !m || !(z->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || !(s->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || s->samples != 1 || z->samples != 1 || sl != 0) { VRED_ONCE("DLSS FSR 4.1 Lite: no sampled colour, depth (%s) or motion (%s): GSR 2 instead", z ? "ok" : "none", m ? "ok" : "none"); return 0; }
    if (ow < 1920 || oh < 1080 || !f4_render_size(iw, ih) || sx || sy || (uint32_t)iw != s->w || (uint32_t)ih != s->h || z->w != (uint32_t)iw || z->h != (uint32_t)ih || m->w != (uint32_t)iw || m->h != (uint32_t)ih) {
        f4_msg("unsupported size");
        VRED_ONCE("DLSS FSR 4.1 Lite: evaluation %dx%d (+%d,%d) -> %dx%d is not an upscale (or native AA) towards at least 1920x1080 over whole render-size textures: GSR 2 instead", iw, ih, sx, sy, ow, oh); return 0; }
    if (!f4_ready(0)) return 0;
    VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView va = vka_view(s, sfmt ? sfmt : s->f.view ? s->f.view : s->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView vz = vka_view(z, z->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1, NULL);
    VkImageView vm = vka_view(m, m->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    if (!va || !vz || !vm) { VRED_ONCE("DLSS FSR 4.1 Lite: no sampled view of the colour, depth or motion"); return 0; }
    if (!g_f4.pin && !g_f4.pin_bad) {
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_ndsr_fsr4in, .pCode = vka_ndsr_fsr4in}; VkShaderModule mod = VK_NULL_HANDLE;
        VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &mod);
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                          .module = mod, .pName = "main"}, .layout = g_nf.lay};
        if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_f4.pin);
        if (mod) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        if (r) { g_f4.pin = VK_NULL_HANDLE; g_f4.pin_bad = 1; VRED("DLSS FSR 4.1 Lite: input pipeline: %d", r); }
    }
    if (!g_f4.pin || !f4_images((uint32_t)iw, (uint32_t)ih, 1920, 1080)) return 0;
    if (!g_f4.cleared) {   // first use of this set of images: layouts only (the depth and motion images are the constants of the NDSR path, unused here)
        vka_img_barrier(g_cb, g_f4.img[F4_IN], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        vka_img_barrier(g_cb, g_f4.img[F4_OUT], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        g_f4.cleared = 1; g_f4.frames = 0;
    }
    uint32_t pc[18] = {0}; pc[0] = (uint32_t)iw; pc[1] = (uint32_t)ih; pc[2] = 0;   // the scene colour is linear HDR (no sqrt)
    vka_barrier(g_cb);
    nf_pass(g_f4.pin, va, la, g_f4.view[F4_IN], VK_IMAGE_LAYOUT_GENERAL, pc, (uint32_t)iw, (uint32_t)ih);
    vka_barrier(g_cb);
    const float jsx = VKA_ENVF("DM_VK_FSR4_JX", 1), jsy = VKA_ENVF("DM_VK_FSR4_JY", 1);
    WlFsr4FrameDesc fd; memset(&fd, 0, sizeof fd);
    fd.seq = ++g_f4.frames; fd.render_w = (uint32_t)iw; fd.render_h = (uint32_t)ih; fd.output_w = 1920; fd.output_h = 1080;
    fd.pre_exposure = o->pre_exposure > 0 ? o->pre_exposure : 1.0f; fd.mv_scale_x = o->mv[0] != 0 ? o->mv[0] * VKA_ENVF("DM_VK_FSR4_MX", 1) : 1.0f; fd.mv_scale_y = o->mv[1] != 0 ? o->mv[1] * VKA_ENVF("DM_VK_FSR4_MY", 1) : 1.0f;
    fd.jitter_x = o->jitter[0] * jsx; fd.jitter_y = o->jitter[1] * jsy;
    fd.camera_near = 0.1f; fd.camera_far = 1000.0f; fd.camera_fov_y = 1.0f;
    // NGX's feature flags: 1 IsHDR, 2 MVLowRes (the motion vectors at the render size), 4 MVJittered, 8 DepthInverted, 0x40 AutoExposure
    fd.flags = (g_f4.frames == 1 || o->reset ? WLFSR4_FLAG_RESET : 0) | (o->flags & 1 ? WLFSR4_FLAG_HDR : 0) | (o->flags & 2 ? 0 : WLFSR4_FLAG_DISPLAY_RES_MV) | (o->flags & 4 ? WLFSR4_FLAG_MV_JITTERED : 0) |
               (o->flags & 8 ? WLFSR4_FLAG_DEPTH_INVERTED : 0) | (o->flags & 0x40 ? WLFSR4_FLAG_AUTO_EXPOSURE : 0);
    fd.color = (WlFsr4ImageRef){.vk_image = (uint64_t)(uintptr_t)g_f4.img[F4_IN], .vk_view = (uint64_t)(uintptr_t)g_f4.view[F4_IN], .vk_format = VK_FORMAT_R16G16B16A16_SFLOAT, .vk_layout = VK_IMAGE_LAYOUT_GENERAL, .width = (uint32_t)iw, .height = (uint32_t)ih, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    fd.depth = (WlFsr4ImageRef){.vk_image = (uint64_t)(uintptr_t)z->img, .vk_view = (uint64_t)(uintptr_t)vz, .vk_format = (uint32_t)z->f.vk, .vk_layout = VK_IMAGE_LAYOUT_GENERAL, .width = (uint32_t)iw, .height = (uint32_t)ih, .aspect = VK_IMAGE_ASPECT_DEPTH_BIT};
    fd.motion = (WlFsr4ImageRef){.vk_image = (uint64_t)(uintptr_t)m->img, .vk_view = (uint64_t)(uintptr_t)vm, .vk_format = (uint32_t)m->f.vk, .vk_layout = VK_IMAGE_LAYOUT_GENERAL, .width = (uint32_t)iw, .height = (uint32_t)ih, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    fd.output = (WlFsr4ImageRef){.vk_image = (uint64_t)(uintptr_t)g_f4.img[F4_OUT], .vk_view = (uint64_t)(uintptr_t)g_f4.view[F4_OUT], .vk_format = VK_FORMAT_R16G16B16A16_SFLOAT, .vk_layout = VK_IMAGE_LAYOUT_GENERAL, .width = 1920, .height = 1080, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    int used_npu = 0; uint32_t gpu_us = 0, htp_us = 0; uint64_t nd = 0; const char *why = NULL;
    static int logged; if (logged < 2) { logged++; VLOG("DLSS FSR 4.1 Lite: %dx%d -> %dx%d, jitter %.3f %.3f, motion scale %.2f %.2f, flags %#x, depth VkFormat %d, motion VkFormat %d, colour VkFormat %d", iw, ih, ow, oh, o->jitter[0], o->jitter[1], o->mv[0], o->mv[1], o->flags, z->f.vk, m->f.vk, s->f.vk); }
    int rc = wl_fsr412_lite_dispatch(g_f4.lite, g_cb, &fd, g_f4.img[F4_IN], VK_FORMAT_R16G16B16A16_SFLOAT, (uint32_t)iw, (uint32_t)ih, z->img, z->f.vk, m->img, m->f.vk,
                                     VK_NULL_HANDLE, VK_FORMAT_UNDEFINED, g_f4.img[F4_OUT], VK_FORMAT_R16G16B16A16_SFLOAT,
                                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 1920, 1080,
                                     (int)VKA_ENV("DM_VK_FSR4_NPU", 0), VKA_ENVF("DM_VK_FSR4_SHARP", 0.0), &used_npu, &gpu_us, &htp_us, &nd, &why);
    vka_compute_push_invalidate();
    if (rc != g_f4.last_rc || (g_f4.frames % 600) == 1) { g_f4.last_rc = rc;
        VLOG("DLSS FSR 4.1 Lite: frame %llu %dx%d -> %dx%d rc %d %s%s%s; NPU %s", (unsigned long long)g_f4.frames, iw, ih, ow, oh, rc, rc < 2 ? "no FSR output" : used_npu ? "on the NPU" : "on the GPU", why ? ", " : "", why ? why : "", f4_npu_state()); }
    if (rc < 2) { f4_msg("no FSR output, GSR 2 (NPU: %s)", f4_npu_state()); return 0; }
    vka_barrier(g_cb);
    uint32_t tw = s->w, th = s->h;
    if (!vka_dlss_scale_alpha(g_cb, g_f4.view[F4_OUT], 0, 0, 1920, 1080, 1920, 1080, va, (float)sx + fd.jitter_x, (float)sy + fd.jitter_y, iw, ih, tw, th, d, dl, dx, dy, ow, oh, enc)) {
        f4_msg("output copy unavailable, GSR 2");
        return 0;
    }
    f4_done(iw, ih, ow, oh, used_npu ? F4_NPU : F4_GPU, htp_us, f4_npu_state());
    return 1;
}
