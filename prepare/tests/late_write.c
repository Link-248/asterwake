// cc -Wall -Wextra -fsanitize=address,undefined prepare/tests/late_write.c -o /tmp/lw && /tmp/lw
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_late_write.h"
static _Alignas(256) uint32_t m[2048]; static int hits; static uint32_t g_off, g_was, g_now, g_words; static uint64_t g_key; static int g_host;
static int rd(uint64_t a, void *o, size_t n) { if (a < 4096) return 0; memcpy(o, (void *)(uintptr_t)a, n); return 1; }
static void hit(const lw_rec *r, uint32_t off, uint32_t was, uint32_t now, uint32_t words) { hits++; g_host = r->host; g_key = r->key; g_off = off; g_was = was; g_now = now; g_words = words; }
#define NOTE(i, size, key) lw_note((uint64_t)(uintptr_t)&m[i], size, 4096, key, 0, 0, 0, 0, 0, 0, rd)
#define BEHIND(i, size, key, gate, host) lw_note((uint64_t)(uintptr_t)&m[i], size, 4096, key, 0, 0, 0, 0, gate, host, rd)
int main(void) {
    for (int i = 0; i < 2048; i++) m[i] = i == 3 ? 0 : 0x01010101u * (uint32_t)(i % 255 + 1);   // (no zeros: a copy with a cleared word must fail)
    NOTE(0, 256, 1); lw_commit(1); lw_check(1, rd, hit); assert(!hits);                                   // nothing changed
    NOTE(0, 256, 2); lw_commit(2); m[3] = 7; m[5] = 8; lw_check(1, rd, hit); assert(!hits);                // its fence is not reached
    lw_check(2, rd, hit); assert(hits == 1 && g_key == 2 && g_off == 12 && !g_was && g_now == 7 && g_words == 2);
    NOTE(0, 256, 3); lw_commit(3); lw_check(3, rd, hit); m[3] = 9; lw_check(4, rd, hit); assert(hits == 1);   // changed after the end: allowed
    NOTE(0, 256, 4); m[3] = 10; NOTE(0, 256, 5); NOTE(64, 0, 6); lw_commit(4); lw_check(4, rd, hit); assert(hits == 2 && g_key == 4 && g_was == 9);   // the first bytes count
    lw_gpu((uint64_t)(uintptr_t)&m[70], 4); NOTE(64, 512, 7); lw_commit(5); m[70] = 1; lw_check(5, rd, hit); assert(hits == 2);   // the GPU's own write
    NOTE(64, 512, 8); lw_commit(6); m[70] = 2; m[130] = 3; NOTE(0, 4, 9); lw_commit(7); lw_check(7, rd, hit); assert(hits == 3 && g_words == 1 && g_off == 264);
    lw_note(16, 64, 4096, 10, 0, 0, 0, 0, 0, 0, rd); assert(LW.unread == 1 && !LW.held && !LW.head && LW.tail == &LW.head);
    // Behind a closed gate: what the game writes before it opens is its right, for a list handed over and for one still being recorded; after that it is late
    BEHIND(256, 64, 11, 1, 0); lw_commit(8); BEHIND(320, 64, 12, 1, 0); m[256] = 5; m[320] = 6; lw_gate(1, rd, hit); lw_commit(9); lw_check(9, rd, hit); assert(hits == 3 && LW.filled == 2);
    BEHIND(256, 64, 13, 2, 0); m[256] = 7; lw_gate(2, rd, hit); m[257] = 8; lw_commit(10); lw_check(10, rd, hit); assert(hits == 4 && g_key == 13 && g_words == 1 && g_off == 4);
    BEHIND(256, 64, 14, 4, 0); m[256] = 9; lw_gate(3, rd, hit); lw_commit(11); lw_check(11, rd, hit); assert(hits == 5 && g_key == 14);   // an earlier gate does not count
    // What the host copied behind it is too old if the game wrote it before the opening, and fine after; without a closed gate nothing is kept
    BEHIND(384, 64, 15, 5, 1); BEHIND(448, 64, 16, 5, 1); m[384] = 3; lw_gate(5, rd, hit); m[448] = 4; assert(hits == 6 && g_host && g_key == 15 && LW.early == 1);
    BEHIND(384, 64, 17, 0, 1); BEHIND(384, 64, 18, 5, 0); m[384] = 4; lw_commit(12); lw_check(12, rd, hit); assert(hits == 7 && g_key == 18 && LW.hosts == 2 && !LW.held);   // gate 5 is open: its own copy counts
    lw_gpu((uint64_t)(uintptr_t)&m[512], 4); BEHIND(512, 256, 19, 6, 1); m[520] = 1; lw_gate(6, rd, hit); assert(hits == 8 && g_host && g_key == 19);   // beside an inline update of the same block
    puts("late write: ok");
}
