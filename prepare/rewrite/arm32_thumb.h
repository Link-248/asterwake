// Thumb code of a 32-bit module, part of arm32_xlate.c. A Thumb instruction is an ARM instruction in another encoding, so each is turned into its ARM word and
// goes through translate_insn; e->thumb carries what an ARM word has no room for. Which bytes are Thumb code is found by following it from its entries: calls from
// ARM code (BLX), exported functions, function pointers in the data, and addresses the code itself makes (a constant plus PC). An entry too many costs only space:
// what can't be read becomes a stop at that place.

enum { T_WORD, T_NOP, T_B, T_CB, T_BL, T_BLX_REG, T_TABLE, T_MOV_PC, T_ORN, T_BAD };   // T_WORD: `word` is the ARM instruction
typedef struct {
    int kind, width, ends;      // ends: nothing is executed behind it (unless a condition skips it)
    int aligned;                // PC reads as (address + 4) & ~3
    int cond;                   // of a conditional branch; else 14
    uint32_t word, target;      // T_B, T_CB, T_BL: the target, bit 0 set for Thumb
    int rn, rm;                 // T_CB: rn, rm = 1 for CBNZ; T_BLX_REG: rm; T_TABLE: rn, rm; T_MOV_PC: rm, rn = 15 for ADD PC
    int it;                     // T_NOP: the state an IT instruction starts
    thumb_extra x;
} thumb_insn;

static uint32_t bits(uint32_t w, int lo, int n) { return (w >> lo) & ((1u << n) - 1); }
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static int32_t sext(uint32_t v, int n) { return (int32_t)(v << (32 - n)) >> (32 - n); }

static void thumb16(thumb_insn *t, uint32_t h, uint32_t pc, int in_it) {
    static const uint32_t shift_op[4] = {0, 1, 2, 3};
    uint32_t c = 0xE0000000u, s = in_it ? 0 : 1u << 20, rd = bits(h, 0, 3), rn = bits(h, 3, 3), rm = bits(h, 6, 3), imm5 = bits(h, 6, 5), r8 = bits(h, 8, 3), imm8 = h & 0xFF;
    switch (h >> 12) {
    case 0: case 1:
        if (bits(h, 11, 2) != 3) { t->word = c | 0x01A00000u | s | rd << 12 | imm5 << 7 | shift_op[bits(h, 11, 2)] << 5 | rn; break; }
        t->word = c | (bits(h, 10, 1) ? 0x02000000u : 0) | (bits(h, 9, 1) ? 0x00400000u : 0x00800000u) | s | rn << 16 | rd << 12 | rm; break;
    case 2: case 3:
        switch (bits(h, 11, 2)) {
        case 0: t->word = c | 0x03A00000u | s | r8 << 12 | imm8; break;
        case 1: t->word = c | 0x03500000u | r8 << 16 | imm8; break;
        case 2: t->word = c | 0x02800000u | s | r8 << 16 | r8 << 12 | imm8; break;
        case 3: t->word = c | 0x02400000u | s | r8 << 16 | r8 << 12 | imm8; break;
        } break;
    case 4:
        if (bits(h, 11, 1)) { t->word = c | 0x059F0000u | r8 << 12 | imm8 << 2; t->aligned = 1; break; }
        if (bits(h, 10, 1)) {   // the registers above r7
            uint32_t m = bits(h, 3, 4), d = rd | bits(h, 7, 1) << 3;
            switch (bits(h, 8, 2)) {
            case 0: if (d == 15) { t->kind = T_MOV_PC; t->rm = (int)m; t->rn = 15; t->ends = 1; } else t->word = c | 0x00800000u | d << 16 | d << 12 | m; break;
            case 1: t->word = c | 0x01500000u | d << 16 | m; break;
            case 2: if (d == 15) { t->kind = T_MOV_PC; t->rm = (int)m; t->ends = 1; } else t->word = c | 0x01A00000u | d << 12 | m; break;
            case 3: if (bits(h, 7, 1)) { t->kind = T_BLX_REG; t->rm = (int)m; } else { t->word = c | 0x012FFF10u | m; t->ends = 1; t->aligned = m == 15; } break;
            } break;
        }
        switch (bits(h, 6, 4)) {
        case 2: case 3: case 4: t->word = c | 0x01A00010u | s | rd << 12 | rn << 8 | (bits(h, 6, 4) - 2) << 5 | rd; break;   // LSL, LSR, ASR
        case 7: t->word = c | 0x01A00070u | s | rd << 12 | rn << 8 | rd; break;                                               // ROR
        case 8: t->word = c | 0x01100000u | rd << 16 | rn; break;                                                             // TST
        case 9: t->word = c | 0x02600000u | s | rn << 16 | rd << 12; break;                                                   // RSB #0
        case 10: t->word = c | 0x01500000u | rd << 16 | rn; break;                                                            // CMP
        case 11: t->word = c | 0x01700000u | rd << 16 | rn; break;                                                            // CMN
        case 13: t->word = c | 0x00000090u | s | rd << 16 | rd << 8 | rn; break;                                              // MUL
        case 15: t->word = c | 0x01E00000u | s | rd << 12 | rn; break;                                                        // MVN
        default: t->word = c | bits(h, 6, 4) << 21 | s | rd << 16 | rd << 12 | rn; break;                                     // AND EOR ADC SBC ORR BIC: ARM's numbers
        } break;
    case 5: {
        static const uint32_t op[8] = {0x07800000u, 0x018000B0u, 0x07C00000u, 0x019000D0u, 0x07900000u, 0x019000B0u, 0x07D00000u, 0x019000F0u};
        t->word = c | op[bits(h, 9, 3)] | rn << 16 | rd << 12 | rm; break; }
    case 6: case 7: t->word = c | 0x05800000u | bits(h, 12, 1) << 22 | bits(h, 11, 1) << 20 | rn << 16 | rd << 12 | imm5 << (bits(h, 12, 1) ? 0 : 2); break;
    case 8: imm5 <<= 1; t->word = c | 0x01C000B0u | bits(h, 11, 1) << 20 | rn << 16 | rd << 12 | (imm5 & 0xF0) << 4 | (imm5 & 0xF); break;
    case 9: t->word = c | 0x058D0000u | bits(h, 11, 1) << 20 | r8 << 12 | imm8 << 2; break;
    case 10: t->word = c | 0x02800F00u | (bits(h, 11, 1) ? 13u : 15u) << 16 | r8 << 12 | imm8; t->aligned = !bits(h, 11, 1); break;   // imm8 rotated right by 30: times 4
    case 11:
        if (bits(h, 8, 4) == 0) { t->word = c | (bits(h, 7, 1) ? 0x024DDF00u : 0x028DDF00u) | (h & 0x7F); break; }
        if (!bits(h, 10, 1) && bits(h, 8, 1)) { t->kind = T_CB; t->rn = (int)rd; t->rm = (int)bits(h, 11, 1); t->target = (pc + 4 + (bits(h, 9, 1) << 6 | bits(h, 3, 5) << 1)) | 1; break; }
        if (bits(h, 9, 2) == 2) {
            if (!(h & 0x1FF)) t->kind = T_BAD;
            else if (bits(h, 11, 1)) { t->word = c | 0x08BD0000u | bits(h, 8, 1) << 15 | imm8; t->ends = (int)bits(h, 8, 1); }
            else t->word = c | 0x092D0000u | bits(h, 8, 1) << 14 | imm8;
            break;
        }
        if (bits(h, 8, 4) == 2) { static const uint32_t op[4] = {0x06BF0070u, 0x06AF0070u, 0x06FF0070u, 0x06EF0070u}; t->word = c | op[bits(h, 6, 2)] | rd << 12 | rn; break; }
        if (bits(h, 8, 4) == 10 && bits(h, 6, 2) != 2) { static const uint32_t op[4] = {0x06BF0F30u, 0x06BF0FB0u, 0, 0x06FF0FB0u}; t->word = c | op[bits(h, 6, 2)] | rd << 12 | rn; break; }
        if (bits(h, 8, 4) == 15) { t->kind = T_NOP; if (h & 0xF) t->it = (int)(h & 0xFF); break; }
        t->kind = T_BAD; break;
    case 12: t->word = c | 0x08800000u | (bits(h, 11, 1) ? 1u << 20 | (uint32_t)!(h >> r8 & 1) << 21 : 1u << 21) | r8 << 16 | imm8; if (!imm8) t->kind = T_BAD; break;
    case 13:
        if (r8 == 6 && bits(h, 11, 1)) { t->kind = T_BAD; break; }
        if (r8 == 7 && bits(h, 11, 1)) { t->word = c | 0x0F000000u | imm8; break; }
        t->kind = T_B; t->cond = (int)bits(h, 8, 4); t->target = (pc + 4 + (uint32_t)sext(imm8 << 1, 9)) | 1; break;
    case 14: t->kind = T_B; t->ends = 1; t->target = (pc + 4 + (uint32_t)sext((h & 0x7FF) << 1, 12)) | 1; break;
    }
}

