// Pipelines, one part: a game's pipelines made ahead from the parts of its earlier ones
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
int plat_maps_count(int *max);
// ---------- Shader parts made before play (DM_VK_PARTS) ----------
// DM_VK_PARTS=1 (restart, 0; the app sets it with Turnip, RendererEnv.java): both shader parts (graphics pipeline libraries) of every vertex and fragment pair the game's files name are compiled
// before the first play and kept on disk, and a draw whose pipeline is new takes them from there: read, unpacked and joined, no shader compiled. A part does not depend on
// target formats, blending, depth or culling, so a pair needs one set of parts however many pipelines the game makes from it.
//   Pairs: source-programs.tsv beside the shader library (shader_split.py: the pairs of the game's shader files; where the files name none, every pair that fits,
//   that is, whose pixel shader reads only what the vertex shader writes: fitting_pairs, at most 20,000).
//   stage-programs.tsv adds vertex, geometry, hull, domain, pixel and file count. Zero means no shader in that slot.
//   State: always the plain one, with both depth conventions where they change the vertex shader. The forms the modules themselves tell us about
//   and the actual states of the pairs named in earlier runs and delivered recipes are added beside it (vka_psopartjobs.c).
//   Parts, not pairs, are stored: the part of the stage whose bindings come first depends on its own bindings alone, the other's on the pair's binding layout, and most pairs of one shader have the
//   same (part_layout_of; both on the pair's with another driver than Turnip). A pair whose parts other pairs have
//   costs nothing, listed or not (Monster Hunter Rise: 102,345 pairs of 20,617 vertex and 21,475 fragment shaders).
//   Files: <cache>.parts holds the blobs (vkGetPipelineCacheData of a cache with that part alone, deflated), <cache>.parts.idx one ptrec a part, written after its
//   blob: a stop at any moment loses only the parts in work, and the next pass goes on after them. The id is only where to look: the driver takes a blob by its own key, so a
//   wrong one is a miss, never a wrong shader. A start reads the index only (40 bytes a part).
//   <cache>.parts.set: the switches they were made with that change what the driver compiles (vka_buildset.h), and which parts have their own layout. A start with others says so and marks the parts' record open, so the
//   pass runs again; it then tries each stored part in the driver, compiling nothing, and makes only those that no longer fit. A part made anew leaves the one before it in both
//   files until pt_compact, and the pass tries those too: a setting that is switched back finds what was made with it.
//   <progress>.parts.forms: the update pass has checked the old, ambiguous ids. Only the preparation reads this note.
//   <cache>.parts.tried, only while that pass is not through: its settings and the ids it has found right or made, so a pass that was stopped goes on after them.
//   The pass (nxhost_vk_prepare_parts) runs in the import process after the compute pass, with the same crash record and result codes.
enum { PT_MB = 4096, PT_FREE_MB = 2048, PT_WINDOW_NS = 16000000,
       PT_OPEN = (VKPB_MAX - 2 * VKPG_CAP_MAX) / 2, PT_AHEAD = PT_OPEN / 2 };   // PT_OPEN: pairs the crash record names beside those being made; a new record is written once fewer than PT_AHEAD of them are left
ptstage *g_pt_stage;   // p.extra, starting at 1
ptrec *g_pt;
uint32_t g_pt_n, *g_pt_slot, g_pt_cap;   // the index and its hash slots (i + 1); not changed while a game runs
static _Atomic uint32_t g_pt_disk;   // records in the file
static uint32_t *g_pt_prev, g_pt_prev_n;   // the record an entry replaced (i + 1), other bytes under the same id: what other settings made
static uint32_t pt_before(uint32_t s) { return s && s <= g_pt_prev_n ? g_pt_prev[s - 1] : 0; }
static int g_pt_fd = -1, g_pt_ix = -1;
static _Atomic uint64_t g_pt_end;
static pthread_mutex_t g_pt_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_pt_loads, g_pt_other, g_pt_bad, g_pt_ns, g_pt_read_ns, g_pt_max, g_pt_raw;   // loads that gave both parts, that did not (another state), damaged blobs, their time (read: without the driver's)

