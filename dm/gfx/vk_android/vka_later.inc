// Draws made up later (included by vka_draw.c; the submit thread, but for vka_later_gone). A draw into a picture the game keeps (vka_tex_kept) whose shader (DM_VK_DRAW_LATER=2: or pipeline) is not
// ready would be missing for good. It is kept here with what it reads and drawn as soon as it can be, in order; the game never waits for a shader. Until then the picture is incomplete.
// - What the game may overwrite (index, vertex, uniform and storage buffers of at most LATER_COPY bytes) is copied: by the CPU, so handles in it can be read, and by the GPU at the
//   draw's place in the command buffer, so the updates recorded before it are in it. A larger buffer is read where it is.
// - Later draws into the same target, or into a kept one that reads it, are kept too, and so is a clear (vka_exec.c does it, vka_later_op); one that covers a kept draw drops it.
// - Work that cannot be kept (a copy, a mesh or indirect draw, a dispatch) and that writes such a target, writes what a kept draw is known to read, or reads such a target for
//   good first has the kept draws it depends on done (later_do): their pipelines are waited for, as every draw did before, and those that lack a shader are given up where it writes the target.
// - A depth buffer the game draws every frame is not held back for a kept picture: a draw that tests against one is not kept.
// - A sampled texture that is given away, released or drawn over since, a released target or program, or a shader that writes memory: the draw is left out.
// - A target drawn into in LATER_FRAMES frames while draws wait is no kept picture: its draws that lack a shader are given up, the others drawn.
// ponytail: mesh, indirect and transform feedback draws are not kept; the copies' blocks stay for the run (64 MB at most, none in a game that misses nothing)
enum { LATER_MAX = 512, LATER_BLOCK = 4 << 20, LATER_BLOCKS = 16, LATER_COPY = 1 << 20, LATER_FRAMES = 8, LATER_S = 120, LATER_IDS = 512, LATER_CLEAR = 64 };
// A target as the kept draws name it: one copy a serial, so passes over it are known as the same (rt_same). Freed when no draw is left
void vka_later_run(void);
typedef struct later_tex { struct later_tex *next; tex_t t; uint64_t frame; int frames; uint64_t made, hold; } later_tex;   // made: writes by draws made up; hold: the run in which a draw that reads it still waits
typedef struct later {
    struct later *next; vka_dstate d; p_set_rt rt; p_scissor sc; int has_sc, idx, origin, origin_dev, zero; p_draw dw; p_draw_idx di;
    uint32_t op, op_size; uint8_t arg[LATER_CLEAR];   // op: a clear, not a draw
    later_tex *tt[9]; uint64_t target[9], all[9], ps[5], t0; int dead, need; unsigned cleared;   // target: what it draws into, in order; all: what is bound; need: its pipeline is waited for   // cleared: colour targets a clear of another draw's took since, a bit each
    int exact, nid; struct { uint32_t id, ver; uint64_t serial, seq, made; } id[LATER_IDS];   // what it may sample; exact: what it does sample (its shaders were known)
} later;
static later *g_lt, **g_lt_end = &g_lt; static pthread_mutex_t g_lt_mu = PTHREAD_MUTEX_INITIALIZER;   // held by the submit thread while it keeps or makes up draws, and by the release of a texture or program they name: never inside g_tmu
static pthread_mutex_t g_lt_list = PTHREAD_MUTEX_INITIALIZER;   // the list's links, for a moment each: nothing else is taken inside it
int vka_later_n; uint64_t vka_later_gen;   // draws kept; raised by GPU writes to buffers (vka_exec.c, draw_body)
static int g_lt_run, g_lt_wait; static uint64_t g_lt_kill;   // g_lt_kill: the target about to be written, where what still waits is given up
static uint64_t g_lt_taken, g_lt_drawn, g_lt_lost;
static struct { uint8_t *p; size_t used; } g_lt_b[LATER_BLOCKS]; static int g_lt_nb, g_lt_dirty; static uint64_t g_lt_fence, g_lt_idle;
static struct { uint64_t src, n, gen, at; } g_lt_memo[256];   // copies made in this part of the submission: they serve its next draws while no GPU write came between
static struct { uint64_t src, at, n; } g_lt_cp[256]; static int g_lt_ncp;   // the copies of the draw being kept, recorded once its pass is ended
static int later_id(const later *e, uint64_t serial) { for (int i = 0; i < e->nid; i++) if (e->id[i].serial == serial) return 1; return 0; }
int vka_later_lock(uint64_t serial) {   // any thread, before a texture or program is released: 1 = kept draws name it, and none is being drawn until vka_later_unlock
    int hit = 0; pthread_mutex_lock(&g_lt_list);
    for (later *e = g_lt; e && serial && !hit; e = e->next) { hit = later_id(e, serial); for (int i = 0; i < 9; i++) hit |= e->all[i] == serial || (i < 5 && e->ps[i] == serial); }
    pthread_mutex_unlock(&g_lt_list); if (hit) pthread_mutex_lock(&g_lt_mu); return hit;
}
void vka_later_unlock(void) { pthread_mutex_unlock(&g_lt_mu); }
void vka_later_gone(uint64_t serial) {
    pthread_mutex_lock(&g_lt_list);
    for (later *e = g_lt; e && serial; e = e->next) {
        for (int i = 0; i < 9; i++) if (e->all[i] == serial || (i < 5 && e->ps[i] == serial)) e->dead = 1;
        for (int i = 0; i < e->nid; i++) if (e->id[i].serial == serial) e->id[i].seq = UINT64_MAX;
    }
    pthread_mutex_unlock(&g_lt_list);
}
static later_tex *g_lt_tex;
static later_tex *later_node(uint64_t serial) { later_tex *x = g_lt_tex; while (x && x->t.serial != serial) x = x->next; return x; }
static later_tex *later_target(const tex_t *t) {
    later_tex *x = later_node(t->serial);
    if (!x && (x = malloc(sizeof *x))) { *x = (later_tex){.next = g_lt_tex, .t = *t}; g_lt_tex = x; }
    return x;
}
void vka_buf_copy(uint64_t src, uint64_t dst, uint64_t n);
static uint64_t later_copy(uint64_t src, uint64_t n) {   // 0: no room; src itself: not readable, so left to the draw
    typeof(g_lt_memo[0]) *m = &g_lt_memo[(src ^ src >> 12) >> 4 & 255];
    if (m->at && m->src == src && m->n >= n && m->gen == vka_later_gen) return m->at;
    if (g_lt_ncp == (int)(sizeof g_lt_cp / sizeof *g_lt_cp)) return 0;
    size_t need = (n + (src & 255) + 255) & ~(size_t)255; int b = g_lt_nb - 1;
    if (b < 0 || g_lt_b[b].used + need > LATER_BLOCK) {
        for (b = 0; b < g_lt_nb && g_lt_b[b].used + need > LATER_BLOCK; b++) ;
        if (b == LATER_BLOCKS) return 0;
        if (b == g_lt_nb) {   // memory whose CPU address works wherever the game's do
            void *p = vka_mem_mapped(LATER_BLOCK); if (!p) return 0;
            g_lt_b[g_lt_nb++] = (typeof(g_lt_b[0])){p, 0};
        }
    }
    uint64_t at = (uintptr_t)g_lt_b[b].p + g_lt_b[b].used + (src & 255);
    if (!cpu_read(src, (void *)(uintptr_t)at, n)) return src;
    g_lt_b[b].used += need; g_lt_dirty = 1; g_lt_cp[g_lt_ncp++] = (typeof(g_lt_cp[0])){src, at, n};
    *m = (typeof(*m)){src, n, vka_later_gen, at}; return at;
}
static int later_move(uint64_t *addr, uint64_t n) {
    if (!*addr || !n || n > LATER_COPY || !vka_addr_run(*addr, n, &(VkBuffer){0}, &(VkDeviceSize){0})) return 1;   // read where it is
    uint64_t at = later_copy(*addr, n); if (!at) return 0;
    *addr = at; return 1;
}
static int later_can(const vka_dstate *d, int has_rt, const p_draw *dw, const p_draw_idx *di) {
    return has_rt && !g_lt_run && !vka_rc_gpu() && !g_pp_side && !g_fs_sub && !d->tf_on && !d->rast_discard && !(dw ? dw->ind || dw->mdi_cnt || dw->prim == NVN_PRIM_MESH : di->ind || di->mdi_cnt) && VKA_ENV("DM_VK_DRAW_LATER", 1);
}
static int later_kept(const p_set_rt *rt) {
    for (int i = 0; i < 9; i++) { const tex_t *t = i == 8 ? rt->depth : i < rt->n ? rt->color[i] : NULL; if (t && vka_tex_kept(t)) return 1; }
    return 0;
}
static int later_kept_pass(const p_set_rt *rt) { static uint64_t at; static int kept; if (at != vka_n_rp) { at = vka_n_rp; kept = later_kept(rt); } return kept; }   // the open pass's, looked up once
static int later_depth_ok(const vka_dstate *d, const p_set_rt *rt) { return !rt->depth || rt->n <= 0 || !(d->ds.dt || d->ds.st) || vka_tex_kept(rt->depth); }
static int later_writes(vka_shader *const sh[VKA_NSTAGE]) { for (int st = 0; st < 5; st++) if (sh[st] && vkpp_binds_write(sh[st]->b, sh[st]->e->bind_count)) return 1; return 0; }
// Whether a draw names one of these targets, or samples one through a bound handle (reads 1: a draw, 2: a dispatch)
static int later_names(const uint64_t *set, int n, const vka_dstate *d, const p_set_rt *rt, int reads) {
    for (int i = 0; i < 9; i++) { const tex_t *t = !rt ? NULL : i == 8 ? rt->depth : i < rt->n ? rt->color[i] : NULL; for (int k = 0; t && k < n; k++) if (set[k] == t->serial) return 1; }
    for (int st = rt || reads == 1 ? 0 : 5; reads && st < (reads == 1 ? 5 : 6); st++) for (int i = 0; (st < 5 ? d->bst[st] : d->cprog) && i < VKA_NTEX + 32; i++) {
        uint64_t h = i < VKA_NTEX ? d->b.tex[st][i] : d->b.img[st][i - VKA_NTEX]; if (!h) continue;
        uint64_t seq, s = vka_tex_id_serial((int)(h & 0xfffff), &seq); for (int k = 0; s && k < n; k++) if (set[k] == s) return 1;
    }
    return 0;
}
static int later_set(uint64_t *set, int n, int cap, const later *e) { for (int i = 0; i < 9; i++) { int k = 0; if (!e->target[i]) continue; while (k < n && set[k] != e->target[i]) k++; if (k == n && n < cap) set[n++] = e->target[i]; } return n; }
static int later_targets(uint64_t *set, int cap) { int n = 0; for (later *e = g_lt; e; e = e->next) if (!e->dead) n = later_set(set, n, cap, e); return n; }
static int later_into(uint64_t serial) { for (later *e = g_lt; e && serial; e = e->next) for (int i = 0; i < 9 && !e->dead; i++) if (e->target[i] == serial) return 1; return 0; }
static int later_reads(uint64_t serial, int all) { for (later *e = g_lt; e && serial; e = e->next) if ((all || e->exact) && !e->dead && later_id(e, serial)) return 1; return 0; }
// Work done now writes t (write) or reads it for good: the kept draws it depends on come first, and those before them
static void later_do(const uint64_t *serial, int n, int write) {
    uint64_t need[64]; int nn = 0, more = 0;
    for (int i = 0; i < n && nn < 64; i++) if (later_into(serial[i]) || (write && later_reads(serial[i], 0))) need[nn++] = serial[i];
    if (!nn || g_lt_run) return;
    for (later *e = g_lt; e && write; e = e->next) if (e->exact && !e->dead && later_id(e, serial[0])) { e->need = 1; nn = later_set(need, nn, 64, e); }
    do {
        more = 0;
        for (later *e = g_lt; e; e = e->next) {
            int hit = 0; for (int i = 0; i < 9; i++) for (int k = 0; k < nn; k++) hit |= e->target[i] && e->target[i] == need[k];
            if (!hit || e->need == 2) continue;
            e->need = 2; more = 1; nn = later_set(need, nn, 64, e);
            for (int i = 0; e->exact && i < e->nid && nn < 64; i++) { int k = 0; while (k < nn && need[k] != e->id[i].serial) k++; if (k == nn && later_into(e->id[i].serial)) need[nn++] = e->id[i].serial; }
        }
    } while (more);
    g_lt_kill = write ? serial[0] : 0; vka_later_run(); g_lt_kill = 0;
}
static void later_settle(const tex_t *t) { if (t && vka_later_n) later_do(&t->serial, 1, 1); }
static void later_settle_rt(const p_set_rt *rt) { for (int i = 0; i < 9; i++) later_settle(i == 8 ? rt->depth : i < rt->n ? rt->color[i] : NULL); }
static void later_settle_reads(const vka_dstate *d, int reads) {
    uint64_t set[64], hit[64]; int n = later_targets(set, 64), h = 0;
    for (int i = 0; i < n; i++) if (later_names(&set[i], 1, d, NULL, reads)) hit[h++] = set[i];
    if (h) later_do(hit, h, 0);
}
// A draw while others are kept: 1 = it must be kept too
static int later_due(const vka_dstate *d, const p_set_rt *rt, const p_draw *dw, const p_draw_idx *di) {
    uint64_t set[64]; int n = later_targets(set, 64), due = later_names(set, n, d, rt, 0), reads = !due && later_kept(rt);
    if (!due && !reads) return 0;
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0; for (int st = 0; st < 5; st++) resolve(d->bst[st], st, &sh[st], &bad);
    if (reads && !(due = later_names(set, n, d, NULL, 1)) && !bad) {   // (a handle in a buffer)
        static vka_dstate c; c = *d; vka_draw_words(&c.b, dw, di); walk_all(&c, sh);
        for (int st = 0; st < 5; st++) for (int i = 0; sh[st] && i < g_wk.n[st] && !due; i++) if (g_wk.r[st][i].tid > 0) { uint64_t seq, s = vka_tex_id_serial(g_wk.r[st][i].tid, &seq); for (int k = 0; s && k < n; k++) due |= set[k] == s; }
    }
    return due && !later_writes(sh);
}
static later *later_new(const vka_dstate *d, const p_set_rt *rt, const p_scissor *sc, int has_sc) {   // under the lock
    later *e = vka_later_n < LATER_MAX ? calloc(1, sizeof *e) : NULL; if (!e) return NULL;
    uint64_t vka_frame(void), f = vka_frame();
    e->rt = *rt; e->sc = *sc; e->has_sc = has_sc; e->origin = vka_queue_origin_ll(); e->origin_dev = vka_origin_ll(); e->zero = vka_depth_zero(); e->t0 = now_ns(); if (d) e->d = *d;
    e->d.shading.tex = NULL;
    for (int i = 0; i < 9; i++) {
        const tex_t *t = i == 8 ? rt->depth : i < rt->n ? rt->color[i] : NULL; if (!t) continue;
        e->all[i] = t->serial; if (i < 8 || rt->n <= 0 || !d || d->ds.dt || d->ds.st) e->target[i] = t->serial;   // (a depth it does not use only stays bound)
        if (e->target[i]) vka_tex_frame_drawn(t->serial);
        later_tex *own = e->tt[i] = later_target(t); if (!own) { free(e); return NULL; }
        if (e->target[i] && own->frame != f) { own->frame = f; own->frames++; }
        if (i == 8) e->rt.depth = &own->t; else e->rt.color[i] = &own->t;
    }
    return e;
}
static void later_add(later *e) { pthread_mutex_lock(&g_lt_list); *g_lt_end = e; g_lt_end = &e->next; pthread_mutex_unlock(&g_lt_list); vka_later_n++; g_lt_taken++; }
static int later_keep(const vka_dstate *d, const p_set_rt *rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    later *e = later_new(d, rt, sc, has_sc); if (!e) return 0;
    e->idx = di != NULL; g_lt_ncp = 0;
    if (dw) e->dw = *dw; else e->di = *di;
    int ok = 1; uint64_t last = 0;   // the vertices the draw reads: [0, last)
    if (dw) last = (uint64_t)dw->first + (uint64_t)dw->count;
    else {
        unsigned sz = 1u << (di->itype & 3); uint64_t n = (uint64_t)di->count * sz; uint8_t t[4096];
        for (uint64_t o = 0; o < n && n <= LATER_COPY; o += sizeof t) {
            size_t k = n - o < sizeof t ? n - o : sizeof t; if (!cpu_read(di->ibuf + o, t, k)) break;
            for (size_t i = 0; i + sz <= k; i += sz) { uint32_t v = 0; memcpy(&v, t + i, sz); if (!(d->restart.on && v == d->restart.index) && v + 1ull > last) last = v + 1ull; }
        }
        ok = later_move(&e->di.ibuf, n); last += di->base_vertex > 0 ? (uint64_t)di->base_vertex : 0;
        if (n > LATER_COPY || last <= 1) last = UINT32_MAX;   // (all zero: not readable, or the GPU writes them)
    }
    uint64_t inst = dw ? (uint64_t)dw->base_instance + (dw->instances > 0 ? dw->instances : 1) : (uint64_t)di->base_instance + (di->instances > 0 ? di->instances : 1);
    for (int st = 0; st < d->nstream && st < 16 && ok; st++) {
        uint64_t end = 0; for (int i = 0; i < d->nattr && i < 32; i++) if (d->attr[i].stream == (unsigned)st && d->attr[i].offset + 16ull > end) end = d->attr[i].offset + 16ull;   // (16: the largest format)
        uint64_t n = (uint64_t)d->stream[st].stride * (d->stream[st].divisor ? inst : last) + end;
        if (n < d->vbuf[st].size) { if (n <= LATER_COPY) e->d.vbuf[st].size = n; } else n = d->vbuf[st].size;
        ok = later_move(&e->d.vbuf[st].address, n);
    }
    for (int st = 0; st < 5 && ok; st++) if (d->bst[st]) {
        e->ps[st] = d->bst[st]->serial;
        for (int i = 0; i < 16 && ok; i++) ok = later_move(&e->d.b.ubo[st][i].addr, d->b.ubo[st][i].size) && later_move(&e->d.b.ssbo[st][i].addr, d->b.ssbo[st][i].size);
        e->d.s_ubo[st] = vka_stamp();
        e->d.s_ssbo[st] = vka_stamp();
    }
    e->d.s_vbuf = vka_stamp(); e->d.bind_gen++;
    e->d.dstate_id = vka_stamp(); e->d.dirty = VKA_DF_ALL; e->d.pso_dirty = VKA_PF_ALL; e->d.vb_dirty = VKA_VB_DIRTY_ALL;
    if (!ok) { free(e); memset(g_lt_memo, 0, sizeof g_lt_memo); VRED_ONCE("draws made up later: no room for another one's buffers"); return 0; }   // (copies named by the memo were not recorded)
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0; for (int st = 0; st < 5; st++) resolve(d->bst[st], st, &sh[st], &bad);
    e->exact = !bad;
    if (e->exact) { vka_draw_words(&e->d.b, dw, di); walk_all(&e->d, sh); }
    for (int st = 0; st < 5; st++) if (d->bst[st]) for (int i = 0; i < (e->exact ? sh[st] ? g_wk.n[st] : 0 : VKA_NTEX + 32) && e->nid < LATER_IDS; i++) {
        uint32_t h = e->exact ? (uint32_t)(g_wk.r[st][i].tid > 0 ? g_wk.r[st][i].tid : 0) : (uint32_t)(i < VKA_NTEX ? d->b.tex[st][i] : d->b.img[st][i - VKA_NTEX]) & 0xfffff; int k = 0;
        while (h && k < e->nid && e->id[k].id != h) k++;
        if (h && k == e->nid) { e->id[k].id = h; e->id[k].ver = vka_tex_id_ver((int)h); e->id[k].serial = vka_tex_id_serial((int)h, &e->id[k].seq); later_tex *x = later_node(e->id[k].serial); e->id[k].made = x ? x->made : 0; e->nid++; }
    }
    vka_rp_end(); inst_reset();   // (the pass's inline updates are in memory now, before the copies)
    for (int i = 0; i < g_lt_ncp; i++) vka_buf_copy(g_lt_cp[i].src, g_lt_cp[i].at, g_lt_cp[i].n);
    vka_barrier(g_cb); later_add(e); return 1;
}
static int later_take(const vka_dstate *d, const p_set_rt *rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    pthread_mutex_lock(&g_lt_mu); int ok = later_keep(d, rt, sc, has_sc, dw, di); vka_later_unlock(); return ok;
}
uint64_t vka_later_taken(void) { return g_lt_taken; }   // (tests)
void vka_later_part(void) { memset(g_lt_memo, 0, sizeof g_lt_memo); }   // a new part of a submission: the game may have written its buffers since
// Draws what can be drawn; a pipeline that is not ready is waited for only where need says so
void vka_later_run(void) {
    uint64_t vka_frame(void);
    if (!vka_later_n) {   // the copies' blocks are free again once all that was recorded until a few frames after their last use is done
        if (!g_lt_dirty) return;
        if (!g_lt_fence) { if (!g_lt_idle) g_lt_idle = vka_frame() + 4; else if (vka_frame() >= g_lt_idle) g_lt_fence = vka_fence_last(); }
        else if (vka_done() >= g_lt_fence) { for (int i = 0; i < g_lt_nb; i++) g_lt_b[i].used = 0; g_lt_dirty = 0; g_lt_fence = g_lt_idle = 0; }
        return;
    }
    if (g_lt_run || !g_cb || vka_hung()) return;
    pthread_mutex_lock(&g_lt_mu);
    uint64_t held[64], at_rt[9] = {0}, drawn = 0, lost = 0, t0 = g_lt->t0, now = now_ns(); int nh = 0, full = vka_later_n >= LATER_MAX;
    g_lt_run = 1; g_lt_fence = g_lt_idle = 0; vka_rp_end(); vka_dyn_invalidate(); int oq = vka_oq_pause(); static uint64_t run; run++;
    later *next, *done = NULL;
    for (later *e = g_lt; e && !vka_hung(); e = next) {
        next = e->next; int out = e->dead, wait = 0, giveup = full || now - e->t0 > LATER_S * 1000000000ull;
        for (int i = 0; i < 9; i++) giveup |= e->target[i] && e->tt[i]->frames > LATER_FRAMES;
        giveup |= !later_kept(&e->rt);   // (known by now as drawn every frame)
        for (int st = 0; st < 5 && !out; st++) if (e->d.bst[st] && e->d.bst[st]->serial != e->ps[st]) out = 1;
        for (int k = 0; k < nh && !out; k++) { wait |= later_id(e, held[k]); for (int i = 0; i < 9; i++) wait |= e->target[i] == held[k]; }
        for (int i = 0; i < 9 && !out; i++) if (e->target[i] && e->tt[i]->hold == run) wait = 1;
        if (!out && !wait && (e->origin != vka_queue_origin_ll() || e->origin_dev != vka_origin_ll() || e->zero != vka_depth_zero())) { if (giveup) out = 1; else wait = 1; }
        if (!out && !wait && !e->op) {
            vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
            for (int st = 0; st < 5; st++) if (!resolve(e->d.bst[st], st, &sh[st], &bad)) out = 1;
            if (bad & VKA_BAD_MISSING) { if (giveup) out = 1; else wait = 1; }
            else if (bad || out || later_writes(sh)) out = 1;
            else {
                vka_draw_words(&e->d.b, e->idx ? NULL : &e->dw, e->idx ? &e->di : NULL); walk_all(&e->d, sh);
                for (int st = 0; st < 5 && !out; st++) for (int i = 0; sh[st] && i < g_wk.n[st] && !out; i++) for (int k = 0; k < e->nid; k++) if (g_wk.r[st][i].tid == (int)e->id[k].id) {
                    uint64_t seq; later_tex *x = later_node(e->id[k].serial); out = vka_tex_id_ver((int)e->id[k].id) != e->id[k].ver || vka_tex_id_serial((int)e->id[k].id, &seq) != e->id[k].serial || seq > e->id[k].seq + (x ? x->made - e->id[k].made : 0) || e->id[k].seq == UINT64_MAX; break;
                }
            }
        }
        if (!out && !wait) {
            if (memcmp(at_rt, e->all, sizeof at_rt)) { vka_rp_end(); memcpy(at_rt, e->all, sizeof at_rt); }
            uint64_t wr[9][4], w2[4]; for (int i = 0; i < 9; i++) if (e->all[i]) vka_tex_wr(e->all[i], wr[i], 0);   // (the frames in which the game drew its pictures: these draws are none)
            if (e->op) vka_later_op(e->op, e->arg, e->op_size, &e->rt, &e->sc, e->has_sc);
            else {
                vka_pso_defer = e->need ? -1 : 1; g_lt_wait = 0;
                draw_body(&e->d, &e->rt, 1, &e->sc, e->has_sc, e->idx ? NULL : &e->dw, e->idx ? &e->di : NULL);
                vka_pso_defer = 0; wait = g_lt_wait;
            }
            for (int i = 0; i < 9; i++) if (e->all[i]) { vka_tex_wr(e->all[i], w2, 0); e->tt[i]->made += w2[3] - wr[i][3]; vka_tex_wr(e->all[i], wr[i], 1); }
            if (!wait) { drawn++; out = 2; }
        }
        e->need = 0; for (int i = 0; i < 9 && !out; i++) if (g_lt_kill && e->target[i] == g_lt_kill) out = 1;   // (it would come over the new content)
        if (!out) { nh = later_set(held, nh, 64, e); for (int i = 0; i < e->nid; i++) { later_tex *x = later_node(e->id[i].serial); if (x) x->hold = run; } continue; }
        lost += out == 1;
        pthread_mutex_lock(&g_lt_list); later **at = &g_lt; while (*at != e) at = &(*at)->next;
        *at = next; if (!next) g_lt_end = at; pthread_mutex_unlock(&g_lt_list);
        vka_later_n--; e->next = done; done = e;   // (the open pass may still name its targets)
    }
    vka_rp_end(); vka_dyn_invalidate(); rp_miss_reset(); vka_oq_resume(oq); if (drawn) vka_barrier(g_cb);
    while (done) { later *n = done->next; free(done); done = n; }
    if (!vka_later_n) while (g_lt_tex) { later_tex *n = g_lt_tex->next; free(g_lt_tex); g_lt_tex = n; }
    if (!vka_later_n) vka_later_part();   // (GPU writes are counted only while draws are kept)
    g_lt_run = 0; g_lt_drawn += drawn; g_lt_lost += lost; vka_later_unlock();
    static unsigned lines; if (drawn + lost && lines++ < 64)
        VLOG("draws made up later: %llu drawn, %llu left out, %d still wait (the oldest was kept %.0f ms; so far %llu kept, %llu drawn, %llu left out; DM_VK_DRAW_LATER)", (unsigned long long)drawn, (unsigned long long)lost, vka_later_n,
             (now_ns() - t0) / 1e6, (unsigned long long)g_lt_taken, (unsigned long long)g_lt_drawn, (unsigned long long)g_lt_lost);
}
// A clear of colour target ci (8: the depth) of rt. whole: every channel. Kept draws it covers are dropped; 1 = others go into that target before it, so the clear is kept too
int vka_later_clear(const p_set_rt *rt, const p_scissor *sc, int has_sc, int ci, int whole, uint32_t op, const void *arg, uint32_t size) {
    if (g_lt_run) return 0;
    const tex_t *t = ci == 8 ? rt->depth : ci >= 0 && ci < rt->n && ci < 8 ? rt->color[ci] : NULL; int left = 0; if (!t) return 0;
    const view_t *v = ci == 8 ? &rt->dview : &rt->cview[ci]; int hv = ci == 8 ? rt->has_dview : rt->has_cview[ci];
    pthread_mutex_lock(&g_lt_mu); int read = later_reads(t->serial, 1);   // (what is read before the clear is not dropped)
    for (later *e = g_lt; e; e = e->next) {
        if (e->dead) continue;
        for (int i = 0; i < 9; i++) if (e->target[i] == t->serial) {
            const view_t *ev = i == 8 ? &e->rt.dview : &e->rt.cview[i]; int ehv = i == 8 ? e->rt.has_dview : e->rt.has_cview[i], colour = 0;
            int cover = whole && !read && !!hv == !!ehv && (!hv || view_same(v, ev)) && (!has_sc || (sc->x <= 0 && sc->y <= 0 && sc->x + sc->w >= t->d.width && sc->y + sc->h >= t->d.height)
                || (e->has_sc && sc->x <= e->sc.x && sc->y <= e->sc.y && sc->x + sc->w >= e->sc.x + e->sc.w && sc->y + sc->h >= e->sc.y + e->sc.h));
            for (int k = 0; k < 8; k++) if (e->target[k]) colour |= 1 << k;
            if (cover && (i < 8 || !colour)) { e->cleared |= 1u << i; if (!colour || (e->cleared & (unsigned)colour) == (unsigned)colour) e->dead = 1; }   // (a depth it also wrote goes with it: a pass whose colours are cleared starts anew)
            if (!e->dead) left = 1;
        }
    }
    p_set_rt one = *rt; if (ci != 8) one.depth = NULL; else one.n = 0;
    for (int i = 0; i < 8; i++) if (i != ci) one.color[i] = NULL;
    later *k = left && size <= LATER_CLEAR ? later_new(NULL, &one, sc, has_sc) : NULL;
    if (k) { k->op = op; k->op_size = size; memcpy(k->arg, arg, size); later_add(k); }
    vka_later_unlock();
    if (!k) later_settle(t);
    return k != NULL;
}
void vka_later_write(const tex_t *t) { later_settle(t); }   // a copy or the like into t
// A dispatch with d's bindings: what it reads first, and every bound image when its shader writes memory (ponytail: not an image named by a handle in a buffer)
void vka_later_dispatch(const vka_dstate *d) {
    later_settle_reads(d, 2);
    vka_shader *sh = NULL; unsigned bad = 0; if (!vka_later_n || !d->cprog || !resolve(d->cprog, 5, &sh, &bad) || !sh || !vkpp_binds_write(sh->b, sh->e->bind_count)) return;
    for (int i = 0; i < 32 && vka_later_n; i++) if (d->b.img[5][i]) { uint64_t seq, s = vka_tex_id_serial((int)(d->b.img[5][i] & 0xfffff), &seq); if (s) later_do(&s, 1, 1); }
}
// Work that reads a picture for good: a copy from it
void vka_later_read(uint64_t serial) { later_do(&serial, 1, 0); }
int vka_later_running(void) { return g_lt_run; }
