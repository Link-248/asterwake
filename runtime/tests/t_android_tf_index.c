// The scan widens in place, so exercise the same packed input the replay reads.
#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_tf_index.h"

static void check_order(unsigned width, uint32_t start, int32_t base) {
    const uint32_t src[] = {start + 2, start, start + 2, start + 1, start, start + 1, 0};
    uint32_t indices[7];
    for (unsigned i = 0; i < 7; i++) memcpy((uint8_t *)indices + i * width, &src[i], width);
    tf_index_range r = tf_scan_indices(indices, width, 7, 3, base, 0, 0);
    assert(r.first == start + (uint32_t)base && r.range == 3 && r.count == 7 && r.per == 6);
    assert(!memcmp(indices, src, sizeof src));
    const unsigned slots[] = {2, 0, 2, 1, 0, 1, 5, 3, 5, 4, 3, 4};
    for (unsigned i = 0; i < 12; i++) {
        assert(tf_gather_slot(i / r.per, (uint32_t)r.range, indices[i % r.per],
                              (uint32_t)base, r.first) == slots[i]);
    }
}

static void check_geometry(void) {
    // Includes a culled input, an incomplete strip and an EndPrimitive
    // between two strips of one invocation. The second strip starts at
    // ordinal zero and alternates winding independently of the first.
    assert(tf_gs_inputs(8, 3, 0) == 2 && tf_gs_inputs(8, 3, 1) == 6);
    assert(tf_gs_inputs(1, 2, 1) == 0 && tf_gs_inputs(8, 2, 1) == 7);
    const unsigned n[] = {0, 4, 2, 7};
    const unsigned tags[][8] = {{0}, {0,1,2,3}, {0,1}, {0,1,0,1,2,3,4}};
    const unsigned triangles[] = {8,9,10, 10,9,11, 26,27,28, 28,27,29, 28,29,30};
    const unsigned lines[] = {8,9,9,10,10,11, 16,17, 24,25,26,27,27,28,28,29,29,30};
    const unsigned points[] = {8,9,10,11,16,17,24,25,26,27,28,29,30};
    const unsigned *order[] = {points, lines, triangles};
    const unsigned totals[] = {13,18,15};
    for (unsigned arity = 1; arity <= 3; arity++) {
        for (unsigned room = 0; room <= 24; room++) {
            unsigned limit = tf_whole(tf_room(8 + room * 12 + 3, 8, 12), arity);
            unsigned cursor = 0, out[32];
            memset(out, 0xff, sizeof out);
            for (unsigned id = 0; id < 4; id++) {
                unsigned count = 0;
                for (unsigned e = 0; e < n[id]; e++) count += tf_strip_add(tags[id][e], arity);
                unsigned end = tf_gs_next(cursor, count, limit);
                for (unsigned e = 0; e < n[id] && cursor < end; e++) {
                    if (!tf_strip_add(tags[id][e], arity)) continue;
                    for (unsigned c = 0; c < arity; c++)
                        out[cursor++] = tf_strip_vertex(tf_gs_slot(id, 8, e), tags[id][e], arity, c);
                }
                assert(cursor == end);
            }
            unsigned expected = totals[arity-1] < limit ? totals[arity-1] : limit;
            assert(cursor == expected && out[cursor] == UINT32_MAX);
            assert(!memcmp(out, order[arity-1], cursor * sizeof *out));
        }
    }
}

int main(void) {
    check_order(1, 17, -18);                 // effective indices straddle zero
    check_order(2, 0xfe00, 27);
    check_order(4, UINT32_MAX - 2, 7);       // base addition wraps like VertexIndex
    uint32_t indices[10];
    const uint8_t runs[] = {2, 8, 7, 99, 255, 3, 4, 5, 255, 9};
    memcpy(indices, runs, sizeof runs);
    tf_index_range r = tf_scan_indices(indices, 1, 10, 3, -2, 1, 0xff);
    assert(r.first == 0 && r.range == 7 && r.per == 6 && r.count == 7 && r.max_index == 9);
    assert(!memcmp(indices, (uint32_t[]){2, 8, 7, 3, 4, 5, 9}, 7 * sizeof *indices));
    const uint8_t wide_restart[] = {0, 255, 1};
    memcpy(indices, wide_restart, sizeof wide_restart);
    r = tf_scan_indices(indices, 1, 3, 3, 0, 1, 0x100);
    assert(r.first == 0 && r.range == 256 && r.per == 3 && r.count == 3);
    assert(!memcmp(indices, (uint32_t[]){0, 255, 1}, 3 * sizeof *indices));
    uint32_t tail[] = {0, 0, 0, 0x01000000};
    r = tf_scan_indices(tail, 4, 4, 3, 0, 0, 0);
    assert(r.range == 1 && r.per == 3 && r.count == 4 && r.max_index == 0x01000000);
    uint32_t sparse[] = {UINT32_MAX, 0};
    r = tf_scan_indices(sparse, 4, 2, 1, 0, 0, 0);
    assert(r.first == 0 && r.range == UINT64_C(1) << 32);
    uint32_t empty[] = {1, UINT32_MAX, 2};
    r = tf_scan_indices(empty, 4, 3, 2, 0, 1, UINT32_MAX);
    assert(!r.range && !r.per);

    // The second stream has room for five more records after resume. It caps
    // both streams at five points, four line vertices, or one whole triangle.
    assert(tf_room(184, 40, 16) == 9);
    uint32_t room = tf_room(64, 20, 8);
    assert(room == 5 && tf_whole(room, 1) == 5 && tf_whole(room, 2) == 4 && tf_whole(room, 3) == 3);
    assert(tf_whole(tf_room(31, 16, 8), 2) == 0);
    assert(tf_room(32, 32, 4) == 0 && tf_room(32, UINT32_MAX, 4) == 0);
    check_geometry();
    puts("indexed and geometry transform feedback arithmetic passed");
}
