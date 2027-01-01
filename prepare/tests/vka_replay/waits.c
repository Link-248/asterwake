// A controlled scheduler for the worker's CPU placement and wait tests.
#include "vka.h"
#include <assert.h>
#include <sys/resource.h>
#include <dirent.h>
#include <unistd.h>
#include <sched.h>
#undef VKA_ENV
#define vka_compiler_thread(...) (abort(), -1)
#define sysconf test_sysconf
#define sched_getaffinity test_getaffinity
#define sched_setaffinity test_setaffinity
#define opendir test_open
#define readdir test_read
#define closedir test_close
#define vka_env_str test_string
#define cpu_set_t set_t
#undef CPU_ZERO
#undef CPU_SET
#undef CPU_ISSET
typedef struct { unsigned m; } set_t;
#define CPU_ZERO(s) ((s)->m = 0)
#define CPU_SET(c, s) ((s)->m |= 1u << (c))
#define CPU_ISSET(c, s) ((s)->m >> (c) & 1)
#define getpriority prio_get
#define setpriority prio_set
#define VKA_ENV(n, d) env_of(n, d)
#define UNSET 9999
static int e_replay, e_lead, e_lock = 1, moved, parked, nn[8] = {-8, -4, -4, -4, -4, -14}, sets; static unsigned self = 255; static uint64_t now = 1000000000;
static long clocks[8] = {2016000, 2016000, 2016000, 2803200, 2803200, 2803200, 2803200, 3187200};
static int env_of(const char *n, int d) { return !strcmp(n, "DM_VK_AFF_REPLAY") ? (e_replay == UNSET ? d : e_replay) : !strcmp(n, "DM_VK_LEAD_NICE") ? (e_lead == UNSET ? d : e_lead) : !strcmp(n, "DM_VK_LEAD_LOCK") ? e_lock : d; }
static long sysconf(int n) { (void)n; return 8; }
static int sched_setaffinity(int t, size_t n, const set_t *s) { (void)t; (void)n; sets++; if (parked && s->m == 128) { errno = 22; return -1; } self = s->m; return 0; }
static int sched_getaffinity(int t, size_t n, set_t *s) { (void)t; (void)n; s->m = self; return 0; }
static int getpriority(int w, unsigned t) { (void)w; return nn[t - 100]; }
static int setpriority(int w, unsigned t, int v) { (void)w; nn[t - 100] = v; return 0; }
static uint64_t used[8];   /* processor time of threads 100 to 107 */
static int cpu_of(clockid_t c, struct timespec *t) { uint64_t u = c == CLOCK_MONOTONIC ? now : used[~((unsigned)c >> 3 | 7u << 29) - 100]; t->tv_sec = (time_t)(u / 1000000000); t->tv_nsec = (long)(u % 1000000000); return 0; }
#define clock_gettime cpu_of
static int at;
static DIR *opendir(const char *p) { static char d; (void)p; at = 100; return (DIR *)&d; }
static struct dirent *readdir(DIR *d) { static struct dirent e; (void)d; if (at > 105) return NULL; snprintf(e.d_name, sizeof e.d_name, "%d", at++); return &e; }
#define second(a, b) do { now += 1100000000; used[0] += (a) * 11000000ull; used[1] += (b) * 11000000ull; aff_check(); } while (0)   /* the two lead threads busy for so many percent */
static int closedir(DIR *d) { (void)d; return 0; }
static FILE *clk(const char *p) { int c = 0; sscanf(p, "/sys/devices/system/cpu/cpu%d/", &c); static char b[8][16]; int n = snprintf(b[c], 16, "%ld", clocks[c]); return fmemopen(b[c], (size_t)n, "r"); }
#define fopen(p, m) clk(p)
static const char *e_edges; static int edges_set; static char edges[32];   /* DM_QOS_EDGES as live control sees it; how often it was passed on, and what */
static int vka_env_str(const char *key, char *out, size_t n) { assert(!strcmp(key, "DM_QOS_EDGES")); if (!e_edges) return 0; snprintf(out, n, "%s", e_edges); return 1; }
static int lock_prio = -1; void dm_lead_locks(int p) { lock_prio = p; }
void dm_qos_edges(const char *e) { edges_set++; snprintf(edges, sizeof edges, "%s", e ? e : "default"); }
/* main thread, first worker, second worker, a background thread of core 0, a worker of core 1 with a better priority */
int dm_guest_pinned(int *tid, int *core, int *prio, int cap) {
    static const int c[5] = {0, 0, 1, 0, 1}, p[5] = {44, 44, 44, 48, 30}; assert(cap >= 128);
    for (int i = 0; i < 5; i++) { tid[i] = 100 + i; core[i] = c[i] + (i == 1 && moved); prio[i] = p[i]; }
    return 5;
}

