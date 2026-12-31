// Speculative pipeline compiles that did not finish (vka_pso.c spec_begin / spec_end / unf_load), free of Vulkan so the Mac's unit test (runtime/tests/t_android_pwbusy.c)
// checks it. A speculative compile (a prewarm key of an earlier run, the optimizer's twin of a linked pipeline) is one no draw asked for yet. While one runs, its shader
// key is in <cache file>.busy beside the driver's pipeline cache; it leaves the file when the build returns. A key still there at the next start was being compiled when
// the process ended: it moves to <cache file>.unfinished, and prewarm and the optimizer leave it out on this driver from then on. A build of it that does finish (a draw
// needs it: the frame path and the asynchronous threads are never held) takes it off the list again.
// Why: one compile can end the process. Pokopia's compute shader af8f64d9f5542ef2 (1.6 MB of SPIR-V) runs Qualcomm's compiler (System Driver v800.72, Adreno 830) for
// 60-77 s, and its working memory, 64 KiB blocks each with a guard map, takes the maps outside the guest block from 7,700 to 65,800: past vm.max_map_count the driver's
// next allocation fails (Scudo internal map failure, std::bad_alloc, SIGABRT), 4 of 4 starts on the first-boot language screen, which needs no such pipeline. The .heavy
// list (build_end) never learned it, because the build never ended, and the maps gate (vkpg_spec_ok) checks only before a compile starts, so every start tried it again.
// A workaround: the cause is in the driver's compiler, which the host cannot change; docs/reference/memory.md has the entry.
#ifndef VKA_PWBUSY_H
#define VKA_PWBUSY_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VKPB_MAX = 256 };   // keys a set holds (busy: compiles at once, at most a handful; unfinished: a driver's runaway shaders, a few)
typedef struct { uint64_t k[VKPB_MAX]; int n; } vkpb_set;

static inline int vkpb_has(const vkpb_set *s, uint64_t k) { for (int i = 0; i < s->n; i++) if (s->k[i] == k) return 1; return 0; }
// 1 = added; 0 for key 0, a key already there, or a full set
static inline int vkpb_add(vkpb_set *s, uint64_t k) {
    if (!k || vkpb_has(s, k) || s->n >= VKPB_MAX) return 0;
    s->k[s->n++] = k; return 1;
}
// 1 = removed (the others keep their order)
static inline int vkpb_del(vkpb_set *s, uint64_t k) {
    for (int i = 0; i < s->n; i++) if (s->k[i] == k) { memmove(&s->k[i], &s->k[i + 1], (size_t)(s->n - i - 1) * sizeof s->k[0]); s->n--; return 1; }
    return 0;
}
// A file's text, a hex key a line (as written by vkpb_format): the keys added. Lines that are not a key (empty, damaged, a truncated last one) are skipped
static inline int vkpb_parse(vkpb_set *s, const char *t, size_t len) {
    int added = 0; size_t i = 0;
    while (i < len) {
        size_t e = i; while (e < len && t[e] != '\n') e++;
        if (e - i == 16) {
            uint64_t k = 0; int ok = 1;
            for (size_t j = i; j < e && ok; j++) { char c = t[j]; int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; if (d < 0) ok = 0; else k = k << 4 | (uint64_t)d; }
            if (ok) added += vkpb_add(s, k);
        }
        i = e + 1;
    }
    return added;
}
// A file that holds only zero bytes: the device lost power before the text reached the storage (the size is saved first). It names no key and never will, so it is dropped;
// kept, it held back every build at each start and Ocarina's 51,509 shader parts were let go as unused (the Thor, 2026-12-24)
static inline int vkpb_zeroed(const char *t, size_t len) { for (size_t i = 0; i < len; i++) if (t[i]) return 0; return len > 0; }
// The set as a file's text into b (cap bytes, NUL-terminated): its length, or 0 when it does not fit (cap of 17 bytes a key and 1 suffices)
static inline size_t vkpb_format(const vkpb_set *s, char *b, size_t cap) {
    size_t o = 0;
    if (!cap) return 0;
    for (int i = 0; i < s->n; i++) { int w = snprintf(b + o, cap - o, "%016llx\n", (unsigned long long)s->k[i]); if (w < 0 || (size_t)w >= cap - o) { b[0] = 0; return 0; } o += (size_t)w; }
    b[o] = 0; return o;
}
// At a start: every key of the busy file joins the unfinished ones. The keys that are new there
static inline int vkpb_carry(vkpb_set *unf, const vkpb_set *busy) { int n = 0; for (int i = 0; i < busy->n; i++) n += vkpb_add(unf, busy->k[i]); return n; }

