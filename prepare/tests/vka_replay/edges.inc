static void check_edges(uintptr_t pg) {
    block_size = pg;
    uint64_t skips = mtl_pkg_edge_skips();
    static uint8_t pool[5 * 262144];
    uint8_t *p = pool + pg - (uintptr_t)pool % pg + 512;
    vka_img im = {.mem=p, .span=&generation, .stamp=generation, .L={.size=2 * pg}};
    watch_lo = (uintptr_t)p;
    watch_hi = watch_lo + im.L.size;
    hashed = 0;
    img_edges_take(&im);
    assert(im.edged == EDGE_PARTIAL && hashed == pg);
    wrote((uintptr_t)p - 1);  // neighbour in the first shared block
    hashed = 0;
    assert(img_edges_clean(&im) && hashed == pg && im.stamp == generation);
    hashed = 0;
    wrote((uintptr_t)p + pg);
    assert(!img_edges_clean(&im) && !hashed);
    img_edges_take(&im);
    assert(!im.edged && !hashed);
    im.stamp = generation;
    img_edges_take(&im);
    (*p)++;
    wrote((uintptr_t)p);
    hashed = 0;
    assert(!img_edges_clean(&im) && hashed == pg - 512);
    (*p)--;
    p[2 * pg - 1]++;
    wrote((uintptr_t)p + 2 * pg - 1);
    assert(!img_edges_clean(&im));
    p[2 * pg - 1]--;
    uint64_t before = im.stamp;
    hash_race = 1;  // a write after reading a shared block must not be accepted
    assert(!img_edges_clean(&im) && im.stamp == before);
    im.stamp = generation;
    img_edges_take(&im);
    assert(!im.edged);
    hash_race = 0;
    assert(mtl_pkg_edge_skips() == skips + 1);  // only the neighbour's write
    im.L.size = 32; watch_hi = watch_lo + im.L.size;
    im.stamp = generation;
    img_edges_take(&im);
    for (int i = 0; i < 9; i++) {
        p[-1]++;
        wrote((uintptr_t)p - 1);
        assert(img_edges_clean(&im));
    }
    p[31]++;
    wrote((uintptr_t)p + 31);
    assert(!img_edges_clean(&im));
    assert(mtl_pkg_edge_skips() == skips + 10);  // logging stops at eight
}
static void dirty_edges(void) {
    check_edges(4096);
    check_edges(16384);
    check_edges(65536);
    check_edges(262144);
}

static void late_skip_matrix(void) {
    uint8_t bytes[64] = {1};
    for (int mode = 0; mode <= 2; mode++) {
        set_number("DM_VK_RAM_SAVER", mode);
        for (int i = 0; i < 64; i++) {
            int enabled = i & 1, cpu = i & 4, direct = i & 16, soft = i & 32;
            g_img_tight = !!(i & 2);
            block_size = i & 8 ? 65536 : 0;
            set_number("DM_VK_EDGE_LATE_SKIP", enabled);
            g_edge.skip = hashed = 0;
            watch_lo = (uintptr_t)bytes;
            watch_hi = watch_lo + sizeof bytes;
            vka_img im = {.mem = bytes, .span = bytes, .L.size = sizeof bytes, .stamp = generation,
                          .track = !!cpu, .edged = 1, .soft = !!soft};
            late_hash(&im, direct);
            int skip = enabled && direct && cpu && (g_img_tight || (block_size && (mode == 2 || (mode == 1 && soft))));
            assert(hashed == (skip ? 0 : sizeof bytes));
            assert(!!im.edged == !skip && im.edge_skipped == skip && g_edge.skip == skip);
        }
    }
}
