#include "gpu/nvn_pools.h"
#include "base/dm.h"

// Live pools, for threads that read a texture's pool after the game's call returned (the Vulkan replay). A registered texture keeps its pool's pointer, a guest address: the game
// may finalize the pool and unmap the memory holding the pool object (and the texture's storage) while the texture ID is still registered and not yet written by the replay
// (Mario Kart World on the phone, m22 / m23: SIGSEGV reading pool_t.vp of an unmapped pool object in nvn_sparse_pool, and earlier in an upload of that texture's storage). So the
// replay never reads a pool object directly: nvn_pool_live answers from this table, and reads the object only under its lock, which nvnMemoryPoolFinalize takes before anything is
// released (the game unmaps the object's memory after Finalize returns; vp itself changes under g_vp_mu, read here only as set or not). gen is the pool's Initialize serial: a
// pool initialized again at the same address is another pool. A reader that goes on to read the texture's storage holds nvn_pool_use (a read lock) from its liveness check until
// it is done; nvnMemoryPoolFinalize takes it for writing before the pool leaves the table, so a pool cannot be finalized, and its memory unmapped, under such a reader
plive *nvn_pl; static uint32_t g_npl; uint32_t nvn_cpl; uint64_t nvn_plgen;   // open addressing, nvn_cpl a power of two; p == (void *)1: a deleted slot; g_npl: used slots, deleted ones included
pthread_mutex_t nvn_pl_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_rwlock_t nvn_pl_use = PTHREAD_RWLOCK_INITIALIZER;
_Atomic uint64_t nvn_plfin;   // pools finalized (or initialized again at a live pool's address) so far: nvn_pool_fin
int nvn_pool_try_use(void) { return pool_try_use(); }
void nvn_pool_use(int on) { pool_use(on); }
uint64_t nvn_pool_fin(void) { return pool_fin(); }
void nvn_pl_put(const pool_t *p, uint64_t gen) {   // caller holds nvn_pl_mu
    plive *e = pl_find(p); if (e) { e->gen = gen; atomic_fetch_add(&nvn_plfin, 1); return; }
    if ((g_npl + 1) * 2 > nvn_cpl) {   // rehash, dropping the deleted slots: twice the size only when the live pools need it
        uint32_t oc = nvn_cpl, live = 0; for (uint32_t i = 0; i < oc; i++) live += nvn_pl[i].p && nvn_pl[i].p != (const pool_t *)1;
        uint32_t nc = !oc ? 1024 : (live + 1) * 4 > oc ? oc * 2 : oc; plive *o = nvn_pl, *n = calloc(nc, sizeof *n); if (!n) die("live pool table allocation failed");
        nvn_pl = n; nvn_cpl = nc; g_npl = 0;
        for (uint32_t i = 0; i < oc; i++) if (o[i].p && o[i].p != (const pool_t *)1) nvn_pl_put(o[i].p, o[i].gen);
        free(o);
    }
    uint32_t i = pl_hash(p) & (nvn_cpl - 1); while (nvn_pl[i].p && nvn_pl[i].p != (const pool_t *)1) i = (i + 1) & (nvn_cpl - 1);
    if (!nvn_pl[i].p) g_npl++;   // (a deleted slot reused is counted already)
    nvn_pl[i] = (plive){p, gen};
}
void nvn_pool_note(const void *p) { pthread_mutex_lock(&nvn_pl_mu); nvn_pl_put((const pool_t *)p, ++nvn_plgen); pthread_mutex_unlock(&nvn_pl_mu); }   // a pool object the host made itself (the frame replayer)
void nvn_pl_del(const pool_t *p) { pthread_mutex_lock(&nvn_pl_mu); plive *e = pl_find(p); if (e) { e->p = (const pool_t *)1; e->gen = 0; atomic_fetch_add(&nvn_plfin, 1); } pthread_mutex_unlock(&nvn_pl_mu); }   // (the slot stays counted until a grow)
uint64_t nvn_pool_live(const void *pool, unsigned *flags, int *sparse) { return pool_live(pool, flags, sparse); }

