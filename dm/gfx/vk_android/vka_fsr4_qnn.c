// Clean-room C implementation of Qualcomm QNN HTP runtime management and
// AHardwareBuffer/dmabuf shared tensor binding for FSR 4 ML frame generation.
#if defined(__ANDROID__) && !defined(NX_LINUX) && defined(NX_FSR4_NPU) && NX_FSR4_NPU
#ifdef NX_SUPPORT_SERVICE
#include <android/log.h>
#define VLOG(...) __android_log_print(ANDROID_LOG_INFO, "Support", __VA_ARGS__)
#define VRED(...) __android_log_print(ANDROID_LOG_ERROR, "Support", __VA_ARGS__)
#define VRED_ONCE VRED
#else
#include "vka.h"
#endif
#include "vka_fsr4_qnn.h"
#include "android/mlfg_arch.h"

#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int version;
    int numFds;
    int numInts;
    int data[];
} fsr4_native_handle;

typedef int (*pfn_remote_handle_control)(uint32_t req, void *data, uint32_t len);
typedef Qnn_ErrorHandle_t (*pfn_qnn_get_providers)(const QnnInterface_t ***list, uint32_t *n);
typedef Qnn_ErrorHandle_t (*pfn_qnn_sys_get_providers)(const QnnSystemInterface_t ***list, uint32_t *n);
typedef const fsr4_native_handle *(*pfn_ahb_get_native_handle)(const AHardwareBuffer *buf);

// Both stages share a backend, device and power vote.
typedef struct {
    int refs;
    char power_mode[32];
    void *lib_cdsp, *lib_sys, *lib_htp;
    const QnnSystemInterface_ImplV1_11_t *S;
    const QnnInterface_ImplV2_36_t *Q;
    Qnn_LogHandle_t logger;
    Qnn_BackendHandle_t backend;
    Qnn_DeviceHandle_t device;
    const QnnHtpDevice_PerfInfrastructure_t *perf;
    uint32_t power_id;
    int has_power_id;
    size_t dline;
} qnn_rt;

static pthread_mutex_t g_rt_mu = PTHREAD_MUTEX_INITIALIZER;
static qnn_rt g_rt;

typedef struct {
    AHardwareBuffer *ahb;
    void *lib_nativewin;
    int dmabuf_fd;
    uint8_t *mapped;
    size_t bytes;
} qnn_ahb;

typedef struct {
    int ready;
    Qnn_ContextHandle_t ctx;
    Qnn_GraphHandle_t graph;
    Qnn_Tensor_t io[2];
    Qnn_MemHandle_t handle[2];
    char *names[2];
    uint32_t *dims[2];
    uint8_t *dyns[2];
    void *qextra[2];
} qnn_graph;

struct vka_fsr4_qnn_fg {
    char dir[512];
    int has_rt;
    size_t dline;
    qnn_ahb buf;
    qnn_graph stages[2];
};

static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static size_t query_dcache_line(void) {
#if defined(__aarch64__)
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t sz = (size_t)4u << ((ctr >> 16) & 0xfu);
    return sz >= 16u ? sz : 64u;
#else
    return 64u;
#endif
}

static const char *fg_graph(int stage) {
    return stage == VKA_FSR4_FG_STAGE_FUSE ? "mlfi_s3.bin" : "mlfi_s1.bin";
}

static void civac_range(const void *ptr, size_t bytes, size_t line) {
#if defined(__aarch64__)
    if (!ptr || !bytes) return;
    uintptr_t p = (uintptr_t)ptr & ~(uintptr_t)(line - 1);
    uintptr_t end = ((uintptr_t)ptr + bytes + line - 1) & ~(uintptr_t)(line - 1);
    for (; p < end; p += line) __asm__ volatile("dc civac, %0" : : "r"(p) : "memory");
    __asm__ volatile("dsb sy" : : : "memory");
#else
    (void)ptr; (void)bytes; (void)line;
#endif
}

static int qnn_log_verbose(void) {
    const char *log = getenv("DM_VK_FSR4_FG_LOG");
    return log && atoi(log) > 0;
}

static void qnn_log_cb(const char *fmt, uint32_t level, uint64_t ts, va_list args) {
    (void)ts;
    if (!fmt) return;
    if (level > QNN_LOG_LEVEL_WARN && !qnn_log_verbose()) return;
    char msg[512];
    vsnprintf(msg, sizeof msg, fmt, args);
    size_t n = strlen(msg);
    while (n > 0 && (msg[n - 1] == '\n' || msg[n - 1] == '\r')) msg[--n] = 0;
    if (level <= QNN_LOG_LEVEL_ERROR) VRED("QNN: %s", msg);
    else VLOG("QNN: %s", msg);
}

static void ensure_adsp_path(const char *fsr4_dir) {
    char adsp[600];
    snprintf(adsp, sizeof adsp, "%s/adsp", fsr4_dir);
    const char *cur = getenv("ADSP_LIBRARY_PATH");
    if (cur && strstr(cur, adsp)) return;
    char next[1024];
    if (cur && *cur) snprintf(next, sizeof next, "%s;%s", adsp, cur);
    else snprintf(next, sizeof next, "%s;/vendor/dsp/cdsp;/vendor/lib/rfsa/adsp;/system/lib/rfsa/adsp", adsp);
    setenv("ADSP_LIBRARY_PATH", next, 1);
}