int parts_on(void) { static _Atomic int v = -1; int r = atomic_load(&v); if (r < 0) { r = VKA_ENV("DM_VK_PARTS", 0) != 0; atomic_store(&v, r); } return r; }
#include "vka_partid.h"
// Test the full pair even when this job only fetches one stage. A fragment
// linked to geometry or tessellation can need a different driver program.
int pt_paired(vka_shader *const sh[VKA_NSTAGE]) {
    if (!V.paired_fs || !sh[0] || !sh[1]) return 0;
    for (int i = 2; i < VKA_NSTAGE; i++) if (sh[i]) return 0;
    return 1;
}
// Both the pass and a load use the shader's canonical name, its part layout, the state and the module choices made by pstate_fill.
uint64_t pt_module_id(vka_shader *const pair[VKA_NSTAGE], uint64_t layout, const vka_gkey *k, int fs, uint8_t picked, int pages) {
    const vka_shader *sh = pair[fs]; uint64_t key = sh->key, content = sh->chash; vka_shader_same(&key, &content);
    int slot = fs ? vka_memu_fragment_slot(pair[0], pair[1]) : 0;   // a mesh draw's primitive number
    if (fs && pages) picked |= VKPT_PAGES;
    if (fs && pt_paired(pair)) picked |= VKPT_PAIRED;
    return vkpt_id(key, content, layout, k, fs, slot, !V.clip_ctl && (sh->e->flags & DMSH_VK_F_GL_DEPTH), picked);
}
// A geometry shader can even change with the pixel inputs. Use the actual GPL modules, stages,
// subgroup sizes and depth specialization, with the stable layout id in place of driver handles.
static uint64_t pt_pre_id(const pstate *P, const gpl_parts *G) {
    const prekey *p = &G->key.pre;
    return vka_pw_fnv(&p->patch_cp, sizeof p->patch_cp, vka_pw_fnv(p, offsetof(prekey, layout), P->pre_lay.id));
}
uint64_t pt_name(const pstate *P, const vka_gkey *k, const gpl_parts *G, int fs) {
    if (!fs && (P->sh[2] || P->sh[3] || P->sh[4])) return pt_pre_id(P, G);
    return pt_id(P->sh, fs ? P->fs_lay.id : P->pre_lay.id, k, fs, P->picked[fs]);
}
// Only in preparation. A draw already has P->picked. Ordinary keys need no modules to decide.
int pt_pick(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int fs, uint8_t *picked, uint64_t *code) {
    *picked = 0;
    *code = 0;
    int rewrite = k->tex_u[4 * fs] || k->tex_s[4 * fs] || (fs ? k->fs_variant : k->vin_u | k->vin_s);
    int more = !fs && (sh[2] || sh[3] || sh[4]);
    if (!more && !rewrite && (fs ? k->samples <= 1 && !(k->a2c & 1) && !k->alpha_func : !k->vp_swz)) return 1;
    pstate *P = calloc(1, sizeof *P);
    if (!P) return -1;   // pause the pass, do not lose the request
    int ok = pstate_fill_parts(P, sh, lay, k, 1u << fs);
    if (ok && more) {
        gpl_parts G; gpl_keys(P, k, &G); *code = pt_pre_id(P, &G);
    } else if (ok) {
        *picked = P->picked[fs];
        VkShaderModule m = P->ss[fs ? P->ns - 1 : 0].module, base = vka_shader_module(sh[fs], DMSH_VK_MOD_BASE);
        if (!m || !base) ok = 0;
        else if (m != base) { uint64_t h = vka_shader_module_id(m); if (h != vka_shader_module_id(base)) *code = h; }
    }
    pstate_free(P);
    return ok;
}
uint32_t *pt_find(uint64_t id) {   // the part's slot, or the free one it would take
    uint32_t s = (uint32_t)(id ^ id >> 32) & (g_pt_cap - 1);
    while (g_pt_slot[s] && g_pt[g_pt_slot[s] - 1].id != id) s = (s + 1) & (g_pt_cap - 1);
    return &g_pt_slot[s];
}
static uint64_t pt_check(const ptrec *r) { ptrec c = *r; c.check = 0; uint64_t h = vka_pw_fnv(&c, sizeof c, VKA_PW_FNV0); return h ? h : 1; }
static void pt_header(vkpt_hdr *h) {
    vkpt_header(h, V.props.pipelineCacheUUID);   // (not the library: ptrec.id)
}
static void pt_close(void) {
    if (g_pt_fd >= 0) vka_cache_io(close(g_pt_fd));
    if (g_pt_ix >= 0) vka_cache_io(close(g_pt_ix));
    free(g_pt_stage); g_pt_stage = NULL; free(g_pt_prev); g_pt_prev = NULL; g_pt_prev_n = 0;
    free(g_pt); free(g_pt_slot); g_pt = NULL; g_pt_slot = NULL; g_pt_fd = g_pt_ix = -1; g_pt_end = 0; g_pt_n = 0; atomic_store(&g_pt_disk, 0);
}
// A full device can accept a prefix without setting errno. Finish the record or get the error on the next write.
static int pt_write(int fd, const void *data, size_t n, off_t at) {
    const uint8_t *p = data;
    while (n) {
        ssize_t k = at < 0 ? write(fd, p, n) : pwrite(fd, p, n, at);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { if (k < 0) vka_cache_io(-1); return 0; }
        p += k; n -= k;
        if (at >= 0) at += k;
    }
    return 1;
}
// Check delayed errors before marking the pass done. The recorded pipelines can still read the blobs.
static int pt_finish(void) {
    char path[1100]; snprintf(path, sizeof path, "%s.parts", g_pc_path);
    int ok = !vka_cache_io(fsync(g_pt_fd));
    if (vka_cache_io(fsync(g_pt_ix))) ok = 0;
    if (vka_cache_io(close(g_pt_fd))) ok = 0;
    if (vka_cache_io(close(g_pt_ix))) ok = 0;
    g_pt_ix = -1; g_pt_fd = open(path, O_RDONLY | O_CLOEXEC);
    return ok && g_pt_fd >= 0;
}
// Compaction moves the old index aside only after both new files are synced. Until the
// data rename, .parts.new still exists and .idx.old matches. Afterwards .idx.new matches.
// Play can read either directly. The next writer finishes the interrupted switch.
static int pt_open_index(const char *base, int more) {
    char ix[1120], old[1140], np[1120], ni[1140];
    snprintf(ix, sizeof ix, "%s.parts.idx", base);
    int flags = (more ? O_RDWR : O_RDONLY) | O_CLOEXEC, fd = open(ix, flags);
    if (fd >= 0 || errno != ENOENT) return fd;
    snprintf(old, sizeof old, "%s.old", ix);
    if (access(old, F_OK)) return more && errno == ENOENT ? open(ix, flags | O_CREAT, 0644) : -1;
    snprintf(np, sizeof np, "%s.parts.new", base); snprintf(ni, sizeof ni, "%s.new", ix);
    int moved = access(np, F_OK);
    if (moved && errno != ENOENT) return -1;
    const char *ready = moved ? ni : old;
    if (!more) return open(ready, flags);
    if (rename(ready, ix)) return -1;
    if (moved) unlink(old); else { unlink(np); unlink(ni); }
    return open(ix, flags);
}
// Record i takes the place of record was (+ 1). The same bytes again, after a setting was switched back, are named once
static void pt_replaces(uint32_t i, uint32_t was) {
    g_pt_prev[i] = was; g_pt_prev_n = i + 1;
    for (uint32_t *p = &g_pt_prev[i]; *p;) {
        const ptrec *r = &g_pt[*p - 1];
        if (!r->len || r->off == g_pt[i].off) *p = g_pt_prev[*p - 1]; else p = &g_pt_prev[*p - 1];
    }
}
// The index read (more: room for that many new parts, 0 = a game's start, which only reads). 0 = no usable store, -1 = out of memory
static int pt_open(uint32_t more) {
    char path[1100]; vkpt_hdr want, h; struct stat st, bs;
    if (!g_pc_path[0] || !V.cache_ctl) return 0;
    snprintf(path, sizeof path, "%s.parts", g_pc_path);
    pt_header(&want); pt_close();
    int flags = more ? O_RDWR | O_CREAT | O_CLOEXEC : O_RDONLY | O_CLOEXEC;
    g_pt_ix = vka_cache_io(pt_open_index(g_pc_path, more != 0)); g_pt_fd = vka_cache_io(open(path, flags, 0644));
    if (g_pt_fd < 0 || g_pt_ix < 0 || fstat(g_pt_ix, &st) || fstat(g_pt_fd, &bs)) goto none;
    ssize_t got = pread(g_pt_ix, &h, sizeof h, 0);
    if (got < 0 || (got < (ssize_t)sizeof h && st.st_size >= (off_t)sizeof h)) goto none;
    int same = got == sizeof h && vkpt_same(h, &want);
    if (!same && (!more || vka_cache_io(ftruncate(g_pt_ix, 0)) || vka_cache_io(ftruncate(g_pt_fd, 0)) || !pt_write(g_pt_ix, &want, sizeof want, 0))) goto none;
    uint32_t n = same ? (uint32_t)((st.st_size - sizeof h) / sizeof *g_pt) : 0, ok = 0;
    if ((uint64_t)n + more > 1u << 30) goto none;
    for (g_pt_cap = 256; g_pt_cap < 2 * (n + more); g_pt_cap *= 2) {}
    g_pt = calloc(more ? g_pt_cap / 2 : n + 1, sizeof *g_pt); g_pt_slot = calloc(g_pt_cap, sizeof *g_pt_slot);
    g_pt_prev = calloc(n + 1, sizeof *g_pt_prev);
    if (!g_pt || !g_pt_slot || !g_pt_prev) { pt_close(); return -1; }
    if (n && pread(g_pt_ix, g_pt, n * sizeof *g_pt, sizeof h) != (ssize_t)(n * sizeof *g_pt)) goto none;
    for (; ok < n && g_pt[ok].check == pt_check(&g_pt[ok]) && g_pt[ok].off <= (uint64_t)bs.st_size && g_pt[ok].len <= (uint64_t)bs.st_size - g_pt[ok].off; ok++) {   // (up to the first record a stop cut short)
        uint32_t *s = pt_find(g_pt[ok].id);
        pt_replaces(ok, *s); *s = ok + 1;
        if (g_pt[ok].off + g_pt[ok].len > g_pt_end) g_pt_end = g_pt[ok].off + g_pt[ok].len;
    }
    if (more && ok < n && vka_cache_io(ftruncate(g_pt_ix, (off_t)(sizeof h + ok * sizeof *g_pt)))) goto none;
    memset(g_pt + ok, 0, (n - ok) * sizeof *g_pt);
    g_pt_n = ok; atomic_store(&g_pt_disk, ok);
    VLOGQ(pso, "shader parts store: %u parts, %llu MiB on disk%s", ok, (unsigned long long)(g_pt_end >> 20), same ? "" : "; started again (none yet, or another driver or its options)");
    return 1;
none:
    pt_close();
    return 0;
}
// Under g_pt_mu, or after the workers have stopped. A second name may refer to a blob already in the store.
static int pt_index(ptrec *r, ptrec w) {
    uint32_t n = atomic_load(&g_pt_disk); w.check = pt_check(&w);
    if (!pt_write(g_pt_ix, &w, sizeof w, (off_t)(sizeof(vkpt_hdr) + n * sizeof w))) return 0;
    *r = w; atomic_store(&g_pt_disk, n + 1); return 1;
}
static int pt_put(ptrec *r, const uint8_t *blob, uint32_t len, uint32_t raw) {   // r's blob, then its record
    pthread_mutex_lock(&g_pt_mu);
    ptrec w = {.id = r->id, .off = g_pt_end, .sum = vka_pw_fnv(blob, len, VKA_PW_FNV0), .len = len, .raw = raw};
    int ok = pt_write(g_pt_fd, blob, len, (off_t)w.off) && pt_index(r, w);
    if (ok) g_pt_end += len;
    pthread_mutex_unlock(&g_pt_mu);
    return ok;
}
// The order of the bindings for this run (vka_order_init, before the cache's files are open): 1 = the pixel shader's first. A store that holds parts of this driver keeps its own;
// a new one, or one that starts again, gets them first. So only the import process (vka_importing) starts with them first: a game played without a store keeps the order its
// driver cache was made in
static const char pt_pixel_first[] = "pixel bindings first\n", pt_free[] = "parts that fit every partner\n", pt_large[] = "large vertex shaders bind last\n";
static const char pt_pages[] = "shared fragment page lookups\n";
static const char pt_pair_mode[] = "paired fragment libraries\n";
// Free parts only where vka_order_init takes them (the driver's descriptors have the sizes they need): elsewhere an older store keeps its order
vka_part_options vka_parts_options(void) {   // order 0 vertex first, 1 pixel first, 2 parts that fit every partner, 3 and large vertex shaders last
    vka_part_options opt = {0};
    char base[1024], path[1120], made[2048]; vkpt_hdr want, h; struct stat st; FILE *f;
    if (!parts_on()) return opt;
    pc_name(base, sizeof base); if (!base[0]) return opt;
    if (vka_importing) {
        opt.order = 1 + VKA_ENV("DM_VK_FREE_PARTS", V.ssbo_units ? 1 + pt_unnamed() : 0);
        opt.raw_pages = 1;
        opt.paired_fs = 1;
    }
    int fd = pt_open_index(base, 0); if (fd < 0) return opt;
    pt_header(&want);
    int holds = pread(fd, &h, sizeof h, 0) == sizeof h && vkpt_same(h, &want) && !fstat(fd, &st) && st.st_size >= (off_t)(sizeof h + sizeof(ptrec)); close(fd);
    if (!holds) return opt;
    // Only new stores opt in to paired keys. An import that resumes an
    // older store keeps all the unrestricted fragments it already has.
    opt.paired_fs = 0;
    if (opt.order < 2) opt.order = 0;
    snprintf(path, sizeof path, "%s.parts.set", base); if (!(f = fopen(path, "r"))) return opt;
    made[fread(made, 1, sizeof made - 1, f)] = 0; fclose(f);
    opt.paired_fs = strstr(made, pt_pair_mode) != NULL;
    if (strstr(made, pt_free)) opt.order = strstr(made, pt_large) ? 3 : 2;   // (an import goes on in the order of such a store too: nothing in it is made again)
    else if (opt.order < 2) opt.order = strstr(made, pt_pixel_first) != NULL;
    if (!vka_importing) opt.raw_pages = strstr(made, pt_pages) != NULL;
    return opt;
}
// The switches the store was made with against those in force: 1 = the same; both texts for the log
static size_t pt_set_now(char *b, size_t n) {
    static const char own[] = "vertex parts by their own bindings\n";   // (not a switch line: it is on without one, and a store from before it must be told apart)
    size_t m = vka_build_switches(b, n, 0);
    const uint64_t driver = vkpt_tu_debug(getenv("TU_DEBUG")); char line[40];   // the driver's own compile options
    const size_t dl = driver ? (size_t)snprintf(line, sizeof line, "driver options %llx\n", (unsigned long long)driver) : 0;
    if (dl && m + dl < n) { memcpy(b + m, line, dl + 1); m += dl; }
    if (pre_layout_on() && m + sizeof own <= n) { memcpy(b + m, own, sizeof own); m += sizeof own - 1; }
    if (vka_vs_base && m + sizeof pt_pixel_first <= n) { memcpy(b + m, pt_pixel_first, sizeof pt_pixel_first); m += sizeof pt_pixel_first - 1; }
    if (vka_free_parts && m + sizeof pt_free <= n) { memcpy(b + m, pt_free, sizeof pt_free); m += sizeof pt_free - 1; }
    if (vka_large_last && m + sizeof pt_large <= n) { memcpy(b + m, pt_large, sizeof pt_large); m += sizeof pt_large - 1; }
    if (V.raw_pages && m + sizeof pt_pages <= n) { memcpy(b + m, pt_pages, sizeof pt_pages); m += sizeof pt_pages - 1; }
    if (V.paired_fs && m + sizeof pt_pair_mode <= n) { memcpy(b + m, pt_pair_mode, sizeof pt_pair_mode); m += sizeof pt_pair_mode - 1; }
    // The same: rules of the build that are on without their switch (set, a switch is a line above)
    const struct { const char *key, *line; int on; } rule[] = {{"DM_VK_FS_NAN_ZERO", "colours under alpha 0 finite\n", 1},
        {"DM_VK_LOW_BITS", "integer results from constants\n", 1}, {"DM_VK_LOAD_SINK", "memory reads next to their uses\n", vka_load_sink_on()},
        {"DM_VK_TBUF_DIRECT", "lists read in place\n", vka_tbuf_direct_on()}};
    for (size_t i = 0; i < sizeof rule / sizeof *rule; i++) {
        size_t k = strlen(rule[i].line);
        if (!getenv(rule[i].key) && m + k < n && rule[i].on) { memcpy(b + m, rule[i].line, k + 1); m += k; }
    }
    return m;
}
static int pt_set_same(char *made, size_t nm, char *now, size_t nn) {
    char path[1120]; snprintf(path, sizeof path, "%s.parts.set", g_pc_path); made[0] = 0;
    pt_set_now(now, nn);
    FILE *f = fopen(path, "r"); if (f) { made[fread(made, 1, nm - 1, f)] = 0; fclose(f); }
    return !strcmp(made, now);
}
static int pt_set_save(void) {
    char path[1120], now[2048]; snprintf(path, sizeof path, "%s.parts.set", g_pc_path);
    return vka_cache_replace(path, now, pt_set_now(now, sizeof now));
}
// Checkpoints name both the part and its stored bytes. A stop can lose a replacement
// index record but leave its checkpoint and an older part with the same ID. The
// stored checksum survives compaction, which changes offsets and record numbers.
typedef struct { uint64_t id, sum; } pt_attempt;
uint8_t *g_pt_tried;
static int g_pt_tfd = -1;
static uint32_t pt_tried_open(int renew) {   // the parts known; again after pt_compact, which numbers the records anew
    char path[1120], now[2051], was[2051]; pt_attempt a[256]; ssize_t r; uint32_t n = 0;
    now[0] = 1;   // format with checksums (older files start with the settings text)
    size_t m = 1 + pt_set_now(now + 1, sizeof now - 3);
    if (renew) now[m++] = '2';   // the old pass could have checked another sample mode under this id
    now[m++] = 0;   // (its end: settings that only begin the same are others)
    snprintf(path, sizeof path, "%s.parts.tried", g_pc_path); free(g_pt_tried); g_pt_tried = calloc(g_pt_n + 1u, 1);
    if (g_pt_tfd >= 0) vka_cache_io(close(g_pt_tfd));
    g_pt_tfd = vka_cache_io(open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644));
    if (g_pt_tfd < 0 || !g_pt_tried) { if (g_pt_tfd >= 0) vka_cache_io(close(g_pt_tfd)); g_pt_tfd = -1; return 0; }   // (every part is tried, as without the file)
    off_t at = (off_t)m;
    if (pread(g_pt_tfd, was, m, 0) != (ssize_t)m || memcmp(was, now, m)) {
        if (vka_cache_io(ftruncate(g_pt_tfd, 0)) || !pt_write(g_pt_tfd, now, m, 0)) { vka_cache_io(close(g_pt_tfd)); g_pt_tfd = -1; unlink(path); return 0; }
    }
    else while ((r = pread(g_pt_tfd, a, sizeof a, at)) >= (ssize_t)sizeof *a) {
        size_t count = (size_t)r / sizeof *a;
        for (size_t i = 0; i < count; i++) {
            uint32_t s = *pt_find(a[i].id);
            if (s && !g_pt_tried[s - 1] && g_pt[s - 1].sum == a[i].sum) { g_pt_tried[s - 1] = 1; n++; }
        }
        at += (off_t)(count * sizeof *a);
    }
    lseek(g_pt_tfd, at, SEEK_SET);   // (over a checkpoint a stop cut short)
    return n;
}
static void pt_tried(const ptrec *r) {
    const pt_attempt a = {r->id, r->sum};
    pthread_mutex_lock(&g_pt_mu);
    if (g_pt_tfd >= 0 && !pt_write(g_pt_tfd, &a, sizeof a, -1)) { vka_cache_io(close(g_pt_tfd)); g_pt_tfd = -1; }
    pthread_mutex_unlock(&g_pt_mu);
}
// Two stored names may select identical code (for instance, two sets of target formats retyped by the same masks).
// Append the second index record only, pointing at the first blob. The workers have all stopped.
static int pt_alias(ptrec *to, const ptrec *from) {
    if (!from->check || (!from->len && to->len)) return 1;   // full, or a refusal cannot replace stored bytes
    ptrec w = *from; w.id = to->id;
    if (to->check == pt_check(&w)) return 1;
    if (!pt_index(to, w)) return 0;
    pt_tried(to); return 1;
}
static void pt_tried_close(int discard) {
    char path[1120]; snprintf(path, sizeof path, "%s.parts.tried", g_pc_path);
    if (g_pt_tfd >= 0 && !discard && vka_cache_io(fsync(g_pt_tfd))) discard = 1;
    if (g_pt_tfd >= 0 && vka_cache_io(close(g_pt_tfd))) discard = 1;
    g_pt_tfd = -1; free(g_pt_tried); g_pt_tried = NULL;
    if (discard) unlink(path);
}
static void pt_line(char *s) { for (; *s; s++) if (*s == '\n') *s = s[1] ? ' ' : 0; }   // a switch a line, as one line
static int pt_progress(uint32_t done, uint32_t n, uint32_t skipped);
static int pt_batch_result(int failed, int oom, uint32_t total, uint32_t left) {
    if (failed) return -3;
    // The other workers can finish and save parts after one allocation failed.
    if (oom) VLOG("prepare limit: phase=parts reason=allocation object=pipeline-state");
    if (left) pt_progress(total - left, total, 0);
    return oom ? 1 : 0;
}

