// GPL-3.0-or-later. Tier 1 integration, owned by the present thread.
// The worker takes one job at a time. No Vulkan queue mutex is held during an RPC.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
static lsfg_npu_pipe *flow_pipe;
static int flow_over_budget, flow_async_stopped; // one game per process, retained across autoflow resizes
static struct {
    lsfg_npu_local_config cfg;
    char dsp[1024], params[1024];
    lsfg_npu_xfer x;
    VkBuffer buf;
    VkDeviceMemory mem;
    VkBuffer shared;
    VkDeviceMemory imported;
    VkDeviceSize mip_off[LSFG_NPU_LEVELS], motion_off[LSFG_NPU_IMAGES];
    unsigned direct;
    uint8_t *map;
    VkDeviceSize in[LSFG_NPU_LEVELS], out[LSFG_NPU_GENS][LSFG_NPU_IMAGES];
    int enabled, ready, async, pending, gap, expected;
    unsigned missed;
    unsigned posted, released, busy, late, generated, completed;
    double input_ms, motion_ms;
    unsigned streak, slow;
    uint64_t since;
} H;

static void flow_log(void *ctx, const char *line) { (void)ctx; VLOG("%s", line); }

// The worker only reads this slot between post and join. The present thread
// owns every reset, including the reset for synthesis with the same fence.
static int flow_wait_inputs(void *ctx, uint64_t token, int timeout_ms) {
    (void)ctx;
    if (!token) return 1;  // synchronous path has already waited
    return vk.vkWaitForFences(V.dev, 1, &F.fr[token - 1].fence, VK_TRUE, (uint64_t)timeout_ms * 1000000) == VK_SUCCESS;
}

static void flow_answered(void *ctx) {
    (void)ctx;
    vka_present_motion_ready();
}

static int flow_ready(void) { return lsfg_npu_pipe_answered(flow_pipe); }

static int flow_join(lsfg_npu_answer *a) {
    int ok = lsfg_npu_pipe_join(flow_pipe, a);
    lsfg_npu_pipe_mot_release(flow_pipe, 0);
    H.pending = 0;
    return ok;
}

static void flow_stats(void) {
    if (!H.completed) return;
    VLOG("LSFG DSP async: posted %u completed %u released %u late %u busy %u generated %u direct %u, input %.2f ms, motion %.2f ms",
         H.posted, H.completed, H.released, H.late, H.busy, H.generated, H.direct, H.input_ms / H.completed, H.motion_ms / H.completed);
}

static void flow_disconnect(void) {
    if (H.pending) {
        lsfg_npu_answer discard;
        flow_join(&discard);   // before closing the service or unmapping staging memory
    }
    if (H.enabled && H.async) flow_stats();
    if (flow_pipe) lsfg_npu_pipe_close(flow_pipe);
    H.enabled = H.ready = 0;
    F.warm_streak = 0;
}

static void flow_stop(void) {
    if (H.async) flow_async_stopped = 1;
    flow_disconnect();
}

// Only after queue idle. A timed-out readback may still own the buffer.
static void flow_destroy(void) {
    flow_disconnect();
    if (H.shared) vk.vkDestroyBuffer(V.dev, H.shared, NULL);
    if (H.imported) vk.vkFreeMemory(V.dev, H.imported, NULL);
    if (H.map) vk.vkUnmapMemory(V.dev, H.mem);
    if (H.buf) vk.vkDestroyBuffer(V.dev, H.buf, NULL);
    if (H.mem) vk.vkFreeMemory(V.dev, H.mem, NULL);
    memset(&H, 0, sizeof H);
}

static VkDeviceSize flow_reserve(VkDeviceSize *size, VkExtent2D e, int bytes) {
    VkDeviceSize start = *size;
    *size = (start + (VkDeviceSize)e.width * e.height * bytes + 255) & ~(VkDeviceSize)255;
    return start;
}

// The local motion service checks both dimensions of HELLO before loading parameters.
static int flow_size_supported(uint32_t w, uint32_t h) {
    return w >= 256 && h >= 256 && w <= 4096 && h <= 4096;
}