// ---------- Shader-code pools (DM_VK_PLACE_SHADER_POOLS, DM_VK_SHPOOL_LOG) ----------
// From Anka Native (EddizEge's MIT fork, v0.2.2; platform/android/NOTICE.md), with its default changed: off (0) on Android for every game, not a profile key.
// A pool with NVN_MEMORY_POOL_FLAGS_SHADER_CODE holds the game's shader programs. On the Vulkan replay the GPU never reads them: nvnProgramSetShaders hands the host the
// code's address, the host hashes the code on the CPU from guest memory (keys_hash) and draws with its own SPIR-V library. Yet such pools became placed Vulkan memory
// (vka_mem.c mtl_pool_need) as soon as the game took their address (nvnMemoryPoolGetBufferAddress, to compute program addresses) or made a buffer object over them: Ocarina
// of Time (Anka Native's fb8) holds 205 of them, 345 MiB, all placed, the largest 244 MiB, unswappable driver memory the GPU never reads; placed, they also undo the
// file-backed pools' shader kind (vka_mem.c "File-backed pools": the placement punches the pool out of the file at once).
// DM_VK_PLACE_SHADER_POOLS=0 (read once; the default on Android, every game; 1 = placed for their address as before)
// places such a pool only for a use that hands the GPU data in it:
//   - a command that gives the GPU an address inside it, recorded (shp_bind, at record time, on the game's thread, as every other placement): vertex, index, uniform,
//     storage and transform-feedback buffers, indirect and multi-draw arguments and counts, buffer copies and clears (both ends), buffer <-> texture copies, uniform
//     updates, counter reports, conditional render. That is every NVN command that carries an address (the list of NVNbufferAddress parameters in nvn.h); the replay
//     resolves only addresses that came in commands (vka_addr), so a range no command named is never looked up. The part placed is the command's range (a pool placed by
//     parts: its granules; a smaller pool: whole), the rest of the pool's end when the command's size is not known here (index buffers of indirect draws, copies to or
//     from textures, transform-feedback state)
//   - a texture over it (nvnTextureInitialize; the replay reads texture storage on the CPU, but a linear texture's write-back and a texture's address are GPU uses),
//     and a mapping of it into a virtual pool: placed at once, as before, whatever their use
//   - not: its address (GetBufferAddress) and buffer objects over it (BufferInitialize, GetAddress), the two ways a game names program addresses. A buffer object's data
//     reaches the GPU only through a command naming its address, which places it then.
// What is not covered: a shader that dereferences a raw pointer (raw global memory, vka_draw.c gmem_map) into a shader-code pool that no command named. Such a pointer
// comes from the game's own data, not from NVN; the replay's pointer table holds placed memory only, so the load would read the sink (a wrong picture, no fault). Run with
// DM_VK_SHPOOL_LOG=1 first: it lists every use of each shader-code pool (count and bytes by kind) with the pools placed as before, so a game that keeps data there shows
// it with DM_VK_PLACE_SHADER_POOLS=1. A pointer of that kind into a pool no NVN call names was already the sink's for every other pool the replay places lazily
// (DM_VK_PLACE_LAZY); a shader-code pool differs only in that its address taken no longer places it.
// Some games flag even scene data read through pointers. One stray command or texture need not cost a game all its program memory. Only when commands name data in
// at least four live shader-code pools and more than half of them do we place them for their address and buffer objects, including those already taken (shp_mixed).
// DM_VK_SHPOOL_LOG=1 (read once): one line per pool and kind of use, the first time (uncapped: each pool once per kind), and a summary at presents 60 and 300 and every
// 1800 after. The table: of the live shader-code pools (at most SHP_MAX: past it a pool is placed as before and said once), read at record time without a
// lock (a sequence count; writers are Initialize and Finalize). With DM_VK_PLACE_SHADER_POOLS=1 and no log: no table, one relaxed load per recorded draw or bind
_Atomic uint64_t g_shp_lo[SHP_MAX], g_shp_hi[SHP_MAX];   // sorted by lo
shp_info g_shp[SHP_MAX];                                  // (under g_shp_mu)
_Atomic int g_shp_n; _Atomic uint32_t g_shp_seq; pthread_mutex_t g_shp_mu = PTHREAD_MUTEX_INITIALIZER;
int g_shp_over;   // (under g_shp_mu)
int g_shp_place = -1, g_shp_log;   // DM_VK_PLACE_SHADER_POOLS, DM_VK_SHPOOL_LOG
_Atomic int g_shp_data;            // the game keeps data in shader-code pools (shp_mixed)
int shp_on(void) {
    if (g_shp_place < 0) {
        enum { SHP_PLACE_DEFAULT = 0 };   // (the Vulkan replay: the GPU never reads shader code)
        const char *e = getenv("DM_VK_PLACE_SHADER_POOLS"); g_shp_place = e && *e ? atoi(e) != 0 : SHP_PLACE_DEFAULT;
        e = getenv("DM_VK_SHPOOL_LOG"); g_shp_log = e && atoi(e) > 0;
        if (!g_shp_place || g_shp_log)
            LOGQ(nvn, "[nvn] shader-code pools: %s%s", g_shp_place ? "placed as before (DM_VK_PLACE_SHADER_POOLS=1)" : "placed only for a command or texture that hands the GPU data in them, not for program addresses (DM_VK_PLACE_SHADER_POOLS=0)",
                g_shp_log ? "; every use logged once per pool and kind (DM_VK_SHPOOL_LOG=1)" : "");
    }
    return !g_shp_place || g_shp_log;
}
static int shp_defer(void) { return shp_on() && !g_shp_place; }
int nvn_shader_pools_deferred(void) { return shp_defer(); }   // vka_mem.c fb_kinds: shader-code pools stay unplaced for their address (the file-backed shader kind pays off)
static void shp_wbegin(void) { atomic_store_explicit(&g_shp_seq, atomic_load_explicit(&g_shp_seq, memory_order_relaxed) + 1, memory_order_relaxed); atomic_thread_fence(memory_order_release); }
static void shp_wend(void) { atomic_store_explicit(&g_shp_seq, atomic_load_explicit(&g_shp_seq, memory_order_relaxed) + 1, memory_order_release); }
static void shp_remove(int i) {   // caller holds g_shp_mu, inside shp_wbegin / shp_wend
    int n = atomic_load_explicit(&g_shp_n, memory_order_relaxed);
    for (int k = i; k + 1 < n; k++) { atomic_store_explicit(&g_shp_lo[k], atomic_load_explicit(&g_shp_lo[k + 1], memory_order_relaxed), memory_order_relaxed);
        atomic_store_explicit(&g_shp_hi[k], atomic_load_explicit(&g_shp_hi[k + 1], memory_order_relaxed), memory_order_relaxed); g_shp[k] = g_shp[k + 1]; }
    atomic_store_explicit(&g_shp_n, n - 1, memory_order_relaxed);
}
void shp_add(const pool_t *o, uint64_t gen) {   // nvnMemoryPoolInitialize: a pool with storage and SHADER_CODE
    pthread_mutex_lock(&g_shp_mu); shp_wbegin();
    int n = atomic_load_explicit(&g_shp_n, memory_order_relaxed);
    for (int i = 0; i < n; i++) if (g_shp[i].p == o) { shp_remove(i); n--; break; }   // initialized again without a Finalize
    if (n == SHP_MAX) { shp_wend(); int first = !g_shp_over++; pthread_mutex_unlock(&g_shp_mu);
        if (first) LOG("[RED] [nvn] shader-code pools: more than %d live: pool %p+%#llx and later ones are placed as before (not in the table)", SHP_MAX, (const void *)o->mem, (unsigned long long)o->size);
        return; }
    uint64_t lo = (uint64_t)(uintptr_t)o->mem; int i = shp_lower(lo, n);
    // (shp_find needs pools that do not overlap: one over a pool in the table stays out of it and is placed as before)
    if ((i > 0 && atomic_load_explicit(&g_shp_hi[i - 1], memory_order_relaxed) > lo) || (i < n && atomic_load_explicit(&g_shp_lo[i], memory_order_relaxed) < lo + o->size)) {
        shp_wend(); static int told; int first = !told++; pthread_mutex_unlock(&g_shp_mu);
        if (first) LOGQ(nvn, "[nvn] shader-code pools: pool %p+%#llx overlaps one in the table: it and later such pools are placed as before (not in the table)", (const void *)o->mem, (unsigned long long)o->size);
        return; }
    for (int k = n; k > i; k--) { atomic_store_explicit(&g_shp_lo[k], atomic_load_explicit(&g_shp_lo[k - 1], memory_order_relaxed), memory_order_relaxed);
        atomic_store_explicit(&g_shp_hi[k], atomic_load_explicit(&g_shp_hi[k - 1], memory_order_relaxed), memory_order_relaxed); g_shp[k] = g_shp[k - 1]; }
    atomic_store_explicit(&g_shp_lo[i], lo, memory_order_relaxed); atomic_store_explicit(&g_shp_hi[i], lo + o->size, memory_order_relaxed);
    g_shp[i] = (shp_info){o, gen, o->size, 0, 0, (uint32_t)o->flags, 0, 0};
    atomic_store_explicit(&g_shp_n, n + 1, memory_order_relaxed);
    shp_wend(); pthread_mutex_unlock(&g_shp_mu);
}
void shp_del(const pool_t *o) {   // nvnMemoryPoolFinalize
    if (!atomic_load_explicit(&g_shp_n, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_shp_mu);
    int n = atomic_load_explicit(&g_shp_n, memory_order_relaxed);
    for (int i = 0; i < n; i++) if (g_shp[i].p == o) { shp_wbegin(); shp_remove(i); shp_wend(); break; }
    pthread_mutex_unlock(&g_shp_mu);
}
// ---------- Descriptor pools ----------
// One ID space per pool. In NVN a texture or sampler ID indexes the pool the command buffer has bound (SetTexturePool / SetSamplerPool), and two pools may use the same IDs. The replay keeps
// one table for each kind, so every pool gets a base in it, in creation order: registrations go to base + ID, and binds recorded on a command buffer get the base of the pool that command
// buffer last bound (bind_handles). A game with one pool of each kind is unchanged (base 0).
// Fire Emblem: Three Houses: a 12,544-entry texture pool and a 3,856-entry sampler pool for the scene, and 4,096-entry ones its 2D UI command buffer binds. Both fill IDs from 256 up; the scene's
// default 8×8 white texture overwrote the UI's textures, and the title menu's labels, the name entry and other menus drew as plain bars or not at all. The scene also registers each draw's
// textures into fresh IDs of a ring in its large pool (8,729 and up a few seconds in); with the table's capacity taken from the last pool alone, those all read as empty slots and the screen was black
// The ranges: nvn_dpool.h
nvn_dpool_tab nvn_tpt, nvn_spt;
pthread_mutex_t nvn_dpool_mu = PTHREAD_MUTEX_INITIALIZER;
int nvn_dpool_alloc(nvn_dpool_tab *t, const void *pool, int n, const char *kind) {   // → the pool's base (assigned at its first Initialize)
    pthread_mutex_lock(&nvn_dpool_mu);
    int had = t->n, b = nvn_dpool_add(t, pool, n);
    pthread_mutex_unlock(&nvn_dpool_mu);
    if (b < 0) { LOG("[RED] %s pools exceed %d: later ones share the first pool's numbering", kind, NVN_NDPOOL); return 0; }
    if (t->n > had && had) LOGQ(nvn, "[nvn] pool #%d (%s, %d entries): numbered from %d in the host table, separate from the earlier pools", t->n, kind, n, b);
    return b;
}
void nvn_dpool_free(nvn_dpool_tab *t, const void *pool) { pthread_mutex_lock(&nvn_dpool_mu); nvn_dpool_release(t, pool); pthread_mutex_unlock(&nvn_dpool_mu); }
int nvn_dpool_base(const void *pool, int tex) { return dpool_base(tex ? &nvn_tpt : &nvn_spt, pool); }   // the replay's bound pools (vka_draw.c vka_state_op)
// The Android frame replayer (runtime/vulkan/vka_replay.c), which runs in the host library without the game: a captured descriptor pool's bases, as its Initialize gave them
void nvn_dpool_base_set(const void *pool, int tex_base, int samp_base) {
    pthread_mutex_lock(&nvn_dpool_mu);
    if (nvn_tpt.n < NVN_NDPOOL) nvn_tpt.e[nvn_tpt.n++] = (nvn_dpool_ent){pool, tex_base, 0};
    if (nvn_spt.n < NVN_NDPOOL) nvn_spt.e[nvn_spt.n++] = (nvn_dpool_ent){pool, samp_base, 0};
    pthread_mutex_unlock(&nvn_dpool_mu);
}
