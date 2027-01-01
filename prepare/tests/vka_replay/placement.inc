static void device(int turnip, int sparse, int remap, int fd) {
    vka_env_gen++;   // re-evaluate the driver-dependent defaults
    memset(&V, 0, sizeof V); fd_probes = 0; remaps = remap; exports = fd ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT : 0;
    V.driver_id = turnip ? VK_DRIVER_ID_MESA_TURNIP : 0; V.sparse_geom = sparse; V.placed = V.placed_range = V.unmap_reserve = 1;
    probe_guest_maps(1, 1, 0);
}
static void pools(void) {
    for (int i = 0; i < g_npool; i++) { free(g_pool[i].segs.lo); free(g_pool[i].gmap); }
    memset(g_pool, 0, 4 * sizeof *g_pool); atomic_fetch_add(&g_sg_gen, 1); memset(t_neg, 0, sizeof t_neg); g_nsg = 0; g_npool = 3; g_nlazy = 3;
    for (int i = 0; i < 3; i++) g_pool[i] = (pool_ent){(i + 1) * 64 * M, 4 * M, .lazy = 1, .id = i + 1};
}
static int bindable(void) {   // the two physical pools as one view, in the other order
    uint64_t rows[2][3] = {{0, 128 * M, 4 * M}, {4 * M, 64 * M, 4 * M}}, gen, key; VkSparseMemoryBind b[GEO_BIND_MAX]; unsigned n = 0; const char *why;
    return vka_geometry_capable() && geo_translate(rows, 2, b, &n, &why, &gen, NULL, &key, 0) && n == 2 && b[0].memory == g_sg[1].mem && b[1].resourceOffset == 4 * M;
}
static void demand(void) { pools(); for (int i = 1; i <= 2; i++) vka_pool_need_virtual((void *)(i * 64 * M), 65536, "a buffer in a virtual pool"); mtl_pool_need((void *)(192 * M), 256, "a buffer"); assert(g_nsg == 3); }
static int queued(int k) { segvec v = {malloc(sizeof(seg_t)), 1, 1}; v.s[0] = g_sg[k]; const char *no = give_enqueue(&v, 1); if (no) free(v.s); return !no; }
static int mine(void) { return pthread_equal(placer, pthread_self()); }
static void beside(void) {   // DM_VK_PLACE_SOON=1: the game goes on while its pool is placed, and the submission's replay finds it placed
    device(1, 1, 1, 1); pools(); set_number("DM_VK_PLACE_SOON", 1); hold = 1;
    vka_pool_need_soon((void *)(64 * M), 4 * M, "the pool's address"); vka_pool_need_soon((void *)(64 * M + 4096), 64, "a buffer");
    uint64_t at = vka_place_seq(); assert(at && !g_nsg);
    hold = 0; vka_place_wait(at); assert(g_nsg == 1 && !mine() && vka_addr(64 * M, 4 * M, NULL, NULL, NULL) && !g_pool[0].lazy && g_nlazy == 2);
    vka_pool_need_soon((void *)(128 * M), 4 * M, "the pool's address"); assert(mtl_addr(128 * M + 64, 64, NULL, NULL) && g_nsg == 2);   // a lookup of the game's own waits for it
    pending(192 * M + 4096); at = vka_place_seq(); vka_pool_need_soon((void *)(192 * M), 256, "a buffer"); assert(vka_place_seq() == at && g_nsg == 3 && mine());   // (the replay may be what the give-back waits for)
    pools(); g_pool[1].part = 1; at = vka_place_seq(); vka_pool_need_soon((void *)(128 * M), 256, "a buffer"); assert(vka_place_seq() == at && g_nsg == 1 && mine());
    pools(); hold = 1; vka_pool_need_soon((void *)(64 * M), 256, "a buffer"); hold = 0; assert(mtl_addr(64 * M + 2 * M, 64, NULL, NULL) && g_nsg == 1);   // also one elsewhere in the pool than the ask
    pools(); set_number("DM_VK_PLACE_SOON", 0); at = vka_place_seq(); vka_pool_need_soon((void *)(64 * M), 256, "a buffer"); assert(vka_place_seq() == at && g_nsg == 1 && mine());
}
static void placement(void) {
    beside();
    // Turnip as on the Adreno 740: exported memory in general, ordinary memory where views are made of it
    device(1, 1, 1, 1); demand();
    assert(V.fd_alias && bindable());
    assert(!g_sg[0].fd_alias && !g_sg[1].fd_alias && g_sg[2].fd_alias);
    // Freeing ordinary memory takes the guest's mapping down, so only exported memory goes to the worker
    assert(!queued(0) && queued(2));
    // Without sparse buffers or without working placed maps everything stays exported, and no view is promised
    device(1, 0, 1, 1); demand(); assert(!V.placed && !vka_geometry_capable() && g_sg[0].fd_alias && g_sg[2].fd_alias);
    device(1, 1, 0, 1); demand(); assert(!V.placed && V.fd_alias && fd_probes == 1 && !vka_geometry_capable() && g_sg[0].fd_alias);
    // Another driver, or one that cannot export: placed maps for every pool, as before
    device(0, 1, 1, 1); demand(); assert(!V.fd_alias && bindable() && !g_sg[2].fd_alias);
    device(1, 1, 1, 0); demand(); assert(!V.fd_alias && bindable() && !g_sg[2].fd_alias);
    device(0, 1, 0, 1); demand(); assert(!V.placed && V.fd_alias && !vka_geometry_capable());
}
