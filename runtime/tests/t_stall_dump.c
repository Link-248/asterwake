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

    poll_at(100, 0);   // no first frame
    ticket = 1;
    poll_at(110, 0); poll_at(111, 0); poll_at(112, 1);
    poll_at(121, 1); poll_at(122, 2); poll_at(151, 2); poll_at(152, 3); poll_at(200, 3);
    ticket++;
    poll_at(201, 3); poll_at(203, 4);
    crash_watch_hold(1);
    poll_at(250, 4);
    crash_watch_hold(0);
    poll_at(251, 4); poll_at(252, 4); poll_at(253, 5);
    crash_watch_hold(1); crash_watch_hold(0);   // both transitions between polls
    poll_at(300, 5); poll_at(302, 6);
    busy = 1;
    check_frame_stall(312000000000ull);
    assert(graphics == 7 && threads == 6);
    busy = 0;
    poll_at(313, 7); poll_at(314, 7);
    puts("Frame stall timing, repeat limit and resume passed");
}
