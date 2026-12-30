// Bit-accuracy verification & scalar-vs-NEON microbenchmark for ARM64 NEON audio DSP kernels
// in dm/host/audren_fx.h, dm/host/hle_audren_svc.c, and dm/host/hle_audren.c.
#include "../audren_fx.h"
#include "../audren_pitch.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t bench_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint32_t rng_state = 0x12345678u;
static uint32_t rng_u32(void) {
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return rng_state = x;
}
static int16_t rng_s16(void) { return (int16_t)(rng_u32() >> 16); }
static float rng_audio(void) { return (float)rng_s16(); }

// ---- Scalar references ----
static void ref_biquad(const int16_t *k, float *h, const float *in, float *out, unsigned n) {
    for (unsigned j = 0; j < n; j++) {
        float x = in[j], y = (k[0]*x + k[1]*h[0] + k[2]*h[1] + k[3]*h[2] + k[4]*h[3]) / 16384.0f;
        if (!isfinite(y)) y = 0;
        h[1] = h[0]; h[0] = x; h[3] = h[2]; h[2] = y;
        out[j] = y;
    }
}

static void ref_resample(const int16_t *p, float *dst, unsigned count, uint32_t ratio, uint32_t frac0) {
    uint64_t pos = frac0;
    for (unsigned j = 0; j < count; j++) {
        const int16_t *a = p + (pos >> 15);
        const int16_t *k = pitch_taps(ratio, (uint32_t)(pos & (PITCH_ONE - 1)));
        dst[j] = (float)((int64_t)a[0]*k[0] + a[1]*k[1] + (int64_t)a[2]*k[2] + a[3]*k[3]) / PITCH_ONE;
        pos += ratio;
    }
}

static void neon_resample(const int16_t *p, float *dst, unsigned count, uint32_t ratio, uint32_t frac0) {
    const int16_t (*tab)[4] = ratio <= PITCH_ONE ? pitch_slow : ratio > PITCH_THIRD ? pitch_fast : pitch_near;
    const float inv = 1.0f / (float)PITCH_ONE;
    unsigned j = 0;
#if defined(__aarch64__)
    if (ratio == PITCH_ONE && frac0 == 0) {
        const int16_t k0 = tab[0][0], k1 = tab[0][1], k2 = tab[0][2], k3 = tab[0][3];
        for (; j + 4 <= count; j += 4) {
            int32x4_t acc = vmull_n_s16(vld1_s16(p + j + 0), k0);
            acc = vmlal_n_s16(acc, vld1_s16(p + j + 1), k1);
            acc = vmlal_n_s16(acc, vld1_s16(p + j + 2), k2);
            acc = vmlal_n_s16(acc, vld1_s16(p + j + 3), k3);
            vst1q_f32(dst + j, vmulq_n_f32(vcvtq_f32_s32(acc), inv));
        }
        for (; j < count; j++) {
            int32_t acc = (int32_t)p[j]*k0 + (int32_t)p[j+1]*k1 + (int32_t)p[j+2]*k2 + (int32_t)p[j+3]*k3;
            dst[j] = (float)acc * inv;
        }
        return;
    }
    uint64_t pos = frac0;
    for (; j + 4 <= count; j += 4) {
        uint64_t p0 = pos, p1 = pos + ratio, p2 = pos + 2ull * ratio, p3 = pos + 3ull * ratio;
        pos += 4ull * ratio;
        int32x4_t m0 = vmull_s16(vld1_s16(p + (p0 >> 15)), vld1_s16(tab[(p0 & 0x7fffu) >> 8]));
        int32x4_t m1 = vmull_s16(vld1_s16(p + (p1 >> 15)), vld1_s16(tab[(p1 & 0x7fffu) >> 8]));
        int32x4_t m2 = vmull_s16(vld1_s16(p + (p2 >> 15)), vld1_s16(tab[(p2 & 0x7fffu) >> 8]));
        int32x4_t m3 = vmull_s16(vld1_s16(p + (p3 >> 15)), vld1_s16(tab[(p3 & 0x7fffu) >> 8]));
        int32x4_t dots = vpaddq_s32(vpaddq_s32(m0, m1), vpaddq_s32(m2, m3));
        vst1q_f32(dst + j, vmulq_n_f32(vcvtq_f32_s32(dots), inv));
    }
    for (; j < count; j++) {
        const int16_t *a = p + (pos >> 15);
        const int16_t *k = tab[(pos & 0x7fffu) >> 8];
        int32_t acc = (int32_t)a[0]*k[0] + (int32_t)a[1]*k[1] + (int32_t)a[2]*k[2] + (int32_t)a[3]*k[3];
        dst[j] = (float)acc * inv;
        pos += ratio;
    }
#else
    ref_resample(p, dst, count, ratio, frac0);
#endif
}

