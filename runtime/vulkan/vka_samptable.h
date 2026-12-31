// SPDX-License-Identifier: GPL-3.0-or-later
//
// How many samplers the pool's table takes (vka_texpool.c). The table is part of every pipeline layout, so another length makes a driver compile a game's programs again:
// 4,096 for every game, and 8,192 or 16,384 for one that registered an ID past them, from its next start on ($DM_TEMP/vk_sampler_ids.txt holds the number).
// Plain C, no Vulkan: runtime/tests/t_android_samptable.c
#ifndef VKA_SAMPTABLE_H
#define VKA_SAMPTABLE_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
enum { VKA_SAMP_FEWEST = 4096, VKA_SAMP_MOST = 16384 };
static inline int vka_samp_path(char *out, size_t n) {
    const char *t = getenv("DM_TEMP"); if (!t || !*t) return 0;
    int k = snprintf(out, n, "%s/vk_sampler_ids.txt", t); return k > 0 && (size_t)k < n;
}
static inline uint32_t vka_samp_slots(void) {
    char p[1024]; unsigned n = 0; FILE *f = vka_samp_path(p, sizeof p) ? fopen(p, "re") : NULL;
    if (f) { if (fscanf(f, "%u", &n) != 1) n = 0; fclose(f); }
    return n == VKA_SAMP_FEWEST * 2 || n == VKA_SAMP_MOST ? n : VKA_SAMP_FEWEST;
}
// ID id did not fit a table of have samplers: 1 when the next start's table is now long enough for it
static inline int vka_samp_keep(int id, uint32_t have) {
    uint32_t n = have < VKA_SAMP_FEWEST ? VKA_SAMP_FEWEST : have;
    while (n <= (uint32_t)id && n < VKA_SAMP_MOST) n *= 2;
    if (id < 0 || n <= (uint32_t)id) return 0;
    static uint32_t kept;   // (asked for every such ID of a game: the file is looked at once a length)
    if (kept >= n || vka_samp_slots() >= n) { kept = kept > n ? kept : n; return 1; }
    char p[1024], tmp[1040]; if (!vka_samp_path(p, sizeof p)) return 0;
    snprintf(tmp, sizeof tmp, "%s.%d", p, (int)getpid());
    FILE *f = fopen(tmp, "we"); if (!f) return 0;
    int ok = fprintf(f, "%u\n", n) > 0; ok &= !fclose(f);
    if (!ok || rename(tmp, p)) { unlink(tmp); return 0; }
    kept = n; return 1;
}
#endif
