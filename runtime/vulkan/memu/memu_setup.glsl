// SPDX-FileCopyrightText: Copyright 2026 Banana Native
// SPDX-License-Identifier: GPL-3.0-or-later
void main() {
    uint j = gl_GlobalInvocationID.x;
    if (j >= pc.n) return;
    uint R = (pc.first + j) * VKA_MEMU_REC_WORDS;
    uint count = r[R + VKA_MEMU_R_COUNT];
    if ((r[R + VKA_MEMU_R_FLAGS] & VKA_MEMU_F_XYZ) != 0u) count = r[R] * r[R + 1u] * r[R + 2u];
    if (r[R + VKA_MEMU_R_NTASK] > r[R + VKA_MEMU_R_TOTAL]) count = 0u;   // past its multi-draw's count
    if ((r[R + VKA_MEMU_R_FLAGS] & VKA_MEMU_F_TASK) != 0u) {
        uint nt = min(count, max(min(r[R + VKA_MEMU_R_MAXG], 65535u), 1u)), wt = r[R + VKA_MEMU_R_WT];
        if (nt > pc.most / (wt + 1u)) { wild(R, count); nt = 0u; }
        uint o = nt != 0u ? alloc(nt * (wt + 1u), 1u) : 0u;
        if (o == 0xffffffffu) { nt = 0u; o = 0u; }
        r[R + VKA_MEMU_R_NTASK] = nt; r[R + VKA_MEMU_R_PAYLOAD] = o; r[R + VKA_MEMU_R_COUNTS] = o + nt * wt;
        r[R + VKA_MEMU_R_TASK_X] = (r[R + VKA_MEMU_R_FLAGS] & VKA_MEMU_F_PAIR_TASK) != 0u ? (nt + 1u) >> 1 : nt; r[R + VKA_MEMU_R_TASK_X + 1] = 1u; r[R + VKA_MEMU_R_TASK_X + 2] = 1u;
        many(r[R + VKA_MEMU_R_FLAGS] >> VKA_MEMU_TASK_GROUP_AT, r[R + VKA_MEMU_R_TASK_X], 1u);
        r[R + VKA_MEMU_R_TOTAL] = 0u; r[R + VKA_MEMU_R_MESH_X] = 0u; r[R + VKA_MEMU_R_MESH_X + 1] = 1u; r[R + VKA_MEMU_R_MESH_X + 2] = 1u;
        r[R + VKA_MEMU_R_MESH_XA] = 0u; r[R + VKA_MEMU_R_MESH_XA + 1] = 1u; r[R + VKA_MEMU_R_MESH_XA + 2] = 1u;
        r[R + VKA_MEMU_R_DRAW] = 0u; r[R + VKA_MEMU_R_DRAW + 1] = 1u; r[R + VKA_MEMU_R_DRAW + 2] = 0u; r[R + VKA_MEMU_R_DRAW + 3] = 0u; r[R + VKA_MEMU_R_DRAW + 4] = 0u;
    } else {
        r[R + VKA_MEMU_R_NTASK] = 0u;
        place(R, count);
    }
}