static int pt_full(void) { uint64_t mb = (uint32_t)VKA_ENV("DM_VK_PARTS_MB", PT_MB); return mb && g_pt_end >> 20 >= mb; }   // the store at its own size
static int pt_room(void) {   // the store under its size and the disk not nearly full
    struct statvfs v;
    return !pt_full() && !fstatvfs(g_pt_fd, &v) && (uint64_t)v.f_bavail * v.f_frsize >> 20 > PT_FREE_MB;
}
static void pt_open_play(void) {
    char made[2048], now[2048];
    const char *base = getenv("DM_VK_IMPORT_PROGRESS"); char path[1100]; unsigned done = 0, all = 0, left = 0; FILE *f = NULL;
    if (!parts_on()) return;
    if (base && snprintf(path, sizeof path, "%s.parts", base) < (int)sizeof path) f = fopen(path, "r");
    int read = f && fscanf(f, "1 %*x %u %u %u", &done, &all, &left) >= 2 && all; if (f) fclose(f);
    int opened = pt_open(0);
    if (opened < 0) return;   // no memory for the index: leave the completed record alone
    if (!opened || !g_pt_n) {   // (the files are gone: a record that says they were made would keep them from being made again)
        if (read && done >= all && left < all) { VRED("shader parts made before play: the store is empty, though its record says %u. The next preparation makes them again", all - left); pt_progress(0, all, 0); }
        return;
    }
    const int typed = vka_pass_typed(TYPED_PLAY), same = pt_set_same(made, sizeof made, now, sizeof now);
    if (same && typed) return;
    // A full store keeps its old .set until the replacements fit. Reopening that completed pass
    // on every start would ask Home to repeat the same skips after every play.
    if (!same && read && done == all && left && !pt_room()) return;
    pt_line(made); pt_line(now);
    if (same) VLOG("shader parts before play: this game was prepared without whole-number textures: the pass after this play makes the missing ones");
    else VRED("shader parts made before play: with other settings than this start's, so some are not found and are compiled during play. Made with: %s. Now: %s. The next preparation makes those again",
         made[0] ? made : "none", now[0] ? now : "none");
    // The record goes back to 0 of what the pass had (all its parts, which the store may not hold); one a pass has opened already says how far that pass is, and stays
    if (same) { if (!read || done >= all) pt_progress(read ? all : g_pt_n, (read ? all : g_pt_n) + 1, left); }   // (one step open: the pass counts what there is)
    else if (!read) pt_progress(0, g_pt_n, 0); else if (done >= all) pt_progress(0, all, 0);
}
static VkPipelineCache pt_cache(const ptrec *r) {   // the driver's cache of one stored part, VK_NULL_HANDLE when the blob is damaged
    uint8_t *z = malloc(r->len), *b = malloc(r->raw); uLongf raw = r->raw; VkPipelineCache c = VK_NULL_HANDLE; uint64_t t0 = now_ns();
    if (z && b && pread(g_pt_fd, z, r->len, (off_t)r->off) == (ssize_t)r->len && vka_pw_fnv(z, r->len, VKA_PW_FNV0) == r->sum && uncompress(b, &raw, z, r->len) == Z_OK && raw == r->raw) {
        VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = raw, .pInitialData = b};
        atomic_fetch_add(&g_pt_read_ns, now_ns() - t0);
        if (vk.vkCreatePipelineCache(V.dev, &ci, NULL, &c) != VK_SUCCESS) c = VK_NULL_HANDLE;
    }
    free(z); free(b);
    return c;
}

