// Part of arm32_xlate.c: every NEON instruction of ARMv8.0 the hand-written rules leave out. The two encodings hold the same
// operation, size and unsigned bits in other places, so one rule serves a whole table of instructions.
// 64-bit registers are copied to v16..v23 and back, since two of them share a host register. Checked by runtime/tests/arm32_diff.py.
#pragma once

typedef struct { int d, n, m, q; uint32_t u, size; } neon_t;
static neon_t neon_fields(uint32_t w) {
    return (neon_t){.d = (int)((w >> 18 & 16) | (w >> 12 & 15)), .n = (int)((w >> 3 & 16) | (w >> 16 & 15)), .m = (int)((w >> 1 & 16) | (w & 15)),
                    .q = (int)(w >> 6 & 1), .u = w >> 24 & 1, .size = w >> 20 & 3};
}
// Host register that holds guest register d (64 or 128 bits); loads a 64-bit one into the scratch register
static int neon_in(emit_t *e, int q, int d, int scratch) {
    if (q) return d >> 1;
    emit_load_d(e, scratch, d);
    return scratch;
}
static void neon_out(emit_t *e, int q, int d, int v) {
    if (!q) emit_store_d(e, d, v);
    else if (d >> 1 != v) emit(e, a64_mov_v(d >> 1, v));
}
// One 64-bit lane exists only in the scalar form
static uint32_t neon_form(int q, int is64) { return q ? 0x40000000u : is64 ? 0x50000000u : 0; }
static void a64_3(emit_t *e, uint32_t op, int vd, int vn, int vm) { emit(e, op | (uint32_t)vm << 16 | (uint32_t)vn << 5 | (uint32_t)vd); }
static void a64_2(emit_t *e, uint32_t op, int vd, int vn) { emit(e, op | (uint32_t)vn << 5 | (uint32_t)vd); }

// vd = the A64 "three same" operation op5 on vn, vm (vd is read by the accumulating ones). 0 = no such instruction
static int neon_three_same(emit_t *e, int q, uint32_t u, uint32_t size, uint32_t op5, int vd, int vn, int vm) {
    if (size == 3 && !(op5 == 1 || op5 == 5 || op5 == 6 || op5 == 7 || (op5 >= 8 && op5 <= 11) || op5 == 16 || op5 == 17)) return 0;
    if (op5 >= 8 && op5 <= 11) { int t = vn; vn = vm; vm = t; }          // shifts by register name the operands the other way round
    a64_3(e, 0x0E200400u | neon_form(q, size == 3) | u << 29 | size << 22 | op5 << 11, vd, vn, vm);
    return 1;
}
static int neon_3same(emit_t *e, uint32_t w) {
    neon_t f = neon_fields(w);
    uint32_t op5 = (w >> 7 & 0x1Eu) | (w >> 4 & 1u);
    if (f.q && ((f.d | f.n | f.m) & 1)) return 0;
    if (op5 == 24) {                                                     // SHA1C/P/M/SU0, SHA256H/H2/SU1
        if (!f.q || (f.u && f.size == 3)) return 0;
        a64_3(e, 0x5E000000u | (f.u * 4 + f.size) << 12, f.d >> 1, f.n >> 1, f.m >> 1);
        return 1;
    }
    if (op5 == 3 || op5 == 25) return 0;                                 // bitwise and fused: have their own rules
    if (!f.q && f.size == 3 && op5 > 17) return 0;
    if ((op5 == 20 || op5 == 21) && f.q) return 0;
    if ((op5 == 22) && (f.size == 0 || f.size == 3)) return 0;
    if (op5 == 23 && (f.u || f.q || f.size == 3)) return 0;
    if (op5 == 19 && f.u && f.size) return 0;
    if (op5 >= 26) {                                                     // floating point
        if (f.size & 1) return 0;
        if ((op5 == 27 && !f.u) || (op5 == 31 && f.u)) return 0;         // unfused accumulate, VMAXNM
        if (f.q && f.u && ((op5 == 26 && !f.size) || op5 == 30)) return 0;  // pairwise: 64 bits only
        if ((op5 == 28 && !f.u && f.size) || (op5 == 29 && !f.u) || (op5 == 27 && f.size)) return 0;
    }
    int vn = neon_in(e, f.q, f.n, 16), vm = neon_in(e, f.q, f.m, 17), vd = f.q ? f.d >> 1 : 18;
    if (op5 == 31) {                                                     // VRECPS / VRSQRTS round the product, A64's don't
        uint32_t qb = f.q ? 0x40000000u : 0;
        a64_3(e, 0x2E20DC00u | qb, 19, vn, vm);                          // FMUL
        a64_3(e, 0x0E20FC00u | qb | f.size << 22, 20, vn, vm);           // FRECPS / FRSQRTS: right for 0 * infinity
        a64_3(e, 0x0E20E400u | qb, 21, 19, 19);                          // FCMEQ: lanes whose product is a number
        a64_2(e, 0x0F00F400u | qb | (f.size ? 0x100u : 0), 22, 0);       // FMOV 3.0 / 2.0
        a64_3(e, 0x0EA0D400u | qb, 19, 22, 19);                          // FSUB
        if (f.size) { a64_2(e, 0x0F03F400u | qb, 22, 0); a64_3(e, 0x2E20DC00u | qb, 19, 19, 22); }   // * 0.5
        a64_3(e, 0x2E601C00u | qb, 21, 19, 20);                          // BSL
        neon_out(e, f.q, f.d, 21);
        return 1;
    }
    if (!f.q && (op5 == 15 || op5 == 18)) emit_load_d(e, 18, f.d);       // VABA, VMLA, VMLS
    if (op5 >= 26) a64_3(e, 0x0E200400u | neon_form(f.q, 0) | f.u << 29 | f.size << 22 | op5 << 11, vd, vn, vm);
    else if (!neon_three_same(e, f.q, f.u, f.size, op5, vd, vn, vm)) return 0;
    if (!f.q) emit_store_d(e, f.d, 18);
    return 1;
}

