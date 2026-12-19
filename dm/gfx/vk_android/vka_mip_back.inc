// SPDX-License-Identifier: GPL-3.0-or-later
// A minimal-layout image is separate from the pool bytes a CPU or buffer copy reads.
// Pack only the texels. An explicit copy writes its destination. A producing
// submission can also publish its own image for later reads of the pool.
#include "vka_mip_back_spv.h"
typedef struct { uint32_t w, h, bpb, levels, order, off[16], check_base, checks; } mip_params;
static VkDescriptorSetLayout mip_dsl;
static VkPipelineLayout mip_layout;
static VkPipeline mip_pipe;

static int mip_pipeline(void) {
    if (mip_pipe) return 1;
    VkDescriptorSetLayoutBinding binding[2];
    for (unsigned i = 0; i < 2; i++) binding[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo ds = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = binding};
    if (!mip_dsl && vk.vkCreateDescriptorSetLayout(V.dev, &ds, NULL, &mip_dsl)) return 0;
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mip_params)};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &mip_dsl,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    if (!mip_layout && vk.vkCreatePipelineLayout(V.dev, &pl, NULL, &mip_layout)) return 0;
    VkShaderModule mod;
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof mip_back_spv, .pCode = mip_back_spv};
    if (vk.vkCreateShaderModule(V.dev, &sm, NULL, &mod)) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = mip_layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &mip_pipe);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) mip_pipe = VK_NULL_HANDLE;
    return !r;
}

// Device setup runs once before publishing V, outside both replay and the texture lock.
void vka_mip_prepare(void) {
    const char *opt=getenv("DM_VK_GRID_TRACE");
    vka_grid_enabled=opt && atoi(opt)==2 ? 2 : 0;
    if (vka_grid_enabled) VLOG("grid trace mode=%d mip writeback=%d slots=%d bytes=%d",vka_grid_enabled,VKA_ENV("DM_VK_MIP_WRITEBACK",DM_GAME_TEX_MIP_WRITEBACK),GRID_SLOTS,GRID_SIZE);
    if (!mip_pipeline()) VRED("Cannot prepare the tiled mip copy pipeline");
}