static void request_unsigned_pd(qnn_rt *rt) {
    rt->lib_cdsp = dlopen("libcdsprpc.so", RTLD_NOW | RTLD_LOCAL);
    if (!rt->lib_cdsp) return;
    pfn_remote_handle_control ctl = (pfn_remote_handle_control)dlsym(rt->lib_cdsp, "remote_handle_control");
    if (!ctl) return;
    struct {
        uint32_t domain;
        uint32_t enable;
    } req = {3u, 1u};
    int rc = ctl(4u, &req, (uint32_t)sizeof req);
    if (rc != 0) VLOG("FSR4 NPU: remote_handle_control unsigned PD returned %d (continuing)", rc);
}

static int extract_ahb_dmabuf(qnn_ahb *b, uint64_t min_bytes) {
    pfn_ahb_get_native_handle get_nh = (pfn_ahb_get_native_handle)dlsym(RTLD_DEFAULT, "AHardwareBuffer_getNativeHandle");
    if (!get_nh) {
        b->lib_nativewin = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
        if (b->lib_nativewin) get_nh = (pfn_ahb_get_native_handle)dlsym(b->lib_nativewin, "AHardwareBuffer_getNativeHandle");
    }
    if (get_nh) {
        const fsr4_native_handle *nh = get_nh(b->ahb);
        if (nh && nh->numFds > 0 && nh->numFds <= 32) {
            for (int i = 0; i < nh->numFds; i++) {
                int f = nh->data[i];
                if (f < 0) continue;
                off_t sz = lseek(f, 0, SEEK_END);
                if (sz >= 0) lseek(f, 0, SEEK_SET);
                if (sz >= (off_t)min_bytes) {
                    int dupfd = dup(f);
                    if (dupfd >= 0) return dupfd;
                }
            }
        }
    }
    int sv[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    int s = AHardwareBuffer_sendHandleToUnixSocket(b->ahb, sv[0]);
    if (s != 0) { close(sv[0]); close(sv[1]); return -1; }
    char payload[256], cbuf[CMSG_SPACE(sizeof(int) * 16)];
    struct iovec iov = {payload, sizeof payload};
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof cbuf;
    ssize_t nr = recvmsg(sv[1], &msg, MSG_CMSG_CLOEXEC);
    close(sv[0]);
    close(sv[1]);
    if (nr < 0) return -1;
    int out_fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
            int n = (int)((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            int *fds = (int *)CMSG_DATA(cm);
            for (int i = 0; i < n; i++) {
                off_t sz = fds[i] >= 0 ? lseek(fds[i], 0, SEEK_END) : -1;
                if (fds[i] >= 0 && sz >= 0) lseek(fds[i], 0, SEEK_SET);
                if (out_fd < 0 && fds[i] >= 0 && sz >= (off_t)min_bytes) out_fd = fds[i];
                else if (fds[i] >= 0) close(fds[i]);
            }
        }
    }
    return out_fd;
}

static void qnn_ahb_free(qnn_ahb *b) {
    if (b->mapped) { munmap(b->mapped, b->bytes); b->mapped = NULL; }
    if (b->dmabuf_fd >= 0) { close(b->dmabuf_fd); b->dmabuf_fd = -1; }
    if (b->ahb) { AHardwareBuffer_release(b->ahb); b->ahb = NULL; }
    if (b->lib_nativewin) { dlclose(b->lib_nativewin); b->lib_nativewin = NULL; }
    b->bytes = 0;
}

static int qnn_ahb_alloc(qnn_ahb *b, size_t bytes, size_t dline, const char *tag) {
    memset(b, 0, sizeof *b);
    b->dmabuf_fd = -1;
    b->bytes = bytes;

    AHardwareBuffer_Desc desc;
    memset(&desc, 0, sizeof desc);
    desc.width = (uint32_t)bytes;
    desc.height = 1;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_BLOB;
    desc.usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER;
    if (AHardwareBuffer_allocate(&desc, &b->ahb) != 0 || !b->ahb) {
        VRED_ONCE("%s: AHardwareBuffer_allocate(%zu B) failed", tag, bytes);
        qnn_ahb_free(b);
        return 0;
    }

    b->dmabuf_fd = extract_ahb_dmabuf(b, (uint64_t)bytes);
    if (b->dmabuf_fd < 0) {
        VRED_ONCE("%s: failed to extract AHardwareBuffer dmabuf fd", tag);
        qnn_ahb_free(b);
        return 0;
    }
    void *mp = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, b->dmabuf_fd, 0);
    if (mp == MAP_FAILED) {
        VRED_ONCE("%s: mmap dmabuf failed errno=%d", tag, errno);
        qnn_ahb_free(b);
        return 0;
    }
    b->mapped = (uint8_t *)mp;
    memset(b->mapped, 0, bytes);
    civac_range(b->mapped, bytes, dline);
    return 1;
}

