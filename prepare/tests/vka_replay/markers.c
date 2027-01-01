#include "fixture.h"
#include "hle_nvn_parts.h"
static int modern, fail_alloc;
int dm_sdk_ounce(void) { return modern; }
#define malloc(n) (fail_alloc ? NULL : malloc(n))
#include "hle_nvndlss.c"
#undef malloc
static NVNcommandBuffer command;
static _Alignas(4096) char game[4096 + NVN_MARK_BYTES];
static _Alignas(8) uint8_t payload[sizeof(nvn_marker_id) + NVN_MARK_BYTES];
static size_t readable, copied, size;
static int reads, records;

int plat_mem_read(uint64_t addr, void *dst, size_t len) {
    size_t off = addr - (uintptr_t)game;
    assert(len && len <= 4096 - (addr & 4095));
    reads++;
    if (off > readable || len > readable - off) return -1;
    memcpy(dst, game + off, len);
    copied += len;
    return 0;
}
void *rec(NVNcommandBuffer *c, uint32_t op, size_t bytes) {
    assert(op == OP_ENGINE_MARKER);
    size_t n = bytes - offsetof(p_engine_marker, label);
    assert(n <= NVN_MARK_BYTES);
    records++;
    size = 16 + ((n + 7) & ~(size_t)7);
    memset(payload, 0, sizeof payload);
    return payload;
}
static void check(uint32_t event, uint32_t domain) {
    nvn_marker_id id;
    assert(records == 1 && nvn_marker_read(payload, size, &id));
    assert(id.event == event && id.domain == domain);
    records = reads = copied = 0;
}
#include <limits.h>
int main(int argc, char **argv) {
    if (argc > 1) {
        const int widths[] = {1, 2, 3, 65, 1921, INT_MAX-1, INT_MAX};
        for (int d=1; d<=3; ++d) {
            for (size_t i=0; i<sizeof widths / sizeof *widths; ++i) {
                int w=widths[i];
                assert(dlss_ceil_div(w,d) == w/d + (w%d != 0));
            }
        }
        const uint32_t met[] = {0, 8, 0x48, 0x42, 0xa, 0x4a, 2, 3, 0x6b};   // Red Dead Redemption's, PRAGMATA's, Fire Emblem Fortune's Weave's
        for (size_t i = 0; i < sizeof met / sizeof *met; ++i) assert(!dlss_unmet(met[i]));
        const uint32_t unmet[] = {4, 6, 0x46, 0x12, 0x82, 0x80};
        for (size_t i = 0; i < sizeof unmet / sizeof *unmet; ++i) assert(dlss_unmet(unmet[i]));
        return 0;
    }
    // Even an apparently valid address can be unreadable to the guest reader.
    h_nvnCommandBufferInsertDebugMarker(&command, (uintptr_t)game, NULL);
    if (records) {
        fputs("recorded an unreadable label\n", stderr);
        return 1;
    }
    reads = 0;
    h_nvnCommandBufferInsertDebugMarker(&command, 1, game);
    h_nvnCommandBufferPushDebugGroup(&command, 4095, (const char *)2);
    h_nvnCommandBufferPushDebugGroupStatic(&command, 17, NULL);
    assert(!reads && !records);
    h_nvnCommandBufferPopDebugGroup(&command, 17);
    assert(!reads && size == 16);
    check(NVN_MARK_POP, 0);

    readable = 4096;
    memcpy(game + 4092, "gpu", 4);
    // The old plain Push takes a label in x1. The caller owes us no x2.
    h_nvnCommandBufferPushDebugGroup(&command, (uintptr_t)(game + 4092), (const char *)2);
    if (records != 1 || memcmp(payload + sizeof(nvn_marker_id), "gpu", 4)) {
        fputs("lost the legacy Push label in x1\n", stderr);
        return 2;
    }
    check(NVN_MARK_PUSH, 0);
    h_nvnCommandBufferPushDebugGroupDynamic(&command, 17, game + 4092);
    check(NVN_MARK_PUSH, 17);
    h_nvnCommandBufferInsertDebugMarker(&command, (uintptr_t)(game + 4092), NULL);
    game[4095] = '!';
    assert(reads == 1 && !memcmp(payload + sizeof(nvn_marker_id), "gpu", 4));
    check(NVN_MARK_INSERT, 0);
    h_nvnCommandBufferPushDebugGroup(&command, (uintptr_t)(game + 4092), NULL);
    assert(!records);  // no terminator before a missing page

    readable = sizeof game;
    memset(game, 'a', sizeof game);
    modern = 1;
    game[2] = 0;
    h_nvnCommandBufferPushDebugGroup(&command, 17, game);
    check(NVN_MARK_PUSH, 17);
    CB(&command)->recording_mode = 1;
    h_nvnCommandBufferPopDebugGroup(&command, 17);
    check(NVN_MARK_POP | NVN_MARK_COMPUTE, 17);
    h_nvnCommandBufferPushDebugGroup(&command, 17, game);
    check(NVN_MARK_PUSH | NVN_MARK_COMPUTE, 17);
    game[2] = 'a';
    const size_t lengths[] = {1, 128, 129, 4097, NVN_MARK_BYTES};
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
        size_t n = lengths[i];
        char *s = game + 4095;
        copied = 0;
        s[n - 1] = 0;
        h_nvnCommandBufferInsertDebugMarker(&command, 17, s);
        assert(copied <= NVN_MARK_BYTES && !memcmp(payload + sizeof(nvn_marker_id), s, n));
        check(NVN_MARK_INSERT | NVN_MARK_COMPUTE, 17);
        s[n - 1] = 'a';
    }
    fail_alloc = 1;
    game[128] = 0;
    h_nvnCommandBufferPushDebugGroup(&command, 17, game);
    assert(!records);
    fail_alloc = 0;
    game[128] = 'a';
    copied = 0;
    h_nvnCommandBufferPushDebugGroup(&command, 17, game);
    assert(!records && copied == NVN_MARK_BYTES);
    return 0;
}
