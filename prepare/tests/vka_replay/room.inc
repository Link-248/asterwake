// The allocator is idle. A prune releases its last real cache reference
// before its image reaches the fake device retirement queue.
#define MB VKTL_MIB
static vka_img images[96];
static int keep, diag, level = 2, pressed = 1, pinned, psi = 1;
static void room_entries(int count) {
    while (g_nlive) {
        vka_img *im = g_live[0];
        map_del(im->serial);
        live_del(im);
    }
    for (int i = 0; i < count; i++) {
        vka_img *im = &images[i];
        im->refs++;
        im->serial = i + 1;
        assert(vksm_put(&g_smap, im->serial, im));
        live_add(im);
    }
}
static void room_prune(uint64_t f, uint64_t request) {
    frame = f;
    set_number("DM_VK_RAM_SAVER", level);
    set_number("DM_VK_IMG_PSI", psi);
    set_number("DM_VK_IMG_LIMIT_MB", pinned ? 700 : 0);
    if (keep < 0) { assert(!unsetenv("DM_VK_RAM_SAVER_ROOM_KEEP")); vka_env_gen++; }
    else set_number("DM_VK_RAM_SAVER_ROOM_KEEP", keep);
    if (diag < 0) { assert(!unsetenv("DM_VK_RAM_SAVER_DIAG")); vka_env_gen++; }
    else set_number("DM_VK_RAM_SAVER_DIAG", diag);
    // Hold the device budget at the requested sample for this frame.
    g_psi.pressed = pressed;
    g_lim_frame = f;
    g_img_lim = g_img_base_lim;
    g_img_keep_fr = 60;
    if (level && !g_img_saver.cap) g_img_saver.cap = 4096 * MB;
    if (!level) g_img_saver.cap = 0;
    pruning = 1;
    vka_tex_prune_locked(request);
    pruning = 0;
}
// The first three young cuts of the 8 GB run. Only the last age and total size
// were logged. Model equal ages and small allocations in blocks with a hot peer.
static void burst(int f, int n, int age, int tenths, int left, int limit, int ws, int request) {
    static char blocks[8];
    uint64_t bytes = tenths * MB / 10, live = left * MB / 10 + bytes;
    g_img_ws = ws * MB;
    g_img_keep = g_img_base_lim = limit * MB;
    g_img_saver.keep_frames = 60;
    g_ram_avail = 835 * MB;
    pressed = 0;
    for (keep = 0; keep <= 1; keep++) {
        g_img_bytes = live;
        room_entries(0);
        for (int i = 0; i < n + 8; i++) {
            images[i] = (vka_img){.last_frame = f + keep - (i < n ? age : 8),
                .bytes = i < n ? bytes / n + (i < bytes % n) : MB, .m.blk = &blocks[i % 8]};
        }
        room_entries(n + 8);
        room_prune(f + keep, request * MB);
        assert(g_img_bytes == (keep ? live : live - bytes));
        for (int i = 0; i < n; i++) assert(!!images[i].refs == keep);
        for (int i = n; i < n + 8; i++) assert(images[i].refs);
    }
}
static void shared_room(void) {
    diag = 1;
    burst(100, 51, 9, 116, 5528, 512, 480, 19);
    burst(200, 70, 25, 188, 6936, 666, 602, 28);
    burst(300, 79, 9, 64, 7272, 666, 602, 16);
    assert(g_sd.kept == 200);
    // With no other prune due, stop the candidate walk as soon as the
    // request is covered. The last upload shares no block and must stay.
    g_img_base_lim = 900 * MB; g_img_bytes = 800 * MB; g_img_ws = 700 * MB;
    room_entries(0); keep = 1; diag = 0;
    images[0] = (vka_img){.bytes = MB, .last_frame = 350, .m.blk = images};
    images[1] = (vka_img){.bytes = 2 * MB, .last_frame = 320, .m.blk = images};
    images[2] = (vka_img){.bytes = 14 * MB, .last_frame = 321};
    images[3] = (vka_img){.bytes = MB, .last_frame = 322};
    room_entries(4);
    room_prune(350, 16 * MB);
    assert(g_img_bytes == 786 * MB && images[3].refs);
    g_img_ws = g_img_keep = g_img_base_lim = 700 * MB;
    enum { NORMAL, UNKNOWN, LOW, PRESSED, TIGHT, PENDING, LOADING, TAIL, GPU_GATE, COLD_PEER, OLD,
           LEVEL1, OFF, BURST, ZERO, OTHER_BLOCK, COLLISION, PINNED, NO_PSI, FLOOR, CAP, LONG_WINDOW };
    for (int defaults = 0; defaults <= 1; defaults++) for (int test = NORMAL; test <= LONG_WINDOW; test++) {
        room_entries(0);
        keep = defaults ? -1 : 1; diag = defaults ? -1 : 0;
        int f = 400 + defaults * 50 + test;
        g_img_bytes = 800 * MB;
        g_img_made_b = test == BURST ? 308 * MB : 0;
        g_ram_avail = (test == UNKNOWN ? 0 : test == LOW ? 520 : 835) * MB;
        pressed = test == PRESSED;
        g_img_tight = test == TIGHT;
        g_img_load.frame = test == PENDING || test == LOADING ? f : 0;
        g_img_load.on = test == LOADING;
        g_load_end_ns = test == TAIL ? test_time : 0;
        g_psi_shrink = test == GPU_GATE;
        level = test == LEVEL1 ? 1 : test == OFF ? 0 : 2;
        pinned = test == PINNED;
        psi = test != NO_PSI;
        g_img_ws = (test == FLOOR ? 785 : 700) * MB;
        g_img_base_lim = (test == LONG_WINDOW ? 900 : 700) * MB;
        g_img_saver.cap = g_img_saver.keep = test == CAP ? 650 * MB : 0;
        g_img_saver.keep_frames = test == LONG_WINDOW ? 300 : 60;
        images[0] = (vka_img){.bytes = MB, .last_frame = f - (test == COLD_PEER ? 9 : 8), .m.blk = images};
        images[1] = (vka_img){.bytes = 2 * MB, .last_frame = f - (test == OLD || test == LONG_WINDOW ? 61 : 60), .m.blk = images};
        if (test == ZERO) images[0].m.z = 1;
        if (test == OTHER_BLOCK) images[1].m.blk = images + 1;
        if (test == COLLISION) {
            static char blocks[1024];
            unsigned j = 1;
            while (j < sizeof blocks && vklr_block_slot(blocks) != vklr_block_slot(blocks + j)) j++;
            assert(j < sizeof blocks);
            images[0].m.blk = blocks; images[1].m.blk = blocks + j;
        }
        images[2] = (vka_img){.bytes = 14 * MB, .last_frame = f - 50};
        images[3] = (vka_img){.bytes = MB, .last_frame = f - 49, .m.blk = images + 3};
        room_entries(4);
        room_prune(f, 16 * MB);
        // A kept image must not cost a different victim. Unshared and dedicated
        // allocations still go. With 15 MiB above the floor the 14 MiB image
        // no longer fits after the 2 MiB decision. The 1 MiB image still does.
        assert(!!images[1].refs == (test == NORMAL || test == FLOOR || test == CAP || level < 2));
        assert(!!images[2].refs == (test == FLOOR || level < 2));
        assert(!!images[3].refs == (test != FLOOR));
        assert(images[0].refs);
        assert(g_sd.kept == 200);   // the diagnostic stayed off
    }
}
static _Atomic uintptr_t spare_freed;
static pthread_mutex_t spare_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t spare_cv = PTHREAD_COND_INITIALIZER;
static void spare_release(VkDevice dev, VkDeviceMemory memory, const VkAllocationCallbacks *callbacks) {
    pthread_mutex_lock(&spare_mu);
    assert(!atomic_exchange(&spare_freed, (uintptr_t)memory));
    pthread_cond_signal(&spare_cv);
    pthread_mutex_unlock(&spare_mu);
}
static void spare_burst(void) {
    pressed = 0;
    vk.vkGetImageMemoryRequirements2 = shared_image;
    vk.vkAllocateMemory = make_memory;
    vk.vkBindImageMemory = bind_memory;
    vk.vkFreeMemory = spare_release;
    VkMemoryRequirements mr = {.size = 256 * MB, .alignment = 4096};
    vka_imem old, next;
    assert(!vka_imem_bind(VK_NULL_HANDLE, 0, &mr, &old));
    VkDeviceMemory handle = old.dm;
    vka_imem_free(&old);
    assert(vka_imem_spare_bytes() == 256 * MB);
    // The last sample was healthy. A compatible spare can go straight to the image.
    g_ram_avail = 900 * MB;
    room_prune(2, mr.size);
    available_mb = 540;
    int before = meminfo_reads;
    assert(!vka_imem_bind(VK_NULL_HANDLE, 0, &mr, &next));
    assert(next.dm == handle && !spare_freed && meminfo_reads == before);
    vka_imem_free(&next);
    mr.size = 192 * MB;   // the 256 MiB spare is too large to reuse
    room_prune(2, mr.size);
    assert(!vka_imem_bind(VK_NULL_HANDLE, 0, &mr, &next) && next.dm != handle);
    assert(!spare_freed && meminfo_reads == before);   // room in the last sample
    g_img_made_b = g_img_saver.made + 360 * MB;   // a burst within this frame
    for (int i = 0; i < 3; i++) {
        room_prune(2, mr.size);
        available_mb = i == 0 ? -1 : i == 1 ? 542 : 540;
        before = meminfo_reads;
        assert(!vka_imem_bind(VK_NULL_HANDLE, 0, &mr, &next) && next.dm != handle);
        assert(meminfo_reads == before + !!level);
        if (i < 2) assert(!spare_freed && vka_imem_spare_bytes() == 256 * MB);
    }
    if (!level) { assert(!spare_freed && vka_imem_spare_bytes() == 256 * MB); return; }
    // The idle allocation can go while all four new images are still live.
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end); end.tv_sec += 3;
    pthread_mutex_lock(&spare_mu);
    while (!spare_freed) assert(!pthread_cond_timedwait(&spare_cv, &spare_mu, &end));
    pthread_mutex_unlock(&spare_mu);
    assert(spare_freed == (uintptr_t)handle && !vka_imem_spare_bytes());
    assert(vka_imem_allocations() == 4);
}
static void image_room(const char *scenario) {
    done = 1;
    if (!strcmp(scenario, "normal_spare")) level = 1;
    if (!strcmp(scenario, "off_spare")) level = 0;
    set_number("DM_VK_RAM_SAVER", level);
    set_number("DM_VK_IMG_AGE", 0);
    set_number("DM_VK_EAGER_TEX", 1);
    img_limit_update(1, img_cfg());
    g_ram_total = 15255 * MB;
    g_psi_shrink = g_img_tight = done_queries = 0;
    if (strstr(scenario, "_spare")) { spare_burst(); return; }
    if (!strcmp(scenario, "shared")) { shared_room(); return; }
    if (!strcmp(scenario, "start")) {
        // A miss before the first present must not cause a room pass at the next prepare.
        g_img_base_lim = 900 * MB; g_img_bytes = 800 * MB; g_nlive = 0;
        room_prune(0, 16 * MB); room_prune(1, 0);
        assert(!done_queries);
        return;
    }
    int dry_first = *scenario != 0;
    if (dry_first && !strcmp(scenario, "oom")) {
        g_img_bytes = 900 * MB; g_img_base_lim = 800 * MB;
        images[0] = (vka_img){.last_frame = 70, .bytes = 16 * MB};
        room_entries(1);
        fail_room_allocation = 1; room_prune(100, 16 * MB);
        assert(images[0].refs && g_img_bytes == 900 * MB);
        fail_room_allocation = 0; room_prune(101, 16 * MB);
        assert(!images[0].refs && g_img_bytes == 884 * MB);
        return;
    }
    g_img_bytes = 1024 * MB;
    g_img_ws = 600 * MB;
    g_img_keep = g_img_base_lim = (dry_first ? 990 : 800) * MB;
    for (int i = 0; i < 10; i++) {
        images[i] = (vka_img){.last_frame = 65 + i, .bytes = 64 * MB};
    }
    images[0].gpu_owned = 1;
    images[1].saver_recurs = 1;
    images[2].last_fence = 2;
    images[3].refs = 1;
    images[4].holds = 1;
    images[5].pool_frame = 100;
    images[6].is_video = 1;
    images[7].last_frame = 100 - VKTL_WS_FRAMES;
    room_entries(10);
    if (dry_first) {
        room_prune(100, 0);
        assert(g_prune_dry == 100 && g_img_bytes == 1024 * MB);
    }
    room_prune(100, 64 * MB);
    assert(g_img_bytes == 960 * MB && !images[8].refs && images[9].refs);
    room_prune(100, 128 * MB);
    assert(g_img_bytes == 896 * MB && !images[9].refs);
    int before = done_queries;
    room_prune(100, 128 * MB);
    assert(done_queries == before && g_img_bytes == 896 * MB);
    for (int i = 0; i < 8; i++) assert(images[i].refs);
    images[5].pool_frame = 101;
    images[7].last_frame++;
    images[9].refs = 1;
    live_add(&images[9]);
    assert(vksm_put(&g_smap, images[9].serial, &images[9]));
    g_img_ws = 850 * MB;
    room_prune(101, 64 * MB);
    assert(g_img_bytes == 896 * MB);
}
#undef MB