static int mip_candidate(const vka_img *im) {
    return im->d.flags == NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT && im->levels > 1 && im->levels <= 16 &&
        im->d.target == NVN_TEXTURE_TARGET_2D && !im->d.pkg_layout &&
        im->pool && im->pgen && im->mem && im->L.size && im->L.size <= VKTL_PARK_ONCE_MAX && !im->L.tileH && !im->L.tileD &&
        im->f.bw == 1 && im->f.bh == 1 && im->f.kind < 3 && im->L.bpb == im->f.bpb &&
        (im->f.bpb == 1 || im->f.bpb == 2 || im->f.bpb == 4) && im->samples == 1 && im->layers == 1 && im->depth == 1 &&
        im->levels == im->d.levels && im->w == im->d.width && im->h == im->d.height && !im->par && !im->rs &&
        !im->nkids && !im->is_video && !im->wt && !im->vpool && !im->m.z && !im->block_source &&
        im->track && im->span && im->from_mem && !im->base && !im->half && !im->soft && (im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
}

// Entry zero is the sink. A mapped segment can be reached by a raw store,
// but only its bit tells us whether a shader actually wrote the segment.
// Inspect completed logs here. For open or queued logs, gather the relevant
// words for the GPU without retiring the logs or waiting on the CPU.
enum { MIP_CHECK_MAX = 256, MIP_UNKNOWN = -1, MIP_CONFLICT = -2, MIP_LIMIT = -3 };
enum { MIP_STORED = 1, MIP_CONDITIONAL = 2 };
typedef struct { gml_log *log; uint32_t word, mask; } mip_check;
static int mip_store_checks(uint64_t a, uint64_t n, mip_check *out) {
    if (g_gml_none) return MIP_UNKNOWN;
    if (!g_gml_pending) return 0;
    uint64_t done = vka_done();
    int count = 0;
    for (gml_log *log = g_gml_pending; log; log = log->next) {
        const gml_table *map = log->map;
        if (!map) return MIP_UNKNOWN;
        // gmem_map records disjoint placed segments in address order.
        int first = 0, end = map->count;
        while (first < end) {
            int mid = first + (end - first) / 2;
            if (map->ranges[mid][1] <= a) first = mid + 1;
            else end = mid;
        }
        for (int i = first; i < map->count && map->ranges[i][0] < a + n; i++) {
            uint32_t word = (i + 1) >> 5, mask = 1u << ((i + 1) & 31);
            if (log->fence && log->fence <= done) {
                if (((const uint32_t *)log->s.ptr)[word] & mask) return MIP_CONFLICT;
            } else if (count && out[count-1].log == log && out[count-1].word == word) {
                out[count-1].mask |= mask;
            } else {
                if (count == MIP_CHECK_MAX) return MIP_LIMIT;
                out[count++] = (mip_check){log, word, mask};
            }
        }
    }
    return count;
}

// An exact buffer copy may feed a new image before its fence. The linear bytes
// are immutable until the end of this submission, even if the producer draws again.
typedef struct {
    VkBuffer buf;
    uint64_t fence;
    uint32_t width, height, levels, format;
    VkBufferImageCopy regions[16];
} mip_snapshot;
static int mip_store(VkCommandBuffer cb, vka_img *im, uint64_t target, mip_snapshot **save) {
    if (im->mip_pgen != im->pgen || !im->gpu_first || !im->gpu_owned || !im->inited || !mip_candidate(im)) return grid_reject(im,"candidate");
    unsigned pf = 0; int sp = 0;
    if (nvn_pool_live(im->pool, &pf, &sp) != im->pgen || sp || !(pf & NVN_MEMORY_POOL_FLAGS_CPU_CACHED) ||
        pf & (NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) return grid_reject(im,"pool");
    // A whole-chain copy requires an uncontested, tracked source. A competing
    // image, CPU edit or buffer writer can own even a single row in the chain.
    uintptr_t a = (uintptr_t)im->mem;
    uint64_t n = im->L.size;
    if (save && (g_gml_none || gml_may_write(a, n, 0))) return grid_reject(im,"global");
    for (int i = 0; i < g_ngw; i++) {
        const gw_t *w = &g_gw[i];
        if (w->seq > im->gw_seen && w->lo < a + n && w->hi > a) return grid_reject(im,"pending");
    }
    for (int i = 0; i < g_nlive; i++) {
        const vka_img *other = g_live[i];
        if (other == im || !other->mem || !vktl_ranges_overlap(a, n, (uintptr_t)other->mem, other->L.size)) continue;
        // A tracked reader of the previous contents has no writes to preserve.
        // Only producer writeback schedules its refresh via mip_published.
        // The first upload dates the reader. Reading it again in this frame
        // cannot make it a writer. Equal or unknown fences prove no order.
        int earlier = other->last_frame < im->wr_frame ||
            (other->last_frame == im->wr_frame && other->first_fence && other->first_fence < im->gpu_first);
        int reader = !save && other->pool == im->pool && other->pgen == im->pgen && other->span == im->span &&
            other->track && other->from_mem && other->inited && other->levels == 1 &&
            earlier && !other->gpu_owned && !other->gpu_last && !other->wr_frame &&
            !other->wt && !other->cpu_dirty && !other->wb_pending && !other->holds && !other->par && !other->nkids &&
            !other->vpool && !other->is_video && !other->block_source && !other->block_writer && !other->block_wrote;
        if (vka_grid_enabled) grid_overlap(im, other, reader, !!save);
        if (reader) continue;
        return grid_reject(im,"alias");
    }
    if (save && !mip_cpu_clean(im)) return grid_reject(im,"dirty");
    VkBuffer dst; VkDeviceSize dest;
    if (!vka_addr(target, n, &dst, &dest, NULL) || dest % V.sb_align) return grid_reject(im,"destination");
    VkBufferImageCopy regions[16];
    mip_params p = {im->w, im->h, im->f.bpb, im->levels, nvn_gob_switch2, {0}, 0, 0};
    uint32_t count = 0;
    for (uint32_t l = 0; l < p.levels; l++) {
        uint32_t bytes, h, z, bpb; unsigned th, td; uint64_t off;
        if (nvn_deswizzle_geom(&im->d, l, 0, &bytes, &h, &z, &off, &th, &td, &bpb) || z != 1 || th || td || bpb != p.bpb ||
            !bytes || !h || bytes > n || h > n || off % 512 || off >= im->L.size ||
            off + ((bytes + 63) / 64) * 512ull * ((h + 7) / 8) > n) return grid_reject(im,"geometry");
        uint32_t pitch = (bytes + 3) & ~3u;
        p.off[l] = (uint32_t)off;
        regions[l] = (VkBufferImageCopy){off, pitch / bpb, h, {im->aspect, l, 0, 1}, {0, 0, 0}, {bytes / bpb, h, 1}};
        count += pitch / 4 * h;
    }
    mip_check check[MIP_CHECK_MAX];
    int checks = save ? 0 : mip_store_checks(a, n, check);
    if (checks < 0) return grid_reject(im, checks == MIP_CONFLICT ? "global_hit" : checks == MIP_LIMIT ? "global_limit" : "global_unknown");
    p.check_base = n / 4;
    p.checks = checks;
    VkDeviceSize scratch_bytes = n + 8u * p.checks;
    vka_span s;
    if (!mip_pipe || !vka_scratch(scratch_bytes, V.sb_align > 4 ? V.sb_align : 4, &s)) return grid_reject(im,"scratch");
    VkDescriptorSet set = vka_set_alloc(mip_dsl);
    if (!set) return grid_reject(im,"descriptor");
    VkDescriptorBufferInfo buffers[2] = {{s.buf, s.off, scratch_bytes}, {dst, dest, im->L.size}};
    VkWriteDescriptorSet wr[2];
    for (uint32_t i = 0; i < 2; i++) wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[i]};
    if (save && !(*save = malloc(sizeof **save))) return 0;
    // A CPU clear during the alias and log scans can restore exactly the
    // original upload. A producer may never accept that as a clean range.
    if (!save && nvn_dirty_since_span(im->span, im->mem, n, im->stamp)) return grid_reject(im,"producer_race");
    vk.vkUpdateDescriptorSets(V.dev, 2, wr, 0, NULL);
    for (uint32_t l = 0; l < p.levels; l++) regions[l].bufferOffset += s.off;
    vka_barrier(cb);
    vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, s.buf, p.levels, regions);
    for (int i = 0; i < checks;) {
        VkBuffer src = check[i].log->s.buf;
        VkBufferCopy copies[16];
        unsigned batch = 0;
        do {
            gml_log *log = check[i].log;
            if (log->fence && log->reuse_after < im->gpu_last) log->reuse_after = im->gpu_last;
            VkDeviceSize off = n + 8u * i;
            memcpy(s.ptr + off + 4, &check[i].mask, 4);
            copies[batch++] = (VkBufferCopy){log->s.off + 4u * check[i].word, s.off + off, 4};
            i++;
        } while (i < checks && batch < 16 && check[i].log->s.buf == src);
        vk.vkCmdCopyBuffer(cb, src, s.buf, batch, copies);
    }
    vka_barrier(cb);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, mip_pipe);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, mip_layout, 0, 1, &set, 0, NULL);
    vka_compute_push_invalidate();
    vk.vkCmdPushConstants(cb, mip_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    vk.vkCmdDispatch(cb, (count + 63) / 64, 1, 1);
    if (!save) {
        vka_barrier(cb);
        if (vka_grid_enabled) grid_producer(im, &s, n, p.checks);
        return checks ? MIP_CONDITIONAL : MIP_STORED;
    }
    uint64_t submitted = vka_rp_fence();
    if (im->last_fence < submitted) im->last_fence = submitted;
    **save = (mip_snapshot){s.buf, submitted, im->w, im->h, im->levels, im->d.format};
    memcpy((*save)->regions, regions, p.levels * sizeof *regions);
    mip_moves = 1;
    return 1;
}

