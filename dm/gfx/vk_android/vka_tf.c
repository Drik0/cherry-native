// Rasterizer-discard transform feedback. The capture variant has its own
// pipeline identity. A geometry producer stages its emits by input primitive.
// The compute pass appends the resulting complete primitives to the queue job.
#include "vka_tf.h"
#include "../nvn/nvn_hmap.h"

static nvn_hmap replay_layouts = {.klen = 8};

int vka_tf_restore_layout(void *data, size_t size) {
    if (size != sizeof(vka_tf_record)) return 0;
    vka_tf_record *record = data;
    const vka_tf_layout *l = &record->layout;
    unsigned streams = 0;
    for (unsigned b = 0; b < 4; b++) {
        if (l->count[b] > 128) return 0;
        unsigned words = 0;
        for (unsigned i = 0; i < l->count[b]; i++) {
            unsigned n = l->components[b][i];
            if (l->location[b][i] >= 32 || n < 1 || n > 4) return 0;
            words += n;
        }
        if (4 * words != l->stride[b]) return 0;
        streams += words != 0;
    }
    if (!streams) return 0;
    const vka_tf_layout *old = nvn_hm_get(&replay_layouts, record->key);
    if (old) return !memcmp(old, l, sizeof *l);
    nvn_hm_put(&replay_layouts, record->key, &record->layout);
    return 1;
}

int vka_tf_stage_layout(const uint8_t key[8], const uint8_t *ctl, size_t size, vka_tf_layout *layout) {
    if (ctl) return vka_tf_layout_read(ctl, size, layout);
    const vka_tf_layout *saved = nvn_hm_get(&replay_layouts, key);
    if (!saved) return 0;
    *layout = *saved;
    int streams = 0;
    for (unsigned b = 0; b < 4; b++) streams += saved->stride[b] != 0;
    return streams;
}

#ifdef __ANDROID__
#include "vka_spvpatch.h"
#include "vka_tf_index.h"
#include "vka_tf_gather_spv.h"
#include "vka_tf_compact_spv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct tf_module {
    uint32_t vin_u, vin_s;
    uint64_t tex_u, tex_s;
    VkShaderModule module;
    struct tf_module *next;
} tf_module;
typedef struct tf_variant {
    vka_shader shader;
    const vka_shader *base;
    vka_tf_layout layout;
    uint32_t bindings, streams, stores;
    vka_tf_geometry gs;
    uint32_t *gs_words; size_t gs_nw;
    char gs_error[128];
    tf_module *modules;
    struct tf_variant *next;
} tf_variant;
static tf_variant *variants;  // created on the replay thread, retained with their pipelines
static pthread_mutex_t module_mu = PTHREAD_MUTEX_INITIALIZER;
// Only the replay thread prepares and binds draws. Pipeline workers read the
// immutable layout, never these draw-specific descriptors.
static VkDescriptorBufferInfo desc[5];
static uint32_t bound, streams_written;