static int flow_begin(void) {
    const char *root = getenv("DM_FSR4_DIR");
    if (!root || F.gens > LSFG_NPU_GENS) return 0;
    if (snprintf(H.dsp, sizeof H.dsp, "%s/adsp", root) >= (int)sizeof H.dsp ||
        snprintf(H.params, sizeof H.params, "%s/params", root) >= (int)sizeof H.params) return 0;
    lsfg_npu_local_config_init(&H.cfg);
    H.cfg.log = flow_log;
    H.cfg.dsp_dir = H.dsp;
    H.cfg.params_dir = H.params;
    H.cfg.dll_path = getenv("DM_LSFG_DLL");
    char why[192] = {0};
    if (!lsfg_npu_local_check_dll(&H.cfg, why, sizeof why)) { VLOG("LSFG DSP: %s", why); return 0; }
    VkDeviceSize size = 0;
    VkExtent2D e;
    for (int l = 0; l < LSFG_NPU_LEVELS; ++l) {
        lsfg_chain_mip(F.chain, l, &e);
        H.x.w[l] = e.width;
        H.x.h[l] = e.height;
        H.in[l] = flow_reserve(&size, e, 1);
    }
    if (!flow_size_supported(H.x.w[0], H.x.h[0])) {
        VLOG("LSFG DSP: %ux%u flow outside the service range (256 to 4096 per side)", H.x.w[0], H.x.h[0]);
        return 0;
    }
    H.x.ow = (H.x.w[0] + 3) / 4;
    H.x.oh = (H.x.h[0] + 3) / 4;
    for (size_t g = 0; g < F.gens; ++g) for (int i = 0; i < LSFG_NPU_IMAGES; ++i) {
        lsfg_chain_motion(F.chain, g, i, &e);
        if (e.width != H.x.ow || e.height != H.x.oh) return 0;
        H.out[g][i] = flow_reserve(&size, e, 8);
    }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &H.buf)) return 0;
    VkMemoryRequirements mr;
    vk.vkGetBufferMemoryRequirements(V.dev, H.buf, &mr);
    uint32_t type = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = type};
    void *map = NULL;
    if (type == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &H.mem) ||
        vk.vkBindBufferMemory(V.dev, H.buf, H.mem, 0) || vk.vkMapMemory(V.dev, H.mem, 0, size, 0, &map)) return 0;
    H.map = map;
    for (int l = 0; l < LSFG_NPU_LEVELS; ++l) H.x.mip[l] = H.map + H.in[l];
    for (size_t g = 0; g < F.gens; ++g) for (int i = 0; i < LSFG_NPU_IMAGES; ++i)
        H.x.mot[g][i] = (uint16_t *)(H.map + H.out[g][i]);
    H.async = VKA_ENV("DM_LSFG_NPU_ASYNC", 0) != 0;
    if (!flow_pipe) flow_pipe = lsfg_npu_pipe_new(&(lsfg_npu_host){
        .log = flow_log, .wait_inputs = flow_wait_inputs, .answered = H.async ? flow_answered : NULL});
    if (!flow_pipe || !lsfg_npu_pipe_start(flow_pipe)) return 0;
    lsfg_npu_pipe_set_connect(flow_pipe, lsfg_npu_local_open, &H.cfg);
    if (H.async) VLOG("LSFG DSP async: one pending motion request, late frames skipped");
    H.enabled = 1;
    return 1;
}