// buf_copy recorded the guest copy first, preserving all padding. Only its
// destination can be written here. Never refresh an old source at copy time.
void vka_tex_gw_copy(VkCommandBuffer cb, uint64_t src, uint64_t dst, uint64_t n) {
    mip_snapshot *save = NULL;
    if (cb && n && !(n % 512) && n <= VKTL_PARK_ONCE_MAX && !vktl_ranges_overlap(src, n, dst, n)) {
        nvn_pool_use(1);
        pthread_mutex_lock(&g_tmu);
        int k;
        const uint8_t *mem = (const uint8_t *)(uintptr_t)src;
        for (vka_img *im = live_first(mem, &k); im; im = live_next(im, mem, &k)) {
            if (im->mem != mem || im->L.size != n || !im->mip_pgen || img_pool_dead(im)) continue;
            if (mip_store(cb, im, dst, &save)) break;
        }
        pthread_mutex_unlock(&g_tmu);
        nvn_pool_use(0);
    }
    gw_add(GW_COPY, dst, n, src, 0, save);
}

// The upload batch runs ahead of replay. Only the most recent overlapping
// write on the replay command buffer can supply a scratch snapshot (g_tmu).
static const gw_t *mip_find(const vka_img *im) {
    uintptr_t a = (uintptr_t)im->mem;
    uint64_t n = im->L.size;
    for (int i = g_ngw - 1; i >= 0; i--) {
        const gw_t *w = &g_gw[i];
        if (w->hi <= a || w->lo >= a + n) continue;
        if (w->kind != GW_COPY || !w->data || w->fence || w->lo != a || w->hi != a + n) return NULL;
        const mip_snapshot *snap = (const mip_snapshot *)w->data;
        if (snap->fence != vka_rp_fence() || snap->width != im->w || snap->height != im->h ||
            snap->levels != im->levels || snap->format != im->d.format) return NULL;
        return w;
    }
    return NULL;
}

static int mip_restore(vka_img *im, VkCommandBuffer cb) {
    if (!cb || cb != vka_rp_cb() || vka_rp_is_open() || !mip_candidate(im) || !(im->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return 0;
    const gw_t *w = mip_find(im);
    if (!w || g_gml_none || gml_may_write(w->lo, w->hi - w->lo, 0)) return 0;
    const mip_snapshot *snap = (const mip_snapshot *)w->data;
    vka_barrier(cb);
    vk.vkCmdCopyBufferToImage(cb, snap->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, im->levels, snap->regions);
    im->gw_seen = w->seq;
    return 1;
}
