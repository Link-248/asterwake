#pragma once
#include "gpu/nvn_obj.h"
#include <pthread.h>
#include <stdatomic.h>

extern __thread _Atomic int dm_host_work;
extern _Atomic uint64_t nvn_sync_wait_n[5];
extern _Atomic uint64_t nvn_serial;
static inline uint64_t new_serial(void) { return ++nvn_serial; }
static inline void serial_floor(uint64_t s) { uint64_t c = atomic_load(&nvn_serial); while (c < s && !atomic_compare_exchange_weak(&nvn_serial, &c, s)) {} }
// New serial (> 0, globally increasing)
uint64_t nvn_new_serial(void);
// Serials handed out from now on are above s (runtime/vulkan/vka_replay.c: the objects of a capture keep the live run's serials)
void nvn_serial_floor(uint64_t s);

extern pthread_mutex_t nvn_susp_mu;
extern pthread_cond_t nvn_susp_cv;
extern int nvn_susp, nvn_inflight_api;
static inline void gfx_enter(void) { pthread_mutex_lock(&nvn_susp_mu); while (nvn_susp) pthread_cond_wait(&nvn_susp_cv, &nvn_susp_mu); nvn_inflight_api++; pthread_mutex_unlock(&nvn_susp_mu); dm_host_work++; }
static inline void gfx_leave(void) { dm_host_work--; pthread_mutex_lock(&nvn_susp_mu); nvn_inflight_api--; pthread_cond_broadcast(&nvn_susp_cv); pthread_mutex_unlock(&nvn_susp_mu); }
void dm_gfx_enter(void);
void dm_gfx_leave(void);

extern size_t nvn_nfl;
// Later writes (tex_dirty_upload): a texture first resolved before the CPU filled it stays a GPU-only texture, and the first-use check in hle_nvn.c never runs for it again.
// Once per submission, when guest memory has changed since the last look, the registered textures whose pages were written since registration become CPU-written
// (the replay then drops the GPU-only texture and uploads it). Tears of the Kingdom fills its 5120x5120 BC4 roughness atlas from the CPU after first binding it,
// as tiles stream in. A texture the GPU writes (render target, shader-written image) may share pages with data the CPU writes: it leaves the list without an upload, which would
// replace the GPU's content
// Each poll looks at no more than FT_POLL_BYTES of registered textures, going on where the last one stopped; any guest write starts another pass over the whole list.
// Checking every texture at every submission cost TOTK 0.4 ms of submit CPU per frame on the Mac; this way a texture is picked up a few submissions later at most
enum { FT_POLL_BYTES = 128 << 20 };
static inline void ft_poll(void) {
    // Android looks at a texture's storage at its first use and tracks it from then on (vka_tex.c storage_mode; upstream Banana Native #549). Protecting it at
    // nvnTextureInitialize made the streaming threads fault on every first fill, and this poll then uploaded again what the first use had just read
    return;
}
void nvn_ft_poll(void);
void nvn_fl_add(const uint8_t *a, uint64_t n);
void nvn_fl_drop(const uint8_t *a, uint64_t n);
int nvn_flushed(const void *p, uint64_t n);

// The bytes a copy of region r reads with these strides (0: tightly packed); 0 when the host cannot size it
static inline size_t copy_span(const tex_t *t, const NVNcopyRegion *r, int64_t row_st, int64_t img_st, int64_t *row, int64_t *img) {
    int bw = 1, bh = 1, bpb = t ? nvn_fmt_bpb(t->d.format, &bw, &bh) : 0;
    if (bpb <= 0 || r->width <= 0 || r->height <= 0 || r->depth < 0 || row_st < 0 || img_st < 0) return 0;
    size_t wb = ((size_t)r->width + bw - 1) / bw * (size_t)bpb, rows = ((size_t)r->height + bh - 1) / bh, nz = r->depth ? (size_t)r->depth : 1;
    size_t rs, is, n = nvn_copy_bytes(wb, rows, nz, row_st, img_st, &rs, &is);
    if (!n) return 0;
    *row = (int64_t)rs; *img = (int64_t)is;
    return n;
}
size_t dm_copy_span(const tex_t *t, const NVNcopyRegion *r, int64_t row_st, int64_t img_st, int64_t *row, int64_t *img);