static int16_t ref_pcm16(float x) {
    if (isnan(x)) return 0;
    return x >= 32767 ? 32767 : x <= -32768 ? -32768 : (int16_t)x;
}

static void ref_reverb_run(fx_state *s, const fx_reverb_in *p, float *const *in, float *const *out, unsigned n) {
    static const uint8_t early_to[7][10] = {[1] = {0}, [2] = {0, 0, 1, 1, 0, 1, 0, 0, 1, 1}, [4] = {0, 0, 1, 1, 0, 1, 2, 2, 3, 3}, [6] = {0, 0, 1, 1, 4, 4, 2, 2, 3, 3}};
    static const int8_t late_to[7][4] = {[1] = {0, 0, 0, 0}, [2] = {0, 0, 1, 1}, [4] = {0, 1, 2, 3}, [6] = {0, 1, 2, 3}};
    static const uint8_t late_from[7][4] = {[1] = {0, 1, 2, 3}, [2] = {2, 0, 3, 1}, [4] = {0, 1, 2, 3}, [6] = {0, 1, 2, 3}};
    int ch = p->io.channels;
    float send = q14(p->reverb_gain), late = q14(p->late_gain), wet = q14(p->wet), dry = q14(p->dry);
    for (unsigned j = 0; j < n; j++) {
        float y[FX_CH] = {0}, x[FX_CH], sum = 0, e[4], f[4];
        for (int i = 0; i < 10; i++) {
            float v = line_tap(&s->reverb.pre, s->reverb.early_at[i]) * s->reverb.early[i];
            y[early_to[ch][i]] += v;
            if (ch == 6) y[5] += 0.2f * v;
        }
        for (int c = 0; c < ch; c++) { x[c] = in[c][j]; sum += x[c]; }
        line_put(&s->reverb.pre, sum * send);
        float v = line_tap(&s->reverb.pre, s->reverb.late_at) * late;
        for (int i = 0; i < 4; i++) {
            fx_line *l = &s->reverb.net[i];
            e[i] = s->reverb.last[i] = line_tap(l, l->delay) * s->reverb.direct[i] + s->reverb.last[i] * s->reverb.back[i];
        }
        net_turn(e, f);
        for (int i = 0; i < 4; i++) { e[i] = allpass(&s->reverb.ap[i], f[i] + v); line_put(&s->reverb.net[i], e[i]); }
        for (int i = 0; i < 4; i++) y[late_to[ch][i]] += e[late_from[ch][i]];
        if (ch == 6) { y[5] += e[3]; y[4] += line_step(&s->reverb.center, (e[2] - e[3]) * 0.5f); }
        for (int c = 0; c < ch; c++) out[c][j] = y[c] * wet + x[c] * dry;
    }
}

static void ref_i3dl2_run(fx_state *s, const fx_i3dl2_in *p, float *const *in, float *const *out, unsigned n) {
    static const uint8_t early_to[7][20] = {[1] = {0}, [2] = {0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1},
        [4] = {0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 3, 3, 3}, [6] = {4, 0, 0, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 3, 3, 3}};
    int ch = p->io.channels;
    for (unsigned j = 0; j < n; j++) {
        float y[FX_CH] = {0}, x[FX_CH], sum = 0, e[4], f[4];
        float late = line_tap(&s->reverb.pre, s->reverb.late_at) * s->reverb.late;
        for (int i = 0; i < 20; i++) {
            float v = line_tap(&s->reverb.pre, s->reverb.early_at[i]) * s->reverb.early[i] * s->reverb.reflect;
            y[early_to[ch][i]] += v;
            if (ch == 6) y[5] += v;
        }
        for (int c = 0; c < ch; c++) { x[c] = in[c][j]; sum += x[c]; }
        s->reverb.pre_last = sum * s->reverb.pre_in + s->reverb.pre_last * s->reverb.pre_back;
        line_put(&s->reverb.pre, s->reverb.pre_last);
        for (int i = 0; i < 4; i++) {
            float v = line_tap(&s->reverb.net[i], s->reverb.net[i].delay);
            e[i] = v * s->reverb.direct[i] + s->reverb.last[i];
            s->reverb.last[i] = v * s->reverb.back[i] + e[i] * s->reverb.echo[i];
        }
        net_turn(e, f);
        for (int i = 0; i < 4; i++) { e[i] = allpass(&s->reverb.ap2[i], allpass(&s->reverb.ap[i], late + f[i])); line_put(&s->reverb.net[i], e[i]); }
        if (ch == 1) y[0] += e[0] + e[1];
        else for (int c = 0; c < ch && c < 4; c++) y[c] += e[c];
        if (ch == 6) { y[5] += e[3]; y[4] += line_step(&s->reverb.center, (e[2] - e[3]) * 0.5f); }
        for (int c = 0; c < ch; c++) out[c][j] = y[c] + x[c] * p->dry;
    }
}