static int apply_power_profile(qnn_rt *rt, const char *mode) {
    const QnnHtpDevice_Infrastructure_t *infra = NULL;
    if (!rt->Q->deviceGetInfrastructure || rt->Q->deviceGetInfrastructure(&infra) != QNN_SUCCESS_CODE || !infra || infra->infraType != QNN_HTP_DEVICE_INFRA_TYPE_PERF)
        return -1;
    rt->perf = &infra->perfInfra;
    if (!rt->perf->createPowerConfigId || !rt->perf->setPowerConfig) return -1;
    if (rt->perf->createPowerConfigId(0, 0, &rt->power_id) != QNN_SUCCESS_CODE) return -1;
    rt->has_power_id = 1;

    uint32_t corner = QNN_HTP_VCORNER_TURBO, hmx_corner = QNN_HTP_EXP_VCORNER_TUR;
    if (mode && !strcmp(mode, "burst")) {
        corner = QNN_HTP_VCORNER_MAX;
        hmx_corner = QNN_HTP_EXP_VCORNER_MAX;
    } else if (mode && (!strcmp(mode, "balanced") || !strcmp(mode, "nom"))) {
        corner = QNN_HTP_VCORNER_NOM;
        hmx_corner = QNN_HTP_EXP_VCORNER_NOM;
    } else if (mode && !strcmp(mode, "low")) {
        corner = QNN_HTP_VCORNER_SVS;
        hmx_corner = QNN_HTP_EXP_VCORNER_SVS;
    }
    QnnHtpPerfInfrastructure_PowerConfig_t dcvs, lat, poll, hmx;
    memset(&dcvs, 0, sizeof dcvs);
    dcvs.option = QNN_HTP_POWER_OPT_DCVS_V3;
    dcvs.dcvsV3Config.contextId = rt->power_id;
    dcvs.dcvsV3Config.setDcvsEnable = 1;
    dcvs.dcvsV3Config.dcvsEnable = 1;
    dcvs.dcvsV3Config.powerMode = QNN_HTP_POWERMODE_PERF;
    dcvs.dcvsV3Config.setSleepLatency = 1;
    dcvs.dcvsV3Config.sleepLatency = 100;
    dcvs.dcvsV3Config.setSleepDisable = 1;
    dcvs.dcvsV3Config.sleepDisable = 1;
    dcvs.dcvsV3Config.setBusParams = 1;
    dcvs.dcvsV3Config.busVoltageCornerMin = corner;
    dcvs.dcvsV3Config.busVoltageCornerTarget = corner;
    dcvs.dcvsV3Config.busVoltageCornerMax = corner;
    dcvs.dcvsV3Config.setCoreParams = 1;
    dcvs.dcvsV3Config.coreVoltageCornerMin = corner;
    dcvs.dcvsV3Config.coreVoltageCornerTarget = corner;
    dcvs.dcvsV3Config.coreVoltageCornerMax = corner;

    memset(&lat, 0, sizeof lat);
    lat.option = QNN_HTP_POWER_OPT_RPC_CONTROL_LATENCY;
    lat.rpcControlLatencyConfig = 100;

    memset(&poll, 0, sizeof poll);
    poll.option = QNN_HTP_POWER_OPT_RPC_POLLING_TIME;
    poll.rpcPollingTimeConfig = 9999;

    memset(&hmx, 0, sizeof hmx);
    hmx.option = QNN_HTP_POWER_OPT_HMX_V2;
    hmx.hmxV2Config.hmxPickDefault = 0;
    hmx.hmxV2Config.hmxVoltageCornerMin = hmx_corner;
    hmx.hmxV2Config.hmxVoltageCornerTarget = hmx_corner;
    hmx.hmxV2Config.hmxVoltageCornerMax = hmx_corner;
    hmx.hmxV2Config.hmxPerfMode = QNN_HTP_CLK_PERF_HIGH;

    const QnnHtpPerfInfrastructure_PowerConfig_t *cfgs[] = {&dcvs, &lat, &poll, &hmx, NULL};
    if (rt->perf->setPowerConfig(rt->power_id, cfgs) != QNN_SUCCESS_CODE) {
        const QnnHtpPerfInfrastructure_PowerConfig_t *cfgs3[] = {&dcvs, &lat, &poll, NULL};
        if (rt->perf->setPowerConfig(rt->power_id, cfgs3) != QNN_SUCCESS_CODE) return -1;
    }
    return 0;
}