// Long, wide and narrow operations; vm is a host register whose low half holds the operand
static int neon_long(emit_t *e, uint32_t u, uint32_t size, uint32_t op4, int d, int n, int vm) {
    int wide = op4 == 1 || op4 == 3, narrow = op4 == 4 || op4 == 6, poly = op4 == 14;
    if (op4 == 15 || (((op4 & 9) == 9 && op4 != 15) && (u || !size)) ) return 0;                // VQDM*: signed, 16 and 32 bits
    if (poly && (u || (size & 1))) return 0;
    if ((!narrow && (d & 1)) || ((wide || narrow) && (n & 1))) return 0;
    int vn = neon_in(e, wide || narrow, n, 16);
    a64_3(e, 0x0E200000u | u << 29 | (poly && size == 2 ? 3u : size) << 22 | op4 << 12, narrow ? 18 : d >> 1, vn, vm);
    if (narrow) emit_store_d(e, d, 18);
    return 1;
}
static int neon_scalar(emit_t *e, uint32_t w) {                          // the second operand is one lane, for all lanes
    neon_t f = neon_fields(w);
    int q = (int)f.u;                                                    // bit 24 is Q here, or unsigned for the long ones
    uint32_t op4 = w >> 8 & 15u;
    int reg = f.size == 1 ? f.m & 7 : f.m & 15, lane = f.size == 1 ? f.m >> 3 : f.m >> 4;
    if (f.size == 0) return 0;
    lane += (reg & 1) * (f.size == 1 ? 4 : 2);
    a64_2(e, 0x4E000400u | (f.size == 1 ? (uint32_t)lane << 18 | 2u << 16 : (uint32_t)lane << 19 | 4u << 16), 17, reg >> 1);   // DUP
    static const int8_t LONG[16] = {[2] = 8, [3] = 9, [6] = 10, [7] = 11, [10] = 12, [11] = 13};
    if (LONG[op4]) return neon_long(e, f.u, f.size, (uint32_t)LONG[op4], f.d, f.n, 17);
    uint32_t op5, u = 0, size = f.size;
    if (op4 == 0) op5 = 18; else if (op4 == 4) { op5 = 18; u = 1; } else if (op4 == 8) op5 = 19;
    else if (op4 == 12) op5 = 22; else if (op4 == 13) { op5 = 22; u = 1; }
    else if (op4 == 9 && size == 2) { op5 = 27; u = 1; size = 0; }
    else return 0;                                                       // VMLA.F / VMLS.F: own rules
    if (q && ((f.d | f.n) & 1)) return 0;
    int vn = neon_in(e, q, f.n, 16), vd = q ? f.d >> 1 : 18;
    if (!q && op5 == 18) emit_load_d(e, 18, f.d);
    a64_3(e, 0x0E200400u | neon_form(q, 0) | u << 29 | size << 22 | op5 << 11, vd, vn, 17);
    if (!q) emit_store_d(e, f.d, 18);
    return 1;
}

