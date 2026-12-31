// SPDX-License-Identifier: GPL-3.0-or-later
#include "channel.h"
#include <stdlib.h>
#include <sys/time.h>

// The game's process hosts one title. Binder supplies one private socket per
// graph, then frame submission uses only the socket and the imported buffer.
static JavaVM *vm;
static jclass bridge;
static jmethodID open_channel;
JNIEXPORT void JNICALL Java_dev_nxnative_android_NpuLink_attach(JNIEnv *env, jclass cls) {
    if (bridge) return;
    (*env)->GetJavaVM(env, &vm);
    open_channel = (*env)->GetStaticMethodID(env, cls, "open", "()I");
    if (open_channel) bridge = (*env)->NewGlobalRef(env, cls);
}

static int channel(void) {
    if (!bridge) return -1;
    JNIEnv *env;
    int attached = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK) return -1;
    int fd = (*env)->CallStaticIntMethod(env, bridge, open_channel);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        fd = -1;
    }
    if (attached) (*vm)->DetachCurrentThread(vm);
    return fd;
}

typedef struct { int fd; AHardwareBuffer *buffer; } Graph;
struct wl_fsr4_qnn { Graph graph; };
struct vka_fsr4_qnn_fg { Graph graph; };

static unsigned mode_id(const char *name) {
    for (unsigned i = 0; name && i < MODE_COUNT; ++i)
        if (!strcmp(name, modes[i])) return i;
    return 0;
}

static void release(Graph *g) {
    if (g->fd >= 0) close(g->fd);
    if (g->buffer) AHardwareBuffer_release(g->buffer);
}

static bool start(Graph *g, Request r, uint32_t size) {
    g->fd = channel();
    if (g->fd < 0) return false;
    struct timeval timeout = {.tv_sec = 45}; // first graph compilation is asynchronous
    AHardwareBuffer_Desc desc;
    if (setsockopt(g->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0 &&
        transfer(g->fd, &r, sizeof r, true) &&
        AHardwareBuffer_recvHandleFromUnixSocket(g->fd, &g->buffer) == 0) {
        AHardwareBuffer_describe(g->buffer, &desc);
        timeout = (struct timeval){.tv_usec = 250000};
        if (desc.format == AHARDWAREBUFFER_FORMAT_BLOB && desc.width >= size &&
            setsockopt(g->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0 &&
            setsockopt(g->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) == 0) return true;
    }
    release(g);
    return false;
}

static int submit(Graph *g, Request r, double *ms) {
    Reply result;
    if (g->fd < 0) return 0;
    if (!transfer(g->fd, &r, sizeof r, true) || !transfer(g->fd, &result, sizeof result, false)) {
        close(g->fd);
        g->fd = -1; // never reuse an interrupted reply on a later frame
        return 0;
    }
    if (ms) *ms = result.micros * .001;
    return result.ok == 1;
}

wl_fsr4_qnn *wl_fsr4_qnn_init_wpack_layout(const char *root, const char *pack, const char *cache,
        const char *graph, const char *mode, size_t bytes, const uint64_t in[2], const uint64_t out[2]) {
    bool small = strstr(pack, "/720_") != NULL;
    F4Layout layout = f4_layout(small);
    if (bytes != 2u * layout.stride || in[0] || in[1] != layout.stride ||
        out[0] != layout.output || out[1] != layout.stride + layout.output) return NULL;
    Request r = {small ? SMALL : LITE, strstr(graph, "_i8") != NULL, mode_id(mode)};
    wl_fsr4_qnn *q = calloc(1, sizeof *q);
    if (q && start(&q->graph, r, bytes)) return q;
    free(q);
    return NULL;
}
const char *wl_fsr4_qnn_last_error(void) { return "NPU support unavailable"; }
void *wl_fsr4_qnn_ahb(const wl_fsr4_qnn *q) { return q->graph.buffer; }
void *wl_fsr4_qnn_mapped(const wl_fsr4_qnn *q) { return NULL; }
int wl_fsr4_qnn_set_power_mode(wl_fsr4_qnn *q, const char *mode) {
    return q && submit(&q->graph, (Request){POWER, 0, mode_id(mode)}, NULL);
}
int wl_fsr4_qnn_exec_offsets_zc(wl_fsr4_qnn *q, int slot, uint64_t in, uint32_t in_bytes,
        uint64_t out, uint32_t out_bytes, int shared, double *ms) {
    return q && shared && (unsigned)slot <= 1 && submit(&q->graph, (Request){EXEC, slot, 0}, ms);
}
void wl_fsr4_qnn_free(wl_fsr4_qnn *q) {
    if (q) { release(&q->graph); free(q); }
}

#if NX_FSR4_NPU
vka_fsr4_qnn_fg *vka_fsr4_qnn_fg_init(const char *dir, const char *mode) {
    vka_fsr4_qnn_fg *q = calloc(1, sizeof *q);
    if (q && start(&q->graph, (Request){FRAME, 0, mode_id(mode)}, VKA_FSR4_FG_AHB_BYTES)) return q;
    free(q);
    return NULL;
}
void *vka_fsr4_qnn_fg_ahb(const vka_fsr4_qnn_fg *q) { return q->graph.buffer; }
int vka_fsr4_qnn_fg_exec(vka_fsr4_qnn_fg *q, int stage, double *ms) {
    return q && (unsigned)stage <= 1 && submit(&q->graph, (Request){EXEC, stage, 0}, ms);
}
void vka_fsr4_qnn_fg_free(vka_fsr4_qnn_fg *q) {
    if (q) { release(&q->graph); free(q); }
}
#endif
