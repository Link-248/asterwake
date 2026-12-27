// Armada OS Hexagon NPU spatial super-resolution for agl NDSR hooks (DM_VK_NDSR=6).
// Talks directly to Armada's running fsr4npud daemon over its abstract AF_UNIX SOCK_SEQPACKET
// protocol (GPL-3.0-or-later, matching Vela npu/src/fsr4npu_proto.h) with zero-copy dma-buf
// VkBuffer import and VkEvent (E1/E2) GPU<->NPU handoff on a dedicated worker thread.
#if defined(__ANDROID__) && defined(NX_LINUX)
#include "vka.h"
#include "vka_armada_npusr_spv.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

// ---- Minimal fsr4npud wire protocol v1 (Vela npu/src/fsr4npu_proto.h) ----
#define ANPU_MAGIC    0x3450534Eu /* "NSP4" */
#define ANPU_VERSION  1u
#define ANPU_MAXT     4
#define ANPU_MAXFD    6
enum { ANPU_M_HELLO = 1, ANPU_M_INFO, ANPU_M_SETUP, ANPU_M_ALLOC, ANPU_M_SETUP_OK, ANPU_M_RUN, ANPU_M_DONE, ANPU_M_ERROR, ANPU_M_BYE };
enum { ANPU_F_EFD = 1u, ANPU_F_PINGPONG = 16u, ANPU_F_PINGPONG_OUT = 32u };

struct anpu_tdesc { uint32_t fd_idx, pad; uint64_t off, bytes; };
struct anpu_msg {
    uint32_t magic, type, version, flags;
    uint64_t seq;
    int32_t status; uint32_t ntensors;
    struct anpu_tdesc t[ANPU_MAXT];
    uint64_t total;
    uint64_t v[6];
    char text[64];
};
_Static_assert(sizeof(struct anpu_msg) == 248, "fsr4npu_msg size");

