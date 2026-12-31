// AAC's configuration as the movie decoder needs it (hle_movie.c): the AudioSpecificConfig out of an MP4 "esds", and the rate the stream decodes to, SBR (HE-AAC) included
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct { int rate, ch, sbr; } aac_info;   // rate: of the decoded sound, twice the core's with SBR; ch: 0 when the configuration leaves it to the stream; sbr: 2,048 samples a frame, not 1,024

typedef struct { const uint8_t *p; size_t n, at; } aac_bits;   // at: in bits; past the end reads 0
static unsigned aac_get(aac_bits *b, int n) {
    unsigned v = 0;
    for (; n > 0; n--, b->at++) v = v << 1 | (b->at / 8 < b->n ? b->p[b->at / 8] >> (7 - b->at % 8) & 1u : 0u);
    return v;
}
static int aac_rate(aac_bits *b) {
    static const int rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    unsigned i = aac_get(b, 4);
    return i == 15 ? (int)aac_get(b, 24) : i < 13 ? rates[i] : 0;
}
static int aac_type(aac_bits *b) { unsigned t = aac_get(b, 5); return t == 31 ? 32 + (int)aac_get(b, 6) : (int)t; }
// An AudioSpecificConfig (ISO/IEC 14496-3, 1.6.2.1) → *o; 0 when it is too short or names no rate. SBR is named by object type 5 or 29 (then the core's follows), or, so that a plain
// AAC-LC decoder still plays the core, by the extension after an AAC-LC configuration (sync 0x2b7, type 5)
static int aac_config(const uint8_t *p, size_t n, aac_info *o) {
    aac_bits b = {p, n, 0};
    if (n < 2) return 0;
    int type = aac_type(&b), rate = aac_rate(&b); unsigned cc = aac_get(&b, 4);
    *o = (aac_info){rate, cc == 7 ? 8 : cc < 7 ? (int)cc : 0, 0};
    if (rate <= 0) return 0;
    if (type == 5 || type == 29) {
        int ext = aac_rate(&b);
        if (ext > 0) o->rate = ext;
        o->sbr = 1;
        if (type == 29) o->ch = 2;   // parametric stereo: a mono core decodes to two channels
        return 1;
    }
    if (type != 2 || !cc) return 1;   // a layout written out in the stream (cc 0) moves what follows; no such stream is known
    aac_get(&b, 1); if (aac_get(&b, 1)) aac_get(&b, 14); aac_get(&b, 1);   // frame length, core coder delay, extension flag (0 for AAC-LC)
    if (aac_get(&b, 11) != 0x2b7 || aac_type(&b) != 5 || !aac_get(&b, 1)) return 1;
    int ext = aac_rate(&b);
    if (ext > 0) { o->rate = ext; o->sbr = 1; }
    return 1;
}
// The AudioSpecificConfig inside an ES descriptor (ISO/IEC 14496-1: tag 3 holds tag 4 holds tag 5), with or without the "esds" box's 4 bytes of version and flags; NULL when there is none
static const uint8_t *aac_esds(const uint8_t *p, size_t n, size_t *asc_n) {
    size_t i = n > 4 && p[0] != 3 ? 4 : 0;
    for (int tag = 3; tag <= 5; tag++) {
        if (i >= n || p[i++] != tag) return NULL;
        size_t len = 0; int k = 0; uint8_t c = 0x80;
        for (; k < 4 && (c & 0x80); k++) { if (i >= n) return NULL; c = p[i++]; len = len << 7 | (c & 0x7f); }
        if ((c & 0x80) || len > n - i) return NULL;
        if (tag == 5) { *asc_n = len; return len ? p + i : NULL; }
        if (tag == 4) { i += 13; continue; }   // object type, stream type, buffer size, bit rates
        if (n - i < 3) return NULL;
        uint8_t f = p[i + 2]; i += 3;          // ES id, flags: a dependency, a URL and a clock reference may follow
        if (f & 0x80) i += 2;
        if (f & 0x40) { if (i >= n) return NULL; i += 1u + p[i]; }
        if (f & 0x20) i += 2;
    }
    return NULL;
}
