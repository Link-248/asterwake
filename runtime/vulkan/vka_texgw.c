// Textures, one part: textures whose memory a shader writes as a buffer
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
uint64_t vka_frame(void);
gw_t *g_gw;
int g_ngw, g_gwcap;
uint64_t g_gwseq = 1, g_gw_over, g_gw_late;
_Atomic uint64_t g_ub_write_epoch;
struct gwk g_gwk;   // nbig past GWK_BIG: anything may lie under one
void gwk_note(uint64_t lo, uint64_t hi) {
    if (hi <= lo) return;
    if (hi - lo > 256u << 10) { if (g_gwk.nbig < GWK_BIG) { g_gwk.big[g_gwk.nbig][0] = lo; g_gwk.big[g_gwk.nbig][1] = hi; } if (g_gwk.nbig <= GWK_BIG) g_gwk.nbig++; return; }
    for (uint64_t b = lo >> 8; b <= (hi - 1) >> 8; b++) g_gwk.bit[b % GWK_BITS / 64] |= 1ull << (b & 63);
}
static int gwk_over(uint64_t a, uint64_t n) {
    for (uint64_t b = a >> 8; b <= (a + n - 1) >> 8; b++) if (g_gwk.bit[b % GWK_BITS / 64] >> (b & 63) & 1) return 1;
    if (g_gwk.nbig > GWK_BIG) return 1;
    for (int i = 0; i < g_gwk.nbig; i++) if (g_gwk.big[i][0] < a + n && a < g_gwk.big[i][1]) return 1;
    return 0;
}
uint64_t vka_ub_write_epoch(void) { return atomic_load_explicit(&g_ub_write_epoch, memory_order_acquire); }
int g_gw_due;   // a buffer copy or fill was recorded that no image over it has yet (vka_tex_gw_apply): replay thread
static void gw_add(int kind, uint64_t dst, uint64_t n, uint64_t src, uint32_t value, const void *data) {
    if (!n) return;
    g_gw_due |= kind == GW_COPY || kind == GW_FILL;
    vka_staging_gpu(dst, n);
    vka_late_gpu(dst, n);
#ifdef DM_GENERIC_HOST
    if (kind != GW_OPAQUE && DM_GAME_RENDER_COND == 2) vka_rc_transfer(dst, n);
#endif
    vka_tbuf_wrote(dst, n);   // (images of buffer textures over it are copied again at their next use)
    pthread_mutex_lock(&g_tmu);
    if (vka_grid_enabled && kind==GW_COPY) grid_copy(src,dst,n,data!=NULL);
    if (kind != GW_UPDATE && (V.ub_join || V.ub_shadows)) atomic_fetch_add_explicit(&g_ub_write_epoch, 1, memory_order_release);
    if (g_ngw == g_gwcap) { g_gwcap = g_gwcap ? 2 * g_gwcap : 256; g_gw = realloc(g_gw, (size_t)g_gwcap * sizeof *g_gw); }
    if (kind == GW_OPAQUE)   // the same range again in this submission (a storage buffer bound by draw after draw): one entry, at the newest place
        for (int i = g_ngw - 1; i >= 0 && i >= g_ngw - 16 && !g_gw[i].fence; i--) {
            if (g_gw[i].kind == GW_COPY) break;   // the copy may need the earlier store at its original position
            if (g_gw[i].kind != GW_OPAQUE || g_gw[i].lo != dst || g_gw[i].hi != dst + n) continue;
            gw_t w = g_gw[i]; memmove(&g_gw[i], &g_gw[i + 1], (size_t)(g_ngw - 1 - i) * sizeof *g_gw); w.seq = g_gwseq++; g_gw[g_ngw - 1] = w; pthread_mutex_unlock(&g_tmu); return; }
    if (kind == GW_UPDATE)   // the same inline update range again in this submission (Splatoon Raiders' 1,550 occlusion queries: 11,010 updates to 7 ranges): overwrite in place
        for (int i = g_ngw - 1; i >= 0 && i >= g_ngw - 16 && !g_gw[i].fence; i--) {
            if (g_gw[i].kind == GW_COPY) break;
            if (g_gw[i].kind == GW_UPDATE && g_gw[i].lo == dst && g_gw[i].hi == dst + n && g_gw[i].data) {
                memcpy(g_gw[i].data, data, (size_t)n);
                gw_t w = g_gw[i]; memmove(&g_gw[i], &g_gw[i + 1], (size_t)(g_ngw - 1 - i) * sizeof *g_gw); w.seq = g_gwseq++; g_gw[g_ngw - 1] = w;
                pthread_mutex_unlock(&g_tmu); return;
            }
            if (g_gw[i].lo < dst + n && dst < g_gw[i].hi) break;
        }
    if (kind != GW_OPAQUE) gwk_note(dst, dst + n);
    uint8_t *cp = kind == GW_COPY ? (uint8_t *)data : NULL;   // an optional snapshot owned by the copy, freed with the write
    if (kind == GW_UPDATE && (cp = malloc(n))) memcpy(cp, data, n); else if (kind == GW_UPDATE) kind = GW_OPAQUE;
    g_gw[g_ngw++] = (gw_t){dst, dst + n, src, g_gwseq++, 0, (uint32_t)kind, value, cp};
    pthread_mutex_unlock(&g_tmu);
}
int mip_moves;   // exact copies with a linear scratch snapshot in this submission (g_tmu)
void vka_tex_gw_fill(uint64_t dst, uint64_t n, uint32_t value) { gw_add(GW_FILL, dst, n, 0, value, NULL); }
void vka_tex_gw_update(uint64_t dst, uint64_t n, const void *data) { gw_add(GW_UPDATE, dst, n, 0, 0, data); }
void vka_tex_gw_opaque(uint64_t dst, uint64_t n) { gw_add(GW_OPAQUE, dst, n, 0, 0, NULL); }
// Each draw writes its own log. The bitmap writer uses an ordinary load before
// its atomic OR, and the older page hash can fill. Recycle logs on completion,
// growing to the game's high-water mark. Logs using the same table while recording
// share the immutable guest ranges needed to decode their bits after the fence.
typedef struct {
    const uint8_t *table;
    int count;
    size_t refs;
    uint64_t ranges[][2];
} gml_table;
typedef struct gml_log {
    struct gml_log *next;
    vka_span s;
    uint64_t fence;
    uint64_t reuse_after; // A later submission may also read this bitmap. Decode stores at the original fence.
    gml_table *map;
} gml_log;
static gml_log *g_gml_pending, *g_gml_free;
uint64_t g_gml_pages, g_gml_none;
int vka_tex_gml_take(VkDescriptorBufferInfo *bi, const uint8_t *table, int count) {
    pthread_mutex_lock(&g_tmu);
    gml_log **slot = &g_gml_free;
    if (*slot && (*slot)->reuse_after) {
        uint64_t done = vka_done();
        while (*slot && (*slot)->reuse_after > done) slot = &(*slot)->next;
    }
    gml_log *log = *slot;
    if (!log) {
        log = calloc(1, sizeof *log);
        if (!log) goto no_memory;
        if (!vka_static(VKA_GML_BYTES, V.sb_align, &log->s)) { free(log); goto no_memory; }
        *slot = log;
    }
    gml_table *map = g_gml_pending && !g_gml_pending->fence ? g_gml_pending->map : NULL;
    if (!map || map->table != table) {
        map = malloc(sizeof *map + (size_t)count * sizeof map->ranges[0]);
        if (!map) goto no_memory;
        map->table = table;
        map->count = count;
        map->refs = 0;
        for (int i = 0; i < count; i++)
            memcpy(map->ranges[i], table + (size_t)(i + 1) * DMSH_GMEM_MAP_ENTRY, sizeof map->ranges[i]);
    }
    map->refs++;
    log->map = map;
    log->fence = 0;
    log->reuse_after = 0;
    memset(log->s.ptr, 0, VKA_GML_BYTES);
    *slot = log->next;
    log->next = g_gml_pending;
    g_gml_pending = log;
    *bi = (VkDescriptorBufferInfo){log->s.buf, log->s.off, VKA_GML_BYTES};
    pthread_mutex_unlock(&g_tmu);
    return 1;
no_memory:
    g_gml_none++;
    pthread_mutex_unlock(&g_tmu);
    VRED_ONCE("no memory for a raw global memory write log: its stores are not followed into textures");
    return 0;
}
// The live images with storage by start address (g_by), kept while none joins or leaves (g_live_gen; an image's storage address never changes), and the furthest end among
// each one and those before it (g_by_end), so a search for the images over a range stops as soon as none before can reach it. Caller holds g_tmu
vka_img **g_by;
uint64_t *g_by_end, g_by_gen = ~0ull;
int g_bycap, g_nby;
int by_room(void) {
    if (g_bycap >= g_nlive) return 1;
    int n = g_nlive + 256;
    vka_img **v = realloc(g_by, (size_t)n * sizeof *v);
    if (!v) return 0;
    g_by = v;
    uint64_t *end = realloc(g_by_end, (size_t)n * sizeof *end);
    if (!end) return 0;
    g_by_end = end; g_bycap = n; g_by_gen = ~0ull;
    return 1;
}
int by_sorted(void) {
    if (!by_room()) return 0;
    if (g_by_gen == g_live_gen) return 1;
    g_nby = 0; for (int j = 0; j < g_nlive; j++) if (g_live[j]->mem) g_by[g_nby++] = g_live[j];
    qsort(g_by, (size_t)g_nby, sizeof *g_by, img_by_mem); g_by_gen = g_live_gen;
    uint64_t end = 0; for (int j = 0; j < g_nby; j++) { uint64_t e = (uint64_t)(uintptr_t)g_by[j]->mem + g_by[j]->L.size; if (e > end) end = e; g_by_end[j] = end; }
    return 1;
}
// If the address index could not grow, check the same half-open range on the live list.
vka_img *by_next(int sorted, int *j, uint64_t lo, uint64_t hi) {
    while (*j > 0) {
        int i = --*j;
        if (sorted && g_by_end[i] <= lo) break;
        vka_img *im = sorted ? g_by[i] : g_live[i];
        uint64_t a = (uint64_t)(uintptr_t)im->mem;
        if (a && a < hi && a + im->L.size > lo) return im;
    }
    return NULL;
}
void gw_grow(void) { if (g_ngw == g_gwcap) { g_gwcap = g_gwcap ? 2 * g_gwcap : 256; g_gw = realloc(g_gw, (size_t)g_gwcap * sizeof *g_gw); } }
static void gml_entry(void *arg, int k) {
    const gml_log *log = arg;
    if (k - 1 >= log->map->count) return;
    uint64_t a = log->map->ranges[k - 1][0], b = log->map->ranges[k - 1][1];
    uint64_t p, run = nvn_sparse_buffer_run(a, b - a, &p);
    if (run) { a = p; b = p + run; }   // a sparse pool's pages: the write is to the physical memory behind them, as for a bound buffer (vka_draw.c ssbo_desc)
    for (int j = g_ngw - 1; j >= 0 && j >= g_ngw - 32; j--)
        if (g_gw[j].kind == GW_OPAQUE && !g_gw[j].value && g_gw[j].fence == log->fence && g_gw[j].lo <= a && g_gw[j].hi >= b) return;
    vka_staging_gpu(a, b - a);
    gw_grow(); g_gw[g_ngw++] = (gw_t){a, b, 0, g_gwseq++, log->fence, GW_OPAQUE, 0, NULL}; g_gml_pages += (b - a) >> 12;
}
void gml_poll(void) {   // caller holds g_tmu
    uint64_t done = vka_done();
    if (!g_gml_pending) return;
    int track = V.ub_join || V.ub_shadows;
    int before = track ? g_ngw : 0;
    gml_log **link = &g_gml_pending;
    while (*link) {
        gml_log *log = *link;
        if (!log->fence || log->fence > done) { link = &log->next; continue; }
        vka_gml_walk((const uint32_t *)log->s.ptr, gml_entry, log);
        *link = log->next;
        if (log->map && !--log->map->refs) free(log->map);
        log->map = NULL;
        log->next = g_gml_free;
        g_gml_free = log;
    }
    if (track && g_ngw != before) atomic_fetch_add_explicit(&g_ub_write_epoch, 1, memory_order_release);
}
// DM_VK_NANSCAN storage watch: the first 64 bytes of every tracked texture's storage, checked at each submission; a change the dirty tracker did not see (no CPU fault) is logged
// with the compute shaders the submissions since its upload dispatched (a GPU writer)
enum { WD_N = 4096 };
static struct { uint64_t fence, key; } g_wd[WD_N];
static uint64_t g_nwd;
void vka_tex_watch_dispatch(uint64_t key) {
    uint64_t f = vka_fence_last() + 1;
    for (uint64_t i = g_nwd > 64 ? g_nwd - 64 : 0; i < g_nwd; i++) if (g_wd[i % WD_N].fence == f && g_wd[i % WD_N].key == key) return;
    g_wd[g_nwd % WD_N].fence = f; g_wd[g_nwd % WD_N].key = key; g_nwd++;
}
uint64_t vka_frame(void);
// The GPU's view of the same bytes: copied out of the pool's buffer in this submission, compared with what the CPU reads once it is done
typedef struct { vka_span s; const uint8_t *mem; uint64_t serial; } gv_t;
static void gview_report(void *arg) {
    gv_t *g = arg; char a[40], b[40]; for (int j = 0; j < 16; j++) { snprintf(a + 2 * j, 3, "%02x", g->s.ptr[j]); snprintf(b + 2 * j, 3, "%02x", g->mem[j]); }
    char sd[400]; void vka_mem_describe(uint64_t, char *, size_t); vka_mem_describe((uint64_t)(uintptr_t)g->mem, sd, sizeof sd);
    char mp_[200] = ""; { FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t ad = (uintptr_t)g->mem;
        while (f && fgets(ln, sizeof ln, f)) { unsigned long lo, hi; if (sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && ad >= lo && ad < hi) { ln[strcspn(ln, "\n")] = 0; snprintf(mp_, sizeof mp_, "%.120s", ln); break; } } if (f) fclose(f); }
    VLOG("NaN scan: watch: serial %llu at %p: the GPU reads %s, the CPU reads %s (%s); %s; maps %s", (unsigned long long)g->serial, (const void *)g->mem, a, b, memcmp(g->s.ptr, g->mem, 256) ? "DIFFERENT memory" : "the same", sd, mp_);
}
static void gview(VkCommandBuffer cb, const vka_img *im) {
    static gv_t g[16]; static int n; if (n >= 16 || !cb) return;
    VkBuffer b; VkDeviceSize o; if (!vka_addr((uint64_t)(uintptr_t)im->mem, 256, &b, &o, NULL)) return;
    gv_t *x = &g[n]; if (!vka_static(256, 16, &x->s)) return; n++;
    x->mem = im->mem; x->serial = im->serial;
    vka_barrier(cb); VkBufferCopy c = {o, x->s.off, 256}; vk.vkCmdCopyBuffer(cb, b, x->s.buf, 1, &c); vka_barrier(cb);
    vka_after(vka_fence_last() + 1, gview_report, x);
}
// DM_VK_NANSCAN: placed memory against mprotect, once. Six 4 KB pages of a placed pool: each written by the CPU, some protected read-only and back as the dirty tracker
// does, then copied by the GPU into a buffer; when the submission is done the GPU's bytes are compared with what the CPU reads
static uint8_t *g_pt;
static vka_span g_pt_out;
static void ptest_report(void *arg) {
    (void)arg; static const char *what[6] = {"written, untouched", "written, then read-only, then read-write", "written, then read-only (still read-only)", "read-only then read-write, then written",
                                             "written, read-only, read-write, written again", "written, read-only and back 64 times"};
    for (int p = 0; p < 6; p++) { const uint8_t *c = g_pt + 4096 * p, *g = g_pt_out.ptr + 4096 * p; int d = 0; for (int i = 0; i < 4096; i++) d += c[i] != g[i];
        VLOG("NaN scan: placed memory test: page %d (%s): %d of 4096 bytes differ between the CPU (%02x%02x%02x%02x) and the GPU (%02x%02x%02x%02x)", p, what[p], d, c[0], c[1], c[2], c[3], g[0], g[1], g[2], g[3]); }
}
static void ptest(VkCommandBuffer cb) {
    static int done; if (done || !cb) return; done = 1;
    uint8_t *m = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (m == MAP_FAILED) return;
    memset(m, 0x11, 1 << 16);
    mtl_pool_add(m, 1 << 16);
    VkBuffer b; VkDeviceSize o; if (!vka_addr((uint64_t)(uintptr_t)m, 6 * 4096, &b, &o, NULL) || !vka_static(6 * 4096, 16, &g_pt_out)) { VLOG("NaN scan: placed memory test: not placed"); return; }
    g_pt = m; uint8_t *P[6]; for (int i = 0; i < 6; i++) P[i] = m + 4096 * i;
    memset(P[0], 0xa0, 4096);
    memset(P[1], 0xa1, 4096); mprotect(P[1], 4096, PROT_READ); mprotect(P[1], 4096, PROT_READ | PROT_WRITE);
    memset(P[2], 0xa2, 4096); mprotect(P[2], 4096, PROT_READ);
    mprotect(P[3], 4096, PROT_READ); mprotect(P[3], 4096, PROT_READ | PROT_WRITE); memset(P[3], 0xa3, 4096);
    memset(P[4], 0x44, 4096); mprotect(P[4], 4096, PROT_READ); mprotect(P[4], 4096, PROT_READ | PROT_WRITE); memset(P[4], 0xa4, 4096);
    memset(P[5], 0xa5, 4096); for (int k = 0; k < 64; k++) { mprotect(P[5], 4096, PROT_READ); mprotect(P[5], 4096, PROT_READ | PROT_WRITE); }
    vka_barrier(cb); VkBufferCopy c = {o, g_pt_out.off, 6 * 4096}; vk.vkCmdCopyBuffer(cb, b, g_pt_out.buf, 1, &c); vka_barrier(cb);
    vka_after(vka_fence_last() + 1, ptest_report, NULL);
}
// An image whose texture's pool was finalized since the image was made (or is another pool now): the game may have unmapped its storage, so it is not read again (re-uploads,
// scans); the image keeps its content. Caller holds g_tmu and nvn_pool_use from this check until it is done reading the storage. Cheap: the table is looked up only when a
// pool was finalized since the image's last check
int img_pool_dead(vka_img *im) {
    if (im->pdead) return 1;
    if (!im->pool || !im->pgen) return 0;
    uint64_t f = nvn_pool_fin(); if (f == im->pfin) return 0;
    im->pfin = f;
    if (nvn_pool_live(im->pool, NULL, NULL) == im->pgen) return 0;
    im->pdead = 1; im->track = 0;   // (vtrack stays: view_of's level cut follows it; every loop that refreshes checks pdead first)
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(tex, "texture serial %llu (storage %p): its pool %p was finalized: its image keeps its content, its storage is not read again", (unsigned long long)im->serial, (void *)im->mem, im->pool);
    return 1;
}
void watch_scan(VkCommandBuffer cb) {   // caller holds g_tmu and nvn_pool_use
    ptest(cb);
    static int nlog;
    if (nlog >= 24) return;
    for (int i = 0; i < g_nlive && nlog < 24; i++) {
        vka_img *im = g_live[i];
        if (!im->up_fence || !watch_readable(im)) continue;
        uint64_t h = mem_hash(im->mem, im->L.size < 64 ? im->L.size : 64);
        if (h == im->head) continue;
        im->head = h;
        if (nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) continue;   // a CPU write the tracker saw
        char keys[300] = ""; size_t o = 0; int nk = 0;
        for (uint64_t j = g_nwd > WD_N ? g_nwd - WD_N : 0; j < g_nwd && nk < 12; j++) if (g_wd[j % WD_N].fence >= im->up_fence) { o += (size_t)snprintf(keys + o, sizeof keys - o, " %016llx@%llu", (unsigned long long)g_wd[j % WD_N].key, (unsigned long long)g_wd[j % WD_N].fence); nk++; }
        nlog++;
        char why[600], mp_[160] = ""; nvn_dirty_debug(im->span, im->mem, im->L.size, im->stamp, why, sizeof why);
        { FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t a = (uintptr_t)im->mem; int nv = 0;
          while (f && fgets(ln, sizeof ln, f)) { nv++; unsigned long lo, hi; if (!mp_[0] && sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) { ln[strcspn(ln, "\n")] = 0; snprintf(mp_, sizeof mp_, "%.100s", ln); } }
          if (f) fclose(f); size_t k = strlen(mp_); snprintf(mp_ + k, sizeof mp_ - k, " (%d mappings)", nv); }
        char df[200] = ""; if (im->snap) { size_t n = im->L.size < 256 ? im->L.size : 256, k = 0; while (k < n && im->snap[k] == im->mem[k]) k++; k &= ~(size_t)15;
            size_t o = (size_t)snprintf(df, sizeof df, "first change at +%#zx: ", k); for (size_t j = k; j < k + 16 && j < n; j++) o += (size_t)snprintf(df + o, sizeof df - o, "%02x", im->snap[j]);
            o += (size_t)snprintf(df + o, sizeof df - o, " -> "); for (size_t j = k; j < k + 16 && j < n; j++) o += (size_t)snprintf(df + o, sizeof df - o, "%02x", im->mem[j]);
            memcpy(im->snap, im->mem, n); }
        VLOG("NaN scan: watch: %s; frame %llu", df, (unsigned long long)vka_frame());
        gview(cb, im);
        VLOG("NaN scan: watch: storage of texture serial %llu (%p+%#llx, format %#x %ux%u) changed with no CPU fault; uploaded in submission %llu, now %llu done / %llu recorded; compute since:%s; %s; maps: %s",
             (unsigned long long)im->serial, (const void *)im->mem, (unsigned long long)im->L.size, im->d.format, im->w, im->h, (unsigned long long)im->up_fence, (unsigned long long)vka_done(), (unsigned long long)vka_fence_last(), keys, why, mp_);
    }
}
void vka_tex_gw_commit(uint64_t fence) {   // the writes recorded since the last commit belong to this submission
    pthread_mutex_lock(&g_tmu);
    mip_moves = 0;
    for (int i = g_ngw - 1; i >= 0 && !g_gw[i].fence; i--) g_gw[i].fence = fence;
    for (gml_log *log = g_gml_pending; log && !log->fence; log = log->next) log->fence = fence;
    pthread_mutex_unlock(&g_tmu);
}
// A placed mapping can be CPU readable even when the kernel rejects a read
// through process_vm_readv. Its segment stays live through a reserved replay
// fence (vka_mem.c unplace). Keep the guarded read for all other storage.
static uint64_t gw_base(uint8_t *dst, uintptr_t a, uint64_t n, uint64_t done) {
    if (vka_rp_prep_fence() <= done) return dm_guest_read_mapped(dst, a, n);
    uint64_t start = 0, holes = 0;
    for (uint64_t i = 0; i < n; ) {
        VkBuffer buf; VkDeviceSize off;
        uint64_t len = vka_addr_run(a + i, n - i, &buf, &off);
        if (!len) { i += 4096 - ((a + i) & 4095); continue; }   // next guest page
        if (!dm_guest_unmapped(a + i, len)) {
            if (start < i) holes += dm_guest_read_mapped(dst + start, a + start, i - start);
            memcpy(dst + i, (const void *)(a + i), len);
            start = i + len;
        }
        i += len;
    }
    if (start < n) holes += dm_guest_read_mapped(dst + start, a + start, n - start);
    return holes;
}
// The storage [mem, mem + n) as the GPU sees it after the writes recorded so far: NULL = memory as it is (no pending write over it), else a malloc'd copy with the pending writes
// applied in order. *seen = the newest write the content includes with every older one (the writes not done and not applied, opaque ones, cap it). Caller holds g_tmu
uint8_t *gw_content(const uint8_t *mem, uint64_t n, uint64_t *seen) {
    uint64_t a = (uint64_t)(uintptr_t)mem, b = a + n, done = vka_done(), cap = g_gwseq - 1; uint8_t *c = NULL;
    for (int i = 0; i < g_ngw; i++) {
        gw_t *w = &g_gw[i];
        if (w->fence && w->fence <= done) continue;   // landed: memory has it
        if (w->hi <= a || w->lo >= b) continue;
        if (w->kind == GW_OPAQUE || (w->kind == GW_COPY && w->data)) { if (w->seq - 1 < cap) cap = w->seq - 1; continue; }
        if (!c) {
            if (!(c = malloc(n))) { cap = 0; break; }
            // A partial write cannot supply the unreadable remainder. Re-upload once it lands.
            if ((w->lo > a || w->hi < b) && gw_base(c, a, n, done) && w->seq <= cap) cap = w->seq - 1;
        }
        uint64_t lo = w->lo > a ? w->lo : a, hi = w->hi < b ? w->hi : b;
        if (w->kind == GW_FILL) { for (uint64_t k = lo; k < hi; k++) { uint32_t v = w->value; c[k - a] = ((const uint8_t *)&v)[(k - w->lo) & 3]; } }
        else if (w->kind == GW_UPDATE) memcpy(c + (lo - a), w->data + (lo - w->lo), hi - lo);
        else {   // a copy: its source as the GPU will read it, which an earlier pending write over the source would change (then the write lands later: re-uploaded)
            const uint8_t *s = (const uint8_t *)(uintptr_t)(w->src + (lo - w->lo));
            for (int j = 0; j < i; j++) { const gw_t *x = &g_gw[j]; if ((!x->fence || x->fence > done) && x->lo < w->src + (hi - w->lo) && x->hi > w->src + (lo - w->lo)) { if (w->seq - 1 < cap) cap = w->seq - 1; break; } }
            memmove(c + (lo - a), s, hi - lo);
        }
    }
    *seen = cap;
    return c;
}
// A raw store's address becomes known at its fence. Before then, an index
// snapshot cannot establish the contents of a range that store could reach.
int gml_may_write(uint64_t a, uint64_t n, uint64_t done) {
    for (const gml_log *log = g_gml_pending; log; log = log->next) {
        if (log->fence && log->fence <= done) continue;
        if (!log->map) return 1;
        for (int i = 0; i < log->map->count; i++)
            if (log->map->ranges[i][0] < a + n && log->map->ranges[i][1] > a) return 1;
    }
    return 0;
}
// A raw store not yet read from its log could reach [a, a + n): until then vka_staging.h cannot tell the GPU's writes from the CPU's
int vka_tex_raw_pending(uint64_t a, uint64_t n) {
    pthread_mutex_lock(&g_tmu); int r = gml_may_write(a, n, 0); pthread_mutex_unlock(&g_tmu); return r;
}
#ifdef DM_GENERIC_HOST
// Mode 2 only. A report supplies the initial count, so ignore writes recorded before it.
// Use the same pending writes as texture uploads. Only immutable inline data and stable copy sources can extend a fill.
uint64_t vka_tex_counter_mark(void) {
    pthread_mutex_lock(&g_tmu);
    uint64_t next = g_gwseq;
    pthread_mutex_unlock(&g_tmu);
    return next;
}
int vka_tex_counter_read(uint64_t a, uint64_t since, uint64_t done, uint64_t *v) {
    unsigned covered = 0;
    pthread_mutex_lock(&g_tmu);
    for (int i = g_ngw - 1; i >= 0 && g_gw[i].seq >= since && covered != 255; i--) {
        const gw_t *w = &g_gw[i];
        if (w->hi <= a || w->lo >= a + 8 || (w->fence && w->fence <= done)) continue;
        for (unsigned j = 0; j < 8; j++) {
            if ((covered & (1u << j)) || a + j < w->lo || a + j >= w->hi) continue;
            if (!v) goto unknown;
            uint64_t off = a + j - w->lo;
            if (w->kind == GW_FILL) ((uint8_t *)v)[j] = ((const uint8_t *)&w->value)[off & 3];
            else if (w->kind == GW_UPDATE) ((uint8_t *)v)[j] = w->data[off];
            else if (w->kind == GW_COPY && !w->data) {
                // A prior write can be missing from host memory and a later one can
                // have landed already. Reject either hazard, including shader stores.
                uint64_t src = w->src + off;
                if (!vka_counter_source(src) || gml_may_write(src, 1, done)) goto unknown;
                for (int k = 0; k < g_ngw; k++) {
                    const gw_t *x = &g_gw[k];
                    if (src >= x->lo && src < x->hi && (!x->fence || x->fence > done)) goto unknown;
                }
                ((uint8_t *)v)[j] = *(const uint8_t *)(uintptr_t)src;
            } else goto unknown;
            covered |= 1u << j;
        }
    }
    int known = !covered || !gml_may_write(a, 8, done);
    pthread_mutex_unlock(&g_tmu);
    return known;
unknown:
    pthread_mutex_unlock(&g_tmu);
    return 0;
}
#endif
// SPDX-License-Identifier: GPL-3.0-or-later
// A minimal-layout image is separate from the pool bytes a CPU or buffer copy reads.
// Pack only the texels. An explicit copy writes its destination. A producing
// submission can also publish its own image for later reads of the pool.
#include "vka_mip_back_spv.h"
typedef struct { uint32_t w, h, bpb, levels, order, off[16], check_base, checks; } mip_params;
static VkDescriptorSetLayout mip_dsl;
static VkPipelineLayout mip_layout;
static VkPipeline mip_pipe;

