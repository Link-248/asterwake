/* Banana Native: libnxcpk, CRI CRILAYLA decompression for CRI CPK archives in C.
 * dm/gfx/tools/cpk.py loads it through ctypes (DM_CPK_LIB, or libnxcpk.so on Android,
 * where the APK's lib/ has it) and keeps the Python decoder for machines without it.
 *
 * Format: 'CRILAYLA', little-endian u32 unpacked tail size (usz), u32 compressed size (csz),
 * csz bytes of compressed bitstream, then 0x100 raw prefix bytes (dst[0..0xff]).
 * The bitstream is read backwards from src[0x10 + csz - 1] down to src[0x10], MSB first per byte,
 * and output is written backwards from dst[usz + 0xff] down to dst[0x100]:
 *   - bit 0: 8-bit literal byte written to dst[w--].
 *   - bit 1: 13-bit offset (+3, forward from w) and variable-length count (2, 3, 5 bits, then
 *     repeated 8-bit chunks while 255; +3) copied backwards from dst[w + back] to dst[w]. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline void refill(const uint8_t **pp, const uint8_t *base, uint64_t *buf, int *bits)
{
    const uint8_t *p = *pp;
    uint64_t b = *buf;
    int n = *bits;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (n <= 32 && p - base >= 4) {
        /* Reading bytes backwards, MSB-first: a little-endian 32-bit load at p - 4 puts
         * p[-1] in bits 31..24 down to p[-4] in bits 7..0, matching the exact bit order. */
        uint32_t v;
        memcpy(&v, p - 4, 4);
        p -= 4;
        b |= (uint64_t)v << (32 - n);
        n += 32;
    } else
#endif
    {
        while (n <= 56 && p > base) {
            p--;
            b |= (uint64_t)(*p) << (56 - n);
            n += 8;
        }
    }
    *pp = p;
    *buf = b;
    *bits = n;
}

__attribute__((visibility("default")))
int cpk_crilayla(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len)
{
    if (!src || !dst || src_len < 0x10 || memcmp(src, "CRILAYLA", 8) != 0) return -1;

    uint32_t usz = (uint32_t)src[8] | ((uint32_t)src[9] << 8)
                 | ((uint32_t)src[10] << 16) | ((uint32_t)src[11] << 24);
    uint32_t csz = (uint32_t)src[12] | ((uint32_t)src[13] << 8)
                 | ((uint32_t)src[14] << 16) | ((uint32_t)src[15] << 24);

    if ((size_t)csz > src_len - 0x10 || src_len - 0x10 - (size_t)csz < 0x100) return -2;
    if ((size_t)usz > SIZE_MAX - 0x100 || dst_len != (size_t)usz + 0x100) return -3;

    memcpy(dst, src + 0x10 + (size_t)csz, 0x100);
    if (usz == 0) return 0;

    const uint8_t *base = src + 0x10;
    const uint8_t *p = base + (size_t)csz;
    uint64_t buf = 0;
    int bits = 0;
    size_t w = dst_len - 1;

    while (w >= 0x100) {
        if (bits < 24) refill(&p, base, &buf, &bits);
        if ((buf >> 63) == 0) {
            if (bits < 9) return -4;
            dst[w--] = (uint8_t)(buf >> 55);
            buf <<= 9;
            bits -= 9;
        } else {
            if (bits < 16) return -4;
            size_t back = (size_t)((buf >> 50) & 0x1fffU) + 3;
            uint32_t v = (uint32_t)((buf >> 48) & 3U);
            buf <<= 16;
            bits -= 16;
            size_t ln = 3 + (size_t)v;
            size_t rem = w - 0x100 + 1;
            if (v == 3) {
                if (bits < 8) refill(&p, base, &buf, &bits);
                if (bits < 3) return -4;
                v = (uint32_t)(buf >> 61);
                buf <<= 3;
                bits -= 3;
                ln += (size_t)v;
                if (v == 7) {
                    if (bits < 5) return -4;
                    v = (uint32_t)(buf >> 59);
                    buf <<= 5;
                    bits -= 5;
                    ln += (size_t)v;
                    if (v == 31) {
                        for (;;) {
                            if (bits < 8) refill(&p, base, &buf, &bits);
                            if (bits < 8) return -4;
                            v = (uint32_t)(buf >> 56);
                            buf <<= 8;
                            bits -= 8;
                            ln += (size_t)v;
                            if (ln > rem) return -6;
                            if (v != 255) break;
                        }
                    }
                }
            }
            if (back >= dst_len - w) return -5;
            if (ln > rem) return -6;
            if (back >= ln) {
                if (ln <= 16) {
                    uint8_t *d = dst + w;
                    const uint8_t *s = d + back;
                    for (size_t i = 0; i < ln; i++) d[-(ptrdiff_t)i] = s[-(ptrdiff_t)i];
                } else {
                    memcpy(dst + w - ln + 1, dst + w + back - ln + 1, ln);
                }
                w -= ln;
            } else {
                uint8_t *d = dst + w;
                const uint8_t *s = d + back;
                size_t k = ln;
                while (k--) *d-- = *s--;
                w -= ln;
            }
        }
    }
    return 0;
}