static void rt_teardown_locked(void) {
    qnn_rt *rt = &g_rt;
    if (rt->has_power_id && rt->perf) {
        QnnHtpPerfInfrastructure_PowerConfig_t dcvs, hmx;
        memset(&dcvs, 0, sizeof dcvs);
        dcvs.option = QNN_HTP_POWER_OPT_DCVS_V3;
        dcvs.dcvsV3Config.contextId = rt->power_id;
        dcvs.dcvsV3Config.setDcvsEnable = 1;
        dcvs.dcvsV3Config.setSleepLatency = 1;
        dcvs.dcvsV3Config.setSleepDisable = 1;
        dcvs.dcvsV3Config.setBusParams = 1;
        dcvs.dcvsV3Config.busVoltageCornerMin = QNN_HTP_VCORNER_DISABLE;
        dcvs.dcvsV3Config.busVoltageCornerTarget = QNN_HTP_VCORNER_DISABLE;
        dcvs.dcvsV3Config.busVoltageCornerMax = QNN_HTP_VCORNER_DISABLE;
        dcvs.dcvsV3Config.setCoreParams = 1;
        dcvs.dcvsV3Config.coreVoltageCornerMin = QNN_HTP_VCORNER_DISABLE;
        dcvs.dcvsV3Config.coreVoltageCornerTarget = QNN_HTP_VCORNER_DISABLE;
        dcvs.dcvsV3Config.coreVoltageCornerMax = QNN_HTP_VCORNER_DISABLE;
        memset(&hmx, 0, sizeof hmx);
        hmx.option = QNN_HTP_POWER_OPT_HMX_V2;
        hmx.hmxV2Config.hmxVoltageCornerMin = QNN_HTP_EXP_VCORNER_DISABLE;
        hmx.hmxV2Config.hmxVoltageCornerTarget = QNN_HTP_EXP_VCORNER_DISABLE;
        hmx.hmxV2Config.hmxVoltageCornerMax = QNN_HTP_EXP_VCORNER_DISABLE;
        const QnnHtpPerfInfrastructure_PowerConfig_t *cfgs[] = {&dcvs, &hmx, NULL};
        if (rt->perf->setPowerConfig) rt->perf->setPowerConfig(rt->power_id, cfgs);
        if (rt->perf->destroyPowerConfigId) rt->perf->destroyPowerConfigId(rt->power_id);
        rt->has_power_id = 0;
    }
    if (rt->device && rt->Q && rt->Q->deviceFree) rt->Q->deviceFree(rt->device);
    if (rt->backend && rt->Q && rt->Q->backendFree) rt->Q->backendFree(rt->backend);
    if (rt->logger && rt->Q && rt->Q->logFree) rt->Q->logFree(rt->logger);
    if (rt->lib_htp) dlclose(rt->lib_htp);
    if (rt->lib_sys) dlclose(rt->lib_sys);
    if (rt->lib_cdsp) dlclose(rt->lib_cdsp);
    memset(rt, 0, sizeof *rt);
}

static int rt_acquire_locked(const char *fsr4_dir, const char *power_mode) {
    if (g_rt.refs > 0) {
        g_rt.refs++;
        return 1;
    }
    memset(&g_rt, 0, sizeof g_rt);
    g_rt.dline = query_dcache_line();
    snprintf(g_rt.power_mode, sizeof g_rt.power_mode, "%s", (power_mode && *power_mode) ? power_mode : "turbo");

    ensure_adsp_path(fsr4_dir);
    request_unsigned_pd(&g_rt);

    g_rt.lib_sys = dlopen("libQnnSystem.so", RTLD_NOW | RTLD_LOCAL);
    g_rt.lib_htp = dlopen("libQnnHtp.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_rt.lib_sys || !g_rt.lib_htp) {
        VRED_ONCE("FSR4 NPU: dlopen QNN failed: %s", dlerror());
        rt_teardown_locked();
        return 0;
    }

    pfn_qnn_sys_get_providers sys_gp = (pfn_qnn_sys_get_providers)dlsym(g_rt.lib_sys, "QnnSystemInterface_getProviders");
    pfn_qnn_get_providers qnn_gp = (pfn_qnn_get_providers)dlsym(g_rt.lib_htp, "QnnInterface_getProviders");
    const QnnSystemInterface_t **slist = NULL;
    const QnnInterface_t **qlist = NULL;
    uint32_t nsys = 0, nqnn = 0;
    if (!sys_gp || !qnn_gp || sys_gp(&slist, &nsys) != QNN_SUCCESS_CODE || qnn_gp(&qlist, &nqnn) != QNN_SUCCESS_CODE || !slist || !qlist) {
        VRED_ONCE("FSR4 NPU: QNN provider discovery failed");
        rt_teardown_locked();
        return 0;
    }

    for (uint32_t i = 0; i < nsys; i++) {
        if (slist[i] && slist[i]->systemApiVersion.major == 1 && slist[i]->systemApiVersion.minor >= 11) { g_rt.S = &slist[i]->v1_11; break; }
    }
    for (uint32_t i = 0; i < nqnn; i++) {
        if (qlist[i] && qlist[i]->apiVersion.coreApiVersion.major == 2 && qlist[i]->apiVersion.coreApiVersion.minor >= 36) { g_rt.Q = &qlist[i]->v2_36; break; }
    }
    if (!g_rt.S || !g_rt.Q || !g_rt.S->systemContextCreate || !g_rt.S->systemContextGetBinaryInfo || !g_rt.S->systemContextFree ||
        !g_rt.Q->backendCreate || !g_rt.Q->deviceCreate || !g_rt.Q->contextCreateFromBinary ||
        !g_rt.Q->contextFree || !g_rt.Q->memDeRegister || !g_rt.Q->deviceFree || !g_rt.Q->backendFree ||
        !g_rt.Q->graphRetrieve || !g_rt.Q->graphExecute || !g_rt.Q->memRegister) {
        VRED_ONCE("FSR4 NPU: missing required QNN interface functions");
        rt_teardown_locked();
        return 0;
    }

    if (g_rt.Q->logCreate) {
        uint32_t qll = qnn_log_verbose() ? QNN_LOG_LEVEL_INFO : QNN_LOG_LEVEL_WARN;
        g_rt.Q->logCreate(qnn_log_cb, qll, &g_rt.logger);
    }
    if (g_rt.Q->backendCreate(g_rt.logger, NULL, &g_rt.backend) != QNN_SUCCESS_CODE || !g_rt.backend) {
        VRED_ONCE("FSR4 NPU: backendCreate failed");
        rt_teardown_locked();
        return 0;
    }

    QnnHtpDevice_CustomConfig_t pd_cfg;
    memset(&pd_cfg, 0, sizeof pd_cfg);
    pd_cfg.option = QNN_HTP_DEVICE_CONFIG_OPTION_SIGNEDPD;
    pd_cfg.useSignedProcessDomain.deviceId = 0;
    pd_cfg.useSignedProcessDomain.useSignedProcessDomain = false;
    QnnDevice_Config_t dev_cfg;
    memset(&dev_cfg, 0, sizeof dev_cfg);
    dev_cfg.option = QNN_DEVICE_CONFIG_OPTION_CUSTOM;
    dev_cfg.customConfig = &pd_cfg;
    const QnnDevice_Config_t *dev_cfgs[] = {&dev_cfg, NULL};
    Qnn_ErrorHandle_t de = g_rt.Q->deviceCreate(g_rt.logger, dev_cfgs, &g_rt.device);
    if (de != QNN_SUCCESS_CODE || !g_rt.device) {
        VRED_ONCE("FSR4 NPU: deviceCreate failed rc=0x%llx", (unsigned long long)de);
        rt_teardown_locked();
        return 0;
    }

    if (apply_power_profile(&g_rt, g_rt.power_mode) == 0)
        VLOG("FSR4 NPU: HTP runtime initialized (power=%s)", g_rt.power_mode);
    else
        VLOG("FSR4 NPU: HTP runtime initialized without perf vote");

    g_rt.refs = 1;
    return 1;
}

