// Exercise the public parameter and command calls. Inspect exactly what the next copy would read.
#include <assert.h>
#include <stdio.h>
#include "gpu/nvn_protos.h"
#include "gpu/nvn_obj.h"
#include "nvn/nvn_tiles.h"

extern PFNNVNGENERICFUNCPTRPROC h_nvnDeviceGetProcAddress(const NVNdevice *, const char *);
#define LOOKUP(name) h_nvnDeviceGetProcAddress(NULL, name)
#define CMD(name) ((NVNT_nvnCommandBuffer##name)LOOKUP("nvnCommandBuffer" #name))
#define PARAM(name, ...) ((void (*)(dirty_tile_t *, ##__VA_ARGS__))LOOKUP("nvnDirtyTileMapParameters" #name))
typedef void (*compute_ex)(NVNcommandBuffer *, const dirty_tile_t *);
static const uint64_t base = 0x123400000000ull;
static _Alignas(8) uint8_t list[65536];
static uint8_t memory[2048], expected[sizeof memory];
static NVNcommandBuffer cb;
static int failures;

static void begin(void) {
    memset(memory, 0xDA, sizeof memory);
    memset(expected, 0xDA, sizeof expected);
    assert(CMD(Initialize)(&cb, NULL));
    cmd_t *cmd = (cmd_t *)&cb;
    cmd->cur = list;
    cmd->end = list + sizeof list;
    CMD(BeginRecording)(&cb);
}

static uint8_t *range(uint64_t addr, uint64_t n) {
    assert(addr >= base && n && n <= sizeof memory && addr - base <= sizeof memory - n);
    return memory + (addr - base);
}

static void consume(const uint8_t *p, op_hdr h) {
    if (h.op == OP_CLEAR_BUF) {
        p_clear_buf fill;
        assert(h.size == 8 + sizeof fill);
        memcpy(&fill, p + 8, sizeof fill);
        assert(((fill.addr | fill.size) & 3) == 0);
        uint8_t *dst = range(fill.addr, fill.size);
        for (size_t i = 0; i < fill.size; i += 4) memcpy(dst + i, &fill.value, 4);
    } else if (h.op == OP_UPDATE_UB) {
        uint64_t update[2];
        memcpy(update, p + 8, sizeof update);
        assert(h.size >= 24 && update[1] <= h.size - 24);
        memcpy(range(update[0], update[1]), p + 24, update[1]);
    } else {
        assert(h.op == OP_COPY_B2B && h.size == 32);
        uint64_t copy[3];
        memcpy(copy, p + 8, sizeof copy);
        memcpy(range(copy[1], copy[2]), range(copy[0], copy[2]), copy[2]);
    }
}

static void check(const char *name, int copy) {
    if (copy) {
        CMD(CopyBufferToBuffer)(&cb, base, base + 1024, 1024, 0);
        memcpy(expected + 1024, expected, 1024);
    }
    const uint8_t *p = (const uint8_t *)CMD(EndRecording)(&cb);
    assert(p == list);
    while (1) {
        op_hdr h;
        assert(p <= list + sizeof list - sizeof h);
        memcpy(&h, p, sizeof h);
        assert(h.size >= 8 && !(h.size & 7) && h.size <= list + sizeof list - p);
        if (h.op == OP_END) break;
        consume(p, h);
        p += h.size;
    }
    for (size_t i = 0; i < sizeof memory; i++) if (memory[i] != expected[i]) {
        fprintf(stderr, "%s byte %zu: expected %02x, got %02x\n", name, i, expected[i], memory[i]);
        failures++;
        break;
    }
    CMD(Finalize)(&cb);
}

