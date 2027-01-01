// NVN, one part: memory, texture and sampler pools
#include "hle_nvn_parts.h"


// ---------- Pool census (DM_NVN_POOLS=1) ----------
// What the game's memory pools hold, to tell which of them the GPU needs as its own memory (on Android every pool with storage becomes placed Vulkan memory, committed whole:
// docs/reference/memory.md "Placed pools commit what the game only reserved"). Per pool: its flags and size, the bytes its buffers and its textures cover (a union at 64 KiB),
// buffer-address queries, the bytes of it that physical mappings of virtual pools reach, and at the log the bytes that are not zero (4 KiB pages). Logged at presents 1, 60
// and 300 and every 1800, grouped by flags, then the largest pools. Coverage is what was ever covered (a finalized buffer or texture, an unmapped range keep their bits). Off: nothing is kept
enum { PC_SHIFT = 16 };
// hwm: the high-water mark, the largest end (offset + size) of a buffer or texture placed in the pool; logged when it has grown by 1 MiB or more since the last line or crosses
// 50, 75 or 90 % of the pool (hwm_log: the mark last logged), and a [RED] line for one placed outside the pool
typedef struct { const pool_t *p; const uint8_t *mem; uint64_t size; uint32_t flags, naddr, nbuf, ntex, nmap; uint8_t *bb, *tb, *mb; uint64_t hwm, hwm_log; } pcen;
static pcen *g_pc;
static int g_npc, g_cpc, g_pc_on = -1;
static pthread_mutex_t g_pc_mu = PTHREAD_MUTEX_INITIALIZER;
static int pc_on(void) { if (g_pc_on < 0) g_pc_on = getenv("DM_NVN_POOLS") != NULL; return g_pc_on; }
static pcen *pc_find(const pool_t *p) { for (int i = g_npc - 1; i >= 0; i--) if (g_pc[i].p == p && g_pc[i].mem == p->mem) return &g_pc[i]; return NULL; }   // caller holds g_pc_mu
static void pc_add(const pool_t *p) {
    if (!pc_on() || !p->mem || p->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) return;
    uint64_t nb = ((p->size + (1u << PC_SHIFT) - 1) >> PC_SHIFT) / 8 + 1;
    pthread_mutex_lock(&g_pc_mu);
    if (g_npc == g_cpc && !(g_pc = realloc(g_pc, (size_t)(g_cpc = g_cpc ? 2 * g_cpc : 256) * sizeof *g_pc))) die("pool census allocation failed");
    for (int i = 0; i < g_npc; i++) if (g_pc[i].p == p) { free(g_pc[i].bb); free(g_pc[i].tb); free(g_pc[i].mb); g_pc[i--] = g_pc[--g_npc]; }   // initialized again without a Finalize
    pcen c = {p, p->mem, p->size, (uint32_t)p->flags, 0, 0, 0, 0, calloc(nb, 1), calloc(nb, 1), calloc(nb, 1), 0, 0};
    if (!c.bb || !c.tb || !c.mb) die("pool census allocation failed");
    g_pc[g_npc++] = c;
    pthread_mutex_unlock(&g_pc_mu);
}
static void pc_del(const pool_t *p) {
    if (!pc_on()) return;
    pthread_mutex_lock(&g_pc_mu);
    for (int i = 0; i < g_npc; i++) if (g_pc[i].p == p && g_pc[i].mem == p->mem) { free(g_pc[i].bb); free(g_pc[i].tb); free(g_pc[i].mb); g_pc[i] = g_pc[--g_npc]; break; }
    pthread_mutex_unlock(&g_pc_mu);
}
static void pc_mark(uint8_t *bm, uint64_t size, int64_t off, uint64_t n) {
    if (off < 0 || (uint64_t)off >= size || !n) return;
    uint64_t e = n > size - (uint64_t)off ? size : (uint64_t)off + n;
    for (uint64_t b = (uint64_t)off >> PC_SHIFT; b <= (e - 1) >> PC_SHIFT; b++) bm[b >> 3] |= (uint8_t)(1u << (b & 7));
}
// The share of the pool a mark reaches: 0 below 50 %, 1 from 50 %, 2 from 75 %, 3 from 90 %
static int pc_band(uint64_t m, uint64_t size) { return m * 10 >= size * 9 ? 3 : m * 4 >= size * 3 ? 2 : m * 2 >= size ? 1 : 0; }
void pc_use(const pool_t *p, int kind, int64_t off, uint64_t n) {   // kind: 'b' buffer, 't' texture, 'a' address query, 'm' mapped into a virtual pool
    if (!pc_on() || !p) return;
    pthread_mutex_lock(&g_pc_mu);
    pcen *c = pc_find(p);
    if (c && (kind == 'b' || kind == 't')) {
        static int nout;
        if ((off < 0 || (uint64_t)off > c->size || n > c->size - (uint64_t)off) && nout < 16) {
            nout++; LOG("[RED] [nvn] pool %p+%#llx: a %s at %s%#llx+%#llx lies outside the pool", (const void *)c->mem, (unsigned long long)c->size, kind == 't' ? "texture" : "buffer",
                        off < 0 ? "-" : "", (unsigned long long)(off < 0 ? -(uint64_t)off : (uint64_t)off), (unsigned long long)n);
        }
        if (off >= 0 && (uint64_t)off + n > c->hwm) {
            c->hwm = (uint64_t)off + n;
            int band = pc_band(c->hwm, c->size), crossed = band > pc_band(c->hwm_log, c->size);
            if (crossed || c->hwm - c->hwm_log >= 1048576) {
                c->hwm_log = c->hwm;
                LOG("[nvn] pool %p+%#llx high-water %#llx (%.1f MiB free%s) by a %s at %#llx+%#llx", (const void *)c->mem, (unsigned long long)c->size, (unsigned long long)c->hwm,
                    c->hwm < c->size ? (c->size - c->hwm) / 1048576.0 : 0.0, !crossed ? "" : band == 3 ? ", past 90 %" : band == 2 ? ", past 75 %" : ", past 50 %",
                    kind == 't' ? "texture" : "buffer", (unsigned long long)off, (unsigned long long)n);
            }
        }
    }
    if (c) switch (kind) {
        case 'b': c->nbuf++; pc_mark(c->bb, c->size, off, n); break;
        case 't': c->ntex++; pc_mark(c->tb, c->size, off, n); break;
        case 'm': c->nmap++; pc_mark(c->mb, c->size, off, n); break;
        default: c->naddr++;
    }
    pthread_mutex_unlock(&g_pc_mu);
}
static uint64_t pc_cover(const pcen *c, const uint8_t *bm, int none) {   // bytes of the 64 KiB blocks marked in bm, or (none) marked in no map
    uint64_t n = 0, nb = (c->size + (1u << PC_SHIFT) - 1) >> PC_SHIFT;
    for (uint64_t b = 0; b < nb; b++) {
        int m = none ? !((c->bb[b >> 3] | c->tb[b >> 3] | c->mb[b >> 3]) >> (b & 7) & 1) : bm[b >> 3] >> (b & 7) & 1;
        if (m) { uint64_t lo = b << PC_SHIFT, hi = lo + (1u << PC_SHIFT); n += (hi > c->size ? c->size : hi) - lo; }
    }
    return n;
}
static uint64_t pc_nonzero(const pcen *c) {   // bytes in 4 KiB pages that are not all zero (reads the whole pool)
    uint64_t n = 0;
    for (uint64_t o = 0; o < c->size; o += 4096) {
        uint64_t k = c->size - o < 4096 ? c->size - o : 4096, v = 0;
        if (dm_guest_unmapped((uintptr_t)(c->mem + o), k)) continue;   // (not mapped by the guest: inaccessible)
        const uint64_t *q = (const uint64_t *)(const void *)(c->mem + o);
        for (uint64_t i = 0; i < k / 8 && !v; i++) v = q[i];
        if (v) n += k;
    }
    return n;
}
static const pcen *g_pc_sort;
static int pc_cmp(const void *a, const void *b) { uint64_t x = g_pc_sort[*(const int *)a].size, y = g_pc_sort[*(const int *)b].size; return x < y ? 1 : x > y ? -1 : 0; }
void pc_log(uint64_t present) {
    if (!pc_on()) return;
    enum { NG = 32, NTOP = 24 };
    struct { uint32_t flags; int n; uint64_t size, buf, tex, map, none, nz, naddr; } g[NG]; int ng = 0;
    pthread_mutex_lock(&g_pc_mu);
    uint64_t all = 0, allnz = 0;
    uint64_t *nz = calloc((size_t)g_npc + 1, sizeof *nz); int *ix = calloc((size_t)g_npc + 1, sizeof *ix);
    if (!nz || !ix) die("pool census allocation failed");
    for (int i = 0; i < g_npc; i++) {
        const pcen *c = &g_pc[i]; int k = 0; ix[i] = i;
        while (k < ng && g[k].flags != c->flags) k++;
        if (k == ng) { if (ng == NG) k = NG - 1; else { memset(&g[ng], 0, sizeof g[ng]); g[ng].flags = c->flags; ng++; } }
        nz[i] = pc_nonzero(c);
        g[k].n++; g[k].size += c->size; g[k].buf += pc_cover(c, c->bb, 0); g[k].tex += pc_cover(c, c->tb, 0); g[k].map += pc_cover(c, c->mb, 0);
        g[k].none += pc_cover(c, NULL, 1); g[k].nz += nz[i]; g[k].naddr += c->naddr; all += c->size; allnz += nz[i];
    }
    g_pc_sort = g_pc; qsort(ix, (size_t)g_npc, sizeof *ix, pc_cmp);
    LOG("[nvn] pools at present %llu: %d pools, %.0f MiB, %.0f MiB not zero (by flags: count, MiB, covered by buffers, by textures, mapped into virtual pools, by none, not zero, address queries)",
        (unsigned long long)present, g_npc, all / 1048576.0, allnz / 1048576.0);
    for (int k = 0; k < ng; k++)
        LOG("[nvn]   flags %#05x: %d, %.0f MiB, buffers %.0f, textures %.0f, mapped %.0f, none %.0f, not zero %.0f, address queries %llu", g[k].flags, g[k].n, g[k].size / 1048576.0,
            g[k].buf / 1048576.0, g[k].tex / 1048576.0, g[k].map / 1048576.0, g[k].none / 1048576.0, g[k].nz / 1048576.0, (unsigned long long)g[k].naddr);
    for (int t = 0; t < g_npc && t < NTOP; t++) {
        const pcen *c = &g_pc[ix[t]];
        LOG("[nvn]   pool %p+%#llx flags %#05x: %u buffers %.1f MiB, %u textures %.1f MiB, %u mappings %.1f MiB, none %.1f MiB, not zero %.1f MiB, %u address queries, high-water %#llx",
            (const void *)c->mem, (unsigned long long)c->size, c->flags, c->nbuf, pc_cover(c, c->bb, 0) / 1048576.0, c->ntex, pc_cover(c, c->tb, 0) / 1048576.0, c->nmap,
            pc_cover(c, c->mb, 0) / 1048576.0, pc_cover(c, NULL, 1) / 1048576.0, nz[ix[t]] / 1048576.0, c->naddr, (unsigned long long)c->hwm);
    }
    free(nz); free(ix);
    pthread_mutex_unlock(&g_pc_mu);
}

