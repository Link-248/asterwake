static _Alignas(VKFB_PG) unsigned char arena[2 * VKFB_PG];

static void run(void) {
    punched = moves = 0;
    g_fb_pm = 42; g_fb_fd = 1; g_cut_on = -1;
    dm_gfx_pool_fileback(arena, sizeof arena, 2);
    assert(!temp && !held && !locked(&g_pl) && !locked(&g_fbmu));
}
static void finish(uintptr_t lo, uintptr_t hi, int segments, int lazy, uint64_t bytes, uint64_t mask) {
    pool_ent e = {.mem=lo,.size=hi-lo,.pbytes=bytes,.lazy=lazy};
    g_nlazy = lazy; g_lazy_bytes = hi-lo-bytes;
    if (mask) { e.gmap = malloc(sizeof mask); *e.gmap = mask; }
    for (int i = 0; i < segments; i++) sl_add(&e.segs, lo + i*(hi-lo)/2);
    g_pool = &e; g_npool = 1;
    mtl_pool_del((void *)lo);
    assert(!g_npool); g_pool = NULL;
}
static void move_failure(void) {
    set_number("DM_MEM_FILEBACK_MB", 0);
    set_number("DM_MEM_FILEBACK_KEEP_MB", 0);
    set_number("DM_VK_RAM_SAVER", 1);
    memset(arena, 0xac, sizeof arena);
    run();  // staging allocation failed before any data reached the file
    for (int i = 0; i < sizeof arena; i++) assert(arena[i] == 0xac);
    assert(!moves && punched == 1);
    assert(!g_fb.n && !g_fb.reserved);
    free(g_fb.p);
    g_fb = (vkfb_tab){0};
    table_fail = mapped = 1;
    run();  // table full, no file or mapping work
    assert(!locked(&g_pl) && !locked(&g_fbmu) && !g_fb.n && !g_fb.reserved && !punched);
    assert(allocations == 1 && arena[0] == 0xac);
    table_fail = 0;
    reclaimed = fresh_committed = 1;
    g_give_region[1].lo = (uintptr_t)arena;
    g_give_region[1].hi = (uintptr_t)arena + sizeof arena;
    fail_move = fail_anon = fail_file = 1;
    run();  // the guest range could not be restored, preserve the only file copy
    assert(!punched && !g_fb.n && !g_fb.reserved);
    fail_anon = 0;
    run();  // anonymous recovery succeeded
    assert(punched == 1 && !g_fb.n && arena[VKFB_PG] == 0xac);
    fail_anon = 1;
    fail_file = 0;
    run();  // staging has been freed, direct file mapping succeeds
    assert(g_fb.n == 1 && !g_fb.reserved && !punched);
    reclaimed = 0;
    // A release splits a different piece while the last slot is reserved.
    g_fb_n = g_fb.n;
    g_fb.cap = 2;
    g_fb.reserved = 1;
    vkfb_piece cut;
    uint64_t file_start = g_fb.p[0].off;
    uintptr_t lo = (uintptr_t)arena;
    uintptr_t end;
    assert(vkfb_take(&g_fb, lo + 1024, lo + 2048, 0, &cut, &end) == 1);
    assert(g_fb.n == 2 && g_fb.cap >= 3 && g_fb.p[1].off == file_start + 2048);
    free(g_fb.p);
    vkfb_run rr = {lo, lo + sizeof arena};
    uint64_t copied; int lost;
    lookup_error = EIO;  // extent lookup failed after the first page
    assert(vkfb_to_anon(1, 0, lo, sizeof arena, &rr, 1, &copied, &lost) == -EIO);
    assert(!moves && !temp && arena[VKFB_PG] == 0xac);
    lookup_error = 0;
    assert(vkfb_to_anon(1, 0, lo, sizeof arena, &rr, 1, &copied, &lost) == -ENOMEM);
    assert(lost == 0 && !temp);  // direct mapping kept the range file-backed
    fail_file = 1;
    assert(vkfb_to_anon(1, 0, lo, sizeof arena, &rr, 1, &copied, &lost) == -ENOMEM);
    assert(lost < 0 && !temp);
    fail_move = fail_anon = fail_file = 0;  // valid trailing hole
    memset(arena + VKFB_PG, 0, VKFB_PG);
    assert(!vkfb_to_anon(1, 0, lo, sizeof arena, &rr, 1, &copied, &lost));
    assert(moves == 1 && !temp && copied == VKFB_PG);
    for (int i = 0; i < sizeof arena; i++) assert(arena[i] == (i < VKFB_PG ? 0xac : 0));

    // The old file has a hole in page two. A release under pressure must
    // forget both pages before the guest reuses the same addresses.
    g_fb = (vkfb_tab){0};
    assert(vkfb_tab_add(&g_fb, lo, lo + sizeof arena, 0));
    g_fb_n = g_fb.n;
    deny_malloc = table_fail = 1;
    fb_gone(lo, lo + sizeof arena, 0);
    deny_malloc = table_fail = 0;
    memset(arena, 0x73, sizeof arena);
    fb_gone(lo, lo + sizeof arena, 1);
    assert(arena[VKFB_PG] == 0x73);
    assert(g_fb.n == 0 && !locked(&g_pl) && !locked(&g_fbmu));

    // A partial restore needs room for two live ends and the rollback entry.
    assert(vkfb_tab_add(&g_fb, lo, lo + 3 * VKFB_PG, 0));
    g_fb_n = g_fb.n;
    g_fb.cap = 2;
    table_fail = 1;
    fb_gone(lo + VKFB_PG, lo + 2 * VKFB_PG, 1);
    assert(g_fb.n == 1 && !g_fb.reserved && g_fb.p[0].hi == lo + 3 * VKFB_PG);
    assert(g_fbs.back_fails == 1);
    // An irreversible release must remove the middle even during allocation failure.
    g_fb.reserved = 1;
    assert(vkfb_take(&g_fb, lo + VKFB_PG, lo + 2 * VKFB_PG, 0, &cut, &end) == 1);
    assert(g_fb.n == 1 && g_fb.reserved == 1 && g_fb.p[0].hi == lo + VKFB_PG);
    assert(cut.off == VKFB_PG && cut.hi == lo + 2 * VKFB_PG && end == lo + 3 * VKFB_PG);
    assert(!vkfb_overlaps(&g_fb, lo + VKFB_PG, lo + 2 * VKFB_PG));
    assert(vkfb_overlaps(&g_fb, lo + 2 * VKFB_PG, lo + 3 * VKFB_PG));
    assert(!vkfb_overlaps(&g_fb, lo + 3 * VKFB_PG, lo + 4 * VKFB_PG));
    g_fb.reserved = 0;
    // Restore failed after detaching. Leave the file entry for the next release.
    lookup_error = EIO;
    fail_move = fail_anon = 1;
    fb_gone(lo, lo + VKFB_PG, 1);
    assert(g_fb.n == 1 && !g_fb.reserved && g_fb.p[0].lo == lo && g_fb.p[0].off == 0);
    assert(g_fbs.back_fails == 2 && !locked(&g_pl) && !locked(&g_fbmu) && !temp);
    fb_gone(lo, lo + VKFB_PG, 0);
    assert(!g_fb.n && !g_fb.reserved);
    // A placement can span more than the former fixed list of 16 pieces.
    table_fail = 0;
    for (int i = 0; i < 24; i++) assert(vkfb_tab_add(&g_fb, lo+i*VKFB_PG, lo+(i+1)*VKFB_PG, i*VKFB_PG));
    punched = 0;
    g_fb_n = g_fb.n;
    deny_malloc = table_fail = 1;
    fb_placed(lo, lo + 24 * VKFB_PG);
    assert(!g_fb.n && punched == 24 && !locked(&g_fbmu));
    for (int i = 0; i < 24; i++) assert(vkfb_noted(&g_fb_notes, lo+i*VKFB_PG, lo+(i+1)*VKFB_PG));   // each is left alone from now on
    assert(!vkfb_noted(&g_fb_notes, lo, lo + 2 * VKFB_PG));

    // A single move can feed successive placements. A release in between
    // must not count as a placement, even if a new pool reuses the address.
    deny_malloc = table_fail = fail_move = fail_anon = fail_file = lookup_error = 0;
    uintptr_t mid = lo + VKFB_PG, hi = lo + sizeof arena;
    g_fb_notes = (vkfb_notes){0};
    run();
    assert(g_fb.n == 1);
    fb_placed(lo, mid);
    assert(!vkfb_noted(&g_fb_notes, lo, hi));
    fb_gone(mid, hi, 0);
    run();
    fb_placed(mid, hi);
    fb_gone(lo, mid, 0);
    assert(!g_fb.n && !vkfb_noted(&g_fb_notes, lo, hi));
    run();
    fb_placed(lo, mid);
    fb_gone(lo, mid, 0);
    fb_placed(mid, hi);
    assert(!g_fb.n && !vkfb_noted(&g_fb_notes, lo, hi));
    run();
    fb_placed(lo, mid);
    assert(!vkfb_noted(&g_fb_notes, lo, hi));
    fb_placed(mid, hi);
    assert(!g_fb.n && vkfb_noted(&g_fb_notes, lo, hi));
    // An anonymous reuse has no file pieces. Only keep skipping the move
    // if the replacement pool also went to the GPU in full.
    finish(lo, hi, 2, 1, hi-lo, 0);  // no bitmap
    assert(vkfb_noted(&g_fb_notes, lo, hi));
    finish(lo, hi, 2, 0, mid-lo, 1);  // finished by a whole placement
    assert(vkfb_noted(&g_fb_notes, lo, hi));
    // Placement bitmaps count granules, so use a pool big enough to need two bits.
    uintptr_t small = hi;
    hi = lo + 2 * part_gran(); mid = lo + part_gran();
    vkfb_note(&g_fb_notes, lo, hi);
    finish(lo, hi, 2, 1, mid-lo, 3);  // one granule borrowed from another pool
    assert(vkfb_noted(&g_fb_notes, lo, hi));
    finish(lo, hi, 1, 1, mid-lo, 1);  // used only the prefix
    assert(!vkfb_noted(&g_fb_notes, lo, hi));
    hi = small;
    finish(lo, hi, 0, 1, 0, 0);
    run();
    fb_placed(lo, hi);
    assert(vkfb_noted(&g_fb_notes, lo, hi));
    finish(lo, hi, 0, 1, 0, 0);
    assert(!vkfb_noted(&g_fb_notes, lo, hi));
    // Finalizing another pool must not clear a collision in the table.
    uintptr_t delta = VKFB_PG;
    while (vkfb_note_at(lo+delta, hi+delta) != vkfb_note_at(lo, hi)) {
        delta += VKFB_PG;
        assert(delta <= 65536ull * VKFB_PG);
    }
    vkfb_note(&g_fb_notes, lo+delta, hi+delta);
    finish(lo, hi, 0, 1, 0, 0);
    assert(vkfb_noted(&g_fb_notes, lo+delta, hi+delta));
    assert(!locked(&g_pl) && !locked(&g_fbmu) && !temp && !held);
    free(g_fb.p);

    // Repeated area load. The 16, 32 and 123.6 MiB pieces must all belong
    // to this move. A hole or a different file extent must keep it eligible.
    const uintptr_t base = 0x509fc5f000, size = 0xab9e000;
    const uint64_t off = 0x100000000ull;
    g_fb_notes = (vkfb_notes){0};
    vkfb_moved(&g_fb_notes, base, base + size, off);
    vkfb_placed(&g_fb_notes, base, base+0x1000000, off);
    vkfb_placed(&g_fb_notes, base+0x3000000, base+size, off+0x3000000);
    assert(!vkfb_noted(&g_fb_notes, base, base+size));
    vkfb_placed(&g_fb_notes, base+0x1000000, base+0x3000000, off+0x1000000);
    vkfb_placed(&g_fb_notes, base+0x3000000, base+size, off+0x4000000);
    assert(!vkfb_noted(&g_fb_notes, base, base+size));
    vkfb_placed(&g_fb_notes, base+0x3000000, base+size, off+0x3000000);
    assert(vkfb_noted(&g_fb_notes, base, base+size));
    assert(!vkfb_noted(&g_fb_notes, base, base+size-VKFB_PG));
}
