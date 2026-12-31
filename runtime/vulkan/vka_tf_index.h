// Arithmetic shared by the indexed feedback gather and its host test. The vertex
// shader subtracts FIRST from the bit pattern of VertexIndex, so a negative base
// vertex (including a range crossing zero) needs only unsigned arithmetic here.
#ifndef VKA_TF_INDEX_H
#define VKA_TF_INDEX_H
#define TF_HEADER_WORDS 29u
#ifdef TF_GLSL
#define TF_FN uint
#define TF_U uint
#else
#include <stdint.h>
#include <string.h>
#define TF_FN static inline uint32_t
#define TF_U uint32_t
#endif

TF_FN tf_gather_slot(TF_U instance, TF_U range, TF_U index, TF_U base, TF_U first) {
    return instance * range + (index + base - first);
}
TF_FN tf_whole(TF_U count, TF_U primitive) {
    return count - count % primitive;
}
TF_FN tf_room(TF_U capacity, TF_U offset, TF_U stride) {
    return offset < capacity ? (capacity - offset) / stride : 0u;
}

#ifndef TF_GLSL
static inline uint32_t tf_gs_inputs(uint32_t vertices, uint32_t width, int strip) {
    if (vertices < width) return 0;
    return strip ? vertices - width + 1u : vertices / width;
}
#endif

// Raw emits occupy a fixed run per input primitive. The geometry invocation
// resets the ordinal on EndPrimitive, so a new strip starts with fresh winding.
TF_FN tf_gs_slot(TF_U input_id, TF_U max_vertices, TF_U emit_index) {
    return input_id * max_vertices + emit_index;
}
TF_FN tf_strip_add(TF_U ordinal, TF_U primitive) {
    return ordinal + 1u >= primitive ? primitive : 0u;
}
TF_FN tf_strip_vertex(TF_U last, TF_U ordinal, TF_U primitive, TF_U corner) {
    if (primitive == 3u && (ordinal & 1u) != 0u && corner < 2u) corner = 1u - corner;
    return last + 1u - primitive + corner;
}
// All three arguments are in records and the limit is already a whole number
// of output primitives. Each input takes the interval [cursor, next).
TF_FN tf_gs_next(TF_U cursor, TF_U count, TF_U limit) {
    return count < limit - cursor ? cursor + count : limit;
}

#ifndef TF_GLSL
// Expand unaligned NVN indices once. Only complete primitives determine the range:
// a driver may omit the vertex invocations for a trailing incomplete primitive.
typedef struct { uint32_t first, count, per, max_index; uint64_t range; } tf_index_range;
static inline tf_index_range tf_scan_indices(uint32_t *indices, unsigned width, uint32_t count, uint32_t primitive,
                                            int32_t base, int restart, uint32_t restart_index) {
    const uint8_t *raw = (const uint8_t *)indices;
    // Expand back to front in the allocation which received the guest bytes.
    for (uint32_t i = count; i-- > 0;) {
        uint32_t x = 0;
        memcpy(&x, raw + (size_t)i * width, width);   // the Android host and the guest are little endian
        indices[i] = x;
    }
    if (restart) {
        // Vulkan list restart is disabled. A restart ends the current list
        // before its next whole primitive; compact the runs in guest order.
        uint32_t kept = 0;
        for (uint32_t i = 0; i < count; i++) {
            if (indices[i] == restart_index) kept = tf_whole(kept, primitive);
            else indices[kept++] = indices[i];
        }
        count = kept;
    }
    uint32_t per = tf_whole(count, primitive), lo = UINT32_MAX, hi = 0;
    for (uint32_t i = 0; i < per; i++) {
        uint32_t x = indices[i];
        if (x < lo) lo = x;
        if (x > hi) hi = x;
    }
    // Vulkan's raw index limit also applies to the submitted incomplete tail.
    uint32_t max_index = hi;
    for (uint32_t i = per; i < count; i++) if (indices[i] > max_index) max_index = indices[i];
    return (tf_index_range){lo + (uint32_t)base, count, per, max_index, per ? (uint64_t)hi - lo + 1 : 0};
}
#endif
#undef TF_FN
#undef TF_U
#endif