static int neon_shift(emit_t *e, uint32_t w) {
    neon_t f = neon_fields(w);
    uint32_t op4 = w >> 8 & 15u, l = w >> 7 & 1u, imm = l << 6 | (w >> 16 & 0x3Fu), is64 = l;
    uint32_t base = 0x0F000400u | imm << 16;
    if (imm < 8) return 0;
    if (op4 == 8 || op4 == 9) {                                          // narrowing: bit 6 rounds
        if (l || (f.m & 1)) return 0;
        a64_2(e, base | f.u << 29 | (op4 << 1 | (uint32_t)f.q) << 11, 18, f.m >> 1);
        emit_store_d(e, f.d, 18);
        return 1;
    }
    if (op4 == 10) {                                                     // VSHLL, VMOVL
        if (l || f.q || (f.d & 1)) return 0;
        a64_2(e, base | f.u << 29 | 20u << 11, f.d >> 1, neon_in(e, 0, f.m, 16));
        return 1;
    }
    if (op4 > 7 && op4 != 14 && op4 != 15) return 0;
    if (op4 >= 14 && (l || imm < 32)) return 0;
    if ((op4 == 4 || op4 == 6) && !f.u) return 0;
    if (f.q && ((f.d | f.m) & 1)) return 0;
    uint32_t op5 = op4 == 14 ? 28u : op4 == 15 ? 31u : op4 << 1;         // fixed point conversions
    int vm = neon_in(e, f.q, f.m, 16), vd = f.q ? f.d >> 1 : 18;
    if (!f.q) emit_load_d(e, 18, f.d);                                   // read by the accumulating and inserting ones
    a64_2(e, base | neon_form(f.q, (int)is64) | f.u << 29 | op5 << 11, vd, vm);
    if (!f.q) emit_store_d(e, f.d, 18);
    return 1;
}