// A modified constant: 8 bits repeated or rotated. *carry: bit 31 of a rotated one, -1 when the flag stays
static uint32_t thumb_constant(uint32_t imm12, int *carry) {
    uint32_t b = imm12 & 0xFF; *carry = -1;
    switch (imm12 >> 8) {
    case 0: return b;
    case 1: return b | b << 16;
    case 2: return b << 8 | b << 24;
    case 3: return b * 0x01010101u;
    }
    uint32_t v = b | 0x80, r = imm12 >> 7; v = v >> r | v << (32 - r); *carry = (int)(v >> 31); return v;
}

// Data processing with a register shifted by a constant, or with a constant (a): the ARM operation, -1 for ORN, -2 for none
static int thumb_alu(uint32_t op, uint32_t rn, uint32_t rd, uint32_t s, uint32_t *arm_rn, uint32_t *arm_rd) {
    int test = rd == 15 && s, bare = rn == 15; *arm_rn = rn; *arm_rd = rd;
    int a;
    switch (op) {
    case 0: a = test ? 8 : 0; break;
    case 1: return 14;
    case 2: a = bare ? 13 : 12; break;
    case 3: a = bare ? 15 : -1; break;
    case 4: a = test ? 9 : 1; break;
    case 8: a = test ? 11 : 4; break;
    case 10: return 5;
    case 11: return 6;
    case 13: a = test ? 10 : 2; break;
    case 14: return 3;
    default: return -2;
    }
    if (a == 13 || a == 15) *arm_rn = 0;
    if (a >= 8 && a <= 11) *arm_rd = 0;
    return a;
}

static void thumb_memory(thumb_insn *t, uint32_t a, uint32_t b) {   // one register, any size
    uint32_t c = 0xE0000000u, sign = bits(a, 8, 1), up = bits(a, 7, 1), size = bits(a, 5, 2), load = bits(a, 4, 1), rn = a & 15, rt = b >> 12;
    uint32_t p = 1, u = 1, w = 0, off = b & 0xFFF, reg = 0;
    if (size == 3 || (sign && (!load || size == 2)) || (rn == 15 && !load)) { t->kind = T_BAD; return; }
    if (rn == 15) { u = up; t->aligned = 1; }
    else if (!up) {
        off = b & 0xFF;
        if (bits(b, 11, 1)) { p = bits(b, 10, 1); u = bits(b, 9, 1); w = bits(b, 8, 1); if (!p && !w) { t->kind = T_BAD; return; } }
        else if (!bits(b, 6, 5)) reg = 1;
        else { t->kind = T_BAD; return; }
    }
    if (rt == 15 && load && size != 2) { t->kind = T_NOP; return; }   // PLD, PLI
    if (!p) w = 0;   // ARM: writing the address back is what "after" means
    uint32_t mode = p << 24 | u << 23 | w << 21 | load << 20 | rn << 16 | rt << 12;
    if (!sign && size != 1) t->word = c | 0x04000000u | mode | (uint32_t)(size == 0) << 22 | (reg ? 1u << 25 | bits(b, 4, 2) << 7 | (b & 15) : off);
    else {
        t->word = c | 0x00000090u | mode | (sign ? (size ? 3u : 2u) : 1u) << 5 | (reg ? b & 15 : 1u << 22);
        t->x.on = 1; t->x.imm = reg ? bits(b, 4, 2) : off;
    }
    if (rt == 15 && load) t->ends = 1;
}

