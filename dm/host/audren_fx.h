#pragma once
// The effects of the console's sound renderer, for games whose SDK holds no renderer of its own (hle_audren_svc.c).
// The structure follows Ryujinx.Audio (MIT, third_party/ryujinx/LICENSE.txt); delays, gains and the order of the steps were compared
// with an SDK's own InitializeReverbEffect, ApplyDelayEffect, ApplyI3dl2ReverbEffect and so on, run in an emulator.
// ponytail: float where the console counts in Q14, at most a few steps of 32768 apart
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

enum { FX_MIX = 1, FX_AUX, FX_DELAY, FX_REVERB, FX_I3DL2, FX_BIQUAD };
enum { FX_INIT, FX_CHANGED, FX_KEEP };        // the parameter's own status byte: start over, take the new values, go on
enum { FX_CH = 6, FX_DELAY_MAX_MS = 10000 };
typedef struct { uint8_t in[FX_CH], out[FX_CH]; uint16_t max_channels, channels; } __attribute__((packed)) fx_io;
typedef struct { fx_io io; uint32_t max_ms, ms, rate; int32_t in, feedback, wet, dry, spread, lowpass; uint8_t status; } __attribute__((packed)) fx_delay_in;
typedef struct {
    fx_io io;
    int32_t rate; uint32_t early_mode; int32_t early_gain, pre_ms; uint32_t late_mode; int32_t late_gain, decay, hf_ratio, color, reverb_gain, wet, dry;
    uint8_t status;
} __attribute__((packed)) fx_reverb_in;
typedef struct {
    fx_io io;
    uint32_t reserved, rate;
    float room_hf, hf_reference, decay, hf_ratio, room, reflections, reverb, diffusion, reflection_delay, reverb_delay, density, dry;
    uint8_t status;
} __attribute__((packed)) fx_i3dl2_in;
typedef struct { uint8_t in[FX_CH], out[FX_CH]; int16_t k[5]; uint8_t channels, status; } __attribute__((packed)) fx_biquad_in;
typedef struct {
    uint8_t in[24], out[24];
    uint32_t channels, rate, storage, max_channels;
    uint64_t send_info, send_data, return_info, return_data;
    uint32_t sample_size, total, count;
} __attribute__((packed)) fx_aux_in;
_Static_assert(sizeof(fx_delay_in) == 0x35 && sizeof(fx_reverb_in) == 0x41 && sizeof(fx_i3dl2_in) == 0x49, "effect layouts");
_Static_assert(sizeof(fx_biquad_in) == 0x18 && sizeof(fx_aux_in) == 0x6c, "effect layouts");

typedef struct { float *b; unsigned size, at, delay; } fx_line;   // at: where the next sample goes
typedef struct { fx_line l; float rate; } fx_allpass;
typedef struct {
    int type;
    uint8_t status;
    size_t cells;                              // room behind the struct for the delay lines
    union {
        struct { fx_line line[FX_CH]; float z[FX_CH], own, cross, low; } delay;
        struct {
            fx_line pre, center, net[4];
            fx_allpass ap[4], ap2[4];           // ap2: the I3DL2 reverb only
            unsigned early_at[20], late_at;
            float early[20], direct[4], back[4], echo[4], last[4], late, reflect, pre_in, pre_back, pre_last;
        } reverb;
        float biquad[FX_CH][4];
    };
    float mem[];
} fx_state;

static float line_tap(const fx_line *l, unsigned back) { return l->b[back <= l->at ? l->at - back : l->at + l->size - back]; }
static void line_put(fx_line *l, float x) { l->b[l->at] = x; if (++l->at == l->size) l->at = 0; }
static float line_step(fx_line *l, float x) { float y = line_tap(l, l->delay); line_put(l, x); return y; }
static float allpass(fx_allpass *a, float x) {
    float y = line_tap(&a->l, a->l.delay), v = x - a->rate * y;
    line_put(&a->l, v);
    return y + v * a->rate;
}
static unsigned fx_samples(unsigned khz, float ms) { return (unsigned)(fminf(khz * ms, 1e8f) + 0.5f); }
static void line_delay(fx_line *l, unsigned n) { l->delay = n < 1 ? 1 : n < l->size ? n : l->size - 1; }
// A zero maximum still needs the minimum one-sample tap and the write position.
static unsigned line_cells(unsigned khz, float ms) { return fx_samples(khz, ms) + 2; }
static float *line_make(fx_line *l, float *mem, unsigned khz, float ms) {
    *l = (fx_line){mem, line_cells(khz, ms), 0, 0};          // one cell more than the longest tap (delay + 1)
    line_delay(l, l->size - 2);
    return mem + l->size;
}
static float q14(int32_t v) { return (float)v / 16384; }
static float pow10_down(float x) { return x >= 0 ? 1 : x <= -5.3f ? 0 : powf(10, x); }   // the range of the console's table

static const float net_ms[5][4] = {{53.953247f, 79.192566f, 116.238770f, 130.615295f}, {53.953247f, 79.192566f, 116.238770f, 170.615295f},
    {5, 10, 5, 10}, {47.03f, 71, 103, 170}, {53.953247f, 79.192566f, 116.238770f, 170.615295f}};
