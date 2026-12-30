"""Run the production SPSC encoder ring and wait/wake handshake; mock only driver calls."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class EncoderWait(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "C compiler required")
    def test_ring_sleep_flush_and_wrap(self):
        src = (ROOT / "dm/gfx/vk_android/vka_enc.c").read_text()
        start = src.index("static void *enc_main(")
        worker = src[start:src.index("// ---------- Interface", start)]
        pre = r'''
        #define _GNU_SOURCE
        #include <assert.h>
        #include <pthread.h>
        #include <sched.h>
        #include <stdatomic.h>
        #include <stdint.h>
        #include <stdio.h>
        #include <stdlib.h>
        #include <string.h>
        #include <time.h>
        #include <unistd.h>
        #include "vka_enc.h"
        typedef void *VkCommandBuffer;
        enum { RING = VKA_ENC_RING_BYTES, E_WRAP = VKA_ENC_WRAP, E_CALL = VKA_ENC_CALL, E_N = 4 };
        typedef vka_enc_hdr hdr;
        static vka_enc_ring g_enc;
        static _Atomic int lost, g_enc_tid, g_running = -1;
        static uint64_t g_kn[E_N], g_kt[E_N], g_ktn[E_N];
        #define KADD(a, i, v) __atomic_store_n(&(a)[i], (a)[i] + (v), __ATOMIC_RELAXED)
        #define vka_fp_host(name) ((void)0)
        static int vka_hung(void) { return atomic_load_explicit(&lost, memory_order_acquire); }
        #define VRED(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); abort(); } while (0)
        static void vka_perf_thread(int nice) { (void)nice; }
        #if defined(__APPLE__)
        static int mock_gettid(void) { uint64_t tid = 0; pthread_threadid_np(NULL, &tid); return (int)(tid & 0x7fffffff); }
        #define gettid() mock_gettid()
        #define pthread_setname_np(th, nm) pthread_setname_np(nm)
        #endif
        static void enc_stall_log(void *ctx, uint64_t want, uint64_t el_ns) {
            (void)ctx;
            VRED("stall want=%llu el_ns=%llu", (unsigned long long)want, (unsigned long long)el_ns);
        }
        static void enc_timeout_log(void *ctx, uint64_t h, uint64_t t) {
            (void)ctx;
            VRED("timeout with waiting work head=%llu tail=%llu", (unsigned long long)h, (unsigned long long)t);
        }
        static inline void *rec_alloc(uint32_t id, size_t n) { return vka_enc_alloc(&g_enc, id, n, enc_stall_log, NULL); }
        static inline void rec_done(size_t n) { vka_enc_commit(&g_enc, n); }
        static inline void wait_tail(uint64_t want) { vka_enc_wait_tail(&g_enc, want, enc_stall_log, NULL); }
        static const hdr *_Atomic g_cur;
        static void crash_note(void *addr) { (void)addr; }
        static void dm_fault_explain_register(void (*fn)(void *)) { assert(fn == crash_note); }
        static uint64_t expected;
        static void run(const hdr *r) {
            const uint64_t *p = (const uint64_t *)(r + 1);
            assert(r->id == E_CALL && p[0] == expected++);
            for (unsigned i = 1; i < (r->size - sizeof *r) / sizeof *p; ++i)
                assert(p[i] == (p[0] ^ (UINT64_C(0x8123987654321000) + i)));
        }
        '''
        post = r'''
        static void idle(void) {
            uint64_t t0 = vka_enc_cnt();
            while (!atomic_load_explicit(&g_enc.csleep, memory_order_acquire)) {
                assert(vka_enc_ticks_to_ns(vka_enc_cnt() - t0) < 2000000000ull);
                sched_yield();
            }
        }
        static void record(uint64_t seq) {
            size_t n = 64 + (seq % 31) * 8;
            hdr *r = rec_alloc(E_CALL, n);
            uint64_t *p = (uint64_t *)(r + 1); p[0] = seq;
            for (unsigned i = 1; i < (n - sizeof *r) / sizeof *p; ++i)
                p[i] = seq ^ (UINT64_C(0x8123987654321000) + i);
            rec_done(n);
        }
        int main(void) {
            uint8_t *buf = malloc(RING); assert(buf);
            vka_enc_ring_init(&g_enc, buf, RING);
            pthread_t th; assert(!pthread_create(&th, NULL, enc_main, NULL));
            // Consumer parks cleanly after the short default idle spin window (8 us).
            uint64_t t0 = vka_enc_cnt();
            idle();
            uint64_t park_ns = vka_enc_ticks_to_ns(vka_enc_cnt() - t0);
            assert(park_ns < 500000000ull);

            // Zero-spin mode: skip spin straight to futex.
            atomic_store_explicit(&g_enc.spin_ticks, 0, memory_order_relaxed);
            atomic_store_explicit(&g_enc.idle_ticks, 0, memory_order_relaxed);
            // A record below the batch threshold stays unpublished until sync forces it out.
            record(0); assert(vka_enc_head_pos(&g_enc) == 0);
            wait_tail(g_enc.ph); idle();

            // Wake a sleeping consumer with a run of batches; the flush at the wait stays mandatory.
            uint64_t seq = 1;
            for (; seq < 500; seq++) record(seq);
            wait_tail(g_enc.ph); idle();

            // Many transitions between idle, publishing, and producer tail waits.
            g_enc.batch = 0;
            uint64_t t12 = vka_enc_ns_to_ticks(12000), t8 = vka_enc_ns_to_ticks(8000);
            for (; seq < 20000; seq++) {
                if (!(seq % 97)) {
                    atomic_store_explicit(&g_enc.spin_ticks, seq % 2 ? t12 : 0, memory_order_relaxed);
                    atomic_store_explicit(&g_enc.idle_ticks, seq % 2 ? t8 : 0, memory_order_relaxed);
                }
                record(seq);
                if (!(seq % 7)) wait_tail(g_enc.ph);
            }

            // Fill past ring capacity with pending unpublished data: rec_alloc must
            // flush before waiting for room. Unequal record sizes force wrap padding.
            g_enc.batch = RING * 2;
            for (; seq < 250000; seq++) record(seq);
            wait_tail(g_enc.ph); idle();
            assert(vka_enc_tail_pos(&g_enc) == g_enc.ph && expected == seq && g_enc.ph > RING * 4);

            // Loss before pending GPU callbacks are published: still acknowledge them
            // to a waiting producer while making no more driver calls.
            g_enc.batch = RING * 2; g_enc.pub = g_enc.ph;
            for (uint64_t i = 0; i < 100; i++) record(seq + i);
            atomic_store_explicit(&lost, 1, memory_order_release);
            wait_tail(g_enc.ph); idle();
            assert(expected == seq && vka_enc_tail_pos(&g_enc) == g_enc.ph);
            puts("production ring: deadlines, zero spin, sleep/wake, flush, capacity and wrap passed");
            return 0;
        }
        '''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "encoder.c"
            binary = Path(tmp) / "encoder"
            source.write_text(pre + worker + post)
            inc = str(ROOT / "dm/gfx/vk_android")
            subprocess.run(["cc", "-O2", "-g", "-std=c11", "-Wall", "-Wextra",
                            "-Wno-unused-function", "-Wno-unused-variable", "-Werror",
                            "-I", inc, "-pthread", "-fsanitize=address,undefined",
                            str(source), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], timeout=20, check=True)


if __name__ == "__main__":
    unittest.main()
