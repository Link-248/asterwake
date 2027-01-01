void bind_raw(int first, int fail);
static int log_seen(uint64_t address, uint64_t fence) {
    for (int i = 0; i < g_ngw; i++)
        if (g_gw[i].lo == address && g_gw[i].hi == address + 4096 && g_gw[i].fence == fence) return 1;
    return 0;
}
static void raw_logs(void) {
    V.ub_shadows = V.null_desc = 1;
    V.sb_align = 16;
    uint64_t old[3][4] = {{0}, {0x1000,0x2000}, {0x4000,0x5000}};
    uint64_t newer[2][4] = {{0}, {0x9000,0xa000}};
    VkDescriptorBufferInfo bi, first;
    assert(!vka_tex_gml_take(&bi, (uint8_t *)old, 2)); enable_logs = 1;
    assert(vka_tex_gml_take(&first, (uint8_t *)old, 2));
    ((uint32_t *)first.buffer)[0] = 1u << 1;
    for (int i = 1; i < 512; i++) {
        assert(vka_tex_gml_take(&bi, (uint8_t *)old, 2));
        assert(bi.range == VKA_GML_BYTES && bi.buffer != first.buffer);
        assert(g_gml_pending->map->refs == (size_t)i + 1);
    }
    ((uint32_t *)bi.buffer)[0] = 1u << 2;   // the last draw's write was previously discarded
    assert(vka_tex_gml_take(&bi, (uint8_t *)newer, 1));
    ((uint32_t *)bi.buffer)[0] = 1u << 1;
    memset(newer, 0, sizeof newer);   // disturb the backing table before polling
    vka_tex_gw_commit(16);
    old[1][0] = 0x3000; old[1][1] = 0x4000;   // same scratch address, new submission
    assert(vka_tex_gml_take(&bi, (uint8_t *)old, 2));
    ((uint32_t *)bi.buffer)[0] = 1u << 1;
    vka_tex_gw_commit(17);
    done = 15; gml_poll(); assert(g_ngw == 0);
    done = 16; gml_poll();
    assert(g_ngw == 3 && log_seen(0x1000, 16) && log_seen(0x4000, 16) && log_seen(0x9000, 16));
    done = 17; gml_poll(); assert(g_ngw == 4 && log_seen(0x3000, 17));
    assert(vka_ub_write_epoch() == 2);
    int before = log_buffers;
    assert(vka_tex_gml_take(&bi, (uint8_t *)old, 2));
    assert(log_buffers == before && !((uint32_t *)bi.buffer)[0]);
    vka_tex_gw_commit(18);
    allow_scratch = 1;
    for (fail_scratch = 0; fail_scratch <= 1; fail_scratch++) {
        bind_raw(VKA_R_GMEM_MAP, fail_scratch);
        bind_raw(VKA_R_GMEM_LOG, fail_scratch);
    }
    mip_moves = 1;
    vka_tex_gw_commit(20);
    assert(!mip_moves);   // A new submission cannot reuse the last one's mip snapshots.
    done = 20; gml_poll(); assert(log_seen(0xc000, 20));
    uint64_t virt[2][4] = {{0}, {0x40000,0x41000}};   // a store through a sparse address is a write to the memory behind it
    assert(vka_tex_gml_take(&bi, (uint8_t *)virt, 1));
    ((uint32_t *)bi.buffer)[0] = 1u << 1;
    vka_tex_gw_commit(21);
    done = 21; gml_poll(); assert(log_seen(0x7000, 21) && !log_seen(0x40000, 21));
}

uintptr_t raw_map(uint64_t gen, int new_submission, int *built);
static void kept_maps(void) {
    V.sb_align = 16;
    enable_maps = allow_scratch = 1;
    int built, scratch = 0;
    uint64_t gen = 1, last[6] = {0}, holds[6] = {0};
    for (fence = 1; fence <= 20; done = fence++) {
        assert(raw_map(gen, 1, &built) == 2);
        assert(built == (fence == 1) && map_buffers == 1);
    }
    holds[2] = gen; last[2] = done;
    srand(1);
    int next = 1;
    for (int i = 0; i < 20000; i++) {
        if (rand() % 3 == 0) gen++;
        uintptr_t b = raw_map(gen, next, &built);
        assert(b >= 1 && b <= 5);
        if (b == 1) scratch++;
        else {
            if (built) { assert(last[b] <= done); holds[b] = gen; }
            assert(holds[b] == gen);
            last[b] = fence;
        }
        next = rand() % 4 == 0;
        if (next) fence++;
        if (done + 1 < fence && rand() % 6 == 0) done++;
        if (fence > done + 12) done = fence - 6;
    }
    assert(map_buffers == 4 && scratch);
}
