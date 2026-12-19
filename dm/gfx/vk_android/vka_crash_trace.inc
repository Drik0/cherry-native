// Included by vka_exec.c to use the replay slot, queue serial and encoder order.
// The sampler saves observations on the CPU. A hang report touches no Vulkan object.
enum { CR_N = 1024, CR_BATCH = 64 };
enum cr_state { CR_RECORDED, CR_SUBMITTING, CR_SUBMITTED, CR_FAILED, CR_STATES };
typedef struct {
    uint64_t id, frame, sub, queue, pass, key, pixel;
    VkCommandBuffer cb;
    uint32_t draws, part;
    const char *kind;
    enum cr_state state;
} cr_mark;
typedef struct {
    pthread_mutex_t reader;   // excludes a host reset while the sampler reads this slot
    unsigned n, done;
    int live;
    cr_mark m[CR_N];
} cr_slot;
static cr_slot *cr_slots;
static pthread_mutex_t cr_mu = PTHREAD_MUTEX_INITIALIZER;
static VkQueryPool cr_pool;
static PFN_vkResetQueryPool cr_reset;
_Atomic int vka_crash_active;
static int cr_stop, cr_record;
static uint64_t cr_id, cr_dropped;
static cr_mark cr_last;

static int cr_observable(enum cr_state state) {
    return state == CR_SUBMITTING || state == CR_SUBMITTED;
}