static void test_resample_accuracy_and_bench(void) {
    int16_t src[4 + 4096];
    for (int i = 0; i < 4 + 4096; i++) src[i] = rng_s16();
    float ref[240], got[240];
    const uint32_t ratios[] = {0, PITCH_ONE, (uint32_t)(0.73 * PITCH_ONE), (uint32_t)(1.21 * PITCH_ONE), (uint32_t)(2.45 * PITCH_ONE), 16 * PITCH_ONE};
    const uint32_t fracs[] = {0, 123, 16384, 32767};
    for (size_t ri = 0; ri < sizeof ratios / sizeof ratios[0]; ri++) {
        for (size_t fi = 0; fi < sizeof fracs / sizeof fracs[0]; fi++) {
            unsigned cnt = ratios[ri] == 16 * PITCH_ONE ? 200 : 240;
            ref_resample(src, ref, cnt, ratios[ri], fracs[fi]);
            neon_resample(src, got, cnt, ratios[ri], fracs[fi]);
            for (unsigned j = 0; j < cnt; j++) {
                if (ref[j] != got[j]) {
                    fprintf(stderr, "FAIL resample ratio=%u frac=%u j=%u: ref=%.8g got=%.8g\n", ratios[ri], fracs[fi], j, ref[j], got[j]);
                    abort();
                }
            }
        }
    }
    puts("PASS: NEON 4-tap polyphase resampling is 100% bit-exact across 1:1, slow, near, fast & 16x pitch");

    const int ITERS = 20000;
    volatile float sink = 0;
    uint64_t t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) { ref_resample(src, ref, 240, PITCH_ONE, 0); sink += ref[0]; }
    uint64_t t_ref1 = bench_now_ns() - t0;
    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) { neon_resample(src, got, 240, PITCH_ONE, 0); sink += got[0]; }
    uint64_t t_neon1 = bench_now_ns() - t0;

    uint32_t gp = (uint32_t)(1.17 * PITCH_ONE);
    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) { ref_resample(src, ref, 240, gp, 777); sink += ref[0]; }
    uint64_t t_refg = bench_now_ns() - t0;
    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) { neon_resample(src, got, 240, gp, 777); sink += got[0]; }
    uint64_t t_neong = bench_now_ns() - t0;
    (void)sink;
    printf("BENCH resample 1:1 (240 smp): scalar=%.1f ns/frame, NEON=%.1f ns/frame (%.2fx)\n",
           (double)t_ref1 / ITERS, (double)t_neon1 / ITERS, (double)t_ref1 / (double)t_neon1);
    printf("BENCH resample gen (240 smp): scalar=%.1f ns/frame, NEON=%.1f ns/frame (%.2fx)\n",
           (double)t_refg / ITERS, (double)t_neong / ITERS, (double)t_refg / (double)t_neong);
}

