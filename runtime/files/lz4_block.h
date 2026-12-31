// An independent raw LZ4 block with a known output size. Both input and output must be consumed exactly.
#pragma once
#include <stdint.h>
#include <string.h>

// Strict mode enforces the standard block endings (last five bytes literals, last match starts at least
// twelve bytes before the end), as in the packer's decoder. Preserve the translator's looser NSO endings.
static inline int lz4_block_decode(const uint8_t *src, size_t src_sz, uint8_t *dst, size_t dst_sz, int strict) {
    size_t si = 0, di = 0;
    while (si < src_sz) {
        uint8_t tok = src[si++];
        size_t lit = tok >> 4;
        if (lit == 15) {
            uint8_t b;
            do { if (si >= src_sz) return -1; b = src[si++]; lit += b; } while (b == 255);
        }
        if (lit > src_sz - si || lit > dst_sz - di) return -1;
        memcpy(dst + di, src + si, lit);
        si += lit; di += lit;
        if (si == src_sz) return di == dst_sz && (!strict || lit >= 5 || lit == di) ? 0 : -1;
        if (src_sz - si < 2 || (strict && dst_sz - di < 12)) return -1;
        uint16_t off = (uint16_t)(src[si] | (src[si + 1] << 8));
        si += 2;
        if (off == 0 || off > di) return -1;
        size_t mlen = (tok & 0xFu) + 4;
        if ((tok & 0xFu) == 15) {
            uint8_t b;
            do { if (si >= src_sz) return -1; b = src[si++]; mlen += b; } while (b == 255);
        }
        if (mlen > dst_sz - di) return -1;
        for (size_t k = 0; k < mlen; k++) dst[di + k] = dst[di - off + k];
        di += mlen;
    }
    return !strict && di == dst_sz ? 0 : -1;
}
