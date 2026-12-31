// Part of arm32_xlate.c: the packed 8 and 16-bit, saturating and dual multiply instructions of ARMv6 (sound and film code).
// v16..v23, w15..w17 and w25 are scratch; none of these instructions changes NZCV. Checked by runtime/tests/arm32_diff.py.
#pragma once

static inline uint32_t v3(uint32_t op, int size, int vd, int vn, int vm) { return op | (uint32_t)size << 22 | (uint32_t)vm << 16 | (uint32_t)vn << 5 | (uint32_t)vd; }
static inline uint32_t v2(uint32_t op, int vd, int vn) { return op | (uint32_t)vn << 5 | (uint32_t)vd; }
static inline uint32_t v_ins_h(int vd, int i, int vn, int j) { return 0x6E020400u | (uint32_t)i << 18 | (uint32_t)j << 12 | (uint32_t)vn << 5 | (uint32_t)vd; }
static inline uint32_t a64_add_sxtw(int rd, int rn, int rm) { return 0x8B20C000u | (uint32_t)rm << 16 | (uint32_t)rn << 5 | (uint32_t)rd; }

// Q (bit 27, sticky) |= w_diff != 0. Clobbers w_diff.
static void emit_q_if_nonzero(emit_t *e, int diff) {
    emit(e, a64_clz_w(diff, diff));                                      // 32 only for zero
    emit(e, a64_ubfm(0, diff, diff, 5, 5));
    emit(e, 0x52000000u | (uint32_t)diff << 5 | (uint32_t)diff);         // eor w, w, #1
    emit(e, a64_log_reg(0, 1, 0, REG_QGE, REG_QGE, diff, 0, 27));
}
// rd = low half of x_sum; Q is set when the sum does not fit in 32 signed bits. Clobbers w17.
static void emit_result_q(emit_t *e, int rd, int sum) {
    emit(e, a64_sbfm(1, REG_X17, sum, 0, 31));
    emit(e, a64_log_reg(1, 2, 0, REG_X17, REG_X17, sum, 0, 0));
    emit(e, a64_ubfm(1, REG_X17, REG_X17, 32, 63));
    emit_q_if_nonzero(e, REG_X17);
    emit(e, a64_mov_w(rd, sum));
}
static void emit_half(emit_t *e, int rd, int rn, int high) { emit(e, a64_sbfm(0, rd, rn, high ? 16 : 0, high ? 31 : 15)); }

// v_res = v16 +/- v17 per lane; for the plain signed and unsigned kinds also a mask of the lanes whose GE bits get set
static void emit_packed_op(emit_t *e, int kind, int sub, int size, int m, int res, int mask) {
    static const uint32_t DIRECT[8][2] = {[2] = {0x0E200C00u, 0x0E202C00u}, [6] = {0x2E200C00u, 0x2E202C00u},    // SQADD SQSUB UQADD UQSUB
                                          [3] = {0x0E200400u, 0x0E202400u}, [7] = {0x2E200400u, 0x2E202400u}};   // SHADD SHSUB UHADD UHSUB
    if (kind != 1 && kind != 5) { emit(e, v3(DIRECT[kind][sub], size, res, 16, m)); return; }
    emit(e, v3((kind == 5 ? 0x2E200000u : 0x0E200000u) | (sub ? 0x2000u : 0), size, res, 16, m));                // [SU]ADDL / [SU]SUBL: full results
    if (kind == 5 && !sub) {                                                                                    // carry out
        emit(e, v2(size ? 0x0F108400u : 0x0F088400u, mask, res));                                                // SHRN
        emit(e, v2(0x2E20B800u | (uint32_t)size << 22, mask, mask));                                             // NEG
    } else {
        emit(e, v2(0x6E208800u | (uint32_t)(size + 1) << 22, mask, res));                                        // CMGE #0
        emit(e, v2(0x0E212800u | (uint32_t)size << 22, mask, mask));                                             // XTN
    }
    emit(e, v2(0x0E212800u | (uint32_t)size << 22, res, res));                                                   // XTN
}