// ---------- Memory pools ----------
NVN(nvnMemoryPoolBuilderSetDefaults, void, NVNmemoryPoolBuilder *b) {
    // SetDefaults keeps SetDevice's device; NVN's default flags are CPU_NO_ACCESS | GPU_CACHED
    pool_builder_t *o = (pool_builder_t *)b; o->mem = NULL; o->size = 0;
    o->flags = NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
}
NVN(nvnMemoryPoolBuilderSetDevice, void, NVNmemoryPoolBuilder *b, NVNdevice *d) { ((pool_builder_t *)b)->dev = d; }
NVN(nvnMemoryPoolBuilderSetStorage, void, NVNmemoryPoolBuilder *b, void *m, size_t n) { ((pool_builder_t *)b)->mem = m; ((pool_builder_t *)b)->size = n; }
NVN(nvnMemoryPoolBuilderSetFlags, void, NVNmemoryPoolBuilder *b, int f) { ((pool_builder_t *)b)->flags = f; }
NVN(nvnMemoryPoolBuilderGetDevice, NVNdevice *, const NVNmemoryPoolBuilder *b) { return ((const pool_builder_t *)b)->dev; }
NVN(nvnMemoryPoolBuilderGetMemory, void *, const NVNmemoryPoolBuilder *b) { return ((const pool_builder_t *)b)->mem; }
NVN(nvnMemoryPoolBuilderGetSize, size_t, const NVNmemoryPoolBuilder *b) { return (size_t)((const pool_builder_t *)b)->size; }
NVN(nvnMemoryPoolBuilderGetFlags, NVNmemoryPoolFlags, const NVNmemoryPoolBuilder *b) { return (NVNmemoryPoolFlags)((const pool_builder_t *)b)->flags; }
static const char *const g_shk_name[SHK_N] = {"the pool's address", "a buffer object", "a texture", "a virtual pool mapping", "a vertex buffer", "an index buffer", "a uniform buffer",
                                              "a storage buffer", "indirect arguments", "a copy", "a uniform update", "a buffer clear", "a report", "transform feedback", "conditional render"};
