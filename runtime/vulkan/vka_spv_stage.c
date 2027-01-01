// What the translated stages exchange, for the parts pass only. No changes to the module or to draw-time reflection.
#include "vka_spvpatch_parts.h"

enum { Vertex = 0, Geometry = 3, Fragment = 4, BILayer = 9, Component = 31 };
enum { Unknown, Float, Vec4, Array, Block, PerVertex, Input, Output, Position, Member, Layer, Depth, Colour, BuiltIn, Zero, One, Default, DepthEdit };
typedef struct { uint8_t kind, loc, lanes, index; } ref;

// The translator uses vec4 float varyings, with one array dimension on geometry inputs.
// The per-vertex block starts with Position. Other built-ins have no user location.
static int variable(ref *v, ref t, unsigned sc, unsigned stage) {
    if (sc != SCInput && sc != SCOutput) return 1;
    if ((sc == SCInput && stage == Vertex) || (sc == SCOutput && stage == Fragment)) {
        if (sc == SCOutput && v->loc) v->kind = Colour;
        return 1;
    }
    int array = stage == Geometry && sc == SCInput;
    if (v->loc) {
        if (t.kind != (array ? Array : Vec4)) return 0;
        v->kind = sc == SCInput ? Input : Output;
        v->lanes = 15;
    } else if (stage == Fragment && v->kind != Layer) v->kind = BuiltIn;
    else if (stage == Geometry && sc == SCOutput && (t.kind == Block || v->kind == Position)) v->kind = Unknown;
    else if (t.kind == (array ? PerVertex : Block)) v->kind = Member;
    else if (v->kind == Position) v->lanes = 15;
    return 1;
}

static ref chain(ref p, const ref *id, const uint32_t *x, unsigned n, unsigned stage) {
    unsigned i = 4;
    if (stage == Geometry && (p.kind == Input || p.kind == Member)) i++;   // which vertex
    if (p.kind == Member) {
        if (i >= n || id[x[i++]].index != 1) return (ref){.kind = Unknown};
        p.kind = Position; p.lanes = 15;
    }
    if (i < n && id[x[i]].index) p.lanes = 1u << (id[x[i]].index - 1);
    return p;
}
static void access_slot(vka_stage_io *io, unsigned stage, ref p, int load, ref value) {
    if (p.kind == Position) {
        // The initial (0,0,0,1) and spv_io.gl_depth's final insert of z do not place a vertex.
        if (stage == Geometry && load) io->position = 1;
        if (stage == Vertex && !load && value.kind != DepthEdit && value.kind != Default &&
            !(value.kind == Zero && p.lanes < 8) && !(value.kind == One && p.lanes == 8)) io->position = 1;
    } else if (p.kind == Layer && (load ? stage == Fragment : stage == Geometry)) io->layer = 1;
    else if (p.kind == BuiltIn && load) io->builtin = 1;
    else if (p.kind == Depth && !load) io->depth = 1;
    else if (p.kind == Colour && !load && value.kind != Zero) io->colour = 1;
    else if (p.kind == (load ? Input : Output) && p.loc) {
        // spv_io.init_outputs initializes whole vectors, including every extra padding location.
        if (stage == Vertex && value.kind == Default) return;
        vka_spv_slots *s = load ? &io->in : &io->out;
        uint32_t bit = 1u << (p.loc - 1);
        s->loc |= bit;
        for (int j = 0; j < 4; j++) if (p.lanes >> j & 1) s->lane[j] |= bit;
    }
}

static int survey(const uint32_t *w, size_t nw, unsigned stage, ref *id, vka_stage_io *io) {
    enum { CompositeInsert = 82 };
    uint32_t bound = w[3]; int entry = 0;
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = w + i;
        unsigned n = x[0] >> 16, op = x[0] & 65535;
        if (!n || n > nw - i) return 0;
        i += n;
        if (op == OpEntryPoint) {
            if (entry++ || n < 4 || x[1] != stage) return 0;
        } else if (op == OpDecorate && n >= 4 && x[1] < bound) {
            ref *v = &id[x[1]];
            if (x[2] == Component || (x[2] == DecLocation && x[3] >= 32)) return 0;
            if (x[2] == DecLocation) v->loc = x[3] + 1;
            if (x[2] == DecBuiltIn && x[3] == BIPositionL) v->kind = Position;
            if (x[2] == DecBuiltIn && x[3] == BILayer) v->kind = Layer;
            if (x[2] == DecBuiltIn && x[3] == PF_BIFragDepth) v->kind = Depth;
        } else if (op == OpMemberDecorate && n >= 5 && x[1] < bound) {
            if (x[3] == DecLocation || x[3] == Component) return 0;
            if (x[3] == DecBuiltIn && x[4] == BIPositionL && !x[2]) id[x[1]].kind = Block;
        } else if (op == OpTypeFloat && n == 3 && x[1] < bound && x[2] == 32) id[x[1]].kind = Float;
        else if (op == OpTypeVector && n == 4 && x[1] < bound && x[2] < bound && id[x[2]].kind == Float && x[3] == 4) id[x[1]].kind = Vec4;
        else if (op == OpTypeArray && n == 4 && x[1] < bound && x[2] < bound)
            id[x[1]].kind = id[x[2]].kind == Vec4 ? Array : id[x[2]].kind == Block ? PerVertex : Unknown;
        else if (op == OpTypePointer && n == 4 && x[1] < bound && x[3] < bound) id[x[1]] = id[x[3]];
        else if (op == OpVariable && n >= 4 && x[1] < bound && x[2] < bound) {
            if (!variable(id + x[2], id[x[1]], x[3], stage)) return 0;
        } else if ((op == OpConstant && n == 4) || (op == OpConstantNull && n == 3)) {
            if (x[2] >= bound) return 0;
            uint32_t c = n == 4 ? x[3] : 0;
            if (c < 4) id[x[2]].index = c + 1;
            if (!c || c == 0x3f800000) id[x[2]].kind = c ? One : Zero;
        } else if (op == OpConstantComposite && n == 7) {
            for (int j = 2; j <= 6; j++) if (x[j] >= bound) return 0;
            if (id[x[3]].kind == Zero && id[x[4]].kind == Zero && id[x[5]].kind == Zero && id[x[6]].kind == One) id[x[2]].kind = Default;
        } else if (op == CompositeInsert && n == 6 && x[5] == 2 && x[2] < bound) id[x[2]].kind = DepthEdit;
        else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && n >= 5) {
            for (unsigned j = 2; j < n; j++) if (x[j] >= bound) return 0;
            id[x[2]] = chain(id[x[3]], id, x, n, stage);
        } else if (op == OpLoad && n >= 4 && x[3] < bound) access_slot(io, stage, id[x[3]], 1, (ref){0});
        else if (op == OpStore && n >= 3 && x[1] < bound && x[2] < bound) access_slot(io, stage, id[x[1]], 0, id[x[2]]);
    }
    return entry && w[nw - 1] == (1u << 16 | OpFunctionEnd);
}

void vka_spv_stage(const uint32_t *w, size_t nw, unsigned stage, vka_stage_io *io) {
    *io = (vka_stage_io){.valid = -1};
    if (stage != Vertex && stage != Geometry && stage != Fragment) return;
    if (nw < 6 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return;
    ref *id = calloc(w[3], sizeof *id);
    if (!id) { io->valid = 0; return; }
    if (survey(w, nw, stage, id, io)) io->valid = 1;
    free(id);
}