// The service layout must exactly match all seven single-channel inputs and
// three packed RGBA16F motion images. Split-channel and quantized plans use staging.
static int flow_layout(const lsfg_npu_msg *l) {
    if (!l || !l->mem_size || l->nmotion != LSFG_NPU_IMAGES) return 0;
    uint64_t begin[LSFG_NPU_LEVELS + LSFG_NPU_IMAGES], end[LSFG_NPU_LEVELS + LSFG_NPU_IMAGES];
    unsigned found = 0;
    for (int i = 0; i < LSFG_NPU_LEVELS + LSFG_NPU_IMAGES; ++i) {
        int mip = i < LSFG_NPU_LEVELS;
        const lsfg_npu_region *r = mip ? &l->mip[i] : &l->motion[i - LSFG_NPU_LEVELS];
        if (mip) {
            if (r->w != H.x.w[i] || r->h != H.x.h[i] || r->bytes != 1 || r->ch != 1 || r->off % 4) return 0;
            H.mip_off[i] = r->off;
        } else {
            int img, ch;
            if (r->w != H.x.ow || r->h != H.x.oh || r->bytes != 2 || r->ch != 4 || r->off % 8 ||
                !memchr(r->name, 0, sizeof r->name) || !lsfg_npu_motion_place(r->name, r->ch, &img, &ch) ||
                ch || img < 0 || img >= LSFG_NPU_IMAGES || (found & (1u << img))) return 0;
            found |= 1u << img;
            H.motion_off[img] = r->off;
        }
        begin[i] = r->off;
        end[i] = begin[i] + (uint64_t)r->w * r->h * r->bytes * r->ch;
        if (end[i] > l->mem_size) return 0;
        for (int j = 0; j < i; ++j) if (begin[i] < end[j] && begin[j] < end[i]) return 0;
    }
    return 1;
}

static int flow_import(void) {
    const lsfg_npu_msg *l = lsfg_npu_pipe_layout(flow_pipe);
    int fd = lsfg_npu_pipe_mem_fd(flow_pipe);
    struct stat st;
    if (!lsfg_npu_pipe_out_f16(flow_pipe) || !flow_layout(l) || fd < 0 || fstat(fd, &st) ||
        st.st_size <= 0 || (uint64_t)st.st_size != l->mem_size) return 0;
    PFN_vkGetMemoryFdPropertiesKHR query = (PFN_vkGetMemoryFdPropertiesKHR)
        vk.vkGetDeviceProcAddr(V.dev, "vkGetMemoryFdPropertiesKHR");
    VkMemoryFdPropertiesKHR fp = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    VkExternalMemoryHandleTypeFlagBits type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    if (!query || query(V.dev, type, fd, &fp)) return 0;
    VkExternalMemoryBufferCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = type};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ext, .size = l->mem_size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer buf;
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &buf)) return 0;
    VkMemoryRequirements mr;
    vk.vkGetBufferMemoryRequirements(V.dev, buf, &mr);
    uint32_t index = vka_mem_type(mr.memoryTypeBits & fp.memoryTypeBits, 0, 0);
    if (index != UINT32_MAX && mr.size <= l->mem_size) {
        // Vulkan consumes only the duplicate, and only on a successful import.
        VkImportMemoryFdInfoKHR im = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
            .handleType = type, .fd = fcntl(fd, F_DUPFD_CLOEXEC, 0)};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &im,
            .allocationSize = l->mem_size, .memoryTypeIndex = index};
        VkDeviceMemory mem;
        if (im.fd >= 0) {
            if (vk.vkAllocateMemory(V.dev, &ai, NULL, &mem)) close(im.fd);
            else if (vk.vkBindBufferMemory(V.dev, buf, mem, 0)) vk.vkFreeMemory(V.dev, mem, NULL);
            else {
                H.shared = buf;
                H.imported = mem;
                H.x.mip_direct = 1;
                return 1;
            }
        }
    }
    vk.vkDestroyBuffer(V.dev, buf, NULL);
    return 0;
}

static void flow_ownership(VkCommandBuffer cb, int release) {
    VkBufferMemoryBarrier b = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = release ? VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT : 0,
        .dstAccessMask = release ? 0 : VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = release ? V.qf : VK_QUEUE_FAMILY_FOREIGN_EXT,
        .dstQueueFamilyIndex = release ? VK_QUEUE_FAMILY_FOREIGN_EXT : V.qf,
        .buffer = H.shared, .size = VK_WHOLE_SIZE};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 1, &b, 0, NULL);
}