static uint64_t anpu_now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static int anpu_poll_retry(struct pollfd *fds, nfds_t nfds, int timeout_ms) {
    uint64_t end = timeout_ms > 0 ? anpu_now_ns() + (uint64_t)timeout_ms * 1000000ull : 0;
    int rem = timeout_ms;
    for (;;) {
        int r = poll(fds, nfds, rem);
        if (r >= 0 || errno != EINTR) return r;
        if (timeout_ms == 0) return 0;
        if (timeout_ms > 0) {
            uint64_t now = anpu_now_ns();
            if (now >= end) return 0;
            rem = (int)((end - now + 999999ull) / 1000000ull);
        }
    }
}
static int anpu_send(int sock, const struct anpu_msg *m, const int *fds, int nfd) {
    struct iovec io = {(void *)m, sizeof *m};
    char cm[CMSG_SPACE(sizeof(int) * ANPU_MAXFD)]; memset(cm, 0, sizeof cm);
    struct msghdr mh; memset(&mh, 0, sizeof mh); mh.msg_iov = &io; mh.msg_iovlen = 1;
    if (nfd > 0) {
        mh.msg_control = cm; mh.msg_controllen = CMSG_SPACE(sizeof(int) * nfd);
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * nfd);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)nfd);
    }
    ssize_t r; do { r = sendmsg(sock, &mh, MSG_NOSIGNAL); } while (r < 0 && errno == EINTR);
    return r == (ssize_t)sizeof *m ? 0 : -1;
}
static int anpu_recv(int sock, struct anpu_msg *m, int *fds, int *nfd, int timeout_ms) {
    struct pollfd p = {sock, POLLIN, 0};
    int pr = anpu_poll_retry(&p, 1, timeout_ms);
    if (pr <= 0) return pr == 0 ? -11 : -12;
    struct iovec io = {m, sizeof *m};
    char cm[CMSG_SPACE(sizeof(int) * ANPU_MAXFD)];
    struct msghdr mh; memset(&mh, 0, sizeof mh); mh.msg_iov = &io; mh.msg_iovlen = 1;
    mh.msg_control = cm; mh.msg_controllen = sizeof cm;
    ssize_t r; do { r = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC); } while (r < 0 && errno == EINTR);
    int n = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (int i = 0; i < k; i++) {
                int fd; memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
                if (fds && n < ANPU_MAXFD) fds[n++] = fd; else close(fd);
            }
        }
    }
    if (nfd) *nfd = n; else for (int i = 0; i < n; i++) close(fds[i]);
    if (r != (ssize_t)sizeof *m || m->magic != ANPU_MAGIC) {
        for (int i = 0; i < n && fds; i++) close(fds[i]);
        if (nfd) *nfd = 0;
        return -10;
    }
    return 0;
}
static int anpu_efd_write(int fd, uint64_t v) {
    ssize_t r; do { r = write(fd, &v, 8); } while (r < 0 && errno == EINTR);
    return r == 8 ? 0 : -12;
}
static int anpu_efd_wait(int done_fd, int sock, int timeout_ms) {
    struct pollfd p[2] = {{done_fd, POLLIN, 0}, {sock, POLLIN, 0}};
    int pr = anpu_poll_retry(p, 2, timeout_ms);
    if (pr <= 0) return pr == 0 ? -11 : -12;
    if (p[0].revents & POLLIN) {
        uint64_t v = 0; ssize_t rr;
        do { rr = read(done_fd, &v, 8); } while (rr < 0 && errno == EINTR);
        if (rr != 8) return -12;
        return v == 1 ? 0 : (v >= 2 ? -(int)(v - 2) : -1);
    }
    struct anpu_msg m;
    int r = anpu_recv(sock, &m, NULL, NULL, 0);
    return r ? r : (m.status ? m.status : -10);
}
// ---- Encoder-safe event recording (vkCmd*Event are not in vka_enc.c ENC_FNS) ----
typedef struct { VkCommandBuffer cb; VkEvent ev; } anpu_ev_arg;
static void anpu_cmd_set_e1(const void *p) {
    const anpu_ev_arg *a = p;
    vk.vkCmdSetEvent(a->cb, a->ev, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
}
static void anpu_cmd_wait_e2(const void *p) {
    const anpu_ev_arg *a = p;
    VkMemoryBarrier mb = {
        VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_MEMORY_READ_BIT,
    };
    vk.vkCmdWaitEvents(a->cb, 1, &a->ev, VK_PIPELINE_STAGE_HOST_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 1, &mb, 0, NULL, 0, NULL);
}
static void anpu_cmd_reset_e2(const void *p) {
    const anpu_ev_arg *a = p;
    vk.vkCmdResetEvent(a->cb, a->ev, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
}
static void anpu_enc_or_direct(void (*fn)(const void *), VkCommandBuffer cb, VkEvent ev) {
    anpu_ev_arg a = {cb, ev};
    if (!vka_enc_call(fn, &a, sizeof a)) fn(&a);
}

// ---- Armada NPU SR state ----
enum { ANPU_SLOTS = 8, ANPU_QCAP = 16 };
typedef struct { int slot, in_slot, out_slot; uint32_t gen; uint64_t seq; } anpu_job;

static struct {
    int pipe_state;   // 0 untried, 1 ready, -1 failed
    VkSampler samp;
    VkDescriptorSetLayout dsl_pack, dsl_unpack;
    VkPipelineLayout pl_pack, pl_unpack;
    VkPipeline p_pack, p_unpack[4];   // 0..1 exact (float/packed), 2..3 scaled (float/packed)

    int conn_state;   // 0 none, 1 active, -1 backing off
    uint64_t retry_at_ns;
    uint32_t miss_backoff_s;
    int miss_logged;
    char miss_sock[96];
    char sock_name[96];
    uint32_t iw, ih, ow, oh;
    int sock, kick_fd, done_fd, dmabuf_fd;
    VkBuffer buf;
    VkDeviceMemory mem;
    uint64_t total_bytes, in_bytes, out_bytes;
    uint64_t in_off[2], out_off[2];
    int has_pp2;
    uint32_t gen;
    uint64_t seq;

    VkEvent e1[ANPU_SLOTS], e2[ANPU_SLOTS];
    _Atomic int slot_busy[ANPU_SLOTS];
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t thr;
    int thr_up;
    _Atomic int quit;
    anpu_job q[ANPU_QCAP];
    int q_head, q_tail, q_count;

    uint64_t ok_frames, err_frames, e1_tmo_frames, stat_n;
    double stat_htp_sum_ms, stat_htp_max_ms;

    // 1-frame async NPU overlap state (DM_VK_NDSR_NPU_ASYNC=1, requires pp2=1).
    // When async_pend is set, HTP output in out[pend_buf_slot] is either already
    // finished (pend_ev_slot < 0, primed synchronously) or completes on e2[pend_ev_slot].
    int async_pend;
    int pend_ev_slot;
    int pend_buf_slot;
    uint32_t pend_gen;
    uint32_t pend_ow, pend_oh;
    uint64_t pend_frame;
} G = {
    .sock = -1, .kick_fd = -1, .done_fd = -1, .dmabuf_fd = -1,
    .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER,
};

static void anpu_atexit(void) {
    atomic_store_explicit(&G.quit, 1, memory_order_release);
    for (int i = 0; i < ANPU_SLOTS; i++)
        if (G.e2[i] && atomic_load_explicit(&G.slot_busy[i], memory_order_acquire))
            vk.vkSetEvent(V.dev, G.e2[i]);
    pthread_mutex_lock(&G.mu);
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.mu);
}
static void *anpu_worker_main(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&G.mu);
        while (!G.q_count && !atomic_load_explicit(&G.quit, memory_order_acquire))
            pthread_cond_wait(&G.cv, &G.mu);
        if (atomic_load_explicit(&G.quit, memory_order_acquire)) {
            while (G.q_count) {
                anpu_job j = G.q[G.q_head];
                G.q_head = (G.q_head + 1) % ANPU_QCAP; G.q_count--;
                vk.vkSetEvent(V.dev, G.e2[j.slot]);
                atomic_store_explicit(&G.slot_busy[j.slot], 0, memory_order_release);
            }
            pthread_mutex_unlock(&G.mu);
            return NULL;
        }
        anpu_job j = G.q[G.q_head];
        G.q_head = (G.q_head + 1) % ANPU_QCAP; G.q_count--;
        int sock = (G.conn_state == 1 && j.gen == G.gen) ? G.sock : -1;
        int kick_fd = G.kick_fd, done_fd = G.done_fd;
        pthread_mutex_unlock(&G.mu);

        uint64_t deadline = anpu_now_ns() + 2000000000ull;
        int seen = 0; VkResult er = VK_SUCCESS;
        for (int spin = 0; !atomic_load_explicit(&G.quit, memory_order_acquire); spin++) {
            er = vk.vkGetEventStatus(V.dev, G.e1[j.slot]);
            if (er == VK_EVENT_SET) { seen = 1; break; }
            if (er < 0 || anpu_now_ns() >= deadline) break;
            struct timespec ts = {0, spin < 32 ? 50000 : 200000};
            nanosleep(&ts, NULL);
        }
        int rc = -1; double htp_ms = 0.0;
        if (seen && sock >= 0 && kick_fd >= 0 && done_fd >= 0 && !atomic_load_explicit(&G.quit, memory_order_acquire)) {
            uint64_t t_kick = anpu_now_ns();
            uint64_t kv = 1ull | (j.in_slot == 1 ? (1ull << 32) : 0ull) | (j.out_slot == 1 ? (1ull << 33) : 0ull);
            rc = anpu_efd_write(kick_fd, kv);
            vk.vkResetEvent(V.dev, G.e1[j.slot]);
            if (rc == 0) rc = anpu_efd_wait(done_fd, sock, 100);
            htp_ms = (double)(anpu_now_ns() - t_kick) / 1e6;
        } else if (seen) {
            vk.vkResetEvent(V.dev, G.e1[j.slot]);
        }
        vk.vkSetEvent(V.dev, G.e2[j.slot]);
        atomic_store_explicit(&G.slot_busy[j.slot], 0, memory_order_release);

        pthread_mutex_lock(&G.mu);
        if (rc == 0) {
            G.ok_frames++; G.stat_n++; G.stat_htp_sum_ms += htp_ms;
            if (htp_ms > G.stat_htp_max_ms) G.stat_htp_max_ms = htp_ms;
            if (G.ok_frames == 1 || G.stat_n >= 300) {
                VLOGQ(present, "NDSR Armada NPU: %llu frames on @%s, HTP avg %.2f ms (max %.2f ms), errors %llu, e1_tmo %llu",
                      (unsigned long long)G.ok_frames, G.sock_name,
                      G.stat_n ? G.stat_htp_sum_ms / (double)G.stat_n : 0.0, G.stat_htp_max_ms,
                      (unsigned long long)G.err_frames, (unsigned long long)G.e1_tmo_frames);
                G.stat_n = 0; G.stat_htp_sum_ms = 0.0; G.stat_htp_max_ms = 0.0;
            }
        } else if (!seen) {
            G.e1_tmo_frames++;
            if (G.e1_tmo_frames <= 5) VRED("NDSR Armada NPU: E1 timeout on frame %llu (VkResult %d)", (unsigned long long)j.seq, er);
        } else {
            G.err_frames++;
            if (G.err_frames <= 5 || (G.err_frames % 60) == 0)
                VRED("NDSR Armada NPU: daemon execute error %d on @%s (%.2f ms); reconnecting", rc, G.sock_name, htp_ms);
            if (j.gen == G.gen && G.conn_state == 1) { G.conn_state = -1; G.retry_at_ns = anpu_now_ns() + 2000000000ull; }
        }
        pthread_cond_broadcast(&G.cv);
        pthread_mutex_unlock(&G.mu);
    }
}
static VkPipeline anpu_mk_pipe(VkPipelineLayout lay, const uint32_t *code, size_t sz) {
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sz, .pCode = code};
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vk.vkCreateShaderModule(V.dev, &mi, NULL, &mod)) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo ci = {
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"},
        .layout = lay,
    };
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    return r ? VK_NULL_HANDLE : p;
}

