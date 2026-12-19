#include <android/log.h>
#include <jni.h>
#include <nxformat.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    nxformat_cancel *cancel;
    uint64_t total;
    atomic_int percent;
} Conversion;

// NXFormat serializes callbacks for one run. Only the percentage is shared
// with the Android service thread. Totals are deltas, progress is cumulative.
static int progress_line(Conversion *job, const char *line) {
    uint64_t bytes;
    if (sscanf(line, "@TOTAL\t%" SCNu64, &bytes) == 1) {
        job->total += bytes;
        return 1;
    }
    if (sscanf(line, "@PROGRESS\t%" SCNu64, &bytes) != 1) return 0;
    if (job->total) {
        // Rereads can exceed the estimate. Reserve completion for validation.
        int percent = bytes >= job->total ? 99 : (int)(100.0 * bytes / job->total);
        if (percent > atomic_load(&job->percent)) atomic_store(&job->percent, percent);
    }
    return 1;
}

JNIEXPORT jlong JNICALL Java_dev_nxnative_android_NxConvertService_createToken(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    Conversion *job = calloc(1, sizeof *job);
    if (!job) return 0;
    job->cancel = nxformat_cancel_new();
    atomic_init(&job->percent, 0);
    return (jlong)(uintptr_t)job;
}

JNIEXPORT jint JNICALL Java_dev_nxnative_android_NxConvertService_percent(JNIEnv *env, jclass cls, jlong token) {
    (void)env;
    (void)cls;
    return atomic_load(&((Conversion *)(uintptr_t)token)->percent);
}

JNIEXPORT void JNICALL Java_dev_nxnative_android_NxConvertService_cancelToken(JNIEnv *env, jclass cls, jlong token) {
    (void)env;
    (void)cls;
    nxformat_cancel_set(((Conversion *)(uintptr_t)token)->cancel);
}

JNIEXPORT void JNICALL Java_dev_nxnative_android_NxConvertService_freeToken(JNIEnv *env, jclass cls, jlong token) {
    (void)env;
    (void)cls;
    Conversion *job = (Conversion *)(uintptr_t)token;
    nxformat_cancel_free(job->cancel);
    free(job);
}

static void log_line(void *user, int is_error, const char *line) {
    if (!is_error && progress_line(user, line)) return;
    __android_log_write(is_error ? ANDROID_LOG_WARN : ANDROID_LOG_INFO, "asterwake-nxconvert", line);
}

JNIEXPORT jstring JNICALL Java_dev_nxnative_android_NxConvertService_convert(
        JNIEnv *env, jclass cls, jint fd, jstring output, jboolean switch2, jint temp_mib, jlong token) {
    (void)cls;
    const char *dest = (*env)->GetStringUTFChars(env, output, NULL);
    if (!dest) return NULL;
    char source[40], budget[16], why[512] = {0};
    snprintf(source, sizeof source, "/proc/self/fd/%d", fd);
    snprintf(budget, sizeof budget, "%d", temp_mib);
    const char *args[] = {
        "pack-nup", source, dest, "--platform", switch2 ? "switch2" : "switch1",
        "--workers", "2", "--memory-mib", "2048", "--temp-mib", budget, "--skip-dlc", "--no-trail", "--frontend",
    };
    Conversion *job = (Conversion *)(uintptr_t)token;
    int rc = nxformat_run(args, sizeof args / sizeof *args, log_line, job, job->cancel, why, sizeof why);
    (*env)->ReleaseStringUTFChars(env, output, dest);
    return rc ? (*env)->NewStringUTF(env, *why ? why : "NXConvert failed.") : NULL;
}

// Both commands verify the full NUP and NX before the launcher replaces a file.
JNIEXPORT jstring JNICALL Java_dev_nxnative_android_NxConvertService_verify(
        JNIEnv *env, jclass cls, jstring nup, jstring archive, jstring index_path, jboolean restore, jlong token) {
    (void)cls;
    const char *source = (*env)->GetStringUTFChars(env, nup, NULL);
    if (!source) return NULL;
    const char *nx = (*env)->GetStringUTFChars(env, archive, NULL);
    if (!nx) {
        (*env)->ReleaseStringUTFChars(env, nup, source);
        return NULL;
    }
    const char *index = (*env)->GetStringUTFChars(env, index_path, NULL);
    if (!index) {
        (*env)->ReleaseStringUTFChars(env, archive, nx);
        (*env)->ReleaseStringUTFChars(env, nup, source);
        return NULL;
    }
    char why[512] = {0};
    const char *args[] = {restore ? "restore-nup" : "index-nup", source, nx, index, "--frontend"};
    Conversion *job = (Conversion *)(uintptr_t)token;
    int rc = nxformat_run(args, sizeof args / sizeof *args, log_line, job, job->cancel, why, sizeof why);
    (*env)->ReleaseStringUTFChars(env, index_path, index);
    (*env)->ReleaseStringUTFChars(env, archive, nx);
    (*env)->ReleaseStringUTFChars(env, nup, source);
    return rc ? (*env)->NewStringUTF(env, *why ? why : "NX verification failed.") : NULL;
}
