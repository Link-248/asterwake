// CPU-only NVN tests. A test can replace any renderer entry with a strong definition.
#include "gpu/nvn_mtl.h"
#include "gpu/nvn_capture.h"
#include "gpu/nvn_accel.h"
#include "gpu/nvn_timestamp.h"
#include "gpu/nvn_dirty.h"
#include "gpu/nvn_deswizzle.h"
#include "game_profile.h"
#include <assert.h>
#include <stdatomic.h>

#define WEAK __attribute__((weak))
uint64_t guest_ns(void);

// Submit is serialized by hle_nvn. Run the CPU-visible records in order, then publish completion.
static _Atomic uint64_t fence;
WEAK void mtl_prepare(void) {}
WEAK void mtl_sub_begin(void) {}
WEAK void mtl_sub_index(const uint64_t *handles, int n) {}
WEAK void mtl_exec_rest(const uint64_t *handles, int n) {}
WEAK uint64_t mtl_sub_commit(void) { return atomic_fetch_add(&fence, 1) + 1; }
WEAK uint64_t mtl_last_fence(void) { return atomic_load(&fence); }
WEAK int mtl_wait(uint64_t f, uint64_t timeout_ns) { return f <= mtl_last_fence(); }
WEAK int mtl_wait_acq(uint64_t f, uint64_t timeout_ns) { return f <= mtl_last_fence(); }
WEAK uint64_t mtl_acquire_fence(uint64_t presented) { return presented; }
WEAK void mtl_drain(void) {}
WEAK void mtl_queue_activate(uint64_t serial) {}
WEAK void mtl_queue_forget(uint64_t serial) {}
WEAK void mtl_set_queue_origin_lower_left(int on) {}
WEAK void mtl_set_origin_lower_left(int on) {}
WEAK void mtl_set_depth_zero(int on) {}
WEAK void nvn_cap_submit(int n, const uint64_t *handles) {}
WEAK void nvn_cap_present(const tex_t *t, const int crop[4]) {}

WEAK void mtl_exec(const uint8_t *p) {
    while (p) {
        op_hdr h; memcpy(&h, p, sizeof h);
        const uint8_t *a = p + sizeof h;
        uint64_t w[3];
        switch (h.op) {
        case OP_END: return;
        case OP_JUMP: memcpy(&p, a, sizeof p); continue;
        case OP_CALL: { const uint8_t *next; memcpy(&next, a, sizeof next); mtl_exec(next); break; }
        case OP_UPDATE_UB:
            memcpy(w, a, 16);
            memcpy((void *)w[0], a + 16, w[1]);
            break;
        case OP_COPY_B2B:
            memcpy(w, a, 24);
            memmove((void *)w[1], (const void *)w[0], w[2]);
            break;
        case OP_SIGNAL_EVENT: {
            p_wait_event e; memcpy(&e, a, sizeof e);
            if (e.mode == NVN_EVENT_SIGNAL_MODE_ADD) *e.val += e.value;
            else *e.val = e.value;
            break;
        }
        case OP_REPORT_COUNTER: {
            memcpy(w, a, 16);
            assert(w[0] == NVN_COUNTER_TYPE_TIMESTAMP);
            uint64_t ticks = nvn_timestamp_from_ns(guest_ns());
            uint64_t rec[2] = {DM_GAME_RENDER_COND ? 0 : ticks, ticks};
            memcpy((void *)w[1], rec, sizeof rec);
            break;
        }
        case OP_FENCE_SYNC: {
            sync_t *s; memcpy(&s, a, sizeof s);
            s->fence = mtl_last_fence() + 1; s->fenced = 1;
            break;
        }
        }
        assert(h.size >= sizeof h);
        p += h.size;
    }
}

WEAK void mtl_pool_add(const void *mem, uint64_t size) {}
WEAK void mtl_pool_del(const void *mem) {}
WEAK void mtl_pool_need(const void *addr, uint64_t len, const char *why) {}
WEAK void vka_pool_need_virtual(const void *addr, uint64_t len, const char *why) {}
WEAK int vka_pool_late(uint64_t size) { return 0; }
WEAK void vka_pool_need_soon(const void *addr, uint64_t len, const char *why) {}
WEAK void mtl_alias_drop_pool(const void *pool) {}
WEAK int mtl_addr(uint64_t addr, uint64_t len, void **buf, uint64_t *off) {
    if (off) *off = 0;
    if (!nvn_dirty_tracked((const void *)addr, len)) return 0;
    if (buf) *buf = (void *)addr;
    return 1;
}
WEAK void mtl_prog_release(prog_t *p) {}
WEAK void mtl_prog_prefetch(const prog_t *p) {}
WEAK int vka_ind_watch(void) { return 0; }
WEAK int vka_geometry_capable(void) { return 0; }
WEAK int vka_ray_on(void) { return 0; }
WEAK uint64_t vka_as_size(const nvn_as_build *b) { return 256; }