static const float ap_ms[5][4] = {{7, 9, 13, 17}, {7, 9, 13, 17}, {1, 1, 1, 1}, {7, 7, 13, 9}, {7, 9, 13, 17}};
static const float early_ms[5][10] = {{0, 3.5f, 2.8f, 3.9f, 2.7f, 13.4f, 7.9f, 8.4f, 9.9f, 12}, {0, 11.8f, 5.5f, 11.2f, 10.4f, 38.1f, 22.2f, 29.6f, 21.2f, 24.8f},
    {0, 41.5f, 20.5f, 41.3f, 0, 29.5f, 33.8f, 45.2f, 46.8f, 0}, {33.1f, 43.3f, 22.8f, 37.9f, 14.9f, 35.3f, 17.9f, 34.2f, 0, 43.3f}, {0}};
static const float early_gain[5][10] = {{.70f, .68f, .70f, .68f, .70f, .68f, .70f, .68f, .68f, .68f}, {.70f, .68f, .70f, .68f, .70f, .68f, .68f, .68f, .68f, .68f},
    {.50f, .70f, .70f, .68f, .50f, .68f, .68f, .70f, .68f, 0}, {.93f, .92f, .87f, .86f, .94f, .81f, .80f, .77f, .76f, .65f}, {0}};
static const float pre_ms[5] = {12.5f, 40, 50, 50, 0};
static const float net3_min[4] = {5, 6, 13, 14}, net3_max[4] = {45.704f, 82.782f, 149.94f, 271.58f};
static const float ap3_ms[2][4] = {{17, 13, 9, 7}, {19, 11, 10, 6}};
static const float early3_s[20] = {.017136f, .059154f, .16173f, .39019f, .42526f, .45541f, .68974f, .74591f, .83384f, .8595f,
    0, .075024f, .16879f, .2999f, .33744f, .3719f, .59901f, .71674f, .81786f, .85166f};
static const float early3_gain[20] = {.67096f, .61027f, 1, .35680f, .68361f, .65978f, .51939f, .24712f, .45945f, .45021f,
    .64196f, .54879f, .92925f, .38270f, .72867f, .69794f, .5464f, .24563f, .45214f, .44042f};