static int mip_pipeline(void) {
    if (mip_pipe) return 1;
    VkDescriptorSetLayoutBinding binding[2];
    for (unsigned i = 0; i < 2; i++) binding[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo ds = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = binding};
    if (!mip_dsl && vk.vkCreateDescriptorSetLayout(V.dev, &ds, NULL, &mip_dsl)) return 0;
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mip_params)};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &mip_dsl,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    if (!mip_layout && vk.vkCreatePipelineLayout(V.dev, &pl, NULL, &mip_layout)) return 0;
    VkShaderModule mod;
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof mip_back_spv, .pCode = mip_back_spv};
    if (vk.vkCreateShaderModule(V.dev, &sm, NULL, &mod)) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = mip_layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &mip_pipe);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) mip_pipe = VK_NULL_HANDLE;
    return !r;
}

// Device setup runs once before publishing V, outside both replay and the texture lock.
void vka_mip_prepare(void) {
    const char *opt=getenv("DM_VK_GRID_TRACE");
    vka_grid_enabled=opt && atoi(opt)==2 ? 2 : 0;
    if (vka_grid_enabled) VLOG("grid trace mode=%d mip writeback=%d slots=%d bytes=%d",vka_grid_enabled,VKA_ENV("DM_VK_MIP_WRITEBACK",1),GRID_SLOTS,GRID_SIZE);
    if (!mip_pipeline()) VRED("Cannot prepare the tiled mip copy pipeline");
}

