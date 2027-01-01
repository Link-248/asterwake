#include "fixture.h"
#include <sys/statvfs.h>
static uint64_t free_mb = 9000, extra_blocks;
static int space(int fd, struct statvfs *v) {
    v->f_frsize = 4096;
    v->f_bavail = (free_mb << 8) + extra_blocks;
    return 0;
}
#define fstatvfs(fd, v) space(fd, v)
#include "vka_psoparts.c"
#include "vka_psoopt.c"

_Atomic int vka_cache_full;
char g_pc_path[1024] = "cache";
static int at, of, out;
int pass_progress(const char *part, uint32_t d, uint32_t n, uint32_t s) {
    assert(!strcmp(part, "parts"));
    at = d; of = n; out = s;
    return 1;
}
static pthread_mutex_t rec_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t rec[VKPB_MAX]; static int rec_n, writes, bad; static _Atomic int times[5000];
int vka_tbuf_direct_on(void) { return 0; }
void vka_pso_prep_begin(const uint64_t *k, int n) {
    usleep(300);   // the storage
    pthread_mutex_lock(&rec_mu); if (n > VKPB_MAX) { bad++; n = VKPB_MAX; } memcpy(rec, k, n * sizeof *k); rec_n = n; writes++; pthread_mutex_unlock(&rec_mu);
}
static int named(uint64_t k) { int r = 0; pthread_mutex_lock(&rec_mu); for (int i = 0; i < rec_n; i++) r |= rec[i] == k; pthread_mutex_unlock(&rec_mu); return r; }