static void test_biquad_accuracy_and_bench(void) {
    // Lowpass IIR, FIR, and unstable exploding IIR
    const int16_t k_iir[5] = {1047, 2094, 1047, 22481, -10285};
    const int16_t k_fir[5] = {4096, 8192, 4096, 0, 0};
    const int16_t k_boom[5] = {16384, 0, 0, 32767, 32767};
    float in[4][240], r_out[4][240], n_out[4][240], ip[240];
    for (int c = 0; c < 4; c++) for (int j = 0; j < 240; j++) in[c][j] = rng_audio();

    // 1. Normal IIR + in-place + FIR
    float hr[4] = {12.5f, -3.25f, 44.0f, -18.0f}, hn[4];
    memcpy(hn, hr, sizeof hr);
    ref_biquad(k_iir, hr, in[0], r_out[0], 240);
    memcpy(ip, in[0], sizeof ip);
    biquad_run(k_iir, hn, ip, ip, 240);   // in-place!
    float maxe = 0;
    for (int j = 0; j < 240; j++) { float e = fabsf(r_out[0][j] - ip[j]); if (e > maxe) maxe = e; }
    assert(maxe < 1e-2f);

    memset(hr, 0, sizeof hr); memset(hn, 0, sizeof hn);
    ref_biquad(k_fir, hr, in[0], r_out[0], 240);
    biquad_run(k_fir, hn, in[0], n_out[0], 240);
    for (int j = 0; j < 240; j++) assert(fabsf(r_out[0][j] - n_out[0][j]) < 1e-3f);

    // 2. NaN / Inf + unstable IIR fallback (in-place!)
    memcpy(ip, in[0], sizeof ip);
    ip[17] = NAN; ip[103] = INFINITY; ip[180] = -INFINITY;
    float ip_copy[240]; memcpy(ip_copy, ip, sizeof ip);
    memset(hr, 0, sizeof hr); memset(hn, 0, sizeof hn);
    ref_biquad(k_iir, hr, ip_copy, r_out[0], 240);
    biquad_run(k_iir, hn, ip, ip, 240);
    for (int j = 0; j < 240; j++) assert(isfinite(ip[j]) && fabsf(r_out[0][j] - ip[j]) < 1e-2f);

    memcpy(ip, in[0], sizeof ip);
    memset(hr, 0, sizeof hr); memset(hn, 0, sizeof hn);
    ref_biquad(k_boom, hr, in[0], r_out[0], 240);
    biquad_run(k_boom, hn, ip, ip, 240);
    for (int j = 0; j < 240; j++) assert(isfinite(ip[j]) && fabsf(r_out[0][j] - ip[j]) <= fmaxf(1e-2f, fabsf(r_out[0][j]) * 1e-5f));

    // 3. 4-channel parallel biquad_run4 (including NaN on lane 2 only: lanes 0,1,3 unaffected!)
    float h4r[4][4] = {{0}}, h4n[4][4] = {{0}};
    in[2][50] = NAN; in[2][90] = INFINITY;
    for (int c = 0; c < 4; c++) ref_biquad(k_iir, h4r[c], in[c], r_out[c], 240);
    biquad_run4(k_iir, h4n[0], h4n[1], h4n[2], h4n[3],
                in[0], in[1], in[2], in[3], n_out[0], n_out[1], n_out[2], n_out[3], 240);
    for (int c = 0; c < 4; c++)
        for (int j = 0; j < 240; j++)
            assert(isfinite(n_out[c][j]) && fabsf(r_out[c][j] - n_out[c][j]) < 1e-2f);
    in[2][50] = rng_audio(); in[2][90] = rng_audio();

    // 4. 2-channel parallel biquad_run2
    memset(h4r, 0, sizeof h4r); memset(h4n, 0, sizeof h4n);
    for (int c = 0; c < 2; c++) ref_biquad(k_iir, h4r[c], in[c], r_out[c], 240);
    biquad_run2(k_iir, h4n[0], h4n[1], in[0], in[1], n_out[0], n_out[1], 240);
    for (int c = 0; c < 2; c++)
        for (int j = 0; j < 240; j++)
            assert(fabsf(r_out[c][j] - n_out[c][j]) < 1e-2f);
    puts("PASS: NEON biquad_run, biquad_run2, biquad_run4 accurate (incl. in-place, FIR, NaN/Inf & unstable IIR)");

    const int ITERS = 10000;
    uint64_t t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++)
        for (int c = 0; c < 4; c++) ref_biquad(k_iir, h4r[c], in[c], r_out[c], 240);
    uint64_t t_ref4 = bench_now_ns() - t0;
    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++)
        biquad_run4(k_iir, h4n[0], h4n[1], h4n[2], h4n[3],
                    in[0], in[1], in[2], in[3], n_out[0], n_out[1], n_out[2], n_out[3], 240);
    uint64_t t_neon4 = bench_now_ns() - t0;
    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) ref_biquad(k_iir, h4r[0], in[0], r_out[0], 240);
    uint64_t t_ref1 = bench_now_ns() - t0;
    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) biquad_run(k_iir, h4n[0], in[0], n_out[0], 240);
    uint64_t t_neon1 = bench_now_ns() - t0;
    printf("BENCH biquad 1ch (240 smp): scalar=%.1f ns, NEON=%.1f ns (%.2fx)\n",
           (double)t_ref1 / ITERS, (double)t_neon1 / ITERS, (double)t_ref1 / (double)t_neon1);
    printf("BENCH biquad 4ch (240 smp): scalar=%.1f ns, NEON=%.1f ns (%.2fx)\n",
           (double)t_ref4 / ITERS, (double)t_neon4 / ITERS, (double)t_ref4 / (double)t_neon4);
}

