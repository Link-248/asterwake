// Advance the watchdog clock without waiting forty seconds for the final dump.
#include "guest/crash.c"
#include <assert.h>

static uint64_t ticket;
static unsigned threads, graphics;
static int busy;
static uint64_t frame(void) { return ticket; }
static int dump_threads(void) { if (busy) return 0; threads++; return 1; }
static void dump_graphics(void) { graphics++; }
static void poll_at(unsigned seconds, unsigned expected) {
    check_frame_stall((uint64_t)seconds * 1000000000);
    assert(threads == expected && graphics == expected);
}

int main(void) {
    unsetenv("DM_STALL_DUMP");
    crash_watch_stalls(frame, dump_threads);
    assert(!g_dump_epoch && !g_dump_frame);
    setenv("DM_STALL_DUMP", "2", 1);
    crash_watch_stalls(frame, dump_threads);
    crash_set_wait_dump(dump_graphics);

    poll_at(100, 0); poll_at(151, 0); poll_at(152, 1);   // no first frame: 50 s more
    threads = graphics = 0;
    ticket = 1;
    poll_at(210, 0); poll_at(211, 0); poll_at(212, 1);
    poll_at(221, 1); poll_at(222, 2); poll_at(251, 2); poll_at(252, 3); poll_at(300, 3);
    ticket++;
    poll_at(301, 3); poll_at(303, 4);
    crash_watch_hold(1);
    poll_at(350, 4);
    crash_watch_hold(0);
    poll_at(351, 4); poll_at(352, 4); poll_at(353, 5);
    crash_watch_hold(1); crash_watch_hold(0);   // both transitions between polls
    poll_at(400, 5); poll_at(402, 6);
    busy = 1;
    check_frame_stall(412000000000ull);
    assert(graphics == 7 && threads == 6);
    busy = 0;
    poll_at(413, 7); poll_at(414, 7);
    // a signed return address loses only its code
    assert(dm_code_addr(0x7a715b1a68) == 0x7a715b1a68 && dm_code_addr((uint64_t)(uintptr_t)main) == (uint64_t)(uintptr_t)main);
    assert(dm_code_addr((uint64_t)(uintptr_t)main | 0x007a000000000000ull) == (uint64_t)(uintptr_t)main);
    puts("Frame stall timing, repeat limit and resume passed");
}
