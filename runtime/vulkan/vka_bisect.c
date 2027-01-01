// Finding a shader by halving (diagnostics): draws and dispatches dropped by their shader's key
#if defined(__ANDROID__)
#include "vka_draw_parts.h"
enum { LISTED = 200 };   // dropped shaders named in the log
static int by_key(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return (x > y) - (x < y); }
// The keys of a file, one at the start of each line in 16 hex digits (the preparation's failed.tsv has that form), sorted. *n: how many; NULL when it cannot be read
static uint64_t *read_keys(const char *path, size_t *n) {
    FILE *f = fopen(path, "re"); uint64_t *k = NULL; size_t cap = 0; char ln[4096]; *n = 0;
    if (!f) return NULL;
    for (int start = 1; fgets(ln, sizeof ln, f); start = strchr(ln, '\n') != NULL) {
        unsigned long long v; int used = 0;
        if (!start || sscanf(ln, "%16llx%n", &v, &used) != 1 || used != 16) continue;
        if (*n == cap) { uint64_t *p = realloc(k, (cap = cap ? 2 * cap : 1024) * sizeof *k); if (!p) break; k = p; }
        k[(*n)++] = v;
    }
    fclose(f); if (*n) qsort(k, *n, sizeof *k, by_key);
    return k;
}
// DM_VK_BISECT=<stage>:<mask hex>:<value hex> (live): drops the draws (stages 0-4) or dispatches (stage 5) whose shader of that stage has
// key & mask == value; a draw without a shader in that stage is kept, and so is one with a geometry shader unless the stage is 2. To find a shader by halving: mask 0 drops every draw that has the stage at all
// DM_VK_BISECT_KEYS=<file> (live): of these only the ones whose key the file has, each named in the log at its first drop
int bisect_drop(vka_shader *const *sh) {
    static uint32_t gen = ~0u; static int stage = -1; static uint64_t mask, val, *keys; static size_t nkeys; static _Atomic unsigned long long n;
    static uint64_t seen[LISTED]; static _Atomic int nseen;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; stage = -1; const char *e = getenv("DM_VK_BISECT"), *file = getenv("DM_VK_BISECT_KEYS"); unsigned long long m = 0, v = 0; int st = -1;
        if (e && sscanf(e, "%d:%llx:%llx", &st, &m, &v) == 3 && st >= 0 && st < VKA_NSTAGE) {
            free(keys); keys = NULL; nkeys = 0; nseen = 0;
            if (file && *file && !(keys = read_keys(file, &nkeys))) { VRED("bisect: no keys read from %s: nothing is dropped", file); return 0; }
            stage = st; mask = m; val = v; VLOG("bisect: dropping stage %d shaders with key & %llx == %llx%s, %zu keys", st, m, v, keys ? " of a list" : "", nkeys);
        } }
    if (stage < 0 || !sh[stage] || (sh[stage]->key & mask) != val) return 0;
    if (stage != 2 && stage < 5 && sh[2]) return 0;   // a draw with a geometry shader is dropped only by a geometry stage bisect
    uint64_t key = sh[stage]->key;
    if (keys) {
        if (!bsearch(&key, keys, nkeys, sizeof key, by_key)) return 0;
        int i = 0; while (i < nseen && seen[i] != key) i++;
        if (i == nseen && i < LISTED) { seen[nseen++] = key; VLOG("bisect: drops %016llx (%d)", (unsigned long long)key, i + 1); }
    }
    if (atomic_fetch_add(&n, 1) % 100000 == 0) VLOG("bisect: dropped %llu so far (last %016llx)", (unsigned long long)n + 1, (unsigned long long)key);
    return 1;
}
#endif