// Shaders the driver crashed on (<cache file>.crashed). The busy file says only that the process ended during a compile, which Android does too when memory is short. Here the
// fatal signal's handler writes what the crashing thread itself was compiling: a line of two ids, the stages before the pixel shader (or the compute shader) and the pixel shader,
// 0 = not part of that compile. An id is made of the shader's key and bytes and of the driver, so another driver or another translation of the shader matches no line and is
// tried. After VKPC_LIMIT such crashes the shader is not given to the driver again and its draws are left out: PRAGMATA's 4a9d4507eea6c837 ended Turnip's compiler twice on
// the same instruction while the game was prepared, was left out there, and the first draw with it would have ended the game (2026-12-23)
enum { VKPC_LIMIT = 2, VKPC_LINE = 34, VKPC_MAX = 512 };
typedef struct { uint64_t id[VKPC_MAX][2]; int n; } vkpc_log;
static inline uint64_t vkpc_mix(uint64_t h, uint64_t v) { h = (h ^ v) * 0x9e3779b97f4a7c15ull; return h ^ h >> 32; }
// One line into b (VKPC_LINE bytes, no NUL). No library call: a signal handler writes it
static inline void vkpc_line(char *b, uint64_t pre, uint64_t fs) {
    for (int i = 0; i < 16; i++) { b[i] = "0123456789abcdef"[pre >> (60 - 4 * i) & 15]; b[17 + i] = "0123456789abcdef"[fs >> (60 - 4 * i) & 15]; }
    b[16] = ' '; b[33] = '\n';
}
// A file's text; damaged lines (a write cut short) are skipped
static inline void vkpc_parse(vkpc_log *l, const char *t, size_t len) {
    for (size_t i = 0; i < len && l->n < VKPC_MAX;) {
        size_t e = i; while (e < len && t[e] != '\n') e++;
        vkpb_set a = {.n = 0}, b = {.n = 0};
        if (e - i == VKPC_LINE - 1 && t[i + 16] == ' ') {
            int ka = vkpb_parse(&a, t + i, 16), kb = vkpb_parse(&b, t + i + 17, 16);
            if (ka || kb) { l->id[l->n][0] = ka ? a.k[0] : 0; l->id[l->n][1] = kb ? b.k[0] : 0; l->n++; }
        }
        i = e + 1;
    }
}
// The crashes that speak against one shader (q: 0 the stages before the pixel shader, 1 the pixel shader): those of a compile of it alone, and one for each different partner it
// was compiled with as a whole pipeline (twice with one partner says only that the two together crash)
static inline int vkpc_against(const vkpc_log *l, uint64_t id, int q) {
    int n = 0;
    for (int i = 0; id && i < l->n; i++) {
        if (l->id[i][q] != id) continue;
        int again = 0; for (int j = 0; l->id[i][!q] && j < i; j++) again |= l->id[j][q] == id && l->id[j][!q] == l->id[i][!q];
        n += !again;
    }
    return n;
}
// Whether a compile of these two (0 = none) is left out
static inline int vkpc_unsafe(const vkpc_log *l, uint64_t pre, uint64_t fs) {
    int both = 0; for (int i = 0; pre && fs && i < l->n; i++) both += l->id[i][0] == pre && l->id[i][1] == fs;
    return both >= VKPC_LIMIT || vkpc_against(l, pre, 0) >= VKPC_LIMIT || vkpc_against(l, fs, 1) >= VKPC_LIMIT;
}
// Which running compile a fatal fault speaks against (a slot, -1: none): the faulting thread's own. With the process's memory maps used up, whichever thread asks for the next
// one dies, so there it is the compile that has run longest, once it is a long one: a driver's compiler can take tens of thousands of maps for one shader and end in std::bad_alloc
enum { VKPC_MAPS_PCT = 95, VKPC_LONG_S = 10 };
static inline int vkpc_blame(int own, int oldest, uint64_t oldest_ns, long maps, long max) {
    int full = max > 0 && maps * 100 >= max * VKPC_MAPS_PCT;
    return full && oldest >= 0 && oldest_ns >= VKPC_LONG_S * 1000000000ull ? oldest : own;
}
#endif
