#pragma once
#include "gpu/nvn_obj.h"
#include "gpu/nvn_dpool.h"
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>

extern pthread_mutex_t nvn_pl_mu;
extern pthread_rwlock_t nvn_pl_use;
extern uint64_t nvn_plgen;
extern _Atomic uint64_t nvn_plfin;
// A texture lookup already holding the image lock may only pin a pool without waiting.
static inline int pool_try_use(void) { return pthread_rwlock_tryrdlock(&nvn_pl_use) == 0; }
static inline void pool_use(int on) { if (on) pthread_rwlock_rdlock(&nvn_pl_use); else pthread_rwlock_unlock(&nvn_pl_use); }   // (never taken twice by one thread: a waiting writer would block the second)
static inline uint64_t pool_fin(void) { return atomic_load_explicit(&nvn_plfin, memory_order_acquire); }
typedef struct { const pool_t *p; uint64_t gen; } plive;
extern plive *nvn_pl;
extern uint32_t nvn_cpl;
static inline uint32_t pl_hash(const pool_t *p) { uint64_t h = (uint64_t)(uintptr_t)p * 0x9E3779B97F4A7C15ull; return (uint32_t)(h >> 32); }
static inline plive *pl_find(const pool_t *p) {   // caller holds nvn_pl_mu
    if (!nvn_cpl) return NULL;
    for (uint32_t i = pl_hash(p) & (nvn_cpl - 1), k = 0; k < nvn_cpl; k++, i = (i + 1) & (nvn_cpl - 1)) { if (!nvn_pl[i].p) return NULL; if (nvn_pl[i].p == p) return &nvn_pl[i]; }
    return NULL;
}
// Whether pool is live: its Initialize serial (0: not live, or no pool), and under the table's lock its flags and whether it reads through a page table (nvn_sparse_pool)
static inline uint64_t pool_live(const void *pool, unsigned *flags, int *sparse) {
    if (flags) *flags = 0;
    if (sparse) *sparse = 0;
    if (!pool) return 0;
    pthread_mutex_lock(&nvn_pl_mu); plive *e = pl_find((const pool_t *)pool); uint64_t g = e ? e->gen : 0;
    if (g) { const pool_t *o = (const pool_t *)pool; if (flags) *flags = (unsigned)o->flags; if (sparse) *sparse = o->vp != NULL; }
    pthread_mutex_unlock(&nvn_pl_mu); return g;
}

void nvn_pl_put(const pool_t *p, uint64_t gen);
int nvn_pool_try_use(void);
void nvn_pool_use(int on);
uint64_t nvn_pool_fin(void);
void nvn_pool_note(const void *p);
void nvn_pl_del(const pool_t *p);
uint64_t nvn_pool_live(const void *pool, unsigned *flags, int *sparse);

enum { SHP_MAX = 1024, SHP_MIN_NAMED = 4, SHP_HALF_DEN = 2 };
enum { SHK_ADDR, SHK_BUFOBJ, SHK_TEX, SHK_MAP, SHK_VBUF, SHK_IBUF, SHK_UBO, SHK_SSBO, SHK_IND, SHK_COPY, SHK_UPDATE, SHK_CLEAR, SHK_REPORT, SHK_XFB, SHK_COND, SHK_N };
typedef struct { const pool_t *p; uint64_t gen, size, nuse, buse; uint32_t flags, kinds, data; } shp_info;   // kinds: the kinds of use seen (bits); data: a data use placed it (gate 0)
extern _Atomic uint64_t g_shp_lo[SHP_MAX], g_shp_hi[SHP_MAX];
extern _Atomic uint32_t g_shp_seq;
extern shp_info g_shp[SHP_MAX];
extern _Atomic int g_shp_n, g_shp_data;
extern pthread_mutex_t g_shp_mu;
extern int g_shp_place, g_shp_log, g_shp_over;
int shp_on(void);
void shp_add(const pool_t *o, uint64_t gen);
void shp_del(const pool_t *o);
static inline int shp_lower(uint64_t a, int n) { int L = 0, H = n; while (L < H) { int m = (L + H) / 2; if (atomic_load_explicit(&g_shp_lo[m], memory_order_relaxed) < a) L = m + 1; else H = m; } return L; }   // first lo >= a
// The shader-code pool over [a, a+n) (n 0: one byte), its range in *lo, *hi: 1 = one. Without a lock: the sequence count says whether a writer changed the table meanwhile
static inline int shp_find(uint64_t a, uint64_t n, uint64_t *lo, uint64_t *hi) {
    uint64_t e = a + (n ? n : 1); if (e < a) e = UINT64_MAX;
    for (;;) {
        uint32_t s = atomic_load_explicit(&g_shp_seq, memory_order_acquire);
        if (s & 1) { sched_yield(); continue; }
        int c = atomic_load_explicit(&g_shp_n, memory_order_relaxed), i = shp_lower(e, c) - 1, hit = 0; uint64_t l = 0, h = 0;   // the last pool starting before e (pools do not overlap)
        if (i >= 0) { l = atomic_load_explicit(&g_shp_lo[i], memory_order_relaxed); h = atomic_load_explicit(&g_shp_hi[i], memory_order_relaxed); hit = h > a; }
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&g_shp_seq, memory_order_relaxed) == s) { if (hit) { *lo = l; *hi = h; } return hit; }
    }
}
int nvn_shader_pools_deferred(void);                 // nvn_pools.c "Shader-code pools": 1 = SHADER_CODE pools are not placed for their address (DM_VK_PLACE_SHADER_POOLS=0)

extern nvn_dpool_tab nvn_tpt, nvn_spt;
extern pthread_mutex_t nvn_dpool_mu;
int nvn_dpool_alloc(nvn_dpool_tab *t, const void *pool, int n, const char *kind);
static inline int dpool_base(nvn_dpool_tab *t, const void *pool) { pthread_mutex_lock(&nvn_dpool_mu); int b = nvn_dpool_find(t, pool); pthread_mutex_unlock(&nvn_dpool_mu); return b; }
void nvn_dpool_free(nvn_dpool_tab *t, const void *pool);
int nvn_dpool_base(const void *pool, int tex);
void nvn_dpool_base_set(const void *pool, int tex_base, int samp_base);