static int anpu_caps_ok(void) {
    static int checked = 0;
    if (checked) return checked > 0;
    if (!V.armada_dmabuf || !V.push_desc || !vk.vkCmdPushDescriptorSetKHR ||
        !vk.vkCreateEvent || !vk.vkCmdSetEvent || !vk.vkCmdWaitEvents || !vk.vkCmdResetEvent || !vk.vkSetEvent || !vk.vkGetEventStatus) {
        VLOGQ(present, "NDSR Armada NPU: unavailable (dmabuf=%d push=%d events=%d; SGSR 1 fallback)",
              V.armada_dmabuf, V.push_desc, vk.vkCmdWaitEvents != NULL);
        checked = -1;
        return 0;
    }
    checked = 1;
    return 1;
}

static int anpu_pipes_ready(void) {
    if (G.pipe_state) return G.pipe_state > 0;
    G.pipe_state = -1;
    if (!anpu_caps_ok()) return 0;
    VkSamplerCreateInfo si = {
        VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxLod = 0.25f,
    };
    if (vk.vkCreateSampler(V.dev, &si, NULL, &G.samp)) return 0;

    VkDescriptorSetLayoutBinding bp[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo dp = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
        .bindingCount = 2, .pBindings = bp,
    };
    VkPushConstantRange pcp = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 24};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &dp, NULL, &G.dsl_pack)) return 0;
    VkPipelineLayoutCreateInfo plp = {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &G.dsl_pack,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pcp,
    };
    if (vk.vkCreatePipelineLayout(V.dev, &plp, NULL, &G.pl_pack)) return 0;

    VkDescriptorSetLayoutBinding bu[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo du = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
        .bindingCount = 2, .pBindings = bu,
    };
    VkPushConstantRange pcu = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &du, NULL, &G.dsl_unpack)) return 0;
    VkPipelineLayoutCreateInfo plu = {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &G.dsl_unpack,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pcu,
    };
    if (vk.vkCreatePipelineLayout(V.dev, &plu, NULL, &G.pl_unpack)) return 0;

    G.p_pack = anpu_mk_pipe(G.pl_pack, vka_ndsr_npu_pack_s2d4, sizeof vka_ndsr_npu_pack_s2d4);
    G.p_unpack[0] = anpu_mk_pipe(G.pl_unpack, vka_ndsr_npu_unpack_d2s2, sizeof vka_ndsr_npu_unpack_d2s2);
    G.p_unpack[1] = anpu_mk_pipe(G.pl_unpack, vka_ndsr_npu_unpack_d2s2_packed, sizeof vka_ndsr_npu_unpack_d2s2_packed);
    G.p_unpack[2] = anpu_mk_pipe(G.pl_unpack, vka_ndsr_npu_unpack_d2s2_scale, sizeof vka_ndsr_npu_unpack_d2s2_scale);
    G.p_unpack[3] = anpu_mk_pipe(G.pl_unpack, vka_ndsr_npu_unpack_d2s2_scale_packed, sizeof vka_ndsr_npu_unpack_d2s2_scale_packed);
    if (!G.p_pack || !G.p_unpack[0] || !G.p_unpack[1] || !G.p_unpack[2] || !G.p_unpack[3]) {
        VRED("NDSR Armada NPU: pipeline create failed");
        return 0;
    }

    VkEventCreateInfo eci = {VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    for (int i = 0; i < ANPU_SLOTS; i++)
        if (vk.vkCreateEvent(V.dev, &eci, NULL, &G.e1[i]) || vk.vkCreateEvent(V.dev, &eci, NULL, &G.e2[i])) return 0;
    if (pthread_create(&G.thr, NULL, anpu_worker_main, NULL) != 0) return 0;
    G.thr_up = 1;
    atexit(anpu_atexit);
    G.pipe_state = 1;
    return 1;
}

