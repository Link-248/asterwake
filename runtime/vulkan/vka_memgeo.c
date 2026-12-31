// Guest memory, one part: vertex and index data outside the pools' buffers, bound as sparse views (DM_VK_SPARSE_GEOMETRY)
#if defined(__ANDROID__)
#include "vka_mem_parts.h"
// Only for the first unsized storage miss. Take a snapshot of the host's
// pool ranges without touching the address or requesting a placement.
void vka_storage_pool(uint64_t a, char *out, size_t n) {
    uint64_t base = 0, size = 0, lo, hi;
    const char *state = NULL;
    pthread_mutex_lock(&g_pmu);
    for (int i = 0; i < g_npool; i++) {
        const pool_ent *p = &g_pool[i];
        if (a < p->mem || a - p->mem >= p->size) continue;
        if (state) { size = 0; break; }
        base = p->mem;
        size = p->size;
        state = p->lazy == 2 ? "placing" : !p->lazy ? "not deferred" : p->part ? "placed by parts" : "deferred";
    }
    pthread_mutex_unlock(&g_pmu);
    if (!size) { snprintf(out, n, "%s", state ? "overlapping pools" : "no pool"); return; }
    int code = shp_find(a, 1, &lo, &hi) && lo == base && hi - lo == size;
    snprintf(out, n, "pool %#llx+%#llx %s%s", (unsigned long long)base, (unsigned long long)size, state,
             code ? ", tracked shader code" : "");
}
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
enum { GEO_BIND_MAX = 4096 };
static _Atomic uint64_t geo_disjoint;
typedef struct {
    uint64_t fence, pages, segments, fin, lo, hi;
    VkBuffer buf;
    int gaps;   // mapped pages without placed memory were left unbound: storage views only
    uint64_t made;   // the frame it was made in
    uint64_t key;    // what it was bound to (geo_translate); 0: not known, or no longer so
} geo_view;
// Each reference corresponds to one registered retirement or a registration
// in progress. Only a successfully queued immutable mapping may be published
// to later submissions. A published view without references stays here idle:
// making one takes 4 to 8 ms in the kernel (Adreno 740, 256 MiB), and dropping
// them each time the GPU caught up made 12 to 25 a frame in PRAGMATA.
typedef struct { geo_view v; unsigned refs; } geo_link;
typedef struct { VkBuffer buf; uint64_t bytes; geo_link *slot; } geo_resource;
static geo_link geo_links[64];
static pthread_mutex_t geo_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t geo_active, geo_peak, geo_shared, geo_untracked, geo_fresh, geo_active_bytes, geo_kept, geo_differs;
static const char *const geo_reasons[] = {"bound", "page-change", "placement-change", "pool-change",
        "reservation", "retirement", "segment-gap", "missing-storage", "unsupported-storage", "placement-range", "bind-limit", "run-budget",
        "budget", "allocation", "empty", "extent", "physical-page", "address-space", "buffer",
        "requirements", "queue", "feature", "cached-miss", "retry-bound", "retry-changing", "retry-rejected", "placement-refresh", "retry-last"};