static int neon_two_reg(emit_t *e, uint32_t w) {
    neon_t f = neon_fields(w);
    uint32_t group = w >> 16 & 3u, op = w >> 7 & 15u, size = w >> 18 & 3u, code = 0;    // code: U << 29 | opcode << 12
#define OP(u, o) (((u) ? 0x20000000u : 0) | (uint32_t)(o) << 12 | 1u)
    static const uint32_t INT0[16] = {OP(0, 0), OP(1, 0), OP(0, 1), 0, OP(0, 2), OP(1, 2), 0, 0, OP(0, 4), OP(1, 4), OP(0, 5), OP(1, 5), OP(0, 6), OP(1, 6), OP(0, 7), OP(1, 7)};
    static const uint32_t INT1[8] = {OP(0, 8), OP(1, 8), OP(0, 9), OP(1, 9), OP(0, 10), 0, OP(0, 11), OP(1, 11)};
    static const uint32_t FLT1[8] = {OP(0, 12), OP(1, 12), OP(0, 13), OP(1, 13), OP(0, 14), 0, OP(0, 15), OP(1, 15)};
#undef OP
    if (f.q && ((f.d | f.m) & 1)) return 0;
    if (group == 0 && (op == 6 || op == 7) && size == 0) {               // AESE AESD AESMC AESIMC: bit 6 chooses, always 128 bits
        if ((f.d | f.m) & 1) return 0;
        a64_2(e, 0x4E284800u | ((op == 7) * 2u + (uint32_t)f.q) << 12, f.d >> 1, f.m >> 1);
        return 1;
    }
    if (size == 2 && ((group == 1 && op == 5 && f.q) || (group == 2 && op == 7))) {     // SHA1H, SHA1SU1, SHA256SU0
        if ((f.d | f.m) & 1) return 0;
        a64_2(e, 0x5E280800u | (group == 1 ? 0u : 1u + (uint32_t)f.q) << 12, f.d >> 1, f.m >> 1);
        return 1;
    }
    if (group == 0) {
        code = INT0[op];
        if (size == 3 || (op <= 2 && size + op > 2) || ((op == 10 || op == 11) && size)) return 0;
    } else if (group == 1) {
        code = op & 8 ? FLT1[op & 7] : INT1[op];
        if (size == 3 || ((op & 8) && size != 2)) return 0;
    } else if (group == 3 && size == 2) {
        static const uint32_t CVT[4] = {0x0E21C800u, 0x0E21A800u, 0x0EA1A800u, 0x0E21B800u};    // to integer: away, nearest, up, down
        static const uint32_t REST[8] = {0x0EA1C800u, 0x2EA1C800u, 0x0EA1D800u, 0x2EA1D800u, 0x0E21D800u, 0x2E21D800u, 0x0EA1B800u, 0x2EA1B800u};
        code = op < 8 ? CVT[op >> 1] | (op & 1) << 29 : REST[op - 8];
        a64_2(e, code | neon_form(f.q, 0), f.q ? f.d >> 1 : 18, neon_in(e, f.q, f.m, 16));
        if (!f.q) emit_store_d(e, f.d, 18);
        return 1;
    }
    if (group == 2 && op == 12 && size == 1 && !f.q && !(f.m & 1)) { a64_2(e, 0x0E216800u, 18, f.m >> 1); emit_store_d(e, f.d, 18); return 1; }    // to half precision
    if (group == 2 && !f.q && !(f.d & 1) && ((op == 14 && size == 1) || (op == 6 && size < 3))) {      // from half precision; VSHLL by the lane's width
        a64_2(e, op == 14 ? 0x0E217800u : 0x2E213800u | size << 22, f.d >> 1, neon_in(e, 0, f.m, 16));
        return 1;
    }
    if (group == 2 && op == 0 && size == 0) {                            // VSWP
        int vd = neon_in(e, f.q, f.d, 18), vm = neon_in(e, f.q, f.m, 19);
        emit(e, a64_mov_v(16, vd));
        neon_out(e, f.q, f.d, vm);
        neon_out(e, f.q, f.m, 16);
        return 1;
    }
    if (!code) return 0;
    int vm = neon_in(e, f.q, f.m, 16), vd = f.q ? f.d >> 1 : 18;
    if (!f.q && (op == 12 || op == 13) && group == 0) emit_load_d(e, 18, f.d);    // VPADAL
    a64_2(e, 0x0E200800u | neon_form(f.q, 0) | size << 22 | (code & ~1u), vd, vm);
    if (!f.q) emit_store_d(e, f.d, 18);
    return 1;
}

// VTBL / VTBX with 1 to 4 table registers
static int neon_table(emit_t *e, uint32_t w) {
    neon_t f = neon_fields(w);
    int count = (int)(w >> 8 & 3u) + 1, keep = f.q;
    if (f.n + count > 32) return 0;
    for (int i = 0; i < count; i += 2) {
        emit_load_d(e, 16 + i / 2, f.n + i);                             // clears the upper half
        if (i + 1 < count) emit(e, a64_ins_d(16 + i / 2, 1, (f.n + i + 1) >> 1, (f.n + i + 1) & 1));
    }
    emit_load_d(e, 18, f.m);
    a64_3(e, 0x0E000000u | (uint32_t)((count + 1) / 2 - 1) << 13, 19, 16, 18);   // TBL: 0 for an index outside the table
    if (keep) {
        emit_load_d(e, 20, f.d);
        a64_2(e, 0x0F00E400u | (uint32_t)(count * 8 >> 5) << 16 | (uint32_t)(count * 8 & 31) << 5, 21, 0);   // MOVI .8b, #size
        a64_3(e, 0x2E203400u, 21, 21, 18);                               // CMHI: index inside the table
        a64_3(e, 0x2E601C00u, 21, 19, 20);                               // BSL
        emit_store_d(e, f.d, 21);
    } else emit_store_d(e, f.d, 19);
    return 1;
}

