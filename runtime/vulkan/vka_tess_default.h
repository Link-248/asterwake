#ifndef VKA_TESS_DEFAULT_H
#define VKA_TESS_DEFAULT_H
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

// A patch with an evaluation shader and no control shader passes its vertex
// attributes unmodified. Vulkan needs an explicit control stage. Generate one
// at pipeline creation, keeping the six changing levels out of the PSO key.
// Reflect only the translator's direct 32-bit locations and gl_Position.
// Reject incompatible, patch-specific and unsupported input shapes.
enum { VT_MAX_IO = 128, VT_POSITION = 128 };
typedef struct { uint32_t location, component, scalar, width; } vt_io;
typedef struct { vt_io rows[VT_MAX_IO]; uint32_t n, components; } vt_interface;
typedef struct {
    const uint32_t *decl;
    uint32_t location, component, builtin, position;
    int patch, member, block, active;
} vt_id;

static int vt_reflect(const uint32_t *w, size_t words, int eval, vt_interface *io) {
    if (!w || words < 6 || w[0] != 0x07230203 || !w[3] || w[3] > 262144 || w[words-1] != 0x10038) return 0;
    uint32_t bound = w[3], storage = eval ? 1 : 3, entry = 0;
    vt_id *ids = calloc(bound, sizeof *ids);
    if (!ids) return 0;
    int ok = 0;
    // IDs are checked before indexing, including indices inside declarations.
#define VT_IS(x,op) ((x) < bound && ids[x].decl && (ids[x].decl[0] & 65535) == (op))
    for (size_t i = 5; i < words; ) {
        const uint32_t *a = w+i;
        uint32_t n = a[0] >> 16, op = a[0] & 65535;
        if (!n || n > words-i) goto end;
        if (op == 15) { // OpEntryPoint
            if (n < 5 || entry++ || a[1] != (eval ? 2u : 0u) || a[3] != 0x6e69616d || a[4]) goto end;
            for (uint32_t j = 5; j < n; j++) {
                if (!a[j] || a[j] >= bound) goto end;
                ids[a[j]].active = 1;
            }
        } else if (op == 71 || op == 72) {
            if (n < 3 || a[1] >= bound) goto end;
            vt_id *id = &ids[a[1]];
            if (op == 72) {
                if (n == 5 && a[3] == 11 && a[4] == 0) { id->position = a[2]; id->member = 1; }
            } else if (a[2] == 2) id->block = 1;
            else if (a[2] == 15) id->patch = 1;
            else if (n == 4) {
                if (a[2] == 30) { if (a[3] >= VT_POSITION) goto end; id->location = a[3]+1; }
                if (a[2] == 31) id->component = a[3];
                if (a[2] == 11) id->builtin = a[3]+1;
            }
        } else if (op == 21 || op == 22 || op == 23 || op == 28 || op == 30 || op == 32 || op == 43 || op == 59) {
            unsigned index = op == 43 || op == 59 ? 2 : 1;
            if (n < (op == 30 ? 2u : op == 22 ? 3u : 4u) || a[index] >= bound) goto end;
            ids[a[index]].decl = a;
        }
        i += n;
    }
    if (!entry) goto end;
    for (uint32_t i = 1; i < bound; i++) {
        const uint32_t *var = ids[i].decl;
        if (!ids[i].active || !VT_IS(i,59) || var[3] != storage) continue;
        if (!VT_IS(var[1],32)) goto end;
        const vt_id *v = ids+i;
        if (v->builtin) {
            if (!eval) { if (v->builtin != 1) continue; }
            else if (v->builtin == 8 || v->builtin == 12 || v->builtin == 13 ||
                     v->builtin == 14 || v->builtin == 15 || v->builtin == 4441) continue; // PrimitiveId, levels, coords, patch size, ViewIndex
            else if (v->builtin != 1) goto end;
        }
        if (v->patch) goto end;
        uint32_t t = ids[var[1]].decl[3];
        if (eval) {
            if (!VT_IS(t,28)) goto end;
            t = ids[t].decl[2];
        }
        vt_io row = {v->location - 1, v->component, 0, 1};
        if (VT_IS(t,30)) {
            const vt_id *b = ids+t;
            if (!b->block || !b->member || b->position >= (b->decl[0]>>16)-2) goto end;
            if (eval) {
                // The domain shader may declare point size and clip / cull
                // arrays in the same block. Do not drop reads of those members.
                int read = 0;
                for (size_t j = 5; j < words; j += w[j]>>16) {
                    const uint32_t *a = w+j;
                    uint32_t op = *a & 65535, n = *a>>16;
                    if (n < 4 || a[3] != i) continue;
                    if (op == 61 || op == 67 || op == 83) goto end;
                    if (op != 65 && op != 66) continue;
                    if (n < 6 || !VT_IS(a[5],43) || ids[a[5]].decl[3] != b->position) goto end;
                    read = 1;
                }
                if (!read) continue;
            }
            row.location = VT_POSITION;
            t = b->decl[2+b->position];
        } else if (v->builtin == 1) row.location = VT_POSITION;
        else if (!v->location) goto end;
        if (VT_IS(t,23)) {
            row.width = ids[t].decl[3];
            t = ids[t].decl[2];
        }
        if (VT_IS(t,21)) row.scalar = ids[t].decl[3] ? 1 : 2;
        else if (!VT_IS(t,22)) goto end;
        if (ids[t].decl[2] != 32 || !row.width || row.width > 4 || row.component > 4-row.width ||
            (row.location == VT_POSITION && (row.width != 4 || row.scalar)) || io->n >= VT_MAX_IO) goto end;
        for (unsigned k = 0; k < io->n; k++) {
            const vt_io *other = &io->rows[k];
            if (other->location == row.location && other->component < row.component+row.width &&
                row.component < other->component+other->width) goto end;
        }
        io->rows[io->n++] = row;
        io->components += row.width;
    }
    ok = 1;
end:
    free(ids);
    return ok;
#undef VT_IS
}