int vka_tf_enabled(void) {
    return V.vstores && VKA_ENV("DM_VK_TF", V.vstores);
}
uint32_t vka_tf_bindings(const vka_shader *s) {
    return ((const tf_variant *)s)->bindings;
}
// Why the last vka_tf_prepare on this thread returned NULL, for the draw's skip line (vka_draw.c): a capture that is never set up leaves no other trace
static _Thread_local char tf_why[160];
const char *vka_tf_why(void) { return tf_why; }
#define TF_FAIL(...) do { snprintf(tf_why, sizeof tf_why, __VA_ARGS__); return NULL; } while (0)
static tf_variant *variant(vka_shader *s, const prog_t *p, unsigned *over_limit) {
    for (tf_variant *v = variants; v; v = v->next) if (v->base == s) {
        if (v->gs_error[0]) TF_FAIL("%s", v->gs_error);
        return v;
    }
    if (!p) TF_FAIL("no program bound");
    int gs = s->e->stage == DMSH_VK_STAGE_GS;
    if (vka_shader_is_variant(s)) TF_FAIL("the %s shader is a variant already", gs ? "geometry" : "vertex");
    if (s->e->flags & DMSH_VK_F_SUBGROUP) TF_FAIL("the %s shader uses subgroup operations", gs ? "geometry" : "vertex");
    // SetShaders saved the hashed control bytes. Match the stage by key since
    // NVNprogram stores a list of stages in the order supplied by the guest.
    vka_tf_layout layout;
    int streams = 0;
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        uint8_t key[8]; uint32_t size;
        if (!prog_key(p, i, key) || vka_shlib_key(key) != s->key) continue;
        const uint8_t *ctl = nvn_prog_ctl(p, i, &size);
        streams = vka_tf_stage_layout(key, ctl, size, &layout);
        break;
    }
    if (!streams) TF_FAIL("no stream layout for it in the program's %u stages (its key not among them, or no transform feedback in its control)", p->nstage);
    // Set 1 uses update-after-bind limits. Set 2, when present, has one storage buffer visible to all stages.
    unsigned stores = 1 + (gs ? 0 : streams) + (vka_bindless_layout() && vka_pfb_layout());
    unsigned resources = stores;
    for (unsigned i = 0; i < s->e->bind_count; i++) {
        const dmsh_vk_bind *b = &s->b[i];
        if (b->set != DMSH_VK_SET_DRAW || b->kind == DMSH_VK_KIND_TEX_POOL || b->kind == DMSH_VK_KIND_SAMP_POOL) continue;
        unsigned count = b->count ? b->count : 1;
        if (b->desc != VK_DESCRIPTOR_TYPE_SAMPLER) resources += count;
        if (b->desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) stores += count;
    }
    if (resources > V.props.limits.maxPerStageResources) {
        if (gs) TF_FAIL("geometry capture needs %u resources, maxPerStageResources is %u", resources, V.props.limits.maxPerStageResources);
        *over_limit = resources;
        return NULL;
    }
    if (stores > V.props.limits.maxPerStageDescriptorStorageBuffers || stores > V.props.limits.maxDescriptorSetStorageBuffers)
        TF_FAIL("%u storage buffers, the limits are %u per stage and %u per set", stores, V.props.limits.maxPerStageDescriptorStorageBuffers, V.props.limits.maxDescriptorSetStorageBuffers);
    tf_variant *v = calloc(1, sizeof *v);
    if (!v) TF_FAIL("out of memory");
    v->base = s;
    v->shader = (vka_shader){.key = s->key ^ VKA_TF_KEY_XOR, .e = s->e, .b = s->b,
                             .lib = s->lib, .c1 = s->c1, .c1_len = s->c1_len, .own_mod = 1};
    v->layout = layout; v->stores = stores;
    for (unsigned i = 0; i < 4; i++) if (layout.stride[i]) v->streams |= 2u << i;
    v->bindings = 1 | (gs ? 0 : v->streams);
    v->next = variants; variants = v;
    if (gs) {
        // Start from the library module, before the raster path adds filler
        // triangles at empty returns. Such triangles have no feedback records.
        size_t nb = 0;
        const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
        char why[128] = "missing base geometry module";
        uint32_t *w = m ? vka_shlib_spirv(s->lib, m, &nb, why, sizeof why) : NULL;
        if (w) v->gs_words = vka_tf_gs_spv(w, nb / 4, &layout, &v->gs, &v->gs_nw, why, sizeof why);
        free(w);
        if (!v->gs_words) {
            snprintf(v->gs_error, sizeof v->gs_error, "%s", why);
            TF_FAIL("%s", why);
        }
        // If this device fills a culled primitive for rasterization, add those
        // emits after instrumentation so only the original emits are captured.
        size_t bytes = v->gs_nw * 4;
        vka_shader_gs_fill(s->key, s->e->stage, &v->gs_words, &bytes);
        v->gs_nw = bytes / 4;
        return v;
    }
    VLOG("transform feedback: VS %016llx, byte strides %u/%u/%u/%u",
         (unsigned long long)s->key, layout.stride[0], layout.stride[1], layout.stride[2], layout.stride[3]);
    return v;
}
VkShaderModule vka_tf_module(vka_shader *s, const vka_gkey *k) {
    tf_variant *v = (tf_variant *)s;
    int gs = v->gs_words != NULL;
    unsigned stage = s->e->stage;
    uint32_t vin_u = gs ? 0 : k->vin_u, vin_s = gs ? 0 : k->vin_s;
    uint64_t tex_u = k->tex_u[stage], tex_s = k->tex_s[stage];
    pthread_mutex_lock(&module_mu);
    for (tf_module *m = v->modules; m; m = m->next) {
        if (m->vin_u == vin_u && m->vin_s == vin_s && m->tex_u == tex_u && m->tex_s == tex_s) {
            pthread_mutex_unlock(&module_mu);
            return m->module;
        }
    }
    size_t nb = 0, nw = v->gs_nw;
    char err[192] = "missing base module";
    uint32_t *owned = NULL;
    const uint32_t *w = v->gs_words;
    if (!gs) {
        const dmsh_vk_module *base = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
        w = owned = base ? vka_shlib_spirv(s->lib, base, &nb, err, sizeof err) : NULL;
        nw = nb / 4;
    }
    if (w && (vin_u || vin_s)) {
        uint32_t *typed = vka_spv_vin_retype(w, nw, vin_u, vin_s, &nw, err, sizeof err);
        free(owned); w = owned = typed;
    }
    if (w && (tex_u || tex_s)) {
        uint32_t *typed = vka_spv_tex_variant(w, nw, stage * DMSH_VK_STAGE_BINDINGS, tex_u, tex_s, vka_rs_q / 4.0f, &nw, err, sizeof err);
        free(owned); w = owned = typed;
    }
    if (w && !gs) {
        uint32_t *capture = vka_tf_spv(w, nw, &v->layout, &nw, err, sizeof err);
        free(owned); w = owned = capture;
    }
    VkShaderModule mod = VK_NULL_HANDLE;
    tf_module *m = calloc(1, sizeof *m);
    if (m && w) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = 4 * nw, .pCode = w};
        VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod);
        if (r) { mod = VK_NULL_HANDLE; snprintf(err, sizeof err, "vkCreateShaderModule %d", r); }
    }
    free(owned);
    if (!mod) VRED("transform feedback: %s %016llx capture module: %s", gs ? "GS" : "VS", (unsigned long long)s->e->key, m ? err : "out of memory");
    if (m) {
        *m = (tf_module){vin_u, vin_s, tex_u, tex_s, mod, v->modules};
        v->modules = m;
    }
    pthread_mutex_unlock(&module_mu);
    return mod;
}