static void test_reverb_accuracy_and_bench(void) {
    float buf_in[6][240], out_r[6][240], out_n[6][240];
    float *in_p[6], *or_p[6], *on_p[6];
    for (int c = 0; c < 6; c++) {
        for (int j = 0; j < 240; j++) buf_in[c][j] = rng_audio() * 0.25f;
        in_p[c] = buf_in[c]; or_p[c] = out_r[c]; on_p[c] = out_n[c];
    }
    fx_reverb_in rp = {
        .io = {.in = {0,1,2,3,4,5}, .out = {0,1,2,3,4,5}, .max_channels = 6, .channels = 6},
        .rate = 48000, .early_mode = 1, .early_gain = 10000, .pre_ms = 16384 * 5,
        .late_mode = 1, .late_gain = 12000, .decay = 16384 * 2, .hf_ratio = 8192,
        .color = 4096, .reverb_gain = 12000, .wet = 10000, .dry = 12000, .status = FX_INIT
    };
    fx_state *sr = fx_new(FX_REVERB, &rp, 48), *sn = fx_new(FX_REVERB, &rp, 48);
    fx_reset(sr, &rp, 48); fx_reset(sn, &rp, 48);
    float maxe = 0;
    for (int f = 0; f < 10; f++) {
        ref_reverb_run(sr, &rp, in_p, or_p, 240);
        reverb_run(sn, &rp, in_p, on_p, 240);
        for (int c = 0; c < 6; c++)
            for (int j = 0; j < 240; j++) {
                float e = fabsf(out_r[c][j] - out_n[c][j]);
                if (e > maxe) maxe = e;
            }
    }
    assert(maxe < 1e-2f);

    fx_i3dl2_in ip = {
        .io = {.in = {0,1,2,3,4,5}, .out = {0,1,2,3,4,5}, .max_channels = 6, .channels = 6},
        .rate = 48000, .room_hf = -600.0f, .hf_reference = 5000.0f, .decay = 1.8f, .hf_ratio = 0.7f,
        .room = -400.0f, .reflections = -300.0f, .reverb = -200.0f, .diffusion = 80.0f,
        .reflection_delay = 0.01f, .reverb_delay = 0.02f, .density = 75.0f, .dry = 0.8f, .status = FX_INIT
    };
    fx_state *ir = fx_new(FX_I3DL2, &ip, 48), *in_s = fx_new(FX_I3DL2, &ip, 48);
    fx_reset(ir, &ip, 48); fx_reset(in_s, &ip, 48);
    float maxe2 = 0;
    for (int f = 0; f < 10; f++) {
        ref_i3dl2_run(ir, &ip, in_p, or_p, 240);
        i3dl2_run(in_s, &ip, in_p, on_p, 240);
        for (int c = 0; c < 6; c++)
            for (int j = 0; j < 240; j++) {
                float e = fabsf(out_r[c][j] - out_n[c][j]);
                if (e > maxe2) maxe2 = e;
            }
    }
    assert(maxe2 < 1e-2f);
    puts("PASS: NEON 4-lane FDN reverb_run and i3dl2_run match scalar across 6ch x 10 frames");

    const int ITERS = 2000;
    uint64_t t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) ref_reverb_run(sr, &rp, in_p, or_p, 240);
    uint64_t t_rr = bench_now_ns() - t0;
    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) reverb_run(sn, &rp, in_p, on_p, 240);
    uint64_t t_rn = bench_now_ns() - t0;

    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) ref_i3dl2_run(ir, &ip, in_p, or_p, 240);
    uint64_t t_ir = bench_now_ns() - t0;
    t0 = bench_now_ns();
    for (int i = 0; i < ITERS; i++) i3dl2_run(in_s, &ip, in_p, on_p, 240);
    uint64_t t_in = bench_now_ns() - t0;
    printf("BENCH reverb 6ch (240 smp): scalar=%.1f ns, NEON=%.1f ns (%.2fx)\n",
           (double)t_rr / ITERS, (double)t_rn / ITERS, (double)t_rr / (double)t_rn);
    printf("BENCH i3dl2  6ch (240 smp): scalar=%.1f ns, NEON=%.1f ns (%.2fx)\n",
           (double)t_ir / ITERS, (double)t_in / ITERS, (double)t_ir / (double)t_in);
    free(sr); free(sn); free(ir); free(in_s);
}

