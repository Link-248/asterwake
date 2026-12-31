// The translated counter and SVC paths with hle_os.c's real clock and pause. No asynchronous thread stop.
#include "guest/hle.h"
#include "guest/arm32.h"
#include <assert.h>
#include <pthread.h>
#include <unistd.h>

uint64_t arm32_read_cntpct(void);
void arm32_svc_dispatch(uint32_t num, arm32_ctx_t *ctx);

static _Atomic int started, done;
static int entered, called, dispatched_early;
static uint64_t result;
int dm_is_guest_thread(void) { return 1; }
void thr_svc_enter(uint64_t *r, uint64_t pc) { assert(!entered); entered = 1; }
void thr_svc_leave(void) { assert(entered); entered = 0; }
uint64_t svc_dispatch(int num, uint64_t *r, uint64_t pc) {
    assert(entered && num == 0x10);
    if (!dm_host_work && dm_guest_suspended()) dispatched_early++;
    called++; r[0] = 2; return 0;
}
Result sf_send_sync_request(uint32_t h, uint32_t *m, uint64_t size) { abort(); }

// Other host services, unused here.
struct dm_flags g_flag; uint64_t g_t0_ns;
module_t *g_mod; int g_nmod;
void *module_sym(module_t *m, const char *name) { return NULL; }
void *guest_sym(const char *name) { return NULL; }
int dm_sdk_ounce(void) { return 0; }
void dm_guest_clock_advanced(void) {}
void crash_watch_frame(void) {}

static void *guest(void *arg) {
    started = 1;
    if (arg) {
        arm32_ctx_t ctx = {0};
        arm32_svc_dispatch(0x10, &ctx);
        result = ctx.r[0];
    } else result = arm32_read_cntpct();
    done = 1;
    return NULL;
}

int main(void) {
    alarm(10);
    int failed = 0;
    for (int reason = 0; reason <= 3; reason++) {
        if (reason == 2) continue;
        started = done = 0;
        if (reason) guest_clock_freeze_for(reason, 1); else dm_guest_suspend(1);
        uint64_t frozen = guest_ticks();
        pthread_t t;
        assert(!pthread_create(&t, NULL, guest, reason ? NULL : &t));
        while (!started) usleep(100);
        for (int i = 0; i < 50 && !done; i++) usleep(1000);
        int early = done;
        if (reason) guest_clock_freeze_for(reason, 0); else dm_guest_suspend(0);
        assert(!pthread_join(t, NULL) && done);
        int ok = !early && (reason ? result > frozen : !dispatched_early && called == 1 && !entered && result == 2);
        printf("%s %s (hold %d): returned during hold = %d\n", ok ? "PASS" : "FAIL", reason ? "counter" : "SVC", reason, early);
        failed += !ok;
    }
    // The keyboard freezes time without stopping reads. Host work can still finish during suspension.
    guest_clock_freeze_for(2, 1);
    assert(arm32_read_cntpct() == guest_ticks());
    guest_clock_freeze_for(2, 0);
    dm_host_work = 1; dm_guest_suspend(1); guest_clock_freeze_for(1, 1);
    assert(arm32_read_cntpct() == guest_ticks());
    guest(&called); assert(called == 2 && !entered && result == 2);
    guest_clock_freeze_for(1, 0); dm_guest_suspend(0); dm_host_work = 0;
    return failed != 0;
}