static void tf_copy_barrier(VkCommandBuffer cb) {
    if (!V.tf_barrier) { vka_barrier(cb); return; }
    // Copies read and write the job buffer. The capture shader reuses it for stores,
    // and the game can bind its saved control words as any buffer, including indirect args.
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                            0, 1, &mb, 0, NULL, 0, NULL);
}
void vka_tf_state(vka_tf_queue *q, VkCommandBuffer cb, const p_tf_state *s) {
    if (!cb || !vka_tf_enabled()) { q->initialized = 0; return; }
    // A resume with a control address can start on another queue. A null
    // resume continues this queue's paused state.
    if (!q->initialized && s->what != 0 && !(s->what == 3 && s->ctl)) return;
    if (!q->job.buf && !vka_static(TF_JOB_WORDS * 4, V.sb_align, &q->job)) return;
    vka_disp_settle(cb);
    vka_rp_end();
    VkDeviceSize live = q->job.off + 32;
    if (s->what == 0) {
        const uint32_t initial[8] = {0, 0, 0, 0, 0, 1, 0, 0};
        vk.vkCmdUpdateBuffer(cb, q->job.buf, live, sizeof initial, initial);
    } else if (s->ctl) {
        VkBuffer buf; VkDeviceSize off;
        if (s->ctl > UINT64_MAX - 32 || !vka_addr(s->ctl, 32, &buf, &off, NULL) || (off & 3)) {
            if (s->what == 3) q->initialized = 0;
            VRED_ONCE("transform feedback control buffer outside placed memory or unaligned");
            return;
        }
        if (s->what == 3) {
            VkBufferCopy r = {off, live, 32}; vk.vkCmdCopyBuffer(cb, buf, q->job.buf, 1, &r);
        } else {
            VkBufferCopy r = {live, off, 32}; vk.vkCmdCopyBuffer(cb, q->job.buf, buf, 1, &r);
            vka_tex_gw_opaque(s->ctl, 32);
        }
    }
    tf_copy_barrier(cb);
    q->initialized = 1;
}

