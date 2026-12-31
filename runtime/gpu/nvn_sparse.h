#pragma once
#include "gpu/nvn_obj.h"
#include <pthread.h>
#include <stdatomic.h>

int nvn_sparse_copies(void);
uint64_t nvn_sparse_gen(void);
extern _Atomic int nvn_sparse_copies_on;
extern _Atomic uintptr_t g_vp_lo, g_vp_hi;
extern _Atomic uint64_t g_vp_gen;
extern pthread_mutex_t g_vp_mu;

static inline int sparse_copies(void) { return atomic_load_explicit(&nvn_sparse_copies_on, memory_order_relaxed); }
static inline uint64_t sparse_gen(void) { return atomic_load(&g_vp_gen); }
// Virtual pool (flags 0x200): a GPU address range with no storage; MapVirtual maps pages of physical pools into it. A request is 0x28 bytes: {physical pool, physical offset, virtual offset, size, storage class}.
// A whole first mapping can use the physical storage directly. On Android a texture or recorded buffer range may already name the reservation.
// Keep that reservation for the page table in that case, including when the first mapping spans the entire pool.
typedef struct { NVNmemoryPool *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, _pad; } map_req;
_Static_assert(sizeof(map_req) == 0x28, "NVNmappingRequest");
enum { NVRUN = 1024, VPT_LEAF = 512 };   // a page-table leaf covers 2 MB
typedef struct { const uint8_t *phys; uint64_t gen; } vpte;
struct vpool { const pool_t *pool; uint8_t *base; uint64_t len, size, top; int nrun, texture_ref; struct { uint64_t lo, hi; } run[NVRUN]; vpte **pt; uint8_t *buffer_pages; };   // len: reserved; size: the pool's; top: highest mapped end so far (logged per 128 MB)
extern struct vpool **g_vp;
extern int g_nvp;
static inline struct vpool *vpool_of(const pool_t *o) { return o->vp; }
// A published address or descriptor must stay valid until pool finalization.
static inline void vpool_texture_ref(const pool_t *o) {
    pthread_mutex_lock(&g_vp_mu);
    if (o->vp && !o->vmode) o->vp->texture_ref = 1;
    pthread_mutex_unlock(&g_vp_mu);
}
int vpool_map(struct vpool *v, const map_req *r);
enum { BUF_REPLAY, BUF_RECORD, BUF_REMAP };
uint64_t sparse_run(uint64_t a, uint64_t n, uint64_t *physical, int mode);

static inline uint64_t sparse_buffer_run(uint64_t a, uint64_t n, uint64_t *physical) {
    return sparse_run(a, n, physical, BUF_REPLAY);
}
int nvn_host_readable(uint64_t a, uint64_t n);
int nvn_sparse_alias(uint64_t lo, uint64_t hi);
uint64_t nvn_sparse_buffer_run(uint64_t a, uint64_t n, uint64_t *physical);
int nvn_sparse_runs(uint64_t (*rows)[3], int cap);
int nvn_geometry_rows(uint64_t addr, uint64_t (*rows)[2], unsigned cap, unsigned *holes, unsigned *mask);
uint64_t nvn_geometry_window(uint64_t a, uint64_t n, unsigned *runs, uint64_t *cold,
                             uint64_t *remaining, uint64_t (*span)[2], unsigned capacity);
uint64_t nvn_geometry_prefix(uint64_t a, uint64_t n, unsigned *runs, uint64_t *cold);
const char *nvn_sparse_buffer_snapshot(uint64_t a, uint64_t *generation);
int nvn_sparse_pool(const void *pool);
uint64_t nvn_sparse_copy(const void *pool, void *dst, uint64_t a, uint64_t n);
// Also return one byte per 64 KiB of dst, set if any page in that tile came from storage.
uint64_t nvn_sparse_copy_tiles(const void *pool, void *dst, uint64_t a, uint64_t n, uint8_t *tiles);
int nvn_sparse_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen, uint64_t stamp);
int nvn_sparse_mapped(const void *pool, uint64_t a, uint64_t n);
int nvn_sparse_protect_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen);
void nvn_sparse_protect(const void *pool, uint64_t a, uint64_t n);
int nvn_sparse_any(const void *pool, uint64_t a, uint64_t n);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
int nvn_sparse_buffer_candidate(uint64_t a);
uint64_t nvn_sparse_index_remaining(uint64_t a);
int nvn_sparse_extent(uint64_t a, uint64_t *lo, uint64_t *hi);
#endif
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
int nvn_geometry_disjoint(uint64_t lo, uint64_t hi, uint64_t *version);
uint64_t nvn_sparse_leading_hole(uint64_t a, uint64_t n);
void nvn_geometry_retry(int begin);
void geometry_publish_wait(void);
int nvn_geometry_walk(uint64_t a, uint64_t n, uint64_t (*rows)[3], unsigned cap, uint64_t *mapped);
#endif
