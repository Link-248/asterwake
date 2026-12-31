// Pipelines, one part: the list of pipelines a game used, built before they are needed
#if defined(__ANDROID__)
#include "base/vk_prewarm_seed.h"   // the profile's seed list (titles/<id>/vk_prewarm.bin; prepare/survey/game.py seed): dm_vk_prewarm_seed, dm_vk_prewarm_seed_len (0: none)
#include "vka_pso_parts.h"
int plat_maps_count(int *max);

// ---------- The prewarm list (2026-11-03) ----------
// The pipeline keys a run made on its frame path, kept beside the pipeline cache, one list per driver (vk_pipelines-<driver>.keys, vka_fpenv.h vka_pwlist_name) and made again by DM_VK_PREWARM background threads (default 2, nice 10)
// as soon as the next run makes its first pipeline: by the time the game reaches a scene, the pipelines it needs are in the map, and the frame path neither compiles nor
// even reads the cache for them. With the driver's pipeline cache warm each costs 1-4 ms on a background core; with it cold (a new driver) each is a compile, still off the
// frame path. A key names shaders by their library key and the state bytes (vka_gkey), not driver code, so one list serves every driver and survives a shader library
// change (a shader that is no longer in the library drops its records). Records whose shaders are missing are dropped at the next save; the list keeps at most
// DM_VK_PREWARM_KEEP records (default 16384), and a run makes at most DM_VK_PREWARM_MAX of them (default 8192): about 1 KB of host memory each, plus the driver's pipeline
// inst[0] / inst[1]: an instanced run's pipeline (vka_draw.c): its vertex / pixel shader is the variant of key[0] / key[1] for the uniform block in slot inst - 1 of the shader's
// own binding range (binding stage * DMSH_VK_STAGE_BINDINGS + slot; 0: the shader itself).
// Older lists have zeros there; an older build reading a newer list makes the plain pipeline of such a record, which is harmless
// The records' format, their check and the layout fingerprint: vka_pwlist.h
pthread_mutex_t g_pw_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_pw_buf;
static size_t g_pw_len, g_pw_cap;
static uint32_t g_pw_n;
static int g_pw_dirty;   // every record (loaded, then new), under g_pw_mu
_Thread_local uint64_t g_pw_build_hash;
static char g_pw_cost_path[1100];
static int g_pw_cost_dirty;
static pw_entry *g_pw_set;
static size_t g_pw_setcap, g_pw_setn;   // their hashes
uint8_t *g_pw_load;
size_t g_pw_load_len;
uint32_t g_pw_load_n;   // the loaded records, read by the prewarm threads (not changed after pw_load)
// -2 opening, -1 disabled for this run, 0..99 checking recipes or saving, 100 complete,
// -3 some recipes failed, -4 the session is warm but its files could not be saved.
_Atomic int g_prepare_state = -2;
_Atomic uint32_t g_pw_checked, g_pw_failed, g_pw_left, g_pw_later;   // later: left to their first draw, which joins them from stored parts (DM_VK_PREPARE_CACHED)
uint32_t g_pw_target;
int g_pw_room;   // the start made fewer pipelines ahead for want of RAM (vklr_prewarm_max)
__attribute__((visibility("default"))) int nxhost_prepare_progress(void) {
    int state = atomic_load(&g_prepare_state);
    if (state != 0) return state;
    // Waiting for the memory maps (gate_enter) with no end in sight: incomplete, as far as the player is told. The overlay's line stood at its last percentage for the rest
    // of the session (Kirby Air Riders on Turnip: 86 % of 4,058 at half of the maps); the threads still go on if the count ever falls. Not while the builds go on from
    // the driver's cache (vkpg_spec_mode 1): those end by themselves
    if (vkpg_spec_stalled(atomic_load(&g_gate_spec_since), now_ns())
        && !vkpg_spec_mode(atomic_load(&g_gate_maps), atomic_load(&g_gate_mx), VKA_ENV("DM_VK_SPEC_MAPS_PCT", VKPG_SPEC_PCT), V.cache_ctl)) return -3;
    uint32_t checked = atomic_load(&g_pw_checked);
    return checked >= g_pw_target ? 99 : (int)((uint64_t)checked * 100 / g_pw_target);
}
static size_t pw_size(const pwrec *r) { return vka_pw_size(r); }
static pw_entry *pw_slot(uint64_t h) {
    if (!g_pw_setcap) return NULL;
    size_t j = h & (g_pw_setcap - 1);
    while (g_pw_set[j].cost.hash && g_pw_set[j].cost.hash != h) j = (j + 1) & (g_pw_setcap - 1);
    return &g_pw_set[j];
}
static int pw_set_add(uint64_t h) {
    if (!h) h = 1;
    pw_entry *slot = pw_slot(h);
    if (2 * (g_pw_setn + 1) > g_pw_setcap) {
        size_t cap = g_pw_setcap, nc = cap ? 2 * cap : 1024;
        pw_entry *old = g_pw_set, *entries = calloc(nc, sizeof *entries);
        if (!entries) return 0;
        g_pw_set = entries; g_pw_setcap = nc;
        for (size_t i = 0; i < cap; i++) if (old[i].cost.hash) *pw_slot(old[i].cost.hash) = old[i];
        free(old);
        slot = pw_slot(h);
    }
    slot->cost.hash = h; g_pw_setn++;
    return 1;
}
// A session counts once when gameplay requests this exact recipe. Speculative
// builds never teach the next run that a variant was used.
void pw_observe(uint64_t hash, uint64_t cost_ns, int requested) {
    pw_entry *slot = pw_slot(hash ? hash : 1);
    if (!slot || !slot->cost.hash) return;
    if (requested && slot->starter_offset) {
        g_pw_buf[slot->starter_offset - 1 + offsetof(pwrec, bad)] = 0;
        slot->starter_offset = 0;
        g_pw_dirty = 1;
    }
    if (!g_pw_cost_path[0]) return;
    // RAM saver: remember that this device made it (saved with sessions 0), so the saver's prewarm can leave it to a pipeline cache hit at first use
    if (!slot->built && pw_pick_on()) { slot->built = 1; g_pw_cost_dirty = 1; }
    if (vka_pw_measure(slot, cost_ns, requested)) g_pw_cost_dirty = 1;
}
// Called under g_mu, once per prewarmed pipeline actually requested by the game.
void pw_used(gval *g) {
    if (!g->pw_hash) return;
    pthread_mutex_lock(&g_pw_mu);
    pw_observe(g->pw_hash, 0, 1);
    pthread_mutex_unlock(&g_pw_mu);
    g->pw_hash = 0;
    if (g_sv_up) vka_save_request(&g_save_queue, VKA_SAVE_RECIPES);
}
// other: another driver's file of the game (pw_load). How often play asked for a recipe is the game's, not the driver's: the higher count is taken, so the prewarm pick of a
// driver new to the game does not leave out all that its one session did not draw (Ocarina's second start on a new driver: 338 of 2,795 made ahead, 2,040 then made on
// the frame path). Build times and the built marks stay each driver's own
static void pw_cost_read(const char *path, int other) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char magic[8]; pw_cost cost;
    if (fread(magic, 1, sizeof magic, f) == sizeof magic && !memcmp(magic, "NXVKPRI1", 8)) {
        while (fread(&cost, sizeof cost, 1, f) == 1) {
            pw_entry *slot = pw_slot(cost.hash);
            // built only with the pipeline cache read back (g_pc_persisted): the pick defers a built recipe to first use as a cache hit, so after a cache that started
            // empty (another driver build, a stale library) the marks would turn those first uses into full compiles on the frame path; the run marks them again as it makes them
            if (!slot || !cost.hash || slot->cost.hash != cost.hash) continue;
            if (!other) { slot->cost = cost; slot->built = g_pc_persisted; }
            else if (cost.sessions > slot->cost.sessions) slot->cost.sessions = cost.sessions;
        }
    }
    fclose(f);
}
static void pw_cost_load(void) {
    if (!g_pc_path[0]) return;
    snprintf(g_pw_cost_path, sizeof g_pw_cost_path, "%s.priority", g_pc_path);
    pw_cost_read(g_pw_cost_path, 0);
}
// Every record is kept in memory for the run (the loaded ones first, then the new ones); DM_VK_PREWARM_KEEP applies when the list is written (pw_save keeps the newest).
// The cap was checked here against the count including the loaded records, so a list that had reached it took no new key ever again: it froze
static int pw_append(uint64_t hash, const pwrec *r, const void *kb) {   // caller holds g_pw_mu
    pw_entry *slot = pw_slot(hash ? hash : 1);
    if (slot && slot->cost.hash) return 0;
    size_t sz = pw_size(r);
    if (g_pw_len + sz > g_pw_cap) {
        size_t nc = g_pw_cap ? 2 * g_pw_cap : 65536;
        while (nc < g_pw_len + sz) nc *= 2;
        uint8_t *n = realloc(g_pw_buf, nc);
        if (!n) return 0;
        g_pw_buf = n; g_pw_cap = nc;
    }
    if (!pw_set_add(hash)) return 0;
    memcpy(g_pw_buf + g_pw_len, r, sizeof *r); memset(g_pw_buf + g_pw_len + sizeof *r, 0, sz - sizeof *r); memcpy(g_pw_buf + g_pw_len + sizeof *r, kb, r->klen);
    g_pw_len += sz; g_pw_n++;
    return 1;
}
// A pipeline the frame path made: into the list unless it is there. sh: the record's five slots (vertex: sh[0..4]; mesh: mesh, fragment, task; compute: the shader)
void pw_note(int kind, vka_shader *const sh[5], const void *kb, uint32_t klen, uint64_t cost_ns) {
    pwrec r; memset(&r, 0, sizeof r); r.kind = (uint8_t)kind; r.klen = klen;
    for (int i = 0; i < 5; i++) {   // an instanced variant: its base key and its binding, so the next run makes it ahead too (its pipeline was a frame-path hitch every run)
        if (!vka_shader_is_variant(sh[i])) { r.key[i] = sh[i] ? sh[i]->key : 0; continue; }
        uint32_t lo = vka_shader_bind_base(sh[i]), b = sh[i]->inst_bind - 1;
        if (kind != VKA_PW_GFX || i > 1 || !sh[i]->inst_bind || b < lo || b - lo >= DMSH_VK_STAGE_BINDINGS) return;
        r.key[i] = sh[i]->e->key; r.inst[i] = (uint8_t)(b - lo + 1);
    }
    if (kind == VKA_PW_GFX) la_learn(r.key, kb, klen, 1);   // (a donor of the libraries made ahead, its program known: also without a list file)
    if (!g_pw_path[0]) return;
    uint64_t h = vka_pw_hash(&r, kb);
    pthread_mutex_lock(&g_pw_mu);
    if (pw_append(h, &r, kb)) g_pw_dirty = 1;
    pw_observe(h, cost_ns, 1);
    pthread_mutex_unlock(&g_pw_mu);
    if (g_sv_up) vka_save_request(&g_save_queue, VKA_SAVE_RECIPES);
}
// A compute pipeline the frame path made: its record, with the retype masks as key bytes when its images are retyped (vka_pwlist.h VKA_PW_CS_IMAGE), so the next run's
// prewarm makes the module its dispatches use, not the base one they do not. Upstream writes the same masks under VKA_PW_CS (VKA_PW_CS_MASKS); pw_take reads both
void pw_note_cs(vka_shader *cs, uint64_t umask, uint64_t smask, uint64_t cost_ns) {
    vka_shader *s5[5] = {cs, NULL, NULL, NULL, NULL}; vka_pw_images image = {umask, smask};
    int typed = (umask | smask) != 0;
    pw_note(typed ? VKA_PW_CS_IMAGE : VKA_PW_CS, s5, &image, typed ? sizeof image : 0, cost_ns);
}
// The records of one list into the run's (caller holds g_pw_mu), those already there skipped: the count taken, *skipped those with impossible values. -1 = not read (*why)
static int pw_take(const uint8_t *d, size_t len, uint32_t *skipped, const char **why, int starter) {
    size_t o; uint32_t want, n = 0, took = 0; int e = vka_pw_header(d, len, &o, &want);
    if (e) { *why = e == VKA_PW_LAYOUT ? "another key layout (an older or newer host)" : e == VKA_PW_FORMAT ? "another format" : "too short"; return -1; }
    pwrec r; const uint8_t *kb; int ok;
    while (n < want && vka_pw_next(d, len, &o, &r, &kb, &ok)) {
        n++;
        if (!ok) { (*skipped)++; continue; }
        if (r.kind == VKA_PW_CS && r.klen == VKA_PW_CS_MASKS) r.kind = VKA_PW_CS_IMAGE;   // upstream's record of a retyped compute pipeline: the same two masks, kept as ours
        if (starter && !vka_pw_is_compute(r.kind)) {   // a starter of the other vertex input mode is never made here
            uint32_t vs = 0;
            if (r.klen >= offsetof(vka_gkey, vin_static) + sizeof vs) memcpy(&vs, kb + offsetof(vka_gkey, vin_static), sizeof vs);
            if (vs != (uint32_t)!V.vin_dyn) continue;
        }
        vka_gkey local;
        kb = vka_pw_local_key(&r, kb, V.provoking_last, V.discard_rect, V.sample_pos != 0, V.sample_mask_dyn, &local);
        uint64_t hash = vka_pw_hash(&r, kb);
        size_t offset = g_pw_len;
        r.bad = starter ? 2 : 0;   // eligible for replay; exclude from local saves until requested in gameplay
        if (pw_append(hash, &r, kb)) {
            took++;
            if (starter) pw_slot(hash ? hash : 1)->starter_offset = offset + 1;
        }
    }
    return (int)took;
}
// Generated and named imports both carry their exact-build starter beside pack.tsv.
static int pw_pack_seed(void) {
    const char *dir = dm_module_dir();
    char path[1200];
    if (!dir || !*dir || snprintf(path, sizeof path, "%s/vk_prewarm.keys", dir) >= (int)sizeof path) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    struct stat st;
    int added = 0;
    uint32_t skipped = 0;
    const char *why = "invalid or unreadable file";
    if (!fstat(fileno(f), &st) && S_ISREG(st.st_mode) && st.st_size >= (off_t)sizeof(pwhdr2) && st.st_size <= (64 << 20)) {
        size_t n = (size_t)st.st_size;
        uint8_t *data = malloc(n);
        if (data && fread(data, 1, n, f) == n && !memcmp(data, VKA_PW_MAGIC2, 8)) {
            why = NULL;
            added = pw_take(data, n, &skipped, &why, 1);
        }
        free(data);
    }
    fclose(f);
    if (why) VLOGQ(pso, "pack starter %s: %s", path, why);
    if (skipped) VLOGQ(pso, "pack starter %s: %u invalid records skipped", path, skipped);
    return added > 0 ? added : 0;
}

