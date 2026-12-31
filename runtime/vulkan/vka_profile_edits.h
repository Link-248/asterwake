// Apply a validated optimization to an exact translation from the player's game.
// SED1's little-endian table is followed by word copies and optimizer literals.
// Bounds and both SHA-256 digests are checked before the caller adopts an output.
#ifndef VKA_PROFILE_EDITS_H
#define VKA_PROFILE_EDITS_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static inline uint32_t edit_u32(const uint8_t *p) {
    uint32_t v; memcpy(&v, p, sizeof v); return v;
}
typedef void (*vka_edit_digest)(const void *, size_t, uint8_t *);
static inline uint32_t *vka_profile_edit(const uint8_t *table, size_t table_size,
        const uint32_t *source, size_t bytes, size_t *result_size, vka_edit_digest hash) {
    const size_t entry_size = 80;
    if (table_size < 8 || memcmp(table, "SED1", 4) || (bytes & 3)) return NULL;
    uint32_t entries = edit_u32(table + 4);
    if (entries > (table_size - 8) / entry_size) return NULL;
    size_t payload = 8 + entries * entry_size;
    uint8_t input_hash[32]; int hashed = 0;
    for (size_t i = 0; i < entries; i++) {
        const uint8_t *r = table + 8 + i * entry_size;
        uint32_t in_size = edit_u32(r + 64);
        if (in_size > bytes) break;
        if (in_size != bytes) continue;
        if (!hashed) { hash(source, bytes, input_hash); hashed = 1; }
        if (memcmp(input_hash, r, 32)) continue;
        size_t total = edit_u32(r + 68), off = edit_u32(r + 72), len = edit_u32(r + 76);
        if (total < 20 || total > 16u*1024*1024 || (total & 3) || off > table_size-payload || len > table_size-payload-off) return NULL;
        uint32_t *out = malloc(total);
        if (!out) return NULL;
        const uint8_t *p = table + payload + off;
        size_t produced = 0;
        while (len >= 4) {
            uint32_t op = edit_u32(p); p += 4; len -= 4;
            uint32_t count = op & 0x7fffffffu;
            if (!count || count > total/4 - produced) goto bad;
            if (op >> 31) {
                if (len < 4) goto bad;
                uint32_t from = edit_u32(p); p += 4; len -= 4;
                if (from > bytes/4 || count > bytes/4 - from) goto bad;
                memcpy(out + produced, source + from, count * 4u);
            } else {
                if (count > len/4) goto bad;
                memcpy(out + produced, p, count * 4u);
                p += count * 4u; len -= count * 4u;
            }
            produced += count;
        }
        uint8_t digest[32];
        if (produced == total/4 && !len) {
            hash(out, total, digest);
            if (!memcmp(digest, r + 32, 32)) { *result_size = total; return out; }
        }
bad:
        free(out);
        return NULL;
    }
    return NULL;
}
#endif
