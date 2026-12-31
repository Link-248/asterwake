// Shader parts loaded ahead under memory pressure (runtime/vulkan/vka_partslive.h, vka_pso.c la_one and la_sweep)
#include "vulkan/vka_partslive.h"
#include <stdio.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static vkpl_state S;
static void note(uintptr_t n, int fresh, uint64_t t) { vkpl_note(&S, (void *)(n << 8), fresh, 1, "key", 4, n, 100, t); }
static int take(uint64_t now, uint32_t keep, uint64_t age) {   // the part taken, 0 = none
    vkpl_part *q = vkpl_take(&S, now, keep, age); if (!q) return 0;
    int n = (int)q->h; CHECK((uintptr_t)q->lib >> 8 == q->h && !strcmp(q->key, "key") && q->raw == 100, "part %d comes back as it was noted", n);
    vkpl_free(q); return n;
}

static uint64_t avail, reads;
static uint64_t read_mb(void) { reads++; return avail; }
static void memory(void) {
    const uint64_t sec = 1000000000, age = 60 * sec;
    uint64_t t = age + sec;
    for (int i = 1; i <= 3000; i++) note(i, 1, i);
    note(1, 0, t);
    avail = 4096;
    for (int i = 0; i < 10000; i++) {
        CHECK(!vkpl_memory(&S, t + i, 2048, read_mb), "no reason to stop loading");
        CHECK(vkpl_keep(&S, NAN, 0) < 0, "old parts stay with memory to spare");
    }
    CHECK(reads == 1, "loading and sweeping share one reading, got %llu", (unsigned long long)reads);
    CHECK(vkpl_keep(&S, NAN, 1) == 2048 && vkpl_keep(&S, -1, 1) < 0 && vkpl_keep(&S, 5000, 1) == 5000, "near the most to load ahead the oldest go back, unless a count is set");
    CHECK(vkpl_keep(&S, 2048, 0) == 2048 && vkpl_keep(&S, 7, 0) == 7 && vkpl_keep(&S, 0, 0) == 0 && vkpl_keep(&S, -1, 0) < 0, "live counts override free memory");
    avail = 2048;
    CHECK(!vkpl_memory(&S, t += sec, 2048, read_mb) && vkpl_keep(&S, NAN, 0) < 0, "at the reserve, no pressure yet");
    avail = 2047;
    CHECK(vkpl_memory(&S, t += sec, 2048, read_mb) && vkpl_keep(&S, NAN, 0) < 0, "under the reserve, stop loading, but keep what is loaded");
    avail = 1536;
    CHECK(vkpl_memory(&S, t += sec, 2048, read_mb) && vkpl_keep(&S, NAN, 0) < 0, "at three quarters of it, still nothing goes back");
    avail = 1535;
    CHECK(vkpl_memory(&S, t += sec, 2048, read_mb) && vkpl_keep(&S, NAN, 0) == 2048, "under three quarters, start giving back");
    CHECK(take(t, vkpl_keep(&S, NAN, 0), age) == 2, "the part named again stays");
    avail = 1663;
    CHECK(vkpl_memory(&S, t += sec, 2048, read_mb) && vkpl_keep(&S, NAN, 0) == 2048, "pressure persists inside the band");
    avail = 1664;
    CHECK(vkpl_memory(&S, t += sec, 2048, read_mb) && vkpl_keep(&S, NAN, 0) < 0, "stop at the upper edge");
    avail = 1537;
    CHECK(vkpl_memory(&S, t += sec, 2048, read_mb) && vkpl_keep(&S, NAN, 0) < 0, "no swing on the way down");
    avail = 0;
    CHECK(!vkpl_memory(&S, t += sec, 2048, read_mb) && vkpl_keep(&S, NAN, 0) == 2048, "unknown memory uses the old rules for both loading and keeping");
    CHECK(reads == 9, "one reading a second");
    avail = 2303;
    CHECK(vkpl_memory(&S, t += sec, 3072, read_mb) && vkpl_keep(&S, NAN, 0) == 2048, "the loading reserve can change");
    avail = 2431;
    CHECK(vkpl_memory(&S, t += sec, 3072, read_mb) && vkpl_keep(&S, NAN, 0) == 2048, "the upper edge follows it");
    avail = 1024;
    CHECK(!vkpl_memory(&S, t += sec, 0, read_mb) && vkpl_keep(&S, NAN, 0) == 2048, "disabling the load gate leaves the default memory protection");
    while (take(t, 0, 0)) {}
}