static int flow_poll(int warm) {
    if (!warm) H.streak = H.slow = 0;
    if (!warm || !H.enabled) return 0;
    if (H.ready) return 1;
    if (!H.since) H.since = now_ns();
    if (lsfg_npu_pipe_service(flow_pipe, &H.x, 0, NULL, NULL)) {
        if (lsfg_npu_pipe_motion_ok(flow_pipe)) {
            if (H.async && V.motion_dmabuf) {
                int imported = flow_import();
                VLOG("LSFG DSP DMA-BUF: %s", imported ? "direct inputs and single-set motion enabled" : "incompatible import, using staging");
            }
            return H.ready = 1;
        }
    } else if (now_ns() - H.since < LSFG_NPU_HELLO_TIMEOUT_MS * 1000000ull) return 0;
    VLOG("LSFG DSP session unavailable for this flow size");
    flow_stop();
    return 0;
}

// Poll the connection even when there is no room to present a generated frame.
// Once generation starts, preserve consecutive history across fractional pacing gaps.
static int flow_for_frame(int warm, int blocked, size_t ng) {
    if (!flow_poll(warm)) return 0;
    if (blocked) {
        H.streak = H.slow = 0;
        return 0;
    }
    return ng || H.streak;
}

static VkBufferImageCopy flow_copy(VkDeviceSize offset, VkExtent2D e) {
    return (VkBufferImageCopy){offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {e.width, e.height, 1}};
}

static void flow_readback(VkCommandBuffer cb, uint64_t count) {
    lsfg_chain_mips(F.chain, cb, count);
    vka_barrier(cb);
    if (H.shared) flow_ownership(cb, 0);
    for (int l = 0; l < LSFG_NPU_LEVELS; ++l) {
        VkExtent2D e;
        VkImage src = lsfg_chain_mip(F.chain, l, &e);
        VkBufferImageCopy copy = flow_copy(H.shared ? H.mip_off[l] : H.in[l], e);
        vk.vkCmdCopyImageToBuffer(cb, src, VK_IMAGE_LAYOUT_GENERAL, H.shared ? H.shared : H.buf, 1, &copy);
    }
    if (H.shared) { flow_ownership(cb, 1); return; }
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}

// Keep the synchronous guard on the entire round trip. When overlapping,
// charge only copies and DSP time. A GPU fence can cover earlier game work.
static int flow_take(lsfg_npu_answer *a, uint64_t start) {
    if (!flow_join(a)) {
        VLOG("LSFG DSP job failed");
        flow_stop();
        return 0;
    }
    double interval = F.pacer.smoothed_interval;
    double cost_ns;
    if (H.async) {
        double motion = a->ms[1] + a->ms[2] + a->ms[3];
        H.input_ms += a->ms[0];
        H.motion_ms += motion;
        H.completed++;
        if (H.completed % 120 == 0) flow_stats();
        cost_ns = motion * 1e6;
    } else cost_ns = now_ns() - start;
    if (++H.streak > 3 && interval > 0 && cost_ns > interval * 5e8) H.slow++;
    else H.slow = 0;
    if (H.slow >= 5) {
        VLOG("LSFG DSP exceeded half the game interval five times, stopping for this session");
        flow_over_budget = 1;
        flow_stop();
        return 0;
    }
    return 1;
}

// Independent of the DSP timer, stop if no usable motion arrives. Count a
// pending job only once, including a warm-up that spanned another real frame.
static void flow_missed(void) {
    if (++H.missed >= 5) {
        VLOG("LSFG DSP async: five unusable motion jobs, stopping for this session");
        flow_stop();
    }
}

// An answer from a previous present only advances history. Its motion must
// never be used for a different frame, even if the input slot has wrapped.
static int flow_reap(void) {
    if (!H.pending) return 1;
    if (!flow_ready()) {
        H.busy++;
        H.gap = 1;
        return 0;
    }
    lsfg_npu_answer discard;
    if (flow_take(&discard, 0) && (H.expected || H.gap)) flow_missed();
    if (H.gap) H.streak = H.slow = H.gap = 0;
    return 1;
}