// Is this parameter one the console takes? The mix's own channels are checked by the caller.
static int fx_valid(int type, const void *p) {
    if (type == FX_BIQUAD) return ((const fx_biquad_in *)p)->channels <= FX_CH;
    if (type == FX_AUX) return ((const fx_aux_in *)p)->channels <= 24;
    fx_io io; memcpy(&io, p, sizeof io);
    if (io.channels != 1 && io.channels != 2 && io.channels != 4 && io.channels != 6) return 0;
    if (type == FX_DELAY) return ((const fx_delay_in *)p)->max_ms <= FX_DELAY_MAX_MS;
    if (type == FX_REVERB) { const fx_reverb_in *r = p; return r->early_mode < 5 && r->late_mode < 5 && r->decay > 0 && r->hf_ratio > 0; }
    const fx_i3dl2_in *r = p;
    return r->decay > 0 && r->hf_ratio > 0 && r->hf_reference > 0 && isfinite(r->room + r->reflections + r->reverb + r->room_hf + r->density + r->dry) &&
        isfinite(r->diffusion) && r->reflection_delay >= 0 && r->reverb_delay >= 0 && r->density >= 0 && r->density <= 100;
}
static size_t fx_cells(int type, const void *p, unsigned khz) {
    float ms = 0;
    if (type == FX_DELAY) { const fx_delay_in *d = p; return line_cells(khz, d->max_ms) * d->io.channels; }
    if (type == FX_REVERB) { ms = 350 + 5; for (int i = 0; i < 4; i++) ms += net_ms[4][i] + ap_ms[4][i]; }
    else if (type == FX_I3DL2) { ms = 400 + 5; for (int i = 0; i < 4; i++) ms += net3_max[i] + ap3_ms[0][i] + ap3_ms[1][i]; }
    return ms ? fx_samples(khz, ms) + 64 : 0;
}
// The feedback of a one-pole low pass that leaves `keep` at the angle whose cosine is c
static float low_pole(float keep, float c) {
    float a = 1 - keep, b = 2 - 2 * keep * c;
    return (b - sqrtf(b * b - 4 * a * a)) / (2 * a);
}
static void fx_change(fx_state *s, const void *in, unsigned khz) {
    if (s->type == FX_DELAY) {
        const fx_delay_in *p = in;
        float fb = q14(p->feedback) * 0.98f, spread = q14(p->spread);
        s->delay.own = (1 - spread) * fb;
        s->delay.cross = spread * fb * (p->io.channels >= 4 ? 0.5f : 1);
        s->delay.low = 0.95f * q14(p->lowpass);
    } else if (s->type == FX_REVERB) {
        const fx_reverb_in *p = in;
        float pre = q14(p->pre_ms), hf = q14(p->hf_ratio);
        unsigned most = s->reverb.pre.size - 2;
        for (int i = 0; i < 10; i++) {
            unsigned n = fx_samples(khz, early_ms[p->early_mode][i] + pre);
            s->reverb.early_at[i] = (n < most ? n : most) + 1;
            s->reverb.early[i] = early_gain[p->early_mode][i] * q14(p->early_gain) * (p->io.channels == 2 && (i == 4 || i == 5) ? 0.5f : 1);
        }
        unsigned n = fx_samples(khz, pre_ms[p->early_mode] + pre);
        s->reverb.late_at = (n < most ? n : most) + 1;
        for (int i = 0; i < 4; i++) {
            line_delay(&s->reverb.net[i], fx_samples(khz, net_ms[p->late_mode][i]));
            line_delay(&s->reverb.ap[i].l, fx_samples(khz, ap_ms[p->late_mode][i]));
            float t = -3.0f * (s->reverb.net[i].delay + s->reverb.ap[i].l.delay) / (q14(p->decay) * khz * 1000);
            float back = hf < 0.995f ? low_pole(pow10_down((1 / hf - 1) * 2 * t), cosf(2 * (float)M_PI * 5 / khz)) : 0;
            s->reverb.direct[i] = pow10_down(t) * (1 - back) * 0.7071f;
            s->reverb.back[i] = back;
            s->reverb.last[i] = 0;
            s->reverb.ap[i].rate = 0.6f * (1 - q14(p->color));
        }
    } else if (s->type == FX_I3DL2) {
        const fx_i3dl2_in *p = in;
        float rate = khz * 1000.0f, hf = pow10_down(p->room_hf / 2000);
        s->reverb.reflect = pow10_down((p->room + p->reflections) / 2000);
        s->reverb.late = pow10_down((p->room + p->reverb) / 2000);
        s->reverb.pre_back = hf < 1 ? low_pole(hf, cosf(2 * (float)M_PI * p->hf_reference / rate)) : 0;
        s->reverb.pre_in = 1 - s->reverb.pre_back;
        s->reverb.pre_last = 0;
        unsigned most = s->reverb.pre.size - 2, n = fx_samples(khz, 1000 * (p->reflection_delay + p->reverb_delay));
        s->reverb.late_at = (n < most ? n : most) + 1;
        float echo = 0.6f * p->diffusion * 0.01f, angle = (float)M_PI * p->hf_reference / rate;
        for (int i = 0; i < 4; i++) {
            line_delay(&s->reverb.net[i], fx_samples(khz, net3_min[i] + p->density / 100 * (net3_max[i] - net3_min[i])));
            float a = -60.0f * (s->reverb.net[i].delay + s->reverb.ap[i].l.delay + s->reverb.ap2[i].l.delay) / (p->decay * rate), b = a / p->hf_ratio;
            float c = cosf(angle) / sinf(angle), d = pow10_down((b - a) / 40), e = pow10_down((b + a) / 40) * 0.7071f;
            s->reverb.direct[i] = e * (d * c + 1) / (c + d);
            s->reverb.back[i] = e * (1 - d * c) / (c + d);
            s->reverb.echo[i] = (c - d) / (c + d);
            s->reverb.last[i] = 0;
            s->reverb.ap[i].rate = echo;
            s->reverb.ap2[i].rate = -0.9f * echo;
        }
        for (int i = 0; i < 20; i++) {
            n = fx_samples(khz, 1000 * (p->reflection_delay + early3_s[i] * (p->reverb_delay * 0.9998f + 0.02f)));
            s->reverb.early_at[i] = (n < most ? n : most) + 1;
            s->reverb.early[i] = early3_gain[i];
        }
    }
}
static void fx_reset(fx_state *s, const void *in, unsigned khz) {
    size_t cells = s->cells; int type = s->type;
    memset(s, 0, sizeof *s + cells * sizeof *s->mem);
    s->cells = cells; s->type = type;
    float *m = s->mem;
    if (type == FX_DELAY) {
        const fx_delay_in *p = in;
        for (int c = 0; c < p->io.channels; c++) {
            m = line_make(&s->delay.line[c], m, khz, p->max_ms);
            line_delay(&s->delay.line[c], fx_samples(khz, p->ms < p->max_ms ? p->ms : p->max_ms));
        }
    } else if (type == FX_REVERB || type == FX_I3DL2) {
        int three = type == FX_I3DL2;
        m = line_make(&s->reverb.pre, m, khz, three ? 400 : 350);
        m = line_make(&s->reverb.center, m, khz, 5);
        for (int i = 0; i < 4; i++) {
            m = line_make(&s->reverb.net[i], m, khz, three ? net3_max[i] : net_ms[4][i]);
            m = line_make(&s->reverb.ap[i].l, m, khz, three ? ap3_ms[0][i] : ap_ms[4][i]);
            if (three) m = line_make(&s->reverb.ap2[i].l, m, khz, ap3_ms[1][i]);
        }
    }
    fx_change(s, in, khz);
}
static void delay_run(fx_state *s, const fx_delay_in *p, float *const *in, float *const *out, unsigned n) {
    // Which channels feed each other: left and right; from four on, the neighbours around the listener
    static const int8_t near4[4][2] = {{1, 2}, {0, 3}, {0, 3}, {1, 2}}, near6[6][2] = {{2, 4}, {2, 5}, {0, 1}, {-1, -1}, {0, 5}, {1, 4}};
    int ch = p->io.channels;
    float gain = q14(p->in), wet = q14(p->wet), dry = q14(p->dry), low = s->delay.low, one_minus_low = 1.0f - low;
    float fb = q14(p->feedback), own = s->delay.own, cross_g = s->delay.cross;
    for (unsigned j = 0; j < n; j++) {
        float x[FX_CH], y[FX_CH];
        for (int c = 0; c < ch; c++) { x[c] = in[c][j]; y[c] = line_tap(&s->delay.line[c], s->delay.line[c].delay); }   // NOLINT(clang-analyzer-core.NullDereference): a running effect has a line for each of its channels (t_audren_service)
        for (int c = 0; c < ch; c++) {
            float v = x[c] * gain, cross = 0;
            if (ch == 1 || (ch == 6 && c == 3)) v += y[c] * fb;
            else {
                if (ch == 2) cross = y[!c];
                else { const int8_t *near = ch == 4 ? near4[c] : near6[c]; cross = y[near[0]] + y[near[1]]; }
                v += y[c] * own + cross * cross_g;
            }
            s->delay.z[c] = low * s->delay.z[c] + v * one_minus_low;
            line_put(&s->delay.line[c], s->delay.z[c]);
            out[c][j] = x[c] * dry + y[c] * wet;
        }
    }
}
static void net_turn(const float *e, float *f) {
    f[0] = e[2] + e[1]; f[1] = -e[0] - e[3]; f[2] = e[0] - e[3]; f[3] = e[1] - e[2];
}
#if defined(__aarch64__)
static inline float32x4_t net_turn_neon(float32x4_t ve) {
    float32x2_t e01 = vget_low_f32(ve);
    float32x2_t e32 = vrev64_f32(vget_high_f32(ve));
    float32x2_t sum = vadd_f32(e01, e32);   // {e0+e3, e1+e2}
    float32x2_t dif = vsub_f32(e01, e32);   // {e0-e3, e1-e2}
    const float32x2_t sgn = {-1.0f, 1.0f};
    float32x2_t f01 = vrev64_f32(vmul_f32(sum, sgn));   // {e1+e2, -(e0+e3)}
    return vcombine_f32(f01, dif);
}
static inline const float *line_tap_ptr(const fx_line *l) {
    unsigned at = l->at, d = l->delay;
    return &l->b[d <= at ? at - d : at + l->size - d];
}
static inline float *line_put_ptr(fx_line *l) {
    unsigned at = l->at;
    float *p = &l->b[at];
    l->at = (at + 1 == l->size) ? 0 : at + 1;
    return p;
}
static inline float32x4_t line_tap4_neon(const fx_line l[4]) {
    float32x4_t v = vdupq_n_f32(0.0f);
    v = vld1q_lane_f32(line_tap_ptr(&l[0]), v, 0);
    v = vld1q_lane_f32(line_tap_ptr(&l[1]), v, 1);
    v = vld1q_lane_f32(line_tap_ptr(&l[2]), v, 2);
    v = vld1q_lane_f32(line_tap_ptr(&l[3]), v, 3);
    return v;
}
static inline void line_put4_neon(fx_line l[4], float32x4_t v) {
    vst1q_lane_f32(line_put_ptr(&l[0]), v, 0);
    vst1q_lane_f32(line_put_ptr(&l[1]), v, 1);
    vst1q_lane_f32(line_put_ptr(&l[2]), v, 2);
    vst1q_lane_f32(line_put_ptr(&l[3]), v, 3);
}
static inline float32x4_t allpass4_neon(fx_allpass a[4], float32x4_t vx, float32x4_t vrate) {
    float32x4_t vy = vdupq_n_f32(0.0f);
    vy = vld1q_lane_f32(line_tap_ptr(&a[0].l), vy, 0);
    vy = vld1q_lane_f32(line_tap_ptr(&a[1].l), vy, 1);
    vy = vld1q_lane_f32(line_tap_ptr(&a[2].l), vy, 2);
    vy = vld1q_lane_f32(line_tap_ptr(&a[3].l), vy, 3);
    float32x4_t vv = vfmsq_f32(vx, vrate, vy);
    vst1q_lane_f32(line_put_ptr(&a[0].l), vv, 0);
    vst1q_lane_f32(line_put_ptr(&a[1].l), vv, 1);
    vst1q_lane_f32(line_put_ptr(&a[2].l), vv, 2);
    vst1q_lane_f32(line_put_ptr(&a[3].l), vv, 3);
    return vfmaq_f32(vy, vv, vrate);
}
#endif
static void reverb_run(fx_state *s, const fx_reverb_in *p, float *const *in, float *const *out, unsigned n) {
    static const uint8_t early_to[7][10] = {[1] = {0}, [2] = {0, 0, 1, 1, 0, 1, 0, 0, 1, 1}, [4] = {0, 0, 1, 1, 0, 1, 2, 2, 3, 3}, [6] = {0, 0, 1, 1, 4, 4, 2, 2, 3, 3}};
    static const int8_t late_to[7][4] = {[1] = {0, 0, 0, 0}, [2] = {0, 0, 1, 1}, [4] = {0, 1, 2, 3}, [6] = {0, 1, 2, 3}};
    static const uint8_t late_from[7][4] = {[1] = {0, 1, 2, 3}, [2] = {2, 0, 3, 1}, [4] = {0, 1, 2, 3}, [6] = {0, 1, 2, 3}};
    int ch = p->io.channels;
    float send = q14(p->reverb_gain), late = q14(p->late_gain), wet = q14(p->wet), dry = q14(p->dry);
    float *pre_b = s->reverb.pre.b;
    unsigned pre_sz = s->reverb.pre.size, pre_at = s->reverb.pre.at, late_at = s->reverb.late_at;
#if defined(__aarch64__)
    float32x4_t vdirect = vld1q_f32(s->reverb.direct);
    float32x4_t vback = vld1q_f32(s->reverb.back);
    float32x4_t vlast = vld1q_f32(s->reverb.last);
    float ap_r[4] = {s->reverb.ap[0].rate, s->reverb.ap[1].rate, s->reverb.ap[2].rate, s->reverb.ap[3].rate};
    float32x4_t vap_rate = vld1q_f32(ap_r);
#endif
    for (unsigned j = 0; j < n; j++) {
        float y[FX_CH] = {0}, x[FX_CH], sum = 0, e[4];
        for (int i = 0; i < 10; i++) {
            unsigned d = s->reverb.early_at[i];
            float v = pre_b[d <= pre_at ? pre_at - d : pre_at + pre_sz - d] * s->reverb.early[i];
            y[early_to[ch][i]] += v;
            if (ch == 6) y[5] += 0.2f * v;
        }
        for (int c = 0; c < ch; c++) { x[c] = in[c][j]; sum += x[c]; }
        pre_b[pre_at] = sum * send;
        if (++pre_at == pre_sz) pre_at = 0;
        float v = pre_b[late_at <= pre_at ? pre_at - late_at : pre_at + pre_sz - late_at] * late;
#if defined(__aarch64__)
        float32x4_t vnet = line_tap4_neon(s->reverb.net);
        float32x4_t ve = vfmaq_f32(vmulq_f32(vnet, vdirect), vlast, vback);
        vlast = ve;
        float32x4_t vf = vaddq_f32(net_turn_neon(ve), vdupq_n_f32(v));
        ve = allpass4_neon(s->reverb.ap, vf, vap_rate);
        line_put4_neon(s->reverb.net, ve);
        vst1q_f32(e, ve);
#else
        float f[4];
        for (int i = 0; i < 4; i++) {
            fx_line *l = &s->reverb.net[i];
            e[i] = s->reverb.last[i] = line_tap(l, l->delay) * s->reverb.direct[i] + s->reverb.last[i] * s->reverb.back[i];
        }
        net_turn(e, f);
        for (int i = 0; i < 4; i++) { e[i] = allpass(&s->reverb.ap[i], f[i] + v); line_put(&s->reverb.net[i], e[i]); }
#endif
        for (int i = 0; i < 4; i++) y[late_to[ch][i]] += e[late_from[ch][i]];
        if (ch == 6) { y[5] += e[3]; y[4] += line_step(&s->reverb.center, (e[2] - e[3]) * 0.5f); }
        for (int c = 0; c < ch; c++) out[c][j] = y[c] * wet + x[c] * dry;
    }
    s->reverb.pre.at = pre_at;
#if defined(__aarch64__)
    vst1q_f32(s->reverb.last, vlast);
#endif
}
static void i3dl2_run(fx_state *s, const fx_i3dl2_in *p, float *const *in, float *const *out, unsigned n) {
    static const uint8_t early_to[7][20] = {[1] = {0}, [2] = {0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1},
        [4] = {0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 3, 3, 3}, [6] = {4, 0, 0, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 3, 3, 3}};
    int ch = p->io.channels;
    float early_r[20];
    for (int i = 0; i < 20; i++) early_r[i] = s->reverb.early[i] * s->reverb.reflect;
    float *pre_b = s->reverb.pre.b;
    unsigned pre_sz = s->reverb.pre.size, pre_at = s->reverb.pre.at, late_at = s->reverb.late_at;
    float late_g = s->reverb.late, pre_in = s->reverb.pre_in, pre_back = s->reverb.pre_back, pre_last = s->reverb.pre_last;
    float dry = p->dry;
#if defined(__aarch64__)
    float32x4_t vdirect = vld1q_f32(s->reverb.direct);
    float32x4_t vback = vld1q_f32(s->reverb.back);
    float32x4_t vecho = vld1q_f32(s->reverb.echo);
    float32x4_t vlast = vld1q_f32(s->reverb.last);
    float ap_r[4] = {s->reverb.ap[0].rate, s->reverb.ap[1].rate, s->reverb.ap[2].rate, s->reverb.ap[3].rate};
    float ap2_r[4] = {s->reverb.ap2[0].rate, s->reverb.ap2[1].rate, s->reverb.ap2[2].rate, s->reverb.ap2[3].rate};
    float32x4_t vap_rate = vld1q_f32(ap_r), vap2_rate = vld1q_f32(ap2_r);
#endif
    for (unsigned j = 0; j < n; j++) {
        float y[FX_CH] = {0}, x[FX_CH], sum = 0, e[4];
        float late = pre_b[late_at <= pre_at ? pre_at - late_at : pre_at + pre_sz - late_at] * late_g;
        for (int i = 0; i < 20; i++) {
            unsigned d = s->reverb.early_at[i];
            float v = pre_b[d <= pre_at ? pre_at - d : pre_at + pre_sz - d] * early_r[i];
            y[early_to[ch][i]] += v;
            if (ch == 6) y[5] += v;
        }
        for (int c = 0; c < ch; c++) { x[c] = in[c][j]; sum += x[c]; }
        pre_last = sum * pre_in + pre_last * pre_back;
        pre_b[pre_at] = pre_last;
        if (++pre_at == pre_sz) pre_at = 0;
#if defined(__aarch64__)
        float32x4_t vnet = line_tap4_neon(s->reverb.net);
        float32x4_t ve = vfmaq_f32(vlast, vnet, vdirect);
        vlast = vfmaq_f32(vmulq_f32(vnet, vback), ve, vecho);
        float32x4_t vf = vaddq_f32(net_turn_neon(ve), vdupq_n_f32(late));
        ve = allpass4_neon(s->reverb.ap2, allpass4_neon(s->reverb.ap, vf, vap_rate), vap2_rate);
        line_put4_neon(s->reverb.net, ve);
        vst1q_f32(e, ve);
#else
        float f[4];
        for (int i = 0; i < 4; i++) {
            float v = line_tap(&s->reverb.net[i], s->reverb.net[i].delay);
            e[i] = v * s->reverb.direct[i] + s->reverb.last[i];
            s->reverb.last[i] = v * s->reverb.back[i] + e[i] * s->reverb.echo[i];
        }
        net_turn(e, f);
        for (int i = 0; i < 4; i++) { e[i] = allpass(&s->reverb.ap2[i], allpass(&s->reverb.ap[i], late + f[i])); line_put(&s->reverb.net[i], e[i]); }
#endif
        if (ch == 1) y[0] += e[0] + e[1];
        else for (int c = 0; c < ch && c < 4; c++) y[c] += e[c];
        if (ch == 6) { y[5] += e[3]; y[4] += line_step(&s->reverb.center, (e[2] - e[3]) * 0.5f); }
        for (int c = 0; c < ch; c++) out[c][j] = y[c] + x[c] * dry;
    }
    s->reverb.pre.at = pre_at;
    s->reverb.pre_last = pre_last;
#if defined(__aarch64__)
    vst1q_f32(s->reverb.last, vlast);
#endif
}
static void biquad_run_scalar(const int16_t *k, float *h, const float *in, float *out, unsigned n) {
    float x1 = h[0], x2 = h[1], y1 = h[2], y2 = h[3];
    for (unsigned j = 0; j < n; j++) {
        float x = in[j];
        float y = (k[0] * x + k[1] * x1 + k[2] * x2 + k[3] * y1 + k[4] * y2) * (1.0f / 16384.0f);
        if (!isfinite(y)) y = 0;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        out[j] = y;
    }
    h[0] = x1; h[1] = x2; h[2] = y1; h[3] = y2;
}
static void biquad_run(const int16_t *k, float *h, const float *in, float *out, unsigned n) {
#if defined(__aarch64__)
    // Block-wise NEON feedforward + branchless finiteness check (eliminates per-sample isfinite() branch).
    // If any output in the chunk is non-finite (Inf/NaN), falls back to exact per-sample scalar biquad.
    const float b0 = (float)k[0] * (1.0f / 16384.0f);
    const float b1 = (float)k[1] * (1.0f / 16384.0f);
    const float b2 = (float)k[2] * (1.0f / 16384.0f);
    const float a1 = (float)k[3] * (1.0f / 16384.0f);
    const float a2 = (float)k[4] * (1.0f / 16384.0f);
    const int is_fir = (k[3] == 0 && k[4] == 0);
    const uint32x4_t exp_mask = vdupq_n_u32(0x7f800000u);
    float ff[256];
    for (unsigned base = 0; base < n; base += 256) {
        unsigned m = n - base < 256 ? n - base : 256;
        const float *pin = in + base;
        float *pout = out + base;
        float x1 = h[0], x2 = h[1], y1 = h[2], y2 = h[3];
        // Precompute feedforward ff[j] = b0*x[j] + b1*x[j-1] + b2*x[j-2] in 4-wide NEON.
        unsigned j = 0;
        if (m >= 4) {
            float32x4_t prev = {0.0f, 0.0f, x2, x1};
            for (; j + 4 <= m; j += 4) {
                float32x4_t vx0 = vld1q_f32(pin + j);
                float32x4_t vx1 = vextq_f32(prev, vx0, 3);
                float32x4_t vx2 = vextq_f32(prev, vx0, 2);
                float32x4_t vf = vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(vx0, b0), vx1, b1), vx2, b2);
                vst1q_f32(ff + j, vf);
                prev = vx0;
            }
            x1 = pin[j - 1];
            x2 = pin[j - 2];
        }
        for (; j < m; j++) {
            float x = pin[j];
            ff[j] = b0 * x + b1 * x1 + b2 * x2;
            x2 = x1; x1 = x;
        }
        uint32x4_t vbad = vdupq_n_u32(0);
        if (is_fir) {
            unsigned i = 0;
            for (; i + 4 <= m; i += 4) {
                float32x4_t vy = vld1q_f32(ff + i);
                vbad = vorrq_u32(vbad, vceqq_u32(vandq_u32(vreinterpretq_u32_f32(vy), exp_mask), exp_mask));
            }
            int sbad = vmaxvq_u32(vbad) != 0;
            for (; i < m; i++) if (!isfinite(ff[i])) sbad = 1;
            if (__builtin_expect(sbad, 0)) {
                biquad_run_scalar(k, h, pin, pout, m);
                continue;
            }
            memcpy(pout, ff, m * sizeof(float));
            if (m >= 2) { y1 = ff[m - 1]; y2 = ff[m - 2]; }
            else if (m == 1) { y2 = y1; y1 = ff[0]; }
            h[0] = x1; h[1] = x2; h[2] = y1; h[3] = y2;
            continue;
        }
        // IIR recurrence using precomputed feedforward (2 FMAs per sample, zero per-sample branches).
        unsigned i = 0;
        for (; i + 4 <= m; i += 4) {
            float r0 = ff[i + 0] + a1 * y1 + a2 * y2;
            float r1 = ff[i + 1] + a1 * r0 + a2 * y1;
            float r2 = ff[i + 2] + a1 * r1 + a2 * r0;
            float r3 = ff[i + 3] + a1 * r2 + a2 * r1;
            y2 = r2; y1 = r3;
            float32x4_t vy = {r0, r1, r2, r3};
            vst1q_f32(ff + i, vy);
            vbad = vorrq_u32(vbad, vceqq_u32(vandq_u32(vreinterpretq_u32_f32(vy), exp_mask), exp_mask));
        }
        int sbad = vmaxvq_u32(vbad) != 0;
        for (; i < m; i++) {
            float r0 = ff[i] + a1 * y1 + a2 * y2;
            y2 = y1; y1 = r0;
            ff[i] = r0;
            if (!isfinite(r0)) sbad = 1;
        }
        if (__builtin_expect(sbad, 0)) {
            biquad_run_scalar(k, h, pin, pout, m);
            continue;
        }
        memcpy(pout, ff, m * sizeof(float));
        h[0] = x1; h[1] = x2; h[2] = y1; h[3] = y2;
    }
