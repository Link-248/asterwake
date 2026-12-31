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