static void rt_release_locked(void) {
    if (g_rt.refs <= 0) return;
    if (--g_rt.refs == 0) rt_teardown_locked();
}

static uint8_t *read_bin_file(const char *path, size_t *out_sz) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long len = ftell(f);
    if (len <= 0 || len > 128L * 1024L * 1024L || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = malloc((size_t)len);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    if (got != (size_t)len) { free(buf); return NULL; }
    *out_sz = (size_t)len;
    return buf;
}

static void tensor_fields(const Qnn_Tensor_t *t, uint32_t *rank, uint32_t **dims, uint32_t *dtype, const char **name, uint8_t **dyn, Qnn_QuantizeParams_t **qp) {
    if (t->version == QNN_TENSOR_VERSION_2) {
        if (rank) *rank = t->v2.rank;
        if (dims) *dims = t->v2.dimensions;
        if (dtype) *dtype = t->v2.dataType;
        if (name) *name = t->v2.name;
        if (dyn) *dyn = t->v2.isDynamicDimensions;
        if (qp) *qp = (Qnn_QuantizeParams_t *)&t->v2.quantizeParams;
    } else {
        if (rank) *rank = t->v1.rank;
        if (dims) *dims = t->v1.dimensions;
        if (dtype) *dtype = t->v1.dataType;
        if (name) *name = t->v1.name;
        if (dyn) *dyn = NULL;
        if (qp) *qp = (Qnn_QuantizeParams_t *)&t->v1.quantizeParams;
    }
}

