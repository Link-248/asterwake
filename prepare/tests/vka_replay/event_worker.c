#include "waits.c"

uint64_t vka_tick_done(void) { return 0; }
qs *event_queue(void) {
    t_worker = 1;
    g_cpu_want = 1;
    now = 1;   // first poll is just after parking
    g_evlog = 10;
    g_qs.note = qs_note_cb;
    return &g_qs;
}
qs_sub *submission(const void *list, int serial, int fence) {
    job_t j = {.kind=J_SUB, .serial=serial, .fence=fence, .nh=1};
    int cap = 0, sq = -1;
    fence_syncs(list, fence, 0, &j, &cap, &sq);
    j.h = malloc(sizeof *j.h);
    j.h[0] = list;
    return queued_submission(&j);
}
void queued_timeout(void) {
    g_qs.now = qs_now_cb; g_qs.pending = qs_pending_cb; g_qs.park_ns = 200000000;
    qs_step(0);
    // Either a timed wait woke before the input was picked, or the worker picked it and polls before replay.
    g_qout = NJOB - 2; g_qin = NJOB + 1;
    g_q[NJOB - 2].kind = J_PRESENT; g_q[NJOB - 1].kind = J_WAIT;
    assert(!qs_pending_cb(NULL));
    g_q[0].kind = J_SUB; now += 300000000;
    qs_step(0); qs_step(1);
}