static const char *anpu_pick_graph(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh,
                                   uint32_t *giw, uint32_t *gih, uint32_t *gow, uint32_t *goh) {
    if (iw < 320 || ih < 180 || iw >= ow || ih >= oh) return NULL;
    char m[32] = "";
    vka_env_str("DM_VK_NDSR_NPU_MODEL", m, sizeof m);
    // 360p -> 720p (2x NPU), and 360p -> 1080p (2x NPU -> 1.5x scaled unpack), plus
    // dynamic-res scenes <= 640x360 into 720p or 1080p (bilinear pack into 640x360).
    if (iw <= 640 && ih <= 360 && ((ow == 1280 && oh == 720) || (ow == 1920 && oh == 1080))) {
        *giw = 640; *gih = 360; *gow = 1280; *goh = 720;
        if (!strcmp(m, "fast") || !strcmp(m, "qsr")) return "fsr4npud_qsr_m2x_360_d2s2";
        return "fsr4npud_cunny_m2x_360_d2s2";
    }
    // 540p -> 1080p (2x NPU), plus dynamic-res scenes <= 960x540 into 1080p.
    if (iw <= 960 && ih <= 540 && ow == 1920 && oh == 1080) {
        *giw = 960; *gih = 540; *gow = 1920; *goh = 1080;
        if (!strcmp(m, "hq") || !strcmp(m, "cunny_hq") || !strcmp(m, "8x32")) return "fsr4npud_cunny_8x32_540_d2s2";
        if (!strcmp(m, "fast") || !strcmp(m, "qsr")) return "fsr4npud_qsr_m2x_540_d2s2";
        if (!strcmp(m, "light") || !strcmp(m, "sesr")) return "fsr4npud_sesr_m11_540_d2s2_fast";
        return "fsr4npud_cunny_4x32_540_d2s2";
    }
    return NULL;
}
typedef struct { VkBuffer buf; VkDeviceMemory mem; int sock, kick, done, dmabuf; } anpu_old;
static void anpu_free_old(void *p) {
    anpu_old *o = p;
    if (o->buf) vk.vkDestroyBuffer(V.dev, o->buf, NULL);
    if (o->mem) vk.vkFreeMemory(V.dev, o->mem, NULL);
    if (o->sock >= 0) {
        struct anpu_msg m; memset(&m, 0, sizeof m);
        m.magic = ANPU_MAGIC; m.version = ANPU_VERSION; m.type = ANPU_M_BYE;
        (void)send(o->sock, &m, sizeof m, MSG_NOSIGNAL | MSG_DONTWAIT);
        close(o->sock);
    }
    if (o->kick >= 0) close(o->kick);
    if (o->done >= 0) close(o->done);
    if (o->dmabuf >= 0) close(o->dmabuf);
    free(o);
}