static uint64_t g_shk_n[SHK_N], g_shk_b[SHK_N];   // (under g_shp_mu)
// Whether [a, a+n) lies in one live shader-code pool (the host reads program code there on the CPU: keys_hash, vka_shader.c shdump)
int nvn_shader_code_readable(uint64_t a, uint64_t n) {
    uint64_t lo, hi;
    return n && atomic_load_explicit(&g_shp_n, memory_order_relaxed) && shp_find(a, n, &lo, &hi) && a >= lo && a + n <= hi && !dm_guest_unmapped((uintptr_t)a, n);
}
static const uint32_t SHP_COMMANDS = ~(1u << SHK_ADDR | 1u << SHK_BUFOBJ | 1u << SHK_TEX);
// First command in a pool. Caller holds g_shp_mu through the sweep so no pool is finalized or its address taken meanwhile. Set the flag last.
static void shp_mixed(int live) {
    int named = 0;
    for (int i = 0; i < live; i++) if (g_shp[i].kinds & SHP_COMMANDS) named++;
    if (named < SHP_MIN_NAMED || named <= live / SHP_HALF_DEN) return;
    int n = 0; uint64_t all = 0;
    for (int i = 0; i < live; i++)
        if (g_shp[i].kinds & (1u << SHK_ADDR | 1u << SHK_BUFOBJ)) {
            mtl_pool_need((const void *)(uintptr_t)atomic_load_explicit(&g_shp_lo[i], memory_order_relaxed), g_shp[i].size, "the address of a shader-code pool in a game that keeps data there");
            n++; all += g_shp[i].size; }
    LOG("[nvn] shader-code pools: commands name data in %d of %d, so this game's are placed for their address from now on (%d until now, %.0f MiB)", named, live, n, all / 1048576.0);
    atomic_store(&g_shp_data, 1);
}
// A use of kind k at [a, a+n) (n 0: size not known here, to the pool's end): counted, logged the first time for its pool and kind. Returns 0: not in a shader-code pool of
// the table (placed as before), 1: a program-address use (the pool's address, a buffer object: not placed for it under DM_VK_PLACE_SHADER_POOLS=0), 2: a data use (the
// range from *plo, *pn bytes, placed for it under DM_VK_PLACE_SHADER_POOLS=0; as before under 1)
int shp_use(int k, uint64_t a, uint64_t n, uint64_t *plo, uint64_t *pn) {
    if (!a || !atomic_load_explicit(&g_shp_n, memory_order_relaxed)) return 0;
    uint64_t lo, hi; if (!shp_find(a, n, &lo, &hi)) return 0;
    if (a < lo) { n = n ? n - (lo - a) : 0; a = lo; }   // (a range from before the pool: its part in the pool)
    uint64_t len = n && a + n <= hi ? n : hi - a;
    int data = k != SHK_ADDR && k != SHK_BUFOBJ, first = 0; shp_info inf = {0};
    pthread_mutex_lock(&g_shp_mu);
    int c = atomic_load_explicit(&g_shp_n, memory_order_relaxed), i = shp_lower(lo, c);
    if (i < c && atomic_load_explicit(&g_shp_lo[i], memory_order_relaxed) == lo) {
        shp_info *s = &g_shp[i]; uint32_t kinds = s->kinds;
        s->nuse++; s->buse += len; first = !(kinds >> k & 1); s->kinds |= 1u << k; if (data && !g_shp_place) s->data = 1; inf = *s;
        if (!g_shp_place && !(kinds & SHP_COMMANDS) && (s->kinds & SHP_COMMANDS) && !atomic_load(&g_shp_data)) shp_mixed(c); }
    g_shk_n[k]++; g_shk_b[k] += len;
    pthread_mutex_unlock(&g_shp_mu);
    if (first && g_shp_log) LOG("[nvn] shader-code pool %#llx+%.1f MiB (flags %#x, Initialize %llu): first %s at %#llx+%#llx: %s", (unsigned long long)lo, inf.size / 1048576.0, inf.flags,
                                (unsigned long long)inf.gen, g_shk_name[k], (unsigned long long)a, (unsigned long long)len,
                                g_shp_place ? (k == SHK_ADDR || k == SHK_BUFOBJ ? "placed (as before: the GPU is given the range)" : "a data use (placed as before)")
                                            : data ? "a data use: that range placed (DM_VK_PLACE_SHADER_POOLS=0)" : "not placed for it (program addresses; DM_VK_PLACE_SHADER_POOLS=0)");
    if (plo) { *plo = a; *pn = len; }
    return data ? 2 : 1;
}
// A command recorded with an address (the record functions below): with the table on, a data use in a shader-code pool; placed there under DM_VK_PLACE_SHADER_POOLS=0
void shp_bind_slow(int k, uint64_t a, uint64_t n) {
    uint64_t pa, pn;
    if (shp_use(k, a, n, &pa, &pn) != 2 || g_shp_place) return;
    mtl_pool_need((const void *)(uintptr_t)pa, pn, "a command naming an address in a shader-code pool");
}
extern void vka_pool_need_soon(const void *addr, uint64_t len, const char *why);
void shp_report(uint64_t presents) {
    if (!(presents == 60 || presents == 300 || (presents && presents % 1800 == 0))) return;
    { char fb[420]; if (dm_gfx_fileback_line(fb, sizeof fb)) LOGQ(mem, "[nvn] file-backed pools at present %llu: %s", (unsigned long long)presents, fb); }   // (DM_MEM_FILEBACK; the per-pool lines stop at 8, then every 64th)
    if (!g_shp_log) return;
    char b[1400]; size_t o = 0; double M = 1048576.0;
    pthread_mutex_lock(&g_shp_mu);
    int n = atomic_load_explicit(&g_shp_n, memory_order_relaxed), naddr = 0, nobj = 0, ngpu = 0; uint64_t all = 0, gpu = 0;
    for (int i = 0; i < n; i++) { const shp_info *s = &g_shp[i]; uint32_t dk = s->kinds & ~(1u << SHK_ADDR | 1u << SHK_BUFOBJ);
        all += s->size; naddr += !!(s->kinds >> SHK_ADDR & 1); nobj += !!(s->kinds >> SHK_BUFOBJ & 1);
        if (dk) { ngpu++; gpu += s->size; } }
    for (int k = 0; k < SHK_N && o < sizeof b; k++) if (g_shk_n[k]) o += (size_t)snprintf(b + o, sizeof b - o, "%s%s %llu (%.1f MiB)", o ? ", " : "", g_shk_name[k], (unsigned long long)g_shk_n[k], g_shk_b[k] / M);
    int over = g_shp_over;
    pthread_mutex_unlock(&g_shp_mu);
    LOG("[nvn] shader-code pools at present %llu: %d live, %.0f MiB%s; address taken in %d, buffer objects in %d; pools with a GPU data use: %d (%.0f MiB)%s; uses (all pools, since the start): %s",
        (unsigned long long)presents, n, all / M, over ? " (more not in the table: placed as before)" : "", naddr, nobj, ngpu, gpu / M,
        g_shp_place ? "" : ": their ranges placed (DM_VK_PLACE_SHADER_POOLS=0; the rest stays guest memory)", o ? b : "none");
}
// ---------- Pools only textures use ----------
// An engine asks a large pool for its address when it makes it, whatever goes in. Placed for that, the whole pool is GPU memory Android cannot take back, though the host reads textures
// with the CPU: 202 MiB from the first frames on for 86 MiB of textures in Ocarina of Time. With RAM saver Strong on 8 GB (vka_pool_late) the ask only notes it here, and the pool is placed
// whole when a buffer is made in it or a command names it. An address that reaches the GPU in no other way than the game's own data is not seen
enum { NLATE = 16 };
static struct { _Atomic uint64_t lo, hi; int asked; } g_late[NLATE];   // (lo 0: free. Written under g_late_mu)
static pthread_mutex_t g_late_mu = PTHREAD_MUTEX_INITIALIZER;
_Atomic int g_late_n;
__attribute__((weak)) int vka_pool_late(uint64_t size);
static void late_drop(int i) { atomic_store(&g_late[i].lo, 0); atomic_fetch_sub(&g_late_n, 1); }
static void late_add(const uint8_t *mem, uint64_t size) {
    if (!vka_pool_late || !vka_pool_late(size)) return;
    pthread_mutex_lock(&g_late_mu);
    for (int i = 0; i < NLATE; i++) if (!atomic_load(&g_late[i].lo)) {   // (none free: placed for its address, as without this)
        g_late[i].asked = 0; atomic_store(&g_late[i].hi, (uintptr_t)mem + size); atomic_store(&g_late[i].lo, (uintptr_t)mem); atomic_fetch_add(&g_late_n, 1);
        break;
    }
    pthread_mutex_unlock(&g_late_mu);
}
static int late_ask(const uint8_t *mem) {   // the pool's address is asked for: 1 = not placed for it
    int late = 0;
    if (!atomic_load(&g_late_n)) return 0;
    pthread_mutex_lock(&g_late_mu);
    for (int i = 0; i < NLATE; i++) if (atomic_load(&g_late[i].lo) == (uintptr_t)mem) late = g_late[i].asked = 1;
    pthread_mutex_unlock(&g_late_mu);
    return late;
}
static void late_del(const uint8_t *mem) {
    pthread_mutex_lock(&g_late_mu);
    for (int i = 0; i < NLATE; i++) if (atomic_load(&g_late[i].lo) == (uintptr_t)mem) late_drop(i);
    pthread_mutex_unlock(&g_late_mu);
}
void late_use(uint64_t a, uint64_t n) {   // a buffer made over [a, a+n), or a command that names it
    for (int i = 0; i < NLATE; i++) {
        uint64_t lo = atomic_load_explicit(&g_late[i].lo, memory_order_acquire);
        if (!lo || a + (n ? n : 1) <= lo || a >= atomic_load_explicit(&g_late[i].hi, memory_order_relaxed)) continue;
        pthread_mutex_lock(&g_late_mu);   // (held while it is placed: another thread's use of the pool waits for it)
        if (atomic_load(&g_late[i].lo) == lo) {
            if (g_late[i].asked) mtl_pool_need((const void *)(uintptr_t)lo, atomic_load(&g_late[i].hi) - lo, "the pool's address, now that a buffer or a command uses the pool");
            late_drop(i);
        }
        pthread_mutex_unlock(&g_late_mu);
    }
}
NVN(nvnMemoryPoolInitialize, NVNboolean, NVNmemoryPool *p, const NVNmemoryPoolBuilder *b) {
    const pool_builder_t *s = (const pool_builder_t *)b; pool_t *o = (pool_t *)p;
    pthread_mutex_lock(&nvn_pl_mu);   // (a pool initialized again without a Finalize: readers see its new fields only with its new serial)
    o->magic = MAGIC('P', 'O', 'O', 'L'); o->flags = s->flags; o->mem = s->mem; o->size = s->size; o->vp = NULL; o->vmode = 0;
    nvn_pl_put(o, ++nvn_plgen); uint64_t gen = nvn_plgen; pthread_mutex_unlock(&nvn_pl_mu);
    if (o->mem && !(o->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) && (o->flags & NVN_MEMORY_POOL_FLAGS_SHADER_CODE) && shp_on()) shp_add(o, gen);   // (Shader-code pools)
    if (!o->mem && (o->flags & 0x200)) { uint8_t *vr = vpool_reserve(o); if (vr) o->mem = vr; }   // a virtual pool's own address range until its first mapping decides (see MapVirtual)
    else if (o->mem) {
        mtl_pool_add(o->mem, o->size);
        // File-backed pools (vka_mem.c, DM_MEM_FILEBACK; shader code by default on Android): kind 1 shader code, 2 a pool that may hold texture storage (not physical, virtual or compressible)
        int fbk = (o->flags & NVN_MEMORY_POOL_FLAGS_SHADER_CODE) ? !atomic_load(&g_shp_data) : !(o->flags & (NVN_MEMORY_POOL_FLAGS_PHYSICAL | NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_COMPRESSIBLE)) ? 2 : 0;
        if (fbk) dm_gfx_pool_fileback(o->mem, o->size, fbk);
        if (fbk == 2) late_add(o->mem, o->size);
        nvn_dirty_add_range(o->mem, o->size); pc_add(o);
    }
    if (!o->mem && !(o->flags & 0x200)) LOG("[RED] MemoryPoolInitialize: non-virtual pool has no storage flags=%#x size=%#llx", o->flags, o->size);
    if (getenv("DM_NVN_VLOG")) { LOG("[nvn] MemoryPool %p mem=%p size=%#llx flags=%#x", (void *)p, (void *)o->mem, (unsigned long long)o->size, o->flags); void dm_backtrace(uint64_t fp); dm_backtrace((uint64_t)__builtin_frame_address(0)); }
    OLOG("MemoryPool %p mem=%p size=%#llx flags=%#x", (void *)p, (void *)o->mem, o->size, o->flags);
    return 1;
}
void vka_tex_uploads_done(void);
NVN(nvnMemoryPoolFinalize, void, NVNmemoryPool *p) {
    if (getenv("DM_NVN_VLOG")) LOG("[nvn] MemoryPool %p finalized: mem=%p size=%#llx", (void *)p, (void *)((const pool_t *)p)->mem, (unsigned long long)((const pool_t *)p)->size);
    pthread_rwlock_wrlock(&nvn_pl_use); vka_tex_uploads_done(); nvn_pl_del((const pool_t *)p); pthread_rwlock_unlock(&nvn_pl_use); pc_del((const pool_t *)p); shp_del((const pool_t *)p); if (((pool_t *)p)->flags & 0x200 && ((pool_t *)p)->vp) vpool_release((pool_t *)p);
    if (((pool_t *)p)->mem && !(((pool_t *)p)->flags & 0x200)) {   // A virtual pool's storage is borrowed from a physical pool; do not unregister it
 late_del(((pool_t *)p)->mem); nvn_dirty_remove_range(((pool_t *)p)->mem); mtl_pool_del(((pool_t *)p)->mem); nvn_fl_drop(((pool_t *)p)->mem, ((pool_t *)p)->size);
 // the recordings in it are over: the segments they overflowed into are free (a game that makes its command pools anew for each level kept them all, up to the cap)
 hostseg_release((uintptr_t)((pool_t *)p)->mem, (uintptr_t)((pool_t *)p)->mem + ((pool_t *)p)->size); } mtl_alias_drop_pool(p); ((pool_t *)p)->magic = 0; }