static int clone_tensor(const Qnn_Tensor_t *src, Qnn_Tensor_t *dst, char **name_out, uint32_t **dims_out, uint8_t **dyn_out, void **qextra_out) {
    *dst = *src;
    uint32_t rank = 0, dtype = 0;
    uint32_t *sdims = NULL;
    uint8_t *sdyn = NULL;
    const char *sname = NULL;
    Qnn_QuantizeParams_t *sqp = NULL;
    tensor_fields(src, &rank, &sdims, &dtype, &sname, &sdyn, &sqp);
    (void)dtype;
    if (rank > 8) return 0;

    char *nc = sname ? strdup(sname) : strdup("");
    uint32_t *dc = (rank && sdims) ? malloc(rank * sizeof(uint32_t)) : NULL;
    uint8_t *dyc = (rank && sdyn) ? malloc(rank) : NULL;
    if (!nc || (rank && sdims && !dc) || (rank && sdyn && !dyc)) {
        free(nc); free(dc); free(dyc);
        return 0;
    }
    if (dc) memcpy(dc, sdims, rank * sizeof(uint32_t));
    if (dyc) memcpy(dyc, sdyn, rank);

    void *qx = NULL;
    Qnn_QuantizeParams_t qp = *sqp;
    if (qp.encodingDefinition == QNN_DEFINITION_DEFINED && qp.quantizationEncoding == QNN_QUANT_ENC_AXIS_SCALE_OFFSET &&
        qp.axisScaleOffsetEncoding.numScaleOffsets && qp.axisScaleOffsetEncoding.scaleOffset) {
        size_t bytes = qp.axisScaleOffsetEncoding.numScaleOffsets * sizeof(Qnn_ScaleOffset_t);
        qx = malloc(bytes);
        if (!qx) { free(nc); free(dc); free(dyc); return 0; }
        memcpy(qx, qp.axisScaleOffsetEncoding.scaleOffset, bytes);
        qp.axisScaleOffsetEncoding.scaleOffset = (Qnn_ScaleOffset_t *)qx;
    }

    if (dst->version == QNN_TENSOR_VERSION_2) {
        dst->v2.name = nc;
        dst->v2.dimensions = dc;
        dst->v2.isDynamicDimensions = dyc;
        dst->v2.quantizeParams = qp;
    } else {
        dst->v1.name = nc;
        dst->v1.dimensions = dc;
        dst->v1.quantizeParams = qp;
    }
    *name_out = nc;
    *dims_out = dc;
    *dyn_out = dyc;
    *qextra_out = qx;
    return 1;
}

static void graph_unload_locked(qnn_graph *g) {
    for (int i = 0; i < 2; ++i) {
        if (g->handle[i]) g_rt.Q->memDeRegister(&g->handle[i], 1);
        g->handle[i] = NULL;
    }
    if (g->ctx) { if (g_rt.Q && g_rt.Q->contextFree) g_rt.Q->contextFree(g->ctx, NULL); g->ctx = NULL; }
    for (int k = 0; k < 2; k++) {
        free(g->names[k]); g->names[k] = NULL;
        free(g->dims[k]); g->dims[k] = NULL;
        free(g->dyns[k]); g->dyns[k] = NULL;
        free(g->qextra[k]); g->qextra[k] = NULL;
    }
    g->graph = NULL;
    g->ready = 0;
}

// Each shader packs contiguous NHWC fp16. A mismatched external tensor could
// otherwise run past its registered slice even if the context deserializes.
static int tensor_matches(const Qnn_Tensor_t *t, int stage, int output) {
    static const uint32_t nhwc[2][2][4] = {
        {{1, 144, 240, 6}, {1, 144, 240, 4}},
        {{1, 272, 480, 24}, {1, 272, 480, 5}},
    };
    if (t->version != QNN_TENSOR_VERSION_1 && t->version != QNN_TENSOR_VERSION_2) return 0;
    uint32_t rank, dtype, *dims;
    uint8_t *dyn;
    tensor_fields(t, &rank, &dims, &dtype, NULL, &dyn, NULL);
    return rank == 4 && dtype == QNN_DATATYPE_FLOAT_16 && dims &&
           !memcmp(dims, nhwc[stage][output], sizeof nhwc[0][0]) &&
           (!dyn || !(dyn[0] | dyn[1] | dyn[2] | dyn[3]));
}