int mip_candidate(const vka_img *im) {
    return im->d.flags == NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT && im->levels > 1 && im->levels <= 16 &&
        im->d.target == NVN_TEXTURE_TARGET_2D && !im->d.pkg_layout &&
        im->pool && im->pgen && im->mem && im->L.size && im->L.size <= VKTL_PARK_ONCE_MAX && !im->L.tileH && !im->L.tileD &&
        im->f.bw == 1 && im->f.bh == 1 && im->f.kind < 3 && im->L.bpb == im->f.bpb &&
        (im->f.bpb == 1 || im->f.bpb == 2 || im->f.bpb == 4) && im->samples == 1 && im->layers == 1 && im->depth == 1 &&
        im->levels == im->d.levels && im->w == im->d.width && im->h == im->d.height && !im->par && !im->rs &&
        !im->nkids && !im->is_video && !im->wt && !im->vpool && !im->m.z && !im->block_source &&
        im->track && im->span && im->from_mem && !im->base && !im->half && !im->soft && (im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
}

// Entry zero is the sink. A mapped segment can be reached by a raw store,
// but only its bit tells us whether a shader actually wrote the segment.
// Inspect completed logs here. For open or queued logs, gather the relevant
// words for the GPU without retiring the logs or waiting on the CPU.
enum { MIP_CHECK_MAX = 256, MIP_UNKNOWN = -1, MIP_CONFLICT = -2, MIP_LIMIT = -3 };
typedef struct { gml_log *log; uint32_t word, mask; } mip_check;
static int mip_store_checks(uint64_t a, uint64_t n, mip_check *out) {
    if (g_gml_none) return MIP_UNKNOWN;
    if (!g_gml_pending) return 0;
    uint64_t done = vka_done();
    int count = 0;
    for (gml_log *log = g_gml_pending; log; log = log->next) {
        const gml_table *map = log->map;
        if (!map) return MIP_UNKNOWN;
        // gmem_map records disjoint placed segments in address order.
        int first = 0, end = map->count;
        while (first < end) {
            int mid = first + (end - first) / 2;
            if (map->ranges[mid][1] <= a) first = mid + 1;
            else end = mid;
        }
        for (int i = first; i < map->count && map->ranges[i][0] < a + n; i++) {
            uint32_t word = (i + 1) >> 5, mask = 1u << ((i + 1) & 31);
            if (log->fence && log->fence <= done) {
                if (((const uint32_t *)log->s.ptr)[word] & mask) return MIP_CONFLICT;
            } else if (count && out[count-1].log == log && out[count-1].word == word) {
                out[count-1].mask |= mask;
            } else {
                if (count == MIP_CHECK_MAX) return MIP_LIMIT;
                out[count++] = (mip_check){log, word, mask};
            }
        }
    }
    return count;
}
int mip_store(VkCommandBuffer cb, vka_img *im, uint64_t target, mip_snapshot **save) {
    if (im->mip_pgen != im->pgen || !im->gpu_first || !im->gpu_owned || !im->inited || !mip_candidate(im)) return grid_reject(im,"candidate");
    unsigned pf = 0; int sp = 0;
    if (nvn_pool_live(im->pool, &pf, &sp) != im->pgen || sp || !(pf & NVN_MEMORY_POOL_FLAGS_CPU_CACHED) ||
        pf & (NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) return grid_reject(im,"pool");
    // A whole-chain copy requires an uncontested, tracked source. A competing
    // image, CPU edit or buffer writer can own even a single row in the chain.
    uintptr_t a = (uintptr_t)im->mem;
    uint64_t n = im->L.size;
    if (save && (g_gml_none || gml_may_write(a, n, 0))) return grid_reject(im,"global");
    for (int i = 0; i < g_ngw; i++) {
        const gw_t *w = &g_gw[i];
        if (w->seq > im->gw_seen && w->lo < a + n && w->hi > a) return grid_reject(im,"pending");
    }
    for (int i = 0; i < g_nlive; i++) {
        const vka_img *other = g_live[i];
        if (other == im || !other->mem || !vktl_ranges_overlap(a, n, (uintptr_t)other->mem, other->L.size)) continue;
        // A tracked reader of the previous contents has no writes to preserve.
        // Only producer writeback schedules its refresh via mip_published.
        // The first upload dates the reader. Reading it again in this frame
        // cannot make it a writer. Equal or unknown fences prove no order.
        int earlier = other->last_frame < im->wr_frame ||
            (other->last_frame == im->wr_frame && other->first_fence && other->first_fence < im->gpu_first);
        int reader = !save && other->pool == im->pool && other->pgen == im->pgen && other->span == im->span &&
            other->track && other->from_mem && other->inited && other->levels == 1 &&
            earlier && !other->gpu_owned && !other->gpu_last && !other->wr_frame &&
            !other->wt && !other->cpu_dirty && !other->wb_pending && !other->holds && !other->par && !other->nkids &&
            !other->vpool && !other->is_video && !other->block_source && !other->block_writer && !other->block_wrote;
        if (vka_grid_enabled) grid_overlap(im, other, reader, !!save);
        if (reader) continue;
        return grid_reject(im,"alias");
    }
    if (save && !mip_cpu_clean(im)) return grid_reject(im,"dirty");
    VkBuffer dst; VkDeviceSize dest;
    if (!vka_addr(target, n, &dst, &dest, NULL) || dest % V.sb_align) return grid_reject(im,"destination");
    VkBufferImageCopy regions[16];
    mip_params p = {im->w, im->h, im->f.bpb, im->levels, nvn_gob_switch2, {0}, 0, 0};
    uint32_t count = 0;
    for (uint32_t l = 0; l < p.levels; l++) {
        uint32_t bytes, h, z, bpb; unsigned th, td; uint64_t off;
        if (nvn_deswizzle_geom(&im->d, l, 0, &bytes, &h, &z, &off, &th, &td, &bpb) || z != 1 || th || td || bpb != p.bpb ||
            !bytes || !h || bytes > n || h > n || off % 512 || off >= im->L.size ||
            off + ((bytes + 63) / 64) * 512ull * ((h + 7) / 8) > n) return grid_reject(im,"geometry");
        uint32_t pitch = (bytes + 3) & ~3u;
        p.off[l] = (uint32_t)off;
        regions[l] = (VkBufferImageCopy){off, pitch / bpb, h, {im->aspect, l, 0, 1}, {0, 0, 0}, {bytes / bpb, h, 1}};
        count += pitch / 4 * h;
    }
    mip_check check[MIP_CHECK_MAX];
    int checks = save ? 0 : mip_store_checks(a, n, check);
    if (checks < 0) return grid_reject(im, checks == MIP_CONFLICT ? "global_hit" : checks == MIP_LIMIT ? "global_limit" : "global_unknown");
    p.check_base = n / 4;
    p.checks = checks;
    VkDeviceSize scratch_bytes = n + 8u * p.checks;
    vka_span s;
    if (!mip_pipe || !vka_scratch(scratch_bytes, V.sb_align > 4 ? V.sb_align : 4, &s)) return grid_reject(im,"scratch");
    VkDescriptorSet set = vka_set_alloc(mip_dsl);
    if (!set) return grid_reject(im,"descriptor");
    VkDescriptorBufferInfo buffers[2] = {{s.buf, s.off, scratch_bytes}, {dst, dest, im->L.size}};
    VkWriteDescriptorSet wr[2];
    for (uint32_t i = 0; i < 2; i++) wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[i]};
    if (save && !(*save = malloc(sizeof **save))) return 0;
    // A CPU clear during the alias and log scans can restore exactly the
    // original upload. A producer may never accept that as a clean range.
    if (!save && nvn_dirty_since_span(im->span, im->mem, n, im->stamp)) return grid_reject(im,"producer_race");
    vk.vkUpdateDescriptorSets(V.dev, 2, wr, 0, NULL);
    for (uint32_t l = 0; l < p.levels; l++) regions[l].bufferOffset += s.off;
    vka_barrier(cb);
    vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, s.buf, p.levels, regions);
    for (int i = 0; i < checks;) {
        VkBuffer src = check[i].log->s.buf;
        VkBufferCopy copies[16];
        unsigned batch = 0;
        do {
            gml_log *log = check[i].log;
            if (log->fence && log->reuse_after < im->gpu_last) log->reuse_after = im->gpu_last;
            VkDeviceSize off = n + 8u * i;
            memcpy(s.ptr + off + 4, &check[i].mask, 4);
            copies[batch++] = (VkBufferCopy){log->s.off + 4u * check[i].word, s.off + off, 4};
            i++;
        } while (i < checks && batch < 16 && check[i].log->s.buf == src);
        vk.vkCmdCopyBuffer(cb, src, s.buf, batch, copies);
    }
    vka_barrier(cb);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, mip_pipe);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, mip_layout, 0, 1, &set, 0, NULL);
    vka_compute_push_invalidate();
    vk.vkCmdPushConstants(cb, mip_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    vk.vkCmdDispatch(cb, (count + 63) / 64, 1, 1);
    if (!save) {
        vka_barrier(cb);
        if (vka_grid_enabled) grid_producer(im, &s, n, p.checks);
        return checks ? MIP_CONDITIONAL : MIP_STORED;
    }
    uint64_t submitted = vka_rp_fence();
    if (im->last_fence < submitted) im->last_fence = submitted;
    **save = (mip_snapshot){s.buf, submitted, im->w, im->h, im->levels, im->d.format};
    memcpy((*save)->regions, regions, p.levels * sizeof *regions);
    mip_moves = 1;
    return 1;
}

