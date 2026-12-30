// SPDX-FileCopyrightText: Copyright 2026 Banana Native
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Mesh draws through compute (vka_drawmesh.c): which entry of a look-ahead's batch a draw being replayed takes. The batch holds the mesh draw records the look-ahead
// met, in walk order, one entry per meeting; the replay then meets them in the same order. One look-ahead can meet the same record more than once: the game calls one
// command list twice in a render pass with another program bound in between (Ocarina of Time draws a model's list for its depth prepass, then again for its colour
// pass). Each meeting has its own shaders and its own mesh output, so a draw takes the next entry of its record from the replay's cursor, which then moves past it; the
// first entry of the record (the old lookup) gave the colour draw the prepass's mesh output and vertex shader (docs/reference/rendering.md "Mesh draws through compute
// matched to the wrong meeting of a record"). Plain C, no Vulkan: unit-tested on the Mac (runtime/tests t_android_memu).
#ifndef VKA_MEMU_ORDER_H
#define VKA_MEMU_ORDER_H
#include <stddef.h>
#include <stdint.h>

enum { VKA_MEMU_ORDER_MAX = 128 };
typedef struct { const void *p[VKA_MEMU_ORDER_MAX]; int n, next; } vka_memu_order;   // the records in walk order; next: the replay's cursor

static inline void vka_memu_order_reset(vka_memu_order *o) { o->n = o->next = 0; }
// A meeting of record p appended: its entry, -1 when the batch is full
static inline int vka_memu_order_add(vka_memu_order *o, const void *p) { if (o->n >= VKA_MEMU_ORDER_MAX) return -1; o->p[o->n] = p; return o->n++; }
// The next entry of record p from the cursor, -1 none (it is not taken)
static inline int vka_memu_order_find(const vka_memu_order *o, const void *p) { for (int i = o->next; i < o->n; i++) if (o->p[i] == p) return i; return -1; }
// The same, taken: the cursor moves past it (entries before it that the replay did not meet are passed over). -1 none, the cursor unchanged
static inline int vka_memu_order_take(vka_memu_order *o, const void *p) { int i = vka_memu_order_find(o, p); if (i >= 0) o->next = i + 1; return i; }
// The look-ahead crosses game barriers: bar[i], the barriers entry i's draw came after (not decreasing in walk order). At a barrier the replay did not take inside the
// pass, having taken bars before it, the entries past it go (their draws look ahead again). The entries dropped
static inline int vka_memu_order_cut(vka_memu_order *o, const uint16_t *bar, int bars) {
    int n = o->n; while (n > 0 && bar[n - 1] > bars) n--;
    int d = o->n - n; o->n = n; if (o->next > n) o->next = n;
    return d;
}
// A barrier the replay met: whether the entries past it stay. kept: taken inside the open pass. With no pass open there was nothing to take it in, and the entries are as
// good as before it: a draw that wrote memory since the look-ahead dropped them itself. They stay then unless the look-ahead stopped short of a mesh draw that a new one
// from here would reach (that draw would end the next pass), or none is left past the barrier
static inline int vka_memu_order_keeps(const vka_memu_order *o, const uint16_t *bar, int bars, int kept, int open, int cut_short) {
    return kept || (!open && !cut_short && o->n > o->next && bar[o->n - 1] > bars);
}
// The look-ahead crosses render conditions (DM_VK_MESH_EMU_COND, vka_exec.c memu_walk). The replay decides a condition on the CPU when it meets it (vka_exec.c
// OP_RENDER_COND): SetRenderEnable(true / false) (modes 2 / 3; a mode past 3 draws, as there) is known ahead; SetRenderEnableConditional (0 / 1) reads report
// counters that a report between the look-ahead and the condition may still change, so it is not known ahead: those draws are prepared as if drawn (only when their
// task and mesh shaders write no memory) and a draw the condition skips takes its entry all the same (vka_memu_cur), so a later meeting of its record gets its own
enum { VKA_MEMU_COND_DRAW, VKA_MEMU_COND_MAYBE, VKA_MEMU_COND_SKIP };
static inline int vka_memu_cond_of(int32_t mode) { return mode >= 2 ? (mode == 3 ? VKA_MEMU_COND_SKIP : VKA_MEMU_COND_DRAW) : VKA_MEMU_COND_MAYBE; }
#endif
