// The timed sleeps of guest threads, and the wait for the ones that end about now before guest memory goes away. Part of hle_thread.c, which alone includes it.
#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

// When each sleeping guest thread is due (host monotonic ns), 0 = free. More sleepers than places: the rest are not waited for
enum { SLEEPERS = 64 };
static _Atomic uint64_t g_sleepers[SLEEPERS];
static _Atomic uint64_t *sleeper_enter(uint64_t due) {
    static _Atomic unsigned threads;
    static __thread unsigned mine;   // each thread starts at a place of its own, so the first try nearly always finds it free
    if (!mine) mine = atomic_fetch_add(&threads, 1) + 1;
    for (unsigned i = 0; i < SLEEPERS; i++) {
        _Atomic uint64_t *at = &g_sleepers[(mine + i) % SLEEPERS]; uint64_t none = 0;
        if (atomic_compare_exchange_strong(at, &none, due)) return at;
    }
    return NULL;
}
static void sleeper_leave(_Atomic uint64_t *at) { if (at) atomic_store(at, 0); }

static void sleep_once(uint64_t ns) { struct timespec ts = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)}; nanosleep(&ts, 0); }
// Sleep until dl (host monotonic ns) on time: macOS nanosleep / mach_wait_until carry timer slack; measured, 33 ms sleeps take about 36.4 ms, 5 ms take 6.1 ms, 1 ms take 1.26 ms (the same at any QoS).
// Metroid Dread's sound thread sleeps "33 ms minus this round's work" (main+0xf95b0), and on the host its period became 36.9 ms; cutscenes render a frame whenever the audio play position that thread updates moves, so they ran at about 27 fps (30 on the Switch).
// Each step sleeps only 3/4 of the remaining time (the slack is at most about 25%, so it never oversleeps), looping until the time is reached: a 33 ms sleep takes about 5 system calls with an error of tens of microseconds, and nothing spins
static void sleep_precise(uint64_t dl) {
    _Atomic uint64_t *at = sleeper_enter(dl);
    for (int i = 0; i < 16; i++) {
        uint64_t now = now_ns();
        if (now >= dl) break;   // never early: a sleep on Horizon lasts at least its time (Atmosphere's TestSvc, test_sleep_thread.cpp)
        uint64_t rem = dl - now;
        sleep_once(rem < 100000 ? rem : rem - rem / 4);
    }
    sleeper_leave(at);
}
// The short sleep a repeated yield becomes
static void sleep_yielded(uint64_t ns) {
    _Atomic uint64_t *at = sleeper_enter(now_ns() + ns);
    sleep_once(ns);
    sleeper_leave(at);
}

// Called before guest memory is given back (hle_svc.c guest_release): the guest threads whose sleep is over, or is within SOON_NS, get to run first. Kirby Air Riders' film
// worker polls a "finished" byte with SleepThread(100 us) (main+0x2ecff20). The thread that ends the film sets the byte and the game gives the block that holds it back. On
// Horizon the sleep ends on time. Here it ends up to 0.1 ms late (timer slack) while the phone's core reaches the release sooner, and the worker's last read hit the released
// block. Bounded: all releases together wait at most MOST_NS in each SPAN_NS, so a game that gives back thousands of blocks beside a polling thread, or one whose thread is
// stopped in its sleep (SetThreadActivity), loses little. The caller holds g_map_lock, which guards the two counters
void dm_guest_sleepers_pass(void) {
    enum { SOON_NS = 200000, MOST_NS = 1000000, SPAN_NS = 16000000, STEP_NS = 20000 };
    static uint64_t span, spent;   // the start of the current span and what was waited in it
    uint64_t t0 = now_ns(), due[SLEEPERS]; int waiting = 0;
    for (int i = 0; i < SLEEPERS; i++) { due[i] = atomic_load(&g_sleepers[i]); if (due[i] > t0 + SOON_NS) due[i] = 0; waiting |= due[i] != 0; }
    if (!waiting) return;
    if (t0 - span >= SPAN_NS) { span = t0; spent = 0; }
    if (spent >= MOST_NS) return;
    for (int i = 0; i < SLEEPERS; i++)
        while (due[i] && atomic_load(&g_sleepers[i]) == due[i] && spent + (now_ns() - t0) < MOST_NS) sleep_once(STEP_NS);
    sleep_once(STEP_NS);   // a thread that just woke still has the way out of its system call before it
    spent += now_ns() - t0;
}