// VLD1..4 / VST1..4 of one lane, or one element to all lanes
static int neon_lane_transfer(emit_t *e, uint32_t w) {
    int load = (int)(w >> 21 & 1u), rn = (int)(w >> 16 & 15u), rm = (int)(w & 15u), d = (int)((w >> 18 & 16u) | (w >> 12 & 15u));
    int count = (int)(w >> 8 & 3u) + 1, regs = count, step = 1, lane = 0;
    uint32_t size = w >> 10 & 3u, ia = w >> 4 & 15u, op;
    if (rn == 15) return 0;
    if (size == 3) {
        size = ia >> 2; step = (ia >> 1 & 1u) ? 2 : 1;
        if (!load) return 0;
        if (size == 3) { if (count != 4 || !(ia & 1)) return 0; size = 2; }
        if (count == 1) { regs = step; step = 1; }
        op = 0x0D00C000u | (count > 2 ? 0x2000u : 0) | size << 10;       // LDnR
    } else {
        lane = (int)(ia >> (size + 1));
        if (size == 1 && (ia >> 1 & 1u)) step = 2;
        if (size == 2 && (ia >> 2 & 1u)) step = 2;
        if (count == 1) step = 1;
        uint32_t s = size == 2 ? (uint32_t)lane : size == 1 ? (uint32_t)lane >> 1 : (uint32_t)lane >> 2;
        uint32_t low = size == 2 ? 0 : size == 1 ? ((uint32_t)lane & 1u) << 1 : (uint32_t)lane & 3u;
        op = 0x0D000000u | size << 14 | (count > 2 ? 0x2000u : 0) | s << 12 | low << 10;
    }
    if (d + (regs - 1) * step > 31) return 0;
    if (!(count & 1)) op |= 1u << 21;                                    // R: 2 or 4 registers
    if (load) op |= 1u << 22;
    if ((w >> 10 & 3u) != 3) for (int i = 0; i < count; i++) emit_load_d(e, 16 + i, d + i * step);
    emit(e, a64_add_uxtw(REG_X15, REG_BASE, rn));
    a64_2(e, op, 16, REG_X15);
    if (load) for (int i = 0; i < regs; i++) emit_store_d(e, d + i * step, count == 1 ? 16 : 16 + i);
    if (rm == 13)      emit(e, a64_add_imm(0, 0, rn, rn, (uint32_t)count << size, 0));
    else if (rm != 15) emit(e, a64_add_reg(0, 0, rn, rn, rm, 0, 0));
    return 1;
}

static int translate_neon(emit_t *e, uint32_t w) {
    uint32_t top = w >> 24;
    if (top == 0xF4) return (w >> 23 & 1u) && !(w >> 20 & 1u) ? neon_lane_transfer(e, w) : 0;
    if (top != 0xF2 && top != 0xF3) return 0;
    if (!(w >> 23 & 1u)) return neon_3same(e, w);
    if (w >> 4 & 1u) return neon_shift(e, w);
    if ((w >> 20 & 3u) != 3) {
        if (w >> 6 & 1u) return neon_scalar(e, w);
        neon_t f = neon_fields(w);
        uint32_t op4 = w >> 8 & 15u;
        return neon_long(e, f.u, f.size, op4, f.d, f.n, op4 == 4 || op4 == 6 ? (f.m & 1 ? 0 : f.m >> 1) : neon_in(e, 0, f.m, 17)) && !((op4 == 4 || op4 == 6) && (f.m & 1));
    }
    if (top == 0xF3 && (w >> 10 & 3u) == 2) return neon_table(e, w);
    if (top == 0xF3 && !(w >> 11 & 1u)) return neon_two_reg(e, w);
    return 0;
}

