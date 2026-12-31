// AES-256 ECB and the shader table search for uepak.py on Android. Build for AArch64 with -march=armv8-a+crypto.
#include <arm_neon.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef __ANDROID__
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static void expand_key(uint8_t expanded[240], const uint8_t key[32]) {
    memcpy(expanded, key, 32);
    uint8_t rcon = 1;
    for (size_t word = 8; word < 60; word++) {
        uint8_t temp[4];
        memcpy(temp, expanded + (word - 1) * 4, 4);
        if (word % 8 == 0) {
            uint8_t first = temp[0];
            temp[0] = sbox[temp[1]] ^ rcon;
            temp[1] = sbox[temp[2]];
            temp[2] = sbox[temp[3]];
            temp[3] = sbox[first];
            rcon = (rcon << 1) ^ ((rcon >> 7) * 0x1b);
        } else if (word % 8 == 4) {
            for (size_t i = 0; i < 4; i++) temp[i] = sbox[temp[i]];
        }
        for (size_t i = 0; i < 4; i++) expanded[word * 4 + i] = expanded[(word - 8) * 4 + i] ^ temp[i];
    }
}

// Return the number of bytes written, or zero for invalid length or unavailable AES instructions.
size_t nx_aes256_ecb_decrypt(const uint8_t key[32], const uint8_t *in, uint8_t *out, size_t n) {
    if (n == 0 || n % 16 != 0) return 0;
#ifdef __ANDROID__
    if (!(getauxval(AT_HWCAP) & HWCAP_AES)) return 0;
#endif
    uint8_t expanded[240];
    expand_key(expanded, key);

    // Equivalent inverse cipher: use the round keys in reverse, with InvMixColumns on the inner keys.
    uint8x16_t round_key[15];
    round_key[0] = vld1q_u8(expanded + 224);
    for (size_t round = 1; round < 14; round++)
        round_key[round] = vaesimcq_u8(vld1q_u8(expanded + (14 - round) * 16));
    round_key[14] = vld1q_u8(expanded);

    for (size_t offset = 0; offset < n; offset += 16) {
        uint8x16_t block = vld1q_u8(in + offset);
        for (size_t round = 0; round < 13; round++)
            block = vaesimcq_u8(vaesdq_u8(block, round_key[round]));
        block = veorq_u8(vaesdq_u8(block, round_key[13]), round_key[14]);
        vst1q_u8(out + offset, block);
    }
    return n;
}

static inline uint32_t le32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

// uepak.py's SHADER_COUNT and the tests shader_map_entries makes right behind it: the first p in [pos, n) that is the top byte of a table's second count, or -1.
// start: where the search began (the first count is not before it). The caller starts at least 27 bytes into the data, so the 12 bytes up to p exist.
int64_t nx_shader_count(const uint8_t *d, int64_t n, int64_t pos, int64_t start) {
    if (pos < 27 || start < 0) return -1;
    const uint8x16_t sixteen = vdupq_n_u8(0x10);
    for (int64_t at = pos; at + 4 < n; at += 16) {
        uint32_t want = 0xffff;
        if (at + 20 <= n) {   // 16 places at once: a zero with 0..0x10 before it and four bytes behind it
            uint8x16_t hit = vandq_u8(vceqzq_u8(vld1q_u8(d + at)), vandq_u8(vcleq_u8(vld1q_u8(d + at - 1), sixteen), vcleq_u8(vld1q_u8(d + at + 4), sixteen)));
            uint8x16_t before = vorrq_u8(vld1q_u8(d + at - 1), vorrq_u8(vld1q_u8(d + at - 2), vld1q_u8(d + at - 3)));   // neither number is zero: most of a file's zeros end here
            uint8x16_t behind = vorrq_u8(vorrq_u8(vld1q_u8(d + at + 1), vld1q_u8(d + at + 2)), vorrq_u8(vld1q_u8(d + at + 3), vld1q_u8(d + at + 4)));
            hit = vandq_u8(hit, vandq_u8(vtstq_u8(before, before), vtstq_u8(behind, behind)));
            uint64_t bits = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(hit), 4)), 0);
            if (!bits) continue;
            bits &= 0x1111111111111111ull;
            want = 0;
            for (; bits; bits &= bits - 1) want |= 1u << (__builtin_ctzll(bits) >> 2);
        }
        for (; want; want &= want - 1) {
            int64_t p = at + __builtin_ctz(want);
            if (p + 4 >= n) break;
            if (d[p] || d[p - 1] > 0x10 || d[p + 4] > 0x10) continue;
            uint32_t count = le32(d + p - 3);
            if (!count || count > 1u << 20 || !le32(d + p + 1)) continue;
            const uint8_t *b = d + p - 11;
            if (!(b[2] | b[3] | b[6] | b[7]) || !(b[1] | b[2] | b[5] | b[6]) || !(b[0] | b[1] | b[4] | b[5]) || !(b[0] | b[3] | b[4] | b[7])) continue;
            int64_t first = p - 3 - 20 * (int64_t)count - 4;
            if (first >= start && le32(d + first) == count) return p;
        }
    }
    return -1;
}