// The ordinary capture shader can already address one record by VertexIndex
// and InstanceIndex. Give it a private job with a dense range per instance,
// then let the gather place those records at the offsets of the real job.
// The draw and gather read the very same index snapshot, including on devices
// without byte indices. The game still gets its indexed attributes and builtins.
_Static_assert(TF_JOB_WORDS == TF_HEADER_WORDS, "indexed gather job layout");
typedef struct { uint32_t stride[4], stream, base_vertex; } tf_params;
static VkDescriptorSetLayout gather_dsl;
static VkPipelineLayout gather_layout;
static VkPipeline gather_pipe, compact_pipe;
static const char *compact_failure;   // a compact shader refusal leaves the indexed gather usable
static struct { tf_params pc; VkDescriptorSet sets[4]; uint32_t groups; int geometry; } gather;

int vka_tf_geometry_active(void) { return gather.geometry; }

static const char *tf_gather_pipeline(int geometry) {
    VkPipeline *pipe = geometry ? &compact_pipe : &gather_pipe;
    const char **failure = geometry ? &compact_failure : &V.tf_gather_failure;
    if (*failure) return *failure;
    if (*pipe) return NULL;
    VkDescriptorSetLayoutBinding bindings[3];
    for (unsigned i = 0; i < 3; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo ds = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = bindings};
    if (!gather_dsl && vk.vkCreateDescriptorSetLayout(V.dev, &ds, NULL, &gather_dsl)) {
        gather_dsl = VK_NULL_HANDLE;
        return *failure = geometry ? "geometry compaction descriptor layout could not be created" : "indexed gather descriptor layout could not be created";
    }
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(tf_params)};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &gather_dsl,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!gather_layout && vk.vkCreatePipelineLayout(V.dev, &pl, NULL, &gather_layout)) {
        gather_layout = VK_NULL_HANDLE;
        return *failure = geometry ? "geometry compaction pipeline layout could not be created" : "indexed gather pipeline layout could not be created";
    }
    VkShaderModule mod;
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = geometry ? sizeof tf_compact_spv : sizeof tf_gather_spv,
        .pCode = geometry ? tf_compact_spv : tf_gather_spv};
    if (vk.vkCreateShaderModule(V.dev, &sm, NULL, &mod))
        return *failure = geometry ? "geometry compaction shader module could not be created" : "indexed gather shader module could not be created";
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = gather_layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, pipe);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) {
        *pipe = VK_NULL_HANDLE;
        return *failure = geometry ? "geometry compaction pipeline could not be created" : "indexed gather pipeline could not be created";
    }
    return NULL;
}

static int tf_gather_set(unsigned i, VkDescriptorBufferInfo scratch) {
    VkDescriptorSet set = gather.sets[i] = vka_set_alloc(gather_dsl);
    if (!set) return 0;
    const VkDescriptorBufferInfo info[] = {scratch, desc[0], desc[i + 1]};
    VkWriteDescriptorSet writes[3];
    for (unsigned j = 0; j < 3; j++)
        writes[j] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = j,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &info[j]};
    vk.vkUpdateDescriptorSets(V.dev, 3, writes, 0, NULL);
    desc[i + 1] = scratch;
    return 1;
}