enum { GEO_N = sizeof geo_reasons / sizeof geo_reasons[0] };
static _Atomic uint64_t geo_samples[GEO_KINDS][GEO_N+1];
static unsigned long long geo_total(const char *reason) {
    for (unsigned i = 0; i < GEO_N; ++i) {
        if (strcmp(reason, geo_reasons[i])) continue;
        return atomic_load_explicit(&geo_samples[0][i], memory_order_relaxed) +
               atomic_load_explicit(&geo_samples[1][i], memory_order_relaxed) +
               atomic_load_explicit(&geo_samples[2][i], memory_order_relaxed);
    }
    return 0;
}
#endif
// Moves the view's page version forward over changes that all missed it
// DM_VK_GEO_REMAKE=N (live, default 0, a test): no view is used again N frames after it was made, as if its pages had changed. Shows whether making views is what goes wrong
uint64_t vka_frame(void);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
static int geo_current(geo_view *c) {
    const int age = VKA_ENV("DM_VK_GEO_REMAKE", 0);
    if (age > 0 && vka_frame() - c->made >= (uint64_t)age) return 0;
    return c->segments == vka_mem_gen() && c->fin == nvn_pool_fin() &&
           (c->pages == nvn_sparse_gen() || nvn_geometry_disjoint(c->lo, c->hi, &c->pages));
}
#endif
static int geo_same(geo_view *c, int try);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
// The version counters move with every pool the game maps, places or frees, wherever it lies, and a view made again costs 4 to 8 ms: PRAGMATA lost up to 0.3 s in one frame
// while it loaded. So the views in [lo, hi) that look out of date are compared with the memory of now, and stay when it is still what they were bound to.
// try: never waits for the segment table (the completion thread, whose fences a placement may wait for). Called without geo_mu
static void geo_refresh(uint64_t lo, uint64_t hi, int idle, int try) {
    if (!VKA_ENV("DM_VK_GEO_SAME", 1)) return;
    pthread_mutex_lock(&geo_mu);
    for (unsigned i = 0; i < sizeof geo_links / sizeof *geo_links; ++i) {
        geo_link *s = &geo_links[i];
        if (!s->v.buf || !s->v.key || (idle && s->refs) || s->v.lo > lo || s->v.hi < hi || geo_current(&s->v)) continue;
        geo_view c = s->v;
        ++s->refs;   // stays while it is looked at
        pthread_mutex_unlock(&geo_mu);
        int same = geo_same(&c, try);
        pthread_mutex_lock(&geo_mu);
        --s->refs;
        if (same > 0) { s->v.pages = c.pages; s->v.segments = c.segments; s->v.fin = c.fin; ++geo_kept; }
        else if (!same) { s->v.key = 0; ++geo_differs; }
    }
    pthread_mutex_unlock(&geo_mu);
}
// Drops the idle views whose memory changed, which would pin what the game freed, and the ones used longest ago beyond `keep`.
// Idle views take no more than half of the address space: sparse images need it too. Destroying takes milliseconds: outside the lock
enum { GEO_IDLE = 32 };
static void geo_sweep(int keep) {
    enum { N = sizeof geo_links / sizeof *geo_links };
    VkBuffer dead[N]; uint64_t bytes = 0; int n = 0;
    if (vks_va_free() < V.props.limits.sparseAddressSpaceSize / 2) keep = 0;
    if (keep) geo_refresh(UINT64_MAX, 0, 1, 1);
    pthread_mutex_lock(&geo_mu);
    for (;;) {
        geo_link *drop = NULL; int idle = 0, stale = 0;
        for (int i = 0; i < N && !stale; ++i) {
            geo_link *s = &geo_links[i];
            if (s->refs || !s->v.buf) continue;
            ++idle; stale = !geo_current(&s->v);
            if (stale || !drop || s->v.fence < drop->v.fence) drop = s;
        }
        if (!drop || (!stale && idle <= keep)) break;
        dead[n++] = drop->v.buf; bytes += drop->v.hi - drop->v.lo; drop->v.buf = VK_NULL_HANDLE;
    }
    geo_active -= n; geo_active_bytes -= bytes;
    pthread_mutex_unlock(&geo_mu);
    for (int i = 0; i < n; ++i) vk.vkDestroyBuffer(V.dev, dead[i], NULL);
    if (n) vks_va_give(bytes);
}
void vka_geometry_stats(uint64_t frame) {
    geo_sweep(GEO_IDLE);
    pthread_mutex_lock(&geo_mu);
    uint64_t active = geo_active, peak = geo_peak, bytes = geo_active_bytes;
    uint64_t shared = geo_shared, fresh = geo_fresh, untracked = geo_untracked, kept = geo_kept, differs = geo_differs;
    pthread_mutex_unlock(&geo_mu);
    VLOG("geometry lifetime frame %llu fresh %llu reused %llu active %llu peak %llu virtual %llu untracked %llu; out of date by the counters: kept %llu, really changed %llu (DM_VK_GEO_SAME)",
         (unsigned long long)frame, (unsigned long long)fresh, (unsigned long long)shared,
         (unsigned long long)active, (unsigned long long)peak, (unsigned long long)bytes, (unsigned long long)untracked, (unsigned long long)kept, (unsigned long long)differs);
    VLOG("geometry changes frame %llu pages %llu placements %llu refreshed %llu retry-bound %llu retry-changing %llu retry-rejected %llu last %llu disjoint %llu",
        (unsigned long long)frame, geo_total("page-change"), geo_total("placement-change"),
        geo_total("placement-refresh"), geo_total("retry-bound"), geo_total("retry-changing"), geo_total("retry-rejected"), geo_total("retry-last"),
        (unsigned long long)atomic_load_explicit(&geo_disjoint, memory_order_relaxed));
}
static void geo_track(geo_resource *r, const geo_view *v) {
    pthread_mutex_lock(&geo_mu);
    ++geo_fresh;
    if (++geo_active > geo_peak) geo_peak = geo_active;
    geo_active_bytes += r->bytes;
    for (unsigned i = 0; i < sizeof geo_links / sizeof *geo_links; ++i) {
        if (geo_links[i].refs || geo_links[i].v.buf) continue;
        r->slot = &geo_links[i];
        *r->slot = (geo_link){*v, 1};
        break;
    }
    if (!r->slot) ++geo_untracked;
    pthread_mutex_unlock(&geo_mu);
}
// Only changing page and placement snapshots may be retried. Never change
// the reserved fence or pool lifetime underneath a recorded draw.
static const char *geo_changed(geo_view *v) {
    if (!v->fence || v->fence != vka_rp_fence() || v->fence != vka_rp_prep_fence() ||
        v->fence <= vka_done() || v->fence > vka_fence_last()) return "reservation";
    if (v->fin != nvn_pool_fin()) return "pool-change";
    if (v->pages != nvn_sparse_gen()) {
        // Prove that all intervening maps and unmaps missed this entire
        // view, including holes and the full indirect tail.
        if (!nvn_geometry_disjoint(v->lo, v->hi, &v->pages) || v->pages != nvn_sparse_gen())
            return "page-change";
        if (v->fin != nvn_pool_fin()) return "pool-change";
        if (v->fence != vka_rp_fence() || v->fence != vka_rp_prep_fence() ||
            v->fence <= vka_done() || v->fence > vka_fence_last()) return "reservation";
        atomic_fetch_add_explicit(&geo_disjoint, 1, memory_order_relaxed);
    }
    if (v->segments != vka_mem_gen()) return "placement-change";
    return NULL;
}
static void geo_release(void *copy) {
    geo_resource *r = copy;
    pthread_mutex_lock(&geo_mu);
    if (r->slot && (--r->slot->refs || r->slot->v.buf)) {
        int idle = !r->slot->refs;
        pthread_mutex_unlock(&geo_mu);
        if (idle) geo_sweep(GEO_IDLE);
        return;
    }
    --geo_active;
    geo_active_bytes -= r->bytes;
    pthread_mutex_unlock(&geo_mu);
    if (r->buf) vk.vkDestroyBuffer(V.dev, r->buf, NULL);
    vks_va_give(r->bytes);
}
static int geo_retain(geo_view *v, int index) {
    uint64_t f = v->fence;
    geo_resource res = {0};
    geo_refresh(v->lo, v->hi, 0, 0);
    pthread_mutex_lock(&geo_mu);
    for (unsigned i = 0; i < sizeof geo_links / sizeof *geo_links; ++i) {
        geo_link *s = &geo_links[i];
        geo_view *c = &s->v;
        if (!c->buf || c->fence > f || !geo_current(c) || c->fin != v->fin ||   // (the caller checks the versions it gets again: geo_changed)
            c->lo > v->lo || c->hi < v->hi || (c->gaps && index != GEO_STORAGE)) continue;
        *v = *c;
        v->fence = f;
        ++s->refs;
        res = (geo_resource){v->buf, v->hi - v->lo, s};
        break;
    }
    pthread_mutex_unlock(&geo_mu);
    if (!res.slot) return 0;
    // The callback may run synchronously. Do not hold the directory lock.
    if (!vka_after_copy(f, geo_release, &res, sizeof res)) {
        geo_release(&res);
        v->buf = VK_NULL_HANDLE;
        return -1;
    }
    pthread_mutex_lock(&geo_mu);
    if (vka_done() < f && res.slot->refs && res.slot->v.buf == v->buf) {
        if (res.slot->v.fence < f) res.slot->v.fence = f;
        ++geo_shared;
    }
    pthread_mutex_unlock(&geo_mu);
    return 1;
}
// Only ordinary non-dedicated allocations whose original bind succeeded.
// A mapped page without a complete placement must never become a zero hole.
static int geo_translate(uint64_t (*rows)[3], int nr, VkSparseMemoryBind *binds, unsigned *count, const char **reason, uint64_t *generation, int *gaps, uint64_t *key, int try) {
    int ok = 1;
    uint64_t h = 1;
    *reason = "placement";
    if (!try) pthread_rwlock_rdlock(&g_rw);
    else if (pthread_rwlock_tryrdlock(&g_rw)) return 0;
    // This is the first read of physical placements for a fresh view. A
    // writer may have finished while the virtual rows were being collected.
    *generation = vka_mem_gen();
    for (int i = 0; ok && i < nr; ++i) {
        uint64_t dest = rows[i][0], p = rows[i][1], left = rows[i][2];
        while (left) {
            int j = sg_find(p);
            const seg_t *s = j >= 0 ? &g_sg[j] : NULL;
            if ((!s || p >= s->hi) && gaps) {   // to the next placed segment: vka_mem_gen moves when one comes, and the view is made again
                uint64_t next = j + 1 < g_nsg ? g_sg[j + 1].lo - p : left;
                next = next < left ? (next + 4095) & ~4095ull : left;
                dest += next; p += next; left -= next; *gaps += (int)(next >> 12);
                continue;
            }
            if (!s || p >= s->hi) { *reason = "segment-gap"; ok = 0; break; }
            if (!s->buf || !s->mem || !s->allocation) { *reason = "missing-storage"; ok = 0; break; }
            if (s->fd_alias || s->head) { *reason = "unsupported-storage"; ok = 0; break; }
            uint64_t off = p - s->lo, n = s->hi - p;
            if (n > left) n = left;
            if (((off | n) & 4095) || off > s->allocation || n > s->allocation - off) { *reason = "placement-range"; ok = 0; break; }
            if (*count >= GEO_BIND_MAX) { *reason = "bind-limit"; ok = 0; break; }
            binds[(*count)++] = (VkSparseMemoryBind){dest, n, s->mem, off, 0};
            const uint64_t part[] = {dest, n, off, s->serial};
            for (int k = 0; k < 4; ++k) { h = (h ^ part[k]) * 0x9e3779b97f4a7c15ull; h ^= h >> 29; }
            dest += n; p += n; left -= n;
        }
    }
    pthread_rwlock_unlock(&g_rw);
    *key = h ? h : 1;
    return ok;
}
static void geo_notice(const char *reason, int index, uint64_t bytes, uint64_t mapped, int runs, unsigned binds) {
    // Independent sampling prevents frequent placement misses from hiding
    // queue, lifetime and allocation failures.
    unsigned i = 0;
    while (i < GEO_N && strcmp(geo_reasons[i], reason)) ++i;
    uint64_t k = atomic_fetch_add_explicit(&geo_samples[index][i], 1, memory_order_relaxed) + 1;
    if (k <= 4 || !(k & (k - 1)))
        VLOG("geometry view %s #%llu %s bytes %llu mapped %llu runs %d binds %u sparse %d placed %d fd %d",
             ((const char *[]){"vertex", "index", "storage"})[index], (unsigned long long)k, reason, (unsigned long long)bytes,
             (unsigned long long)mapped, runs, binds, V.sparse_geom, V.placed, V.fd_alias);
}
// 1: the memory of now is what the view was bound to, and it has the versions of now; 0: it is not; -1: not known, something changed meanwhile
static int geo_same(geo_view *c, int try) {
    uint64_t (*rows)[3] = malloc(GEO_BIND_MAX * sizeof *rows), mapped, key;
    VkSparseMemoryBind *binds = malloc(GEO_BIND_MAX * sizeof *binds);
    int same = -1;
    for (int attempt = 0; rows && binds && same < 0 && attempt < 3; ++attempt) {
        const char *reason; unsigned count = 0; int gaps = 0;
        uint64_t pages = nvn_sparse_gen(), fin = nvn_pool_fin(), segments = vka_mem_gen();
        int nr = nvn_geometry_walk(c->lo, c->hi - c->lo, rows, GEO_BIND_MAX, &mapped);
        int ok = nr > 0 && geo_translate(rows, nr, binds, &count, &reason, &segments, &gaps, &key, try);
        if (pages != nvn_sparse_gen() || fin != nvn_pool_fin() || segments != vka_mem_gen()) continue;
        if (nr > 0 && !ok && !strcmp(reason, "placement")) break;   // the table was busy
        same = ok && key == c->key && gaps == c->gaps;
        if (same) { c->pages = pages; c->fin = fin; c->segments = segments; }
    }
    free(rows); free(binds);
    return same;
}
// last: a view made whole from one snapshot is used though the game changed something since (geo_last); only a lost reservation still counts
static const char *geo_unfit(geo_view *v, int last) {
    const char *why = geo_changed(v);
    return why && last && strcmp(why, "reservation") ? NULL : why;
}
static VkBuffer geo_create(geo_view *v, int index, int last) {
    uint64_t bytes = v->hi - v->lo, mapped = 0;
    int nr = 0, retired = 0;
    unsigned count = 0;
    const char *reason = "budget";
    VkBuffer result = VK_NULL_HANDLE;
    geo_resource res = {0};
    uint64_t (*rows)[3] = NULL;
    VkSparseMemoryBind *binds = NULL;
    if (bytes > (1ull << 30)) goto out;
    reason = "allocation";
    rows = malloc(GEO_BIND_MAX * sizeof *rows);
    if (!rows) goto out;
    nr = nvn_geometry_walk(v->lo, bytes, rows, GEO_BIND_MAX, &mapped);
    if (nr <= 0) { reason = nr == 0 ? "empty" : nr == -1 ? "extent" : nr == -2 ? "physical-page" : "run-budget"; goto out; }
    binds = malloc(GEO_BIND_MAX * sizeof *binds);
    if (!binds) goto out;
    uint64_t translated;
    if (!geo_translate(rows, nr, binds, &count, &reason, &translated, index == GEO_STORAGE ? &v->gaps : NULL, &v->key, 0)) goto out;
    // Adopt only the version used for every bind under the same read lock.
    // Later changes and the original page, pool and fence checks still apply.
    if (translated != v->segments) {
        v->segments = translated;
        geo_notice("placement-refresh", index, bytes, mapped, nr, count);
    }
    if ((reason = geo_unfit(v, last))) goto out;
    if (!vks_va_take(bytes)) {
        geo_sweep(0);
        if (!vks_va_take(bytes)) { reason = "address-space"; goto out; }
    }
    res.bytes = bytes;
    geo_track(&res, v);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT | VK_BUFFER_CREATE_SPARSE_ALIASED_BIT,
        .size = bytes, .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &res.buf)) { res.buf = VK_NULL_HANDLE; reason = "buffer"; goto out; }
    VkMemoryRequirements mr;
    vk.vkGetBufferMemoryRequirements(V.dev, res.buf, &mr);
    if (mr.alignment != 4096 || mr.size != bytes || V.guest_type >= 32 ||
        !(mr.memoryTypeBits & (1u << V.guest_type))) { reason = "requirements"; goto out; }
    // Reserve retirement before giving anything to the queue. Never mutate a
    // buffer the GPU can see. A remap gets its own view and timeline value.
    if ((reason = geo_unfit(v, last))) goto out;
    if (!vka_after_copy(v->fence, geo_release, &res, sizeof res)) { reason = "retirement"; goto out; }
    retired = 1;
    if ((reason = geo_unfit(v, last))) goto out;
    if (!vka_geometry_queue(res.buf, binds, count)) { reason = "queue"; goto out; }
    if ((reason = geo_unfit(v, last))) goto out;
    if (res.slot) {
        pthread_mutex_lock(&geo_mu);
        if (vka_done() < v->fence && res.slot->refs && res.slot->v.fence == v->fence)
            res.slot->v.buf = res.buf;
        pthread_mutex_unlock(&geo_mu);
    }
    result = res.buf;
    reason = "bound";