// buf_copy recorded the guest copy first, preserving all padding. Only its
// destination can be written here. Never refresh an old source at copy time.
void vka_tex_gw_copy(VkCommandBuffer cb, uint64_t src, uint64_t dst, uint64_t n) {
    mip_snapshot *save = NULL;
    if (cb && n && !(n % 512) && n <= VKTL_PARK_ONCE_MAX && !vktl_ranges_overlap(src, n, dst, n)) {
        nvn_pool_use(1);
        pthread_mutex_lock(&g_tmu);
        int k;
        const uint8_t *mem = (const uint8_t *)(uintptr_t)src;
        for (vka_img *im = live_first(mem, &k); im; im = live_next(im, mem, &k)) {
            if (im->mem != mem || im->L.size != n || !im->mip_pgen || img_pool_dead(im)) continue;
            if (mip_store(cb, im, dst, &save)) break;
        }
        pthread_mutex_unlock(&g_tmu);
        nvn_pool_use(0);
    }
    gw_add(GW_COPY, dst, n, src, 0, save);
}

// The upload batch runs ahead of replay. Only the most recent overlapping
// write on the replay command buffer can supply a scratch snapshot (g_tmu).
const gw_t *mip_find(const vka_img *im) {
    uintptr_t a = (uintptr_t)im->mem;
    uint64_t n = im->L.size;
    for (int i = g_ngw - 1; i >= 0; i--) {
        const gw_t *w = &g_gw[i];
        if (w->hi <= a || w->lo >= a + n) continue;
        if (w->kind != GW_COPY || !w->data || w->fence || w->lo != a || w->hi != a + n) return NULL;
        const mip_snapshot *snap = (const mip_snapshot *)w->data;
        if (snap->fence != vka_rp_fence() || snap->width != im->w || snap->height != im->h ||
            snap->levels != im->levels || snap->format != im->d.format) return NULL;
        return w;
    }
    return NULL;
}

