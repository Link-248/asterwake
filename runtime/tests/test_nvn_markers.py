"""Android debug markers own readable labels and ignore missing game data."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

NVN = Path(__file__).resolve().parents[2] / 'runtime/nvn'
PROGRAM = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "gpu/nvn_obj.h"
static _Alignas(4096) char game[4096 + NVN_MARK_BYTES];
static _Alignas(8) uint8_t payload[sizeof(nvn_marker_id) + NVN_MARK_BYTES];
static size_t readable, copied, size;
static int reads, records;

static int plat_mem_read(uint64_t addr, void *dst, size_t len) {
    size_t off = addr - (uintptr_t)game;
    assert(len && len <= 4096 - (addr & 4095));
    reads++;
    if (off > readable || len > readable - off) return -1;
    memcpy(dst, game + off, len);
    copied += len;
    return 0;
}
static void *record(size_t n) {
    assert(n <= NVN_MARK_BYTES);
    records++;
    size = 16 + ((n + 7) & ~(size_t)7);
    memset(payload, 0, sizeof payload);
    return payload;
}
#define RECN(c, op, type, member, n) ((type *)record(n))
#define NVN(name, ret, ...) ret name(__VA_ARGS__)
#define NVN_NOPROTO NVN
static int modern, compute, fail_alloc;
#define dm_sdk_ounce() modern
#define report_compute(c) compute
#define malloc(n) (fail_alloc ? NULL : malloc(n))
%s
#undef malloc
static void check(uint32_t event, uint32_t domain) {
    nvn_marker_id id;
    assert(records == 1 && nvn_marker_read(payload, size, &id));
    assert(id.event == event && id.domain == domain);
    records = reads = copied = 0;
}
int main(void) {
    // Even an apparently valid address can be unreadable to the guest reader.
    nvnCommandBufferInsertDebugMarker(NULL, (uintptr_t)game, NULL);
    if (records) {
        fputs("recorded an unreadable label\n", stderr);
        return 1;
    }
    reads = 0;
    nvnCommandBufferInsertDebugMarker(NULL, 1, game);
    nvnCommandBufferPushDebugGroup(NULL, 4095, (const char *)2);
    nvnCommandBufferPushDebugGroupStatic(NULL, 17, NULL);
    assert(!reads && !records);
    nvnCommandBufferPopDebugGroup(NULL, 17);
    assert(!reads && size == 16);
    check(NVN_MARK_POP, 0);

    readable = 4096;
    memcpy(game + 4092, "gpu", 4);
    // The old plain Push takes a label in x1. The caller owes us no x2.
    nvnCommandBufferPushDebugGroup(NULL, (uintptr_t)(game + 4092), (const char *)2);
    if (records != 1 || memcmp(payload + sizeof(nvn_marker_id), "gpu", 4)) {
        fputs("lost the legacy Push label in x1\n", stderr);
        return 2;
    }
    check(NVN_MARK_PUSH, 0);
    nvnCommandBufferPushDebugGroupDynamic(NULL, 17, game + 4092);
    check(NVN_MARK_PUSH, 17);
    nvnCommandBufferInsertDebugMarker(NULL, (uintptr_t)(game + 4092), NULL);
    game[4095] = '!';
    assert(reads == 1 && !memcmp(payload + sizeof(nvn_marker_id), "gpu", 4));
    check(NVN_MARK_INSERT, 0);
    nvnCommandBufferPushDebugGroup(NULL, (uintptr_t)(game + 4092), NULL);
    assert(!records);  // no terminator before a missing page

    readable = sizeof game;
    memset(game, 'a', sizeof game);
    modern = 1;
    game[2] = 0;
    nvnCommandBufferPushDebugGroup(NULL, 17, game);
    check(NVN_MARK_PUSH, 17);
    compute = 1;
    nvnCommandBufferPopDebugGroup(NULL, 17);
    check(NVN_MARK_POP | NVN_MARK_COMPUTE, 17);
    nvnCommandBufferPushDebugGroup(NULL, 17, game);
    check(NVN_MARK_PUSH | NVN_MARK_COMPUTE, 17);
    game[2] = 'a';
    const size_t lengths[] = {1, 128, 129, 4097, NVN_MARK_BYTES};
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
        size_t n = lengths[i];
        char *s = game + 4095;
        copied = 0;
        s[n - 1] = 0;
        nvnCommandBufferInsertDebugMarker(NULL, 17, s);
        assert(copied <= NVN_MARK_BYTES && !memcmp(payload + sizeof(nvn_marker_id), s, n));
        check(NVN_MARK_INSERT | NVN_MARK_COMPUTE, 17);
        s[n - 1] = 'a';
    }
    fail_alloc = 1;
    game[128] = 0;
    nvnCommandBufferPushDebugGroup(NULL, 17, game);
    assert(!records);
    fail_alloc = 0;
    game[128] = 'a';
    copied = 0;
    nvnCommandBufferPushDebugGroup(NULL, 17, game);
    assert(!records && copied == NVN_MARK_BYTES);
    return 0;
}
"""


class DebugMarkers(unittest.TestCase):
    def test_game_labels(self):
        source = whole(NVN / "hle_nvn.c")

        def block(start, last):
            pos = source.index(start)
            end = source.index(last, pos)
            return source[pos:source.index("\n}", end) + 2] + "\n"

        part = block("static void record_marker(", "NVN_NOPROTO(nvnCommandBufferPopDebugGroupCompute,")
        part += block("NVN(nvnCommandBufferPushDebugGroupStatic,", "NVN_NOPROTO(nvnCommandBufferPopDebugGroup,")
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d) / "markers.c", Path(d) / "markers"
            c.write_text(PROGRAM.replace("%s", part))
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                            *INCLUDES, "-I", NVN, "-I", Path(__file__).resolve().parents[2] / 'runtime/gpu', c, "-o", exe], check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
