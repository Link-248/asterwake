static void rotating(int fragmented) {
    no_reservation = fragmented;
    vka_bstate state = {0};
    dmsh_vk_entry shader = {.bind_count = 3};
    dmsh_vk_bind binds[] = {{.kind=DMSH_VK_KIND_TEX_C2A, .off=DMSH_C2_TEX, .skind=DMSH_VK_KIND_SAMP_C2A, .soff=DMSH_C2_SAMP},
                           {.kind=DMSH_VK_KIND_IMG}, {.kind=DMSH_VK_KIND_TEX, .skind=DMSH_VK_KIND_SAMP_TEX}};
    vka_res out[3];
    const uint32_t local = 7 | (2u << 20);
    state.tex[1][0] = vka_direct_handle(local, local + TEX_IDS);
    state.samp[1][0] = vka_direct_handle(4u << 20, 4u << 20);
    state.img[1][0] = vka_direct_handle(8, TEX_IDS + 8);
    for (int pool = 0; pool < 3; pool++) {
        state.tex_base = pool * TEX_IDS;
        state.samp_base = pool * SAMP_IDS;
        tex_t texture = {.serial = 1u + pool}; texture.d.target = NVN_TEXTURE_TARGET_BUFFER;
        samp_par sampler = {.lod_bias = 1 + pool};
        mtl_reg_tex(state.tex_base + 7, &texture, NULL);
        mtl_reg_samp(state.samp_base + 6, &sampler);
        assert(vka_walk(&state, 1, &shader, binds, 0, 0, NULL, NULL, out, 3, NULL, NULL, 0) == 3);
        assert(out[0].tid == state.tex_base + 7 && out[0].sid == state.samp_base + 6);
        assert(out[1].tid == state.tex_base + 8 && out[2].tid == out[0].tid && out[2].sid == state.samp_base + 2);
        assert(vka_tex_id_is_buffer(out[0].tid) && direct_texture(out[0].tid) && direct_texture(out[0].tid)->t.serial == texture.serial);
        assert(direct_sampler(out[0].sid)->lod_bias == sampler.lod_bias);
        assert(g_high_tex.count == pool && g_high_samp.count == pool && g_ntreg == 1024 && g_nsreg == 256);
    }
    uint8_t driver[DMSH_DRV_SIZE]; uint32_t word;
    vka_drv_fill(&state, 1, 2, 1, driver); memcpy(&word, driver + DMSH_C2_TEX, sizeof word); assert(word == local);
    assert(!direct_texture(3 * TEX_IDS + 7) && !direct_sampler(3 * SAMP_IDS + 6));
    assert(g_high_tex.count == 2 && g_high_samp.count == 2);
    int actual, n; uint8_t hv, img; tex_t t; view_t v; samp_par sp;
    assert(vka_cap_treg(1, REG_PAGE + 7, &actual, &t, &v, &hv, &img, &n) && actual == 2 * TEX_IDS + 7 && n == 2 * REG_PAGE && t.serial == 3);
    assert(vka_cap_sreg(1, REG_PAGE + 6, &actual, &sp, &n) && actual == 2 * SAMP_IDS + 6 && n == 2 * REG_PAGE && sp.lod_bias == 3);
    actual = 2 * TEX_IDS + 7; t.serial = 4; mtl_reg_tex(actual, &t, NULL);
    assert(direct_texture(actual)->t.serial == 4 && g_high_tex.count == 2);
    vka_direct_pools = 0;
    assert(vka_walk(&state, 1, &shader, binds, 0, 0, NULL, NULL, out, 3, NULL, NULL, 0) == 3);
    assert(out[0].tid == 7 && out[0].sid == 7 && out[1].tid == 8);
    assert(!direct_texture(actual) && !direct_sampler(2 * SAMP_IDS + 6));
    vka_direct_pools = 1; assert(direct_texture(actual)->t.serial == 4);
    state.tex[1][0] = local; state.samp[1][0] = 4u << 20;
    assert(vka_walk(&state, 1, &shader, binds, 0, 0, NULL, NULL, out, 3, NULL, NULL, 0) == 3);
    assert(out[0].tid == 7 && out[0].sid == 6);
    // A second pool may start well above the first pool's last written slot.
    const int id = (1 << 17) - 1;
    v = (view_t){.set_levels = 1, .base_level = 2};
    t.serial = 5; mtl_reg_image(id, &t, &v);
    assert(g_ntreg == id + 1 && direct_texture(7)->t.serial == 1);
    video_registrations(5, 640);
    assert(direct_texture(id)->t.d.stride == 640);
    if (!no_reservation) {
        size_t pg = (size_t)sysconf(_SC_PAGESIZE);
        uintptr_t hole = (uintptr_t)&g_treg[id / 2] & ~(pg - 1);
        unsigned char resident;
        assert(!mincore((void *)hole, pg, (void *)&resident) && !(resident & 1));
    }
    assert(!vka_cap_treg(0, id / 2, &actual, &t, &v, &hv, &img, &n) && n == id + 1);
    assert(vka_cap_treg(0, id, &actual, &t, &v, &hv, &img, &n));
    assert(actual == id && t.serial == 5 && hv && img && v.base_level == 2);
    assert(direct_texture(2 * TEX_IDS + 7)->t.serial == 4);
    mtl_reg_tex(id, &t, NULL);
    assert(!direct_texture(id)->img && !direct_texture(id)->has_v && g_tver[id] == 2);
    // Fill a gap without growing the table. Walk in order and stop at the first match.
    mtl_reg_tex(REG_PAGE, &t, NULL);
    mtl_reg_tex(REG_PAGE - 1, &t, NULL);
    int expected[] = {7, REG_PAGE - 1, REG_PAGE, id}, seen = 0;
    TREG_EACH(i) if (g_treg[i].t.serial) assert(seen < 4 && i == expected[seen++]);
    assert(seen == 4);
    TREG_EACH(i) if (g_treg[i].t.serial) { seen--; break; }
    assert(seen == 3);
    if (!no_reservation) {
        mtl_reg_tex(TEX_IDS - 1, &t, NULL);
        assert(g_ntreg == TEX_IDS && direct_texture(TEX_IDS - 1)->t.serial == 5);
        assert(direct_texture(TEX_IDS + 7)->t.serial == 2);
    }
}