// {S,Q,SH,U,UQ,UH}{ADD16,ASX,SAX,SUB16,ADD8,SUB8}
static int emit_packed(emit_t *e, int kind, int op, int rd, int rn, int rm) {
    int size = op < 4, exchange = op == 1 || op == 2, flags = kind == 1 || kind == 5;
    if (kind == 0 || kind == 4 || op == 5 || op == 6) return 0;
    emit(e, a64_fmov_sw(16, rn)); emit(e, a64_fmov_sw(17, rm));
    if (exchange) {
        emit(e, v2(0x2E600800u, 17, 17));                                // REV32 .4h: the halves of rm change places
        emit_packed_op(e, kind, 0, size, 17, 18, 19);
        emit_packed_op(e, kind, 1, size, 17, 22, 23);
        int lane = op == 1 ? 0 : 1;                                      // ASX subtracts in the low half, SAX in the high one
        emit(e, v_ins_h(18, lane, 22, lane));
        if (flags) emit(e, v_ins_h(19, lane, 23, lane));
    } else emit_packed_op(e, kind, op == 3 || op == 7, size, 17, 18, 19);
    if (flags) {
        emit_mov_imm32(e, REG_X15, 0x08040201u);
        emit(e, a64_fmov_sw(20, REG_X15));
        emit(e, v3(0x0E201C00u, 0, 19, 19, 20));                         // AND: one bit of GE per byte
        emit(e, v2(0x0E31B800u, 19, 19));                                // ADDV
        emit(e, a64_fmov_ws(REG_X15, 19));
        emit(e, a64_bfm(0, REG_QGE, REG_X15, 16, 3));
    }
    emit(e, a64_fmov_ws(rd, 18));
    return 1;
}
// SEL: each byte from rn where its GE bit is set, else from rm
static void emit_sel(emit_t *e, int rd, int rn, int rm) {
    emit(e, a64_ubfm(0, REG_X15, REG_QGE, 16, 19));
    emit(e, v2(0x0E010C00u, 18, REG_X15));                               // DUP .8b
    emit_mov_imm32(e, REG_X15, 0x08040201u);
    emit(e, a64_fmov_sw(20, REG_X15));
    emit(e, v3(0x0E208C00u, 0, 18, 18, 20));                             // CMTST
    emit(e, a64_fmov_sw(16, rn)); emit(e, a64_fmov_sw(17, rm));
    emit(e, v3(0x2E601C00u, 0, 18, 16, 17));                             // BSL
    emit(e, a64_fmov_ws(rd, 18));
}
// SSAT16 / USAT16
static void emit_sat16(emit_t *e, int is_u, int rd, int sat, int rn) {
    int hi = (1 << sat) - 1, lo = is_u ? 0 : -(1 << sat);
    emit(e, a64_fmov_sw(16, rn));
    emit_mov_imm32(e, REG_X15, (uint32_t)hi); emit(e, v2(0x0E020C00u, 17, REG_X15));   // DUP .4h
    emit(e, v3(0x0E206C00u, 1, 18, 16, 17));                             // SMIN
    emit_mov_imm32(e, REG_X15, (uint32_t)lo); emit(e, v2(0x0E020C00u, 17, REG_X15));
    emit(e, v3(0x0E206400u, 1, 18, 18, 17));                             // SMAX
    emit(e, a64_fmov_ws(REG_X16, 18));
    emit(e, a64_log_reg(0, 2, 0, REG_X17, REG_X16, rn, 0, 0));
    emit_q_if_nonzero(e, REG_X17);
    emit(e, a64_mov_w(rd, REG_X16));
}
// USAD8 / USADA8
static void emit_usad8(emit_t *e, int rd, int rn, int rm, int ra) {
    emit(e, a64_fmov_sw(16, rn)); emit(e, a64_fmov_sw(17, rm));
    emit(e, v3(0x2E207400u, 0, 16, 16, 17));                             // UABD
    emit(e, v2(0x2E303800u, 16, 16));                                    // UADDLV
    emit(e, a64_fmov_ws(REG_X15, 16));
    if (ra == 15) emit(e, a64_mov_w(rd, REG_X15));
    else          emit(e, a64_add_reg(0, 0, rd, REG_X15, ra, 0, 0));
}
// x25 = rn.low * rm.low +/- rn.high * rm.high, the halves of rm swapped with x
static void emit_dual_mul(emit_t *e, int rn, int rm, int x, int sub) {
    emit_half(e, REG_X15, rn, 0); emit_half(e, REG_X16, rm, x);
    emit(e, a64_smaddl(REG_X25, REG_X15, REG_X16, REG_ZR));
    emit_half(e, REG_X15, rn, 1); emit_half(e, REG_X16, rm, !x);
    emit(e, a64_smaddl(REG_X25, REG_X15, REG_X16, REG_X25) | (sub ? 0x8000u : 0));     // SMADDL / SMSUBL
}
// QADD QSUB QDADD QDSUB: rd = sat(rm +/- [sat(2 *)] rn)
static void emit_qadd(emit_t *e, int op, int rd, int rm, int rn) {
    int src = rn;
    emit(e, a64_fmov_sw(16, rm)); emit(e, a64_fmov_sw(17, rn));
    if (op & 2) {
        emit(e, v3(0x5EA00C00u, 0, 17, 17, 17));                         // SQADD s
        emit(e, a64_fmov_ws(REG_X25, 17));
        emit(e, a64_log_reg(0, 2, 0, REG_X15, REG_X25, rn, 0, 1));       // differs from rn << 1: it was too big
        emit_q_if_nonzero(e, REG_X15);
        src = REG_X25;
    }
    emit(e, v3(op & 1 ? 0x5EA02C00u : 0x5EA00C00u, 0, 16, 16, 17));
    emit(e, op & 1 ? a64_sub_reg(0, 0, REG_X15, rm, src, 0, 0) : a64_add_reg(0, 0, REG_X15, rm, src, 0, 0));
    emit(e, a64_fmov_ws(REG_X16, 16));
    emit(e, a64_log_reg(0, 2, 0, REG_X15, REG_X15, REG_X16, 0, 0));
    emit_q_if_nonzero(e, REG_X15);
    emit(e, a64_mov_w(rd, REG_X16));
}

