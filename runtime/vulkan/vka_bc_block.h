// SPDX-License-Identifier: GPL-3.0-or-later
// One compressed block in B to its 16 texels in T. Written in the part of GLSL that is C too: runtime/tests/test_vka_bc.py compiles this file for the Mac and compares it with
// third_party/bc_decoder. The tables are the BPTC format's own (Khronos Data Format Specification)
uint B[4];    // the block's words
uint T[32];   // rows from the top, texels packed from the left: 1 word a row (R8), 2 (RG8), 4 (RGBA8) or 8 (RGBA16F)
uint EP[12];  // the endpoints being read: 4 of 3 channels (BC6H)
uint EC[24];  // 6 of 4 channels (BC7)
// Which subset a texel is in: one bit a texel, two bits a texel; the texels whose index is a bit short (second of two, second and third of three)
const uint SUBSET2[64] = {
    0xccccu, 0x8888u, 0xeeeeu, 0xecc8u, 0xc880u, 0xfeecu, 0xfec8u, 0xec80u, 0xc800u, 0xffecu, 0xfe80u, 0xe800u, 0xffe8u, 0xff00u, 0xfff0u, 0xf000u,
    0xf710u, 0x8eu, 0x7100u, 0x8ceu, 0x8cu, 0x7310u, 0x3100u, 0x8cceu, 0x88cu, 0x3110u, 0x6666u, 0x366cu, 0x17e8u, 0xff0u, 0x718eu, 0x399cu,
    0xaaaau, 0xf0f0u, 0x5a5au, 0x33ccu, 0x3c3cu, 0x55aau, 0x9696u, 0xa55au, 0x73ceu, 0x13c8u, 0x324cu, 0x3bdcu, 0x6996u, 0xc33cu, 0x9966u, 0x660u,
    0x272u, 0x4e4u, 0x4e40u, 0x2720u, 0xc936u, 0x936cu, 0x39c6u, 0x639cu, 0x9336u, 0x9cc6u, 0x817eu, 0xe718u, 0xccf0u, 0xfccu, 0x7744u, 0xee22u};
const uint SUBSET3[64] = {
    0xaa685050u, 0x6a5a5040u, 0x5a5a4200u, 0x5450a0a8u, 0xa5a50000u, 0xa0a05050u, 0x5555a0a0u, 0x5a5a5050u,
    0xaa550000u, 0xaa555500u, 0xaaaa5500u, 0x90909090u, 0x94949494u, 0xa4a4a4a4u, 0xa9a59450u, 0x2a0a4250u,
    0xa5945040u, 0xa425054u, 0xa5a5a500u, 0x55a0a0a0u, 0xa8a85454u, 0x6a6a4040u, 0xa4a45000u, 0x1a1a0500u,
    0x50a4a4u, 0xaaa59090u, 0x14696914u, 0x69691400u, 0xa08585a0u, 0xaa821414u, 0x50a4a450u, 0x6a5a0200u,
    0xa9a58000u, 0x5090a0a8u, 0xa8a09050u, 0x24242424u, 0xaa5500u, 0x24924924u, 0x24499224u, 0x50a50a50u,
    0x500aa550u, 0xaaaa4444u, 0x66660000u, 0xa5a0a5a0u, 0x50a050a0u, 0x69286928u, 0x44aaaa44u, 0x66666600u,
    0xaa444444u, 0x54a854a8u, 0x95809580u, 0x96969600u, 0xa85454a8u, 0x80959580u, 0xaa141414u, 0x96960000u,
    0xaaaa1414u, 0xa05050a0u, 0xa0a5a5a0u, 0x96000000u, 0x40804080u, 0xa9a8a9a8u, 0xaaaaaa44u, 0x2a4a5254u};
