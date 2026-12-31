// 32-bit games: what the common host code (loader.c, hle_svc.c, hle_thread.c, hle_sf.c) asks of the arm32_*.c files. Every definition here is weak, so a program without those
// files (the unit tests) has 64-bit games only; the arm32_*.c files do not include this and their definitions win.
#pragma once
#include "arm32.h"
#define ARM32_WEAK __attribute__((weak))
ARM32_WEAK int g_is_arm32;
ARM32_WEAK uint8_t *g_guest32_base;
ARM32_WEAK uint32_t g_arm32_main_stack;
// loader.c: a module whose table says ARCH 32. Without the loader the first of them stops the program, so the others are never reached
ARM32_WEAK void arm32_check_layout(const module_t *m, const char *path) { die("%s: %s is a 32-bit module, this program has no loader for it", path, m->name); }
ARM32_WEAK void arm32_map_image(module_t *m, const char *dir) { (void)m; (void)dir; }
ARM32_WEAK void arm32_parse_dynamic(module_t *m) { (void)m; }
ARM32_WEAK void arm32_relocate(module_t *m) { (void)m; }
ARM32_WEAK void *arm32_lookup(const char *name) { (void)name; return NULL; }   // hle_ro.c
ARM32_WEAK unsigned arm32_rebind(module_t *k, module_t *nm, int load) { (void)k; (void)nm; (void)load; return 0; }
ARM32_WEAK void arm32_module_init(module_t *m) { (void)m; }
// hle_thread.c
ARM32_WEAK void arm32_thread_run(uint64_t entry, uint64_t arg, uint64_t stack_top) { (void)entry; (void)arg; (void)stack_top; }   // host addresses; does not come back
ARM32_WEAK arm32_ctx_t *arm32_thread_ctx(void) { return NULL; }
ARM32_WEAK int arm32_in_code(uint64_t pc) { (void)pc; return 0; }   // a host address inside translated game code
ARM32_WEAK uint32_t arm32_out(uint64_t v) { return (uint32_t)v; }
ARM32_WEAK uint64_t arm32_from_host(void *fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { (void)fn; (void)a; (void)b; (void)c; (void)d; return 0; }
ARM32_WEAK void arm32_thread_init(uint32_t stack_top) { (void)stack_top; }
ARM32_WEAK uint32_t arm32_call(uint32_t fn, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) { (void)fn; (void)r0; (void)r1; (void)r2; (void)r3; return 0; }
ARM32_WEAK uint32_t arm32_alloc_aux(size_t size, size_t align) { (void)size; (void)align; return 0; }
ARM32_WEAK uint32_t arm32_dup_str(const char *s) { (void)s; return 0; }
ARM32_WEAK const char *arm32_text(const char *s) { return s; }
ARM32_WEAK uint32_t arm32_mirror(const void *host, size_t size) { (void)host; (void)size; return 0; }
ARM32_WEAK uint32_t arm32_host_entry(const char *name, void (*fn)(void *)) { (void)name; (void)fn; return 0; }
ARM32_WEAK uint32_t arm32_call6(uint32_t fn, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3, uint32_t s0, uint32_t s1) { (void)fn; (void)r0; (void)r1; (void)r2; (void)r3; (void)s0; (void)s1; return 0; }
// The host calls a function of the game's or its SDK's (guest_sym) with up to four integers or pointers. Memory it reads or writes must be the game's own, text through guest_text()
static inline uint64_t guest_call(void *fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    return g_is_arm32 ? arm32_from_host(fn, a, b, c, d) : ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))fn)(a, b, c, d);
}
#define GUEST_P(p) ((uint64_t)(uintptr_t)(p))
static inline const char *guest_text(const char *s) { return g_is_arm32 ? arm32_text(s) : s; }
