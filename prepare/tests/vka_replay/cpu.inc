static pool_t test_pool;
static uint8_t storage[4096];
static vka_img over = {.mem=storage, .gpu_owned=1};
static int first_use = 1, gpu_over;
enum { UNCACHED = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED, CACHED = NVN_MEMORY_POOL_FLAGS_CPU_CACHED, NOACCESS = NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS };
static int mode(int comp, int sampled, unsigned flags) {
    tex_t t = {.mem = storage, .pool = &test_pool, .serial = 1, .d = {.flags = flags, .target = NVN_TEXTURE_TARGET_2D, .samples = 1, .levels = 1, .width = 32, .height = 32}, .L = {.size = 4096}};
    vka_fmt f = {.bw=comp ? 4 : 1, .bh=comp ? 4 : 1, .bpb=comp ? 16 : 4};
    if (first_use < 0) { assert(!unsetenv("DM_VK_STORAGE_FIRST_USE")); vka_env_gen++; }
    else set_number("DM_VK_STORAGE_FIRST_USE", first_use);
    if (gpu_over && !over.live_ix) live_add(&over);
    if (!gpu_over && over.live_ix) live_del(&over);
    return storage_mode(&t, storage, &f, 0, sampled);
}
static void storage_test(int second) {
    nvn2 = second;
    static const unsigned pools[] = {UNCACHED, CACHED, NOACCESS};
    for (int p = 0; p < 3; p++) for (int bits = 0; bits < 16; bits++) {
        test_pool_flags = pools[p]; storage[0] = bits & 1; flushed = bits >> 1 & 1; gpu_over = bits >> 2 & 1; int comp = bits >> 3;
        dirty_upload = 0; int off = mode(comp, 1, 0);
        // What the GPU drew over the same storage stays; a pool the CPU cannot write is never followed
        if (test_pool_flags == NOACCESS) assert(off != ST_TRACK);
        if (gpu_over && !(comp && storage[0])) assert(off != ST_TRACK);
        // The CPU can fill it now or later: followed with no profile key
        if (test_pool_flags != NOACCESS && !gpu_over && (comp || test_pool_flags == UNCACHED || flushed || nvn2)) assert(off == ST_TRACK);
        // The key only decides one case any more: a Switch 1 uncompressed texture in a cached pool that nothing flushed
        dirty_upload = 1; int on = mode(comp, 1, 0); dirty_upload = 0;
        int open = !nvn2 && !comp && test_pool_flags == CACHED && !flushed && !gpu_over;
        assert((on != off) == open);
        // DM_VK_STORAGE_FIRST_USE=2 decides that case as the key does, but ends the following at a draw, and changes no other
        first_use = 2; int all = mode(comp, 1, 0); assert(all == on && (!open || g_follow)); int nonsample = mode(comp, 0, 0);
        first_use = 1; assert(nonsample == mode(comp, 0, 0));
        first_use = -1; assert(mode(comp, 1, 0) == all); first_use = 1;   // with nothing set, every game gets that
        // A render target, copy destination or shader image first: decided as before
        int first = mode(comp, 0, 0);
        assert(first == (comp && storage[0] && test_pool_flags != NOACCESS ? ST_TRACK :
                         storage[0] && (comp || test_pool_flags != CACHED || flushed) ? ST_FILL : ST_ZERO));
        assert(mode(comp, 1, NVN_TEXTURE_FLAGS_COMPRESSIBLE) != ST_TRACK);
        assert(mode(comp, 1, NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE) != ST_TRACK);
        // IMAGE permits a future store. A first read of coherent storage must see later CPU fills too.
        int coherent = test_pool_flags == UNCACHED || (nvn2 && test_pool_flags == CACHED);
        int image = mode(comp, 1, NVN_TEXTURE_FLAGS_IMAGE);
        assert((image == ST_TRACK) == (coherent && !gpu_over));
        if (image == ST_TRACK) assert(g_follow);
        assert(mode(comp, 0, NVN_TEXTURE_FLAGS_IMAGE) != ST_TRACK);
        assert(mode(comp, 1, NVN_TEXTURE_FLAGS_SPARSE) == off);   // the flag alone, in an ordinary pool, says nothing (test_vka_sparse_flag.py)
    }
    // A small mip chain in a cached pool is tracked from a first draw too, on both consoles: only then is the drawing written back for a CPU that moves it
    { static uint8_t tile[0x34600]; vka_fmt rg = {.bw = 1, .bh = 1, .bpb = 2};
      tex_t c = {.mem = tile, .pool = &test_pool, .serial = 3, .d = {.flags = NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT, .target = NVN_TEXTURE_TARGET_2D, .samples = 1, .format = NVN_FORMAT_RG8, .levels = 9, .width = 260, .height = 260, .depth = 1}};
      nvn_tex_layout(&c.d, &c.L); assert(c.L.size == sizeof tile); first_use = -1; mode(0, 0, 0); first_use = 1; test_pool_flags = CACHED;
      assert(storage_mode(&c, tile, &rg, 0, 0) == ST_TRACK);
      test_pool_flags = UNCACHED; assert(storage_mode(&c, tile, &rg, 0, 0) != ST_TRACK); test_pool_flags = CACHED;
      c.d.flags = 0; assert(storage_mode(&c, tile, &rg, 0, 0) == ST_ZERO);   // (an ordinary target: no write-back, so nothing is read from its storage)
      c.d.flags = NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT; set_number("DM_VK_STORAGE_FIRST_USE", 0); assert(storage_mode(&c, tile, &rg, 0, 0) == ST_ZERO); }
    // An evicted render target made again over empty storage has lost its content, tracked or not: the eviction rule must still learn from it
    test_pool_flags = UNCACHED; flushed = gpu_over = 0; tex_t t = {.mem=storage, .L.size=sizeof storage};
    storage[0] = 0; assert(mode(0, 1, 0) == ST_TRACK && starts_empty(&t, ST_TRACK) && starts_empty(&t, ST_ZERO));
    storage[0] = 1; assert(mode(0, 1, 0) == ST_TRACK && !starts_empty(&t, ST_TRACK) && !starts_empty(&t, ST_FILL));
    // A drawn image that only overlaps the storage, from before its start or inside it, keeps a new texture from following; one that ends where it starts, or was finalized, does not
    static uint8_t mem[3 * 4096]; storage[0] = 1;
    vka_img big = {.mem = mem, .gpu_owned = 1, .refs = 1, .gpu_last = 5, .L = {4097}}, in = {.mem = mem + 6000, .gpu_owned = 1, .refs = 1, .gpu_last = 9, .L = {16}};
    gpr_add(&g_gpr, &in); gpr_add(&g_gpr, &big); gpr_add(&g_gpr, &big); assert(g_gpr.n == 2 && g_gpr.v[0] == &big);
    assert(gpu_drawn_over(mem + 4096, 4096, NULL) == 9 && gpu_drawn_over(mem + 4096, 100, NULL) == 5 && gpu_drawn_over(mem + 4097, 100, NULL) == 0);
    in.refs = 0; assert(gpu_drawn_over(mem + 4096, 4096, NULL) == 5); in.refs = 1;
    tex_t o = {.mem = mem + 4096, .pool = &test_pool, .serial = 2, .d = {.target = NVN_TEXTURE_TARGET_2D, .samples = 1, .levels = 1}, .L = {.size = 4096}}; vka_fmt f = {.bw=1, .bh=1, .bpb=4};
    o.d.flags = NVN_TEXTURE_FLAGS_IMAGE;
    assert(storage_mode(&o, o.mem, &f, 0, 1) != ST_TRACK);
    o.d.flags = 0;
    if (!nvn2) assert(storage_mode(&o, o.mem, &f, 0, 1) != ST_TRACK && !g_follow);
    // Followed since before a draw over its storage: the CPU's next write there is not uploaded and the following ends. Its own draws, older ones and the key's textures do not end it
    vka_img im = {.mem = mem + 4096, .refs = 1, .track = 1, .follow = 1, .mode = ST_TRACK, .up_rp = 10, .L = {4096}};
    assert(!follow_ends(&im)); in.gpu_last = 10;
    im.follow = 0; assert(!follow_ends(&im) && im.track); im.follow = 1;
    assert(follow_ends(&im) && !im.track && im.mode == ST_FILL);
    gpr_del(&g_gpr, &big); gpr_del(&g_gpr, &big); gpr_del(&g_gpr, &in); assert(!g_gpr.n);
    assert(storage_mode(&o, o.mem, &f, 0, 1) == ST_TRACK && g_follow == !nvn2);
    // =2: a drawn target that only overlaps the storage still keeps a texture in a cached pool from following
    if (!nvn2) { set_number("DM_VK_STORAGE_FIRST_USE", 2); test_pool_flags = CACHED; flushed = 0; over = (vka_img){.mem = o.mem, .gpu_owned = 1, .refs = 1, .gpu_last = 3, .L = {16}};
        assert(storage_mode(&o, o.mem, &f, 0, 1) == ST_TRACK && g_follow); gpr_add(&g_gpr, &over); assert(storage_mode(&o, o.mem, &f, 0, 1) != ST_TRACK); }
    first_use = 0; test_pool_flags = UNCACHED; storage[0] = flushed = gpu_over = 0;   // the switch turns the rule off
    assert(mode(0, 1, NVN_TEXTURE_FLAGS_IMAGE) == ST_ZERO);
    assert(mode(1, 1, 0) == ST_ZERO);
}