// The shader parts of P that are not made yet, from the store: 1 = both are there (in the part maps, as any other), 0 = not stored, of another state, or damaged; nothing is
// ever compiled here. frame: on the frame path, where the loads of one 16 ms window stop after DM_VK_PARTS_FRAME_MS (live, 8; 2 until 2026-12-26: Mario Kart World's first play then left out 181 draws of 98
// pipelines, 27 ms of work in all); the draws past that take the background thread, which loads theirs
static pthread_once_t g_pt_open = PTHREAD_ONCE_INIT;
// A cheap filter for loading ahead. Check possible names without building modules here.
// parts_load looks up the exact one picked by the ensuing pstate_fill.
int parts_has(vka_shader *const sh[VKA_NSTAGE], uint64_t id, const vka_gkey *k) {
    if (!parts_on()) return 0;
    pthread_once(&g_pt_open, pt_open_play);
    if (!g_pt_n || !sh[1]->chash) return 0;
    uint8_t possible = vkpt_twins(k->samples > 1, 2, k->a2c & 1, k->alpha_func);
    for (uint8_t i = 0; i <= possible; i++) if (!(i & ~possible)) {
        uint32_t slot = *pt_find(pt_id(sh, id, k, 1, i));
        if (slot && g_pt[slot - 1].len) return 1;
    }
    return 0;
}
int parts_load(pstate *P, const vka_gkey *k, gpl_parts *G, int frame) {
    static uint64_t window, spent;   // (the frame path is one thread)
    if (!parts_on() || !P->sh[0]) return 0;
    pthread_once(&g_pt_open, pt_open_play);
    if (!g_pt_n) return 0;
    const ptrec *r[2] = {0}; int have = gpl_made(G), n = 0;
    for (int i = 0; i < 2; i++) if (P->sh[i] && !(have >> i & 1)) {   // (depth only: no pixel shader, its part is the driver's own empty one)
        const vka_shader *s = P->sh[i]; uint32_t slot = s->chash ? *pt_find(pt_name(P, k, G, i)) : 0;
        if (slot && g_pt[slot - 1].len) { r[i] = &g_pt[slot - 1]; n++; }
        else if (frame) { atomic_fetch_add(&g_late[LATE_ABSENT], 1); return 0; }   // (one part must be compiled: the background thread takes the other from here)
    }
    if (!n && (have == 3 || P->sh[1] || !(have & 1))) return have == 3;   // (3: another thread made both since the caller asked)
    if (n) la_start();
    uint64_t t0 = now_ns();
    if (frame) { if (t0 - window > PT_WINDOW_NS) { window = t0; spent = 0; } if (spent > (uint64_t)VKA_ENV("DM_VK_PARTS_FRAME_MS", 8) * 1000000) { atomic_fetch_add(&g_late[LATE_TIME], 1); return 0; } }
    int ok = 0, bad = 0; const ptrec *at[2] = {r[0], r[1]};
    do {   // the newest bytes, then those other settings made: a start right after one was switched back has the older ones before the next pass names them again
        for (int i = 0; i < 2; i++) if (at[i]) {
            if ((t_part_pc[i] = pt_cache(at[i]))) t_part_raw[i] = at[i]->raw;
            else bad = 1;
        }
        if (!(frame && bad)) { VkPipeline part[2]; uint32_t np = 0; ok = gpl_shader_parts(P, G, part, &np, PART_CACHED); }
        for (int i = 0; i < 2; i++) {
            if (t_part_pc[i]) vk.vkDestroyPipelineCache(V.dev, t_part_pc[i], NULL);
            t_part_pc[i] = VK_NULL_HANDLE; t_part_raw[i] = 0;
            uint32_t b = at[i] && !(gpl_made(G) >> i & 1) ? pt_before((uint32_t)(at[i] - g_pt) + 1) : 0; at[i] = b ? &g_pt[b - 1] : NULL;
        }
    } while (!ok && !bad && (at[0] || at[1]));
    // An older store may have only the matching pixel part for a program with more stages.
    int pixel = !ok && !bad && !r[0] && r[1] && (P->sh[2] || P->sh[3] || P->sh[4]) && (gpl_made(G) & 2);
    atomic_fetch_add(ok || pixel ? &g_pt_loads : bad ? &g_pt_bad : &g_pt_other, 1);
    uint64_t ns = now_ns() - t0, m = atomic_load(&g_pt_max);
    if (frame) { spent += ns; if (!ok) atomic_fetch_add(&g_late[LATE_OTHER], 1); }
    atomic_fetch_add(&g_pt_ns, ns);
    while (ns > m && !atomic_compare_exchange_weak(&g_pt_max, &m, ns)) {}
    return ok;
}
// The link waits for a busy part anyway. Do it while the stored cache is open, so a miss in
// the other thread's cache cannot force a compile here. Then name what is still missing.
static _Atomic uint32_t g_pt_absent;
void parts_for_link(pstate *P, const vka_gkey *k, gpl_parts *G) {
    enum { LINES = 200 };
    int wait = t_part_wait;
    t_part_wait = PART_WAIT_STORED;
    parts_load(P, k, G, 0); t_part_wait = wait;
    if (!g_pt_n || (g_pre_adapt & A_COMBINED)) return;
    const int have = gpl_made(G);
    for (int i = 0; i < 2; i++) if (P->sh[i] && !(have >> i & 1)) {
        const vka_shader *s = P->sh[i]; const uint32_t slot = s->chash ? *pt_find(pt_name(P, k, G, i)) : 0; char t[256]; size_t o = 0; t[0] = 0;
        if (atomic_fetch_add(&g_pt_absent, 1) >= LINES) continue;
        const struct { const char *name; uint64_t v; } w[] = {{"samples", i && k->samples != 1 ? k->samples : 0}, {"alpha to coverage", i ? k->a2c : 0}, {"variant", i ? k->fs_variant : 0}, {"alpha test", i ? k->alpha_func : 0},
            {"samples off", i ? k->disabled_samples : 0}, {"uint textures", k->tex_u[i ? 4 : 0]}, {"sint textures", k->tex_s[i ? 4 : 0]}, {"uint inputs", i ? 0 : k->vin_u}, {"sint inputs", i ? 0 : k->vin_s},
            {"raster", i ? 0 : k->raster_flags}, {"polygon mode", i ? 0 : k->poly_mode}, {"geometry claim", i ? 0 : k->gs_fx}, {"other stages", (uint64_t)(P->sh[2] || P->sh[3] || P->sh[4])}};
        for (size_t q = 0; q < sizeof w / sizeof *w; q++) if (w[q].v && o < sizeof t) o += (size_t)snprintf(t + o, sizeof t - o, ", %s %#llx", w[q].name, (unsigned long long)w[q].v);
        VLOGQ(pso, "shader part not prepared: %s %016llx (%s)%s", i ? "pixel" : "vertex", (unsigned long long)s->key, !slot ? "not in the store" : !g_pt[slot - 1].len ? "the driver made none" : "stored, but in another state or damaged", t[0] ? t : ", plain state");
    }
}
uint64_t parts_bytes(void) { return atomic_load(&g_pt_raw); }   // loaded and not given back (parts_freed)
void parts_kept(uint64_t raw) { atomic_fetch_add(&g_pt_raw, raw); }
void parts_freed(uint64_t raw) { atomic_fetch_sub(&g_pt_raw, raw); }
int parts_line(char *out, size_t n) {
    uint64_t l = atomic_load(&g_pt_loads), o = atomic_load(&g_pt_other), b = atomic_load(&g_pt_bad), all = l + o + b;
    return all ? snprintf(out, n, ", shader parts store (DM_VK_PARTS): %llu loaded, %llu of another state, %llu damaged, %.2f ms each (%.2f of it read and unpacked), longest %.2f, %u not prepared; draws left to the background: %u over the frame's loading time, %u not stored, %u of another state, damaged or being made, %u after a slow try", (unsigned long long)l, (unsigned long long)o,
                          (unsigned long long)b, atomic_load(&g_pt_ns) / 1e6 / all, atomic_load(&g_pt_read_ns) / 1e6 / all, atomic_load(&g_pt_max) / 1e6, atomic_load(&g_pt_absent),
                          atomic_load(&g_late[LATE_TIME]), atomic_load(&g_late[LATE_ABSENT]), atomic_load(&g_late[LATE_OTHER]), atomic_load(&g_late[LATE_PROBE])) : 0;
}