// Compare each sweep with the old policy, including a burst, a repeated name and parts that turn a minute old during the run.
static void short_of_memory(uint64_t mb) {
    const uint64_t sec = 1000000000, age = 60 * sec;
    static vkpl_state old;
    S = (vkpl_state){0}; avail = mb;
    for (int i = 1; i <= 38000; i++) {
        uint64_t t = i * (sec / 1000);
        note(i, 1, t);
        vkpl_note(&old, (void *)((uintptr_t)i << 8), 1, 1, "key", 4, i, 100, t);
    }
    note(1, 0, 40 * sec);
    vkpl_note(&old, (void *)256, 0, 1, "key", 4, 1, 100, 40 * sec);
    for (uint64_t t = 50 * sec; t < 220 * sec; t += sec) {
        CHECK(vkpl_memory(&S, t, 2048, read_mb) == (mb != 0), "pause only for known low memory");
        for (int j = 0; j < 256; j++) {
            vkpl_part *q = vkpl_take(&old, t, 2048, age);
            int got = take(t, vkpl_keep(&S, NAN, 0), age);
            CHECK(got == (q ? (int)q->h : 0), "same part as the fixed count");
            if (!q) break;
            vkpl_free(q);
        }
        CHECK(S.n == old.n, "held %u, fixed count held %u", S.n, old.n);
    }
    CHECK(S.n == 2048 && S.newest->h == 1, "only the newest remain");
    while (take(220 * sec, 0, 0)) {}
    while (old.n) vkpl_free(vkpl_take(&old, 220 * sec, 0, 0));
}

int main(void) {
    int r;
    CHECK(!take(1000, 0, 0), "nothing noted, nothing taken");
    note(9, 0, 1); CHECK(!S.n, "a part made in play is never in here");
    for (int i = 1; i <= 5; i++) note(i, 1, 100 * i);
    note(1, 0, 600);   // a new program shares part 1
    CHECK(S.n == 5, "%u parts, expected 5", S.n);
    CHECK((r = take(1000, 3, 500)) == 2, "the oldest goes: 2, since 1 was named again (%d)", r);
    CHECK((r = take(700, 3, 500)) == 0, "a young one stays past the count (%d)", r);
    CHECK((r = take(1000, 3, 500)) == 3, "and goes once old enough (%d)", r);
    CHECK((r = take(9000, 3, 500)) == 0, "the newest three stay however old (%d)", r);
    note(2, 1, 9500); CHECK((r = take(9999, 3, 500)) == 4, "loaded again it is the newest (%d)", r);
    CHECK(take(9999, 0, 0) == 5 && take(9999, 0, 0) == 1 && take(9999, 0, 0) == 2 && !take(9999, 0, 0), "keep 0 empties it, oldest first");
    CHECK(!S.n && !S.oldest && !S.newest, "empty again");
    for (int i = 1; i <= 20000; i++) note(i, 1, i);
    for (int i = 1; i <= 20000; i += 2) note(i, 0, 30000 + i);
    int even = 0; while ((r = take(100000, 10000, 1000))) { CHECK(!(r & 1), "part %d was named again", r); even++; }
    CHECK(even == 10000 && S.n == 10000, "%d taken, %u left, expected 10000 of both", even, S.n);
    while (take(100000, 0, 0)) {}
    for (int i = 0; i < VKPL_BUCKETS; i++) CHECK(!S.b[i], "a chain left over");
    memory();
    short_of_memory(1024);
    short_of_memory(0);
    printf(g_fail ? "%d failed\n" : "ok\n", g_fail);
    return g_fail != 0;
}
