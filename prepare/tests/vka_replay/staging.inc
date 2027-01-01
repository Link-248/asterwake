typedef struct { op_hdr h; union { p_copy_b2t copy; p_wait_event event; const void *call; }; } cmd;
static uint8_t src;
static tex_t texture;
static uint32_t signal_word;
#define COPY {{OP_COPY_B2T, .size = sizeof(cmd)}, .copy = {.tex = &texture, .src = (uintptr_t)&src}}
#define WAIT {{OP_WAIT_EVENT, .size = sizeof(cmd)}, .event = {&signal_word, 0, 1}}
#define END {{OP_END, .size = 8}}
static void submit(const cmd *list) {
    job_t j = {J_SUB};
    int cap = 0, sq = stg_queue(1);
    fence_syncs((const uint8_t *)list, 1, 0, &j, &cap, &sq);
    free(j.ws);
    g_stg_cur = j.stg; g_stg_at = 0;
}
static int upload(const cmd *c) {
    uint64_t n;
    const uint8_t *p = vka_staging_kept(&c->copy, 0, 0, &n);
    if (p) assert(n == 1);
    return p ? *p : src;
}
static void finish(void) {
    stg_free(g_stg_cur); g_stg_cur = NULL;
    assert(!g_stg_bytes);
}

static void event(const char *mode) {
    cmd list[] = {WAIT, COPY, END};
    int stale = 0;
    for (int i = 1; i <= VKS_LEARN + 1; i++) {
        submit(list);
        src = i;  // the producer finishes between submission and its signal
        vka_staging_wait();
        if (upload(list + 1) != i) stale++;
        finish();
    }
    fprintf(stderr, "changes counted after an event: %d, stale uploads: %d\n", (int)g_stg_seen, stale);
    assert(!g_stg_seen && !stale);
    cmd normal[] = {COPY, END};  // the next submission has no wait
    src = 7; submit(normal); src = 9;
    if (mode[0] == '2') assert(upload(normal) == 7 && !g_stg_seen);
    else assert(upload(normal) == 9 && g_stg_seen == 1);
    finish();
}

static void parked_event(void) {
    cmd sub[] = {COPY, END};
    cmd call = {{OP_CALL, .size = sizeof(cmd)}, .call = sub};
    cmd list[] = {call, WAIT, call, END};
    submit(list);
    src = 1;
    assert(upload(sub) == 1 && g_stg_seen == 1);
    vka_staging_wait();
    g_stg_at = 0;  // qs_run_cb restarts the lookup when the submission resumes
    src = 2;
    assert(upload(sub) == 2 && g_stg_seen == 1);
    finish();
}

static void learned(void) {
    cmd plain[] = {{{OP_WAIT_SYNC, .size = sizeof(cmd)}}, COPY, END};
    cmd waited[] = {WAIT, COPY, END};
    for (int i = 0; i < VKS_LEARN; i++) {
        g_stg_bytes = VKS_CAP;  // no room for the automatic copy in mode 2
        submit(plain);
        g_stg_bytes = 0;
        src++;
        assert(upload(plain + 1) == src && g_stg_seen == i + 1);
        finish();
    }
    assert(vka_stg_keeping());
    for (int park = 0; park <= 1; park++) {
        src = 7; submit(waited); src = 9;
        vka_staging_wait();
        if (park) g_stg_at = 0;
        uint64_t n;
        assert(!vka_staging_kept(&waited[1].copy, 1, 0, &n));
        assert(!vka_staging_kept(&waited[1].copy, 0, 1, &n));
        assert(upload(waited + 1) == 7);
        raw = 1;
        assert(upload(waited + 1) == 9);  // pending raw store
        raw = 0;
        if (park) {
            vka_stg_gpu((uintptr_t)&src, 1);
            assert(upload(waited + 1) == 9);  // the GPU was given the block after submission
        }
        finish();
    }
}

void staging(const char *which, const char *mode) {
    setenv("DM_VK_STAGING_KEEP", mode, 1);
    if (!strcmp(which, "event")) event(mode);
    else if (!strcmp(which, "parked")) parked_event();
    else if (!strcmp(which, "learned")) learned();
    else abort();
}