static void thumb_store_exclusive(thumb_insn *t, uint32_t a, uint32_t b) {   // exclusive, acquire and release; table branches; two registers
    uint32_t c = 0xE0000000u, load = bits(a, 4, 1), rn = a & 15, rt = b >> 12, rt2 = bits(b, 8, 4), off = (b & 0xFF) * 4;
    if (bits(a, 8, 1) || bits(a, 5, 1)) {   // LDRD, STRD
        uint32_t p = bits(a, 8, 1), u = bits(a, 7, 1), w = p ? bits(a, 5, 1) : 0;
        if (rt == 15 || rt2 == 15 || (rn == 15 && (!load || w || !p))) { t->kind = T_BAD; return; }
        t->word = c | 0x004000D0u | (load ? 0 : 0x20u) | p << 24 | u << 23 | w << 21 | rn << 16 | rt << 12;
        t->x = (thumb_extra){.on = 1, .imm = off, .rt2 = (int)rt2}; t->aligned = rn == 15; return;
    }
    uint32_t op = bits(b, 4, 4), kind = 0xF, size, status = b & 15;
    if (!bits(a, 7, 1)) {   // LDREX, STREX: with an offset
        t->word = c | (load ? 0x01900F9Fu | rn << 16 | rt << 12 : 0x01800F90u | rn << 16 | rt2 << 12 | rt);
        t->x = (thumb_extra){.on = 1, .imm = off}; return;
    }
    if (load && op < 2) { t->kind = T_TABLE; t->rn = (int)rn; t->rm = (int)(b & 15); t->word = op; t->ends = 1; return; }
    if (op >= 12) kind = 0xE; else if (op >= 8) kind = 0xC; else if (op < 4) { t->kind = T_BAD; return; }
    static const uint32_t sizes[4] = {2, 3, 0, 1};   // byte, half, word, double in ARM's numbers
    size = sizes[op & 3];
    if ((kind == 0xF && size == 0) || (kind == 0xC && size == 1)) { t->kind = T_BAD; return; }
    t->word = c | 0x01800090u | size << 21 | load << 20 | rn << 16 | kind << 8 | (load ? rt << 12 | 0xF : (kind == 0xC ? 0xFu : status) << 12 | rt);
    if (size == 1) t->x = (thumb_extra){.on = 1, .rt2 = (int)rt2};
}

static void thumb_multiply(thumb_insn *t, uint32_t a, uint32_t b) {
    uint32_t c = 0xE0000000u, rn = a & 15, rm = b & 15, op = bits(a, 4, 3), o2 = bits(b, 4, 4), hi = bits(b, 8, 4), lo = b >> 12, w = 0;
    if (!bits(a, 7, 1)) {   // 32-bit results: rd = hi, ra = lo
        uint32_t r = hi << 16 | lo << 12 | rm << 8 | rn, none = lo == 15;
        switch (op) {
        case 0: w = o2 == 0 ? (none ? 0x00000090u | hi << 16 | rm << 8 | rn : 0x00200090u | r) : o2 == 1 ? 0x00600090u | r : 0; break;
        case 1: if (o2 < 4) w = (none ? 0x01600080u | (r & ~0xF000u) : 0x01000080u | r) | (o2 & 1) << 6 | (o2 >> 1) << 5; break;
        case 2: if (o2 < 2) w = 0x07000010u | r | o2 << 5; break;
        case 3: if (o2 < 2) w = (none ? 0x012000A0u | (r & ~0xF000u) : 0x01200080u | r) | o2 << 6; break;
        case 4: if (o2 < 2) w = 0x07000050u | r | o2 << 5; break;
        case 5: if (o2 < 2) w = 0x07500010u | r | o2 << 5; break;
        case 6: if (o2 < 2) w = 0x075000D0u | r | o2 << 5; break;
        case 7: if (o2 == 0) w = 0x07800010u | r; break;
        }
    } else {
        uint32_t r = hi << 16 | lo << 12 | rm << 8 | rn, div = hi << 16 | 0xF000u | rm << 8 | rn;
        switch (op) {
        case 0: if (!o2) w = 0x00C00090u | r; break;
        case 1: if (o2 == 15) w = 0x07100010u | div; break;
        case 2: if (!o2) w = 0x00800090u | r; break;
        case 3: if (o2 == 15) w = 0x07300010u | div; break;
        case 4: if (!o2) w = 0x00E00090u | r; else if (o2 >> 2 == 2) w = 0x01400080u | r | (o2 & 1) << 6 | (o2 >> 1 & 1) << 5; else if (o2 >> 1 == 6) w = 0x07400010u | r | (o2 & 1) << 5; break;
        case 5: if (o2 >> 1 == 6) w = 0x07400050u | r | (o2 & 1) << 5; break;
        case 6: if (!o2) w = 0x00A00090u | r; else if (o2 == 6) w = 0x00400090u | r; break;
        }
    }
    if (w) t->word = c | w; else t->kind = T_BAD;
}

