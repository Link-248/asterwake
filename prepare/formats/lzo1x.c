/* One raw LZO1X stream per UE3 block. A low opcode changes meaning with
 * the number of literals between matches, including the initial run. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Zero length field: each intervening zero adds 255, then a nonzero byte
 * adds the rest. A zero result means the field did not fit. */
static size_t extended(const uint8_t *src, size_t size, size_t *at, size_t length)
{
    while (*at < size && length <= SIZE_MAX - 255) {
        unsigned next = src[(*at)++];
        if (next) return length + next;
        length += 255;
    }
    return 0;
}

/* The source can run into the match itself. Each copy doubles the prefix
 * available for the next one, without reading ahead of the output. */
static void expand(uint8_t *out, size_t distance, size_t length)
{
    const uint8_t *start = out - distance;
    if (distance == 1) {
        memset(out, *start, length);
        return;
    }
    while (length > distance) {
        memcpy(out, start, distance);
        out += distance;
        length -= distance;
        distance *= 2;
    }
    memcpy(out, start, length);
}

__attribute__((visibility("default")))
int nx_lzo1x(const uint8_t *src, size_t size, uint8_t *dst, size_t capacity)
{
    if (!src || !dst) return 0;
    size_t i = 0, written = 0, literals = 0;
    while (i < size) {
        unsigned token = src[i++];
        if (i == 1 && token > 17) {
            literals = token - 17;
        } else if (token < 16 && !literals) {
            literals = token ? token + 3 : extended(src, size, &i, 18);
            if (!literals) return 0;
        } else {
            size_t length, distance;
            if (token < 16 || token >= 64) {
                if (i == size) return 0;
                if (token < 16) {
                    /* M1 after 1..3 literals, a three-byte far match after a run. */
                    length = literals < 4 ? 2 : 3;
                    distance = (literals < 4 ? 1 : 2049) + (token >> 2) + 4u * src[i++];
                } else { /* M2 */
                    length = 1 + (token >> 5);
                    distance = 1 + ((token >> 2) & 7) + 8u * src[i++];
                }
                literals = token & 3;
            } else { /* M3 and M4 store the trailing count in the distance word. */
                unsigned mask = token >= 32 ? 31 : 7;
                length = token & mask;
                length = length ? length + 2 : extended(src, size, &i, mask + 2);
                if (!length || size - i < 2) return 0;
                unsigned word = src[i] | ((unsigned)src[i + 1] << 8);
                i += 2;
                literals = word & 3;
                distance = word >> 2;
                if (token >= 32) {
                    distance++;
                } else {
                    if (!(token & 8) && !distance)
                        return token == 0x11 && !word && i == size && written == capacity;
                    distance += (token & 8) ? 32768 : 16384;
                }
            }
            if (distance > written || length > capacity - written) return 0;
            expand(dst + written, distance, length);
            written += length;
        }
        if (literals > size - i || literals > capacity - written) return 0;
        if (literals) {
            memcpy(dst + written, src + i, literals);
            written += literals;
            i += literals;
        }
    }
    return 0; /* no end marker */
}
