// The programs by serial (vka_shader.c "Programs"): open addressing, a released serial leaves a tombstone. Free of Vulkan and of locks, so runtime/tests/t_android_progtab.c
// checks it; the includer defines vka_progsh, the caller holds g_mu
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static size_t pr_hslot(uint64_t k, size_t cap) { return (size_t)((k * 0x9E3779B97F4A7C15ull) >> 17) & (cap - 1); }
typedef struct { uint64_t serial; vka_progsh ps; } prent;
static prent *g_pr; static size_t g_prcap, g_prn;
static prent *pr_find(uint64_t s) {
    if (!g_prcap) return NULL;
    for (size_t i = pr_hslot(s, g_prcap);; i = (i + 1) & (g_prcap - 1)) { if (!g_pr[i].serial) return NULL; if (g_pr[i].serial == s) return &g_pr[i]; }
}
static void pr_put(uint64_t s, const vka_progsh *ps) {
    prent *e = pr_find(s); if (e) { e->ps = *ps; return; }
    if (2 * (g_prn + 1) > g_prcap) {
        // twice the size only when the live programs need it: a game makes a serial at every SetShaders, and the released ones left the table doubling for as long as it ran
        size_t live = 0; for (size_t i = 0; i < g_prcap; i++) live += g_pr[i].serial && g_pr[i].serial != ~0ull;
        size_t nc = !g_prcap ? 1024 : (live + 1) * 4 > g_prcap ? 2 * g_prcap : g_prcap; prent *n = calloc(nc, sizeof *n);
        for (size_t i = 0; i < g_prcap; i++) if (g_pr[i].serial && g_pr[i].serial != ~0ull) { size_t j = pr_hslot(g_pr[i].serial, nc); while (n[j].serial) j = (j + 1) & (nc - 1); n[j] = g_pr[i]; }
        free(g_pr); g_pr = n; g_prcap = nc; g_prn = live;
    }
    size_t j = pr_hslot(s, g_prcap); while (g_pr[j].serial && g_pr[j].serial != ~0ull) j = (j + 1) & (g_prcap - 1);
    if (!g_pr[j].serial) g_prn++;
    g_pr[j] = (prent){s, *ps};
}
static void pr_drop(uint64_t s) { prent *e = pr_find(s); if (e) { e->serial = ~0ull; memset(&e->ps, 0, sizeof e->ps); } }   // a tombstone
