#include "gpu/nvn_sparse.h"
#include "gpu/nvn_dirty.h"
#include "base/dm.h"
#include "base/cond_wait.h"

_Atomic int nvn_sparse_copies_on;
// Cheap rejection for ordinary bindings. These bounds only expand; the live reservation is checked under g_vp_mu.
_Atomic uintptr_t g_vp_lo = UINTPTR_MAX, g_vp_hi;
// True sparse virtual pools (Monster Hunter Rise: RE Engine's GPU heap is one 64 GB virtual pool, built from separately allocated 4 MB physical pools mapped at offsets of their own; boot maps 45 of them
// over the first 180 MB). A virtual pool larger than the whole application pool cannot be one alias of a physical pool, so at Initialize it gets an address range of its own (reserved, inaccessible),
// and every mapping request vm_remaps the physical pool's pages over its part of that range: the virtual addresses then read and write the same memory as the physical pool, as the GPU page table does
// on hardware, and buffer / texture addresses stay CPU addresses. Each run of mapped pages is registered with the replay as a pool of its own (mtl_pool_add), rebuilt when a request joins or splits runs.
// Unmapping puts inaccessible pages back. The reservation is the pool's size.
// NVN maps at 4 KB, the host aliases at its 16 KB page: a request that is not 16 KB aligned (Monster Hunter Rise's ASTC 6x6 textures, whose mip tail starts 0x81000 into the texture),
// or one beyond the reservation, cannot be aliased. So every request is also kept in a page table at 4 KB (the physical memory behind each virtual page, and the mapping generation
// that set it), and the host reads textures of a sparse pool through it (nvn_sparse_copy): such a texture is uploaded from what the table points at, with unmapped pages read as 0,
// and uploaded again only when a mapping in its range changes or the CPU writes a physical page behind it (nvn_sparse_since; the physical pools are dirty-tracked). The game fills
// its sparse textures (flag 0x20, 32 GB into the pool) that way: it writes the tiles on the CPU into 4 MB physical pools, then maps them; no GPU copy writes them
// Every virtual pool gets that range at Initialize, since the game may create its textures and buffers before mapping anything; its first mapping request then decides (MapVirtual):
// one that maps the whole pool from offset 0 keeps the alias above (Mario's pool: the range is given back, and no object of the pool came before it), anything else makes the pool
// sparse. OCTOPATH TRAVELER (Unreal Engine 4) gives each streamed texture a virtual pool of its own (0x20000 to 0x560000 bytes, flags 0x2a1), creates the texture in it, maps its mip
// tail from a 4 MB physical pool and later the higher mips from other pages of it, after writing their texels there on the CPU: aliased, the texture had no storage (created before any
// mapping) and the later mappings were refused (`[RED] MapVirtual: non-contiguous mapping`). A pool larger than the application pool is sparse from the start
struct vpool **g_vp; int g_nvp;   // the pools with a range of their own, under g_vp_mu
pthread_mutex_t g_vp_mu = PTHREAD_MUTEX_INITIALIZER;
_Atomic uint64_t g_vp_gen;   // bumped per mapping request, and when a pool with a range of its own is finalized
int nvn_sparse_copies(void) { return sparse_copies(); }
uint64_t nvn_sparse_gen(void) { return sparse_gen(); }
// Page table of a sparse pool (see above). Caller holds g_vp_mu
static const vpte *vpt_get(const struct vpool *v, uint64_t o) { const vpte *l = v->pt[o >> 21]; return l ? &l[(o >> 12) & (VPT_LEAF - 1)] : NULL; }
// Bytes from the page at o that a walk may step over at once, within its leaf: absent pages, or pages whose physical pages follow one another.
// The leaf keeps the counts behind its entries (0 at the first: not counted since vpt_set last touched it)
static inline uint64_t vpt_run(const struct vpool *v, uint64_t o) {
    vpte *l = v->pt[o >> 21]; unsigned i = (o >> 12) & (VPT_LEAF - 1);
    if (!l) return (uint64_t)(VPT_LEAF - i) << 12;
    uint16_t *run = (uint16_t *)(l + VPT_LEAF);
    if (!run[0]) {
        run[VPT_LEAF - 1] = 1;
        for (int k = VPT_LEAF - 2; k >= 0; k--) run[k] = l[k + 1].phys == (l[k].phys ? l[k].phys + 0x1000 : NULL) ? run[k + 1] + 1 : 1;
    }
    return (uint64_t)run[i] << 12;
}
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
// A global generation bump can come from a different reservation. Keep a
// short history under the page table mutex. A gap, wrap or intersection
// always falls back to the original retry. No page data is retained.
enum { GEOMETRY_HISTORY = 64 };
typedef struct { uint64_t gen, lo, hi; } geometry_change;
static geometry_change geometry_changes[GEOMETRY_HISTORY];
static void geometry_note(const struct vpool *v, uint64_t gen, uint64_t off, uint64_t n) {
    uint64_t base = (uintptr_t)v->base;
    geometry_change c = {gen, 0, UINT64_MAX};
    if (n && off <= v->len && n <= v->len - off && base <= UINT64_MAX - (off + n))
        c = (geometry_change){gen, base + off, base + off + n};
    geometry_changes[gen % GEOMETRY_HISTORY] = c;
}
int nvn_geometry_disjoint(uint64_t lo, uint64_t hi, uint64_t *version) {
    if (!lo || lo >= hi) return 0;
    pthread_mutex_lock(&g_vp_mu);
    uint64_t current = atomic_load(&g_vp_gen), start = *version;
    int ok = current > start && current - start <= GEOMETRY_HISTORY;
    while (ok && start != current) {
        ++start;
        geometry_change c = geometry_changes[start % GEOMETRY_HISTORY];
        ok = c.gen == start && (hi <= c.lo || c.hi <= lo);
    }
    if (ok) *version = current;
    pthread_mutex_unlock(&g_vp_mu);
    return ok;
}
#endif
static void vpt_set(struct vpool *v, uint64_t voff, uint64_t size, const uint8_t *phys) {
    uint64_t gen = atomic_fetch_add(&g_vp_gen, 1) + 1;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    geometry_note(v, gen, voff, size);
#endif
    for (uint64_t o = 0; o < size; o += 0x1000) {
        vpte **l = &v->pt[(voff + o) >> 21];
        if (!*l && !phys) continue;   // never mapped: stays unmapped
        if (!*l && !(*l = calloc(VPT_LEAF, sizeof **l + sizeof(uint16_t)))) die("sparse pool page table allocation failed");
        (*l)[((voff + o) >> 12) & (VPT_LEAF - 1)] = (vpte){phys ? phys + o : NULL, gen};
        *(uint16_t *)(*l + VPT_LEAF) = 0;   // (vpt_run)
    }
}
int vpool_map(struct vpool *v, const map_req *r) {   // caller holds g_vp_mu; → 0 on failure
    if (r->voff < 0 || r->size > v->size || (uint64_t)r->voff > v->size - r->size) { LOG("[RED] virtual pool %p: request at %#llx+%#llx is beyond the pool's %#llx", (const void *)v->pool, (unsigned long long)r->voff, (unsigned long long)r->size, (unsigned long long)v->size); return 0; }
    if (((uint64_t)r->voff | r->size | (uint64_t)r->poff) & 0xFFF) { LOG("[RED] virtual pool %p: request %#llx+%#llx (physical offset %#llx) is not 4 KB aligned", (const void *)v->pool, (unsigned long long)r->voff, (unsigned long long)r->size, (unsigned long long)r->poff); return 0; }
    const pool_t *ph = (const pool_t *)r->phys;
    if (ph && (!ph->mem || r->poff < 0 || r->size > ph->size || (uint64_t)r->poff > ph->size - r->size)) { LOG("[RED] virtual pool %p: physical pool %p (%#llx bytes, storage %p) cannot supply %#llx+%#llx", (const void *)v->pool, (const void *)ph, (unsigned long long)ph->size, (void *)ph->mem, (unsigned long long)r->poff, (unsigned long long)r->size); return 0; }
    vpt_set(v, (uint64_t)r->voff, r->size, ph ? ph->mem + r->poff : NULL);
    // Nothing is aliased: textures, buffers and draws find a request's physical pages through the page table at 4 KB, whatever the host's page size, and the reserved range stays inaccessible
    static _Atomic int once; if (!atomic_exchange(&once, 1)) LOGQ(nvn, "[nvn] virtual pool %p: its pages are found through the page table, no address range is mapped", (const void *)v->pool);
    return 1;
}
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
// Most draws complete on the first snapshot. After two consecutive
// changes, give replay a short chance to finish before the next publication.
// This never holds the page table lock over Vulkan or physical placement.
static unsigned geometry_readers;
static pthread_cond_t geometry_idle = PTHREAD_COND_INITIALIZER;
void nvn_geometry_retry(int begin) {
    pthread_mutex_lock(&g_vp_mu);
    if (begin) ++geometry_readers;
    else if (!--geometry_readers) pthread_cond_broadcast(&geometry_idle);
    pthread_mutex_unlock(&g_vp_mu);
}
void geometry_publish_wait(void) {
    if (!geometry_readers) return;
    struct timespec end;
    if (clock_gettime(CLOCK_MONOTONIC, &end)) return;
    end.tv_nsec += 1000000;
    if (end.tv_nsec >= 1000000000) { ++end.tv_sec; end.tv_nsec -= 1000000000; }
    // A slow queue cannot stop the mapper. The reader checks generations
    // again and discards the result if this deadline expires under churn.
    while (geometry_readers)
        if (dm_cond_wait_until(&geometry_idle, &g_vp_mu, &end)) break;
}
#endif

