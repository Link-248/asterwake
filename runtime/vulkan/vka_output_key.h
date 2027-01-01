#pragma once
#include "vka_pso_parts.h"

typedef struct { uint32_t cfmt[8], dfmt, sfmt; uint8_t ncolor, samples, a2c, logic_en, logic_op, vin_static, att[8][8]; uint16_t disabled_samples; } fokey;

static inline void output_key(fokey *out, const pstate *P, const vka_gkey *k) {
    memset(out, 0, sizeof *out);
    memcpy(out->cfmt, k->cfmt, sizeof out->cfmt);
    out->dfmt = k->dfmt; out->sfmt = k->sfmt; out->ncolor = k->ncolor;
    out->samples = (uint8_t)P->ms.rasterizationSamples; out->a2c = k->a2c;
    out->disabled_samples = k->disabled_samples;
    out->logic_en = k->logic_en; out->logic_op = k->logic_op;
    out->vin_static = (uint8_t)k->vin_static;
    memcpy(out->att, k->att, sizeof out->att);
}
