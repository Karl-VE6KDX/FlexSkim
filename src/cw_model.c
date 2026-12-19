// SPDX-License-Identifier: GPL-3.0-or-later
/// @file cw_model.c
/// @brief DeepCW model through ONNX Runtime's C API, with the library loaded at run time (see cw_model.h).
#include "cw_model.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"
#include "onnxruntime_c_api.h"

#ifndef _WIN32
#include <dlfcn.h>
#endif

const char cw_model_chars[41] = {',', '.', '/', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '?',
                                 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N',
                                 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z', ' '};

// The model file, compiled in (cmake/embed.cmake).
extern const unsigned char cw_model_onnx[];
extern const size_t cw_model_onnx_len;

static pthread_mutex_t init_lock = PTHREAD_MUTEX_INITIALIZER;
static bool tried, ready;
static char err[256] = "not loaded";
static char ort_version[32];
static const OrtApi *ort;
static OrtEnv *env;
static OrtSession *session;
static OrtMemoryInfo *meminfo;

const char *cw_model_error(void) { return err; }
bool cw_model_ready(void) { return ready; }
const char *cw_model_ort_version(void) { return ort_version; }

typedef const OrtApiBase *(ORT_API_CALL *get_api_base_fn)(void);

static get_api_base_fn load_library(void) {
#ifdef _WIN32
    // Next to OctoSkim.exe first: Windows 11 has an older onnxruntime.dll in System32 that may lack our API version.
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    while (n > 0 && path[n - 1] != L'\\') --n;
    HMODULE h = NULL;
    if (n > 0 && n + 20 < MAX_PATH) {
        wcscpy(path + n, L"onnxruntime.dll");
        h = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    if (!h) h = LoadLibraryW(L"onnxruntime.dll");
    if (!h) {
        snprintf(err, sizeof(err), "onnxruntime.dll not found next to OctoSkim.exe");
        return NULL;
    }
    return (get_api_base_fn) (void *) GetProcAddress(h, "OrtGetApiBase");
#else
    // Next to the program, then the installed copy (/usr/lib/octoskim), then the system's.
    char exe[512], path[600];
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    void *h = NULL;
    if (n > 0) {
        exe[n] = '\0';
        char *sl = strrchr(exe, '/');
        if (sl) *sl = '\0';
        snprintf(path, sizeof(path), "%s/libonnxruntime.so.1", exe);
        h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            snprintf(path, sizeof(path), "%s/../lib/octoskim/libonnxruntime.so.1", exe);
            h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        }
    }
    if (!h) h = dlopen("libonnxruntime.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        snprintf(err, sizeof(err), "libonnxruntime.so.1 not found (%s)", dlerror());
        return NULL;
    }
    return (get_api_base_fn) dlsym(h, "OrtGetApiBase");
#endif
}

static bool check(OrtStatus *st, const char *what) {
    if (!st) return true;
    snprintf(err, sizeof(err), "%s: %s", what, ort->GetErrorMessage(st));
    ort->ReleaseStatus(st);
    return false;
}

int cw_model_init(void) {
    pthread_mutex_lock(&init_lock);
    if (tried) {
        pthread_mutex_unlock(&init_lock);
        return ready ? 0 : -1;
    }
    tried = true;
    get_api_base_fn get = load_library();
    if (!get) {
        if (!strcmp(err, "not loaded")) snprintf(err, sizeof(err), "ONNX Runtime has no OrtGetApiBase");
        goto fail;
    }
    const OrtApiBase *base = get();
    snprintf(ort_version, sizeof(ort_version), "%s", base->GetVersionString());
    ort = base->GetApi(ORT_API_VERSION);
    if (!ort) {
        snprintf(err, sizeof(err), "ONNX Runtime %s is too old (need API %d)", ort_version, ORT_API_VERSION);
        goto fail;
    }
    OrtSessionOptions *opt = NULL;
    if (!check(ort->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "octoskim", &env), "CreateEnv")) goto fail;
    if (!check(ort->CreateSessionOptions(&opt), "CreateSessionOptions")) goto fail;
    // One thread per call: OctoSkim runs one decoder thread per band, so the bands use the cores.
    check(ort->SetIntraOpNumThreads(opt, 1), "SetIntraOpNumThreads");
    check(ort->SetInterOpNumThreads(opt, 1), "SetInterOpNumThreads");
    check(ort->SetSessionGraphOptimizationLevel(opt, ORT_ENABLE_ALL), "SetSessionGraphOptimizationLevel");
    // Batch sizes change every round; ONNX Runtime's memory patterns keep a plan for every shape it has seen
    // (VE6KDX's 0.15.0: 750 MB with 4 bands; one band 326 -> 237 MB without them, same CPU).
    check(ort->DisableMemPattern(opt), "DisableMemPattern");
    const bool ok = check(ort->CreateSessionFromArray(env, cw_model_onnx, cw_model_onnx_len, opt, &session),
                          "loading the CW model");
    ort->ReleaseSessionOptions(opt);
    if (!ok) goto fail;
    if (!check(ort->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &meminfo), "CreateCpuMemoryInfo"))
        goto fail;
    ready = true;
    snprintf(err, sizeof(err), "ok");
    fprintf(stderr, "[cw] CW decoder ready (DeepCW model, ONNX Runtime %s)\n", ort_version);
    pthread_mutex_unlock(&init_lock);
    return 0;
fail:
    fprintf(stderr, "[cw] CW decoding is off: %s\n", err);
    pthread_mutex_unlock(&init_lock);
    return -1;
}

int cw_model_run(const float *in, int batch, int T, float *out) {
    if (!ready || batch <= 0 || T <= 0) return -1;
    const int64_t in_shape[4] = {batch, 1, T, CW_MODEL_BINS};
    const int To = cw_model_out_len(T);
    const int64_t out_shape[3] = {batch, To, CW_MODEL_CLASSES};
    OrtValue *iv = NULL, *ov = NULL;
    int rc = -1;
    if (!check(ort->CreateTensorWithDataAsOrtValue(meminfo, (void *) in, (size_t) batch * T * CW_MODEL_BINS * sizeof(float),
                                                   in_shape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &iv),
               "input tensor"))
        goto out;
    if (!check(ort->CreateTensorWithDataAsOrtValue(meminfo, out, (size_t) batch * To * CW_MODEL_CLASSES * sizeof(float),
                                                   out_shape, 3, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &ov),
               "output tensor"))
        goto out;
    static const char *in_names[] = {"spectrogram"}, *out_names[] = {"log_probs"};
    const OrtValue *ins[] = {iv};
    if (!check(ort->Run(session, NULL, in_names, ins, 1, out_names, 1, &ov), "run")) {
        static int logged;
        if (logged++ < 5) fprintf(stderr, "[cw] model run failed: %s\n", err);
        goto out;
    }
    rc = 0;
out:
    if (iv) ort->ReleaseValue(iv);
    if (ov) ort->ReleaseValue(ov);
    return rc;
}
