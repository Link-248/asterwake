#pragma once
// Return with the queue locked, including after the deadline expires.
static inline int vkap_gate_lock(uint64_t gw_t0, uint64_t gw_ns, int *had) {
    int gw_left;
    for (;;) {
        pthread_mutex_lock(&V.qmu);
        gw_left = vka_hung() ? 0 : vka_gate_pending();
        if (!gw_left || !gw_ns || now_ns() - gw_t0 >= gw_ns) break;
        pthread_mutex_unlock(&V.qmu);   // (the replay's gated submission and its opening need no lock of ours, but its other submissions take this one)
        *had = 1; vka_gate_drain(gw_t0, gw_ns);
    }
    return gw_left;
}

static inline void vkap_gate_log(int gw_left, int gw_restore, int generated, int accepted,
                                 uint64_t ticket, uint64_t fence, uint64_t gw_wait, uint64_t submit) {
    if (gw_left && LOG_ON(present)) {   // short captures can end before the 600-frame summary
        static _Atomic unsigned shown[3];
        unsigned kind = !accepted ? 2 : generated ? 1 : 0;
        if (atomic_fetch_add_explicit(&shown[kind], 1, memory_order_relaxed) < (accepted ? 4u : 1u))
            VLOG("present: gate %s ticket=%llu pending=%d wait_us=%llu frame_fence=%llu submit_wait=%llu restored=%d",
                 !accepted ? "rejected" : generated ? "generated" : "game",
                 (unsigned long long)ticket, gw_left, (unsigned long long)(gw_wait / 1000),
                 (unsigned long long)fence, (unsigned long long)submit, gw_restore);
    }
}
