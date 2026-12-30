// vka_spv_first_group: whether the first workgroup of a compute module sets up memory for the others. A list builder has its very first invocation
// reset the counter that every workgroup then adds to:
//     if (gl_WorkGroupID.x * 32 + gl_LocalInvocationID.x == 0) list.count = 0;
// The console starts workgroups in order. Vulkan promises no order, and a workgroup that adds before the reset loses its entries. vka_dispatch runs workgroup 0 of such a
// module alone, before the rest (DM_VK_FIRST_GROUP), which is right for every module: any order of the workgroups is valid, so one taken here by mistake costs a barrier and no more.
// Taken: ahead of the first barrier(), a selection of the entry point's outermost level around one block that stores to a storage buffer, whose condition is known from the
// invocation's numbers alone, holds for the first invocation, and for no invocation tried in other workgroups. Not taken: a module that reads the number of workgroups from
// the built-in, which each part of a split dispatch would answer with its own.
#include "vka_spvpatch_parts.h"
enum { FG_ControlBarrier = 224, FG_FnMax = 64, FG_Deep = 48 };
typedef struct { const uint32_t *w; uint32_t bound; const uint32_t *def; const uint8_t *bi; uint32_t local[3], wg[3], lid[3]; int budget; } fg_env;
static int fg_vec(const fg_env *f, uint32_t var, uint32_t k, uint32_t *v) {   // component k of a built-in input
    if (var >= f->bound || k > 2) return 0;
    switch (f->bi[var]) {
        case 26: *v = f->wg[k]; return 1;
        case 27: *v = f->lid[k]; return 1;
        case 28: *v = f->wg[k] * f->local[k] + f->lid[k]; return 1;
        case 29: if (k) return 0; *v = f->lid[0] + f->local[0] * (f->lid[1] + f->local[1] * f->lid[2]); return 1;
    }
    return 0;
}
static int fg_eval(fg_env *f, uint32_t id, int deep, uint32_t *v) {   // 1 with id's 32-bit value (a boolean: 0 or 1), 0 when it is not known from the invocation's numbers
    if (id >= f->bound || !f->def[id] || deep > FG_Deep || --f->budget < 0) return 0;
    const uint32_t *x = f->w + f->def[id]; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, a, b;
    #define ARG(i, to) fg_eval(f, x[i], deep + 1, to)
    if (op == OpConstantTrue || op == OpConstantFalse) { *v = op == OpConstantTrue; return 1; }
    if (len < 4) return 0;
    if (op == OpConstant) { *v = x[3]; return len == 4; }
    if (op == OpLoad) {
        uint32_t p = x[3]; if (p >= f->bound) return 0;
        if (f->bi[p] == 29) return fg_vec(f, p, 0, v);
        const uint32_t *c = f->def[p] ? f->w + f->def[p] : NULL;
        return c && ((c[0] & 0xffff) == OpAccessChain || (c[0] & 0xffff) == OpInBoundsAccessChain) && c[0] >> 16 == 5 && fg_eval(f, c[4], deep + 1, &a) && fg_vec(f, c[3], a, v);
    }
    if (op == 81) {   // OpCompositeExtract of a whole built-in
        const uint32_t *l = len == 5 && x[3] < f->bound && f->def[x[3]] ? f->w + f->def[x[3]] : NULL;
        return l && (l[0] & 0xffff) == OpLoad && fg_vec(f, l[3], x[4], v);
    }
    if (op == OpBitcast || op == 83) return ARG(3, v);   // OpCopyObject
    if (op == 126 || op == 200 || op == 168) { if (!ARG(3, &a)) return 0; *v = op == 126 ? 0u - a : op == 200 ? ~a : !a; return 1; }   // OpSNegate, OpNot, OpLogicalNot
    if (len < 5) return 0;
    if (op == 169) return len == 6 && ARG(3, &a) && ARG(a ? 4 : 5, v);   // OpSelect
    if (!(op == 128 || op == 130 || op == 132 || (op >= 164 && op <= 167) || (op >= 170 && op <= 179) || (op >= 194 && op <= 199)) || !ARG(3, &a) || !ARG(4, &b)) return 0;
    #undef ARG
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    switch (op) {
        case 128: *v = a + b; break;    case 130: *v = a - b; break;    case 132: *v = a * b; break;
        case 164: case 170: *v = a == b; break;    case 165: case 171: *v = a != b; break;    // OpLogicalEqual, OpIEqual, their opposites
        case 166: case 197: *v = a | b; break;     case 167: case 199: *v = a & b; break;     case 198: *v = a ^ b; break;
        case 172: *v = a > b; break;    case 173: *v = sa > sb; break;     case 174: *v = a >= b; break;    case 175: *v = sa >= sb; break;
        case 176: *v = a < b; break;    case 177: *v = sa < sb; break;     case 178: *v = a <= b; break;    case 179: *v = sa <= sb; break;
        case 194: *v = b < 32 ? a >> b : 0; break;    case 196: *v = b < 32 ? a << b : 0; break;
        default: return 0;   // OpShiftRightArithmetic
    }
    return 1;
}
static int fg_guard(fg_env *f, uint32_t cond, uint32_t side) {   // the condition takes this side for the first invocation, and for none tried in other workgroups
    static const uint32_t groups[] = {1, 2, 3, 7, 64, 1000};
    uint32_t v;
    #define AT(g, l) (f->budget = 4096, f->wg[0] = (g), f->lid[0] = (l), fg_eval(f, cond, 0, &v))
    if (!AT(0, 0) || v != side) return 0;
    for (size_t i = 0; i < sizeof groups / sizeof *groups; i++) {
        const uint32_t at[] = {0, 1, f->local[0] / 2, f->local[0] - 1};
        for (int k = 0; k < 4; k++) if (at[k] < f->local[0] && (!AT(groups[i], at[k]) || v == side)) return 0;
    }
    #undef AT
    return 1;
}
int vka_spv_first_group(const uint32_t *w, size_t nw) {
    if (nw < 5 || w[0] != 0x07230203 || nw > UINT32_MAX || !w[3] || w[3] > 0x400000) return 0;
    uint32_t bound = w[3], entry = 0, fn = 0; int found = 0;
    uint32_t *def = calloc(bound, 4); uint8_t *bi = calloc(bound, 1), *mem = calloc(bound, 1);   // mem: 1 a structure of a buffer block, 2 a variable of or a pointer into a storage buffer
    fg_env f = {.w = w, .bound = bound, .def = def, .bi = bi, .local = {1, 1, 1}};
    if (!def || !bi || !mem) goto out;
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = w + i; uint32_t len = x[0] >> 16, op = x[0] & 0xffff;
        if (!len || len > nw - i) goto out;
        if (op == OpEntryPoint && len >= 3) { if (x[1] != 5 || entry) goto out; entry = x[2]; }   // one GLCompute entry point
        else if (op == 16 && len == 6 && x[2] == 17) memcpy(f.local, x + 3, sizeof f.local);      // OpExecutionMode LocalSize
        else if (op == OpDecorate && len >= 3 && x[1] < bound) {
            if (x[2] == 3) mem[x[1]] = 1;   // BufferBlock
            else if (x[2] == 11 && len == 4) { if (x[3] == 24) goto out; if (x[3] < 256) bi[x[1]] = (uint8_t)x[3]; }   // BuiltIn; 24 NumWorkgroups
        } else if (op == OpVariable && len >= 4 && x[2] < bound && x[1] < bound && def[x[1]]) {
            const uint32_t *p = w + def[x[1]];   // its pointer type; the block behind it, through the array of a descriptor array
            uint32_t t = (p[0] & 0xffff) == OpTypePointer ? p[3] : 0;
            while (t < bound && def[t] && ((w[def[t]] & 0xffff) == 28 || (w[def[t]] & 0xffff) == 29)) t = w[def[t] + 2];
            if (x[3] == 12 || (x[3] == 2 && t < bound && mem[t] == 1)) mem[x[2]] = 2;   // StorageBuffer, or Uniform of a BufferBlock
        } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && x[2] < bound && x[3] < bound && mem[x[3]] == 2) mem[x[2]] = 2;
        if (op >= 19 && op <= 33) { if (len >= 2 && x[1] < bound) def[x[1]] = (uint32_t)i; }   // the types: their result is the first word
        else if (op == OpLabel) { if (len >= 2 && x[1] < bound) def[x[1]] = (uint32_t)i; }
        else if (op == OpFunction) { if (len >= 3 && x[2] == entry) fn = (uint32_t)i; }
        else if (len >= 3 && x[2] < bound && (op == OpLoad || op == OpAccessChain || op == OpInBoundsAccessChain || op == 81 || op == 83 || op == OpBitcast || op == 126
                 || (op >= OpConstantTrue && op <= OpConstant) || (op >= 128 && op <= 200))) def[x[2]] = (uint32_t)i;
        i += len;
    }
    if (!fn || !f.local[0]) goto out;
    // Along the outermost level: from a selection to its merge block, up to the first barrier()
    size_t i = fn + (w[fn] >> 16); uint32_t merge = 0;
    for (int steps = 0; steps < FG_FnMax && i < nw;) {
        const uint32_t *x = w + i; uint32_t len = x[0] >> 16, op = x[0] & 0xffff, to = 0;
        if (op == FG_ControlBarrier || op == OpFunctionEnd || op == OpLoopMerge) break;
        if (op == OpSelectionMerge && len >= 3) merge = x[1];
        if (op == OpBranch && len >= 2) to = x[1];
        else if (op == OpBranchConditional && len >= 4 && merge) {
            for (uint32_t k = 0; k < 2 && !found; k++) {
                uint32_t body = x[2 + k]; int stores = 0;
                if (x[3 - k] != merge || body >= bound || !def[body]) continue;
                size_t j = def[body];
                do {
                    const uint32_t *y = w + j;
                    if ((y[0] & 0xffff) == OpStore && y[0] >> 16 >= 3 && y[1] < bound && mem[y[1]] == 2) stores = 1;
                    j += y[0] >> 16;
                } while (j < nw && !is_term(w[j] & 0xffff));
                found = stores && j + 1 < nw && (w[j] & 0xffff) == OpBranch && w[j + 1] == merge && fg_guard(&f, x[1], k == 0);
            }
            to = merge;
        } else if (is_term(op)) { if (op != OpSwitch || !merge) break; to = merge; }
        if (found) break;
        if (to) { if (to >= bound || !def[to]) break; i = def[to]; merge = 0; steps++; }
        i += w[i] >> 16;
    }
out:
    free(def); free(bi); free(mem);
    return found;
}