NVN(nvnMemoryPoolFlushMappedRange, void, const NVNmemoryPool *p, ptrdiff_t off, size_t n) {   // see ft_add and nvn_flushed
    const pool_t *o = (const pool_t *)p;
    if (!o->mem) return;
    if (!(o->flags & 0x200)) nvn_fl_add(o->mem + off, n);
    ft_flush(o->mem + off, n);
    if (!DM_GAME_TEX_FLUSH_UPLOAD && !(o->flags & 0x200)) vka_tex_flushed(o->mem + off, n);   // (the key's rule for every game)
}
NVN(nvnMemoryPoolGetBufferAddress, NVNbufferAddress, const NVNmemoryPool *p) {
    const pool_t *o = (const pool_t *)p; pc_use(o, 'a', 0, 0);
    // A client can record the address before it supplies any backing pages.
    if (o->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) vpool_texture_ref(o);
    if (o->mem && late_ask(o->mem)) ONCE_LOGQ(mem, "memory pool %p+%#llx: not placed for its address until a buffer or a command uses it (DM_VK_PLACE_LATE)", (const void *)o->mem, (unsigned long long)o->size);
    else if (o->mem && !shp_skip(SHK_ADDR, (uint64_t)(uintptr_t)o->mem, o->size)) pool_need_soon(o, o->mem, o->size, "the pool's address");   // (a shader-code pool under DM_VK_PLACE_SHADER_POOLS=0: not)
    return (NVNbufferAddress)o->mem;
}

typedef struct { uint64_t stride; uint32_t component, layout; } nvn_coop_matrix;
_Static_assert(sizeof(nvn_coop_matrix) == 16, "matrix descriptor");
static nvn_coop_matrix coop_storage(nvn_coop_matrix m, uint32_t cols) {
    // Layouts 2 and 3 use the device's tiled format. Type 1 stays row-major,
    // with 16-byte pitch alignment. Types 8 and 9 share type 0's tile size.
    if (m.layout == 2 || m.layout == 3) {
        if (m.component == 1) {
            m.layout = 0;
            m.stride = (4ull * cols + 15) & ~15ull;
        } else if (m.component == 8 || m.component == 9) m.component = 0;
    }
    return m;
}
static unsigned coop_shift(unsigned component) {
    static const uint8_t shift[] = {1, 2, 0, 2, 0, 2};
    return component < sizeof shift ? shift[component] : 0;
}
static int coop_paired(nvn_coop_matrix m) {
    return m.layout == 2 && (m.component == 2 || m.component == 4 || m.component > 5);
}
NVN_NOPROTO(nvnDeviceGetCooperativeVectorMatrixSize, size_t, const NVNdevice *dev, const void *desc, uint32_t rows, uint32_t cols) {
    (void)dev;
    if (!desc || !rows || !cols) return 0;
    nvn_coop_matrix m;
    memcpy(&m, desc, sizeof m);
    m = coop_storage(m, cols);
    unsigned s = coop_shift(m.component);
    if (m.layout < 2) {
        size_t width = (size_t)(m.layout ? rows : cols) << s;
        unsigned preceding = (m.layout ? cols : rows) - 1;
        if (preceding && m.stride > (SIZE_MAX - width) / preceding) return 0;
        return preceding * m.stride + width;
    }
    if (m.layout > 3) return 0;
    // Tiles are eight rows by sixteen bytes. A final group of three reserves
    // four slots. Layout 3 adds 512 bytes between successive groups.
    uint64_t tiles = (uint64_t)(1 + ((rows - 1) >> 3)) * (1 + ((cols - 1) >> (4 - s)));
    if ((tiles & 3) == 3) tiles++;
    if (tiles > SIZE_MAX / 128) return 0;
    size_t bytes = tiles * 128;
    size_t extra = m.layout == 3 ? ((tiles - 1) / 4) * 512 : coop_paired(m) ? bytes : 0;
    return bytes > SIZE_MAX - extra ? 0 : bytes + extra;
}