static void record(NVNcopyRegion region, unsigned flags, unsigned tw, unsigned th, uint64_t out,
                   unsigned row, unsigned slice, uint64_t stats) {
    _Alignas(8) dirty_tile_t p[1];
    PARAM(SetDefaults)(p);
    PARAM(SetTexture, const NVNtexture *, const NVNtextureView *, const NVNcopyRegion *)(p, NULL, NULL, &region);
    if (tw || th || flags)
        PARAM(SetInputs, unsigned, unsigned, unsigned, unsigned)(p, flags, 0, tw, th);
    PARAM(SetOutputs, uint64_t, unsigned, unsigned, uint64_t)(p, out, row, slice, stats);
    ((compute_ex)LOOKUP("nvnCommandBufferComputeDirtyTileMapEx"))(&cb, p);
    memset(p, 0xCC, sizeof p);
}

static void exact_rows(void) {
    NVNcopyRegion r = {7, 5, 0, 33, 17, 1};
    begin();
    record(r, 0, 0, 0, base + 7, 0, 0, 0);
    memset(expected + 7, 1, 6);
    check("tight bytes", 1);
    begin();
    record(r, 1, 16, 16, base + 8, 0, 0, 0);
    expected[8] = expected[9] = 7;
    check("tight bits", 1);
    begin();
    record(r, 0x80000001u, 16, 16, base + 11, 0, 0, 0);
    expected[11] = expected[12] = 7;
    check("packed flag with high bit set", 1);
    r.depth = 3;
    begin();
    record(r, 0, 16, 16, base + 8, 7, 19, 0);
    record(r, 1, 16, 16, base + 72, 8, 23, base + 512);
    for (unsigned z = 0; z < 3; z++) {
        memset(expected + 8 + z * 19, 1, 3);
        memset(expected + 15 + z * 19, 1, 3);
        expected[72 + z * 23] = expected[80 + z * 23] = 7;
    }
    check("layers, row and slice gaps, reserved statistics", 1);
    begin();
    record((NVNcopyRegion){0, 0, 0, 257, 9, 1}, 1, 8, 8, base + 8, 9, 0, 0);
    memset(expected + 8, 255, 4);
    memset(expected + 17, 255, 4);
    expected[12] = expected[21] = 1;
    check("full and partial bit words", 1);
    begin();
    record((NVNcopyRegion){0, 0, 0, 512, 1, 1}, 0, 1, 1, base + 16, 0, 0, 0);
    memset(expected + 16, 1, 512);
    check("aligned byte run", 1);
    begin();
    record((NVNcopyRegion){0, 0, 0, 144, 2, 2}, 0, 1, 1, base + 3, 150, 300, 0);
    for (int i = 0; i < 4; i++) memset(expected + 3 + 150 * i, 1, 144);
    check("unaligned long rows", 1);
    begin();
    record((NVNcopyRegion){0, 0, 0, 128, 33, 2}, 1, 16, 16, base + 5, 7, 0, 0);
    for (unsigned i = 0; i < 6; i++) expected[5 + 7 * i] = 255;
    check("whole bit bytes and default slice stride", 1);
}

// Construct each expected map one tile at a time across byte, word and alignment boundaries.
static void vary_layout(void) {
    for (unsigned bits = 0; bits <= 1; bits++) {
        for (unsigned x = 1; x <= (bits ? 320 : 40); x++) {
            for (unsigned a = 0; a < 4; a++) {
                begin();
                unsigned start = 8 + a, row = bits ? (x + 7) / 8 : x, gap = (x + a) % 5;
                unsigned stride = row + gap, slice = stride * 3 + a;
                record((NVNcopyRegion){0, 0, 0, x * 7 - 2, 11, 2}, bits, 7, 5, base + start, stride, slice, 0);
                for (int z = 0; z < 2; z++) for (int y = 0; y < 3; y++) {
                    uint8_t *p = expected + start + z * slice + y * stride;
                    memset(p, 0, row);
                    for (unsigned i = 0; i < x; i++) {
                        if (bits) p[i / 8] |= 1u << (i % 8);
                        else p[i] = 1;
                    }
                }
                check("tile sweep", 1);
                if (failures) return;
            }
        }
    }
}