static void thumb_registers(thumb_insn *t, uint32_t a, uint32_t b) {   // 1111 1010: shifts, extensions, parallel adds, bit tricks
    uint32_t c = 0xE0000000u, rn = a & 15, rm = b & 15, rd = bits(b, 8, 4), op = bits(a, 4, 3), o2 = bits(b, 4, 4), w = 0;
    if (b >> 12 != 15) { t->kind = T_BAD; return; }
    if (!bits(a, 7, 1) && !o2) w = 0x01A00010u | (op & 1) << 20 | rd << 12 | rm << 8 | bits(a, 5, 2) << 5 | rn;
    else if (!bits(a, 7, 1) && o2 >= 8 && o2 < 12 && op < 6) {
        static const uint32_t ext[6] = {0x06B00070u, 0x06F00070u, 0x06800070u, 0x06C00070u, 0x06A00070u, 0x06E00070u};
        w = ext[op] | rn << 16 | rd << 12 | (o2 & 3) << 10 | rm;
    } else if (bits(a, 7, 1) && o2 < 8) {
        static const uint32_t add[8] = {4, 0, 1, 9, 7, 3, 2, 9}, pre[8] = {1, 2, 3, 9, 5, 6, 7, 9};
        if (add[op] < 9 && pre[o2] < 9) w = 0x06000F10u | pre[o2] << 20 | rn << 16 | rd << 12 | add[op] << 5 | rm;
    } else if (bits(a, 7, 1) && o2 >= 8 && o2 < 12) {
        o2 &= 3;
        static const uint32_t sat[4] = {0x01000050u, 0x01400050u, 0x01200050u, 0x01600050u}, rev[4] = {0x06BF0F30u, 0x06BF0FB0u, 0x06FF0F30u, 0x06FF0FB0u};
        if (op == 0) w = sat[o2] | rn << 16 | rd << 12 | rm;
        else if (op == 1) w = rev[o2] | rd << 12 | rm;
        else if (op == 2 && !o2) w = 0x06800FB0u | rn << 16 | rd << 12 | rm;
        else if (op == 3 && !o2) w = 0x016F0F10u | rd << 12 | rm;
        else if ((op == 4 || op == 5) && o2 < 3) w = 0x01000040u | o2 << 21 | rn << 16 | rd << 12 | (op & 1) << 9 | rm;   // CRC32
    }
    if (w) t->word = c | w; else t->kind = T_BAD;
}

static void thumb_constants(thumb_insn *t, uint32_t a, uint32_t b) {   // 1111 0xxx 0xxx: data processing with a constant
    uint32_t c = 0xE0000000u, rn = a & 15, rd = bits(b, 8, 4), s = bits(a, 4, 1), imm12 = bits(a, 10, 1) << 11 | bits(b, 12, 3) << 8 | (b & 0xFF);
    if (!bits(a, 9, 1)) {
        uint32_t an, ad; int carry, op = thumb_alu(bits(a, 5, 4), rn, rd, s, &an, &ad);
        uint32_t v = thumb_constant(imm12, &carry);
        if (op == -2 || ad == 15) { t->kind = T_BAD; return; }
        t->x = (thumb_extra){.on = 1, .imm = v, .carry = carry};
        if (op == -1) { op = 12; t->x.imm = ~v; }
        t->word = c | 0x02000000u | (uint32_t)op << 21 | s << 20 | an << 16 | ad << 12; return;
    }
    uint32_t imm5 = bits(b, 12, 3) << 2 | bits(b, 6, 2), width = b & 31, imm16 = rn << 12 | imm12;
    if (rd == 15) { t->kind = T_BAD; return; }
    switch (bits(a, 4, 5)) {
    case 0: case 10: t->word = c | (bits(a, 7, 1) ? 0x02400000u : 0x02800000u) | rn << 16 | rd << 12; t->x = (thumb_extra){.on = 1, .imm = imm12}; t->aligned = rn == 15; return;   // ADDW, SUBW, ADR
    case 4: case 12: t->word = c | (bits(a, 7, 1) ? 0x03400000u : 0x03000000u) | (imm16 >> 12) << 16 | rd << 12 | (imm16 & 0xFFF); return;                                        // MOVW, MOVT
    case 16: t->word = c | 0x06A00010u | width << 16 | rd << 12 | imm5 << 7 | rn; return;      // SSAT, USAT
    case 24: t->word = c | 0x06E00010u | width << 16 | rd << 12 | imm5 << 7 | rn; return;
    case 18: t->word = imm5 ? c | 0x06A00050u | width << 16 | rd << 12 | imm5 << 7 | rn : c | 0x06A00F30u | width << 16 | rd << 12 | rn; return;
    case 26: t->word = imm5 ? c | 0x06E00050u | width << 16 | rd << 12 | imm5 << 7 | rn : c | 0x06E00F30u | width << 16 | rd << 12 | rn; return;
    case 20: t->word = c | 0x07A00050u | width << 16 | rd << 12 | imm5 << 7 | rn; return;      // SBFX, UBFX
    case 28: t->word = c | 0x07E00050u | width << 16 | rd << 12 | imm5 << 7 | rn; return;
    case 22: t->word = c | 0x07C00010u | width << 16 | rd << 12 | imm5 << 7 | rn; return;      // BFI, BFC
    }
    t->kind = T_BAD;
}

static void thumb_control(thumb_insn *t, uint32_t a, uint32_t b, uint32_t pc) {   // 1111 0xxx 1xxx: branches, system registers, barriers
    uint32_t s = bits(a, 10, 1), j1 = bits(b, 13, 1), j2 = bits(b, 11, 1), far = s << 24 | (uint32_t)(j1 == s) << 23 | (uint32_t)(j2 == s) << 22 | (a & 0x3FF) << 12 | (b & 0x7FF) << 1;
    if (bits(b, 14, 1)) {   // BL, BLX
        t->kind = T_BL; t->target = bits(b, 12, 1) ? (pc + 4 + (uint32_t)sext(far, 25)) | 1 : ((pc + 4) & ~3u) + (uint32_t)sext(far & ~3u, 25);
        if (!bits(b, 12, 1) && (b & 1)) t->kind = T_BAD;
        return;
    }
    if (bits(b, 12, 1)) { t->kind = T_B; t->ends = 1; t->target = (pc + 4 + (uint32_t)sext(far, 25)) | 1; return; }
    if (bits(a, 7, 3) != 7) {
        t->kind = T_B; t->cond = (int)bits(a, 6, 4);
        t->target = (pc + 4 + (uint32_t)sext(s << 20 | j2 << 19 | j1 << 18 | (a & 0x3F) << 12 | (b & 0x7FF) << 1, 21)) | 1; return;
    }
    if ((a & 0xFFF0) == 0xF3E0 && (b & 0xF0FF) == 0x8000) { t->word = 0xE10F0000u | bits(b, 8, 4) << 12; return; }              // MRS
    if ((a & 0xFFF0) == 0xF380 && (b & 0xF0FF) == 0x8000) { t->word = 0xE120F000u | bits(b, 8, 4) << 16 | (a & 15); return; }   // MSR
    if (a == 0xF3AF) { t->kind = T_NOP; return; }
    if (a == 0xF3BF && (b & 0xFF00) == 0x8F00) {
        uint32_t op = bits(b, 4, 4);
        if (op == 2) { t->word = 0xF57FF01Fu; return; }
        if (op >= 4 && op <= 6) { t->word = 0xF57FF000u | (b & 0xFF); return; }
    }
    t->kind = T_BAD;
}