const uint ANCHOR[64] = {
    0xf3fu, 0x83fu, 0x8ffu, 0x3ffu, 0xf8fu, 0xf3fu, 0x3ffu, 0x8ffu, 0xf8fu, 0xf8fu, 0xf6fu, 0xf6fu, 0xf6fu, 0xf5fu, 0xf3fu, 0x83fu,
    0xf3fu, 0x832u, 0xf88u, 0x3f2u, 0xf32u, 0x838u, 0xf68u, 0x8afu, 0x352u, 0xf88u, 0x682u, 0xa62u, 0xf88u, 0xf58u, 0xaf2u, 0x8f2u,
    0xf8fu, 0x3ffu, 0xf36u, 0xa58u, 0xa62u, 0x8a8u, 0x98fu, 0xaffu, 0x6f2u, 0xf38u, 0x8f2u, 0xf52u, 0x3f2u, 0x6ffu, 0x6ffu, 0x8f6u,
    0xf36u, 0x3f2u, 0xf56u, 0xf58u, 0xf5fu, 0xf8fu, 0xf52u, 0xfa2u, 0xf5fu, 0xfafu, 0xf8fu, 0xfdfu, 0x3ffu, 0xfc2u, 0xf32u, 0x83fu};
// BC7 modes: subsets, bits of partition, rotation, index selection, colour, alpha, own p-bits, shared p-bits, index, second index
const uint MODE7[80] = {
    3u, 4u, 0u, 0u, 4u, 0u, 1u, 0u, 3u, 0u,  2u, 6u, 0u, 0u, 6u, 0u, 0u, 1u, 3u, 0u,  3u, 6u, 0u, 0u, 5u, 0u, 0u, 0u, 2u, 0u,  2u, 6u, 0u, 0u, 7u, 0u, 1u, 0u, 2u, 0u,
    1u, 0u, 2u, 1u, 5u, 6u, 0u, 0u, 2u, 3u,  1u, 0u, 2u, 0u, 7u, 8u, 0u, 0u, 2u, 2u,  1u, 0u, 0u, 0u, 7u, 7u, 1u, 0u, 4u, 0u,  2u, 6u, 0u, 0u, 5u, 5u, 1u, 0u, 2u, 0u};
const uint WEIGHT[28] = {0u, 21u, 43u, 64u,  0u, 9u, 18u, 27u, 37u, 46u, 55u, 64u,  0u, 4u, 9u, 13u, 17u, 21u, 26u, 30u, 34u, 38u, 43u, 47u, 51u, 55u, 60u, 64u};   // of 2, 3 and 4 index bits
// BC6H modes: number, 1 << 5 with deltas, subsets << 6, endpoint bits << 8, delta bits of red << 13, green << 17, blue << 21
const uint MODE6[14] = {
    0xaaaaa0u, 0xccc7a1u, 0x88aba2u, 0xa43u, 0x8a8ba6u, 0x1332b67u, 0xa88baau,
    0x1110c6bu, 0xaaa9aeu, 0x88906fu, 0xaac8b2u, 0xaca8b6u, 0xcaa8bau, 0x69eu};
// Where each mode begins below, and its fields in the block's order: endpoint, channel << 2, lowest bit << 4, bits << 8, 1 << 12 stored backwards
const uint FIRST6[15] = {
    0u, 19u, 40u, 58u, 64u, 84u, 93u, 113u, 122u, 141u, 150u, 169u, 190u, 211u, 234u};