static int raw;
#define vka_tex_raw_pending(a, n) raw
#include "vka_worker.c"
#include "staging.inc"
void enable_waits(void) { g_qs_on = 1; }
void use_worker(int on) { g_on = g_up = on; }
void affinity(void) {
    aff_check(); assert(self == 255 && !sets);
    /* the fastest core is parked: refused, tried again, and again after the phone put the thread back on all cores */
    e_replay = -1; parked = 1; aff_check(); assert(self == 255 && sets == 1);
    aff_check(); assert(sets == 1); now += 200000000; parked = 0; aff_check(); assert(self == 128);
    now += 200000000; aff_check(); assert(sets == 2); self = 255; now += 200000000; aff_check(); assert(self == 128);
    e_replay = 0; aff_check(); assert(self == ~0u);   /* off again, without a restart */
    /* core 0's threads first, not its background thread and not the other cores'; a host thread that inherited the value goes back */
    nn[5] = -14; e_lead = -14; aff_check(); assert(nn[0] == -8 && nn[5] == -4); second(12, 19);
    assert(nn[0] == -14 && nn[1] == -14 && nn[2] == -4 && nn[3] == -4 && nn[4] == -4);
    nn[0] = -8; second(12, 19); assert(nn[0] == -14);
    /* one spins: its own priority until it is calm again */
    second(12, 95); assert(nn[0] == -14 && nn[1] == -4); second(12, 40); assert(nn[1] == -4); second(12, 20); assert(nn[1] == -14); second(45, 20); assert(nn[0] == -14);
    /* its value is lent for the moment (the owner of a lock): never kept as its own */
    second(12, 95); assert(nn[1] == -4); nn[1] = -13; second(12, 95); nn[1] = -4; second(12, 20); assert(nn[1] == -14); second(12, 95); assert(nn[1] == -4); second(12, 20);
    /* the game moves one to another core; the switch goes off */
    moved = 1; second(12, 20); assert(nn[1] == -4 && nn[0] == -14);
    assert(lock_prio == 44); e_lock = 0; aff_check(); assert(lock_prio == -1); e_lock = 1; aff_check(); assert(lock_prio == 44);   /* and they lend their place to the owner of a lock */
    e_lead = 0; aff_check(); assert(nn[0] == -8 && nn[1] == -4 && lock_prio == -1);
    /* with nothing set only the priority is on */
    /* one that left core 0 with a priority of the game's and a loan on it: left alone */
    moved = 0; e_lead = -14; aff_check(); second(12, 20); assert(nn[1] == -14); moved = 1; nn[1] = -13; second(12, 20); assert(nn[1] == -13); nn[1] = -4; e_lead = 0; aff_check();
    moved = 0; e_replay = e_lead = UNSET; aff_check(); second(12, 19); assert(self == ~0u && nn[0] == -14 && nn[1] == -14 && nn[2] == -4);
    /* DM_QOS_EDGES is passed on once for each live change, and its default when it is taken away */
    assert(!edges_set); e_edges = "28,44"; aff_check(); assert(!edges_set);
    vka_env_gen++; aff_check(); aff_check(); assert(edges_set == 1 && !strcmp(edges, "28,44"));
    e_edges = NULL; vka_env_gen++; aff_check(); assert(edges_set == 2 && !strcmp(edges, "default"));
}
int mtl_addr(uint64_t a, uint64_t n, void **buf, uint64_t *off) { return 1; }
void vka_as_note(const void *rec, uint64_t fence) { abort(); }
size_t dm_copy_span(const tex_t *t, const NVNcopyRegion *r, int64_t row, int64_t img, int64_t *a, int64_t *b) { return 1; }
