#pragma once
#include "vka_f4.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>

// What the launcher's overlay shows (nxhost_fsr4_status, Native.fsr4Status): whether the NPU or the GPU runs the network, or why the mode is not running; empty = not in use
// Snapshot dimensions and backend together. A submitted inference may never reach the game.
static pthread_mutex_t f4_mu = PTHREAD_MUTEX_INITIALIZER;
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

void f4_done(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh, enum f4_backend backend, uint32_t us, const char *state) {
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
    if (VKA_ENV("DM_VK_NDSR", 4) != 5 && VKA_ENV("DM_VK_DLSS", 4) != 5) return 0;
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