static uint8_t m[0x10000];
static void add(vka_img *i) { i->serial = (uint64_t)g_nlive + 1; i->inited = i->samples = 1; live_add(i); }
static int took(uint64_t off, uint64_t n) { g_nredo = 0; vka_tex_flushed(m + off, n); flush_drain_locked();
    for (int i = 0; i < g_nredo; i++) for (int j = 0; j < g_nlive; j++) if (g_live[j]->serial == g_redo[i]) g_live[j]->cpu_dirty = 0;   // (as the prepare's upload does)
    return g_nredo; }
static void flush_test(void) {
    vka_img c = {.mem = m + 0x3000, .L = {0x1000}}, big = {.mem = m, .L = {0x8000}}, b = {.mem = m + 0x2000, .L = {0x1000}}, a = {.mem = m + 0x1000, .L = {0x1000}};
    add(&c); add(&b); add(&a);
    // Refusing the sorted address index must leave the same exact matches.
    vka_tex_flushed(b.mem, 0x1000);
    fail_room_allocation = 1;
    flush_drain_locked();
    assert(g_nredo == 1 && g_redo[0] == b.serial && !a.follow && !c.follow);
    b.cpu_dirty = g_nredo = 0;
    fail_room_allocation = 0;
    // A previous flush over c is still in the pool history. If the queue cannot grow,
    // only a is newly published. The subsequent GPU write to b must also win.
    published_range = c.mem;
    for (int i = 0x8000; i < 0xa000; i += 2) vka_tex_flushed(m + i, 1);
    fail_room_allocation = 1;
    vka_tex_flushed(a.mem, 16); assert(g_flr_oom);
    vka_tex_flushed(b.mem, 16); b.gpu_owned = 1;
    flush_drain_locked();
    assert(g_nredo == 1 && g_redo[0] == a.serial && !b.cpu_dirty && !c.follow && !g_flr_oom);
    b.gpu_owned = 0;
    a.cpu_dirty = a.follow = g_nredo = fail_room_allocation = 0; published_range = NULL;
    // Refuse the second half of the index. Do not publish partial capacity or lose the
    // result of the first realloc. A later attempt can still build the index.
    fail_nth_growth = 2;
    assert(!by_sorted() && !g_bycap && g_by && !g_by_end);
    assert(took(0x2000, 0x1000) == 1 && g_redo[0] == b.serial && b.follow && !a.follow && !c.follow);   // the neighbours that only touch the range are left
    assert(took(0x2fff, 2) == 2 && took(0x9000, 16) == 0);
    add(&big); assert(took(0x7000, 16) == 1 && g_redo[0] == big.serial);   // it starts before all the others and still reaches the range
    big.pdead = 1;
    // What the GPU made, or drew over, or what is followed already stays as it is
    int *no[] = {&b.gpu_owned, &b.track, &b.cpu_dirty, &b.wt, &b.is_video, &b.pdead};
    for (unsigned i = 0; i < sizeof no / sizeof *no; i++) { *no[i] = 1; assert(!took(0x2000, 0x1000)); *no[i] = 0; assert(took(0x2000, 0x1000) == 1); }
    b.vpool = &a; assert(!took(0x2000, 0x1000)); b.vpool = NULL;
    vka_img target = {.mem=b.mem, .gpu_owned=1, .refs=1, .gpu_last=1, .L.size=16};
    gpr_add(&g_gpr, &target);
    assert(!took(0x2000, 0x1000));
    gpr_del(&g_gpr, &target);
    assert(took(0x2000, 0x1000) == 1);
    b.par = &a; assert(!took(0x2000, 0x1000)); b.par = NULL; b.inited = 0; assert(!took(0x2000, 0x1000)); b.inited = 1; b.d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE; assert(!took(0x2000, 0x1000)); b.d.flags = 0;
    // Asked when the submission is prepared: a draw recorded after the flush counts
    g_nredo = 0; vka_tex_flushed(b.mem, 16); b.gpu_owned = 1; flush_drain_locked(); assert(!g_nredo); b.gpu_owned = 0;
    vka_tex_flushed(b.mem, 16); vka_tex_flushed(c.mem, 16); vka_tex_flushed(b.mem + 64, 16); flush_drain_locked(); assert(g_nredo == 2); b.cpu_dirty = c.cpu_dirty = g_nredo = 0;   // once per submission
    // Two independently updated regions can alternate for a whole load without a submission.
    // Keep the gap intact. A GPU write after either burst must still win.
    for (int i = 0; i < 65536; i++) { vka_tex_flushed(a.mem, 16); vka_tex_flushed(c.mem, 16); }
    assert(g_nflr == 2 && !g_nredo);
    a.gpu_owned = 1; flush_drain_locked();
    assert(g_nredo == 1 && g_redo[0] == c.serial && !b.cpu_dirty);
    a.gpu_owned = c.cpu_dirty = g_nredo = 0;
    // A copy source first made after a burst can start as ST_FILL. Its initial upload
    // alone cannot follow later CPU edits. Do not lose its range during compaction.
    vka_img late = {.mem = m + 0x5000, .L = {0x1000}, .mode = ST_FILL};
    vka_tex_flushed(late.mem, 16);
    for (int i = 0x8000; i < 0x10000; i += 2) vka_tex_flushed(m + i, 1);
    add(&late); flush_drain_locked();
    assert(g_nredo == 1 && late.cpu_dirty && late.follow && !a.cpu_dirty && !b.cpu_dirty && !c.cpu_dirty);
    live_del(&late); g_nredo = 0;
    // More disjoint flushes than fit in the small queue. Keep a and c pending, never b.
    for (int pass = 0; pass < 2; pass++) {
        vka_tex_flushed(a.mem, 16); vka_tex_flushed(c.mem, 16);
        for (int i = 0x8000; i < 0x10000; i += 2) vka_tex_flushed(m + i, 1);
        assert(!g_nredo && !a.cpu_dirty && !c.cpu_dirty);
        a.gpu_owned = pass; flush_drain_locked();
        assert(g_nredo == 2 - pass && !b.cpu_dirty && a.cpu_dirty == !pass && c.cpu_dirty);
        a.gpu_owned = a.cpu_dirty = c.cpu_dirty = g_nredo = 0;
        flush_drain_locked(); assert(!g_nredo);
    }
    // Interleaving more ranges than the fast path remembers must still stay compact.
    for (int i = 0; i < 65536; i++) vka_tex_flushed(m + 0x8000 + (i % 128) * 2, 1);
    assert(g_flrcap <= 4096 && !g_flr_oom);
    flush_drain_locked(); assert(!g_nredo);
    // Pieces one after the other are one range; an image freed since is not looked at
    vka_tex_flushed(b.mem, 16); vka_tex_flushed(b.mem + 16, 16); assert(g_nflr == 1); vka_tex_flushed(c.mem + 64, 16); assert(g_nflr == 2);
    live_del(&b); flush_drain_locked(); assert(g_nredo == 1 && g_redo[0] == c.serial && !g_nflr);
    set_number("DM_VK_FLUSH_FOLLOW", 0); assert(!took(0x1000, 0x1000) && !g_nflr);
}
