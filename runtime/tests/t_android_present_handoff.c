// The queue lock given back inside vkQueuePresentKHR (runtime/vulkan/vka_present_handoff.h): the window's queueBuffer goes through ours and ours reaches the window's own;
// a window with another magic number or size, or with another queueBuffer than the first one's, is left as it is
#include <stdio.h>
#include <string.h>
#include "vulkan/vka_present_handoff.h"

static int fails, locked, seen;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static vkaho_queue_fn real;
static int android(void *w, void *b, int fd) { (void)w; (void)b; seen = locked ? -1 : fd; return 7; }   // (waits for the GPU: the lock must be free here)
static int other(void *w, void *b, int fd) { (void)w; (void)b; (void)fd; return 0; }
static int mine(void *w, void *b, int fd) { locked = 0; return real(w, b, fd); }
static vkaho_window window(vkaho_queue_fn q) { vkaho_window w; memset(&w, 0, sizeof w); w.magic = 0x5f776e64; w.version = 192; w.queue = q; return w; }

#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
static struct { pthread_mutex_t qmu; } V = {PTHREAD_MUTEX_INITIALIZER};
static uint64_t clock_ns;
static int enabled, pending;
static int vka_hung(void) { return 0; }
static uint64_t now_ns(void) { return clock_ns; }
static int vka_gate_pending(void) { return pending; }
static void vka_gate_drain(uint64_t start, uint64_t budget) {
    assert(!pthread_mutex_trylock(&V.qmu));
    pthread_mutex_unlock(&V.qmu);
    clock_ns = start + budget;
}
static unsigned lines;
static char line[512];
#define LOG_ON(group) enabled
#define VLOG(...) do { ++lines; snprintf(line, sizeof line, __VA_ARGS__); } while (0)
#include "vulkan/vka_present_gate.h"
static void event(int on, int left, int restore, int generated, int accepted) {
    enabled = on;
    vkap_gate_log(left, restore, generated, accepted, generated ? 0 : 19, 47, 1234567, 42);
}
static void gates(void) {
    for (pending = 0; pending <= 1; pending++) {
        for (unsigned budget = 0; budget <= 30; budget += 30) {
            int had = 0; clock_ns = 0;
            assert(vkap_gate_lock(0, budget, &had) == pending);
            assert(had == (pending && budget) && clock_ns == pending * budget);
            assert(pthread_mutex_trylock(&V.qmu) != 0);
            pthread_mutex_unlock(&V.qmu);
        }
    }
    for (int i = 0; i < 10; i++) { event(0, 1, 1, 0, 1); event(1, 0, 0, 0, 1); }
    assert(!lines);
    for (int i = 0; i < 10; i++) event(1, 3, 0, 1, 1);
    assert(lines == 4 && strstr(line, "generated ticket=0"));
    for (int i = 0; i < 10; i++) event(1, 3, 0, 0, 0);
    assert(lines == 5 && strstr(line, "rejected ticket=19"));
    lines = 0;
    for (int i = 0; i < 10; i++) event(1, 3, i & 1, 0, 1);
    assert(lines == 4);
    assert(strstr(line, "game ticket=19 pending=3 wait_us=1234 frame_fence=47 submit_wait=42 restored=1"));
}

int main(void) {
    gates();
    vkaho_window a = window(android);
    CHECK(vkaho_hook(&a, mine, &real) && a.queue == mine && real == android);
    locked = 1; CHECK(a.queue(&a, NULL, 42) == 7 && seen == 42 && !locked);
    CHECK(vkaho_hook(&a, mine, &real) && real == android);            // the same window again: not chained to itself
    vkaho_window b = window(android); CHECK(vkaho_hook(&b, mine, &real) && b.queue == mine);
    vkaho_window c = window(other); CHECK(!vkaho_hook(&c, mine, &real) && c.queue == other && real == android);
    vkaho_window d = window(android); d.magic++; CHECK(!vkaho_hook(&d, mine, &real) && d.queue == android);
    vkaho_window e = window(android); e.version += 8; CHECK(!vkaho_hook(&e, mine, &real) && e.queue == android);
    CHECK(!vkaho_hook(NULL, mine, &real));
    if (!fails) printf("t_android_present_handoff: ok\n");
    return fails != 0;
}