static const char *tf_index_job(const p_draw_idx *di, const vka_tf_layout *layout, tf_index_range r,
                                const uint32_t *indices, uint32_t *args, vka_tf_indices *ib) {
    // Bound the whole reservation, not just the index span: a sparse range is
    // multiplied by the instance count and by the sum of all stream strides.
    if (!r.per) return "indexed list contains no complete primitive after restart";
    if (r.max_index > V.props.limits.maxDrawIndexedIndexValue) return "raw index exceeds maxDrawIndexedIndexValue";
    uint32_t instances = di->instances ? (uint32_t)di->instances : 1;
    uint64_t requested = (uint64_t)r.per * instances;
    if (requested > UINT32_MAX) return "indexed capture count exceeds 32 bits";
    args[TF_REQUESTED - TF_FIRST] = (uint32_t)requested;
    args[TF_PER_INSTANCE - TF_FIRST] = r.per;
    uint64_t slots = r.range * instances;
    if (slots > UINT32_MAX) return "indexed vertex range times instances exceeds 32 bits";
    uint64_t bytes = 4ull * (TF_JOB_WORDS + (uint64_t)r.count);
    for (unsigned i = 0; i < 4; i++) bytes += slots * layout->stride[i];
    if (bytes > (64u << 20)) return "indexed vertex range needs more than 64 MiB of scratch";
    if (bytes > V.sb_range) return "indexed vertex range exceeds the storage buffer range";
    const char *why = tf_gather_pipeline(0);
    if (why) return why;
    vka_span s;
    if (!vka_scratch_indices(bytes, V.sb_align < 4 ? 4 : V.sb_align, &s)) return "no scratch memory for indexed capture";
    uint32_t *job = (uint32_t *)s.ptr;
    memset(job, 0, TF_JOB_WORDS * 4);
    job[TF_FIRST] = r.first; job[TF_PER_INSTANCE] = (uint32_t)r.range;
    job[TF_BASE_INSTANCE] = di->base_instance; job[TF_REQUESTED] = (uint32_t)slots; job[TF_PRIMITIVE] = 1;
    memcpy(job + TF_JOB_WORDS, indices, (size_t)r.count * 4);
    *ib = (vka_tf_indices){s.buf, s.off + TF_JOB_WORDS * 4, r.count, VK_INDEX_TYPE_UINT32};
    uint32_t prefix = TF_JOB_WORDS + r.count, upper = (uint32_t)requested;
    const VkDescriptorBufferInfo scratch = {s.buf, s.off, bytes};
    gather.pc.base_vertex = (uint32_t)di->base_vertex;
    for (unsigned i = 0; i < 4; i++) {
        uint32_t stride = gather.pc.stride[i] = layout->stride[i];
        if (!stride) continue;
        job[TF_CAPACITY + i] = (uint32_t)(slots * stride);
        job[TF_PREFIX + i] = prefix;
        prefix += job[TF_CAPACITY + i] / 4;
        uint32_t room = tf_room(args[TF_CAPACITY - TF_FIRST + i], 0, stride);
        if (upper > room) upper = room;
        if (!tf_gather_set(i, scratch)) return "no descriptor set for indexed gather";
    }
    desc[0] = scratch;
    // The saved offsets live on the GPU. Size the grid for initially empty
    // streams; every invocation uses the actual snapshot, even on resume.
    upper = tf_whole(upper, args[TF_PRIMITIVE - TF_FIRST]);
    gather.groups = upper ? (upper + 63) / 64 : 1;
    if (gather.groups > 65535) gather.groups = 65535;   // the kernel strides by its grid
    return NULL;
}

// One invocation owns max_vertices raw slots. Counts start at zero so that
// conditional rendering can suppress the draw without touching guest state.
// Index bytes, when present, are used only by the fixed-function input assembly.
static const char *tf_geometry_job(tf_variant *v, uint32_t inputs, const uint32_t *indices, uint32_t count,
                                   uint32_t *args, vka_tf_indices *ib) {
    uint64_t slots = (uint64_t)inputs * v->gs.max_vertices;
    if (!inputs || slots > UINT32_MAX) return "geometry capture primitive range is empty or exceeds 32 bits";
    uint64_t words = TF_JOB_WORDS + (uint64_t)inputs + slots + count;
    for (unsigned i = 0; i < 4; i++) words += slots * (v->layout.stride[i] / 4);
    if (words > (64u << 20) / 4) return "geometry capture needs more than 64 MiB of scratch";
    if (4 * words > V.sb_range) return "geometry capture exceeds the storage buffer range";
    const char *why = tf_gather_pipeline(1);
    if (why) return why;
    vka_span s;
    if (!vka_scratch_indices(4 * words, V.sb_align < 4 ? 4 : V.sb_align, &s)) return "no scratch memory for geometry capture";
    uint32_t *job = (uint32_t *)s.ptr;
    memset(job, 0, (TF_JOB_WORDS + inputs) * sizeof *job);
    job[TF_FIRST] = inputs; job[TF_PER_INSTANCE] = v->gs.max_vertices;
    args[TF_PRIMITIVE - TF_FIRST] = v->gs.primitive;
    uint32_t prefix = TF_JOB_WORDS + inputs + (uint32_t)slots;
    VkDescriptorBufferInfo scratch = {s.buf, s.off, 4 * words};
    for (unsigned i = 0; i < 4; i++) {
        gather.pc.stride[i] = v->layout.stride[i];
        if (!v->layout.stride[i]) continue;
        job[TF_PREFIX + i] = prefix;
        prefix += (uint32_t)slots * (v->layout.stride[i] / 4);
        if (!tf_gather_set(i, scratch)) return "no descriptor set for geometry compaction";
    }
    if (indices) {
        memcpy(job + prefix, indices, (size_t)count * 4);
        *ib = (vka_tf_indices){s.buf, s.off + (VkDeviceSize)prefix * 4, count, VK_INDEX_TYPE_UINT32};
    }
    desc[0] = scratch;
    gather.groups = 1;
    return NULL;
}