static thumb_insn thumb_decode(const uint8_t *text, uint32_t size, uint32_t pc, int in_it) {
    thumb_insn t = {.kind = T_WORD, .width = 2, .cond = 14, .x.carry = -1};
    uint32_t a = rd16(text + pc);
    if (a >> 11 < 29) { thumb16(&t, a, pc, in_it); if (t.kind == T_BAD) t.word = a, t.ends = 1; return t; }
    t.width = 4;
    if (pc + 4 > size) { t.kind = T_BAD; t.width = 2; t.ends = 1; t.word = a; return t; }
    uint32_t b = rd16(text + pc + 2), w = a << 16 | b;
    if ((a & 0xEF00) == 0xEF00) t.word = 0xF2000000u | bits(a, 12, 1) << 24 | (w & 0x00FFFFFFu);               // vectors: three registers and the like
    else if ((a & 0xFF10) == 0xF900) t.word = 0xF4000000u | (w & 0x00FFFFFFu);                                 // vectors: load, store
    else if ((a & 0xEC00) == 0xEC00) { t.word = w; t.aligned = (a & 0xFF1F) == 0xED1F; }                        // coprocessor and floating point: the same bits
    else if (a >> 9 == 0x74) {
        if (bits(a, 6, 1)) thumb_store_exclusive(&t, a, b);
        else {   // LDM, STM
            uint32_t m = bits(a, 7, 2);
            if ((m != 1 && m != 2) || !b || (a & 15) == 15) t.kind = T_BAD;
            else { t.word = 0xE8000000u | (m == 1 ? 0x00800000u : 0x01000000u) | bits(a, 4, 2) << 20 | (a & 15) << 16 | b; t.ends = bits(a, 4, 1) && b >> 15; }
        }
    } else if (a >> 9 == 0x75) {   // a register shifted by a constant
        uint32_t an, ad, s = bits(a, 4, 1), rn = a & 15, rd = bits(b, 8, 4), sh = (bits(b, 12, 3) << 2 | bits(b, 6, 2)) << 7 | bits(b, 4, 2) << 5 | (b & 15);
        int op = thumb_alu(bits(a, 5, 4), rn, rd, s, &an, &ad);
        if (bits(a, 5, 4) == 6) t.word = 0xE6800010u | rn << 16 | rd << 12 | (sh & ~0x30u);   // PKHBT, PKHTB: the shift type is ARM's bit
        else if (op == -2 || ad == 15 || b >> 15) t.kind = T_BAD;
        else { if (op == -1) { op = 12; t.x = (thumb_extra){.on = 1, .carry = -1, .invert = 1}; } t.word = 0xE0000000u | (uint32_t)op << 21 | s << 20 | an << 16 | ad << 12 | sh; }
    } else if (a >> 11 == 30) { if (b >> 15) thumb_control(&t, a, b, pc); else thumb_constants(&t, a, b); }
    else if (a >> 9 == 0x7C) thumb_memory(&t, a, b);
    else if (a >> 8 == 0xFA) thumb_registers(&t, a, b);
    else if (a >> 8 == 0xFB) thumb_multiply(&t, a, b);
    else t.kind = T_BAD;
    if (t.kind == T_BAD) { t.word = w; t.ends = 1; }
    return t;
}

// ---- Which bytes are Thumb code ----
typedef struct { uint8_t *seen; uint32_t *todo; size_t n, cap; } thumb_code;   // seen: per halfword, the condition of the instruction there + 1, 16 more behind an IT; 0 for none
enum { SEEN_IT = 16, SEEN_ENTERED = 32 };   // ENTERED: behind an IT, but also reached from elsewhere, where nothing makes it conditional. One of the two is numbers read as code; which one can't be told, so both are translated
static void thumb_todo(thumb_code *c, uint32_t pc) {
    if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 1024; c->todo = realloc(c->todo, c->cap * sizeof *c->todo); if (!c->todo) { fprintf(g_log, "arm32_xlate: out of memory\n"); exit(1); } }
    c->todo[c->n++] = pc & ~1u;
}
static int it_cond(int it) { return it & 15 ? it >> 4 : 14; }
static int it_next(int it) { return it & 7 ? (it & 0xE0) | (it << 1 & 0x1F) : 0; }

// A function that starts here: one that saves LR first, or a short one that reaches its return without a branch. Numbers and ARM code rarely look like either
static int thumb_function(const uint8_t *text, uint32_t size, uint32_t pc) {
    if (pc + 4 > size) return 0;
    if (text[pc + 1] == 0xB5 || (text[pc] == 0x2D && text[pc + 1] == 0xE9 && (text[pc + 3] & 0x40))) return 1;
    for (int n = 0, it = 0; n < 64 && pc + 2 <= size; n++) {
        thumb_insn t = thumb_decode(text, size, pc, it & 15);
        if (rd16(text + pc) == 0x4770 && !(it & 15)) return n > 0;
        if (t.kind != T_WORD && t.kind != T_NOP) return 0;
        it = t.it ? t.it : it_next(it); pc += (uint32_t)t.width;
    }
    return 0;
}

