// Uniform reads see earlier GPU writes even before a submission completes.

uint64_t vka_buffer_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, uint64_t *p) {
    assert(reading_uniforms);
    runs++;
    *p = a == alias ? physical : a == alias + 4 ? split : a;
    return a == alias && split ? 4 : n;
}
static void record_uniform(VkCommandBuffer cb, VkBuffer from, VkBuffer to, uint32_t count, const VkBufferCopy *c) {
    assert(from == (VkBuffer)1 && to == (VkBuffer)2 && count == 1 && c->dstOffset == physical);
    copies++;
}
static void pending_store(uint64_t address) {
    static gml_log log;
    if (!address) {
        g_gml_pending = NULL;
        free(log.map);
        return;
    }
    log.map = calloc(1, sizeof *log.map + sizeof log.map->ranges[0]);
    log.map->count = 1;
    log.map->ranges[0][0] = address;
    log.map->ranges[0][1] = address + 1;
    g_gml_pending = &log;
}
void flush_uniforms(void);
static uint64_t read_pointer(int stage, uint64_t addr) {
    vka_bstate s = {0};
    s.ubo[stage][0] = (vka_range){addr - 8, 16};
    dmsh_vk_entry e = {.bind_count = 1};
    dmsh_vk_bind b = {.kind = DMSH_VK_KIND_SBUF_UBO, .off = 8, .desc = 7, .flags = DMSH_VK_BF_RW};
    vka_res r;
    assert(vka_walk(&s, stage, &e, &b, 0, 1, rd_cb, NULL, &r, 1, NULL, NULL, 0) == 1);
    assert(r.what == VKA_R_BUF);
    return r.addr;
}

static void image_handle(void) {
    uint32_t row[16] = {[8] = 300}, next = 301, dst = 0;
    physical = (uintptr_t)&row[8];
    vka_dstate state = {0};
    state.b.ubo[5][13] = (vka_range){(uintptr_t)row, sizeof row};
    dmsh_vk_entry entry = {.stage = DMSH_VK_STAGE_CS, .bind_count = 1};
    dmsh_vk_bind image = {.kind = DMSH_VK_KIND_IMG_UBO, .desc = 5, .reg = 13, .off = 32, .flags = DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC};
    vka_shlib lib = {.h = &(dmsh_vk_header){0}};
    vka_shader *sh[VKA_NSTAGE] = {[5] = &(vka_shader){.e=&entry, .b=&image, .lib=&lib}};
    walk_compute(&state, sh);
    assert(!runs && g_wk.n[5] == 1 && g_wk.r[5][0].tid == row[8]);
    assert(vka_rp_ub_defer(physical, 4, &next));
    flush_uniforms();   // the update is recorded and the host still sees 300
    assert(copies == 1 && !UB.n && !memcmp(staging, &next, 4));
    vka_tex_gw_opaque(physical + 4, 4);   // the neighbouring word is unknown
    walk_compute(&state, sh);
    int tid = g_wk.r[5][0].tid;
    if (tid != next) fprintf(stderr, "dispatch binds image %d instead of %u\n", tid, next);
    assert(tid == next && row[8] == 300);
    gw_add(GW_COPY, (uintptr_t)&dst, 4, physical, 0, NULL);
    vka_tex_gw_fill(physical, 4, 302);
    walk_compute(&state, sh);
    assert(g_wk.r[5][0].tid == 302);
    state.b.ubo[5][13].addr = alias - 32;
    walk_compute(&state, sh);
    assert(g_wk.r[5][0].tid == 302);
    state.b.ubo[5][13].addr = (uintptr_t)&dst - 32;
    walk_compute(&state, sh);
    assert(g_wk.r[5][0].tid == next);
    state.b.ubo[5][13].addr = (uintptr_t)row;
    pending_store(physical + 2);    // unknown byte, fall back to the entire CPU word
    walk_compute(&state, sh);
    assert(g_wk.r[5][0].tid == row[8]);
    pending_store(0);
    int before = runs;
    sh[0] = sh[5]; sh[5] = NULL; entry.stage = DMSH_VK_STAGE_VS;
    state.b.ubo[0][13] = state.b.ubo[5][13];
    walk_all(&state, sh);
    assert(g_wk.r[0][0].tid == row[8] && runs == before);
}