// ---- The pass ----
int pt_pair(const ptpair *p, vka_shader *sh[VKA_NSTAGE], vka_layout *lay) {   // a mesh shader drawn through compute gives the vertex shader of its output
    sh[0] = vka_shader_by_key(p->vs); sh[1] = p->fs ? vka_shader_by_key(p->fs) : NULL;
    if (p->fs && (!sh[1] || !sh[1]->chash || vka_nvn_stage(sh[1]->e->stage) != 1)) return 0;
    if (p->extra) {
        const uint64_t *key = g_pt_stage[p->extra].key;
        if (!sh[0] || sh[0]->e->stage != DMSH_VK_STAGE_VS || vka_tf_shader(sh[0]) || (key[1] && !key[2]) || (key[2] && !VKA_ENV("DM_VK_TESS", 1))) return 0;
        for (int i = 0; i < 3; i++) if (key[i]) {
            if (vka_pso_prep_skip(key[i])) return 0;
            vka_shader *s = sh[i + 2] = vka_shader_by_key(key[i]);
            if (!s || !s->chash || vka_nvn_stage(s->e->stage) != i + 2 || vka_tf_shader(s) || s->gs_fx) return 0;
        }
        if (p->vertices && !(sh[2] = vka_shader_gs_input(sh[2], p->vertices))) return 0;
    }
    if (sh[0] && V.memu && sh[0]->e->stage == DMSH_VK_STAGE_MS) sh[0] = vka_memu_vs_for(vka_memu_vs_of(sh[0], 0), sh[1]);
    return sh[0] && sh[0]->chash && vka_nvn_stage(sh[0]->e->stage) == 0 && vka_layout_of(sh, 0, lay);
}
// A shared partner can supply the layout for thousands of jobs. PART_STORE only submits
// stages with a cache of their own, including a stored part that may need a rebuild.
static int pt_alone(const ptjob *j) {
    return (j->need[0] && vka_pso_prep_heavy(j->p.vs)) || (j->need[1] && vka_pso_prep_heavy(j->p.fs));
}
static int pt_larger(const void *a, const void *b) { uint32_t x = ((const ptjob *)a)->bytes, y = ((const ptjob *)b)->bytes; return (x < y) - (x > y); }
// Workers take the pairs one after the other. The crash record on disk names all that are being made and the next ones, and is written again before they run out, so no worker waits
// for the slowest of a group or for the storage. mu holds next, open (the first pair the record does not name), noting (a worker writes the record) and at (the pair of each worker, -1 none)
typedef struct { ptjob *p; int n, alone, next, open, noting, stop, at[VKPG_CAP_MAX]; pthread_mutex_t mu; pthread_cond_t cv; _Atomic int id, made, none, failed, kept, oom, twins; _Atomic uint64_t busy, drv; } pt_group;   // kept: stored parts tried that still fit; busy, drv: ns in pt_one, and of those in the driver
// The driver's cache of a part just made into its record: 1 stored, -1 not written
static int pt_store(ptrec *r, VkPipelineCache c, int made) {
    if (!made && r->check && r->len) return 1;   // a refusal during renewal must not hide the working entry
    uint8_t *b = NULL, *z = NULL; size_t raw = 0; uLongf len = 0;
    if (made && vk.vkGetPipelineCacheData(V.dev, c, &raw, NULL) == VK_SUCCESS && raw && (b = malloc(raw)) && vk.vkGetPipelineCacheData(V.dev, c, &raw, b) == VK_SUCCESS
        && (z = malloc(compressBound(raw)))) { len = compressBound(raw); if (compress2(z, &len, b, raw, Z_BEST_SPEED) != Z_OK) len = 0; }
    int ok = (!made || len) && pt_put(r, z, (uint32_t)len, (uint32_t)raw);
    free(b); free(z);
    return ok ? 1 : -1;
}
// Store the twins the driver made with a plain part. Those it did not are left in again.
static void pt_twins_store(const uint32_t twin[2], pt_twin tw[2], int plain, pt_group *g, uint32_t again[2]) {
    t_part_twin = NULL;
    for (int i = 0; i < 2; i++) if (twin[i]) {
        ptrec *rec = &g_pt[twin[i] - 1]; const int r = plain && tw[i].made ? pt_store(rec, tw[i].t.cache, 1) : 0;
        if (r > 0) { pt_tried(rec); atomic_fetch_add(&g->made, 1); atomic_fetch_add(&g->twins, 1); }
        else if (r < 0) atomic_fetch_add(&g->failed, 1);
        else again[i] = twin[i];
        if (tw[i].t.cache) vk.vkDestroyPipelineCache(V.dev, tw[i].t.cache, NULL);
        pstate_free(tw[i].P);
    }
}
// The stored bytes of these parts in the driver, compiling nothing, the newest first, then those other settings made. One that fits is taken out of need
static void pt_try(ptrec *need[2], pstate *P, gpl_parts *G, pt_group *g) {
    uint32_t at[2];
    for (int q = 0; q < 2; q++) at[q] = need[q] ? (uint32_t)(need[q] - g_pt) + 1 : 0;
    while (at[0] || at[1]) {
        VkPipeline part[2] = {0}; uint32_t np = 0;
        for (int q = 0; q < 2; q++) {
            while (at[q] && !g_pt[at[q] - 1].len) at[q] = pt_before(at[q]);
            t_part_pc[q] = at[q] ? pt_cache(&g_pt[at[q] - 1]) : VK_NULL_HANDLE;
        }
        if (t_part_pc[0] || t_part_pc[1]) { t_part_try = 1; gpl_shader_parts(P, G, part, &np, PART_STORE); t_part_try = 0; }
        for (int q = 0; q < 2; q++) if (at[q]) {
            const ptrec *r = &g_pt[at[q] - 1];
            if (t_part_pc[q]) vk.vkDestroyPipelineCache(V.dev, t_part_pc[q], NULL);
            t_part_pc[q] = VK_NULL_HANDLE;
            if (!part[q]) { at[q] = pt_before(at[q]); continue; }
            int saved = 1;
            if (!need[q]->check || r != need[q]) { pthread_mutex_lock(&g_pt_mu); saved = pt_index(need[q], *r); pthread_mutex_unlock(&g_pt_mu); }
            if (saved) { atomic_fetch_add(&g->kept, 1); pt_tried(need[q]); }
            else atomic_fetch_add(&g->failed, 1);
            need[q] = NULL; at[q] = 0;
        }
    }
}
static void pt_one(const ptjob *j, pt_group *g) {
    uint64_t t0 = now_ns(), t1;
    vka_shader *sh[VKA_NSTAGE] = {0}; vka_layout lay; vka_gkey k; int ok = pt_pair(&j->p, sh, &lay);
    if (ok) pt_state(&j->form, sh, &k);
    t_part_alone = g->alone;
    uint32_t again[2] = {0};   // twins the driver did not make
    {
        ptrec *need[2] = {0}; VkPipeline part[2] = {0}; uint32_t np = 0; VkPipelineCacheCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        for (int i = 0; i < 2; i++) if (j->need[i]) need[i] = &g_pt[j->need[i] - 1];
        pstate *P = calloc(1, sizeof *P);
        if (!P) { atomic_store(&g->oom, 1); return; }
        unsigned parts = (need[0] ? 1u : 0u) | (need[1] ? 2u : 0u);
        gpl_parts G; int filled = ok && pstate_fill_parts(P, sh, &lay, &k, parts);
        if (filled) gpl_keys(P, &k, &G);
        if (j->p.extra && filled) for (int i = 0; i < 2; i++) if (need[i] && need[i]->id != pt_name(P, &k, &G, i)) {
            VLOG("shader parts before play: a program's module changed since the plan: its parts are left to play"); filled = 0;   // never store a different module under the planned name
        }
        // Stored with other settings, or the first pass with distinct sample modes. A copied blob (len but no check)
        // is tried without compiling under the new name. A hit needs just the index record.
        if (filled) pt_try(need, P, &G, g);
        for (int q = 0; q < 2; q++) if (need[q] && vk.vkCreatePipelineCache(V.dev, &ci, NULL, &t_part_pc[q]) != VK_SUCCESS) { t_part_pc[q] = VK_NULL_HANDLE; atomic_fetch_add(&g->failed, 1); need[q] = NULL; }
        pt_twin tw[2] = {0}; const uint32_t none[2] = {0}, *twin = j->form.kind == PT_PLAIN ? j->form.twin : none;
        if (filled && need[1]) pt_twins_begin(tw, twin, sh, &lay, &G);
        t1 = now_ns();
        if (filled && (need[0] || need[1])) gpl_shader_parts(P, &G, part, &np, PART_STORE);
        atomic_fetch_add(&g->drv, now_ns() - t1);
        pt_twins_store(twin, tw, part[1] != VK_NULL_HANDLE, g, again);
        pstate_free(P);
        for (int q = 0; q < 2; q++) if (need[q]) {
            int r = pt_store(need[q], t_part_pc[q], part[q] != VK_NULL_HANDLE);
            if (r > 0) pt_tried(need[q]);
            atomic_fetch_add(r < 0 ? &g->failed : part[q] ? &g->made : &g->none, 1);
            vk.vkDestroyPipelineCache(V.dev, t_part_pc[q], NULL); t_part_pc[q] = VK_NULL_HANDLE;
        }
    }
    atomic_fetch_add(&g->busy, now_ns() - t0);
    for (int i = 0; i < 2; i++) if (again[i]) pt_one(&(ptjob){.p = j->p, .form = pt_twin_form(sh[1], i), .need = {0, again[i]}, .bytes = j->bytes}, g);
}
static int pt_take(pt_group *g, int w) {   // worker w's next pair, -1 = no more
    int i = -1;
    pthread_mutex_lock(&g->mu); g->at[w] = -1;
    while (!g->stop && !vka_cache_full && !atomic_load(&g->failed) && !atomic_load(&g->oom) && g->next < g->n) {
        if (!g->noting && g->open < g->n && g->open - g->next < PT_AHEAD) {
            uint64_t keys[VKPB_MAX]; int nkey = 0, end = g->n - g->next < PT_OPEN ? g->n : g->next + PT_OPEN;
            for (int k = 0; k < VKPG_CAP_MAX; k++) if (g->at[k] >= 0) { keys[nkey++] = g->p[g->at[k]].p.vs; keys[nkey++] = g->p[g->at[k]].p.fs; }
            qsort(g->p + g->open, (size_t)(end - g->open), sizeof *g->p, pt_larger);   // (only those no record names yet: the others are being taken) the longest first: one begun last keeps the others waiting at the end (96 pairs of Ocarina of Time: a fifth of the time)
            for (int k = g->next; k < end; k++) { keys[nkey++] = g->p[k].p.vs; keys[nkey++] = g->p[k].p.fs; }
            g->noting = 1; pthread_mutex_unlock(&g->mu);
            if (!g->alone) vka_pso_prep_begin(keys, nkey);   // (the others go on with the pairs of the last record, which this one names too)
            pthread_mutex_lock(&g->mu); g->noting = 0; g->open = end; pthread_cond_broadcast(&g->cv);
        } else if (g->next < g->open) { i = g->at[w] = g->next++; break; }
        else pthread_cond_wait(&g->cv, &g->mu);
    }
    pthread_mutex_unlock(&g->mu);
    return i;
}
static void *pt_main(void *a) {
    pt_group *g = a; int w = atomic_fetch_add(&g->id, 1); vka_fp_host("vk-parts");
    for (int i; (i = pt_take(g, w)) >= 0;) pt_one(&g->p[i], g);
    return NULL;
}
static uint64_t pt_cpu_ns(void) { struct timespec t; return clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) ? 0 : (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int pt_cores(void) {   // the cores Android lets this process use
#ifdef __BIONIC__
    cpu_set_t c; if (!sched_getaffinity(0, sizeof c, &c)) return CPU_COUNT(&c);
#endif
    return 0;
}
// Workers now, 0 = stop here and go on in a new process. The boot hold's rule, not the compute pass's (one compile at a time on Turnip): no game runs, so nothing is submitted
// that could lose the device, and a hold's 4,335 pipelines took 8.6 minutes on four compiles where one took about 40 (the Thor, 2026-11-29; vka_pso.c gate_cap)
static int pt_slots(int limit, int report_stop) {
    int max = 0, maps = plat_maps_count(&max); uint64_t mb = mem_avail_mb();
    int reserve = VKA_ENV("DM_VK_PREWARM_MEM_MB", vkpg_import_reserve(vka_mem_total() >> 20));
    // Unlike compute, this pass can proceed with unknown memory or map counts.
    const char *reason;
    if (limit <= 0) reason = "worker-limit";
    else if (max > 0 && maps >= max / 2) reason = "maps-limit";
    else if (mb && mb < (uint32_t)reserve) reason = "memory-reserve";
    else return vkpg_slots(mb, maps, maps >= max / 4 ? max : 0, limit);   // (as vkpg_import_slots: five compiles of Requiem's largest shaders held 5,900 maps together)
    if (report_stop) prep_limit("parts", reason, limit, mb, reserve, maps, max);
    return 0;
}
static int pt_progress(uint32_t done, uint32_t n, uint32_t skipped) { return pass_progress("parts", done, n, skipped); }   // (a full store counts as done, with the rest as skipped)
// The app already checks the store after an update (Job.gpuPassOf). Play never needs to read or write this note.
// Keep "1" for the old pass. For a mixed store remember the names, not just their count.
static uint64_t pt_forms_done(uint64_t save) {
    const char *base = getenv("DM_VK_IMPORT_PROGRESS"); char path[1100], line[20], end; unsigned long long id;
    if (!base || !*base || snprintf(path, sizeof path, "%s.parts.forms", base) >= (int)sizeof path) return 2;
    if (save) return vka_cache_replace(path, line, (size_t)snprintf(line, sizeof line, "%llx\n", (unsigned long long)save));
    FILE *f = fopen(path, "r"); if (!f) return 0;
    int ok = fscanf(f, "%16llx%c", &id, &end) == 2 && (id == 1 || id == 2 || id >> 63) && end == '\n' && fgetc(f) == EOF && !ferror(f);
    fclose(f); return ok ? id : 0;
}
// Beside that record while the disk, not the store's own size, left parts out: the app runs the pass again once there is room (ComputeProgress.partsRoom)
static int pt_short(int on) {
    const char *base = getenv("DM_VK_IMPORT_PROGRESS"); char path[1100];
    if (!base) return 1;
    if (snprintf(path, sizeof path, "%s.parts.short", base) >= (int)sizeof path) return 0;
    return on ? vka_cache_replace(path, "1\n", 2) : !unlink(path) || errno == ENOENT;
}
static int pt_offset(const void *a, const void *b) {
    uint64_t x = ((const ptrec *)a)->off, y = ((const ptrec *)b)->off;
    return (x > y) - (x < y);
}
// The blobs of parts no pair uses any more (an update changed their shaders) are let go once they are the larger half (a rewrite then costs less than it frees): the used ones into new files, the index last
static int pt_compact(const uint8_t *used, uint32_t more) {
    char path[1100], ix[1120], np[1120], ni[1140]; vkpt_hdr h; uint32_t n = 0; uint64_t end = 0; uint8_t *b = NULL; int ok = 1;
    snprintf(path, sizeof path, "%s.parts", g_pc_path); snprintf(ix, sizeof ix, "%s.idx", path); snprintf(np, sizeof np, "%s.new", path); snprintf(ni, sizeof ni, "%s.new", ix);
    int fd = vka_cache_io(open(np, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
    ptrec *r = calloc(g_pt_n + 1, sizeof *r);
    for (uint32_t i = 0; r && i < g_pt_n; i++) if (used[i]) r[n++] = g_pt[i];
    // Read in file order. An alias gets the new offset of its neighbour, never a second copy of the blob.
    if (n > 1) qsort(r, n, sizeof *r, pt_offset);
    uint64_t last = UINT64_MAX;
    for (uint32_t i = 0; fd >= 0 && ok && i < n; i++) {
        uint32_t len = r[i].len;
        if (len && r[i].off == last) r[i].off = end - len;
        else {
            if (len) {
                last = r[i].off;
                uint8_t *q = realloc(b, len); if (!q) { ok = 0; break; } b = q;
                ok = pread(g_pt_fd, b, len, (off_t)last) == (ssize_t)len && pt_write(fd, b, len, (off_t)end);
            }
            r[i].off = end; end += len;
        }
        r[i].check = pt_check(&r[i]);
    }
    ok = ok && r && fd >= 0 && !vka_cache_io(fsync(fd)); free(b); if (fd >= 0 && vka_cache_io(close(fd))) ok = 0;
    pt_header(&h);
    if (ok) ok = (fd = vka_cache_io(open(ni, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644))) >= 0;
    if (ok) {
        ok = pt_write(fd, &h, sizeof h, 0) && pt_write(fd, r, n * sizeof *r, sizeof h) && !vka_cache_io(fsync(fd));
        if (vka_cache_io(close(fd))) ok = 0;
    }
    free(r);
    if (!ok) { unlink(np); unlink(ni); return pt_open(more); }   // (no room: the store stays as it is)
    VLOG("shader parts before play: %u of %u stored parts are still used: %llu of %llu MiB kept", n, g_pt_n, (unsigned long long)(end >> 20), (unsigned long long)(g_pt_end >> 20));
    char old[1140]; snprintf(old, sizeof old, "%s.old", ix);
    pt_close();
    if (vka_cache_io(rename(ix, old))) { unlink(np); unlink(ni); }
    else if (!vka_cache_io(rename(np, path)) && !vka_cache_io(rename(ni, ix))) unlink(old);
    // On either failure pt_open_index opens the matching pair.
    return pt_open(more);
}
// 0 = all there is to make is made (or the store is full), 1 = the memory or map limit: go on in a new process, -3 = not saved, -ENOSPC = wait for space
__attribute__((visibility("default"))) int nxhost_vk_prepare_parts(int (*limit)(void *), void *arg) {
    if (!parts_on()) return 0;
    vka_fp_host("vk-import"); vka_importing = 1;
    if (!vka_init()) return -1;
    pc_open();
    if (g_unf_blocked) return vka_cache_result(-3);   // (every shader counts as held back then, so no stored part would seem used)
    vka_pass_typed(TYPED_PASS);
    pt_layouts();
    ptpair *all = NULL; uint32_t n = pt_pairs(&all), todo = 0, at = 0, total = 0, left = 0, made = 0, none = 0, twins = 0, full = 0; int rc = 0, last = 0;
    if (n == UINT32_MAX) { VLOG("prepare limit: phase=parts reason=allocation object=pairs"); free(all); return 1; }
    int opened = (n || g_pw_load_n || pt_stage_list(NULL)) && gpl_on() && !g_pre_adapt ? pt_open(1) : 0;
    if (vka_cache_full) { free(all); return -ENOSPC; }
    if (opened < 0) { VLOG("prepare limit: phase=parts reason=allocation object=index"); free(all); return 1; }
    if (!opened) { VLOGQ(pso, "shader parts before play: none (%u pairs in the game's list, pipeline libraries %s)", n, gpl_on() ? "on" : "off"); free(all); return vka_cache_result(pt_progress(0, 0, 0) ? 0 : -3); }
    pt_short(0);
    uint64_t t0 = now_ns(), noted = t0; uint32_t kept = 0;
    char set[2048], set_now[2048]; int same = pt_set_same(set, sizeof set, set_now, sizeof set_now), retry = g_pt_n && !same;
    // A game can still play with the old layout and lookup mode during preparation.
    // Keep both sets of names until the new settings are published.
    const int page_change = retry && !strstr(set, pt_pages) != !V.raw_pages;
    const int older = page_change || (retry && (!strstr(set, pt_free) != !vka_free_parts || !strstr(set, pt_large) != !vka_large_last));
    // An empty store has no old ids, even if this process stops halfway through its first pass.
    if (!g_pt_n && (!pt_set_save() || !pt_forms_done(1))) { free(all); return vka_cache_result(-3); }
    if (retry) { pt_line(set); pt_line(set_now); VLOG("shader parts before play: the %u stored ones were made with other settings (%s; now %s): each is tried in the driver, those that no longer fit are made again", g_pt_n, set[0] ? set : "none", set_now[0] ? set_now : "none"); }
    const uint32_t had = g_pt_n;   // (stored before this pass)
    const uint64_t forms = g_pt_n ? pt_forms_done(0) : 1; int renew = !forms;
    uint32_t tried = retry || renew ? pt_tried_open(renew) : 0;
    ptplan plan = {0}; uint8_t *seen = calloc(g_pt_n + 1, 1);
    g_pt_workers = pt_slots(limit(arg), 0);
    int planned = seen && pt_jobs(&plan, all, n, retry, renew, seen);
    uint64_t next = plan.staged ? plan.staged : 1;
    if (planned && forms != next) {
        plan.listed = 0;   // a missing, changed or truncated list cannot retire other parts
        for (uint32_t i = 0; i < had; i++) if (!seen[i] && *pt_find(g_pt[i].id) == i + 1) { next = 2; break; }
    }
    if (planned && !plan.total && had) {   // no usable pairs or recipes: nothing here proves the old store obsolete
        free(g_pt_stage); g_pt_stage = NULL; free(all); free(seen); pt_tried_close(0); return vka_cache_result(pt_progress(0, 0, 0) ? 0 : -3);
    }
    if (planned && plan.listed && !older && g_pt_end > 2 * plan.used && !renew) {   // (no part of any pair known: the list or the library is wrong, not the store)
        g_pt_n = atomic_load(&g_pt_disk); free(plan.job); free(plan.names); plan.job = NULL; plan.names = NULL;
        opened = pt_compact(seen, 1);
        if (opened <= 0) { free(all); free(seen); pt_tried_close(0); return vka_cache_result(opened < 0 ? 1 : -3); }
        if (retry) tried = pt_tried_open(renew);
        free(seen); seen = calloc(g_pt_n + 1, 1); planned = seen && pt_jobs(&plan, all, n, retry, renew, seen);
    }
    if (!planned || vka_cache_full || (!renew && forms != next && !pt_forms_done(next))) {
        free(g_pt_stage); g_pt_stage = NULL; free(all); free(plan.job); free(plan.names); free(seen); pt_tried_close(0); return vka_cache_result(planned ? -3 : 1);
    }
    ptjob *p = plan.job; todo = plan.n; total = plan.total; left = plan.left;
    uint32_t copies = renew || page_change ? pt_copies(&plan) : 0;
    if (tried) VLOG("shader parts before play: %u of them were tried or made by a pass that was stopped, which this one goes on with", tried);
    uint64_t start = g_pt_end;
    const uint32_t *c = plan.count;
    VLOG("shader parts before play: %u pairs use %u different parts, %u to make or try, %u recipes, plain %u, textures %u, recipe %u, uint %u, mixed %u, dual %u, centroid %u, late %u, both %u, vertex inputs %u, layouts' alpha test %u, of all these at another start %u, shared names %u (%.1f s to look)",
         n, total, left, plan.recipes, c[PT_PLAIN], c[PT_TEXTURE], c[PT_RECIPE], c[PT_UINT], c[PT_MIXED], c[PT_DUAL], c[PT_CENTROID], c[PT_LATE], c[PT_BOTH], c[PT_VIN], c[PT_ALPHA], plan.starts, plan.links, (now_ns() - t0) / 1e9);
    t0 = now_ns();
    if (left) pt_progress(total - left, total, 0);
    uint64_t held = 0, busy = 0, drv = 0, cpu = pt_cpu_ns();   // ns: the workers' time, and of it that of making parts, and of that the driver's
    while (at < todo && !rc && !vka_cache_full) {
        int slots = pt_slots(limit(arg), 1), nt = 0; pthread_t th[VKPG_CAP_MAX];
        if (!slots) { rc = 1; break; }
        if (!pt_room()) { full = left; VLOG("shader parts before play: the store is full or the disk nearly so (%llu MiB, DM_VK_PARTS_MB): %u parts are left to be made in play", (unsigned long long)(g_pt_end >> 20), full); break; }
        if (slots != last) { VLOGQ(pso, "shader parts before play: up to %d workers with %u parts left", slots, left); last = slots; }
        pt_group g = {.p = p + at, .n = 1, .alone = pt_alone(p + at), .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .id = 1};
        for (int i = 0; i < VKPG_CAP_MAX; i++) g.at[i] = -1;
        uint32_t end = at < copies ? copies : todo;
        // Keep the original order, then the plain stages, then the other forms, even after the longest-first sort.
        if (!g.alone) while (at + g.n < end && pt_order(p + at) == pt_order(p + at + g.n) && !pt_alone(p + at + g.n)) g.n++;
        uint64_t from = now_ns(), look = from;
        while (nt + 1 < slots && nt + 1 < g.n && !vka_compiler_thread(&th[nt], pt_main, &g)) nt++;
        // This thread works too, and looks each second whether the phone still allows as many workers: if not, the pairs begun are finished and the loop above decides
        #define PT_LEFT() (left - (uint32_t)(g.made + g.none + g.kept))
        for (int i; (i = pt_take(&g, 0)) >= 0;) {
            pt_one(&g.p[i], &g);
            uint64_t now = now_ns(); if (now - look < 1000000000ull) continue;
            look = now; uint32_t pending = PT_LEFT(); if (pending) pt_progress(total - pending, total, 0);
            if (now - noted > 30000000000ull) { noted = now; VLOGQ(pso, "shader parts before play: %u parts left, %.0f s, %llu MiB", PT_LEFT(), (noted - t0) / 1e9, (unsigned long long)((g_pt_end - start) >> 20)); }
            if (pt_slots(limit(arg), 0) != slots || !pt_room()) { pthread_mutex_lock(&g.mu); g.stop = 1; pthread_cond_broadcast(&g.cv); pthread_mutex_unlock(&g.mu); }
        }
        for (int i = 0; i < nt; i++) pthread_join(th[i], NULL);
        if (!g.alone) vka_pso_prep_end((uint64_t[2]){0}, 2);
        held += (now_ns() - from) * (uint64_t)(nt + 1); busy += g.busy; drv += g.drv;
        at += g.next; made += g.made; none += g.none; kept += g.kept; twins += g.twins; left -= g.made + g.none + g.kept;
        rc = pt_batch_result(g.failed, g.oom, total, left);
    }
    if (!rc) for (uint32_t i = 0; i < plan.links && !vka_cache_full; i++) {
        const ptname *l = &plan.names[i];
        // Until the old names have been checked, their bytes may belong to another sample mode.
        if (full && (renew || retry) && l->owner <= plan.had) continue;
        if ((l->slot > plan.had || !g_pt[l->slot - 1].len || retry || renew) && !pt_alias(&g_pt[l->slot - 1], &g_pt[l->owner - 1])) { rc = -3; break; }
    }
    free(plan.names);
    const int synced = pt_finish();
    if (!synced) rc = -3;
    rc = vka_cache_result(rc);
    if (held) VLOG("shader parts before play: of the workers' time %.0f %% in the driver, %.0f %% around it, %.0f %% waiting; %.0f of their %.0f s on a core (%d allowed)", 100.0 * drv / held, 100.0 * (busy - drv) / held, 100.0 * (held - busy) / held,
                   (pt_cpu_ns() - cpu) / 1e9, held / 1e9, pt_cores());
    double s = (now_ns() - t0) / 1e9;
    // Recipes alone can add parts but do not describe the whole library. Never reclaim from them alone.
    uint8_t *live = older && plan.listed && !rc ? malloc(g_pt_n + 1u) : NULL; uint64_t fresh = 0; struct statvfs v;   // (a store of another order: the parts of this one that are made)
    int pending = 0;
    if (live) for (uint32_t i = 0; i < g_pt_n; i++) {
        if ((live[i] = g_pt[i].check && (i >= had || seen[i]))) fresh += g_pt[i].len;
        // A copied fragment without an index record still needs the old name.
        // At the size limit keep the playable store until each copy has been tried.
        if (page_change && !g_pt[i].check && g_pt[i].len) pending = 1;
    }
    // Full with both orders in the store: the other one's parts go when the rest then fits (about their size less what is made), and the next process goes on. Else the game keeps its order
    const int trade = full && live && !pending && !fstatvfs(g_pt_fd, &v) && (uint64_t)v.f_bavail * v.f_frsize + fresh > (uint64_t)PT_FREE_MB << 20;
    int saved = !rc && retry && (!full || trade);
    if (saved && !pt_set_save()) { rc = -3; saved = 0; }
    // If a replacement did not reach disk, its ID could now match the old record.
    // Keep the stored parts and recheck their IDs on resume after a failed sync.
    if (!rc && !full && renew && !pt_forms_done(next)) rc = -3;
    pt_tried_close(!synced || (!rc && !full));
    if (!rc && !vka_cache_full && full && !pt_short(!pt_full())) { VRED("GPU preparation could not record why shader parts were skipped"); rc = -3; }
    if (retry || kept) VLOG("shader parts before play: %u stored parts still fit and stay", kept);
    if (V.twin_fs) VLOG("shader parts before play: %u whole-number texture forms came from the compile of their plain one", twins);
    uint64_t appended = g_pt_end - start;   // compaction can shrink the store below its initial size
    if (saved && live && !vka_cache_full) pt_compact(live, 0);
    free(live);
    if (saved && trade && !vka_cache_full) { VLOG("shader parts before play: the parts of the older order went to make room, %u are left for the next process", left); pt_progress(total - left, total, 0); rc = 1; }
    if (!rc && !vka_cache_full && !pt_progress(total, total, full)) rc = -3;
    rc = vka_cache_result(rc);
    VLOG("shader parts before play: %u parts made in %.1f s (%.1f ms each), %llu bytes on disk each, %u the driver refused, %u left, result %d", made, s, made ? s * 1000 / made : 0.0,
         (unsigned long long)(made ? appended / made : 0), none, left, rc);
    free(g_pt_stage); g_pt_stage = NULL;
    free(all); free(p); free(seen);
    return rc;
}
#endif