out:
    if (res.bytes && !retired) geo_release(&res);
    free(rows); free(binds);
    geo_notice(reason, index, bytes, mapped, nr, count);
    if (VKA_ENV("DM_VK_IND_PEEK", 0) == 5)
        VLOG("ind watch: frame %llu new view %#llx to %#llx, kind %d: %s, %llu KiB mapped, %u binds, unplaced pages %d", (unsigned long long)vka_frame(), (unsigned long long)v->lo, (unsigned long long)v->hi,
            index, reason, (unsigned long long)(mapped >> 10), count, v->gaps);
    return result;
}
// A zero size denotes an indirect index buffer. Its logical end is the
// reservation end, independent of where the first missing page occurs.
static int geo_resolve(uint64_t a, uint64_t n, unsigned width, int index, VkBuffer *buf, VkDeviceSize *off, uint64_t fence, uint64_t fin) {
    static __thread geo_view cache[32];
    static __thread unsigned cursor;
    for (int attempt = 0; attempt < 2; ++attempt) {
        geo_view v = {fence, nvn_sparse_gen(), vka_mem_gen(), fin, a & ~4095ull, 0, VK_NULL_HANDLE, 0, vka_frame()};
        const char *why = geo_changed(&v);
        int reported = 0;
        if (!why) {
            uint64_t left = nvn_sparse_index_remaining(a);
            uint64_t bytes = (!n && index) ? left : n;
            if (bytes < width || bytes > left || bytes > UINT64_MAX - a || a + bytes > UINT64_MAX - 4095) return 0;
            v.hi = (a + bytes + 4095) & ~4095ull;
            int hit = 0;
            for (unsigned i = 0; i < 32; ++i) {
                geo_view *c = &cache[i];
                if (c->fence != v.fence || c->pages != v.pages || c->segments != v.segments || c->fin != v.fin ||
                    c->lo > v.lo || c->hi < v.hi || (c->gaps && index != GEO_STORAGE)) continue;
                if (!c->buf && (c->lo != v.lo || c->hi != v.hi)) continue;
                hit = 1;
                v = *c;
                break;
            }
            if (!hit) {
                int retained = geo_retain(&v, index);
                if (retained < 0) { geo_notice("retirement", index, bytes, 0, 0, 0); return 0; }
                if (!retained) v.buf = geo_create(&v, index, 0);
            }
            why = geo_changed(&v);
            if (!why) {
                if (!hit) cache[cursor++ & 31] = v;
                if (!v.buf) {
                    if (hit) geo_notice("cached-miss", index, bytes, 0, 0, 0);
                    return 0;
                }
                *buf = v.buf; *off = a - v.lo;
                return 1;
            }
            // geo_create has already reported its own rejections.
            reported = !hit && !v.buf;
        }
        if (!reported) geo_notice(why, index, n, 0, 0, 0);
        if (index == GEO_STORAGE && !strcmp(why, "pool-change")) return -1;   // (geo_last)
        if (strcmp(why, "page-change") && strcmp(why, "placement-change")) return 0;
    }
    return -1;
}
// A storage view while the game maps, places or frees memory faster than a view is made (4 to 8 ms), as games do while they load. Without one the buffer was bound as its first
// physical piece: stores behind it were lost for good, and PRAGMATA's girl stayed bald. So the last try takes one snapshot and uses the view for this use alone: its versions are
// the snapshot's, so no later use finds it once anything changed. As safe as that first piece: what it names stays alive until the reserved fence (unplace)
static int geo_last(uint64_t a, uint64_t n, unsigned width, VkBuffer *buf, VkDeviceSize *off, uint64_t fence) {
    geo_view v = {fence, nvn_sparse_gen(), vka_mem_gen(), nvn_pool_fin(), a & ~4095ull, 0, VK_NULL_HANDLE, 0, vka_frame()};
    uint64_t left = nvn_sparse_index_remaining(a);
    if (n < width || n > left || n > UINT64_MAX - a || a + n > UINT64_MAX - 4095) return 0;
    v.hi = (a + n + 4095) & ~4095ull;
    int kept = geo_retain(&v, GEO_STORAGE);
    if (!kept) v.buf = geo_create(&v, GEO_STORAGE, 1);
    if (kept < 0 || !v.buf) return 0;
    *buf = v.buf; *off = a - v.lo;
    geo_notice("retry-last", GEO_STORAGE, n, 0, 0, 0);
    return 1;
}
int vka_geometry_view(uint64_t a, uint64_t n, unsigned width, int index, VkBuffer *buf, VkDeviceSize *off) {
    if (!a || !width || a % width || !nvn_sparse_buffer_candidate(a)) return 0;
    if (!vka_geometry_capable()) { geo_notice("feature", index, n, 0, 0, 0); return 0; }
    const uint64_t fence = vka_rp_fence(), fin = nvn_pool_fin();
    int result = geo_resolve(a, n, width, index, buf, off, fence, fin);
    if (result >= 0) return result;
    // Preserve the original lifetime, offset and reservation. Never retry
    // missing backing, a queue error or a failed retirement registration.
    nvn_geometry_retry(1);
    result = geo_resolve(a, n, width, index, buf, off, fence, fin);
    if (result < 0 && index == GEO_STORAGE) result = geo_last(a, n, width, buf, off, fence);
    nvn_geometry_retry(0);
    geo_notice(result > 0 ? "retry-bound" : result < 0 ? "retry-changing" : "retry-rejected", index, n, 0, 0, 0);
    return result > 0;
}
// A shader can index past an unmapped prefix. The view must start at the
// original binding, but write tracking starts at its first physical piece.
// Keep both hits and empty ranges for the recording fence and mapping.
int vka_storage_after_hole(uint64_t a, uint64_t n, VkDescriptorBufferInfo *bi, uint64_t *physical, uint64_t *piece) {
    if (n <= 4096 - (a & 4095) || !nvn_sparse_buffer_candidate(a) || !vka_geometry_capable()) return 0;
    uint64_t fence = vka_rp_fence();
    if (!fence || fence != vka_rp_prep_fence() || fence <= vka_done() || fence > vka_fence_last()) return 0;
    typedef struct {
        uint64_t a, n, fence, pages, segments, fin, p, run;
        VkDescriptorBufferInfo view;
    } binding;
    static __thread binding cache[64];
    binding *c = &cache[(a ^ n) * 0x9e3779b97f4a7c15ull >> 58];
    uint64_t pages = nvn_sparse_gen(), segments = vka_mem_gen(), fin = nvn_pool_fin();
    if (c->a != a || c->n != n || c->fence != fence || c->pages != pages || c->segments != segments || c->fin != fin) {
        *c = (binding){a, n, fence, pages, segments, fin};
        uint64_t skip = nvn_sparse_leading_hole(a, n);
        if (!skip) return 0;
        VkBuffer b; VkDeviceSize off;
        uint64_t run = vka_buffer_run(a + skip, n - skip, &b, &off, &c->p);
        if (!run) return 0;
        uint64_t all = vka_storage_view(a, n, &b, &off);
        if (all <= skip || fin != nvn_pool_fin() || pages != nvn_sparse_gen() || segments != vka_mem_gen()) return 0;
        c->view = (VkDescriptorBufferInfo){b, off, all};
        c->run = run < all - skip ? run : all - skip;
    }
    if (!c->run) return 0;
    *bi = c->view; *physical = c->p; *piece = c->run;
    return 1;
}
#endif
// Already sampled mode 4 indirect misses with level 5 breadcrumbs only.
// A physical run can cross several owners. Treat those as ambiguous.
// This measures shape alone, never authorizes placement or a draw.
static void geometry_owners(uint64_t sample, uint64_t addr, uint64_t sg, uint64_t mg) {
    uint64_t rows[16][2];
    unsigned holes = 0, mask = 0, exact = 0, partial = 0, multi = 0, absent = 0, clipped = 0, cold = 0;
    int nr = nvn_geometry_rows(addr, rows, 16, &holes, &mask);
    const char *why = nr == -1 ? "busy" : nr == -3 ? "row-cap" : nr < 0 ? "mapping" : NULL;
    if (why) goto done;
    if (pthread_mutex_trylock(&g_pmu)) { why = "busy"; goto done; }
    if (g_npool > 2048) why = "pool-cap";
    for (int i = 0; i < nr && !why; ++i) {
        if ((!i && (mask & 4)) || (i == nr-1 && (mask & 8))) { ++clipped; continue; }
        const pool_ent *p = NULL;
        uint64_t a = rows[i][0], e = rows[i][1];
        int many = 0;
        for (int j = 0; j < g_npool; ++j) {
            const pool_ent *q = &g_pool[j];
            if (!q->size || q->mem >= e) continue;
            if (q->size > UINTPTR_MAX - q->mem) { why = "overflow"; break; }
            if (q->mem + q->size <= a) continue;
            if (p) { many = 1; break; }
            p = q;
        }
        if (many) ++multi;
        else if (!p) ++absent;
        else if (a != p->mem || e-a != p->size) ++partial;
        else {
            ++exact;
            if (p->lazy == 1 && !p->part && !p->pbytes && !p->segs.lo) ++cold;
        }
    }
    pthread_mutex_unlock(&g_pmu);
done:
    if (sg != nvn_sparse_gen() || mg != vka_mem_gen()) why = "changed";
    if (why) VRED("geometry owners #%llu status=%s", (unsigned long long)sample, why);
    else VRED("geometry owners #%llu scope=%s rows=%d exact=%u coldExact=%u partial=%u multi=%u absent=%u clipped=%u holePages=%u",
              (unsigned long long)sample, mask ? "window" : "reservation", nr, exact, cold, partial, multi, absent, clipped, holes);
}
// Mode 4, sampled vertex and indirect index misses. Report cold request windows, never demand or authorize.
// Overlapping pool owners, existing segment coverage and partial window overlap stay unknown.
void vka_geometry_projection(uint64_t sample, uint64_t addr, uint64_t bytes, uint64_t sg, uint64_t mg, int indirect) {
    const uint64_t cap = 16ull << 20, mask = pg_align() - 1;
    uint64_t span[16][2], lo[16], hi[16], owner[16], total = 0, cold = 0, remaining = 0, prefix = 0;
    unsigned runs = 0, windows = 0, parts = 0;
    int ordinary = V.placed && V.placed_range && !V.fd_alias;
    const char *hold = NULL, *scope = "unknown";
    // The index sample ends at the first hole, reservation end, or walk cap. No draw length is known.
    uint64_t limit = indirect ? 32ull << 20 : bytes;
    if (!limit || (!indirect && limit > cap) || addr > UINT64_MAX - limit) { hold = "extent"; goto report; }
    prefix = nvn_geometry_window(addr, limit, &runs, &cold, &remaining, span, 16);
    scope = !remaining ? "outside" : prefix < limit && prefix < remaining ? "hole" :
            !indirect && prefix == limit ? "binding" : prefix == remaining ? "reservation-end" : "truncated";
    if (!prefix || (!indirect && prefix != bytes)) { hold = "incomplete"; goto report; }
    if (indirect ? runs > 16 : runs < 2 || runs > 8) { hold = "runs"; goto report; }
    if (pthread_mutex_trylock(&g_pmu)) { hold = "busy"; goto report; }
    if (pthread_rwlock_tryrdlock(&g_rw)) { pthread_mutex_unlock(&g_pmu); hold = "busy"; goto report; }
    for (unsigned i = 0; i < runs && !hold; ++i) {
        uint64_t a = span[i][0], e = span[i][1];
        if (!a || e <= a) { hold = "mapping"; break; }
        const pool_ent *p = NULL;
        for (int j = 0; j < g_npool; ++j) {
            const pool_ent *q = &g_pool[j];
            if (!q->size || q->mem >= e) continue;
            if (q->size > UINT64_MAX - q->mem) { hold = "overflow"; break; }
            if (q->mem + q->size <= a) continue;
            if (p || q->mem > a || q->mem + q->size < e) { hold = "owner"; break; }
            p = q;
        }
        if (hold) break;
        if (!p || p->lazy != 1) { hold = !p ? "absent" : p->lazy ? "busy" : "nonlazy"; break; }
        if (parts_placed(p, a, e)) { hold = "placed"; break; }
        uint64_t l = p->mem, h = l + p->size;
        int part = p->part && vkp_part(p->mem, p->size, a, e, part_gran(), &l, &h);
        if (h > UINT64_MAX - mask) { hold = "overflow"; break; }
        l &= ~mask; h = (h + mask) & ~mask;
        int k = sg_find(h - 1);
        if (k >= 0 && g_sg[k].hi > l) { hold = "coverage"; break; }
        unsigned j = 0;
        for (; j < windows; ++j) {
            if (owner[j] == p->id && l == lo[j] && h == hi[j]) break;
            if (l < hi[j] && lo[j] < h) { hold = "overlap"; break; }
        }
        if (hold || j < windows) continue;
        owner[windows] = p->id; lo[windows] = l; hi[windows++] = h; parts += part; total += h - l;
    }
    pthread_rwlock_unlock(&g_rw);
    pthread_mutex_unlock(&g_pmu);
report:
    if (sg != nvn_sparse_gen() || mg != vka_mem_gen()) hold = "changed";
    VRED("geometry projection #%llu draw=%s scope=%s prefix=%llu demand=%s placed=%d range=%d fd=%d align=%llu bytes=%llu cold=%llu runs=%u windows=%u parts=%u projected=%llu status=%s",
         (unsigned long long)sample, indirect ? "index-unknown" : "vertex", scope, (unsigned long long)prefix,
         !prefix ? "unknown" : !cold ? "all" : cold == prefix ? "none" : "partial",
         !!V.placed, !!V.placed_range, !!V.fd_alias, (unsigned long long)(mask + 1),
         (unsigned long long)bytes, (unsigned long long)cold, runs, hold ? 0 : windows, hold ? 0 : parts,
         (unsigned long long)(hold ? 0 : total), hold ? hold : !ordinary ? "mode" : indirect ? "prefix-only" : total > cap ? "over-cap" : "fits");
    if (indirect && VKA_ENV("DM_VK_CRUMBS", 0) >= 5) geometry_owners(sample, addr, sg, mg);
}
#endif