static void invalid(void) {
    NVNcopyRegion r = {0, 0, 0, 33, 17, 2};
    begin();
    record(r, 0, 0, 0, base + 1, 2, 0, 0);
    record(r, 1, 16, 16, base + 4, 4, 4, 0);
    record(r, 0, 0, 0, UINT64_MAX - 10, 0, 0, 0);
    record(r, 0, 0, 0, 0, 0, 0, base + 512);
    record(r, 0, 8, 0, base + 8, 4, 0, 0);
    record(r, 0, 16, 16, base + 44, 4, 6, 0);
    record(r, 1, 0, 16, base + 48, 0, 0, 0);
    record(r, 1, UINT32_MAX, 16, base + 48, 0, 0, 0);
    record(r, 1, 16, 16, base + 48, UINT32_MAX, 0, 0);
    record(r, 1, 16, 16, base + 48, 0, UINT32_MAX, 0);
    record((NVNcopyRegion){0, 0, 0, 33, 17, -1}, 0, 16, 16, base + 48, 0, 0, 0);
    record((NVNcopyRegion){0, 0, 0, 1, 16384, 2048}, 0, 1, 1, base + 48, 8, 0, 0);
    record((NVNcopyRegion){0, 0, 0, 0, 17, 1}, 0, 16, 16, base + 48, 0, 0, 0);
    record((NVNcopyRegion){0, 0, 0, 17, 0, 1}, 0, 16, 16, base + 48, 0, 0, 0);
    record((NVNcopyRegion){0, 0, 0, 33, 17, 2049}, 1, 16, 16, base + 48, 0, 0, 0);
    ((compute_ex)LOOKUP("nvnCommandBufferComputeDirtyTileMapEx"))(&cb, NULL);
    r.width = -1;
    record(r, 0, 0, 0, base + 16, 0, 0, 0);
    r.width = r.height = r.depth = INT32_MAX;
    record(r, 0, 1, 1, base + 32, 0, 0, 0);
    check("invalid shapes and addresses leave no writes", 0);
}

typedef void (*compute_basic)(NVNcommandBuffer *, const NVNtexture *, NVNtextureHandle, const NVNcopyRegion *,
                              uint32_t, NVNbufferAddress, uint32_t, uint32_t);
static void basic(void) {
    compute_basic map = (compute_basic)LOOKUP("nvnCommandBufferComputeDirtyTileMap");
    NVNcopyRegion r = {3, 1, 0, 33, 17, 1};
    begin();
    map(&cb, NULL, 0, &r, 0, base + 63, 0, 0);
    expected[63] = expected[64] = 7;
    check("basic tight packed bits", 1);
    r.width = 129;
    r.depth = 2;
    begin();
    map(&cb, NULL, 0x123400005678ULL, &r, 3, base + 9, 5, 12);
    for (int z = 0; z < 2; z++) for (int y = 0; y < 2; y++) {
        expected[9 + z * 12 + y * 5] = 255;
        expected[10 + z * 12 + y * 5] = 1;
    }
    check("basic pitched packed bits", 1);
    begin();
    map(&cb, NULL, 0, &r, 0, base + 8, UINT32_MAX, 0);
    map(&cb, NULL, 0, &r, 0, base + 8, 0, UINT32_MAX);
    map(&cb, NULL, 0, NULL, 0, base + 8, 0, 0);
    check("basic invalid range", 0);
}

// A second begin without an end: the handle is the first command after it, whether the first recording held commands or not
static void begun_twice(void) {
    begin();
    CMD(BeginRecording)(&cb);
    CMD(CopyBufferToBuffer)(&cb, base, base + 1024, 1024, 0);
    const uint8_t *second = ((cmd_t *)&cb)->cur;
    CMD(BeginRecording)(&cb);
    CMD(CopyBufferToBuffer)(&cb, base, base + 512, 256, 0);
    assert(second > list && (const uint8_t *)CMD(EndRecording)(&cb) == second);
}

int main(void) {
    exact_rows();
    begun_twice();
    basic();
    invalid();
    if (!failures) vary_layout();
    printf("dirty tile recording: %d failures\n", failures);
    return !!failures;
}