// The CPU conversion describes two matrices separately. Types 8 and 9 in
// optimized layouts are quantized to FP8 precision but stored as binary16.
typedef struct {
    nvn_coop_matrix m;
    uint32_t shift, across, tiles;
    size_t bytes;
    int quantize;
} coop_view;
static int coop_view_init(coop_view *v, const void *desc, uint32_t rows, uint32_t cols) {
    nvn_coop_matrix raw;
    memcpy(&raw, desc, sizeof raw);
    if (raw.layout > 3 || raw.component > 9) return 0;
    v->m = coop_storage(raw, cols);
    v->quantize = (raw.component == 8 || raw.component == 9) && raw.component != v->m.component;
    v->shift = coop_shift(v->m.component);
    if (v->m.layout < 2) {
        size_t width = (uint64_t)(v->m.layout ? rows : cols) << v->shift;
        unsigned lines = v->m.layout ? cols : rows;
        if (width > UINT32_MAX) return 0;
        if (lines > 1 && (v->m.stride < width || v->m.stride > (UINT32_MAX - width) / (lines - 1) ||
                          (v->m.stride & ((1u << v->shift) - 1)))) return 0;
        v->bytes = (lines - 1) * v->m.stride + width;
    } else {
        v->across = 1 + ((cols - 1) >> (4 - v->shift));
        uint64_t tiles = (uint64_t)v->across * (1 + ((rows - 1) >> 3));
        if (tiles > UINT32_MAX / 256) return 0;
        v->tiles = (uint32_t)tiles;
        v->bytes = h_nvnDeviceGetCooperativeVectorMatrixSize(NULL, desc, rows, cols);
        if (!v->bytes || v->bytes > UINT32_MAX) return 0;
    }
    return 1;
}
// Each group interleaves up to four tiles at word granularity. Layout 3
// spaces groups 1024 bytes apart. The paired output rotates column bits 1..3.
static unsigned coop_columns(unsigned c) { return (c & ~14u) | ((c >> 1) & 6) | ((c & 2) << 2); }
static size_t coop_offset(const coop_view *v, unsigned r, unsigned c) {
    if (!v->m.layout) return r * v->m.stride + ((size_t)c << v->shift);
    if (v->m.layout == 1) return c * v->m.stride + ((size_t)r << v->shift);
    unsigned x = c << v->shift;
    unsigned tile = (r >> 3) * v->across + (x >> 4), first = tile & ~3u;
    unsigned n = v->tiles - first;
    if (n >= 3) n = 4;
    unsigned word = (r & 7) * 4 + ((x >> 2) & 3);
    return (size_t)first * (v->m.layout == 3 ? 256 : 128) + (word * n + (tile & 3)) * 4 + (x & 3);
}
// Represent intermediate floating-point values as binary32 bits. Preserve
// the sign when encoding zero, but widen half and FP8 zero to +0.
// E4M3 reserves just one magnitude for NaN and has no infinity.
static uint32_t coop_decode(uint32_t bits, unsigned type) {
    if (type == 1) return bits;
    if (type != 0 && type != 8 && type != 9) return 0;
    unsigned m = type == 0 ? 10 : type == 8 ? 3 : 2;
    unsigned max = type == 8 ? 15 : 31;
    unsigned sign = (bits >> (type ? 7 : 15)) << 31;
    int exp = (bits >> m) & max;
    unsigned frac = bits & ((1u << m) - 1);
    if ((type == 8 && (bits & 127) == 127) || (type != 8 && exp == 31))
        return sign | (frac ? 0x7fffffffu : 0x7f800000u);
    if (!exp) {
        if (!frac) return 0;
        exp = 1;
        while (!(frac & (1u << m))) { frac <<= 1; exp--; }
        frac -= 1u << m;
    }
    return sign | ((unsigned)(exp + (type == 8 ? 120 : 112)) << 23) | (frac << (23 - m));
}
static uint32_t coop_encode(uint32_t bits, unsigned type) {
    if (type == 1) return bits;
    unsigned m = type == 0 ? 10 : type == 8 ? 3 : 2;
    uint32_t sign = (bits >> 31) << (type ? 7 : 15);
    unsigned frac = bits & 0x7fffffu;
    int exp = (bits >> 23) & 255;
    if (exp == 255 && (frac || type == 8)) return type ? 127 : 32767;
    exp -= type == 8 ? 120 : 112;
    if (exp < -(int)m) return sign;
    if (exp > (type == 8 ? 15 : 30)) return type == 8 ? 127 : sign | (31u << m);
    unsigned drop = 23 - m + (exp < 1 ? 1 - exp : 0);
    unsigned mantissa = frac | (1u << 23), rounded = mantissa >> drop;
    unsigned rem = mantissa & ((1u << drop) - 1), half = 1u << (drop - 1);
    if (rem > half || (rem == half && (rounded & 1))) rounded++;
    unsigned result = rounded + (exp > 0 ? ((unsigned)exp - 1) << m : 0);
    return type == 8 && result > 127 ? 127 : sign | result;
}
NVN_NOPROTO(nvnDeviceConvertCooperativeVectorMatrix, NVNboolean, const NVNdevice *dev,
            const void *src, uintptr_t unused2, const void *src_desc, void *dst, uintptr_t unused5,
            const void *dst_desc, uint32_t rows, uint32_t cols) {
    (void)dev; (void)unused2; (void)unused5;
    if (!rows || !cols) return 1;
    coop_view a, b;
    if (!src || !dst || !src_desc || !dst_desc || !coop_view_init(&a, src_desc, rows, cols) ||
        !coop_view_init(&b, dst_desc, rows, cols)) return 0;
    // Padding writes and tile permutations can overwrite input before it is read.
    uintptr_t x0 = (uintptr_t)src, y0 = (uintptr_t)dst;
    if (x0 < y0 ? y0 - x0 < a.bytes : x0 - y0 < b.bytes) return 0;
    size_t in = 1u << a.shift, out = 1u << b.shift;
    unsigned from = a.m.component, to = b.m.component;
    unsigned planes = coop_paired(b.m) ? 2 : 1;
    if (planes == 2) b.bytes /= 2;
    nvn_coop_matrix target;
    memcpy(&target, dst_desc, sizeof target);
    int copy = from == to && !a.quantize && !b.quantize;
    int numeric = to <= 1 || to == 8 || to == 9;
    if (b.m.layout < 2) {
        size_t width = (b.m.layout ? rows : cols) * out;
        unsigned lines = b.m.layout ? cols : rows;
        // Common linear case. Do not touch bytes beyond the final element.
        int linear = copy && a.m.layout == b.m.layout;
        for (unsigned i = 0; i < lines; i++) {
            uint8_t *line = (uint8_t *)dst + i * b.m.stride;
            if (linear) memmove(line, (const uint8_t *)src + i * a.m.stride, width);
            if (i + 1 < lines && b.m.stride > width) memset(line + width, 0, b.m.stride - width);
        }
        if (linear || (!copy && !numeric)) return 1;
    }
    for (unsigned p = 0; p < planes; p++) {
        uint8_t *base = (uint8_t *)dst + p * b.bytes;
        unsigned height = rows, width = cols;
        if (b.m.layout >= 2) {
            height = (rows + 7u) & ~7u;
            width = b.across << (4 - b.shift);
            // Every group in layout 3 starts on a 1024-byte boundary.
            if (b.m.layout == 3)
                for (size_t i = 512; i < b.bytes; i += 1024) memset(base + i, 0, 512);
            if ((b.tiles & 3) == 3)
                for (size_t i = b.bytes - 512 + 12; i < b.bytes; i += 16) memset(base + i, 0, 4);
        }
        for (unsigned r = 0; r < height; r++) for (unsigned c = 0; c < width; c++) {
            size_t offset = coop_offset(&b, r, c);
            unsigned x = p ? coop_columns(c) : c;
            if (r >= rows || x >= cols) {
                memset(base + offset, 0, out);
                continue;
            }
            // Unmatched integer destinations retain their valid lanes.
            const uint8_t *input = (const uint8_t *)src + coop_offset(&a, r, x);
            if (copy) memcpy(base + offset, input, out);
            else if (numeric) {
                uint32_t raw = 0;
                memcpy(&raw, input, in);
                raw = coop_decode(raw, from);
                if (b.quantize) raw = coop_decode(coop_encode(raw, target.component), target.component);
                raw = coop_encode(raw, to);
                memcpy(base + offset, &raw, out);
            }
        }
    }
    return 1;
}