const uint FIELD6[234] = {
    0x146u, 0x14au, 0x14bu, 0xa00u, 0xa04u, 0xa08u, 0x501u, 0x147u, 0x406u, 0x505u, 0x10bu, 0x407u, 0x509u, 0x11bu, 0x40au, 0x502u,
    0x12bu, 0x503u, 0x13bu, 0x156u, 0x247u, 0x700u, 0x20bu, 0x14au, 0x704u, 0x15au, 0x12bu, 0x146u, 0x708u, 0x13bu, 0x15bu, 0x14bu,
    0x601u, 0x406u, 0x605u, 0x407u, 0x609u, 0x40au, 0x602u, 0x603u, 0xa00u, 0xa04u, 0xa08u, 0x501u, 0x1a0u, 0x406u, 0x405u, 0x1a4u,
    0x10bu, 0x407u, 0x409u, 0x1a8u, 0x11bu, 0x40au, 0x502u, 0x12bu, 0x503u, 0x13bu, 0xa00u, 0xa04u, 0xa08u, 0xa01u, 0xa05u, 0xa09u,
    0xa00u, 0xa04u, 0xa08u, 0x401u, 0x1a0u, 0x147u, 0x406u, 0x505u, 0x1a4u, 0x407u, 0x409u, 0x1a8u, 0x11bu, 0x40au, 0x402u, 0x10bu,
    0x12bu, 0x403u, 0x146u, 0x13bu, 0xa00u, 0xa04u, 0xa08u, 0x901u, 0x1a0u, 0x905u, 0x1a4u, 0x909u, 0x1a8u, 0xa00u, 0xa04u, 0xa08u,
    0x401u, 0x1a0u, 0x14au, 0x406u, 0x405u, 0x1a4u, 0x10bu, 0x407u, 0x509u, 0x1a8u, 0x40au, 0x402u, 0x11bu, 0x12bu, 0x403u, 0x14bu,
    0x13bu, 0xa00u, 0xa04u, 0xa08u, 0x801u, 0x12a0u, 0x805u, 0x12a4u, 0x809u, 0x12a8u, 0x900u, 0x14au, 0x904u, 0x146u, 0x908u, 0x14bu,
    0x501u, 0x147u, 0x406u, 0x505u, 0x10bu, 0x407u, 0x509u, 0x11bu, 0x40au, 0x502u, 0x12bu, 0x503u, 0x13bu, 0xa00u, 0xa04u, 0xa08u,
    0x401u, 0x16a0u, 0x405u, 0x16a4u, 0x409u, 0x16a8u, 0x800u, 0x147u, 0x14au, 0x804u, 0x12bu, 0x146u, 0x808u, 0x13bu, 0x14bu, 0x601u,
    0x406u, 0x505u, 0x10bu, 0x407u, 0x509u, 0x11bu, 0x40au, 0x602u, 0x603u, 0x800u, 0x10bu, 0x14au, 0x804u, 0x156u, 0x146u, 0x808u,
    0x157u, 0x14bu, 0x501u, 0x147u, 0x406u, 0x605u, 0x407u, 0x509u, 0x11bu, 0x40au, 0x502u, 0x12bu, 0x503u, 0x13bu, 0x800u, 0x11bu,
    0x14au, 0x804u, 0x15au, 0x146u, 0x808u, 0x15bu, 0x14bu, 0x501u, 0x147u, 0x406u, 0x505u, 0x10bu, 0x407u, 0x609u, 0x40au, 0x502u,
    0x12bu, 0x503u, 0x13bu, 0x600u, 0x147u, 0x10bu, 0x11bu, 0x14au, 0x604u, 0x156u, 0x15au, 0x12bu, 0x146u, 0x608u, 0x157u, 0x13bu,
    0x15bu, 0x14bu, 0x601u, 0x406u, 0x605u, 0x407u, 0x609u, 0x40au, 0x602u, 0x603u};

uint bits(uint at, uint n) {   // n < 32
    if (n == 0u) return 0u;
    uint w = at >> 5, s = at & 31u, v = B[w] >> s;
    if (s + n > 32u) v |= B[w + 1u] << (32u - s);
    return v & ((1u << n) - 1u);
}
int widen(uint v, uint n) { int m = int(1u << (n - 1u)); return (int(v & ((1u << n) - 1u)) ^ m) - m; }   // the sign of an n-bit number, n < 32
uint weight(uint index, uint n) { return WEIGHT[(n == 2u ? 0u : n == 3u ? 4u : 12u) + index]; }