static int graph_load_locked(vka_fsr4_qnn_fg *q, int stage) {
    const char *tag = "FSR4 FG", *dir = q->dir, *file = fg_graph(stage);
    const qnn_ahb *buf = &q->buf;
    qnn_graph *g = &q->stages[stage];
    static const uint64_t offs[2][2] = {
        {VKA_FSR4_FG_S1_IN_OFF, VKA_FSR4_FG_S1_OUT_OFF},
        {VKA_FSR4_FG_S3_IN_OFF, VKA_FSR4_FG_S3_OUT_OFF},
    };
    char path[600];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    size_t bin_sz = 0;
    uint8_t *bin = read_bin_file(path, &bin_sz);
    if (!bin) {
        VRED_ONCE("%s: cannot read graph binary %s", tag, path);
        return 0;
    }

    QnnSystemContext_Handle_t sys_ctx = NULL;
    if (g_rt.S->systemContextCreate(&sys_ctx) != QNN_SUCCESS_CODE || !sys_ctx) {
        free(bin);
        return 0;
    }

    const QnnSystemContext_BinaryInfo_t *bi = NULL;
    Qnn_ContextBinarySize_t bi_sz = 0;
    if (g_rt.S->systemContextGetBinaryInfo(sys_ctx, bin, (uint64_t)bin_sz, &bi, &bi_sz) != QNN_SUCCESS_CODE || !bi) {
        g_rt.S->systemContextFree(sys_ctx);
        free(bin);
        return 0;
    }

    uint32_t ngraphs = 0;
    QnnSystemContext_GraphInfo_t *graphs = NULL;
    if (bi->version == 1) { ngraphs = bi->contextBinaryInfoV1.numGraphs; graphs = bi->contextBinaryInfoV1.graphs; }
    else if (bi->version == 2) { ngraphs = bi->contextBinaryInfoV2.numGraphs; graphs = bi->contextBinaryInfoV2.graphs; }
    else if (bi->version == 3) { ngraphs = bi->contextBinaryInfoV3.numGraphs; graphs = bi->contextBinaryInfoV3.graphs; }
    if (ngraphs != 1 || !graphs) {
        g_rt.S->systemContextFree(sys_ctx);
        free(bin);
        return 0;
    }

    const char *gname = NULL;
    uint32_t nin = 0, nout = 0;
    Qnn_Tensor_t *gin = NULL, *gout = NULL;
    if (graphs[0].version == 1) {
        gname = graphs[0].graphInfoV1.graphName;
        nin = graphs[0].graphInfoV1.numGraphInputs; gin = graphs[0].graphInfoV1.graphInputs;
        nout = graphs[0].graphInfoV1.numGraphOutputs; gout = graphs[0].graphInfoV1.graphOutputs;
    } else if (graphs[0].version == 2) {
        gname = graphs[0].graphInfoV2.graphName;
        nin = graphs[0].graphInfoV2.numGraphInputs; gin = graphs[0].graphInfoV2.graphInputs;
        nout = graphs[0].graphInfoV2.numGraphOutputs; gout = graphs[0].graphInfoV2.graphOutputs;
    } else if (graphs[0].version == 3) {
        gname = graphs[0].graphInfoV3.graphName;
        nin = graphs[0].graphInfoV3.numGraphInputs; gin = graphs[0].graphInfoV3.graphInputs;
        nout = graphs[0].graphInfoV3.numGraphOutputs; gout = graphs[0].graphInfoV3.graphOutputs;
    }
    if (!gname || !*gname || strlen(gname) >= 256 || nin != 1 || nout != 1 || !gin || !gout ||
        !tensor_matches(gin, stage, 0) || !tensor_matches(gout, stage, 1)) {
        VRED_ONCE("FSR4 FG: incompatible graph metadata for %s", file);
        g_rt.S->systemContextFree(sys_ctx);
        free(bin);
        return 0;
    }

    char gname_copy[256];
    snprintf(gname_copy, sizeof gname_copy, "%s", gname);

    for (int i = 0; i < 2; ++i) {
        if (!clone_tensor(i ? gout : gin, &g->io[i], &g->names[i], &g->dims[i], &g->dyns[i], &g->qextra[i])) {
            g_rt.S->systemContextFree(sys_ctx);
            free(bin);
            graph_unload_locked(g);
            return 0;
        }
    }
    g_rt.S->systemContextFree(sys_ctx);

    Qnn_ErrorHandle_t ce = g_rt.Q->contextCreateFromBinary(g_rt.backend, g_rt.device, NULL, bin, (uint64_t)bin_sz, &g->ctx, NULL);
    free(bin);
    if (ce != QNN_SUCCESS_CODE || !g->ctx) {
        VRED_ONCE("%s: contextCreateFromBinary(%s) failed rc=0x%llx", tag, file, (unsigned long long)ce);
        graph_unload_locked(g);
        return 0;
    }
    if (g_rt.Q->graphRetrieve(g->ctx, gname_copy, &g->graph) != QNN_SUCCESS_CODE || !g->graph) {
        VRED_ONCE("%s: graphRetrieve(%s) failed", tag, gname_copy);
        graph_unload_locked(g);
        return 0;
    }

    for (int io = 0; io < 2; io++) {
        uint32_t rank = 0, dtype = 0;
        uint32_t *dims = NULL;
        tensor_fields(&g->io[io], &rank, &dims, &dtype, NULL, NULL, NULL);
        QnnMemHtp_Descriptor_t hd;
        memset(&hd, 0, sizeof hd);
        hd.type = QNN_HTP_MEM_SHARED_BUFFER;
        hd.size = (uint64_t)buf->bytes;
        hd.sharedBufferConfig.fd = buf->dmabuf_fd;
        hd.sharedBufferConfig.offset = offs[stage][io];

        Qnn_MemDescriptor_t md;
        memset(&md, 0, sizeof md);
        md.memShape.numDim = rank;
        md.memShape.dimSize = dims;
        md.dataType = dtype;
        md.memType = QNN_MEM_TYPE_CUSTOM;
        md.customInfo = &hd;

        Qnn_ErrorHandle_t mr = g_rt.Q->memRegister(g->ctx, &md, 1, &g->handle[io]);
        if (mr != QNN_SUCCESS_CODE || !g->handle[io]) {
            VRED_ONCE("%s: memRegister(%s io=%d) failed rc=0x%llx", tag, file, io, (unsigned long long)mr);
            graph_unload_locked(g);
            return 0;
        }
        if (g->io[io].version == QNN_TENSOR_VERSION_2) {
            g->io[io].v2.memType = QNN_TENSORMEMTYPE_MEMHANDLE;
            g->io[io].v2.memHandle = g->handle[io];
        } else {
            g->io[io].v1.memType = QNN_TENSORMEMTYPE_MEMHANDLE;
            g->io[io].v1.memHandle = g->handle[io];
        }
    }
    g->ready = 1;
    VLOG("%s: loaded HTP graph %s (%s)", tag, file, gname_copy);
    return 1;
}

