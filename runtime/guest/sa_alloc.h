#pragma once

static void *(*g_sa_alloc)(void *, size_t), *(*g_sa_alloc_al)(void *, size_t, size_t);
static int g_sa_big_align;
static pthread_once_t g_sa_once = PTHREAD_ONCE_INIT;
static void sa_init(void) {
    module_t *ms = NULL; for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "sdk")) ms = &g_mod[i];
    static const char *const one = "_ZN2nn3mem17StandardAllocator8AllocateEm", *const aligned = "_ZN2nn3mem17StandardAllocator8AllocateEmm";
    g_sa_alloc = ms ? module_sym(ms, one) : NULL;
    g_sa_alloc_al = ms ? module_sym(ms, aligned) : NULL;
    if (!g_sa_alloc || !g_sa_alloc_al) { g_sa_alloc = guest_sym(one); g_sa_alloc_al = guest_sym(aligned); }   // Hogwarts Legacy for the Switch 2 has it in another module
    if (!g_sa_alloc) die("StandardAllocator::Allocate not found in the SDK");
    if (!g_sa_alloc_al) return;   // Only the host's extra alignment needs the second overload. The game asked for Allocate(size).
#ifdef __ANDROID__
    g_sa_big_align = 1;
#else
    g_sa_big_align = DM_GAME_ALLOC_BIG_ALIGN;
#endif
    const char *e = getenv("DM_ALLOC_BIG_ALIGN"); if (e && *e) g_sa_big_align = atoi(e) != 0;
    if (g_sa_big_align) LOGQ(mem, "StandardAllocator::Allocate: allocations ≥ 64 KB are 64 KB aligned (memory pool storage, see hle_os.c; DM_ALLOC_BIG_ALIGN=0 off)");
}
static void *sa_allocate(void *self, size_t size) {
    pthread_once(&g_sa_once, sa_init);
    void *p = g_sa_big_align && size >= 0x10000 ? g_sa_alloc_al(self, size, 0x10000) : NULL;
    return p ? p : g_sa_alloc(self, size);
}