static int anpu_import_dmabuf(int dmabuf_fd, uint64_t total, VkBuffer *out_buf, VkDeviceMemory *out_mem) {
    VkExternalMemoryBufferCreateInfo emb = {
        VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
    };
    VkBufferCreateInfo bci = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &emb,
        .size = total, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
    VkResult vr = vk.vkCreateBuffer(V.dev, &bci, NULL, &buf);
    if (vr) { VRED("NDSR Armada NPU: vkCreateBuffer %d", vr); return 0; }
    VkMemoryRequirements mr = {0}; vk.vkGetBufferMemoryRequirements(V.dev, buf, &mr);
    uint32_t bits = mr.memoryTypeBits;
    if (vk.vkGetMemoryFdPropertiesKHR) {
        VkMemoryFdPropertiesKHR fp = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
        if (vk.vkGetMemoryFdPropertiesKHR(V.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, dmabuf_fd, &fp) == VK_SUCCESS && fp.memoryTypeBits)
            bits &= fp.memoryTypeBits;
    }
    uint32_t mtype = vka_mem_type(bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (mtype == UINT32_MAX) mtype = vka_mem_type(bits, 0, 0);
    int dupfd = fcntl(dmabuf_fd, F_DUPFD_CLOEXEC, 3);
    if (mtype == UINT32_MAX || dupfd < 0) {
        if (dupfd >= 0) close(dupfd);
        vk.vkDestroyBuffer(V.dev, buf, NULL);
        return 0;
    }
    VkMemoryDedicatedAllocateInfo dai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = buf};
    VkImportMemoryFdInfoKHR imp = {
        VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .pNext = &dai,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = dupfd,
    };
    VkMemoryAllocateInfo mai = {
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp,
        .allocationSize = mr.size > total ? mr.size : total, .memoryTypeIndex = mtype,
    };
    if ((vr = vk.vkAllocateMemory(V.dev, &mai, NULL, &mem)) || (vr = vk.vkBindBufferMemory(V.dev, buf, mem, 0))) {
        if (!mem) close(dupfd); else vk.vkFreeMemory(V.dev, mem, NULL);
        vk.vkDestroyBuffer(V.dev, buf, NULL);
        VRED("NDSR Armada NPU: dma-buf import failed: %d", vr);
        return 0;
    }
    *out_buf = buf; *out_mem = mem;
    return 1;
}
static int anpu_connect_graph(const char *sock_name, uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {
    if (G.conn_state == 1 && !strcmp(G.sock_name, sock_name) && G.iw == iw && G.ih == ih && G.ow == ow && G.oh == oh)
        return 1;
    if (G.conn_state == -1 && (!G.miss_sock[0] || !strcmp(G.miss_sock, sock_name)) && anpu_now_ns() < G.retry_at_ns) return 0;

    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) return 0;
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
    size_t L = strlen(sock_name);
    if (L >= sizeof a.sun_path - 1) { close(s); return 0; }
    memcpy(a.sun_path + 1, sock_name, L);
    if (connect(s, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + L)) != 0) {
        close(s); G.conn_state = -1;
        int same = !strcmp(G.miss_sock, sock_name);
        if (!same) {
            snprintf(G.miss_sock, sizeof G.miss_sock, "%s", sock_name);
            G.miss_backoff_s = 3;
            G.miss_logged = 0;
        } else {
            G.miss_backoff_s = G.miss_backoff_s < 30 ? (G.miss_backoff_s * 2 > 30 ? 30 : G.miss_backoff_s * 2) : 30;
        }
        G.retry_at_ns = anpu_now_ns() + (uint64_t)G.miss_backoff_s * 1000000000ull;
        if (!G.miss_logged) {
            G.miss_logged = 1;
            VLOGQ(present, "NDSR Armada NPU: @%s not listening (SGSR 1 fallback)", sock_name);
        }
        return 0;
    }

    struct anpu_msg m; memset(&m, 0, sizeof m);
    m.magic = ANPU_MAGIC; m.version = ANPU_VERSION; m.type = ANPU_M_HELLO;
    if (anpu_send(s, &m, NULL, 0) || anpu_recv(s, &m, NULL, NULL, 2000) || m.type != ANPU_M_INFO || m.ntensors < 2) {
        close(s); G.conn_state = -1; G.retry_at_ns = anpu_now_ns() + 3000000000ull;
        VRED("NDSR Armada NPU: HELLO failed on @%s", sock_name);
        return 0;
    }
    uint64_t want_in = (uint64_t)(iw / 4) * (ih / 4) * 64ull;
    uint64_t want_out = (uint64_t)(ow / 2) * (oh / 2) * 16ull;
    if (m.t[0].bytes != want_in || m.t[1].bytes != want_out) {
        VRED("NDSR Armada NPU: @%s shape mismatch (%llu/%llu vs s2d4/d2s2 %llu/%llu)",
             sock_name, (unsigned long long)m.t[0].bytes, (unsigned long long)m.t[1].bytes,
             (unsigned long long)want_in, (unsigned long long)want_out);
        close(s); G.conn_state = -1; G.retry_at_ns = anpu_now_ns() + 10000000000ull;
        return 0;
    }
    uint64_t in_bytes = m.t[0].bytes, out_bytes = m.t[1].bytes;

    int kick_fd = eventfd(0, EFD_CLOEXEC), done_fd = eventfd(0, EFD_CLOEXEC);
    if (kick_fd < 0 || done_fd < 0) {
        if (kick_fd >= 0) close(kick_fd);
        if (done_fd >= 0) close(done_fd);
        close(s); return 0;
    }
    memset(&m, 0, sizeof m);
    m.magic = ANPU_MAGIC; m.version = ANPU_VERSION; m.type = ANPU_M_ALLOC;
    m.flags = ANPU_F_EFD | ANPU_F_PINGPONG | ANPU_F_PINGPONG_OUT;
    int efds[2] = {kick_fd, done_fd}, rfds[ANPU_MAXFD], rn = 0;
    if (anpu_send(s, &m, efds, 2) || anpu_recv(s, &m, rfds, &rn, 5000) || m.type != ANPU_M_SETUP_OK || rn < 1) {
        for (int i = 0; i < rn; i++) close(rfds[i]);
        close(kick_fd); close(done_fd); close(s);
        G.conn_state = -1; G.retry_at_ns = anpu_now_ns() + 3000000000ull;
        VRED("NDSR Armada NPU: ALLOC failed on @%s (status %d)", sock_name, m.status);
        return 0;
    }
    int dmabuf_fd = rfds[0];
    for (int i = 1; i < rn; i++) close(rfds[i]);
    uint64_t total = m.total, in0 = m.t[0].off, out0 = m.t[1].off, in1 = m.v[4], out1 = m.v[5];
    int has_pp2 = (in1 != 0 && out1 != 0);

    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!anpu_import_dmabuf(dmabuf_fd, total, &buf, &mem)) {
        close(dmabuf_fd); close(kick_fd); close(done_fd); close(s);
        G.conn_state = -1; G.retry_at_ns = anpu_now_ns() + 5000000000ull;
        return 0;
    }

    pthread_mutex_lock(&G.mu);
    if (G.buf || G.sock >= 0) {
        anpu_old *old = malloc(sizeof *old);
        if (old) {
            *old = (anpu_old){G.buf, G.mem, G.sock, G.kick_fd, G.done_fd, G.dmabuf_fd};
            vka_after(vka_fence_last(), anpu_free_old, old);
        }
    }
    G.buf = buf; G.mem = mem; G.sock = s; G.kick_fd = kick_fd; G.done_fd = done_fd; G.dmabuf_fd = dmabuf_fd;
    G.total_bytes = total; G.in_bytes = in_bytes; G.out_bytes = out_bytes;
    G.in_off[0] = in0; G.in_off[1] = has_pp2 ? in1 : in0;
    G.out_off[0] = out0; G.out_off[1] = has_pp2 ? out1 : out0;
    G.has_pp2 = has_pp2; G.iw = iw; G.ih = ih; G.ow = ow; G.oh = oh;
    snprintf(G.sock_name, sizeof G.sock_name, "%s", sock_name);
    G.miss_sock[0] = 0; G.miss_backoff_s = 0; G.miss_logged = 0;
    G.gen++; G.conn_state = 1;
    pthread_mutex_unlock(&G.mu);
    VLOGQ(present, "NDSR Armada NPU: connected @%s (%ux%u -> %ux%u, s2d4/d2s2, dmabuf %.2f MiB, pp2=%d)",
          G.sock_name, iw, ih, ow, oh, (double)total / (1024.0 * 1024.0), has_pp2);
    return 1;
}