WEAK void mtl_tex_init(const tex_t *t) {}
WEAK void mtl_tex_release(tex_t *t) {}
WEAK void mtl_tex_cpu_written(const tex_t *t) {}
WEAK void vka_tex_flushed(const void *p, uint64_t n) {}
WEAK void vka_tex_uploads_done(void) {}
WEAK void mtl_tex_write_region(const tex_t *t, unsigned level, unsigned layer, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img) {}
WEAK void mtl_set_tex_pool_n(int n) {}
WEAK void mtl_reg_tex(int id, const tex_t *t, const view_t *v) {}
WEAK void mtl_reg_image(int id, const tex_t *t, const view_t *v) {}
WEAK void mtl_reg_samp(int id, const samp_par *p) {}
WEAK int mtl_registered_samp(int id, samp_par *out) { return 0; }

// Read from block-linear pool storage only. nvn_deswizzle decodes all slices of a 3D level.
WEAK void mtl_read_texels(const tex_t *t, unsigned level, unsigned layer, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img) {
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
    assert(bpb && t->mem && level < 32);
    size_t pitch = ((t->d.width >> level) + bw - 1) / bw * bpb;
    size_t rows = ((t->d.height >> level) + bh - 1) / bh;
    uint8_t *lin = malloc(t->L.size);
    if (!lin || nvn_deswizzle(&t->d, level, layer, t->mem, lin, pitch)) abort();
    for (int z = 0; z < r->depth; z++) for (int y = 0; y < r->height; y += bh) {
        size_t src = ((z + r->zoffset) * rows + (y + r->yoffset) / bh) * pitch + r->xoffset / bw * bpb;
        memcpy(dst + z * img + y / bh * row, lin + src, (r->width + bw - 1) / bw * bpb);
    }
    free(lin);
}

// Presents get tickets but have no window or display link.
static uint64_t frame, ticket;
WEAK void mtl_set_frame(uint64_t f) { frame = f; }
WEAK uint64_t vka_frame(void) { return frame; }
WEAK void mtl_xv_window_tex(uint64_t serial) {}
WEAK void mtl_present_queue(uint64_t serial) {}
WEAK uint64_t mtl_present(const tex_t *t, double period, const int crop[4]) { return ++ticket; }
WEAK void mtl_present_wait(uint64_t t) { assert(t <= ticket); }
WEAK int mtl_has_window(void) { return 0; }
WEAK int mtl_display_hz(void) { return 0; }
WEAK int mtl_fps_target(void) { return 60; }
WEAK double mtl_presented_time(uint64_t n) { return 0; }
WEAK int mtl_link_active(void) { return 0; }
WEAK int mtl_link_rate(void) { return 0; }
WEAK int mtl_link_stalled(void) { return 0; }
WEAK int mtl_link_wait_tick(int vsyncs, uint64_t timeout_ns) { return 0; }
WEAK int mtl_link_wait_ticks(int ticks, uint64_t timeout_ns) { return 0; }
WEAK int mtl_link_tick(uint64_t n, double *target, double *lead_ms, int *ticks, double *gap_ms) {
    *target = *lead_ms = *gap_ms = 0; *ticks = 0; return 0;
}
WEAK int mtl_snap_on(void) { return 0; }
WEAK uint64_t mtl_snap_acquire_wait(void) { return 0; }
WEAK double mtl_gpu_ms(uint64_t f) { return -1; }
WEAK int mtl_gpu_span(uint64_t f, uint64_t *t0, uint64_t *t1) { *t0 = *t1 = 0; return 0; }
WEAK uint64_t mtl_drawable_ns_take(void) { return 0; }
WEAK uint64_t mtl_upload_ns_take(void) { return 0; }
WEAK uint64_t mtl_upload_bytes(void) { return 0; }
WEAK uint64_t mtl_pkg_edge_skips(void) { return 0; }
WEAK unsigned mtl_cpu_tex_count(void) { return 0; }
WEAK void mtl_stats(uint64_t *passes, uint64_t *draws) { *passes = *draws = 0; }
WEAK void mtl_pkg_stats(uint64_t *uploads, uint64_t *reuploads) { *uploads = *reuploads = 0; }
WEAK void mtl_create_stats(uint64_t *lib, uint64_t *pso) { *lib = *pso = 0; }
WEAK void mtl_create_ns(uint64_t *lib_ns, uint64_t *pso_ns) { *lib_ns = *pso_ns = 0; }
WEAK void mtl_hybrid_stats(uint64_t *draws, uint64_t *made, uint64_t *none) { *draws = *made = *none = 0; }
WEAK void mtl_pso_line(char *out, size_t n) { if (n) *out = 0; }
WEAK void vka_gate_extra(char *out, size_t n, uint64_t end_ns) { if (n) *out = 0; }
