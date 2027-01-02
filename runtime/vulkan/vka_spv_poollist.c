// vka_spv_pool_lists: lists (buffer textures) read through the texture pool, at any address. The translator reads texel x of a 1D texture at (x & 0x3FFF, x >> 14) of a 2D image,
// and a linear image over the guest memory has the list's texels there (vka_tbuf_direct.c). But an image starts at a multiple of 64 bytes and ends with a whole row, a list does
// neither. So each such read takes the list's word from a table, by the same ID: where the list starts in its image (low 6 bits, in texels) and how many texels it has (the rest).
// A read past the end goes outside the image, which gives 0. An ID that names no list has VKA_NO_LIST: start 0, no end, the read stays as it was.
// A size asked of a pool image is the list's length the same way, in a module that reads a list: elsewhere it is an ordinary texture's, and the lookup for nothing cost Kirby Air
// Riders, whose pixel shaders ask two sizes each, 4.7 ms of GPU time a frame
#include "vka_spvpatch_parts.h"
enum { PL_CompositeInsert = 82, PL_BitwiseOr = 197, PL_NonWritable = 24, PL_Restrict = 19, PL_Aliased = 20, PL_ArrayLength = 68, PL_ExtInst = 12 };
enum { ID_SET = 1, ID_BINDING = 2, ID_POOL = 3, ID_ALIASED = 4, ID_READONLY = 8, ID_WRITTEN = 16, ID_BUFFER = 32 };   // of a variable, in id[] (the last: of a struct type)
typedef struct {
    rl_mod m; size_t annot; uint8_t *id; uint32_t nb, u32, tbool, pu, scb, rta, st, pst, tab, c0, c6, c14, c63, c3fff, cid, none; int mk_u32, mk_bool, mk_pu, bad; vec_t o;
} pl_t;
#define PLE(...) do { uint32_t x_[] = {__VA_ARGS__}; s->bad |= !put_n(&s->o, x_, sizeof x_ / 4); } while (0)
static int pl_open(pl_t *s, const uint32_t *w, size_t nw, uint32_t set, uint32_t binding) {
    rl_mod *m = &s->m; *m = (rl_mod){.w = w, .nw = nw, .first_fn = nw, .bound = w[3], .at = calloc(w[3], 4)};
    s->annot = nw; s->id = calloc(w[3], 1); s->nb = w[3]; s->scb = w[1] >= 0x10300 ? SCStorageBuffer : SCUniform;
    if (!m->at || !s->id) return 0;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) return 0;
        if (op == OpFunction && m->first_fn == nw) m->first_fn = i;
        if (is_annot(op) && s->annot == nw) s->annot = i;
        if (op == OpDecorate && len == 4 && w[i + 1] < w[3]) s->id[w[i + 1]] |= w[i + 2] == DecDescriptorSet && w[i + 3] == set ? ID_SET : w[i + 2] == DecBinding && w[i + 3] == binding ? ID_BINDING : 0;
        if (op == OpDecorate && len == 3 && w[i + 1] < w[3]) s->id[w[i + 1]] |= w[i + 2] == PL_Aliased ? ID_ALIASED : w[i + 2] == PL_NonWritable ? ID_READONLY : w[i + 2] == DecBufferBlock ? ID_BUFFER : 0;
        int type = op >= OpTypeVoid && op <= OpTypeForwardPointer; uint32_t id = type ? w[i + 1] : no_result(op) || len < 3 ? 0 : w[i + 2];
        if (op == OpTypeForwardPointer || id >= w[3]) continue;
        m->at[id] = (uint32_t)i;
        if (op == OpTypeInt && !s->u32 && w[i + 2] == 32 && !w[i + 3]) s->u32 = id;
        else if (op == OpTypeBool) s->tbool = id;
        else if (op == OpTypePointer && !s->pu && s->u32 && w[i + 2] == s->scb && w[i + 3] == s->u32) s->pu = id;
    }
    if (s->annot > m->first_fn) s->annot = m->first_fn;
    return 1;
}
static uint32_t pl_bare(const pl_t *s, uint32_t id) { while (rl_op(&s->m, id) == OpBitcast || rl_op(&s->m, id) == OpCopyObject) id = rl_w(&s->m, id, 3); return id; }
static uint32_t pl_index(const pl_t *s, uint32_t img) {   // the ID a pool image was taken by, 0: not out of the pool
    for (int k = 0; k < 6; k++) {
        uint32_t op = rl_op(&s->m, img), v = rl_w(&s->m, img, 3);
        if (op == OpImage || op == OpSampledImage || op == OpLoad || op == OpCopyObject) img = v;
        else return (op == OpAccessChain || op == OpInBoundsAccessChain) && v < s->m.bound && (s->id[v] & ID_POOL) == ID_POOL ? rl_w(&s->m, img, 4) : 0;
    }
    return 0;
}
static uint32_t pl_part(const pl_t *s, uint32_t id, uint32_t op, uint32_t k) {   // x of `x op k`
    id = pl_bare(s, id); uint32_t c = pl_bare(s, rl_w(&s->m, id, 4));
    return rl_op(&s->m, id) == op && rl_op(&s->m, c) == OpConstant && rl_w(&s->m, c, 3) == k ? pl_bare(s, rl_w(&s->m, id, 3)) : 0;
}
static int pl_const(const pl_t *s, uint32_t id) { return rl_op(&s->m, pl_bare(s, id)) == OpConstant; }
static int pl_list(const pl_t *s, const uint32_t *in) {   // a fetch at the two parts of one number, or at a fixed place: the translator has worked both parts out then
    uint32_t c = in[4], op = rl_op(&s->m, c); if ((op != OpCompositeConstruct && op != OpConstantComposite) || rl_w(&s->m, c, 0) >> 16 != 5) return 0;
    uint32_t a = rl_w(&s->m, c, 3), b = rl_w(&s->m, c, 4);
    return ((pl_const(s, a) && pl_const(s, b)) || (pl_part(s, a, PF_BitwiseAnd, 0x3fff) && pl_part(s, b, PF_ShiftRightLogical, 14))) && pl_index(s, in[3]);
}
static int pl_size(const pl_t *s, const uint32_t *in) { uint32_t op = in[0] & 0xffff; return (op == OpImageQuerySizeLod || op == OpImageQuerySize) && rl_op(&s->m, in[1]) == OpTypeVector && pl_index(s, in[3]); }
static uint32_t pl_op2(pl_t *s, uint32_t op, uint32_t t, uint32_t a, uint32_t b) { uint32_t r = s->nb++; PLE(RLI(5, op), t, r, a, b); return r; }
static uint32_t pl_cast(pl_t *s, uint32_t t, uint32_t from, uint32_t id) { if (t == from) return id; uint32_t r = s->nb++; PLE(RLI(4, OpBitcast), t, r, id); return r; }
static uint32_t pl_uint(pl_t *s, uint32_t id) { return pl_cast(s, s->u32, rl_w(&s->m, id, 1), id); }
static uint32_t pl_entry(pl_t *s, uint32_t img) {
    uint32_t i = pl_op2(s, PF_BitwiseAnd, s->u32, pl_uint(s, pl_index(s, img)), s->cid), p = s->nb++, r = s->nb++;
    PLE(RLI(6, OpAccessChain), s->pu, p, s->tab, s->c0, i, RLI(4, OpLoad), s->u32, r, p); return r;
}
static void pl_fetch(pl_t *s, const uint32_t *in) {
    const rl_mod *m = &s->m; uint32_t c = in[4], a = rl_w(m, c, 3), b = rl_w(m, c, 4), vt = rl_w(m, c, 1), t = rl_w(m, vt, 2), x = pl_part(s, a, PF_BitwiseAnd, 0x3fff);
    if (x && x == pl_part(s, b, PF_ShiftRightLogical, 14)) x = pl_uint(s, x);
    else x = pl_op2(s, PL_BitwiseOr, s->u32, pl_uint(s, a), pl_op2(s, PF_ShiftLeftLogical, s->u32, pl_uint(s, b), s->c14));
    uint32_t e = pl_entry(s, in[3]), in_list = pl_op2(s, RL_ULessThan, s->tbool, x, pl_op2(s, PF_ShiftRightLogical, s->u32, e, s->c6));
    uint32_t at = pl_op2(s, OpIAdd, s->u32, x, pl_op2(s, PF_BitwiseAnd, s->u32, e, s->c63)), y = s->nb++;
    PLE(RLI(6, OpSelect), s->u32, y, in_list, at, s->none);
    uint32_t lo = pl_cast(s, t, s->u32, pl_op2(s, PF_BitwiseAnd, s->u32, y, s->c3fff)), hi = pl_cast(s, t, s->u32, pl_op2(s, PF_ShiftRightLogical, s->u32, y, s->c14));
    uint32_t v = s->nb++; PLE(RLI(5, OpCompositeConstruct), vt, v, lo, hi);
    s->bad |= !put_n(&s->o, in, 4) || !put(&s->o, v) || !put_n(&s->o, in + 5, (in[0] >> 16) - 5);
}
static void pl_length(pl_t *s, const uint32_t *in) {
    uint32_t vt = in[1], t = rl_w(&s->m, vt, 2), v = s->nb++, w = s->nb++, y = s->nb++;
    s->bad |= !put_n(&s->o, in, 2) || !put(&s->o, v) || !put_n(&s->o, in + 3, (in[0] >> 16) - 3);
    PLE(RLI(5, RL_CompositeExtract), t, w, v, 0);
    uint32_t n = pl_op2(s, PF_ShiftRightLogical, s->u32, pl_entry(s, in[3]), s->c6), u = pl_cast(s, s->u32, t, w);
    uint32_t list = pl_op2(s, RL_ULessThan, s->tbool, n, pl_op2(s, PF_ShiftRightLogical, s->u32, s->none, s->c6)); PLE(RLI(6, OpSelect), s->u32, y, list, n, u);
    y = pl_cast(s, t, s->u32, y); PLE(RLI(6, PL_CompositeInsert), vt, in[2], y, v, 0);
}
// The table and the bitmap of the pool reads are two variables of one binding. Mesa then cannot name the one the bitmap's writes go to and takes every buffer of the module for written:
// Turnip reads them all the slow way (ldib for isam), 1.7 times the waiting for memory in the shaders of Stellar Blade. So the buffers the module never writes are marked, by Mesa's own
// rule: not declared aliased, and no store, atomic or call reaches them
static uint32_t pl_root(const pl_t *s, uint32_t id) {
    for (uint32_t op; (op = rl_op(&s->m, id)) == OpAccessChain || op == OpInBoundsAccessChain || op == OpCopyObject;) id = rl_w(&s->m, id, 3);
    return rl_op(&s->m, id) == OpVariable ? id : 0;
}
static void pl_written(pl_t *s) {
    const uint32_t *w = s->m.w;
    for (size_t i = s->m.first_fn; i < s->m.nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (op == OpLoad || op == OpAccessChain || op == OpInBoundsAccessChain || op == OpCopyObject || op == PL_ArrayLength) continue;
        for (uint32_t k = op == PL_ExtInst ? 5 : 1; k < len; k++) if (w[i + k] < s->m.bound) s->id[pl_root(s, w[i + k])] |= ID_WRITTEN;   // (a literal that reads like an ID marks one too many)
    }
}
static void pl_readonly(pl_t *s) {
    for (uint32_t v = 1; v < s->m.bound; v++) {
        if (rl_op(&s->m, v) != OpVariable || s->id[v] & (ID_ALIASED | ID_READONLY | ID_WRITTEN)) continue;
        uint32_t sc = rl_w(&s->m, v, 3), t = rl_w(&s->m, rl_w(&s->m, v, 1), 3); while (rl_op(&s->m, t) == OpTypeArray || rl_op(&s->m, t) == OpTypeRuntimeArray) t = rl_w(&s->m, t, 2);
        if (sc == SCStorageBuffer || (sc == SCUniform && s->id[t] & ID_BUFFER)) PLE(RLI(3, OpDecorate), v, PL_NonWritable);
    }
}
static void pl_names(pl_t *s) {
    if ((s->mk_u32 = !s->u32)) s->u32 = s->nb++;
    if ((s->mk_bool = !s->tbool)) s->tbool = s->nb++;
    if ((s->mk_pu = !s->pu)) s->pu = s->nb++;
    uint32_t *id[] = {&s->rta, &s->st, &s->pst, &s->tab, &s->c0, &s->c6, &s->c14, &s->c63, &s->c3fff, &s->cid, &s->none};
    for (size_t i = 0; i < sizeof id / sizeof *id; i++) *id[i] = s->nb++;
}
static void pl_decorate(pl_t *s, uint32_t set, uint32_t binding, uint32_t at) {
    PLE(RLI(4, OpDecorate), s->rta, DecArrayStride, 4, RLI(3, OpDecorate), s->st, s->m.w[1] >= 0x10300 ? 2 : DecBufferBlock, RLI(5, OpMemberDecorate), s->st, 0, DecOffset, at,
        RLI(4, OpMemberDecorate), s->st, 0, PL_NonWritable, RLI(3, OpDecorate), s->tab, PL_Restrict,
        RLI(4, OpDecorate), s->tab, DecDescriptorSet, set, RLI(4, OpDecorate), s->tab, DecBinding, binding);
}
static void pl_declare(pl_t *s) {
    if (s->mk_u32) PLE(RLI(4, OpTypeInt), s->u32, 32, 0);
    if (s->mk_bool) PLE(RLI(2, OpTypeBool), s->tbool);
    if (s->mk_pu) PLE(RLI(4, OpTypePointer), s->pu, s->scb, s->u32);
    PLE(RLI(3, OpTypeRuntimeArray), s->rta, s->u32, RLI(3, OpTypeStruct), s->st, s->rta, RLI(4, OpTypePointer), s->pst, s->scb, s->st, RLI(4, OpVariable), s->pst, s->tab, s->scb);
    const uint32_t c[][2] = {{s->c0, 0}, {s->c6, 6}, {s->c14, 14}, {s->c63, 63}, {s->c3fff, 0x3fff}, {s->cid, 0xfffff}, {s->none, ~0u}};
    for (size_t i = 0; i < sizeof c / sizeof *c; i++) PLE(RLI(4, OpConstant), s->u32, c[i][0], c[i][1]);
}
uint32_t *vka_spv_pool_lists(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t tab_set, uint32_t tab_binding, uint32_t tab_at, size_t *out_nw, int *sites) {
    pl_t st = {0}, *s = &st; int reads = 0, sizes = 0; uint32_t *r = NULL;
    if (nw < 5 || w[0] != 0x07230203 || !pl_open(s, w, nw, set, tex_binding)) goto done;
    for (size_t i = s->m.first_fn; i < nw; i += w[i] >> 16) reads += (w[i] & 0xffff) == OpImageFetch && pl_list(s, w + i), sizes += pl_size(s, w + i);
    if (!reads) goto done;
    pl_written(s); pl_names(s); s->bad |= !put_n(&s->o, w, 5);
    for (size_t i = 5; i < nw && !s->bad; i += w[i] >> 16) {
        const uint32_t *in = w + i; uint32_t op = in[0] & 0xffff, len = in[0] >> 16;
        if (i == s->annot) pl_decorate(s, tab_set, tab_binding, tab_at), pl_readonly(s);
        if (i == s->m.first_fn) pl_declare(s);
        if (op == OpEntryPoint && w[1] >= 0x10400) s->bad |= !put(&s->o, RLI(len + 1, op)) || !put_n(&s->o, in + 1, len - 1) || !put(&s->o, s->tab);   // (its interface names every variable)
        else if (i > s->m.first_fn && op == OpImageFetch && pl_list(s, in)) pl_fetch(s, in);
        else if (i > s->m.first_fn && pl_size(s, in)) pl_length(s, in);
        else s->bad |= !put_n(&s->o, in, len);
    }
    if (!s->bad) { s->o.w[3] = s->nb; r = s->o.w; *out_nw = s->o.n; if (sites) *sites = reads + sizes; }
done:
    if (!r) free(s->o.w);
    free(s->m.at); free(s->id); return r;
}