#else
    biquad_run_scalar(k, h, in, out, n);
#endif
}
// 4-channel parallel NEON biquad: processes 4 channels sharing coefficients k[0..4] simultaneously in float32x4_t,
// hiding IIR latency across channels with branchless per-sample Inf/NaN zeroing.
static void biquad_run4(const int16_t *k, float *h0, float *h1, float *h2, float *h3,
                        const float *in0, const float *in1, const float *in2, const float *in3,
                        float *out0, float *out1, float *out2, float *out3, unsigned n) {
#if defined(__aarch64__)
    const float b0 = (float)k[0] * (1.0f / 16384.0f);
    const float b1 = (float)k[1] * (1.0f / 16384.0f);
    const float b2 = (float)k[2] * (1.0f / 16384.0f);
    const float a1 = (float)k[3] * (1.0f / 16384.0f);
    const float a2 = (float)k[4] * (1.0f / 16384.0f);
    const uint32x4_t exp_mask = vdupq_n_u32(0x7f800000u);
    float32x4_t vx1 = {h0[0], h1[0], h2[0], h3[0]};
    float32x4_t vx2 = {h0[1], h1[1], h2[1], h3[1]};
    float32x4_t vy1 = {h0[2], h1[2], h2[2], h3[2]};
    float32x4_t vy2 = {h0[3], h1[3], h2[3], h3[3]};
    for (unsigned j = 0; j < n; j++) {
        float32x4_t vx = {in0[j], in1[j], in2[j], in3[j]};
        float32x4_t vy = vmulq_n_f32(vx, b0);
        vy = vfmaq_n_f32(vy, vx1, b1);
        vy = vfmaq_n_f32(vy, vx2, b2);
        vy = vfmaq_n_f32(vy, vy1, a1);
        vy = vfmaq_n_f32(vy, vy2, a2);
        uint32x4_t bad = vceqq_u32(vandq_u32(vreinterpretq_u32_f32(vy), exp_mask), exp_mask);
        vy = vreinterpretq_f32_u32(vbicq_u32(vreinterpretq_u32_f32(vy), bad));
        vx2 = vx1; vx1 = vx; vy2 = vy1; vy1 = vy;
        out0[j] = vgetq_lane_f32(vy, 0);
        out1[j] = vgetq_lane_f32(vy, 1);
        out2[j] = vgetq_lane_f32(vy, 2);
        out3[j] = vgetq_lane_f32(vy, 3);
    }
    h0[0] = vgetq_lane_f32(vx1, 0); h1[0] = vgetq_lane_f32(vx1, 1); h2[0] = vgetq_lane_f32(vx1, 2); h3[0] = vgetq_lane_f32(vx1, 3);
    h0[1] = vgetq_lane_f32(vx2, 0); h1[1] = vgetq_lane_f32(vx2, 1); h2[1] = vgetq_lane_f32(vx2, 2); h3[1] = vgetq_lane_f32(vx2, 3);
    h0[2] = vgetq_lane_f32(vy1, 0); h1[2] = vgetq_lane_f32(vy1, 1); h2[2] = vgetq_lane_f32(vy1, 2); h3[2] = vgetq_lane_f32(vy1, 3);
    h0[3] = vgetq_lane_f32(vy2, 0); h1[3] = vgetq_lane_f32(vy2, 1); h2[3] = vgetq_lane_f32(vy2, 2); h3[3] = vgetq_lane_f32(vy2, 3);
#else
    biquad_run(k, h0, in0, out0, n);
    biquad_run(k, h1, in1, out1, n);
    biquad_run(k, h2, in2, out2, n);
    biquad_run(k, h3, in3, out3, n);
#endif
}
// 2-channel parallel NEON biquad for stereo voices / effects.
static void biquad_run2(const int16_t *k, float *h0, float *h1,
                        const float *in0, const float *in1, float *out0, float *out1, unsigned n) {
#if defined(__aarch64__)
    const float b0 = (float)k[0] * (1.0f / 16384.0f);
    const float b1 = (float)k[1] * (1.0f / 16384.0f);
    const float b2 = (float)k[2] * (1.0f / 16384.0f);
    const float a1 = (float)k[3] * (1.0f / 16384.0f);
    const float a2 = (float)k[4] * (1.0f / 16384.0f);
    const uint32x2_t exp_mask = vdup_n_u32(0x7f800000u);
    float32x2_t vx1 = {h0[0], h1[0]};
    float32x2_t vx2 = {h0[1], h1[1]};
    float32x2_t vy1 = {h0[2], h1[2]};
    float32x2_t vy2 = {h0[3], h1[3]};
    for (unsigned j = 0; j < n; j++) {
        float32x2_t vx = {in0[j], in1[j]};
        float32x2_t vy = vmul_n_f32(vx, b0);
        vy = vfma_n_f32(vy, vx1, b1);
        vy = vfma_n_f32(vy, vx2, b2);
        vy = vfma_n_f32(vy, vy1, a1);
        vy = vfma_n_f32(vy, vy2, a2);
        uint32x2_t bad = vceq_u32(vand_u32(vreinterpret_u32_f32(vy), exp_mask), exp_mask);
        vy = vreinterpret_f32_u32(vbic_u32(vreinterpret_u32_f32(vy), bad));
        vx2 = vx1; vx1 = vx; vy2 = vy1; vy1 = vy;
        out0[j] = vget_lane_f32(vy, 0);
        out1[j] = vget_lane_f32(vy, 1);
    }
    h0[0] = vget_lane_f32(vx1, 0); h1[0] = vget_lane_f32(vx1, 1);
    h0[1] = vget_lane_f32(vx2, 0); h1[1] = vget_lane_f32(vx2, 1);
    h0[2] = vget_lane_f32(vy1, 0); h1[2] = vget_lane_f32(vy1, 1);
    h0[3] = vget_lane_f32(vy2, 0); h1[3] = vget_lane_f32(vy2, 1);
#else
    biquad_run(k, h0, in0, out0, n);
    biquad_run(k, h1, in1, out1, n);
#endif
}
static fx_state *fx_new(int type, const void *in, unsigned khz) {
    size_t cells = fx_cells(type, in, khz);
    fx_state *s = calloc(1, sizeof *s + cells * sizeof *s->mem);
    if (s) { s->type = type; s->cells = cells; }
    return s;
}
// status: the parameter's own, or FX_INIT until the effect has run once
static void fx_run(fx_state *s, const void *p, int status, float *const *in, float *const *out, unsigned n, unsigned khz) {
    if (status == FX_INIT) fx_reset(s, p, khz);
    else if (status == FX_CHANGED) fx_change(s, p, khz);
    if (s->type == FX_DELAY) delay_run(s, p, in, out, n);
    else if (s->type == FX_REVERB) reverb_run(s, p, in, out, n);
    else if (s->type == FX_I3DL2) i3dl2_run(s, p, in, out, n);
}