// Whether the instruction may leave another number in the register. In doubt yes: the size of a table is then read from the table
static int thumb_writes(const thumb_insn *t, uint32_t r) {
    uint32_t w = t->word, group = w >> 25 & 7;
    if (t->kind == T_BL || t->kind == T_BLX_REG) return r < 4 || r == 12 || r == 14;
    if (t->kind == T_ORN) return 1;
    if (t->kind != T_WORD || w >> 28 == 0xF) return 0;
    if (group == 4) return (w >> 20 & 1) && (w >> r & 1);                                       // LDM
    if (group < 2 && (w & 0x01900000u) == 0x01100000u && !(group == 0 && (w & 0x90) == 0x90)) return 0;   // TST, TEQ, CMP, CMN
    if (group == 2 && !(w >> 20 & 1)) return 0;                                                 // STR
    return bits(w, 12, 4) == r || (bits(w, 16, 4) == r && (group > 1 || (w & 0x90) == 0x90));   // where a result goes, of a multiplication or a load's moved address too
}
// The branches of a table: its size is the comparison before it or what fits, its place behind the instruction or what ADR put in the register
static void thumb_table(thumb_code *c, const uint8_t *text, uint32_t size, uint32_t pc, const thumb_insn *t) {
    uint32_t table = t->rn == 15 ? pc + 4 : 0, half = t->word;
    for (uint32_t p = pc; p >= 2 && pc - p < 128;) {
        p -= 2; if (!c->seen[p / 2]) continue;
        thumb_insn q = thumb_decode(text, size, p, c->seen[p / 2] & SEEN_IT);
        if (t->rn == 15 && (q.ends || thumb_writes(&q, (uint32_t)t->rm))) break;   // what was compared before is another number, or on another way
        if (q.kind != T_WORD) continue;
        if (!table && q.aligned && (q.word & 0x0FFFF000u) == (0x028F0000u | (uint32_t)t->rn << 12)) table = ((p + 4) & ~3u) + (q.x.on ? q.x.imm : (q.word & 0xFF) * 4);
        if ((q.word & 0x0FFF0000u) != (0x03500000u | (uint32_t)t->rm << 16)) continue;
        uint32_t n = (q.x.on ? q.x.imm : q.word & 0xFF) + 1;
        if (!table || !n || n > 65536 || table + (uint64_t)n * (half + 1) > size) return;
        for (uint32_t i = 0; i < n; i++) thumb_todo(c, pc + 4 + 2 * (half ? rd16(text + table + 2 * i) : text[table + i]));
        return;
    }
    // No comparison (the number is masked, or checked further away): every branch goes behind the table, so it ends at the nearest place one of its entries names
    if (t->rn != 15) return;
    for (uint32_t at = table, end = size; at + half < end; at += half + 1) {
        uint32_t target = pc + 4 + 2 * (half ? rd16(text + at) : text[at]);
        if (target >= size) return;
        if (target < at + half + 1) continue;   // points into the table: a number that never comes
        if (target < end) end = target;
        thumb_todo(c, target);
    }
}

// Constants on their way to "add register, PC", which makes the address of a function or a variable. ARM words, also those of Thumb instructions
typedef struct { uint32_t value[16]; uint32_t known; } thumb_constants_seen;
static uint32_t address_made(thumb_constants_seen *k, uint32_t w, uint32_t pc, uint32_t x_imm, const uint8_t *text, uint32_t size) {   // pc: as the instruction reads it; 0: makes none
    uint32_t rd = bits(w, 12, 4), rn = bits(w, 16, 4), rm = w & 15;
    if ((w & 0x0F7F0000u) == 0x051F0000u) {   // LDR from beside the code
        uint32_t at = bits(w, 23, 1) ? pc + (w & 0xFFF) : pc - (w & 0xFFF);
        if (at < size && size - at >= 4) { k->value[rd] = rd32(text + at); k->known |= 1u << rd; }
    } else if ((w & 0x0FF00000u) == 0x03000000u) { k->value[rd] = rn << 12 | (w & 0xFFF); k->known |= 1u << rd; }
    else if ((w & 0x0FF00000u) == 0x03400000u) k->value[rd] = (k->value[rd] & 0xFFFF) | (rn << 12 | (w & 0xFFF)) << 16;
    else if ((w & 0x0FE00FF0u) == 0x00800000u && (rn == 15 || rm == 15) && rn != rm) {   // ADD with PC
        uint32_t r = rn == 15 ? rm : rn;
        if (k->known >> r & 1) return k->value[r] + pc;
    } else if ((w & 0x0FEF0000u) == 0x028F0000u) return pc + x_imm;                      // ADR
    return 0;
}

static void thumb_follow(thumb_code *c, const uint8_t *text, uint32_t size) {
    while (c->n) {
        uint32_t pc = c->todo[--c->n]; int it = 0; thumb_constants_seen k = {.known = 0};
        while (pc < size && size - pc >= 2) {
            int cond = it_cond(it); uint8_t state = (uint8_t)((cond + 1) | (it & 15 ? SEEN_IT : 0)), *old = &c->seen[pc / 2];
            if (*old & SEEN_IT) { if (!(it & 15)) *old |= SEEN_ENTERED; break; }
            if (*old && !(it & 15)) break;
            if (*old) state |= SEEN_ENTERED;
            thumb_insn t = thumb_decode(text, size, pc, it & 15);
            *old = state;
            if (t.kind == T_B || t.kind == T_CB || (t.kind == T_BL && (t.target & 1))) thumb_todo(c, t.target);
            if (t.kind == T_WORD) {
                uint32_t made = address_made(&k, t.word, (t.aligned ? pc & ~3u : pc) + 4, t.x.on ? t.x.imm : 0, text, size);
                if ((made & 1) && made < size) thumb_todo(c, made);
            }
            if (t.kind == T_TABLE) thumb_table(c, text, size, pc, &t);
            if (((text[pc] | text[pc + 1] << 8) & 0xFF87) == 0x4687 && pc + 6 <= size) {   // MOV PC, register: into a row of B.W that stands behind it, one per case
                uint32_t row = pc + 2; if (text[row] == 0 && text[row + 1] == 0xBF) row += 2;
                for (; row + 4 <= size; row += 4) { thumb_insn b = thumb_decode(text, size, row, 0); if (b.kind != T_B || b.cond != 14 || b.width != 4) break; thumb_todo(c, row); }
            }
            if (t.ends && cond == 14) break;
            it = t.it ? t.it : it_next(it); pc += (uint32_t)t.width;
        }
    }
}