// Whether the host can read n bytes at a guest address: outside a sparse virtual pool always; inside one only where pages are mapped
int nvn_host_readable(uint64_t a, uint64_t n) {
    int ok = 1; pthread_mutex_lock(&g_vp_mu);
    for (int k = 0; k < g_nvp; k++) { struct vpool *v = g_vp[k]; if (a < (uint64_t)(uintptr_t)v->base || a >= (uint64_t)(uintptr_t)v->base + v->len) continue;
        uint64_t o = a - (uint64_t)(uintptr_t)v->base; ok = 0;
        for (int r = 0; r < v->nrun; r++) if (o >= v->run[r].lo && o + n <= v->run[r].hi) { ok = 1; break; }
        break; }
    pthread_mutex_unlock(&g_vp_mu); return ok;
}
// Sparse virtual addresses alias physical pools, so guest ranges alone cannot
// prove copy independence.
int nvn_sparse_alias(uint64_t lo, uint64_t hi) {
    if (hi <= lo) return 0;
    int r = 0; pthread_mutex_lock(&g_vp_mu);
    for (int k = 0; k < g_nvp && !r; k++) { const struct vpool *v = g_vp[k];
        uint64_t base = (uint64_t)(uintptr_t)v->base;
        r = lo < base + v->len && base < hi;
    }
    pthread_mutex_unlock(&g_vp_mu); return r;
}
// Textures of a sparse pool, read through its page table (see the sparse pools above): whether a pool is one, a copy of a texture's bytes (unmapped pages read as 0; → bytes not mapped),
// whether its content may have changed since an upload (a mapping in its range newer than gen, or a physical page behind it written after the dirty-page stamp), and the write
// protection of the physical pages behind it (taken before an upload, as for any packaged texture)
// The pool is found by address among the live sparse pools (g_vp, sorted by base), never through the pool object: a texture keeps its pool's pointer, and the game may finalize the
// pool and reuse its memory while the texture is still registered (Mario Kart World on the phone, m18: vka_tex_prepare wrote a stale texture ID of a finalized pool, and its vp was
// the game's new bytes, 0xdb6db6db6db0ff06: SIGSEGV in vpool_at). A finalized pool's range reads as unmapped (zeros), or as the pages of a newer pool reserved at the same address.
// Only the reserved ranges [base, base+len) are disjoint; an address past its pool's reservation (len < size) is matched by pool pointer, compared, never read
static struct vpool *vpool_at(const void *pool, uint64_t a) {   // caller holds g_vp_mu
    int lo = 0, hi = g_nvp;
    while (lo < hi) { int m = (lo + hi) / 2; if ((uint64_t)(uintptr_t)g_vp[m]->base <= a) lo = m + 1; else hi = m; }   // the last pool based at or below a
    struct vpool *v = lo ? g_vp[lo - 1] : NULL, *hit = v && a < (uint64_t)(uintptr_t)v->base + v->len && a < (uint64_t)(uintptr_t)v->base + v->size ? v : NULL;
    if (!pool || (hit && (const void *)hit->pool == pool)) return hit;
    for (int k = 0; k < g_nvp; k++) { v = g_vp[k]; if ((const void *)v->pool == pool && a >= (uint64_t)(uintptr_t)v->base && a < (uint64_t)(uintptr_t)v->base + v->size) return v; }
    return hit;   // (a stale pool pointer: the live pool reserved at a, if any)
}
// Buffer addresses carry no pool identity. Only the reserved part is unambiguous. Unlike vpt_walk for
// texture dirtiness, the first hole or nonconsecutive page ends the range, even within a single leaf.
uint64_t sparse_run(uint64_t a, uint64_t n, uint64_t *physical, int mode) {
    uint64_t run = 0;
    pthread_mutex_lock(&g_vp_mu);
    struct vpool *v = vpool_at(NULL, a);
    if (v) {
        uint64_t o = a - (uintptr_t)v->base, end = v->len < v->size ? v->len : v->size;
        if (n > end - o) n = end - o;
        // One bit per 4 KB page, allocated only for pools used as buffers. Remember demand even across
        // holes so a later MapVirtual can place the new backing before a recorded command is submitted.
        if (mode == BUF_RECORD && !v->buffer_pages && !(v->buffer_pages = calloc((end + 32767) >> 15, 1)))
            die("sparse buffer bitmap allocation failed");
        // Before its first mapping a large buffer may span many absent
        // leaves. Mark demand through the last whole bitmap byte in that
        // hole. Keep the tail and all populated leaves on the normal walk.
        if (mode == BUF_RECORD && n >= 32768 && !vpt_get(v, o)) {
            uint64_t leaf = (o >> 21) + 1, last = (o + n - 1) >> 21;
            while (leaf <= last && !v->pt[leaf]) leaf++;
            uint64_t first = o >> 15, stop = (o + n) >> 15;
            if (stop > leaf * (VPT_LEAF / 8)) stop = leaf * (VPT_LEAF / 8);
            v->buffer_pages[first] |= 0xffu << ((o >> 12) & 7);
            memset(v->buffer_pages + first + 1, 0xff, stop - first - 1);
            *physical = 0;
            run = (stop << 15) - o;
        }
        while (run < n) {
            uint64_t at = o + run, off = at & 0xfff;
            unsigned mask = 1u << ((at >> 12) & 7);
            if (mode == BUF_RECORD) v->buffer_pages[at >> 15] |= mask;
            const vpte *e = vpt_get(v, at);
            uint64_t p = e && e->phys ? (uintptr_t)e->phys + off : 0;
            if (mode == BUF_REMAP && (!v->buffer_pages || !(v->buffer_pages[at >> 15] & mask))) p = 0;
            if (!p && mode == BUF_REPLAY) break;
            if (!run) *physical = p;
            else if (p != (*physical ? *physical + run : 0)) break;
            uint64_t k = (mode == BUF_REPLAY ? vpt_run(v, at) : 0x1000) - off;   // (the other modes look at each page's demand bit)
            run += k < n - run ? k : n - run;
        }
    }
    pthread_mutex_unlock(&g_vp_mu);
    return run;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// Only a rejection filter. Reservations can go away inside these bounds.
int nvn_sparse_buffer_candidate(uint64_t a) {
    return a >= atomic_load_explicit(&g_vp_lo, memory_order_relaxed) &&
           a < atomic_load_explicit(&g_vp_hi, memory_order_relaxed);
}
#endif
uint64_t nvn_sparse_buffer_run(uint64_t a, uint64_t n, uint64_t *physical) {
    return sparse_buffer_run(a, n, physical);
}
// Every run of consecutive mapped pages in the sparse pools, by virtual address: rows of {virtual address, physical address, bytes}.
// → the number of runs, which may be more than the cap rows filled
int nvn_sparse_runs(uint64_t (*rows)[3], int cap) {
    int n = 0; uint64_t virt = 0, phys = 0;
    pthread_mutex_lock(&g_vp_mu);
    for (int k = 0; k < g_nvp; k++) {
        const struct vpool *v = g_vp[k];
        uint64_t base = (uintptr_t)v->base, end = v->len < v->size ? v->len : v->size;
        for (uint64_t o = 0; o < end;) {
            const vpte *e = vpt_get(v, o);
            uint64_t k = vpt_run(v, o); if (k > end - o) k = end - o;
            if (e && e->phys) {
                uint64_t p = (uintptr_t)e->phys;
                if (n && base + o == virt && p == phys) { if (n <= cap) rows[n - 1][2] += k; }
                else { if (n < cap) { rows[n][0] = base + o; rows[n][1] = p; rows[n][2] = k; } n++; }
                virt = base + o + k; phys = p + k;
            }
            o += k;
        }
    }
    pthread_mutex_unlock(&g_vp_mu);
    return n;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// A translated indirect buffer must cover every possible index. A hole
// cannot terminate the range because a draw can start beyond that hole.
uint64_t nvn_sparse_index_remaining(uint64_t a) {
    if (!a || a < atomic_load_explicit(&g_vp_lo, memory_order_relaxed) ||
        a >= atomic_load_explicit(&g_vp_hi, memory_order_relaxed)) return 0;
    pthread_mutex_lock(&g_vp_mu);
    const struct vpool *v = vpool_at(NULL, a);
    uint64_t left = v && v->size <= v->len && a - (uintptr_t)v->base < v->size ? v->size - (a - (uintptr_t)v->base) : 0;
    pthread_mutex_unlock(&g_vp_mu);
    return left;
}
// The reservation around a: its bounds, or 0 outside live sparse pools.
int nvn_sparse_extent(uint64_t a, uint64_t *lo, uint64_t *hi) {
    pthread_mutex_lock(&g_vp_mu);
    const struct vpool *v = vpool_at(NULL, a);
    int ok = v && v->size <= v->len && a - (uintptr_t)v->base < v->size;
    if (ok) { *lo = (uintptr_t)v->base; *hi = *lo + v->size; }
    pthread_mutex_unlock(&g_vp_mu);
    return ok;
}
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
// Bytes before the first mapped byte of a buffer in one reservation.
// Zero if the binding starts mapped or has no backing anywhere in range.
uint64_t nvn_sparse_leading_hole(uint64_t a, uint64_t n) {
    pthread_mutex_lock(&g_vp_mu);
    const struct vpool *v = vpool_at(NULL, a);
    uint64_t skip = 0;
    if (v && v->size <= v->len) {
        uint64_t start = a - (uintptr_t)v->base;
        if (n > v->size - start) n = v->size - start;
        for (uint64_t o = start; o < start + n;) {
            const vpte *e = vpt_get(v, o);
            if (e && e->phys) { skip = o - start; break; }
            o += vpt_run(v, o) - (o & 4095);
        }
    }
    pthread_mutex_unlock(&g_vp_mu);
    return skip;
}
// A virtual hole may precede live indices. Preserve its extent and collect
// every mapped page in the requested range, never a truncated prefix.
// Rows are {byte offset in view, physical address, byte count}. The page
// table lock never nests a placement lock or a Vulkan call.
int nvn_geometry_walk(uint64_t a, uint64_t n, uint64_t (*rows)[3], unsigned cap, uint64_t *mapped) {
    *mapped = 0;
    if (!a || !n || ((a | n) & 4095) || a > UINT64_MAX - n || n > (1ull << 30)) return -1;
    pthread_mutex_lock(&g_vp_mu);
    const struct vpool *v = vpool_at(NULL, a);
    int count = -1;
    if (v && v->size <= v->len && a - (uintptr_t)v->base <= v->size &&
        n <= v->size - (a - (uintptr_t)v->base)) {
        uint64_t base = a - (uintptr_t)v->base, last = 0;
        count = 0;
        for (uint64_t i = 0; i < n;) {
            uint64_t o = base + i;
            const vpte *e = vpt_get(v, o);
            uint64_t k = vpt_run(v, o);
            if (k > n - i) k = n - i;
            if (e && e->phys) {
                uint64_t p = (uintptr_t)e->phys;
                *mapped += k;
                if ((p & 4095) || p > UINT64_MAX - k) { count = -2; break; }
                if (last == p && count) {
                    if (rows) rows[count-1][2] += k;
                } else {
                    if ((unsigned)count == cap) { count = -3; break; }
                    if (rows) {
                        rows[count][0] = i;
                        rows[count][1] = p;
                        rows[count][2] = k;
                    }
                    count++;
                }
                last = p + k;
            } else last = 0;
            i += k;
        }
    }
    pthread_mutex_unlock(&g_vp_mu);
    return count;
}
#endif
#endif


// Diagnostic only. Include pages before the binding and beyond the prefix,
// including holes. Clip at 16 MiB back and 48 MiB forward. Mask bits 1/2
// indicate missing reservation sides, 4/8 mark uncertain first/last rows.
int nvn_geometry_rows(uint64_t addr, uint64_t (*rows)[2], unsigned cap, unsigned *holes, unsigned *mask) {
    if (pthread_mutex_trylock(&g_vp_mu)) return -1;
    const struct vpool *v = vpool_at(NULL, addr);
    int result = -2;
    *holes = *mask = 0;
    if (!v) goto done;
    uint64_t size = v->len < v->size ? v->len : v->size;
    uint64_t at = (addr - (uintptr_t)v->base) & ~4095ull;
    if (size % 4096 || at >= size) goto done;
    uint64_t first = at > (16ull << 20) ? at - (16ull << 20) : 0;
    uint64_t end = size - at > (48ull << 20) ? at + (48ull << 20) : size;
    *mask = !!first | ((end < size) << 1);
    unsigned n = 0;
    uint64_t next = 0;
    for (uint64_t o = first; o < end; o += 4096) {
        const vpte *e = vpt_get(v, o);
        if (!e || !e->phys) { ++*holes; next = 0; continue; }
        uint64_t p = (uintptr_t)e->phys;
        if (p % 4096 || p > UINTPTR_MAX - 4096) goto done;
        if (p != next) {
            if (n == cap) { result = -3; goto done; }
            if (o == first && first) *mask |= 4;
            rows[n++][0] = p;
        }
        rows[n-1][1] = next = p + 4096;
    }
    if (next && end < size) *mask |= 8;
    result = (int)n;
done:
    pthread_mutex_unlock(&g_vp_mu);
    return result;
}
// Diagnostic only. Count physical runs and bytes on undemanded pages in a
// mapped prefix of ONE reservation. A result is never a draw authorization.
uint64_t nvn_geometry_window(uint64_t a, uint64_t n, unsigned *runs, uint64_t *cold,
                             uint64_t *remaining, uint64_t (*span)[2], unsigned capacity) {
    if (remaining) *remaining = 0;
    uint64_t done = 0, next = 0;
    *runs = 0;
    *cold = 0;
    if (!n || n > (32ull << 20) || a > UINT64_MAX - (n - 1)) return 0;
    pthread_mutex_lock(&g_vp_mu);
    const struct vpool *v = vpool_at(NULL, a);
    if (v) {
        uint64_t off = a - (uintptr_t)v->base, end = v->len < v->size ? v->len : v->size;
        if (remaining) *remaining = end - off;
        while (done < n && off < end) {
            const vpte *e = vpt_get(v, off);
            if (!e || !e->phys) break;
            uint64_t p = (uintptr_t)e->phys + (off & 4095);
            uint64_t k = 4096 - (off & 4095);
            if (k > n - done) k = n - done;
            if (k > end - off) k = end - off;
            if (!done || p != next) {
                if (*runs < capacity) span[*runs][0] = p;
                (*runs)++;
            }
            if (*runs <= capacity) span[*runs - 1][1] = p + k;
            if (!v->buffer_pages || !(v->buffer_pages[off >> 15] & (1u << ((off >> 12) & 7)))) *cold += k;
            next = p + k;
            off += k;
            done += k;
        }
    }
    pthread_mutex_unlock(&g_vp_mu);
    return done;
}
uint64_t nvn_geometry_prefix(uint64_t a, uint64_t n, unsigned *runs, uint64_t *cold) {
    return nvn_geometry_window(a, n, runs, cold, NULL, NULL, 0);
}
// First failed storage descriptor only. This snapshot may be newer than the failed lookup.
// Inspect pool metadata under the existing lock, without reading the buffer or requesting placement.
const char *nvn_sparse_buffer_snapshot(uint64_t a, uint64_t *generation) {
    const char *status = "outside live sparse pools";
    *generation = 0;
    pthread_mutex_lock(&g_vp_mu);
    const struct vpool *v = vpool_at(NULL, a);
    if (v) {
        uint64_t o = a - (uintptr_t)v->base;
        const vpte *e = vpt_get(v, o);
        int requested = v->buffer_pages && (v->buffer_pages[o >> 15] & (1u << ((o >> 12) & 7)));
        if (e) *generation = e->gen;
        if (e && e->phys) status = requested ? "mapped, requested" : "mapped, no request";
        else status = requested ? "hole, requested" : "hole, no request";
    }
    pthread_mutex_unlock(&g_vp_mu);
    return status;
}
int nvn_sparse_pool(const void *pool) { return pool && ((const pool_t *)pool)->vp; }   // no lock: set at Initialize, cleared at the first mapping (an aliased pool) or Finalize; called per texture lookup
static inline uint64_t copy_pages(const void *pool, void *dst, uint64_t a, uint64_t n, uint8_t *tiles) {
    pthread_mutex_lock(&g_vp_mu); struct vpool *v = vpool_at(pool, a); uint64_t miss = 0;
    if (!v) { pthread_mutex_unlock(&g_vp_mu); memset(dst, 0, n); return n; }
    for (uint64_t p = 0, o = a - (uint64_t)(uintptr_t)v->base; p < n;) {
        uint64_t at = o + p, k = 0x1000 - (at & 0xFFF); if (k > n - p) k = n - p;
        const vpte *e = at < v->size ? vpt_get(v, at) : NULL;
        if (e && e->phys) {
            // A page of an unaligned range can cover parts of two 64 KiB tiles.
            if (tiles) { tiles[(p + k - 1) >> 16] = 1; tiles[p >> 16] = 1; }
            memcpy((uint8_t *)dst + p, e->phys + (at & 0xFFF), k);
        } else { memset((uint8_t *)dst + p, 0, k); miss += k; }
        p += k;
    }
    pthread_mutex_unlock(&g_vp_mu); return miss;
}
uint64_t nvn_sparse_copy(const void *pool, void *dst, uint64_t a, uint64_t n) {
    return copy_pages(pool, dst, a, n, NULL);
}
uint64_t nvn_sparse_copy_tiles(const void *pool, void *dst, uint64_t a, uint64_t n, uint8_t *tiles) {
    memset(tiles, 0, (n + 65535) >> 16);
    return copy_pages(pool, dst, a, n, tiles);
}
// Runs of consecutive physical pages behind [a, a+n): fn on each (nonzero stops the walk and is returned), or 1 at the first page mapped after gen (gen ~0 = do not look)
// Protection needs the same mapping test but must visit every physical run.
// With no callback, find the first backed page. A missing pool is empty for this query and changed for tracking.
static int vpt_walk(const void *pool, uint64_t a, uint64_t n, uint64_t gen, int stop, int (*fn)(const uint8_t *, uint64_t, uint64_t), uint64_t arg) {
    pthread_mutex_lock(&g_vp_mu); struct vpool *v = vpool_at(pool, a); int r = 0, changed = 0;
    if (!v) { pthread_mutex_unlock(&g_vp_mu); return fn != NULL; }
    const uint8_t *rs = NULL, *re = NULL; uint64_t o = a - (uint64_t)(uintptr_t)v->base;
    for (uint64_t at = o & ~0xFFFull; at < o + n && at < v->size && !r; at += 0x1000) {
        const vpte *e = vpt_get(v, at);
        if (!e) { at |= (2u << 20) - 1; at -= 0xFFF; continue; }   // a leaf never mapped: skip its 2 MB
        if (gen != ~0ull && e->gen > gen) { if (stop) { r = 1; break; } changed = 1; gen = ~0ull; }
        if (!e->phys) continue;
        if (!fn) { r = 1; break; }
        if (rs && e->phys == re) { re += 0x1000; continue; }
        if (rs) r = fn(rs, (uint64_t)(re - rs), arg);
        rs = e->phys; re = rs + 0x1000;
    }
    if (!r && rs) r = fn(rs, (uint64_t)(re - rs), arg);
    pthread_mutex_unlock(&g_vp_mu); return r ? r : changed;
}
static int run_written(const uint8_t *p, uint64_t n, uint64_t stamp) { return nvn_dirty_since(p, n, stamp); }
static int run_protect(const uint8_t *p, uint64_t n, uint64_t unused) { (void)unused; nvn_dirty_protect(p, n); return 0; }
int nvn_sparse_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen, uint64_t stamp) { return vpt_walk(pool, a, n, gen, 1, run_written, stamp); }
int nvn_sparse_mapped(const void *pool, uint64_t a, uint64_t n) {   // every page of [a, a+n) has memory behind it
    pthread_mutex_lock(&g_vp_mu); struct vpool *v = vpool_at(pool, a); int ok = v != NULL;
    for (uint64_t o = v ? (a - (uint64_t)(uintptr_t)v->base) & ~0xFFFull : 0, end = v ? a - (uint64_t)(uintptr_t)v->base + n : 0; ok && o < end; o += 0x1000) { const vpte *e = o < v->size ? vpt_get(v, o) : NULL; ok = e && e->phys; }
    pthread_mutex_unlock(&g_vp_mu); return ok;
}
int nvn_sparse_protect_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen) { return vpt_walk(pool, a, n, gen, 0, run_protect, 0); }
void nvn_sparse_protect(const void *pool, uint64_t a, uint64_t n) { nvn_sparse_protect_since(pool, a, n, ~0ull); }
int nvn_sparse_any(const void *pool, uint64_t a, uint64_t n) {
    return n && vpt_walk(pool, a, n, ~0ull, 1, NULL, 0);
}
