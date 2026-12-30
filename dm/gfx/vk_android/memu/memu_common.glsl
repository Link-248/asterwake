// SPDX-FileCopyrightText: Copyright 2026 Hokkaido contributors (the distribution pass: pavelgajdo/Hokkaido #569 EmitMeshEmulationDistribution)
// SPDX-FileCopyrightText: Copyright 2026 Banana Native (this port)
// SPDX-License-Identifier: GPL-3.0-or-later
// The mesh emulation's helper passes (memu_setup.comp, memu_dist.comp): the batch's records, the arena's control words and the arena (vka_memu_abi.h). See vka_memu.c.
#include "../vka_memu_abi.h"
layout(std430, binding = 0) buffer Rec { uint r[]; };
layout(std430, binding = 1) buffer Ctl { uint ctl[]; };
layout(std430, binding = 2) buffer Arena { uint a[]; };
layout(push_constant) uniform P { uint first, n, cap, pad; } pc;   // the batch's first record, its records, the arena's words

// words arena words aligned to align, or ~0 when the arena has no room (the counter keeps growing past it: the host reads how much the submission wanted)
uint alloc(uint words, uint align) {
    if (align <= 1u) {
        uint b = atomicAdd(ctl[VKA_MEMU_CTL_COUNTER], words);
        atomicMax(ctl[VKA_MEMU_CTL_ASKED], b + words);
        return b <= pc.cap && words <= pc.cap - b ? b : 0xffffffffu;
    }
    uint want = words + align - 1u;
    uint b = atomicAdd(ctl[VKA_MEMU_CTL_COUNTER], want);
    atomicMax(ctl[VKA_MEMU_CTL_ASKED], b + want);
    uint o = (b + align - 1u) / align * align;
    return b <= pc.cap && want <= pc.cap - b ? o : 0xffffffffu;
}
// Optional arena allocation (O(1) task LUT): never overflows pc.cap or inflates CTL_ASKED past it
uint alloc_opt(uint words) {
    uint cur = atomicAdd(ctl[VKA_MEMU_CTL_COUNTER], 0u);
    while (cur <= pc.cap && words <= pc.cap - cur) {
        uint prev = atomicCompSwap(ctl[VKA_MEMU_CTL_COUNTER], cur, cur + words);
        if (prev == cur) {
            atomicMax(ctl[VKA_MEMU_CTL_ASKED], cur + words);
            return cur;
        }
        cur = prev;
    }
    return 0xffffffffu;
}
// The dispatch a draw shares with others (DM_VK_MEMU_MANY; group: 0 none) covers its x and y
void many(uint group, uint x, uint y) {
    if (x == 0u || (group & 255u) == 0u) return;
    uint G = VKA_MEMU_GROUPS + ((group & 255u) - 1u) * 4u;
    atomicMax(r[G], x);
    if (y > 1u) atomicMax(r[G + 1u], y);
}
// The mesh output of record R for want mesh workgroups: its regions, its mesh dispatch and its draw. Nothing drawn when the arena has no room
void place(uint R, uint want) {
    uint flags = r[R + VKA_MEMU_R_FLAGS], vs = r[R + VKA_MEMU_R_VSTRIDE], ps = r[R + VKA_MEMU_R_PSTRIDE], vw = r[R + VKA_MEMU_R_VW], dv = r[R + VKA_MEMU_R_DRAWV];
    r[R + VKA_MEMU_R_WANT] = want;
    uint per = (flags & VKA_MEMU_F_INTERLEAVED) != 0u ? vs : vs + ps;
    // Only divide when the draw is too big. Keep its full size for the next submission.
    uint total = want, vb = 0u, pb = 0u, hi, lo;
    umulExtended(want, max(per, 1u), hi, lo);
    if (hi != 0u || lo > pc.cap) {
        total = pc.cap / max(per, 1u);
        bool ids = (flags & VKA_MEMU_F_IDS) != 0u;
        uint extra = ids ? vs + dv - 2u : ((flags & VKA_MEMU_F_INTERLEAVED) != 0u ? vs : vw) - 1u;
        uint words = hi != 0u || lo > 0xffffffffu - extra ? 0xffffffffu : lo + extra;
        atomicMax(ctl[VKA_MEMU_CTL_SINGLE], words);
    }
    if ((flags & VKA_MEMU_F_INTERLEAVED) != 0u) {
        vb = total != 0u ? alloc(total * vs, vs) : 0u;
        pb = vb + r[R + VKA_MEMU_R_MAXV] * vw;
        if (vb == 0xffffffffu) { total = 0u; vb = pb = 0u; }
    } else {
        bool ids = (flags & VKA_MEMU_F_IDS) != 0u;
        vb = total != 0u ? alloc(total * vs, ids ? vs : vw) : 0u;
        pb = total != 0u ? alloc(total * ps, ids ? dv : 1u) : 0u;
        if (vb == 0xffffffffu || pb == 0xffffffffu) { total = 0u; vb = pb = 0u; }
    }
    uint mx = max(min(r[R + VKA_MEMU_R_MAXG], 65535u), 1u);
    uint groups = (flags & VKA_MEMU_F_PAIR_MESH) != 0u ? (total + 1u) >> 1 : total;
    uint x = min(groups, mx);
    r[R + VKA_MEMU_R_TOTAL] = total; r[R + VKA_MEMU_R_VBASE] = vb; r[R + VKA_MEMU_R_PBASE] = pb;
    uint y = x != 0u ? (groups + x - 1u) / x : 1u;
    r[R + VKA_MEMU_R_MESH_X] = x; r[R + VKA_MEMU_R_MESH_X + 1] = y; r[R + VKA_MEMU_R_MESH_X + 2] = 1u;
    r[R + VKA_MEMU_R_MESH_XA] = x; r[R + VKA_MEMU_R_MESH_XA + 1] = y; r[R + VKA_MEMU_R_MESH_XA + 2] = 1u;   // (the same, where the mesh dispatch reads it: vka_memu_abi.h)
    many(flags >> VKA_MEMU_MESH_GROUP_AT, x, y);
    if ((flags & VKA_MEMU_F_INDEXED) != 0u) {
        r[R + VKA_MEMU_R_DRAW] = total * dv; r[R + VKA_MEMU_R_DRAW + 1] = 1u; r[R + VKA_MEMU_R_DRAW + 2] = pb; r[R + VKA_MEMU_R_DRAW + 3] = 0u; r[R + VKA_MEMU_R_DRAW + 4] = 0u;
    } else {
        r[R + VKA_MEMU_R_DRAW] = total * dv; r[R + VKA_MEMU_R_DRAW + 1] = 1u; r[R + VKA_MEMU_R_DRAW + 2] = vs != 0u ? vb / vs * dv : 0u; r[R + VKA_MEMU_R_DRAW + 3] = 0u;
    }
}