static void storage_pointer(void) {
    unsigned old = 0, target = 0, word;
    uint64_t row = (uintptr_t)&old, next = (uintptr_t)&target, copy = 0;
    physical = (uintptr_t)&row;
    assert(read_pointer(5, physical) == row);
    assert(vka_rp_ub_defer(physical, 8, &next));
    assert(read_pointer(0, physical) == next);
    flush_uniforms();
    assert(copies == 1 && !UB.n && !memcmp(staging, &next, 8));
    uint64_t addr = read_pointer(5, physical);
    assert(addr == row || addr == next);
    *(unsigned *)(uintptr_t)addr = 42;
    assert(!old && target == 42 && row == (uintptr_t)&old);
    assert(read_pointer(0, physical) == next && read_pointer(5, alias) == next);
    int before = runs;
    assert(rd_cb(NULL, physical, &word, 4) && word == (uint32_t)row && runs == before);

    gw_add(GW_COPY, (uintptr_t)&copy, 8, physical, 0, NULL);
    vka_tex_gw_fill(physical, 4, 123);
    assert(read_pointer(5, (uintptr_t)&copy) == next);
    assert(read_pointer(5, physical) == ((next & ~UINT64_C(0xffffffff)) | 123));
    uint32_t hi = 0xabcd;
    split = (uintptr_t)&hi;
    assert(read_pointer(0, alias) == ((uint64_t)hi << 32 | 123));
    for (int i = 0; i < g_ngw; i++) g_gw[i].fence = 4;
    done = 4;
    assert(read_pointer(5, physical) == row);
}

static void write_ranges(void) {
    static uint8_t mem[2 << 20];
    uint64_t base = (uintptr_t)mem, seed = 1;
    physical = base;
    for (int round = 0; round < 400; round++) {
        uint64_t lo[24], hi[24];
        g_gwk = (struct gwk){0};
        int n = round % 24 + 1;
        for (int i = 0; i < n; i++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            uint64_t size = 1 + (seed >> 40) % (round % 3 ? 700 : 600 << 10);
            lo[i] = base + (seed >> 20) % (sizeof mem - size); hi[i] = lo[i] + size;
            gwk_note(lo[i], hi[i]);
        }
        for (int i = 0; i < n; i++) assert(gwk_over(lo[i] - 7, 8) && gwk_over(hi[i] - 1, 8) && gwk_over((lo[i] + hi[i]) / 2, 8));
    }
    g_gwk = (struct gwk){0};
    gwk_note(base, base + 8); gwk_note(base + 4096, base + (1 << 20));
    assert(gwk_over(base, 8) && !gwk_over(base + 256, 8) && !gwk_over(base + 4088, 8) && gwk_over(base + (1 << 20) - 8, 8) && !gwk_over(base + (1 << 20), 8));
}

static void writable_arena(void) {
    uint64_t table[] = {0, 0x1111222233334444, 0}, next = 0x5555666677778888;
    physical = (uintptr_t)&table[1];
    vka_tex_gw_opaque((uintptr_t)table, sizeof table);
    assert(read_pointer(5, physical) == table[1]);
    assert(vka_rp_ub_defer(physical, 4, &next));
    assert(read_pointer(0, physical) == 0x1111222277778888);  // preserve the open pass's CPU overlay
    flush_uniforms();
    assert(copies == 1 && read_pointer(0, physical) == table[1]);  // never mix one known word with an unknown one
    vka_tex_gw_update(physical, 8, &next);
    pending_store(physical + 7);
    assert(read_pointer(5, physical) == table[1]);  // pending raw shader store
    pending_store(0);
    assert(read_pointer(5, physical) == next);  // a complete update supersedes the earlier opaque range
}