int mip_restore(vka_img *im, VkCommandBuffer cb) {
    if (!cb || cb != vka_rp_cb() || vka_rp_is_open() || !mip_candidate(im) || !(im->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return 0;
    const gw_t *w = mip_find(im);
    if (!w || g_gml_none || gml_may_write(w->lo, w->hi - w->lo, 0)) return 0;
    const mip_snapshot *snap = (const mip_snapshot *)w->data;
    vka_barrier(cb);
    vk.vkCmdCopyBufferToImage(cb, snap->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, im->levels, snap->regions);
    im->gw_seen = w->seq;
    return 1;
}

// Resolve one contiguous run of a copied range. Follow earlier copies backwards
// at their position in the log. A later write into the source cannot change it.
// A full shadow still rejects any pending source write, even a known one.
static const gw_t *gw_source(int before, uint64_t *src, uint64_t *len, uint64_t done, int follow,
                             int (*pending_store)(uint64_t, uint64_t, uint64_t)) {
    int base_copy = -1;
    for (int i = before - 1; i >= 0; i--) {
        const gw_t *w = &g_gw[i];
        if ((w->fence && w->fence <= done) || w->hi <= *src || w->lo >= *src + *len) continue;
        if (!follow) return w;
        if (w->lo > *src) { *len = w->lo - *src; continue; }
        if (*len > w->hi - *src) *len = w->hi - *src;
        if (w->kind != GW_COPY || w->data) return w;
        uint64_t off = *src - w->lo;
        // A raw shader store has no ordered byte payload. Check every link of an index copy.
        if (pending_store && (off > UINT64_MAX - w->src || *len > UINT64_MAX - (w->src + off) ||
                              pending_store(w->src + off, *len, done))) return w;
        base_copy = i;
        *src = w->src + off;
    }
    // If we need host bytes, a submitted write after the copy may already have
    // reached its source. Recorded payloads above and unsubmitted edits are safe.
    if (pending_store && base_copy >= 0 && g_gw[base_copy].fence) {
        for (int i = base_copy + 1; i < g_ngw; i++) {
            const gw_t *w = &g_gw[i];
            if (w->fence > done && w->lo < *src + *len && *src < w->hi)
                return &g_gw[base_copy];
        }
    }
    return NULL;
}
// Resolve the handle or pointer on its backing, following copies at their position in the log.
static inline __attribute__((always_inline)) int gw_uniform_value(uint64_t addr, unsigned n, void *out) {
    if (addr > UINT64_MAX - n) return 0;
    // Dispatches run outside a pass. Read a placed handle with no pending transfer in one lookup.
    if (n == 4 && !gwk_over(addr, n) && vka_addr(addr, n, NULL, NULL, NULL)) { memcpy(out, (const void *)(uintptr_t)addr, 4); return 1; }
    for (unsigned i = 0; i < n;) {
        VkBuffer b; VkDeviceSize o; uint64_t p, run = vka_buffer_run(addr + i, n - i, &b, &o, &p);
        if (!run) { p = addr + i; run = n - i; }   // guarded read for unplaced uniforms
        if (run == n && p == addr && !gwk_over(p, n)) return 0;   // the caller's CPU read gives the same
        pthread_mutex_lock(&g_tmu); uint64_t done = vka_done();
        if (gml_may_write(p, run, done)) goto unknown;
        while (run) {
            uint64_t src = p, len = run;
            const gw_t *w = gw_source(g_ngw, &src, &len, done, 1, gml_may_write);
            uint8_t *dst = (uint8_t *)out + i;
            if (!w) {
                if (gw_base(dst, src, len, done)) goto unknown;
            } else if (w->kind == GW_UPDATE) memcpy(dst, w->data + (src - w->lo), len);
            else if (w->kind == GW_FILL) {
                for (uint64_t k = 0; k < len; k++) dst[k] = ((const uint8_t *)&w->value)[(src - w->lo + k) & 3];
            } else goto unknown;
            i += len; p += len; run -= len;
        }
        pthread_mutex_unlock(&g_tmu);
    }
    return 1;
unknown:
    pthread_mutex_unlock(&g_tmu); return 0;
}
int vka_tex_storage_pointer(uint64_t addr, void *out) { return gw_uniform_value(addr, 8, out); }
int vka_tex_compute_handle(uint64_t addr, void *out) { return gw_uniform_value(addr, 4, out); }
// Overlay pending writes in GPU order (g_tmu held). Only handle prefetch
// accepts a partial result, revisiting unknown words when their fence lands.
static _Atomic uint64_t g_gwo_calls, g_gwo_scan;   // walks over the pending writes and the writes they looked at (the "address searches" line, vka_perf.c)
void vka_tex_overlay_counts(uint64_t *calls, uint64_t *scan) { *calls = atomic_load(&g_gwo_calls); *scan = atomic_load(&g_gwo_scan); }
static int gw_overlay(uint64_t a, uint64_t n, uint8_t *c, uint64_t done, uint64_t *retry,
                      int (*pending_store)(uint64_t, uint64_t, uint64_t)) {
    uint64_t b = a + n;
    atomic_fetch_add_explicit(&g_gwo_calls, 1, memory_order_relaxed); atomic_fetch_add_explicit(&g_gwo_scan, (uint64_t)g_ngw, memory_order_relaxed);
    static uint8_t unknown[65536];   // one byte per UBO byte, used only for partial handle tables
    int partial = 0;
    for (int i = 0; i < g_ngw; i++) {
        const gw_t *w = &g_gw[i];
        if (w->fence && w->fence <= done) continue;
        if (w->hi <= a || w->lo >= b) continue;
        uint64_t lo = w->lo > a ? w->lo : a, hi = w->hi < b ? w->hi : b;
        // A later update may cover an opaque write. For generated indices, switch
        // to final runs on the first such write or copy. Keep the linear path for fills and updates.
        int resolve = pending_store && (w->kind == GW_OPAQUE || w->kind == GW_COPY);
        if (resolve) { lo = a; hi = b; }
        while (lo < hi) {
            const gw_t *x = w;
            uint64_t src = lo, len = hi - lo;
            if (resolve) {
                x = gw_source(g_ngw, &src, &len, done, 1, pending_store);
            } else if (w->kind == GW_COPY && !w->data) {
                src = w->src + (lo - w->lo);
                x = gw_source(i, &src, &len, done, retry != NULL, NULL);
                if (x && !retry) return 0;
            }
            int opaque = x && (x->kind == GW_OPAQUE || x->kind == GW_COPY);
            if (opaque) {
                if (!retry) return 0;
                if (x->fence && x->fence < *retry) *retry = x->fence;
                if (!partial) { memset(unknown, 0, n); partial = 1; }
            } else if (c) {
                uint8_t *dst = c + (lo - a);
                if (!x) {
                    // Untouched index spans already have their CPU bytes.
                    if (!resolve || src != lo) {
                        uint64_t holes = gw_base(dst, src, len, done);
                        if (resolve && holes) return 0;
                    }
                } else if (x->kind == GW_UPDATE) memcpy(dst, x->data + (src - x->lo), len);
                else for (uint64_t k = 0; k < len; k++) dst[k] = ((const uint8_t *)&x->value)[(src - x->lo + k) & 3];
            }
            if (partial) memset(unknown + (lo - a), opaque, len);
            lo += len;
        }
        if (resolve) return 1;
    }
    // Never assemble a handle from a partial update and unknown bytes.
    if (partial) for (uint64_t i = 0; i < n; i += 4)
        if (unknown[i] | unknown[i + 1] | unknown[i + 2] | unknown[i + 3]) memset(c + i, 0, 4);
    return 1;
}
// Guest range [addr, addr + n) as the GPU sees it after the writes recorded so far (for a uniform buffer shadowed in scratch while inline updates are deferred in an open pass):
// 1 = known and written to out (or, when out is NULL, known without reading), 0 = an uncompleted opaque write or a copy from a range with a pending write overlaps [addr, addr + n)
int vka_tex_gw_read(uint64_t addr, uint64_t n, void *out) {
    if (!n) return 1;
    uint64_t done = vka_done();
    if (out) {
        if (vka_addr(addr, n, NULL, NULL, NULL)) memcpy(out, (const void *)(uintptr_t)addr, (size_t)n);
        else dm_guest_read_mapped(out, (uintptr_t)addr, (size_t)n);
    } else if (!vka_addr(addr, n, NULL, NULL, NULL) && dm_guest_unmapped((uintptr_t)addr, n)) return 0;
    pthread_mutex_lock(&g_tmu);
    int ok = gw_overlay(addr, n, out, done, NULL, NULL);
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
// A pass can dispatch many times with one handle table, or rewrite the table
// between dispatches at the same address. Check only writes since its last scan.
int vka_tex_handle_words(uint64_t addr, uint32_t *words, size_t n) {
    typedef struct { uint64_t addr, bytes, fence, next, retry; } table;
    static table seen[16]; static int slot;
    uint64_t bytes = n * sizeof *words, fence = vka_rp_fence();
    if (!n || n > 65536 / sizeof *words || addr + bytes < addr) return 0;
    pthread_mutex_lock(&g_tmu);
    uint64_t done = vka_done();   // same cutoff for the CPU snapshot, copies and pending writes
    table *entry = NULL;
    for (int k = 0; k < 16; k++)
        if (seen[k].addr == addr && seen[k].bytes == bytes && seen[k].fence == fence) { entry = &seen[k]; break; }
    if (entry && done < entry->retry) {
        int changed = 0;
        for (int i = g_ngw - 1; i >= 0 && g_gw[i].seq >= entry->next; i--)
            if (g_gw[i].lo < addr + bytes && g_gw[i].hi > addr) { changed = 1; break; }
        if (!changed) { entry->next = g_gwseq; pthread_mutex_unlock(&g_tmu); return 0; }
    }
    if (!entry) { entry = &seen[slot]; slot = (slot + 1) & 15; }
    *entry = (table){addr, bytes, fence, g_gwseq, UINT64_MAX};
    gw_base((uint8_t *)words, addr, bytes, done);
    gw_overlay(addr, bytes, (uint8_t *)words, done, &entry->retry, NULL);
    pthread_mutex_unlock(&g_tmu);
    return 1;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// Pending inline updates outlive the pass that recorded them. Use the same
// completion cutoff for the CPU snapshot, copies and pending stores.
int vka_tex_generated_indices(uint64_t addr, void *out, size_t n) {
    if (!n || addr > UINT64_MAX - n) return 0;
    pthread_mutex_lock(&g_tmu);
    uint64_t done = vka_done();
    int ok = !gml_may_write(addr, n, done) && vka_cpu_read(addr, out, n) &&
             gw_overlay(addr, n, out, done, NULL, gml_may_write);
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
#endif
const char *vka_tex_index_read(uint64_t addr, size_t n, void *out) {
    pthread_mutex_lock(&g_tmu);
    uint64_t done = vka_done();
    const char *why = NULL;
    // Like read_indices in vka_draw.c, this CPU snapshot cannot account for unlogged raw GPU stores.
    if (gml_may_write(addr, n, done)) why = "a pending global memory store can reach the index buffer";
    for (int i = 0; i < g_ngw && !why; i++) {
        const gw_t *w = &g_gw[i];
        if ((!w->fence || w->fence > done) && w->lo < addr + n && addr < w->hi)
            why = "index buffer has an unresolved GPU write";
    }
    int gated = 0;
    if (!why) {
        // The snapshot is taken at record time, like read_indices and ubo_desc. CPU writes between recording and the gate's signal are not seen.
        gated = vka_rp_gate_pending();
        if (plat_mem_read(addr, out, n)) why = "index buffer is not CPU readable";
    }
    pthread_mutex_unlock(&g_tmu);
    if (!why && gated) VRED_ONCE("indexed transform feedback took an index snapshot behind an unsignalled event gate");
    return why;
}
#endif