// BC1's colours at word w. four: always four of them (BC2, BC3); clear: the fourth of three is transparent (BC1 with alpha)
void colours(uint w, bool four, bool clear) {
    uint a = B[w] & 0xffffu, b = B[w] >> 16; uint c[12]; uint p[4];
    c[0] = a >> 11; c[1] = a >> 5 & 63u; c[2] = a & 31u; c[3] = b >> 11; c[4] = b >> 5 & 63u; c[5] = b & 31u;
    for (uint k = 0u; k < 2u; k++) { c[k * 3u] = c[k * 3u] << 3 | c[k * 3u] >> 2; c[k * 3u + 1u] = c[k * 3u + 1u] << 2 | c[k * 3u + 1u] >> 4; c[k * 3u + 2u] = c[k * 3u + 2u] << 3 | c[k * 3u + 2u] >> 2; }
    bool thirds = four || a > b;
    for (uint k = 0u; k < 3u; k++) {
        c[6u + k] = thirds ? (2u * c[k] + c[3u + k]) / 3u : (c[k] + c[3u + k]) >> 1;
        c[9u + k] = thirds ? (c[k] + 2u * c[3u + k]) / 3u : 0u;
    }
    for (uint k = 0u; k < 4u; k++) p[k] = c[k * 3u] | c[k * 3u + 1u] << 8 | c[k * 3u + 2u] << 16 | (k == 3u && !thirds && clear ? 0u : 0xff000000u);
    for (uint i = 0u; i < 16u; i++) T[i] = p[B[w + 1u] >> 2u * i & 3u];
}
// One channel of BC3, BC4 and BC5 at word w: texel i's byte
uint channel(uint w, uint i, bool sign) {
    int a = int(B[w] & 255u), b = int(B[w] >> 8 & 255u), at = int(bits(w * 32u + 16u + i * 3u, 3u));
    if (sign) { a = widen(uint(a), 8u); b = widen(uint(b), 8u); }
    int v = at == 0 ? a : at == 1 ? b : a > b ? ((8 - at) * a + (at - 1) * b) / 7 : at < 6 ? ((6 - at) * a + (at - 1) * b) / 5 : at == 6 ? (sign ? -128 : 0) : (sign ? 127 : 255);
    return uint(v) & 255u;
}
void bc7() {
    uint m = 0u; while (m < 8u && (B[0] >> m & 1u) == 0u) m++;
    if (m == 8u) { for (uint i = 0u; i < 16u; i++) T[i] = 0u; return; }
    uint t = m * 10u, sets = MODE7[t], cb = MODE7[t + 4u], ab = MODE7[t + 5u], own = MODE7[t + 6u], shared_ = MODE7[t + 7u], ib = MODE7[t + 8u], ib2 = MODE7[t + 9u], at = m + 1u;
    uint part = bits(at, MODE7[t + 1u]); at += MODE7[t + 1u];
    uint turn = bits(at, MODE7[t + 2u]); at += MODE7[t + 2u];
    uint pick = bits(at, MODE7[t + 3u]); at += MODE7[t + 3u];
    for (uint c = 0u; c < 4u; c++) for (uint e = 0u; e < 2u * sets; e++) { uint n = c < 3u ? cb : ab; EC[e * 4u + c] = bits(at, n); at += n; }
    for (uint e = 0u; e < 2u * sets; e++) {
        uint p = own != 0u ? bits(at + e, 1u) : shared_ != 0u ? bits(at + (e >> 1), 1u) : 0u, more = own + shared_;
        for (uint c = 0u; c < 4u; c++) {
            uint n = c < 3u ? cb : ab; if (n == 0u) { EC[e * 4u + c] = 255u; continue; }
            uint v = more != 0u ? EC[e * 4u + c] << 1 | p : EC[e * 4u + c]; n += more;
            v <<= 8u - n; EC[e * 4u + c] = v | v >> n;
        }
    }
    at += own * 2u * sets + shared_ * 2u;
    uint second = at + 16u * ib - sets;
    for (uint i = 0u; i < 16u; i++) {
        uint s = sets == 1u ? 0u : sets == 2u ? SUBSET2[part] >> i & 1u : SUBSET3[part] >> 2u * i & 3u;
        uint anchor = s == 0u ? 0u : sets == 2u ? ANCHOR[part] & 15u : s == 1u ? ANCHOR[part] >> 4 & 15u : ANCHOR[part] >> 8;
        uint short_ = i == anchor ? 1u : 0u, n1 = ib - short_, w1 = weight(bits(at, n1), ib), w2 = w1; at += n1;
        if (ib2 != 0u) { uint n2 = ib2 - short_; w2 = weight(bits(second, n2), ib2); second += n2; }
        uint wc = pick == 1u ? w2 : w1, wa = pick == 1u ? w1 : w2, v[4];
        for (uint c = 0u; c < 4u; c++) { uint w = c < 3u ? wc : wa; v[c] = ((64u - w) * EC[s * 8u + c] + w * EC[s * 8u + 4u + c] + 32u) >> 6; }
        if (turn != 0u) { uint a = v[3]; v[3] = v[turn - 1u]; v[turn - 1u] = a; }
        T[i] = v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24;
    }
}
// An endpoint of n bits to 16
int full(int v, uint n, bool sign) {
    if (v == 0 || n >= (sign ? 16u : 15u)) return v;
    if (!sign) return v == int((1u << n) - 1u) ? 0xffff : int(((uint(v) << 16) + 0x8000u) >> n);
    int a = v < 0 ? -v : v; a = a >= int((1u << (n - 1u)) - 1u) ? 0x7fff : ((a << 15) + 0x4000) >> (n - 1u);
    return v < 0 ? -a : a;
}
void bc6(bool sign) {
    uint number = (B[0] & 2u) == 0u ? B[0] & 3u : B[0] & 31u, at = number < 2u ? 2u : 5u, m = 0u;
    while (m < 14u && (MODE6[m] & 31u) != number) m++;
    if (m == 14u) { for (uint i = 0u; i < 16u; i++) { T[2u * i] = 0u; T[2u * i + 1u] = 0x3c000000u; } return; }
    uint head = MODE6[m], sets = head >> 6 & 3u, wide = head >> 8 & 31u; bool deltas = (head >> 5 & 1u) != 0u; int e[12];
    for (uint k = 0u; k < 12u; k++) EP[k] = 0u;
    for (uint f = FIRST6[m]; f < FIRST6[m + 1u]; f++) {
        uint d = FIELD6[f], n = d >> 8 & 15u, v = bits(at, n); at += n;
        if ((d >> 12) != 0u) { uint r = 0u; for (uint k = 0u; k < n; k++) r |= (v >> k & 1u) << (n - 1u - k); v = r; }
        EP[(d & 3u) * 3u + (d >> 2 & 3u)] |= v << (d >> 4 & 15u);
    }
    uint part = sets == 2u ? bits(at, 5u) : 0u; if (sets == 2u) at += 5u;
    for (uint k = 0u; k < sets * 6u; k++) {
        uint c = k % 3u, n = k < 3u || !deltas ? wide : head >> (13u + 4u * c) & 15u;
        e[k] = sign || (deltas && k >= 3u) ? widen(EP[k], n) : int(EP[k]);
        if (deltas && k >= 3u) { uint v = uint(e[c] + e[k]) & ((1u << wide) - 1u); e[k] = sign ? widen(v, wide) : int(v); }
    }
    for (uint k = 0u; k < sets * 6u; k++) e[k] = full(e[k], wide, sign);
    for (uint i = 0u; i < 16u; i++) {
        uint s = sets == 2u ? SUBSET2[part] >> i & 1u : 0u, n = sets == 2u ? 3u : 4u, left = i == (s == 0u ? 0u : ANCHOR[part] & 15u) ? n - 1u : n, h[3];
        int w = int(weight(bits(at, left), n)); at += left;
        for (uint c = 0u; c < 3u; c++) {
            int v = (e[s * 6u + c] * (64 - w) + e[s * 6u + 3u + c] * w + 32) >> 6;
            h[c] = !sign ? uint(v * 31 >> 6) : v < 0 ? uint(-v * 31 >> 5) | 0x8000u : uint(v * 31 >> 5);
            if (h[c] == 0x8000u) h[c] = 0u;
        }
        T[2u * i] = h[0] | h[1] << 16; T[2u * i + 1u] = h[2] | 0x3c000000u;
    }
}
// kind: 1 BC1 without alpha, 2 BC1, 3 BC2, 4 BC3, 5 and 6 BC4 (6: signed), 7 and 8 BC5, 9 and 10 BC6H, 11 BC7
void decode(uint kind) {
    if (kind <= 2u) colours(0u, false, kind == 2u);
    else if (kind <= 4u) {
        colours(2u, true, false);
        for (uint i = 0u; i < 16u; i++) T[i] = (T[i] & 0xffffffu) | (kind == 3u ? bits(i * 4u, 4u) * 17u : channel(0u, i, false)) << 24;
    } else if (kind <= 6u) for (uint j = 0u; j < 4u; j++) T[j] = channel(0u, j * 4u, kind == 6u) | channel(0u, j * 4u + 1u, kind == 6u) << 8 | channel(0u, j * 4u + 2u, kind == 6u) << 16 | channel(0u, j * 4u + 3u, kind == 6u) << 24;
    else if (kind <= 8u) for (uint j = 0u; j < 8u; j++) T[j] = channel(0u, j * 2u, kind == 8u) | channel(2u, j * 2u, kind == 8u) << 8 | channel(0u, j * 2u + 1u, kind == 8u) << 16 | channel(2u, j * 2u + 1u, kind == 8u) << 24;
    else if (kind <= 10u) bc6(kind == 10u);
    else bc7();
}