// The device command buffer stores a borrowed pool and byte ranges. Its
// handle is a GPU address, distinct from a host recording returned by EndRecording.
typedef struct {
    NVNdevice *dev;
    const pool_t *pool;
    ptrdiff_t offset;
    size_t size, command, compute;
} device_cmd_t;
_Static_assert(sizeof(device_cmd_t) == 48, "device command buffer fields");
NVN_NOPROTO(nvnDeviceCommandBufferSetDefaults, void, device_cmd_t *b) {
    b->pool = NULL; b->offset = 0; b->size = b->command = b->compute = 0;
}
NVN_NOPROTO(nvnDeviceCommandBufferSetDevice, void, device_cmd_t *b, NVNdevice *dev) { b->dev = dev; }
NVN_NOPROTO(nvnDeviceCommandBufferSetStorage, void, device_cmd_t *b, const NVNmemoryPool *p, ptrdiff_t off, size_t size) {
    b->pool = (const pool_t *)p; b->offset = off; b->size = size;
}
NVN_NOPROTO(nvnDeviceCommandBufferSetCommandMemorySize, void, device_cmd_t *b, size_t size) { b->command = size; }
NVN_NOPROTO(nvnDeviceCommandBufferSetComputeMemorySize, void, device_cmd_t *b, size_t size) { b->compute = size; }
NVN_NOPROTO(nvnDeviceCommandBufferGetHandle, uint64_t, const device_cmd_t *b) {
    // As with a texture descriptor, a published address must survive
    // the first full mapping even when no commands have been recorded.
    if (b->pool && (b->pool->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) vpool_texture_ref(b->pool);
    return b->pool ? (uint64_t)(uintptr_t)b->pool->mem + b->offset : 0;
}
// Only tag 2 carries a 24-bit word count. Aligned host recordings have no such payload.
NVN_NOPROTO(nvnDeviceGetCommandHandleMemorySize, size_t, const NVNdevice *dev, NVNcommandHandle h) {
    (void)dev;
    return (h & 3) == 2 ? (h >> 40) * 4 : 0;
}

NVN_NOPROTO(nvnDeviceMessageBufferSetDefaults, void, device_msg_t *b) {
    memset((uint8_t *)b + offsetof(device_msg_t, pool), 0, sizeof *b - offsetof(device_msg_t, pool));
}
NVN_NOPROTO(nvnDeviceMessageBufferSetDevice, void, device_msg_t *b, NVNdevice *dev) { b->dev = dev; }
NVN_NOPROTO(nvnDeviceMessageBufferSetStorage, void, device_msg_t *b, const NVNmemoryPool *p, int offset, uint32_t size) {
    b->pool = (const pool_t *)p; b->offset = offset; b->size = size;
}
// The caller holds the pool usage lock for the header access.
static uint8_t *message_header(const device_msg_t *b) {
    const pool_t *p = b->pool;
    if (b->offset < 0 || b->size < 12 || !pool_live(p, NULL, NULL) || !pool_cpu_map(p)) return NULL;
    uint64_t end = (uint64_t)b->offset + b->size;
    if (end > p->size || end > UINTPTR_MAX - (uintptr_t)p->mem) return NULL;
    uint8_t *base = p->mem + b->offset;
    return dm_guest_unmapped((uintptr_t)base, 12) ? NULL : base;
}
NVN_NOPROTO(nvnDeviceMessageBufferReset, void, device_msg_t *b) {
    pool_use(1);
    uint8_t *base = message_header(b);
    if (base) {
        const uint32_t header[3] = {12, b->size, 0};
        memcpy(base, header, sizeof header);
    }
    pool_use(0);
}
NVN_NOPROTO(nvnDeviceMessageBufferEndMessages, void, device_msg_t *b) {
    b->base = NULL; b->cursor = b->limit = 0;
}
NVN_NOPROTO(nvnDeviceMessageBufferBeginMessages, void, device_msg_t *b) {
    pool_use(1);
    uint8_t *base = message_header(b);
    if (base) {
        uint32_t header[3];
        memcpy(header, base, sizeof header);
        b->base = base; b->cursor = 12; b->limit = header[2] ? header[2] : header[0];
    } else h_nvnDeviceMessageBufferEndMessages(b);
    pool_use(0);
}

static int message_stage(uint16_t execution_model) {
    static const int stages[] = {0, 3, 4, 2, 1, 5};
    if (execution_model < 6) return stages[execution_model];
    if (execution_model == 0x1493 || execution_model == 0x14f4) return 6;
    if (execution_model == 0x1494 || execution_model == 0x14f5) return 7;
    if (execution_model >= 0x14c1 && execution_model <= 0x14c6) return 8;
    return -1;
}

// Numeric shader printf records contain packed 32-bit scalars, or two words
// for a long integer. Build a single validated conversion for each lane.
// Never treat the message itself as a printf format or follow pointer arguments.
static int message_text(char *out, size_t cap, const char *fmt, const char *nul, const uint8_t *arg, const uint8_t *end) {
    size_t pos = 0;
    while (fmt < nul) {
        if (*fmt != '%' || (fmt + 1 < nul && fmt[1] == '%')) {
            if (*fmt == '%') ++fmt;
            if (pos < cap - 1) out[pos++] = *fmt;
            ++fmt;
            continue;
        }
        ++fmt;
        char conv[32] = "%";
        size_t k = 1;
        for (int i = 0; i < 2; ++i) {
            if (i) {
                if (fmt == nul || *fmt != '.') break;
                conv[k++] = *fmt++;
            }
            unsigned digits = 0;
            while (fmt < nul && *fmt >= '0' && *fmt <= '9') {
                digits = 10 * digits + (unsigned)(*fmt - '0');
                if (digits > 4096 || k >= sizeof conv - 4) return 0;
                conv[k++] = *fmt++;
            }
        }
        int lanes = 1;
        if (fmt < nul && *fmt == 'v') {
            ++fmt;
            if (fmt == nul || *fmt < '2' || *fmt > '4') return 0;
            lanes = *fmt++ - '0';
        }
        int wide = fmt < nul && *fmt == 'l';
        if (wide && k > sizeof conv - 4) return 0;
        if (wide) { ++fmt; conv[k++] = 'l'; conv[k++] = 'l'; }
        if (fmt == nul) return 0;
        char type = *fmt;
        if (!type) return 0;
        ++fmt;
        int fp = strchr("aAeEfFgG", type) != NULL, sign = type == 'i' || type == 'd';
        if ((wide && fp) || (!fp && !sign && !strchr("ouxX", type))) return 0;
        conv[k++] = type;
        conv[k] = 0;
        unsigned bytes = wide ? 8 : 4;
        if ((size_t)(end - arg) < bytes * lanes) return 0;
        for (int lane = 0; lane < lanes; ++lane, arg += bytes) {
            if (pos == cap - 1) continue;
            if (lane) {
                out[pos++] = ',';
                if (pos < cap - 1) out[pos++] = ' ';
            }
            uint64_t bits = 0;
            memcpy(&bits, arg, bytes);
            char *dst = out + pos;
            size_t room = cap - pos;
            int n;
            if (fp) {
                float f;
                memcpy(&f, arg, sizeof f);
                n = snprintf(dst, room, conv, (double)f);
            } else if (wide) {
                n = sign ? snprintf(dst, room, conv, (long long)bits) : snprintf(dst, room, conv, (unsigned long long)bits);
            } else {
                n = sign ? snprintf(dst, room, conv, (int32_t)bits) : snprintf(dst, room, conv, (uint32_t)bits);
            }
            if (n < 0) return 0;
            pos += (size_t)n < room ? (size_t)n : room - 1;
        }
    }
    out[pos] = 0;
    return 1;
}

NVN_NOPROTO(nvnDeviceMessageBufferGetNextMessage, NVNboolean, device_msg_t *b, int32_t *info, char *text, size_t capacity) {
    if (!info || !text || !capacity || b->cursor < 12 || b->cursor >= b->limit || b->limit > b->size) return 0;
    uint32_t left = b->limit - b->cursor;
    if (left < 28) return 0;
    NVNboolean ok = 0;
    pool_use(1);
    uint8_t *base = message_header(b);
    if (!base || base != b->base) goto done;
    const uint8_t *record = base + b->cursor;
    uint32_t bytes;
    if (dm_guest_unmapped((uintptr_t)record, 4)) goto done;
    memcpy(&bytes, record, 4);
    if (bytes < 28 || bytes > left || (bytes & 3) || dm_guest_unmapped((uintptr_t)record, bytes)) goto done;
    const uint8_t *end = record + bytes;
    const char *fmt = (const char *)record + 24;
    const char *nul = memchr(fmt, 0, bytes - 24);
    if (!nul) goto done;
    const uint8_t *arg = record + 24 + (((size_t)(nul - fmt) + 4) & ~(size_t)3);
    if (!message_text(text, capacity, fmt, nul, arg, end)) goto done;
    int16_t id;
    uint16_t model;
    memcpy(&id, record + 6, 2);
    memcpy(&model, record + 4, 2);
    info[0] = id;
    info[1] = message_stage(model);
    memcpy(info + 2, record + 8, 16);
    b->cursor += bytes;
    ok = 1;
done:
    pool_use(0);
    return ok;
}

// The pools each command buffer last bound are kept in its own host state (cmd_t tex_base / samp_base). They used to be a 64-entry list of command buffers that was never cleared:
// Dark Souls Remastered binds one of 12 sampler pools in more than 64 command buffers, and every later one read its samplers through the first pool's numbering
NVN(nvnTexturePoolInitialize, NVNboolean, NVNtexturePool *tp, const NVNmemoryPool *p, ptrdiff_t off, int n) {
    *(dpool_t *)tp = (dpool_t){(const pool_t *)p, off, n}; OLOG("TexturePool n=%d", n);
    nvn_dpool_alloc(&nvn_tpt, tp, n, "texture"); mtl_set_tex_pool_n(nvn_tpt.next);
    return 1;
}
NVN(nvnTexturePoolFinalize, void, NVNtexturePool *tp) { nvn_dpool_free(&nvn_tpt, tp); }   // its range is free for a later pool (nvn_dpool.h)
// A texture object that is not a live texture (never initialized, or finalized: no 'TEX' magic) registered into a pool: on the console that writes a descriptor of whatever the
// object holds, which the game must not sample. Logged only (diagnostic): whether such registrations are where the replay's invalid NVN formats come from (Nintendo Switch 2
// Welcome Tour: `NVN format 0xba27ba00 has no Vulkan format`, open in its note); the registration goes on as before
static const tex_t *treg_live(int id, const NVNtexture *t, const char *what) {
    const tex_t *o = (const tex_t *)t;
    if (!o || o->magic == MAGIC('T', 'E', 'X', 0)) return o;
    static _Atomic int n; int k = atomic_fetch_add(&n, 1);
    if (k < 4 || !(k & 1023)) LOG("[RED] [nvn] %s: texture ID %d registered with a texture object that is not a live texture (magic %#x, format %#x, %ux%u; %d so far)",
                                  what, id, o->magic, o->d.format, o->d.width, o->d.height, k + 1);
    return o;
}
NVN(nvnTexturePoolRegisterTexture, void, const NVNtexturePool *tp, int id, const NVNtexture *t, const NVNtextureView *v) {
    mtl_reg_tex(dpool_base(&nvn_tpt, tp) + id, treg_live(id, t, "RegisterTexture"), (const view_t *)v);
}
// Image descriptors live in the same pool index space as texture descriptors, and image handles are pool indices (nvnDeviceGetImageHandle; BindImages below), so an image
// registers into the same table. Hyrule Warriors: Age of Calamity registers the images its compute shaders write in the first battle (earlier games registered only textures)
NVN(nvnTexturePoolRegisterImage, void, const NVNtexturePool *tp, int id, const NVNtexture *t, const NVNtextureView *v) {
    mtl_reg_image(dpool_base(&nvn_tpt, tp) + id, treg_live(id, t, "RegisterImage"), (const view_t *)v);
}
// Serialize raw publication with range reuse. Keep the backing generation off the guest object.
static pthread_mutex_t g_sampler_write_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_sampler_generation[NVN_NDPOOL];
// Typed registrations publish host state without encoding guest words. Keep one
// bit per word until that word has been replaced in this pool's backing table.
static uint8_t *g_sampler_typed[NVN_NDPOOL];
static void sampler_reset(int slot, uint64_t gen) {
    if (slot < 0) return;
    free(g_sampler_typed[slot]);
    g_sampler_typed[slot] = NULL;
    g_sampler_generation[slot] = gen;
}
static int sampler_range(const NVNsamplerPool *sp, nvn_dpool_ent *range) {
    int slot = -1;
    pthread_mutex_lock(&nvn_dpool_mu);
    for (int i = 0; i < nvn_spt.n; i++) if (nvn_spt.e[i].pool == sp) {
        *range = nvn_spt.e[i];
        slot = i;
        break;
    }
    pthread_mutex_unlock(&nvn_dpool_mu);
    return slot;
}
NVN(nvnSamplerPoolInitialize, NVNboolean, NVNsamplerPool *sp, const NVNmemoryPool *p, ptrdiff_t off, int n) {
    pthread_mutex_lock(&g_sampler_write_mu);
    *(dpool_t *)sp = (dpool_t){(const pool_t *)p, off, n}; OLOG("SamplerPool n=%d", n); nvn_dpool_alloc(&nvn_spt, sp, n, "sampler");
    nvn_dpool_ent range;
    int slot = sampler_range(sp, &range);
    sampler_reset(slot, pool_live(p, NULL, NULL));
    pthread_mutex_unlock(&g_sampler_write_mu);
    return 1;
}
NVN(nvnSamplerPoolFinalize, void, NVNsamplerPool *sp) {
    pthread_mutex_lock(&g_sampler_write_mu);
    nvn_dpool_ent range;
    sampler_reset(sampler_range(sp, &range), 0);
    nvn_dpool_free(&nvn_spt, sp);
    pthread_mutex_unlock(&g_sampler_write_mu);
}
void sampler_border_float(const samp_par *p, float *c) {
    if (p->border_type == BORDER_INT) for (int i = 0; i < 4; i++) c[i] = (float)p->border_i[i];
    else if (p->border_type == BORDER_UINT) for (int i = 0; i < 4; i++) c[i] = (float)p->border_ui[i];
    else memcpy(c, p->border, sizeof p->border);
}
static void register_sampler(int id, const samp_par *p) {
    if (p->border_type == BORDER_FLOAT) { mtl_reg_samp(id, p); return; }
    // Fixed border colours use numeric zero and one on both backends.
    samp_par copy = *p;
    sampler_border_float(p, copy.border);
    copy.border_type = BORDER_FLOAT;
    mtl_reg_samp(id, &copy);
}
static void register_typed_sampler(const NVNsamplerPool *sp, int id, const samp_par *p) {
    pthread_mutex_lock(&g_sampler_write_mu);
    nvn_dpool_ent range = {0};
    int slot = sampler_range(sp, &range);
    if (slot >= 0 && g_sampler_generation[slot] && id >= 0 && id < range.cap) {
        if (!g_sampler_typed[slot]) g_sampler_typed[slot] = calloc((size_t)range.cap, 1);
        if (g_sampler_typed[slot]) g_sampler_typed[slot][id] = 0xf7;  // word 3 has no decoded state
        else {
            g_sampler_generation[slot] = 0;
            LOG("[RED] sampler pool cannot track typed registrations, disabling raw writes for this pool");
        }
    }
    register_sampler(range.base + id, p);
    pthread_mutex_unlock(&g_sampler_write_mu);
}
// Decode an Ampere TEXSAMP record into the same state used by RegisterSampler.
// A partial write may leave an incomplete record. Keep its bytes until the next write.
static int decode_sampler(const uint8_t *record, samp_par *s, unsigned typed) {
    static const uint8_t wrap[] = {
        NVN_WRAP_MODE_REPEAT, NVN_WRAP_MODE_MIRRORED_REPEAT, NVN_WRAP_MODE_CLAMP_TO_EDGE, NVN_WRAP_MODE_CLAMP_TO_BORDER,
        NVN_WRAP_MODE_CLAMP, NVN_WRAP_MODE_MIRROR_CLAMP_TO_EDGE, NVN_WRAP_MODE_MIRROR_CLAMP_TO_BORDER, NVN_WRAP_MODE_MIRROR_CLAMP
    };
    static const uint8_t anisotropy[] = {1, 2, 4, 6, 8, 10, 12, 16};
    uint32_t w[8];
    memcpy(w, record, sizeof w);
    // The anisotropic mode and its degree span the first two words.
    if (!(typed & 3)) {
        unsigned mag = w[1] & 7, min = (w[1] >> 4) & 3, mip = (w[1] >> 6) & 3, reduction = (w[1] >> 10) & 3;
        if ((w[0] >> 31) || !mag || mag > 2 || !min || !mip || reduction == 3 || (w[1] & (1u << 25))) return 0;
        int bias = (w[1] >> 12) & 0x1fff;
        if (bias & 0x1000) bias -= 0x2000;
        s->ws = wrap[w[0] & 7]; s->wt = wrap[(w[0] >> 3) & 7]; s->wr = wrap[(w[0] >> 6) & 7];
        s->cmp_mode = (w[0] >> 9) & 1; s->cmp_func = 1 + ((w[0] >> 10) & 7);
        s->magf = mag - 1; s->minf = (mip - 1) * 2 + (min != 1); s->reduction = reduction;
        s->aniso = min == 3 ? anisotropy[(w[0] >> 20) & 7] : 1;
        s->lod_bias = bias / 256.0f;
    }
    if (!(typed & 4)) {
        s->lod_min = (w[2] & 0xfff) / 256.0f;
        s->lod_max = ((w[2] >> 12) & 0xfff) / 256.0f;
    }
    s->border_type = BORDER_FLOAT;
    for (int k = 0; k < 4; k++) if (!(typed & (16u << k))) memcpy(&s->border[k], &w[4 + k], 4);
    return 1;
}
NVN_NOPROTO(nvnSamplerPoolWriteDescriptorTableData, void, const NVNsamplerPool *sp, int id, ptrdiff_t off, size_t n, const void *words) {
    static _Atomic int incomplete, rejected;
    n &= ~(size_t)3;
    if (!n) return;
    if (!sp || !words || id < 0 || off < 0 || n > UINTPTR_MAX - (uintptr_t)words) goto invalid;
    pool_use(1);
    pthread_mutex_lock(&g_sampler_write_mu);
    nvn_dpool_ent range;
    int slot = sampler_range(sp, &range);
    if (slot < 0 || range.base < 0 || !g_sampler_generation[slot]) goto unavailable;
    const dpool_t *d = (const dpool_t *)sp;
    if (id >= d->n || d->n > range.cap || d->off < 0) goto unavailable;
    size_t start = 32 * (size_t)id + off, capacity = 32 * (size_t)d->n;
    if (start >= capacity || n > capacity - start) goto unavailable;
    int first = (int)(start / 32), last = (int)((start + n - 1) / 32);
    if (last > INT32_MAX - range.base) goto unavailable;
    const pool_t *pool = d->pool;
    if (pool_live(pool, NULL, NULL) != g_sampler_generation[slot] || !pool_cpu_map(pool) ||
        (size_t)d->off > pool->size || capacity > pool->size - d->off ||
        (size_t)d->off + capacity > UINTPTR_MAX - (uintptr_t)pool->mem) goto unavailable;
    uint8_t *table = pool->mem + d->off;
    if (dm_guest_unmapped((uintptr_t)words, n) ||
        dm_guest_unmapped((uintptr_t)table + 32 * (size_t)first, 32 * (size_t)(last - first + 1))) goto unavailable;
    // Ordered word copies cover overlap and unaligned guest pointers.
    for (size_t i = 0; i < n; i += 4) {
        uint32_t word;
        memcpy(&word, (const uint8_t *)words + i, 4);
        memcpy(table + start + i, &word, 4);
    }
    if (pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_CACHED)
        h_nvnMemoryPoolFlushMappedRange((const NVNmemoryPool *)pool, d->off + start, n);
    for (int i = first; i <= last; i++) {
        size_t base = 32 * (size_t)i;
        unsigned typed = g_sampler_typed[slot] ? g_sampler_typed[slot][i] : 0;
        if (typed) {
            // Only whole words replace typed state. A split header waits for
            // its other half, and an incomplete word waits for a whole write.
            unsigned pending = 0;
            for (unsigned k = 0; k < 8; k++) {
                size_t at = base + k * 4;
                if (start <= at && at + 4 <= start + n) typed &= ~(1u << k);
                else if (start < at + 4 && at < start + n) pending |= typed & (1u << k);
            }
            g_sampler_typed[slot][i] = typed;
            if (pending || (typed & 3) == 1 || (typed & 3) == 2) {
                static _Atomic int split;
                if (!atomic_exchange(&split, 1)) LOG("[RED] sampler %d retains typed state for incomplete words or header", i);
            }
        }
        samp_par s = {0};
        if (typed && !mtl_registered_samp(range.base + i, &s)) continue;
        if (decode_sampler(table + base, &s, typed)) register_sampler(range.base + i, &s);
        else if (typed) {
            static _Atomic int held;
            if (!atomic_exchange(&held, 1)) LOG("[RED] sampler %d retains typed state for invalid header", i);
        } else {
            mtl_reg_samp(range.base + i, NULL);
            if (!atomic_exchange(&incomplete, 1)) LOG("[RED] SamplerPoolWriteDescriptorTableData: incomplete or unsupported sampler %d", i);
        }
    }
    pthread_mutex_unlock(&g_sampler_write_mu);
    pool_use(0);
    return;
unavailable:
    pthread_mutex_unlock(&g_sampler_write_mu);
    pool_use(0);
invalid:
    if (!atomic_exchange(&rejected, 1)) LOG("[RED] SamplerPoolWriteDescriptorTableData: invalid or inaccessible range at ID %d", id);
}
NVN(nvnSamplerPoolRegisterSampler, void, const NVNsamplerPool *sp, int id, const NVNsampler *s) { register_typed_sampler(sp, id, &((const samp_t *)s)->p); }
// straight from a builder, without a sampler object (FINAL FANTASY TACTICS - The Ivalice Chronicles registers its samplers this way)
NVN(nvnSamplerPoolRegisterSamplerBuilder, void, const NVNsamplerPool *sp, int id, const NVNsamplerBuilder *b) { register_typed_sampler(sp, id, &((const samp_builder_t *)b)->p); }
// Unreal Engine reads a descriptor pool's size back at device setup (Octopath Traveler 0)
NVN(nvnTexturePoolGetMemoryPool, const NVNmemoryPool *, const NVNtexturePool *tp) { return (const NVNmemoryPool *)((const dpool_t *)tp)->pool; }
NVN(nvnTexturePoolGetMemoryOffset, ptrdiff_t, const NVNtexturePool *tp) { return (ptrdiff_t)((const dpool_t *)tp)->off; }
NVN(nvnTexturePoolGetSize, int, const NVNtexturePool *tp) { return ((const dpool_t *)tp)->n; }
NVN(nvnSamplerPoolGetMemoryPool, const NVNmemoryPool *, const NVNsamplerPool *sp) { return (const NVNmemoryPool *)((const dpool_t *)sp)->pool; }
NVN(nvnSamplerPoolGetMemoryOffset, ptrdiff_t, const NVNsamplerPool *sp) { return (ptrdiff_t)((const dpool_t *)sp)->off; }
NVN(nvnSamplerPoolGetSize, int, const NVNsamplerPool *sp) { return ((const dpool_t *)sp)->n; }