// Where a C++ exception continues is named only by the tables behind the code: .ARM.exidx, a sorted list of functions, and for each the places its personality routine jumps to
typedef struct { const uint8_t *img; uint32_t len; } unwind_image;
static uint32_t unwind_at(uint32_t at, uint32_t word) { return at + (uint32_t)((int32_t)(word << 1) >> 1); }   // 31 bits, relative to their own place
static uint32_t unwind_uleb(const unwind_image *m, uint32_t *at) {
    uint32_t v = 0; int shift = 0;
    while (*at < m->len) { uint8_t b = m->img[(*at)++]; if (shift < 32) v |= (uint32_t)(b & 0x7F) << shift; shift += 7; if (!(b & 0x80)) return v; }
    return 0;
}
static uint32_t unwind_value(const unwind_image *m, uint32_t *at, uint8_t form) {
    if ((form & 0x0F) == 1) return unwind_uleb(m, at);
    if (*at > m->len || m->len - *at < 4) { *at = m->len; return 0; }
    *at += 4; return rd32(m->img + *at - 4);
}
// The longest list in the image that can be .ARM.exidx: rising addresses in the code, each with 1 (never unwound), a description in place, or the address of one
static uint32_t unwind_list(const unwind_image *m, uint32_t text_size, uint32_t *count) {
    uint32_t best = 0; *count = 0;
    for (uint32_t at = (text_size + 3) & ~3u; at + 8 <= m->len;) {
        uint32_t n = 0, last = 0, p = at;
        for (; p + 8 <= m->len; p += 8, n++) {
            uint32_t w0 = rd32(m->img + p), w1 = rd32(m->img + p + 4), fn = unwind_at(p, w0);
            if (w0 >> 31 || fn >= text_size || (fn & 1) || (n && fn <= last)) break;
            if (w1 != 1 && w1 >> 24 != 0x80 && (w1 >> 31 || unwind_at(p + 4, w1) < text_size || unwind_at(p + 4, w1) >= m->len)) break;
            last = fn;
        }
        if (n > *count) { *count = n; best = at; }
        at = n > 1 ? p : at + 4;
    }
    return best;
}
static void unwind_targets(thumb_code *c, const unwind_image *m, uint32_t text_size, uint32_t list, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        uint32_t p = list + 8 * i, fn = unwind_at(p, rd32(m->img + p)), w = rd32(m->img + p + 4), at = unwind_at(p + 4, w);
        if (!c->seen[fn / 2] || w == 1 || w >> 31 || at > m->len || m->len - at < 12 || rd32(m->img + at) >> 31) continue;   // ARM code, or nothing to run on the way
        at += 8 + 4 * (rd32(m->img + at + 4) >> 24);                                   // behind the personality routine and the registers' description
        if (at >= m->len || m->len - at < 4 || m->img[at++] != 0xFF) continue;         // places count from the function's start
        if (m->img[at++] != 0xFF) unwind_uleb(m, &at);                                 // types
        if (at >= m->len) continue;
        uint8_t form = m->img[at++]; uint32_t end = unwind_uleb(m, &at);
        if (((form & 0x0F) != 1 && (form & 0x07) != 3) || at > m->len || end > m->len - at) continue;
        for (end += at; at < end;) {
            unwind_value(m, &at, form); unwind_value(m, &at, form); uint32_t place = unwind_value(m, &at, form); unwind_uleb(m, &at);
            if (place && fn + (uint64_t)place < text_size && c->seen[(fn + place) / 2] != 14 + 1 && !(c->seen[(fn + place) / 2] & SEEN_ENTERED)) thumb_todo(c, fn + place);
        }
    }
}

// roots: addresses of functions (bit 0 set) that exports and data name; image: the module, text first
static uint8_t *thumb_find(const uint8_t *text, uint32_t size, uint32_t image, const uint32_t *roots, size_t nroots) {
    thumb_code c = {.seen = calloc(size / 2 + 1, 1)};
    if (!c.seen) return NULL;
    thumb_constants_seen k = {.known = 0};
    for (uint32_t at = 0; at + 4 <= size; at += 4) {   // in ARM code: addresses made, and BLX (a number in the code can look like one)
        uint32_t w = rd32(text + at), made = w >> 28 != 0xF ? address_made(&k, w, at + 8, (w & 0xFF) >> 2 * bits(w, 8, 4) | (uint32_t)((uint64_t)(w & 0xFF) << (32 - 2 * bits(w, 8, 4))), text, size) : 0;
        if ((made & 1) && made < size) thumb_todo(&c, made);
        if (w >> 25 != 0x7D) continue;
        uint32_t target = at + 8 + (uint32_t)(sext(w & 0xFFFFFF, 24) * 4) + (w >> 23 & 2);
        if (target < size && thumb_function(text, size, target)) thumb_todo(&c, target);
    }
    for (size_t i = 0; i < nroots; i++) if ((roots[i] & 1) && roots[i] < size) thumb_todo(&c, roots[i]);
    unwind_image m = {text, image}; uint32_t listed, list = unwind_list(&m, size, &listed);
    do { thumb_follow(&c, text, size); unwind_targets(&c, &m, size, list, listed); } while (c.n);
    // Every other BLX too, also to a function of no known shape (a lone BX LR): what stands in the Thumb code found so far is part of its instructions
    for (uint32_t at = 0; at + 4 <= size; at += 4) {
        uint32_t w = rd32(text + at), target = at + 8 + (uint32_t)(sext(w & 0xFFFFFF, 24) * 4) + (w >> 23 & 2);
        if (w >> 25 == 0x7D && target < size && !c.seen[at / 2] && !c.seen[at / 2 + 1]) thumb_todo(&c, target);
    }
    do { thumb_follow(&c, text, size); unwind_targets(&c, &m, size, list, listed); } while (c.n);
    free(c.todo);
    return c.seen;
}

// ---- Translation ----
static void thumb_jump(emit_t *e, uint32_t target, const uint8_t *seen) {   // to Thumb or ARM code of this module, or anywhere by address
    if (target < e->text_size && (!(target & 1) || seen[target / 2])) { add_fixup(e, (uint32_t)e->len, target); emit(e, a64_b(0)); return; }
    emit_load_guest_pc(e, REG_X17, target, REG_X15); emit(e, a64_br(REG_DISP));
}

