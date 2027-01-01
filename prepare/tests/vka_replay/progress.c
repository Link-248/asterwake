#define mallopt(...) (abort(), 0)
#include "fixture.h"
#include "vka_pso_parts.h"
#include <sys/resource.h>
#undef VKA_ENV
#undef VLOG
#undef VLOGQ
#undef LOG_ON
#define gettid() 1
#define mem_avail_mb() test_available()
#define vka_fp_host(...) ((void)0)
#define pc_open() ((void)0)
#define setpriority(...) ((void)0)
#define pause_point() ((void)0)
#define VKA_ENV(name, def) (strcmp(name, "DM_VK_PREWARM_MAX") ? (def) : limit)
#define VLOG(...) snprintf(message, sizeof message, __VA_ARGS__)
#define VLOGQ(g, ...) VLOG(__VA_ARGS__)
#define LOG_ON(g) 1
static int limit = 8192, remaining, calls, at[128];
static char message[2048];
int nxhost_source_progress(void);
static uint64_t test_available(void) { return remaining-- > 0 ? 4096 : 1024; }
int vka_prepare_source_pair(uint64_t v, uint64_t f) {
    at[calls++] = nxhost_source_progress();
    return v == 1 && f == 2;
}
#include "vka_psohold.c"

static void check(const char *plan, int room, int status, const char *summary) {
    FILE *f = tmpfile(); assert(f);
    fputs(plan, f); rewind(f);
    remaining = room; calls = 0;
    pw_source_main(f);
    assert(nxhost_source_progress() == status);
    assert(strstr(message, summary));
}
int main(void) {
    assert(nxhost_source_progress() == -2);
    check("", 9, -1, "0/0 archive stage pairs checked, 0 usable");
    check("1 2 1\n1 2 1\n1 2 1\n", 3, 100, "3/3 archive stage pairs checked, 3 usable");
    assert(calls == 3 && at[0] == 0 && at[1] == 33 && at[2] == 66);
    check("1 2 1\n2 1 1\nmalformed\n", 3, -3, "3/3 archive stage pairs checked, 1 usable");
    assert(calls == 2);
    check("1 2 1\n1 2 1\n", 1, -3, "1/2 archive stage pairs checked, 1 usable");
    assert(calls == 1 && strstr(message, "memory cutoff 1"));
    check("1 2 1\n", 0, -3, "0/1 archive stage pairs checked, 0 usable");
    limit = 1;
    check("1 2 1\n2 1 1\n", 1, 100, "1/1 archive stage pairs checked, 1 usable");
}
