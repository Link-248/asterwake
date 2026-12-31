// vka_spv_no_rays: a program with ray queries for a device made without them (V.ray 0), so that its other work is still done. Every ray hits nothing, as with a structure that was
// never built (RayQuery.cs). The query's types become empty structs, its commands go, and each value read from it is 0: no candidate to go on with, no hit.
#include "vka_spvpatch_parts.h"
enum { OpCapability = 17, OpExtension = 10, CapRayQuery = 4472, OpTypeRayQuery = 4472, OpRayQueryInitialize = 4473, OpRayQueryConfirm = 4476, OpRayQueryProceed = 4477,
       OpRayQueryType = 4479, OpConvertUToStructure = 4447, OpTypeStructure = 5341, OpRayQueryFirst = 6016, OpRayQueryLast = 6032 };
#define WORDS(n, op) ((uint32_t)(n) << 16 | (op))
static int query_value(uint32_t op) { return op == OpRayQueryProceed || op == OpRayQueryType || (op >= OpRayQueryFirst && op <= OpRayQueryLast); }
static int query_command(uint32_t op) { return op == OpConvertUToStructure || (op >= OpRayQueryInitialize && op <= OpRayQueryConfirm); }
int vka_spv_rays(const uint32_t *w, size_t nw) {
    for (size_t i = 5; i + 1 < nw && w[i] == WORDS(2, OpCapability); i += 2) if (w[i + 1] == CapRayQuery) return 1;
    return 0;
}
static uint32_t *null_of(uint32_t type, uint32_t (*null)[2], int *n, int max) {   // the zero of that type: its entry
    for (int k = 0; k < *n; k++) if (null[k][0] == type) return null[k];
    if (*n == max) return NULL;
    null[*n][0] = type; return null[(*n)++];
}
static int ray_ins(vec_t *o, const uint32_t *x, uint32_t (*null)[2], int *nnull, int max) {
    uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
    if ((op == OpCapability && x[1] == CapRayQuery) || query_command(op)) return 1;
    if (op == OpExtension && len > 4 && !memcmp(x + 1, "SPV_KHR_ray_query", sizeof "SPV_KHR_ray_query")) return 1;
    if (op == OpTypeRayQuery || op == OpTypeStructure) return put(o, WORDS(2, OpTypeStruct)) && put(o, x[1]);
    if (!query_value(op)) return put_n(o, x, len);
    const uint32_t *zero = null_of(x[1], null, nnull, max), y[] = {WORDS(4, OpCopyObject), x[1], x[2], zero ? zero[1] : 0};
    return zero && put_n(o, y, 4);
}
uint32_t *vka_spv_no_rays(const uint32_t *w, size_t nw, size_t *out_nw) {
    enum { TYPES = 16 };
    uint32_t null[TYPES][2]; int n = 0; size_t fn = 0;
    if (nw < 5) return NULL;
    for (size_t i = 5, len; i < nw; i += len) {   // the types the query's values have, and where the functions begin
        uint32_t op = w[i] & 0xffff; len = w[i] >> 16;
        if (!len || len > nw - i || ((op == OpTypeRayQuery || op == OpTypeStructure) && len < 2) || (query_value(op) && (len < 3 || !null_of(w[i + 1], null, &n, TYPES)))) return NULL;
        if (op == OpFunction && !fn) fn = i;
    }
    if (!fn) return NULL;
    vec_t o = {0}; int ok = put_n(&o, w, 5);
    for (size_t i = 5; i < nw && ok; i += w[i] >> 16) {
        if (i == fn) for (int k = 0; k < n && ok; k++) { null[k][1] = o.w[3]++; ok = put(&o, WORDS(3, OpConstantNull)) && put_n(&o, null[k], 2); }
        ok = ok && ray_ins(&o, w + i, null, &n, TYPES);
    }
    if (!ok) { free(o.w); return NULL; }
    *out_nw = o.n; return o.w;
}