// Only this frame can consume this request. A miss leaves the slot owned
// until flow_reap or teardown takes the answer.
static int flow_request(unsigned k, uint64_t count, size_t ng, uint64_t start,
                        double game_t, int release, lsfg_npu_answer *answer) {
    double interval = F.pacer.smoothed_interval;
    int deadline_ms = interval <= 0 || interval >= 0.040 ? 40 : interval < 0.008 ? 8 : (int)(interval * 1000);
    H.x.mot_direct = H.shared && ng <= 1;
    lsfg_npu_pipe_post(flow_pipe, H.async ? k + 1 : 0, count, &H.x, H.async ? 100 : deadline_ms, deadline_ms, 0, ng ? (int)ng : 1);
    H.pending = 1;
    if (H.async) {
        H.posted++;
        H.released += release;
        uint64_t origin = game_t > 0 ? (uint64_t)(game_t * 1e9) : start;
        if (origin > start) origin = start;
        // History-only requests don't need a display slot. Otherwise only use
        // the time left in this game's frame, including any queue backlog.
        H.expected = ng && H.streak >= 2;
        uint64_t deadline = H.expected ? origin + (uint64_t)deadline_ms * 1000000 : 0;
        if (!vka_present_motion(release, deadline, flow_ready)) {
            if (deadline) H.late++;
            return 0;
        }
    }
    if (!flow_take(answer, start)) return 0;
    // The v0.2.1 client verifies DONE.seq. DONE.frame is unspecified.
    int usable = H.streak >= 3 && ng && answer->done.history >= 3 && answer->sets == (int)ng;
    if (H.async && H.expected) {
        if (usable) H.missed = 0;
        else flow_missed();
    }
    return usable;
}

// Every readback follows the last upload on V.q. Its fence covers both, so the CPU can reuse both regions.
static size_t flow_finish(unsigned k, uint64_t count, size_t ng, double game_t, int release) {
    VkCommandBuffer cb = F.fr[k].cb;
    VkFence fence = F.fr[k].fence;
    uint64_t start = now_ns();
    if (!H.async && vk.vkWaitForFences(V.dev, 1, &fence, VK_TRUE, 100000000ull)) {
        VLOG("LSFG DSP input fence missed");
        flow_stop();
        return 0;
    }
    size_t cap = lsfg_npu_pipe_gen_cap(flow_pipe);
    if (ng > cap) ng = cap;
    lsfg_npu_answer a;
    if (!flow_request(k, count, ng, start, game_t, release, &a)) return 0;
    if (a.mot_direct && (!H.shared || ng != 1)) { flow_stop(); return 0; }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vk.vkResetCommandBuffer(cb, 0) || vk.vkBeginCommandBuffer(cb, &bi)) { flow_stop(); return 0; }
    vka_barrier(cb);
    if (a.mot_direct) flow_ownership(cb, 0);
    for (size_t g = 0; g < ng; ++g) for (int i = 0; i < LSFG_NPU_IMAGES; ++i) {
        VkExtent2D e;
        VkImage dst = lsfg_chain_motion(F.chain, g, i, &e);
        VkBufferImageCopy copy = flow_copy(a.mot_direct ? H.motion_off[i] : H.out[g][i], e);
        vk.vkCmdCopyBufferToImage(cb, a.mot_direct ? H.shared : H.buf, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    }
    if (a.mot_direct) flow_ownership(cb, 1);
    vka_barrier(cb);
    lsfg_chain_synthesize(F.chain, cb, count, ng);
    vka_barrier(cb);
    if (vk.vkEndCommandBuffer(cb) || vk.vkResetFences(V.dev, 1, &fence)) { flow_stop(); return 0; }
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    pthread_mutex_lock(&V.qmu);
    VkResult r = vk.vkQueueSubmit(V.q, 1, &si, fence);
    pthread_mutex_unlock(&V.qmu);
    if (r) {
        vk.vkDestroyFence(V.dev, fence, NULL);
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        if (vk.vkCreateFence(V.dev, &fi, NULL, &F.fr[k].fence)) F.state = -1;
        flow_stop();
        return 0;
    }
    if (H.async) H.generated += (unsigned)ng;
    if (a.mot_direct) H.direct++;
    if (H.streak == 3 || H.streak % 300 == 0)
        VLOG("LSFG DSP: %zu generated, RPC %.2f ms, readback through submit %.2f ms", ng, a.ms[2], (now_ns() - start) / 1e6);
    return ng;
}