// SPIR-V 1.3. All invocations copy one vertex. Only invocation zero
// publishes the per-patch levels, four outer followed by two inner.
static uint32_t *vka_default_control(const uint32_t *vs, size_t nv, const uint32_t *tes, size_t nt, uint32_t cp,
                                     uint32_t per_vertex, uint32_t total, size_t *words) {
    *words = 0;
    vt_interface src = {0}, dst = {0};
    if (cp < 1 || cp > 32 || !vt_reflect(vs,nv,0,&src) || !vt_reflect(tes,nt,1,&dst) ||
        dst.components > per_vertex || cp*dst.components + 6 > total) return NULL;
    for (unsigned i = 0; i < dst.n; i++) {
        // A sparse high location consumes few components but still has to
        // fit the available four-component slots on every adjacent stage.
        if (dst.rows[i].location != VT_POSITION && dst.rows[i].location >= per_vertex/4) return NULL;
        unsigned j = 0;
        while (j < src.n && memcmp(&dst.rows[i], &src.rows[j], sizeof(vt_io))) j++;
        if (j == src.n) return NULL;
    }
    // Fixed IDs below 64. One input and one output per copied varying.
    enum { Main=1, Void, Fn, Bool, F, I, U, Zero, Vertices=Zero+6, Invocation, InvocationPtr,
           PC, PCBlock, PCPtr, PCFloat, Outer, Inner, Arr4, Arr2, Out4, Out2, OutFloat, Lane, IsFirst,
           Start, Write, Done, Base=64 };
    size_t cap = 1024 + 60*dst.n, n = 5;
    uint32_t *w = malloc(cap*sizeof *w), id = Base + 2*dst.n;
    if (!w) return NULL;
#define VT_OP(op, ...) do { const uint32_t args_[] = {0, __VA_ARGS__}; size_t len_ = sizeof(args_)/4; \
    if (len_ > cap-n) goto fail; w[n] = (uint32_t)(len_<<16)|(op); \
    memcpy(w+n+1,args_+1,sizeof(args_)-4); n += len_; } while(0)
    w[0]=0x07230203; w[1]=0x10300; w[2]=0; w[4]=0;
    VT_OP(17,1); VT_OP(17,3); VT_OP(14,0,1); // Shader, Tessellation, Logical GLSL450
    size_t ep = n;
    VT_OP(15,1,Main,0x6e69616d,0,Invocation,Outer,Inner);
    for (uint32_t i = Base; i < id; i++) w[n++] = i;
    w[ep] = (uint32_t)((n-ep)<<16)|15;
    VT_OP(16,Main,26,cp); // OutputVertices
    VT_OP(71,Invocation,11,8);
    VT_OP(71,Outer,15); VT_OP(71,Outer,11,11); VT_OP(71,Inner,15); VT_OP(71,Inner,11,12);
    VT_OP(71,PCBlock,2);
    for (unsigned i = 0; i < 6; i++) VT_OP(72,PCBlock,i,35,4*i);
    for (unsigned i = 0; i < dst.n; i++) {
        const vt_io *r = dst.rows+i;
        for (unsigned side = 0; side < 2; side++) {
            unsigned a = Base+2*i+side;
            if (r->location == VT_POSITION) VT_OP(71,a,11,0);
            else {
                VT_OP(71,a,30,r->location);
                if (r->component) VT_OP(71,a,31,r->component);
            }
        }
    }
    VT_OP(19,Void); VT_OP(33,Fn,Void); VT_OP(20,Bool);
    VT_OP(22,F,32); VT_OP(21,I,32,1); VT_OP(21,U,32,0);
    for (unsigned i = 0; i < 6; i++) VT_OP(43,I,Zero+i,i);
    VT_OP(43,I,Vertices,cp);
    VT_OP(32,InvocationPtr,1,I); VT_OP(59,InvocationPtr,Invocation,1);
    VT_OP(30,PCBlock,F,F,F,F,F,F);
    VT_OP(32,PCPtr,9,PCBlock); VT_OP(32,PCFloat,9,F); VT_OP(59,PCPtr,PC,9);
    VT_OP(28,Arr4,F,Zero+4); VT_OP(28,Arr2,F,Zero+2);
    VT_OP(32,Out4,3,Arr4); VT_OP(32,Out2,3,Arr2); VT_OP(32,OutFloat,3,F);
    VT_OP(59,Out4,Outer,3); VT_OP(59,Out2,Inner,3);
    // Reuse scalar and vector types across variables with the same shape.
    typedef struct { uint32_t elem, in, out, src, dst; } vt_type;
    vt_type types[3][5] = {0};
    for (unsigned i = 0; i < dst.n; i++) {
        const vt_io *r = dst.rows+i;
        vt_type *t = &types[r->scalar][r->width];
        if (!t->elem) {
            t->elem = F+r->scalar;
            if (r->width > 1) { t->elem = id++; VT_OP(23,t->elem,F+r->scalar,r->width); }
            uint32_t arr = id++;
            VT_OP(28,arr,t->elem,Vertices);
            t->in=id++; t->out=id++; t->src=id++; t->dst=id++;
            VT_OP(32,t->in,1,arr); VT_OP(32,t->out,3,arr);
            VT_OP(32,t->src,1,t->elem); VT_OP(32,t->dst,3,t->elem);
        }
        VT_OP(59,t->in,Base+2*i,1); VT_OP(59,t->out,Base+2*i+1,3);
    }
    VT_OP(54,Void,Main,0,Fn); VT_OP(248,Start);
    VT_OP(61,I,Lane,Invocation);
    for (unsigned i = 0; i < dst.n; i++) {
        const vt_io *r = dst.rows+i;
        const vt_type *t = &types[r->scalar][r->width];
        VT_OP(65,t->src,id,Base+2*i,Lane); VT_OP(61,t->elem,id+1,id);
        VT_OP(65,t->dst,id+2,Base+2*i+1,Lane); VT_OP(62,id+2,id+1);
        id+=3;
    }
    VT_OP(170,Bool,IsFirst,Lane,Zero);
    VT_OP(247,Done,0); VT_OP(250,IsFirst,Write,Done); VT_OP(248,Write);
    for (unsigned i = 0; i < 6; i++) {
        VT_OP(65,PCFloat,id,PC,Zero+i); VT_OP(61,F,id+1,id);
        VT_OP(65,OutFloat,id+2,i<4 ? Outer : Inner,Zero+i%4); VT_OP(62,id+2,id+1);
        id+=3;
    }
    VT_OP(249,Done); VT_OP(248,Done); VT_OP(253); VT_OP(56);
    w[3] = id; *words = n; return w;
fail:
    free(w);
    return NULL;
#undef VT_OP
}
#endif