// Media space instructions above; 0 = not one of them
static int translate_dsp_media(emit_t *e, uint32_t w) {
    uint32_t mop1 = (w >> 20) & 0x1Fu, mop2 = (w >> 5) & 7u;
    int rn = (int)((w >> 16) & 0xF), rd = (int)((w >> 12) & 0xF), rs = (int)((w >> 8) & 0xF), rm = (int)(w & 0xF);
    if (mop1 < 8 && rs == 15 && rn != 15 && rd != 15 && rm != 15) return emit_packed(e, (int)mop1, (int)mop2, rd, rn, rm);
    if (mop1 == 8 && mop2 == 5 && rs == 15 && rn != 15 && rd != 15 && rm != 15) { emit_sel(e, rd, rn, rm); return 1; }
    if ((mop1 == 0x0A || mop1 == 0x0E) && mop2 == 1 && rs == 15 && rd != 15 && rm != 15) { emit_sat16(e, mop1 == 0x0E, rd, rn, rm); return 1; }
    int dst = rn, ra = rd;                                               // the multiplies have their registers in other places
    if (dst == 15 || rm == 15 || rs == 15) return 0;
    if (mop1 == 0x18 && mop2 == 0) { emit_usad8(e, dst, rm, rs, ra); return 1; }
    if (mop1 == 0x10 && mop2 < 4) {                                      // SMLAD SMUAD SMLSD SMUSD
        emit_dual_mul(e, rm, rs, mop2 & 1, mop2 >> 1);
        if (ra != 15) emit(e, a64_add_sxtw(REG_X25, REG_X25, ra));
        emit_result_q(e, dst, REG_X25);
        return 1;
    }
    if (mop1 == 0x14 && mop2 < 4 && ra != 15) {                          // SMLALD SMLSLD: ra = low, dst = high word
        emit_dual_mul(e, rm, rs, mop2 & 1, mop2 >> 1);
        emit(e, a64_mov_w(REG_X17, ra));
        emit(e, a64_bfm(1, REG_X17, dst, 32, 31));
        emit(e, a64_add_reg(1, 0, REG_X25, REG_X25, REG_X17, 0, 0));
        emit(e, a64_mov_w(ra, REG_X25));
        emit(e, a64_ubfm(1, dst, REG_X25, 32, 63));
        return 1;
    }
    return 0;
}