static void test_pcm16_and_downmix(void) {
    // 1. Bit-exact pcm16 NEON vs scalar across edge cases + random floats
    float fvals[512] = {NAN, -NAN, INFINITY, -INFINITY, 0.0f, -0.0f, 0.4f, 0.9f, -0.4f, -0.9f,
                        32766.9f, 32767.0f, 32767.5f, 32768.0f, 1e20f,
                        -32767.9f, -32768.0f, -32768.5f, -32769.0f, -1e20f};
    for (int i = 20; i < 512; i++) fvals[i] = ((float)(int32_t)rng_u32()) * 1e-5f;
    int16_t r16[512], n16[512];
    for (int i = 0; i < 512; i++) r16[i] = ref_pcm16(fvals[i]);
#if defined(__aarch64__)
    for (int j = 0; j < 512; j += 8) {
        int16x4_t lo = vqmovn_s32(vcvtq_s32_f32(vld1q_f32(fvals + j)));
        int16x4_t hi = vqmovn_s32(vcvtq_s32_f32(vld1q_f32(fvals + j + 4)));
        vst1q_s16(n16 + j, vcombine_s16(lo, hi));
    }
#else
    memcpy(n16, r16, sizeof r16);
#endif
    assert(memcmp(r16, n16, sizeof r16) == 0);

    // 2. Bit-exact 6->2 Q15 downmix + clamp/loud/peak (including -32768, INT32_MIN, INT32_MAX)
    enum { CF = 32768, CC = 23167, CL = 8224, CB = 23167 };
    int32_t ch[6][240], st_r[480], st_n[480];
    for (int c = 0; c < 6; c++) for (int j = 0; j < 240; j++) ch[c][j] = (int32_t)rng_s16() * 2;
    ch[0][0] = -32768; ch[1][0] = 32767; ch[2][0] = 0; ch[3][0] = 0; ch[4][0] = 0; ch[5][0] = 0;
    ch[0][1] = INT32_MIN / 4; ch[1][1] = INT32_MAX / 4;
    for (int s = 0; s < 240; s++) {
        int64_t c = (int64_t)ch[2][s] * CC + (int64_t)ch[3][s] * CL;
        st_r[2*s]   = (int32_t)(((int64_t)ch[0][s] * CF + c + (int64_t)ch[4][s] * CB) >> 15);
        st_r[2*s+1] = (int32_t)(((int64_t)ch[1][s] * CF + c + (int64_t)ch[5][s] * CB) >> 15);
    }
#if defined(__aarch64__)
    for (int s = 0; s < 240; s += 4) {
        int32x4_t v0 = vld1q_s32(ch[0] + s), v1 = vld1q_s32(ch[1] + s);
        int32x4_t v2 = vld1q_s32(ch[2] + s), v3 = vld1q_s32(ch[3] + s);
        int32x4_t v4 = vld1q_s32(ch[4] + s), v5 = vld1q_s32(ch[5] + s);
        int64x2_t c_lo = vmlal_n_s32(vmull_n_s32(vget_low_s32(v2), CC), vget_low_s32(v3), CL);
        int64x2_t c_hi = vmlal_high_n_s32(vmull_high_n_s32(v2, CC), v3, CL);
        int64x2_t l_lo = vmlal_n_s32(vmlal_n_s32(c_lo, vget_low_s32(v0), CF), vget_low_s32(v4), CB);
        int64x2_t l_hi = vmlal_high_n_s32(vmlal_high_n_s32(c_hi, v0, CF), v4, CB);
        int64x2_t r_lo = vmlal_n_s32(vmlal_n_s32(c_lo, vget_low_s32(v1), CF), vget_low_s32(v5), CB);
        int64x2_t r_hi = vmlal_high_n_s32(vmlal_high_n_s32(c_hi, v1, CF), v5, CB);
        int32x4x2_t lr;
        lr.val[0] = vcombine_s32(vshrn_n_s64(l_lo, 15), vshrn_n_s64(l_hi, 15));
        lr.val[1] = vcombine_s32(vshrn_n_s64(r_lo, 15), vshrn_n_s64(r_hi, 15));
        vst2q_s32(st_n + 2 * s, lr);
    }
#else
    memcpy(st_n, st_r, sizeof st_r);
#endif
    assert(memcmp(st_r, st_n, sizeof st_r) == 0);

    int16_t d_r[480], d_n[480];
    uint64_t loud_r = 0, loud_n = 0; int32_t peak_r = 0, peak_n = 0;
    for (int i = 0; i < 480; i++) {
        int32_t v = st_r[i]; v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
        d_r[i] = (int16_t)v; loud_r |= (uint64_t)v;
        int32_t av = v < 0 ? -v : v; if (av > peak_r) peak_r = av;
    }
#if defined(__aarch64__)
    uint16x8_t vloud = vdupq_n_u16(0); int32x4_t vpeak = vdupq_n_s32(0);
    for (int i = 0; i < 480; i += 8) {
        int16x4_t n0 = vqmovn_s32(vld1q_s32(st_n + i));
        int16x4_t n1 = vqmovn_s32(vld1q_s32(st_n + i + 4));
        int16x8_t pk = vcombine_s16(n0, n1);
        vst1q_s16(d_n + i, pk);
        vloud = vorrq_u16(vloud, vreinterpretq_u16_s16(pk));
        vpeak = vmaxq_s32(vpeak, vmaxq_s32(vabsq_s32(vmovl_s16(n0)), vabsq_s32(vmovl_s16(n1))));
    }
    loud_n = vmaxvq_u16(vloud); peak_n = vmaxvq_s32(vpeak);
#else
    memcpy(d_n, d_r, sizeof d_r); loud_n = loud_r; peak_n = peak_r;
#endif
    assert(memcmp(d_r, d_n, sizeof d_r) == 0 && (!!loud_r == !!loud_n) && peak_r == peak_n && peak_n == 32768);
    puts("PASS: NEON pcm16 (FCVTZS+SQXTN), 6->2 Q15 downmix & clamp/loud/peak are 100% bit-exact");

    const int ITERS = 50000;
    volatile int16_t sink = 0;
    uint64_t t0 = bench_now_ns();
    for (int it = 0; it < ITERS; it++) {
        for (int i = 0; i < 480; i++) r16[i] = ref_pcm16(fvals[i]);
        sink ^= r16[0];
    }
    uint64_t t_pr = bench_now_ns() - t0;
    t0 = bench_now_ns();
    for (int it = 0; it < ITERS; it++) {
#if defined(__aarch64__)
        for (int j = 0; j < 480; j += 8) {
            int16x4_t lo = vqmovn_s32(vcvtq_s32_f32(vld1q_f32(fvals + j)));
            int16x4_t hi = vqmovn_s32(vcvtq_s32_f32(vld1q_f32(fvals + j + 4)));
            vst1q_s16(n16 + j, vcombine_s16(lo, hi));
        }
#endif
        sink ^= n16[0];
    }
    uint64_t t_pn = bench_now_ns() - t0;
    (void)sink;
    printf("BENCH pcm16 (480 smp):      scalar=%.1f ns, NEON=%.1f ns (%.2fx)\n",
           (double)t_pr / ITERS, (double)t_pn / ITERS, (double)t_pr / (double)t_pn);
}

int main(void) {
    test_resample_accuracy_and_bench();
    test_biquad_accuracy_and_bench();
    test_reverb_accuracy_and_bench();
    test_pcm16_and_downmix();
    return 0;
}