static const char *tf_index_prepare(const p_draw_idx *di, const p_prim_restart *restart, tf_variant *v, int strip,
                                    uint32_t *args, vka_tf_indices *ib) {
    if ((unsigned)di->itype > 2) return "unknown indexed draw element type";
    unsigned width = 1u << di->itype;
    size_t bytes = (size_t)di->count * width;
    // PrimitiveIdIn does not depend on the vertex index range. Bind the placed
    // buffer directly when the device can consume every index of its type.
    // This includes indices just produced on the GPU. Snapshot only to widen,
    // remove list restarts, handle unaligned data or check a narrower device limit.
    if (v->gs_words && !restart->on && (width != 1 || V.idx8) &&
        (width < 4 || V.props.limits.maxDrawIndexedIndexValue == UINT32_MAX)) {
        VkBuffer buf; VkDeviceSize off;
        if (!di->ibuf || di->ibuf > UINT64_MAX - bytes || !vka_addr(di->ibuf, bytes, &buf, &off, NULL) || dm_guest_unmapped(di->ibuf, bytes))
            return "index buffer is outside readable placed memory";
        if (!(off % width)) {
            VkIndexType type = width == 1 ? VK_INDEX_TYPE_UINT8 : width == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            *ib = (vka_tf_indices){buf, off, (uint32_t)di->count, type};
            return tf_geometry_job(v, tf_gs_inputs(di->count, v->gs.input, strip), NULL, 0, args, ib);
        }
    }
    if ((uint32_t)di->count > (64u << 20) / 4) return "index snapshot exceeds the scratch limit";
    if (!di->ibuf || di->ibuf > UINT64_MAX - bytes || !vka_addr(di->ibuf, bytes, NULL, NULL, NULL) ||
        dm_guest_unmapped(di->ibuf, bytes)) return "index buffer is outside readable placed memory";
    uint32_t *indices = malloc((size_t)di->count * 4);
    if (!indices) return "no memory for the index snapshot";
    const char *why = vka_tex_index_read(di->ibuf, bytes, indices);
    if (!why) {
        tf_index_range r = tf_scan_indices(indices, width, di->count, strip ? 1 : args[TF_PRIMITIVE - TF_FIRST], di->base_vertex,
                                           restart->on, restart->index);
        if (v->gs_words) {
            if (r.max_index > V.props.limits.maxDrawIndexedIndexValue) why = "raw index exceeds maxDrawIndexedIndexValue";
            else why = tf_geometry_job(v, tf_gs_inputs(r.count, v->gs.input, strip), indices, r.count, args, ib);
        } else why = tf_index_job(di, &v->layout, r, indices, args, ib);
    }
    free(indices);
    return why;
}