static int stop_at;
static void *work(void *a) {
    pt_group *g = a; int w = atomic_fetch_add(&g->id, 1); unsigned seed = w + 1;
    for (int i; (i = pt_take(g, w)) >= 0;) {
        for (int r = 0; r < 3; r++) { if (!named(g->p[i].p.vs) || !named(g->p[i].p.fs)) __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED); usleep(rand_r(&seed) % (i % 97 ? 30 : 9000)); }   // some take long
        times[(g->p[i].p.vs - 1) / 2]++;
        if (i == stop_at) { pthread_mutex_lock(&g->mu); g->stop = 1; pthread_mutex_unlock(&g->mu); }
    }
    return NULL;
}
static void queue(char **v) {
    int n = atoi(v[1]), workers = atoi(v[2]); stop_at = atoi(v[3]); ptjob *p = calloc(n, sizeof *p); pthread_t t[8];
    for (int i = 0; i < n; i++) { p[i].p = (ptpair){2 * i + 1, 2 * i + 2}; p[i].bytes = i * 7919u % 1000; }
    pt_group g = {.p = p, .n = n, .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER}; for (int i = 0; i < VKPG_CAP_MAX; i++) g.at[i] = -1;
    for (int i = 0; i < workers; i++) pthread_create(&t[i], NULL, work, &g);
    for (int i = 0; i < workers; i++) pthread_join(t[i], NULL);
    int once = 0; for (int i = 0; i < n; i++) if (times[(p[i].p.vs - 1) / 2] == (i < g.next)) once++;   // all up to next once, none after it
    assert(once == n && !bad && writes <= n / 50 + 1);
    assert(stop_at < 0 ? g.next == n : stop_at < g.next && g.next < n);
    free(p);
}
static void is(const char *rec, int st, int sm, int d, int n) {
    remove("r.parts"); if (rec) { FILE *f = fopen("r.parts", "w"); fputs(rec, f); fclose(f); }
    pt_close();
    remove("cache.parts.idx");
    remove("cache.parts");
    remove("cache.parts.set");
    if (st >= 0) {
        assert(pt_open(st + 1) == 1);
        for (int i = 0; i < st; i++)
            assert(pt_index(&g_pt[i], (ptrec){.id = i + 1}));
        if (sm) assert(pt_set_save());
        pt_close();
    }
    at = of = -1;
    pt_open_play();
    if (at != d || of != n) fprintf(stderr, "progress %s changed to %d/%d, expected %d/%d\n", rec ? rec : "absent", at, of, d, n);
    assert(at == d && of == n);
}
static void store(void) {
    setenv("DM_VK_IMPORT_PROGRESS", "r", 1);
    assert(vka_pass_typed(TYPED_PASS));   // a new pass, including whole-number textures
    is("1 00 50 50 0\n", -1, 1, 0, 50); is("1 00 50 50 7\n", 0, 1, 0, 50);   // no index, or an empty one
    is("1 00 50 50 50\n", -1, 1, -1, -1);                                    // no room for any: nothing is missing
    is("1 00 20 50 0\n", -1, 1, -1, -1); is("1 00 0 0 0\n", -1, 1, -1, -1); is(NULL, -1, 1, -1, -1);   // open already, none wanted, none recorded
    is("1 00 50 50 0\n", 50, 1, -1, -1); is("1 00 50 50 0\n", 50, 0, 0, 50); is("1 00 20 50 0\n", 50, 0, -1, -1); is(NULL, 9, 0, 0, 9);
    // Play must leave a completed pass, with or without skips, alone even before the update check has run.
    is("1 00 50 50 7\n", 50, 1, -1, -1);
    // A pass checking older settings ran out of space. It kept the older .set until all replacements fit.
    free_mb = 0;
    for (int play = 0; play < 3; play++) is("1 00 50 50 7\n", 50, 0, -1, -1);
    is("1 00 50 50 0\n", 50, 0, 0, 50);   // no previous shortage
    free_mb = 9000;
    is("1 00 50 50 7\n", 50, 0, 0, 50);
    assert(!unlink("r.typed"));   // prepared before the second versions for whole-number textures: one step open, what found no room stays counted, an open pass and one over other settings as they are
    is("1 00 50 50 7\n", 50, 1, 50, 51); assert(out == 7);
    is("1 00 50 51 7\n", 50, 1, -1, -1); is("1 00 51 51 7\n", 51, 1, -1, -1);
    assert(!unlink("r.typed")); is(NULL, 9, 1, 9, 10);
    assert(!unlink("r.typed")); is("1 00 20 50 0\n", 50, 1, -1, -1); is("1 00 50 50 0\n", 50, 0, 0, 50); is("1 00 50 50 0\n", 0, 1, 0, 50);
}
static int noted(void) { return !access("r.parts.short", F_OK); }
static void disk(void) {
    setenv("DM_VK_IMPORT_PROGRESS", "r", 1);
    free_mb = 9000; assert(pt_room() && !noted());
    free_mb = 1900; assert(!pt_room()); pt_short(!pt_full()); assert(noted());   // the disk
    free_mb = 2048; extra_blocks = 255; assert(!pt_room());
    free_mb = 2049; extra_blocks = 0; assert(pt_room());
    pt_short(0); assert(!noted());                                            // the next pass begins
    free_mb = 9000; g_pt_end = 4096ull << 20; assert(!pt_room()); pt_short(!pt_full()); assert(!noted());   // the store's own size
}
static opt_job *head, **tail = &head;
static void put(opt_job *j) { j->next = NULL; *tail = j; tail = &j->next; }
static void optimize(void) {
    gval g[4] = {{0}, {.drawn=8}, {.drawn=100}, {.drawn=8}}; opt_job j[4]; for (int i = 0; i < 4; i++) { j[i].g = &g[i]; put(&j[i]); }
    assert(opt_take(&head, &tail) == &j[2] && g[1].drawn == 4 && g[2].drawn == 50);
    g[3].drawn += 1000;                                                      // the last one, so the tail moves back
    assert(opt_take(&head, &tail) == &j[3] && tail == &j[1].next);
    put(&j[2]);                                                              // still linked in after the removal
    assert(opt_take(&head, &tail) == &j[2]);
    assert(opt_take(&head, &tail) == &j[1] && opt_take(&head, &tail) == &j[0] && !head && tail == &head);
    g[0].drawn = g[1].drawn = 0; put(&j[0]); put(&j[1]);
    assert(opt_take(&head, &tail) == &j[0]);                                 // nothing drawn: the oldest

}

int main(int argc, char **argv) {
    if (argc == 4) queue(argv);
    else {
        V.cache_ctl = 1;
        set_number("DM_VK_PARTS", 1);
        store();
        pt_close();
        disk();
        optimize();
    }
}
int pre_layout_on(void) { return 1; }
uint32_t vka_vs_base, vka_large_last;
int vka_free_parts;
