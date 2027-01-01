// Replay owns one history per temporal backend. Motion reaches only the
// preceding evaluation, even when an earlier backend is available again.
#pragma once
#include "gpu/nvn_obj.h"

typedef struct {
    p_dlss eval;
    int previous, last;
} vka_dlss_sequence;

static inline p_dlss *vka_dlss_begin(vka_dlss_sequence *s, const p_dlss *record) {
    s->previous = !record->reset && record->net && s->eval.net == record->net ? s->last : 0;
    s->last = 0;   // An early return breaks the sequence. Only successful evaluations advance it.
    s->eval = *record;
    return &s->eval;
}

// NGX MVLowRes selects the render grid. With that flag clear, the motion
// field covers the output grid, independent of the size of its backing mip.
static inline int vka_dlss_output_motion(const p_dlss *o, int iw, int ih, int ow, int oh) {
    return !(o->flags & 2u) && (iw != ow || ih != oh);
}
// A motion vector counts pixels of the grid it covers, w x h: what turns it into a part of the picture. A scale of 0 stands for 1.
static inline float vka_dlss_motion_uv(const p_dlss *o, int axis, int w, int h) {
    return (o->mv[axis] ? o->mv[axis] : 1.0f) / (float)(axis ? h : w);
}