static void thumb_emit(emit_t *e, const thumb_insn *t, uint32_t pc, int cond, const uint8_t *seen) {
    if (t->kind == T_NOP) return;
    int bare = t->word >> 28 == 0xF;   // ARM has no condition for it
    if (t->kind == T_WORD && (cond == 14 || !bare)) {   // ARM reads PC as its address + 8, Thumb as its own + 4
        e->cur_off = (t->aligned ? pc & ~3u : pc) - 4; e->thumb = t->x;
        translate_insn(e, bare ? t->word : (t->word & 0x0FFFFFFFu) | (uint32_t)cond << 28);
        e->thumb = (thumb_extra){0}; return;
    }
    size_t skip = e->len; if (cond != 14) emit(e, 0);
    switch (t->kind) {
    case T_WORD: thumb_emit(e, t, pc, 14, seen); break;
    case T_B: thumb_jump(e, t->target, seen); break;
    case T_CB: emit(e, 0); { size_t at = e->len - 1; thumb_jump(e, t->target, seen); int32_t n = (int32_t)(e->len - at); e->code[at] = t->rm ? a64_cbz(0, t->rn, n) : a64_cbnz(0, t->rn, n); } break;
    case T_BL: emit_load_guest_pc(e, 14, (pc + 4) | 1, REG_X15); thumb_jump(e, t->target, seen); break;
    case T_BLX_REG: emit(e, a64_mov_w(REG_X17, t->rm)); emit_load_guest_pc(e, 14, (pc + 2) | 1, REG_X15); emit(e, a64_br(REG_DISP)); break;
    case T_MOV_PC:   // stays in Thumb whatever bit 0 says
        emit(e, a64_mov_w(REG_X17, t->rm));
        if (t->rn == 15) { emit_load_guest_pc(e, REG_X15, pc + 4, REG_X16); emit(e, a64_add_reg(0, 0, REG_X17, REG_X17, REG_X15, 0, 0)); }
        emit(e, 0x32000000u | REG_X17 << 5 | REG_X17);   // orr w17, w17, #1
        emit(e, a64_br(REG_DISP)); break;
    case T_TABLE: {
        int half = (int)t->word;
        emit_load_guest_pc(e, REG_X17, pc + 4, REG_X16);
        emit(e, a64_add_reg(0, 0, REG_X15, t->rn == 15 ? REG_X17 : t->rn, t->rm, 0, half));
        emit(e, a64_ldr_uxtw(half, REG_X15, REG_BASE, REG_X15));
        emit(e, a64_add_reg(0, 0, REG_X17, REG_X17, REG_X15, 0, 1));
        emit(e, a64_add_imm(0, 0, REG_X17, REG_X17, 1, 0));
        emit(e, a64_br(REG_DISP)); break; }
    default: e->cur_off = pc; emit_fallback(e, t->word); break;   // not an instruction: stops there, if the game ever gets there
    }
    if (cond != 14) e->code[skip] = a64_bcond(cond ^ 1, (int32_t)(e->len - skip));
}

// The instructions from pc to the end of what lies behind an IT there, then on to the next one. entered: as from elsewhere, not from that IT
static void thumb_run(emit_t *e, const uint8_t *text, uint32_t pc, int entered, const uint8_t *seen) {
    int it = 0;
    do {
        int cond = entered ? it_cond(it) : (seen[pc / 2] & 15) - 1; thumb_insn t = thumb_decode(text, e->text_size, pc, entered ? it & 15 : SEEN_IT);
        thumb_emit(e, &t, pc, t.kind == T_B && t.cond != 14 ? t.cond : cond, seen);
        if (t.ends && cond == 14) return;
        it = t.it ? t.it : it_next(it); pc += (uint32_t)t.width;
    } while (pc < e->text_size && e->text_size - pc >= 2 && ((seen[pc / 2] & SEEN_IT) || (entered && (it & 15))));
    thumb_jump(e, pc | 1, seen);
}
static int translate_thumb(emit_t *e, const uint8_t *text, uint32_t image, const uint32_t *roots, size_t nroots, thumb_entry **index, size_t *count) {
    uint8_t *seen = thumb_find(text, e->text_size, image, roots, nroots);
    if (!seen) return -1;
    size_t n = 0; for (uint32_t i = 0; i < e->text_size / 2; i++) n += seen[i] != 0;
    *index = malloc((n + 1) * sizeof **index); if (!*index) { free(seen); return -1; }
    for (uint32_t pc = 0; pc < e->text_size; pc += 2) {
        if (!seen[pc / 2]) continue;
        int cond = (seen[pc / 2] & 15) - 1; thumb_insn t = thumb_decode(text, e->text_size, pc, seen[pc / 2] & SEEN_IT);
        size_t over = e->len; if (seen[pc / 2] & SEEN_ENTERED) emit(e, 0);
        (*index)[(*count)++] = (thumb_entry){pc | 1, (uint32_t)e->len * 4};
        if (seen[pc / 2] & SEEN_ENTERED) { thumb_run(e, text, pc, 1, seen); e->code[over] = a64_b((int32_t)(e->len - over)); }
        int takes = t.kind == T_B && t.cond != 14 ? t.cond : cond;
        thumb_emit(e, &t, pc, takes, seen);
        if (t.ends && cond == 14) continue;
        uint32_t next = pc + (uint32_t)t.width, laid = pc + 2;   // the code is laid out by address: go on to the next instruction where another stands between
        while (laid < next && !seen[laid / 2]) laid += 2;
        int behind = next < e->text_size && (seen[next / 2] & SEEN_IT), from_it = t.it || (seen[pc / 2] & SEEN_IT);
        if (laid != next && behind && from_it) thumb_run(e, text, next, 0, seen);
        else if (laid != next || next >= e->text_size || !seen[next / 2] || (behind && !from_it)) thumb_jump(e, next | 1, seen);
    }
    free(seen); return 0;
}
