// Negative filter for piece_lengths.py. Never decode here. A possible directory,
// run or literal goes back to the same checked Python reader as on other hosts.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef __aarch64__
#include <arm_neon.h>

// Four bits per candidate, in file order.
static inline uint64_t lanes(uint8x16_t hit)
{
    return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(hit), 4)), 0);
}
#endif

static inline uint32_t word(const uint8_t *p)
{
    uint32_t n;
    memcpy(&n, p, 4);
    return n;
}

static int table(const uint8_t *d, size_t size, size_t pos, unsigned count, unsigned *left)
{
    size_t end = pos + count * 8;
    if (end >= size) return 0;
    while (count--) {
        if (!*left) return 1;
        --*left;
        uint32_t stored = word(d + pos);
        if (stored - 1 >= (24u << 20) || stored > size - end || word(d + pos + 4) - 1 >= (24u << 20)) return 0;
        end += stored;
        pos += 8;
    }
    return end == size;
}

static int chain(const uint8_t *d, size_t size, size_t pos, unsigned stride, unsigned offset, unsigned *left)
{
    while (pos + stride < size) {
        uint32_t stored = word(d + pos + offset);
        if (stored - 1 >= (4u << 20)) return 0;
        if (!*left) return 1;
        --*left;
        pos += stride + stored;
        if (pos == size) return 1;
    }
    return 0;
}

static int candidate(const uint8_t *d, size_t size, size_t i, uint32_t marker, unsigned *left)
{
    uint32_t n = word(d + i);
    if (n == marker) return 1;
    if (n - 1 >= (4u << 20)) return 0;
    if (n <= 3 && i + 4 < size && d[i + 4] == (uint8_t)marker) return 1; // cut in the literal
    if (n >= 2 && n <= 4096 && table(d, size, i + 4, n, left)) return 1;
    // i is the stored length. The expanded length can precede or follow it.
    size_t past = i + 4 + n;
    if (past == size || past + 4 == size) return 1;
    if (past + 4 >= size) return 0;
    return chain(d, size, past, 4, 0, left)
        || (i >= 4 && word(d + i - 4) - 1 < (24u << 20) && chain(d, size, past, 8, 4, left))
        || (word(d + i + 4) - 1 < (24u << 20) && chain(d, size, past + 4, 8, 0, left));
}

// Return positions of possible stored lengths, table counts and first literals.
// Any excess work or output leaves the whole check to the caller.
int nx_piece_lengths(const uint8_t *d, size_t size, size_t end, uint32_t marker,
                     uint32_t *starts, unsigned capacity)
{
    size_t i = 0;
    unsigned left = 262144, count = 0;
    if (end > size) end = size;
#ifdef __aarch64__
    // Inspect the high bytes of sixteen overlapping little-endian words.
    // Preserve the low and high bytes of the literal as another possible start.
    for (; i + 19 <= end; i += 16) {
        uint8x16_t a = vld1q_u8(d + i), b = vld1q_u8(d + i + 1);
        uint8x16_t c = vld1q_u8(d + i + 2), e = vld1q_u8(d + i + 3);
        uint8x16_t nonzero = vcgtq_u8(vorrq_u8(vorrq_u8(a, b), c), vdupq_n_u8(0));
        uint8x16_t small = vandq_u8(vceqzq_u8(e), vcleq_u8(c, vdupq_n_u8(64)));
        uint8x16_t literal = vandq_u8(vceqq_u8(a, vdupq_n_u8(marker)), vceqq_u8(e, vdupq_n_u8(marker >> 24)));
        uint8x16_t hit = vorrq_u8(vandq_u8(nonzero, small), literal);
        uint64_t bits = lanes(hit);
        while (bits) {
            unsigned lane = __builtin_ctzll(bits) / 4;
            if (candidate(d, size, i + lane, marker, &left)) {
                if (count >= capacity || !left) return -1;
                starts[count++] = i + lane;
            }
            bits &= ~(UINT64_C(15) << (lane * 4));
        }
    }
#endif
    for (; i + 4 <= end; ++i) {
        if (!candidate(d, size, i, marker, &left)) continue;
        if (count >= capacity || !left) return -1;
        starts[count++] = i;
    }
    return count;
}

// The exact GEN_STREAMS signatures in shader_generic.py. Count a frame where
// it starts, even if the remaining bytes are in the next search window.
// -2 means the output is full. Resume one byte after the last match.
// Older readers treat any negative result as a request for a portable scan.
static inline int frame(const uint8_t *p, size_t left)
{
    switch (*p) {
    case 0x28: return left >= 4 && word(p) == 0xfd2fb528; // zstd
    case 0x04: return left >= 4 && word(p) == 0x184d2204; // LZ4
    case 0x1f: return left >= 3 && p[1] == 0x8b && p[2] == 8; // gzip
    case 0x78: return left >= 2 && (p[1] == 1 || p[1] == 0x5e || p[1] == 0x9c || p[1] == 0xda); // zlib
    default: return 0;
    }
}

int nx_piece_frames(const uint8_t *d, size_t size, size_t i, size_t end, size_t *starts, unsigned capacity)
{
    unsigned count = 0;
    if (!capacity) return -1;
    if (end > size) end = size;
#ifdef __aarch64__
    for (; i + 16 <= end; i += 16) {
        uint8x16_t a = vld1q_u8(d + i);
        uint8x16_t first = vorrq_u8(vceqq_u8(a, vdupq_n_u8(0x28)), vceqq_u8(a, vdupq_n_u8(0x04)));
        uint8x16_t second = vorrq_u8(vceqq_u8(a, vdupq_n_u8(0x1f)), vceqq_u8(a, vdupq_n_u8(0x78)));
        uint64_t bits = lanes(vorrq_u8(first, second));
        while (bits) {
            unsigned lane = __builtin_ctzll(bits) / 4;
            size_t at = i + lane;
            if (frame(d + at, size - at)) {
                starts[count++] = at;
                if (count == capacity) return -2;
            }
            bits &= ~(UINT64_C(15) << (lane * 4));
        }
    }
#endif
    for (; i < end; ++i) {
        if (!frame(d + i, size - i)) continue;
        starts[count++] = i;
        if (count == capacity) return -2;
    }
    return count;
}