static void anpu_drain_pending_async(VkCommandBuffer cb) {
    // Retire any unwaited async E2 on the GPU timeline before resetting async state
    // (on frame gaps, mode switches to sync, or target resizes) so no event slot leaks.
    if (G.async_pend && G.pend_ev_slot >= 0) {
        anpu_enc_or_direct(anpu_cmd_wait_e2, cb, G.e2[G.pend_ev_slot]);
        anpu_enc_or_direct(anpu_cmd_reset_e2, cb, G.e2[G.pend_ev_slot]);
    }
    G.async_pend = 0;
    G.pend_ev_slot = -1;
}

extern uint64_t vka_rp_frame(void);

int vka_armada_ndsr_npu(VkCommandBuffer cb, VkImageView va, VkImageLayout la,
                        VkImageView vb, VkImageLayout lb, int packed,
                        uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh, int sq) {
    if (!anpu_caps_ok()) return 0;
    uint32_t giw = 0, gih = 0, gow = 0, goh = 0;
    const char *sock_name = anpu_pick_graph(iw, ih, ow, oh, &giw, &gih, &gow, &goh);
    if (!sock_name) return 0;
    if (!anpu_connect_graph(sock_name, giw, gih, gow, goh)) return 0;
    if (!anpu_pipes_ready()) return 0;

    int slot = (int)(G.seq % ANPU_SLOTS);
    if (atomic_load_explicit(&G.slot_busy[slot], memory_order_acquire)) {
        pthread_mutex_lock(&G.mu);
        struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_nsec += 20000000L;   // 20 ms max wait
        if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
        while (atomic_load_explicit(&G.slot_busy[slot], memory_order_acquire)) {
            if (pthread_cond_timedwait(&G.cv, &G.mu, &dl) == ETIMEDOUT) break;
        }
        pthread_mutex_unlock(&G.mu);
        if (atomic_load_explicit(&G.slot_busy[slot], memory_order_acquire)) return 0;
    }
    int want_async = G.has_pp2 && (VKA_ENV("DM_VK_NDSR_NPU_ASYNC", 1) != 0);
    uint64_t cur_frame = vka_rp_frame();
    int use_async = want_async && G.async_pend && G.pend_gen == G.gen &&
                    G.pend_ow == ow && G.pend_oh == oh &&
                    (cur_frame == G.pend_frame + 1) && (G.pend_ev_slot != slot);
    if (G.async_pend && !use_async) anpu_drain_pending_async(cb);

    int buf_slot = use_async ? (G.pend_buf_slot ^ 1) : (G.has_pp2 ? (int)(G.seq & 1u) : 0);
    int tonemap = (int)VKA_ENV("DM_VK_NDSR_NPU_TONEMAP", 0);
    if (tonemap < 0 || tonemap > 2) tonemap = 0;

    // 1. Pack scene colour -> dma-buf S2D4 input tensor (exact texelFetch when iw/ih == giw/gih,
    //    bilinear resample into giw x gih for dynamic-resolution frames).
    vka_barrier(cb);
    VkDescriptorImageInfo src_ii = {G.samp, va, la};
    VkDescriptorBufferInfo in_bi = {G.buf, G.in_off[buf_slot], G.in_bytes};
    VkWriteDescriptorSet wp[2] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &src_ii},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &in_bi},
    };
    int32_t pc_pack[6] = {(int32_t)(giw / 4), (int32_t)(gih / 4), sq ? 1 : 0, tonemap, (int32_t)iw, (int32_t)ih};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.p_pack);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.pl_pack, 0, 2, wp);
    vk.vkCmdPushConstants(cb, G.pl_pack, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc_pack, pc_pack);
    vk.vkCmdDispatch(cb, ((giw / 4) + 7) / 8, ((gih / 4) + 7) / 8, 1);

    // 2. Flush GPU writes to DRAM so cDSP/HTP reads fresh input, then signal E1.
    VkMemoryBarrier mb_out = {
        VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT,
    };
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            0, 1, &mb_out, 0, NULL, 0, NULL);
    anpu_enc_or_direct(anpu_cmd_set_e1, cb, G.e1[slot]);

    uint64_t seq = ++G.seq;
    atomic_store_explicit(&G.slot_busy[slot], 1, memory_order_release);
    pthread_mutex_lock(&G.mu);
    if (G.q_count < ANPU_QCAP) {
        G.q[G.q_tail] = (anpu_job){slot, buf_slot, buf_slot, G.gen, seq};
        G.q_tail = (G.q_tail + 1) % ANPU_QCAP;
        G.q_count++;
        pthread_cond_signal(&G.cv);
    } else {
        vk.vkSetEvent(V.dev, G.e2[slot]);
        atomic_store_explicit(&G.slot_busy[slot], 0, memory_order_release);
    }
    pthread_mutex_unlock(&G.mu);

    // 3. Async steady-state: wait E2(N-1) (already set while frame N's 3D rendered -> ~0 ms stall)
    //    and unpack out[N-1], overlapping HTP(N) with frame N's HUD + frame N+1's 3D.
    //    Sync or prime frame: wait E2(N) and unpack out[N].
    int wait_ev_slot = use_async ? G.pend_ev_slot : slot;
    int unp_buf_slot = use_async ? G.pend_buf_slot : buf_slot;
    if (wait_ev_slot >= 0) anpu_enc_or_direct(anpu_cmd_wait_e2, cb, G.e2[wait_ev_slot]);

    // 4. Unpack dma-buf D2S2 output -> game's linear HDR target (exact 2x or scaled e.g. 720p -> 1080p).
    int scaled = (gow != ow || goh != oh);
    VkDescriptorBufferInfo out_bi = {G.buf, G.out_off[unp_buf_slot], G.out_bytes};
    VkDescriptorImageInfo dst_ii = {VK_NULL_HANDLE, vb, lb};
    VkWriteDescriptorSet wu[2] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &out_bi},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dst_ii},
    };
    int32_t pc_unp[5] = {(int32_t)giw, (int32_t)gih, (int32_t)ow, (int32_t)oh, tonemap};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.p_unpack[(scaled ? 2 : 0) + (packed ? 1 : 0)]);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.pl_unpack, 0, 2, wu);
    vk.vkCmdPushConstants(cb, G.pl_unpack, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc_unp, pc_unp);
    if (scaled) vk.vkCmdDispatch(cb, (ow + 15) / 16, (oh + 7) / 8, 1);
    else        vk.vkCmdDispatch(cb, (giw + 15) / 16, (gih + 7) / 8, 1);

    // 5. Reset the waited E2 on the GPU timeline after unpack completes, update async state, invalidate push tracking.
    if (wait_ev_slot >= 0) anpu_enc_or_direct(anpu_cmd_reset_e2, cb, G.e2[wait_ev_slot]);
    if (want_async) {
        G.async_pend = 1;
        G.pend_ev_slot = use_async ? slot : -1;
        G.pend_buf_slot = buf_slot;
        G.pend_gen = G.gen;
        G.pend_ow = ow;
        G.pend_oh = oh;
        G.pend_frame = cur_frame;
    } else {
        G.async_pend = 0;
        G.pend_ev_slot = -1;
    }
    static int logged_async = -1;
    if (logged_async != want_async) {
        logged_async = want_async;
        VLOGQ(present, "NDSR Armada NPU: schedule %s (DM_VK_NDSR_NPU_ASYNC=%d)",
              want_async ? "1-frame async overlap" : "same-frame sync", want_async);
    }
    vka_compute_push_invalidate();
    vka_barrier(cb);
    return 1;
}
#endif