// Scalar conversions the hand-written rules leave out: half precision and fixed point
static int translate_vfp_conversions(emit_t *e, uint32_t w) {
    if ((w & 0x0FB80E50u) == 0x0EB00A40u && (w >> 17 & 3u) == 1) {       // VCVTB / VCVTT
        int dp = (int)(w >> 8 & 1u), top = (int)(w >> 7 & 1u), to_half = (int)(w >> 16 & 1u);
        neon_t f = neon_fields(w);
        int sd = (f.d & 15) << 1 | f.d >> 4, sm = (f.m & 15) << 1 | f.m >> 4;
        if (to_half) {
            if (dp) emit_load_d(e, 16, f.m); else emit_load_s(e, 16, sm);
            a64_2(e, dp ? 0x1E63C000u : 0x1E23C000u, 16, 16);            // FCVT h
            emit(e, v_ins_h(sd >> 2, (sd & 3) * 2 + top, 16, 0));
        } else {
            emit(e, 0x5E020400u | (uint32_t)((sm & 3) * 2 + top) << 18 | (uint32_t)(sm >> 2) << 5 | 16u);    // DUP h
            a64_2(e, dp ? 0x1EE2C000u : 0x1EE24000u, 16, 16);
            if (dp) emit_store_d(e, f.d, 16); else emit_store_s(e, sd, 16);
        }
        return 1;
    }
    if ((w & 0x0FBA0E50u) != 0x0EBA0A40u) return 0;
    int dp = (int)(w >> 8 & 1u), to_fixed = (int)(w >> 18 & 1u), u = (int)(w >> 16 & 1u), is32 = (int)(w >> 7 & 1u);
    neon_t f = neon_fields(w);
    int sd = (f.d & 15) << 1 | f.d >> 4, bits = (is32 ? 32 : 16) - (int)((w & 15u) << 1 | (w >> 5 & 1u));
    if (bits < 0) return 0;
    uint32_t imm = (uint32_t)((dp ? 128 : 64) - bits) << 16, uns = u ? 0x20000000u : 0;
    if (dp) emit_load_d(e, 16, f.d); else emit_load_s(e, 16, sd);
    if (to_fixed) {
        a64_2(e, (bits ? 0x5F00FC00u | imm : dp ? 0x5EE1B800u : 0x5EA1B800u) | uns, 16, 16);      // FCVTZ[SU]
        if (dp) a64_2(e, (u ? 0x7EA14800u : 0x5EA14800u), 16, 16);       // [SU]QXTN to 32 bits
        if (!is32) a64_2(e, (u ? 0x7E614800u : 0x5E614800u), 16, 16);    // and to 16
        emit(e, a64_fmov_ws(REG_X15, 16));
        if (!is32 && !u) emit(e, a64_sbfm(0, REG_X15, REG_X15, 0, 15));
        if (dp) { if (!u) emit(e, a64_sbfm(1, REG_X15, REG_X15, 0, 31)); emit(e, a64_fmov_dx(16, REG_X15)); }
        else emit(e, a64_fmov_sw(16, REG_X15));
    } else {
        emit(e, a64_fmov_ws(REG_X15, 16));
        int top = is32 ? 31 : 15;
        emit(e, u ? a64_ubfm(1, REG_X15, REG_X15, 0, top) : a64_sbfm(1, REG_X15, REG_X15, 0, top));
        emit(e, dp ? a64_fmov_dx(16, REG_X15) : a64_fmov_sw(16, REG_X15));
        a64_2(e, (bits ? 0x5F00E400u | imm : dp ? 0x5E61D800u : 0x5E21D800u) | uns, 16, 16);      // [SU]CVTF
    }
    if (dp) emit_store_d(e, f.d, 16); else emit_store_s(e, sd, 16);
    return 1;
}