// Only queries in a committed or currently submitting command buffer can yield evidence.
// In particular a query is never polled while it still holds its previous generation.
static VkResult cr_sample(unsigned k) {
    cr_slot *s = &cr_slots[k];
    uint64_t t[CR_BATCH][2];   // timestamp, availability (timestamp zero is valid)
    for (;;) {
        pthread_mutex_lock(&cr_mu);
        unsigned first = s->done, n = 0;
        if (!cr_stop && !vka_hung())
            while (n < CR_BATCH && first + n < s->n && cr_observable(s->m[first + n].state)) n++;
        pthread_mutex_unlock(&cr_mu);
        if (!n) return VK_SUCCESS;
        VkResult r = qf.get(V.dev, cr_pool, k * CR_N + first, n, sizeof t, t, sizeof t[0],
                            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        // On a driver error the contents of t are undefined. No wait and no reads on loss.
        if (r != VK_SUCCESS && r != VK_NOT_READY) {
            pthread_mutex_lock(&cr_mu); cr_stop = 1; pthread_mutex_unlock(&cr_mu);
            return r;
        }
        pthread_mutex_lock(&cr_mu);
        if (cr_stop || vka_hung()) { pthread_mutex_unlock(&cr_mu); return VK_SUCCESS; }
        for (unsigned i = 0; i < n; i++) {
            if (!t[i][1]) continue;
            if (s->m[first + i].id > cr_last.id) cr_last = s->m[first + i];
            if (s->done == first + i) s->done++;
        }
        int advance = s->done == first + n;
        pthread_mutex_unlock(&cr_mu);
        if (!advance) return VK_NOT_READY;
    }
}
static void cr_error(VkResult r) {
    if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("the crash trace timestamp read");
    else if (r != VK_NOT_READY && r != VK_SUCCESS) VRED("GPU crash trace stopped: timestamp read returned %d", r);
}
static void *cr_sampler(void *unused) {
    int announced = 0;
    (void)unused; pthread_setname_np(pthread_self(), "vk-crash-trace");
    for (;;) {
        for (unsigned k = 0; k < VKA_NSLOT; k++) {
            pthread_mutex_lock(&cr_slots[k].reader);
            VkResult r = cr_sample(k);
            pthread_mutex_unlock(&cr_slots[k].reader);
            if (r != VK_SUCCESS && r != VK_NOT_READY) { cr_error(r); return NULL; }
        }
        pthread_mutex_lock(&cr_mu);
        int stop = cr_stop;
        uint64_t first_seen = cr_last.id;
        pthread_mutex_unlock(&cr_mu);
        if (!announced && first_seen) {
            VLOG("GPU crash trace: sampler observed a GPU-completed marker (#%llu)", (unsigned long long)first_seen);
            announced = 1;
        }
        if (stop || vka_hung()) return NULL;
        struct timespec delay = {0, 1000000}; nanosleep(&delay, NULL);
    }
}
static void crash_begin(unsigned k) {
    static int tried;
    if (!tried) {
        tried = 1;
        if (!crash_requested()) return;
        VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
        vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);
        cr_reset = (PFN_vkResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkResetQueryPool");
        VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = VKA_NSLOT * CR_N};
        if (g_ts_ok != 1 || !f12.hostQueryReset || !cr_reset) { VRED("GPU crash trace unavailable: timestamps and host query reset required"); return; }
        cr_slots = calloc(VKA_NSLOT, sizeof *cr_slots);
        if (!cr_slots) { VRED("GPU crash trace unavailable: host allocation failed"); return; }
        VkResult r = qf.create(V.dev, &ci, NULL, &cr_pool);
        if (r) { free(cr_slots); cr_slots = NULL; VRED("GPU crash trace unavailable: query pool creation returned %d", r); if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("crash trace query pool creation"); return; }
        for (int i = 0; i < VKA_NSLOT; i++) pthread_mutex_init(&cr_slots[i].reader, NULL);
        pthread_t th;
        if (pthread_create(&th, NULL, cr_sampler, NULL)) { VRED("GPU crash trace unavailable: sampler thread creation failed"); return; }
        pthread_detach(th);
        atomic_store(&vka_crash_active, 1);
        VLOG("GPU crash trace enabled: guest render passes and compute dispatches, %d markers per replay slot, 1 ms sampling", CR_N);
    }
    if (!atomic_load_explicit(&vka_crash_active, memory_order_relaxed)) return;
    cr_slot *s = &cr_slots[k];
    pthread_mutex_lock(&s->reader);
    VkResult r = cr_sample(k);   // also capture completions between the last poll and slot retirement
    pthread_mutex_lock(&cr_mu);
    cr_record = !cr_stop && !vka_hung() && s->done == s->n;
    s->live = cr_record;
    if (cr_record) s->n = s->done = 0;
    pthread_mutex_unlock(&cr_mu);
    if (cr_record) cr_reset(V.dev, cr_pool, k * CR_N, CR_N);
    pthread_mutex_unlock(&s->reader);
    cr_error(r);
}
typedef struct { VkCommandBuffer cb; unsigned query; } cr_write_arg;
static void cr_write(const void *data) {
    cr_write_arg a; memcpy(&a, data, sizeof a);
    if (!vka_hung()) qf.write(a.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, cr_pool, a.query);
}
void vka_crash_mark(const char *kind, uint64_t pass, uint32_t draws, uint64_t shader, uint64_t pixel) {
    unsigned k = g_slot_k;
    cr_slot *s = &cr_slots[k];
    pthread_mutex_lock(&cr_mu);
    if (!cr_record || cr_stop || s->n == CR_N) { cr_dropped++; pthread_mutex_unlock(&cr_mu); return; }
    unsigned i = s->n++;
    s->m[i] = (cr_mark){.id = ++cr_id, .frame = g_job_frame_set ? g_job_frame : g_frame, .sub = g_n_sub,
        .queue = S.serial, .pass = pass, .key = shader, .pixel = pixel, .cb = g_cb, .draws = draws, .part = (unsigned)g_nx + 1, .kind = kind};
    pthread_mutex_unlock(&cr_mu);
    cr_write_arg a = {g_cb, k * CR_N + i};
    if (!vka_enc_call(cr_write, &a, sizeof a)) cr_write(&a);
}
// Called immediately on either side of the real queue call. A failure of a later
// empty submit for a host timeline fence cannot change the status of this buffer.
void vka_crash_submit(VkCommandBuffer cb, VkResult result, int entering) {
    pthread_mutex_lock(&cr_mu);
    if (!entering && result == VK_ERROR_DEVICE_LOST) cr_stop = 1;
    for (unsigned k = 0; k < VKA_NSLOT; k++) {
        cr_slot *s = &cr_slots[k];
        if (!s->live) continue;
        for (unsigned i = s->done; i < s->n; i++) {
            cr_mark *m = &s->m[i];
            if (m->cb == cb && m->state == (entering ? CR_RECORDED : CR_SUBMITTING))
                m->state = entering ? CR_SUBMITTING : result == VK_SUCCESS ? CR_SUBMITTED : CR_FAILED;
        }
    }
    pthread_mutex_unlock(&cr_mu);
}
static void cr_line(const char *label, const cr_mark *m) {
    VRED("GPU crash trace: %s #%llu frame %llu replay %llu queue %llu part %u: %s pass %llu draws %u shader %016llx pixel %016llx",
         label, (unsigned long long)m->id, (unsigned long long)m->frame, (unsigned long long)m->sub,
         (unsigned long long)m->queue, m->part, m->kind,
         (unsigned long long)m->pass, m->draws, (unsigned long long)m->key, (unsigned long long)m->pixel);
}
static void crash_report(void) {
    if (!atomic_load_explicit(&vka_crash_active, memory_order_acquire)) return;
    static const char *const label[] = {"recorded only", "submit in progress", "submitted, completion unobserved", "submit failed, acceptance unknown"};
    cr_mark first[CR_STATES] = {0}, last[CR_STATES] = {0};
    unsigned count[CR_STATES] = {0};
    pthread_mutex_lock(&cr_mu);
    cr_stop = 1;
    cr_mark confirmed = cr_last;
    uint64_t dropped = cr_dropped;
    for (unsigned k = 0; k < VKA_NSLOT; k++)
        for (unsigned i = 0; i < cr_slots[k].n; i++) {
            cr_mark m = cr_slots[k].m[i];
            if (m.id <= confirmed.id) continue;
            enum cr_state st = m.state;
            if (!first[st].id || m.id < first[st].id) first[st] = m;
            if (m.id > last[st].id) last[st] = m;
            count[st]++;
        }
    pthread_mutex_unlock(&cr_mu);
    if (confirmed.id) cr_line("last GPU-confirmed", &confirmed);
    else VRED("GPU crash trace: no pass completion observed");
    for (int st = 0; st < CR_STATES; st++) if (count[st]) {
        VRED("GPU crash trace: %u later markers %s (first and last below)", count[st], label[st]);
        cr_line(label[st], &first[st]);
        if (count[st] > 1) cr_line(label[st], &last[st]);
    }
    VRED("GPU crash trace: %llu markers omitted across the run; sampling may lag. Unconfirmed work does not identify a faulting command.", (unsigned long long)dropped);
}