static void handle_table(void) {
    uint32_t cpu[] = {11, 12, 13, 14}, words[4], src = 51, id = 21;
    uintptr_t a = (uintptr_t)cpu;
    placed = 0;
    gw_add(GW_UPDATE, a, 4, 0, 0, &id);
    assert(vka_tex_handle_words(a, words, 4));
    assert(words[0] == 21 && words[1] == 12 && cpu[0] == 11);
    gw_add(GW_FILL, a + 16, 4, 0, 99, NULL);
    assert(!vka_tex_handle_words(a, words, 4));  // unrelated write
    id = 31;
    gw_add(GW_UPDATE, a, 4, 0, 0, &id);  // coalesced update in the same submission
    assert(vka_tex_handle_words(a, words, 4) && words[0] == 31);
    assert(!vka_tex_handle_words(a, words, 4));
    gw_add(GW_FILL, a + 4, 4, 0, 41, NULL);
    gw_add(GW_COPY, a + 8, 4, (uintptr_t)&src, 0, NULL);
    assert(vka_tex_handle_words(a, words, 4) && words[1] == 41 && words[2] == 51);
    placed = UINT64_MAX;
    assert(vka_tex_gw_read(a, sizeof cpu, words) && words[0] == 31);
    gw_add(GW_OPAQUE, a + 8, 4, 0, 0, NULL);
    assert(!vka_tex_gw_read(a, sizeof cpu, NULL));  // a full UBO shadow must still reject it
    assert(vka_tex_handle_words(a, words, 4) && words[2] == 0 && words[3] == 14);
    cpu[3] = 61;
    fence++;
    assert(vka_tex_handle_words(a, words, 4) && words[3] == 61);
    // A previous submission lands during the first read. The scan uses one
    // fence cutoff, then retries the opaque word once without a new write.
    for (int i = 0; i < g_ngw; i++) g_gw[i].fence = fence;
    finish_on_read = fence++;
    assert(vka_tex_handle_words(a, words, 4) && words[0] == 31 && !words[2]);
    cpu[2] = 71;
    assert(vka_tex_handle_words(a, words, 4) && words[2] == 71);
    assert(!vka_tex_handle_words(a, words, 4));

    // A copy reads its source at the copy's position in command order.
    uint32_t table[] = {80, 81, 82, 83}, intermediate[4] = {0};
    uintptr_t t = (uintptr_t)table, mid = (uintptr_t)intermediate;
    gw_add(GW_UPDATE, t, 4, 0, 0, &id);
    gw_add(GW_OPAQUE, t + 4, 4, 0, 0, NULL);
    gw_add(GW_FILL, t + 8, 4, 0, 88, NULL);
    gw_add(GW_COPY, mid, 16, t, 0, NULL);
    gw_add(GW_COPY, a, 16, mid, 0, NULL);
    gw_add(GW_OPAQUE, t + 4, 4, 0, 0, NULL);
    gw_add(GW_FILL, t, 16, 0, 99, NULL);
    assert(!vka_tex_gw_read(a, sizeof cpu, NULL));
    assert(vka_tex_handle_words(a, words, 4));
    assert(words[0] == id && !words[1] && words[2] == 88 && words[3] == 83);
    // A partly overwritten unknown word stays unknown until all bytes are known.
    gw_add(GW_UPDATE, a + 4, 2, 0, 0, &id);
    assert(vka_tex_handle_words(a, words, 4) && !words[1]);
    gw_add(GW_UPDATE, a + 6, 2, 0, 0, (uint8_t *)&id + 2);
    assert(vka_tex_handle_words(a, words, 4) && words[1] == id);
}

static void uniforms(const char *name) {
    reading_uniforms = allow_scratch = R.on = 1;
    g_draw_cb = vka_rp_cb();
    vk.vkCmdCopyBuffer = record_uniform;
    if (!strcmp(name, "image_handle")) return image_handle();
    if (!strcmp(name, "storage_pointer")) return storage_pointer();
    if (!strcmp(name, "write_ranges")) return write_ranges();
    if (!strcmp(name, "writable_arena")) return writable_arena();
    if (!strcmp(name, "handle_table")) return handle_table();
    abort();
}
