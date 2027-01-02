#include "fixture.h"
#include "vka_partwarm.c"

// pt_load: each shader of the library asked for once, by as many threads as the pass may use, and the record that says the reading goes on
enum { N = 20000 };
static _Atomic int asked[N], threads;
static _Thread_local int counted;
_Atomic int vka_cache_full;
uint64_t now_ns(void) { return 60000000000ull; }
vka_shader *vka_shader_by_key(uint64_t key) {
    if (!counted) { counted = 1; threads++; }
    asked[key - 1]++;
    usleep(key % 200 ? 0 : 1000);
    return NULL;
}

int main(int argc, char **argv) {
    static uint64_t keys[N];
    int n = atoi(argv[1]);
    g_pt_workers = atoi(argv[2]);
    for (int i = 0; i < n; i++) keys[i] = i + 1;
    assert(setenv("DM_VK_IMPORT_PROGRESS", "pass", 1) == 0);
    pt_load(keys, n);
    for (int i = 0; i < N; i++) assert(asked[i] == (i < n));
    assert(threads <= (g_pt_workers > 1 ? g_pt_workers : 1) && (n < 1000 || threads == (g_pt_workers > 1 ? g_pt_workers : 1)));
    assert(!access("pass.plan", F_OK) == (n > 0));
}