vka_shader *vka_tf_prepare(const vka_dstate *d, vka_shader *const sh[], const p_draw *dw, const p_draw_idx *di,
                           vka_tf_indices *indices, unsigned *over_limit) {
    *over_limit = 0;
    vka_tf_queue *q = vka_tf_current();
    if (!q->initialized) TF_FAIL("no transform feedback state bound");
    p_draw indexed;
    if (di) {
        if (!V.tf_indexed) TF_FAIL("an indexed draw (DM_VK_TF_INDEXED=0)");
        if (V.tf_gather_failure && !(V.tf_gs && sh[2] && (sh[2]->e->flags & DMSH_VK_F_TF))) TF_FAIL("%s", V.tf_gather_failure);
        indexed = (p_draw){.prim = di->prim, .count = di->count, .instances = di->instances, .base_instance = di->base_instance,
                           .ind = di->ind, .mdi_cnt = di->mdi_cnt};
        dw = &indexed;
    }
    if (dw->ind || dw->mdi_cnt) TF_FAIL("an indirect or multi-draw");
    if (sh[3] || sh[4]) TF_FAIL("tessellation shaders bound (control %016llx, evaluation %016llx)", sh[3] ? (unsigned long long)sh[3]->key : 0ull, sh[4] ? (unsigned long long)sh[4]->key : 0ull);
    // A passthrough geometry shader (SPH word 0 bit 24) hands on each input primitive with the vertex shader's attributes as they are, so the records the hardware
    // captures after it are the vertex shader's, in primitive order: captured from the vertex shader as without it (it still runs, rasterizer discard drops its output).
    // A non-passthrough shader with its own feedback layout captures at its emits.
    unsigned stage = 0;
    if (sh[2]) {
        int pass = vka_shader_gs_passthrough(d->bst[2], sh[2]->key);
        if (pass == 0 && V.tf_gs && (sh[2]->e->flags & DMSH_VK_F_TF)) {
            if (sh[2]->e->flags & DMSH_VK_F_VIEWPORT_CULL) TF_FAIL("geometry shader culls by viewport mask");
            if (sh[2]->gs_fx) TF_FAIL("geometry shader writes memory or its memory writes could not be classified");
            if (dw->instances > 1) TF_FAIL("instanced geometry capture: primitive IDs repeat for each instance");
            stage = 2;
        } else if (pass != 1 || (sh[2]->e->flags & DMSH_VK_F_VIEWPORT_CULL))
            TF_FAIL("geometry shader %016llx bound (flags %#x, %s)", (unsigned long long)sh[2]->key, (unsigned)sh[2]->e->flags,
                    pass < 0 ? "its header unreadable" : !pass ? "not a passthrough" : "a passthrough that culls by viewport mask");
    }
    unsigned prim = dw->prim == NVN_DRAW_PRIMITIVE_POINTS ? 1 : dw->prim == NVN_DRAW_PRIMITIVE_LINES ? 2 :
                    dw->prim == NVN_DRAW_PRIMITIVE_TRIANGLES ? 3 : 0;
    int strip = 0;
    if (stage) {
        if (compact_failure) TF_FAIL("%s", compact_failure);
        if (dw->prim == NVN_DRAW_PRIMITIVE_LINE_STRIP) { prim = 2; strip = 1; }
        if (dw->prim == NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP || dw->prim == NVN_DRAW_PRIMITIVE_TRIANGLE_FAN) { prim = 3; strip = 1; }
        if (strip && di && d->restart.on) TF_FAIL("indexed input strip or fan with primitive restart");
        if (!prim) TF_FAIL("unsupported geometry input topology %d", dw->prim);
    }
    if (!prim || dw->count < (int)prim || dw->instances < 0)
        TF_FAIL("primitive %d with %d vertices and %d instances (point, line and triangle lists are captured)", (int)dw->prim, (int)dw->count, (int)dw->instances);
    uint32_t per = dw->count - dw->count % prim;
    uint64_t requested = (uint64_t)per * (dw->instances ? dw->instances : 1);
    if (!di && requested > UINT32_MAX) TF_FAIL("%llu vertices", (unsigned long long)requested);
    tf_variant *v = variant(sh[stage], d->bst[stage], over_limit);
    if (!v) return NULL;
    if (stage) {
        if (v->gs.input != prim || v->gs.max_vertices > V.props.limits.maxGeometryOutputVertices)
            TF_FAIL("geometry input or output size incompatible with the draw or device");
        unsigned stores = v->stores;
        for (unsigned i = 0; i < sh[0]->e->bind_count; i++) {
            const dmsh_vk_bind *b = &sh[0]->b[i];
            if (b->set == DMSH_VK_SET_DRAW && b->desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                stores += b->count ? b->count : 1;
        }
        if (stores > V.props.limits.maxDescriptorSetStorageBuffers)
            TF_FAIL("vertex and geometry capture need %u storage buffers, set limit %u", stores, V.props.limits.maxDescriptorSetStorageBuffers);
    }
    uint32_t args[TF_JOB_WORDS - TF_FIRST] = {dw->first, per, dw->base_instance, (uint32_t)requested, prim};
    desc[0] = (VkDescriptorBufferInfo){q->job.buf, q->job.off, TF_JOB_WORDS * 4};
    for (unsigned i = 0; i < 4; i++) if (v->layout.stride[i]) {
        const p_tf_bind *s = &q->stream[i];
        VkBuffer buf; VkDeviceSize off;
        if (!s->addr || !s->size || s->size > UINT32_MAX || s->addr > UINT64_MAX - s->size ||
            !vka_addr(s->addr, s->size, &buf, &off, NULL) || (off & 3))
            TF_FAIL("stream %u buffer %#llx+%#llx is not in placed pool memory, or not 4-byte aligned", i, (unsigned long long)s->addr, (unsigned long long)s->size);
        VkDeviceSize prefix = off % V.sb_align;
        if (prefix + s->size > V.sb_range) TF_FAIL("stream %u buffer of %#llx bytes is beyond the storage buffer range %#llx", i, (unsigned long long)s->size, (unsigned long long)V.sb_range);
        desc[i + 1] = (VkDescriptorBufferInfo){buf, off - prefix, prefix + s->size};
        args[TF_CAPACITY - TF_FIRST + i] = (uint32_t)s->size;
        args[TF_PREFIX - TF_FIRST + i] = (uint32_t)(prefix / 4);
    }
    gather.groups = 0;
    gather.geometry = stage != 0;
    const char *why = NULL;
    if (di) why = tf_index_prepare(di, &d->restart, v, strip, args, indices);
    else if (stage) why = tf_geometry_job(v, tf_gs_inputs(dw->count, prim, strip), NULL, 0, args, indices);
    if (why) TF_FAIL("%s", why);
    bound = v->bindings; streams_written = v->streams;
    VkCommandBuffer cb = vka_rp_cb();
    vka_rp_end();
    VkBufferCopy r = {q->job.off + 32, q->job.off, 32};
    vk.vkCmdCopyBuffer(cb, q->job.buf, q->job.buf, 1, &r);
    vk.vkCmdUpdateBuffer(cb, q->job.buf, q->job.off + TF_FIRST * 4, sizeof args, args);
    tf_copy_barrier(cb);
    return &v->shader;
}
int vka_tf_descriptors(VkWriteDescriptorSet writes[5], VkDescriptorBufferInfo buffers[5]) {
    int n = 0;
    for (unsigned i = 0; i < 5; i++) if (bound & (1u << i)) {
        buffers[n] = desc[i];
        writes[n] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = TF_JOB_BINDING + i,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[n]};
        n++;
    }
    return n;
}
int vka_tf_written(void) {
    static int first = 1;
    if (first) { VLOG("transform feedback: first capture draw recorded"); first = 0; }
    vka_tf_queue *q = vka_tf_current();
    for (unsigned i = 0; i < 4; i++) if (streams_written & (2u << i)) vka_tex_gw_opaque(q->stream[i].addr, q->stream[i].size);
    return gather.groups != 0;
}
void vka_tf_gather(void) {
    // The pass-end barrier makes every scratch record and execution marker
    // visible to the compute shader. Order the stream stores and live control
    // words before every later consumer, including an indirect draw or pause.
    VkCommandBuffer cb = vka_rp_cb();
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, gather.geometry ? compact_pipe : gather_pipe);
    for (unsigned i = 0; i < 4; i++) if (gather.pc.stride[i]) {
        gather.pc.stream = i;
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, gather_layout, 0, 1, &gather.sets[i], 0, NULL);
        vk.vkCmdPushConstants(cb, gather_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof gather.pc, &gather.pc);
        vk.vkCmdDispatch(cb, gather.groups, 1, 1);
        if (!V.tf_barrier) vka_barrier(cb);
        else {
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
            vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                    0, 1, &mb, 0, NULL, 0, NULL);
        }
    }
    vka_compute_push_invalidate();
    static int first = 1;
    static int first_gs = 1;
    if (gather.geometry) {
        if (first_gs) { VLOG("transform feedback: first geometry capture recorded"); first_gs = 0; }
    } else if (first) { VLOG("transform feedback: first indexed capture recorded"); first = 0; }
}
#endif