vka_fsr4_qnn_fg *vka_fsr4_qnn_fg_init(const char *fsr4_dir, const char *power_mode) {
    int arch = mlfg_device_arch();
    if (!arch || !fsr4_dir || !*fsr4_dir) return NULL;
    char dir[sizeof(((vka_fsr4_qnn_fg *)0)->dir)];
    if ((size_t)snprintf(dir, sizeof dir, "%s/v%d", fsr4_dir, arch) >= sizeof dir) return NULL;
    for (int i = 0; i < 2; ++i) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s", dir, fg_graph(i));
        if (access(path, R_OK)) return NULL;
    }
    vka_fsr4_qnn_fg *q = calloc(1, sizeof *q);
    if (!q) return NULL;
    q->buf.dmabuf_fd = -1;
    q->dline = query_dcache_line();
    snprintf(q->dir, sizeof q->dir, "%s", dir);

    if (!qnn_ahb_alloc(&q->buf, VKA_FSR4_FG_AHB_BYTES, q->dline, "FSR4 FG")) {
        vka_fsr4_qnn_fg_free(q);
        return NULL;
    }

    pthread_mutex_lock(&g_rt_mu);
    if (!rt_acquire_locked(fsr4_dir, power_mode)) {
        pthread_mutex_unlock(&g_rt_mu);
        vka_fsr4_qnn_fg_free(q);
        return NULL;
    }
    q->has_rt = 1;
    int ok = graph_load_locked(q, VKA_FSR4_FG_STAGE_FLOW) &&
             graph_load_locked(q, VKA_FSR4_FG_STAGE_FUSE);
    pthread_mutex_unlock(&g_rt_mu);

    if (!ok) {
        vka_fsr4_qnn_fg_free(q);
        return NULL;
    }
    VLOG("FSR4 FG: ready (graphs v%d, ahb=%u B, dmabuf=%d)", arch, VKA_FSR4_FG_AHB_BYTES, q->buf.dmabuf_fd);
    return q;
}

void *vka_fsr4_qnn_fg_ahb(const vka_fsr4_qnn_fg *q) { return q ? q->buf.ahb : NULL; }

int vka_fsr4_qnn_fg_exec(vka_fsr4_qnn_fg *q, int stage, double *out_ms) {
    if (!q || (stage != VKA_FSR4_FG_STAGE_FLOW && stage != VKA_FSR4_FG_STAGE_FUSE)) return 0;
    uint64_t in_off = (stage == VKA_FSR4_FG_STAGE_FLOW) ? VKA_FSR4_FG_S1_IN_OFF : VKA_FSR4_FG_S3_IN_OFF;
    size_t in_sz = (stage == VKA_FSR4_FG_STAGE_FLOW) ? VKA_FSR4_FG_S1_IN_BYTES : VKA_FSR4_FG_S3_IN_BYTES;
    uint64_t out_off = (stage == VKA_FSR4_FG_STAGE_FLOW) ? VKA_FSR4_FG_S1_OUT_OFF : VKA_FSR4_FG_S3_OUT_OFF;
    size_t out_sz = (stage == VKA_FSR4_FG_STAGE_FLOW) ? VKA_FSR4_FG_S1_OUT_BYTES : VKA_FSR4_FG_S3_OUT_BYTES;

    civac_range(q->buf.mapped + in_off, in_sz, q->dline);

    pthread_mutex_lock(&g_rt_mu);
    qnn_graph *g = &q->stages[stage];
    if (!g->ready) {
        pthread_mutex_unlock(&g_rt_mu);
        return 0;
    }
    double t0 = mono_ms();
    Qnn_ErrorHandle_t qe = g_rt.Q->graphExecute(g->graph, &g->io[0], 1, &g->io[1], 1, NULL, NULL);
    double dt = mono_ms() - t0;
    pthread_mutex_unlock(&g_rt_mu);

    civac_range(q->buf.mapped + out_off, out_sz, q->dline);
    if (out_ms) *out_ms = dt;
    if (qe != QNN_SUCCESS_CODE) {
        VRED_ONCE("FSR4 FG: QnnGraph_execute(stage=%d) failed rc=0x%llx", stage, (unsigned long long)qe);
        return 0;
    }
    return 1;
}

void vka_fsr4_qnn_fg_free(vka_fsr4_qnn_fg *q) {
    if (!q) return;
    pthread_mutex_lock(&g_rt_mu);
    for (int i = 0; i < 2; i++) {
        if (q->stages[i].ready || q->stages[i].ctx) graph_unload_locked(&q->stages[i]);
    }
    if (q->has_rt) {
        rt_release_locked();
        q->has_rt = 0;
    }
    pthread_mutex_unlock(&g_rt_mu);
    qnn_ahb_free(&q->buf);
    free(q);
}

#endif