// The game's lists beside own (in its directory, the game's): every vk_pipelines*<suffix> file there but own, one per driver met. What a game draws is the same on
// every driver, so a driver takes the others' lists too (pw_load: recorded keys), and a scene played on another driver is made
// ahead instead of first met on the frame path (Zora's River on a driver new to it: 62 pipelines first met, 50 of them declared on another driver). The compiled
// pipelines (<cache>) stay the driver's own. The next path into out, 0 at the end (*dd opened on the first call, closed at the end)
static int game_list_next(DIR **dd, const char *own, const char *suffix, char *out, size_t n) {
    const char *slash = strrchr(own, '/'), *t = getenv("DM_TEMP");
    if (!slash || !g_pw_shared[0] || !t || !*t) return 0;   // only the default names in DM_TEMP, the game's own folder (.keys name no title; HOME may be every game's)
    int dl = (int)(slash - own); size_t sl = strlen(suffix);
    if (!*dd) { char dir[1100]; snprintf(dir, sizeof dir, "%.*s", dl, own); if (!(*dd = opendir(dir))) return 0; }
    for (struct dirent *de; (de = readdir(*dd)); ) {
        size_t l = strlen(de->d_name);
        if (strncmp(de->d_name, "vk_pipelines", 12) || l < sl || strcmp(de->d_name + l - sl, suffix)) continue;
        if (snprintf(out, n, "%.*s/%s", dl, own, de->d_name) >= (int)n || !strcmp(out, own)) continue;
        return 1;
    }
    closedir(*dd); *dd = NULL;
    return 0;
}
// The files of the pipeline guesses made before builds up to Dev 776 (Predict unseen pipelines, removed), of every driver: up to 1 GiB nothing reads any more
void guesses_drop(void) {
    static const char *const OLD[] = {".pstore", ".progs", ".pred.busy", ".pred.unfinished"};
    unsigned n = 0; uint64_t bytes = 0;
    for (size_t i = 0; i < sizeof OLD / sizeof *OLD; i++) {
        DIR *dd = NULL; char p[1200]; struct stat st;
        while (game_list_next(&dd, g_pc_path, OLD[i], p, sizeof p)) if (!stat(p, &st) && !unlink(p)) { n++; bytes += (uint64_t)st.st_size; }
    }
    if (n) VLOG("pipeline cache: %u files of the old pipeline guesses deleted, %.0f MiB", n, bytes / 1048576.0);
}
// The run's list: this device's own (<cache>.keys, the keys of its earlier runs, in the order they were first made), then the profile's seed list for those it lacks
// (vka_pwlist.h; DM_VK_PREWARM_SEED=0 leaves it out). On a first start the seed is the whole list: the prewarm threads make the pipelines the game's first scenes need
// while the game plays its logos and menus, where before every one was made on the frame path at the first 3D frame (Ocarina of Time: 128 pipelines, 79 s)
void pw_load(void) {
    if (!g_pw_path[0]) return;
    uint32_t skipped = 0; const char *why = NULL; int own = -1, seed = -1;
    FILE *f = fopen(g_pw_path, "rb");
    // No list of this driver's yet: the one every driver shared before 2026-11-18 (vka_fpenv.h vka_pwlist_name), once, so an update does not start cold. It may hold
    // other drivers' keys, which this driver's list (written from it at the next save) keeps; a vertex key of the other vertex input path is not made (pw_main). The
    // shared file stays for the other drivers
    if (!f && g_pw_shared[0] && (f = fopen(g_pw_shared, "rb"))) { VLOGQ(pso, "prewarm list %s: none yet; the list every driver shared before, %s, taken as its start", g_pw_path, g_pw_shared); g_pw_dirty = 1; }
    uint8_t *d = NULL; long sz = 0;
    if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET); d = sz > 0 ? malloc((size_t)sz) : NULL; if (d && fread(d, 1, (size_t)sz, f) != (size_t)sz) { free(d); d = NULL; } fclose(f); }
    pthread_mutex_lock(&g_pw_mu);
    if (!f) VLOGQ(pso, "prewarm list %s: none yet (written as this run makes pipelines)", g_pw_path);
    else if ((own = d ? pw_take(d, (size_t)sz, &skipped, &why, 0) : -1) < 0) { VLOGQ(pso, "prewarm list %s: %s, not used (rewritten as this run makes pipelines)", g_pw_path, d ? why : "unreadable"); g_pw_dirty = 1; }
    if (skipped) { VLOGQ(pso, "prewarm list %s: %u records with impossible values skipped (dropped at the next save)", g_pw_path, skipped); g_pw_dirty = 1; }
    free(d);
    if (dm_vk_prewarm_seed_len && VKA_ENV("DM_VK_PREWARM_SEED", 1)) {
        uint32_t sk = 0; const char *sw = NULL;
        seed = pw_take(dm_vk_prewarm_seed, dm_vk_prewarm_seed_len, &sk, &sw, 0);
        if (seed < 0) VRED("prewarm seed of the profile (vk_prewarm.bin, %u bytes): %s, not used: prepare/shaders/vk_prewarm.py makes it again from a run of this host", (unsigned)dm_vk_prewarm_seed_len, sw);
        else if (seed) g_pw_dirty = 1;   // (kept in this device's list from now on: the next save writes them)
    }
    int pack = VKA_ENV("DM_VK_PREWARM_SEED", 1) ? pw_pack_seed() : 0;
    // The game's lists of its other drivers (game_list_next), taken as the pack starter's: made ahead, in this driver's list once a draw needs one
    int others = 0;
    { DIR *dd = NULL; char p[1200];
      while (game_list_next(&dd, g_pw_path, ".keys", p, sizeof p)) {
          size_t n = 0; const uint8_t *od = vka_cache_map(p, &n); uint32_t sk = 0; const char *ow = NULL;
          int t = od ? pw_take(od, n, &sk, &ow, 1) : -1;
          if (od) munmap((void *)od, n);
          if (t > 0) others += t;
      } }
    pw_cost_load();
    { DIR *dd = NULL; char p[1200]; while (g_pw_cost_path[0] && game_list_next(&dd, g_pw_cost_path, ".priority", p, sizeof p)) pw_cost_read(p, 1); }
    g_pw_load = malloc(g_pw_len ? g_pw_len : 1); if (g_pw_load) { memcpy(g_pw_load, g_pw_buf, g_pw_len); g_pw_load_len = g_pw_len; g_pw_load_n = g_pw_n; }
    pthread_mutex_unlock(&g_pw_mu);
    // The shader libraries made ahead (la_main): the loaded vertex pipelines' states are its donors, their programs known when prewarm makes them (pw_start's switch)
    int pw_on = VKA_ENV("DM_VK_PREWARM", V.qcom_old ? 0 : 4) > 0;
    for (size_t o = 0; la_on() && g_pw_load && o + sizeof(pwrec) <= g_pw_load_len;) {
        pwrec r; memcpy(&r, g_pw_load + o, sizeof r);
        if (r.kind == VKA_PW_GFX && vka_pw_rec_ok(&r, g_pw_load + o + sizeof r)) la_learn(r.key, g_pw_load + o + sizeof r, r.klen, pw_on);
        o += pw_size(&r);
    }
    VLOGQ(pso, "prewarm list %s: %u pipeline keys (%d local, %d from the compiled seed, %d additional from the pack starter, %d from the game's lists of other drivers)",
         g_pw_path, g_pw_load_n, own > 0 ? own : 0, seed > 0 ? seed : 0, pack, others);
}
int pw_save(void) {   // the saver thread or a forced save: the list when it changed; -1 = not written
    if (!g_pw_path[0]) return 0;
    pthread_mutex_lock(&g_pw_mu);
    if (g_pw_cost_dirty) {
        size_t len = 8;
        uint8_t *buf = malloc(len + g_pw_setn * sizeof(pw_cost));
        if (buf) {
            memcpy(buf, "NXVKPRI1", 8);
            int saver = pw_pick_on();   // (with the saver's pick, made-but-never-requested entries too: pw_observe's built mark)
            for (size_t i = 0; i < g_pw_setcap; i++) if (g_pw_set[i].cost.sessions || (saver && g_pw_set[i].built)) {
                memcpy(buf + len, &g_pw_set[i].cost, sizeof(pw_cost)); len += sizeof(pw_cost);
            }
            g_pw_cost_dirty = 0;
            pthread_mutex_unlock(&g_pw_mu);
            int ok = vka_cache_replace(g_pw_cost_path, buf, len);
            free(buf);
            pthread_mutex_lock(&g_pw_mu);
            if (!ok) g_pw_cost_dirty = 1;
        }
    }
    if (!g_pw_dirty) { pthread_mutex_unlock(&g_pw_mu); return 0; }
    // Records the prewarm threads found broken (a shader not in the library any more) are left out
    size_t len = 0; uint32_t n = 0; uint8_t *out = malloc(sizeof(pwhdr2) + g_pw_len);
    if (!out) { pthread_mutex_unlock(&g_pw_mu); return -1; }
    // At most DM_VK_PREWARM_KEEP records, the newest: the oldest loaded ones go first (a key no run has needed for a while)
    uint32_t good = 0; for (size_t o = 0; o < g_pw_len;) { pwrec r; memcpy(&r, g_pw_buf + o, sizeof r); if (!r.bad) good++; o += pw_size(&r); }
    int keep = VKA_ENV("DM_VK_PREWARM_KEEP", 16384); uint32_t drop = keep > 0 && good > (uint32_t)keep ? good - (uint32_t)keep : 0;
    for (size_t o = 0; o < g_pw_len;) { pwrec r; memcpy(&r, g_pw_buf + o, sizeof r); size_t sz = pw_size(&r);
        if (!r.bad) { if (drop) drop--; else { memcpy(out + sizeof(pwhdr2) + len, g_pw_buf + o, sz); len += sz; n++; } } o += sz; }
    g_pw_dirty = 0;
    pthread_mutex_unlock(&g_pw_mu);
    pwhdr2 h; memset(&h, 0, sizeof h); memcpy(h.magic, VKA_PW_MAGIC2, 8); h.gkey_size = sizeof(vka_gkey); h.n = n; h.layout = vka_pw_layout(); memcpy(out, &h, sizeof h);
    int ok = vka_cache_replace(g_pw_path, out, sizeof h + len);
    if (!ok) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 2) VRED("prewarm list not written to %s", g_pw_path); pthread_mutex_lock(&g_pw_mu); g_pw_dirty = 1; pthread_mutex_unlock(&g_pw_mu); }
    free(out);
    return ok ? (int)n : -1;
}
void pw_mark_bad(size_t off) {   // the record at off of the loaded list: dropped at the next save (the loaded records are the first ones of g_pw_buf, in the same order)
    pthread_mutex_lock(&g_pw_mu);
    if (off + sizeof(pwrec) <= g_pw_len) { g_pw_buf[off + offsetof(pwrec, bad)] = 1; g_pw_dirty = 1; }
    pthread_mutex_unlock(&g_pw_mu);
}
// Why a pipeline the frame path made was not made ahead (the first DM_VK_PREWARM_WHY of them, 64; 0 = none): the loaded list's records with the same shaders, and the
// fields in which the nearest of them differs from the key asked for. "no record with these shaders" = new to the list (an area or effect no earlier run reached: prewarm
// cannot help, only GPL or a faster compile); fields named = the list held a pipeline of the same shaders in another state (a state the key keeps that earlier runs did
// not meet, or a field the key should not keep because the pipeline does not depend on it)
// where: " on the frame path", or " in the background" for an asynchronous one (DM_VK_PSO_ASYNC, or a late blended draw's with DM_VK_PSO_ASYNC_BLEND; ms then counts from the miss)
// extra: after the time, e.g. whether the program was known and its shader libraries ready (DM_VK_PSO_LIBS_AHEAD, gfx_build); "" none
void pw_explain(int kind, vka_shader *const sh[5], const vka_gkey *k, uint32_t klen, double ms, int linked, const char *where, const char *extra) {
    static _Atomic int nlog; int lim = VKA_ENV("DM_VK_PREWARM_WHY", 64);
    if (!g_pw_load || atomic_load(&nlog) >= lim || atomic_fetch_add(&nlog, 1) >= lim) return;
    static const struct { const char *name; size_t lo, hi; } F[] = {
        {"colour formats", offsetof(vka_gkey, cfmt), offsetof(vka_gkey, dfmt)}, {"depth format", offsetof(vka_gkey, dfmt), offsetof(vka_gkey, sfmt)},
        {"stencil format", offsetof(vka_gkey, sfmt), offsetof(vka_gkey, ncolor)}, {"colour count", offsetof(vka_gkey, ncolor), offsetof(vka_gkey, samples)},
        {"samples", offsetof(vka_gkey, samples), offsetof(vka_gkey, topo)}, {"topology", offsetof(vka_gkey, topo), offsetof(vka_gkey, poly_mode)},
        {"polygon mode", offsetof(vka_gkey, poly_mode), offsetof(vka_gkey, raster_flags)}, {"raster flags", offsetof(vka_gkey, raster_flags), offsetof(vka_gkey, a2c)},
        {"alpha to coverage", offsetof(vka_gkey, a2c), offsetof(vka_gkey, logic_en)}, {"logic op", offsetof(vka_gkey, logic_en), offsetof(vka_gkey, gl_depth)},
        {"GL depth", offsetof(vka_gkey, gl_depth), offsetof(vka_gkey, fs_variant)}, {"fragment variant", offsetof(vka_gkey, fs_variant), offsetof(vka_gkey, alpha_func)},
        {"alpha func", offsetof(vka_gkey, alpha_func), offsetof(vka_gkey, gs_fx)}, {"geometry claim", offsetof(vka_gkey, gs_fx), offsetof(vka_gkey, vin_u)},
        {"vertex input retype", offsetof(vka_gkey, vin_u), offsetof(vka_gkey, tex_u)}, {"texture retype", offsetof(vka_gkey, tex_u), offsetof(vka_gkey, att)}, {"blend", offsetof(vka_gkey, att), offsetof(vka_gkey, vin_static)},
        {"static vertex input", offsetof(vka_gkey, vin_static), sizeof(vka_gkey)}};
    enum { NF = sizeof F / sizeof F[0] };
    uint64_t want[5]; for (int i = 0; i < 5; i++) want[i] = sh[i] ? sh[i]->key : 0;
    int same_sh = 0, best = -1; unsigned bestmask = 0;
    for (size_t o = 0; o + sizeof(pwrec) <= g_pw_load_len;) {
        pwrec r; memcpy(&r, g_pw_load + o, sizeof r); const uint8_t *kb = g_pw_load + o + sizeof r; o += pw_size(&r);
        if (r.kind != kind || memcmp(r.key, want, sizeof want)) continue;
        same_sh++;
        vka_gkey rk; memset(&rk, 0, sizeof rk); memcpy(&rk, kb, r.klen < sizeof rk ? r.klen : sizeof rk);
        const uint8_t *a = (const uint8_t *)&rk, *b = (const uint8_t *)k; int nd = 0; unsigned mask = 0;
        for (int f = 0; f < NF; f++) { size_t hi = F[f].hi < klen ? F[f].hi : klen; if (F[f].lo < hi && memcmp(a + F[f].lo, b + F[f].lo, hi - F[f].lo)) { nd++; mask |= 1u << f; } }
        if (best < 0 || nd < best) { best = nd; bestmask = mask; }
    }
    char d[256] = ""; size_t q = 0;
    for (int f = 0; f < NF && q < sizeof d; f++) if (bestmask >> f & 1) q += (size_t)snprintf(d + q, sizeof d - q, "%s%s", q ? ", " : "", F[f].name);
    if (!same_sh) VLOGQ(pso, "pipeline made%s (%.1f ms%s%s), not in the prewarm list: no record with these shaders (%s %016llx fs %016llx; first met in this run)", where,
                       ms, linked ? ", linked" : "", extra, kind == VKA_PW_MESH ? "mesh" : "vs", (unsigned long long)want[0], (unsigned long long)want[1]);
    else VLOGQ(pso, "pipeline made%s (%.1f ms%s%s), not in the prewarm list: %d records with these shaders, the nearest differs in %s", where,
              ms, linked ? ", linked" : "", extra, same_sh, d[0] ? d : pw_pick_on() ? "nothing: the same key (left to first use by the prewarm pick, or not reached yet)" : "nothing: the same key (the prewarm threads had not reached it yet)");
}
int g_prep_floor, g_prep_guard;
_Atomic int g_prep_low;
int prep_low_memory(uint64_t available) {
    if (vkpg_low_memory(available, g_prep_floor) && !atomic_exchange(&g_prep_low, 1))
        VLOG("pipeline preparation stopped with %llu MiB available (floor %d MiB)", (unsigned long long)available, g_prep_floor);
    return atomic_load(&g_prep_low);
}
// A record met over the maps' share that the driver's cache lacks needs a compile, which waits for the maps as every speculative build did: a long compile's own maps
// are back within seconds of its end. A wait with no end (vkpg_spec_stalled: the maps the driver keeps for each pipeline made) leaves the record to the frame path,
// which compiles it when a draw needs it. 1: under the share again and through the gate (*tok); 0: left, the gate not held
int pw_wait_maps(int *tok, int heavy) {
    gate_leave(*tok); *tok = -1;
    while (!vkpg_spec_stalled(atomic_load(&g_gate_spec_since), now_ns())) {
        gate_slots();   // (the count, read again every 0.5 s)
        int ok = vkpg_spec_ok(atomic_load(&g_gate_maps), atomic_load(&g_gate_mx), VKA_ENV("DM_VK_SPEC_MAPS_PCT", VKPG_SPEC_PCT));
        spec_since(!ok);
        if (ok) {
            int over = 0; *tok = gate_enter(0, heavy, &over);
            if (!over && !prep_low_memory(g_prep_floor ? mem_avail_mb() : 0)) return 1;
            gate_leave(*tok); *tok = -1;   // (over the share again by the time the gate opened)
        }
        if (prep_low_memory(g_prep_floor ? mem_avail_mb() : 0)) break;
        usleep(250000); pause_point();
    }
    return 0;
}
// Report the sample that stopped this pass. By the time a replacement process starts,
// the compiler's memory and maps have already been released.
void prep_limit(const char *phase, const char *reason, int limit, uint64_t mb, int reserve, int maps, int max) {
    char available[24] = "?";
    if (mb) snprintf(available, sizeof available, "%llu", (unsigned long long)mb);
    VLOG("prepare limit: phase=%s reason=%s workerLimit=%d availableMiB=%s reserveMiB=%d maps=%d stopMaps=%d maxMaps=%d",
         phase, reason, limit, available, reserve, maps, max > 0 ? max / 2 : -1, max);
}
int vka_pso_prep_slots(int limit) {
    int max = 0, maps = plat_maps_count(&max);
    // Turnip gives a compile's maps back at its end; Qualcomm's compiler keeps them (docs/reference/memory.md), so there one at a time stays the default
    int serial = (V.driver_id == VK_DRIVER_ID_MESA_TURNIP || V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) && !VKA_ENV("DM_VK_CS_PARALLEL", V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
    uint64_t mb = mem_avail_mb();
    int reserve = VKA_ENV("DM_VK_PREWARM_MEM_MB", vkpg_import_reserve(vka_mem_total() >> 20));
    vkpg_import result = vkpg_import_slots(limit, mb, reserve, maps, max, serial);
    if (result.hold) prep_limit("compute", result.hold, limit, mb, reserve, maps, max);
    return result.slots;
}
// A record of a run that drew mesh draws through compute (vka_memu.c): a compute form or a vertex shader of a task / mesh shader, whose keys are no library keys
int pw_memu_rec(const pwrec *r) {
    if (r->kind == VKA_PW_MESH) return 0;
    for (int s = 0; s < (vka_pw_is_compute(r->kind) ? 1 : 5); s++) if (r->key[s] && vka_shader_memu_key(r->key[s])) return 1;
    return 0;
}
static int pw_saver_heavy(const pwrec *r) {
    for (int s = 0; s < 5; s++) {
        uint64_t key = r->key[s];
        if (s < 2 && r->inst[s]) key ^= VKA_INST_KEY_XOR;
        if (key && heavy_has(key)) return 1;
    }
    return 0;
}
// DM_VK_PREWARM_PICK (restart; default 1 with RAM saver on or on a device of 8 GB or less, else 0): the prewarm pick (vka_pw_saver_keep) and its bookkeeping (built marks, saved with sessions 0).
// It was every game's default from 2026-12-09, for a memory gain in Ocarina that turned out to be the soft textures' (docs/reference/memory.md). What it left out was fetched from the
// driver's cache on the drawing thread when its scene came: Kirby Air Riders stood still for 227 ms for 27 of its 89 (the Thor, 2026-12-25), and the bar rises with every session
// played, so rarely visited places fell out. 0 prewarms every recipe
int pw_pick_on(void) { return VKA_ENV("DM_VK_PREWARM_PICK", vklr_prewarm_pick(VKA_ENV("DM_VK_RAM_SAVER", 0), vka_mem_total())) != 0; }
size_t *g_pw_order;
uint32_t g_pw_mesh;
static vkpg_rec *g_pw_recs;   // by g_pw_order's place: what each build is expected to cost (NULL: no time left shown)
// Which kind of work each picked record is, for the hold's time left (vkpg_work)
static void pw_work(void) {
    vkpg_rec *recs = malloc((size_t)g_pw_target * sizeof *recs);
    if (!recs) return;
    pthread_mutex_lock(&g_eta_mu);
    for (uint32_t i = 0; i < g_pw_target; i++) {
        pwrec r; memcpy(&r, g_pw_load + g_pw_order[i], sizeof r);
        uint64_t h = vka_pw_hash(&r, g_pw_load + g_pw_order[i] + sizeof r);
        pw_entry *entry = pw_slot(h ? h : 1);
        uint32_t ms = entry ? entry->cost.peak_ms : 0;
        recs[i] = (vkpg_rec){ms ? VKPG_TIMED : vka_pw_is_compute(r.kind) ? VKPG_COMPUTE : VKPG_GRAPHICS, ms};
        vkpg_work_add(&g_prep_work, recs[i]);
    }
    pthread_mutex_unlock(&g_eta_mu);
    g_pw_recs = recs;
}
void pw_work_done(uint32_t i, uint64_t t0) {
    if (!g_pw_recs || !t0) return;
    pthread_mutex_lock(&g_eta_mu); vkpg_work_done(&g_prep_work, g_pw_recs[i], (now_ns() - t0) / 1e9); pthread_mutex_unlock(&g_eta_mu);
}
int pw_order(int saver) {
    uint32_t n = g_pw_load_n, measured = 0, eligible = 0, max_sessions = 0, min_ms = 0;
    uint64_t min_sessions = 0;
    if (saver) {
        for (size_t i = 0; i < g_pw_setcap; i++)
            if (g_pw_set[i].cost.sessions > max_sessions) max_sessions = g_pw_set[i].cost.sessions;
        min_sessions = vka_pw_min_sessions(max_sessions, VKA_ENV("DM_VK_RAM_SAVER_PREWARM_PCT", vklr_prewarm_pct(VKA_ENV("DM_VK_RAM_SAVER", 0))));
        int ms = VKA_ENV("DM_VK_RAM_SAVER_PREWARM_MS", 50);
        min_ms = ms > 0 ? (uint32_t)ms : 0;
    }
    vka_pw_pick *items = malloc((size_t)n * sizeof *items);
    g_pw_order = malloc((size_t)g_pw_target * sizeof *g_pw_order);
    if (!items || !g_pw_order) { free(items); free(g_pw_order); return 0; }
    uint32_t fresh = 0;   // never made on this device: its first use would be a full compile
    size_t off = 0;
    for (uint32_t i = 0; i < n; i++) {
        size_t rec_off = off;
        pwrec r; memcpy(&r, g_pw_load + rec_off, sizeof r);
        off += pw_size(&r);
        uint64_t h = vka_pw_hash(&r, g_pw_load + rec_off + sizeof r);
        pw_entry *entry = pw_slot(h ? h : 1);
        uint64_t score = entry ? vka_pw_score(entry->cost.peak_ms, entry->cost.sessions) : 0;
        measured += score != 0;
        if (saver) {
            // The import pass uses base compute pipelines.
            int required = r.kind == VKA_PW_CS || r.kind == VKA_PW_MESH;
            const pw_cost *cost = entry && entry->built ? &entry->cost : NULL;   // NULL: never made here, made ahead once
            fresh += !cost;
            if (!vka_pw_saver_keep(saver, cost, min_sessions, min_ms, !required && pw_saver_heavy(&r), required)) continue;
        }
        uint32_t lane = r.kind == VKA_PW_MESH ? 0 : vka_pw_is_compute(r.kind) ? 1 : 2;
        // Base compute pipelines are also compiled during import. Give unplayed starter
        // graphics first use of this window, while retaining the device's learned order.
        if (r.kind == VKA_PW_CS && entry && entry->starter_offset) lane = 3;
        items[eligible] = (vka_pw_pick){score, rec_off, eligible, lane};
        eligible++;
    }
    if (g_pw_target > eligible) g_pw_target = eligible;
    if (saver && !fresh && g_pw_target) {
        uint64_t avail = mem_avail_mb();
        uint32_t max = VKA_ENV("DM_VK_PREWARM_ROOM", 1) ? vklr_prewarm_max(VKA_ENV("DM_VK_RAM_SAVER", 0), vka_mem_total(), avail << 20) : UINT32_MAX;
        if (g_pw_target > max) {
            VLOG("prewarm: %u of %u picked keys made ahead, the most demanded first: %llu MiB available at the start (DM_VK_PREWARM_ROOM)", max, g_pw_target, (unsigned long long)avail);
            g_pw_target = max; g_pw_room = 1;
        }
    }
    int ok = !g_pw_target || vka_pw_order(items, eligible, g_pw_target, g_pw_order, &g_pw_mesh);
    free(items);
    if (ok) VLOGQ(pso, "prewarm order: %u/%u recipes with measured gameplay demand, %u selected (%u native mesh)", measured, n, g_pw_target, g_pw_mesh);
    else free(g_pw_order);
    if (ok && g_pw_target) pw_work();
    if (ok && saver)
        VLOG("prewarm pick (DM_VK_PREWARM_PICK): %u of %u keys made ahead (sessions >= %llu of max %u, or >= %u ms, or heavy); %u left to first use",
             g_pw_target, n, (unsigned long long)min_sessions, max_sessions, min_ms, n - g_pw_target);
    return ok;
}
#endif
