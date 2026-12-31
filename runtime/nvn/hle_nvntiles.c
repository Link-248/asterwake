// Record a conservative map on the GPU timeline. Every tile is dirty, so a
// consumer may repeat work but cannot skip a changed tile. Leave pitch gaps alone.
#include "hle_nvn_parts.h"
#include "nvn_tiles.h"

typedef struct {
    uint64_t bytes, pitch, slice;
    unsigned rows, layers;
    uint8_t fill, last;
} tile_map;

// Validate the last destination before emitting even the first row. The device
// limits below also bound the pitch products (at most 31 + 14 + 11 bits).
static int tile_layout(const dirty_tile_t *p, tile_map *m) {
    NVNcopyRegion r = p->region;
    if (!p->output0 || r.width < 1 || r.width > 16384 || r.height < 1 || r.height > 16384 ||
        r.depth < 0 || r.depth > 2048 || !p->input2 || !p->input3 ||
        p->input2 > INT32_MAX || p->input3 > INT32_MAX ||
        p->output1 > INT32_MAX || p->output2 > INT32_MAX) return 0;

    unsigned columns = 1 + (r.width - 1) / p->input2;
    m->rows = 1 + (r.height - 1) / p->input3;
    m->layers = r.depth ? r.depth : 1;
    int bits = p->input0 & 1;
    m->bytes = bits ? (columns + 7) / 8 : columns;
    m->fill = bits ? 0xff : 1;
    m->last = bits && (columns & 7) ? (1u << (columns & 7)) - 1 : m->fill;
    m->pitch = p->output1 ? p->output1 : m->bytes;
    m->slice = p->output2 ? p->output2 : m->pitch * m->rows;
    uint64_t extent = (m->rows - 1) * m->pitch + m->bytes;
    if (m->pitch < m->bytes || (m->layers > 1 && m->slice < extent)) return 0;
    if (p->output0 > UINT64_MAX - (m->layers - 1) * m->slice - extent) return 0;

    // Coalesce only identical bytes. A partial bit byte belongs at each row end.
    if (m->bytes == 1) m->fill = m->last;
    if (m->fill == m->last && m->bytes == m->pitch) {
        m->bytes *= m->rows;
        m->rows = 1;
        if (m->slice == m->bytes) {
            m->bytes *= m->layers;
            m->layers = 1;
        }
    }
    return m->rows * m->layers <= 65536;    // bound recording even with sparse row pitches
}

// The recorder copies short updates immediately. Buffer fills need both the
// start and length aligned to four, and must never round up into a neighbour.
static void tile_edge(NVNcommandBuffer *c, uint64_t dst, unsigned n, uint8_t fill, uint8_t last) {
    uint8_t edge[16];
    memset(edge, fill, n);
    edge[n - 1] = last;
    h_nvnCommandBufferUpdateUniformBuffer(c, dst, n, 0, n, edge);
}

static void tile_bytes(NVNcommandBuffer *c, uint64_t dst, uint64_t n, uint8_t fill, uint8_t last) {
    if (n <= 16) {
        tile_edge(c, dst, n, fill, last);
        return;
    }
    unsigned head = -dst & 3;
    if (head) {
        tile_edge(c, dst, head, fill, fill);
        dst += head;
        n -= head;
    }
    uint64_t body = (n - (fill != last)) & ~UINT64_C(3);
    h_nvnCommandBufferClearBuffer(c, dst, body, 0x01010101u * fill);
    if (n > body) tile_edge(c, dst + body, n - body, fill, last);
}

NVN_NOPROTO(nvnCommandBufferComputeDirtyTileMapEx, void, NVNcommandBuffer *c, const dirty_tile_t *p) {
    static _Atomic int invalid, statistics, marked;
    tile_map m;
    if (!c || !p || !tile_layout(p, &m)) {
        if (!atomic_exchange(&invalid, 1)) LOG("[nvn] [RED] ComputeDirtyTileMap: invalid or excessive output range, no writes");
        return;
    }
    if (p->output3 && !atomic_exchange(&statistics, 1))
        LOG("[nvn] [RED] ComputeDirtyTileMapEx: optional statistics layout unknown, extra output untouched");
    if (!atomic_exchange(&marked, 1)) LOG("[nvn] ComputeDirtyTileMap: marking all tiles dirty");
    uint64_t start = p->output0;
    for (unsigned z = 0; z < m.layers; z++)
        for (unsigned y = 0; y < m.rows; y++)
            tile_bytes(c, start + z * m.slice + y * m.pitch, m.bytes, m.fill, m.last);
}

// The basic call uses 16 by 16 tiles, packed low bit first. The selector and
// texture handle cannot change an all-dirty result.
NVN_NOPROTO(nvnCommandBufferComputeDirtyTileMap, void, NVNcommandBuffer *c, const NVNtexture *t,
            NVNtextureHandle handle, const NVNcopyRegion *region, uint32_t select,
            NVNbufferAddress out, uint32_t pitch, uint32_t slice) {
    (void)handle;
    dirty_tile_t p = dirty_tile_defaults();
    p.texture = t;
    if (region) p.region = *region;
    p.input0 = 0x80000001u;
    p.input1 = select;
    p.output0 = out;
    p.output1 = pitch;
    p.output2 = slice;
    h_nvnCommandBufferComputeDirtyTileMapEx(c, &p);
}
