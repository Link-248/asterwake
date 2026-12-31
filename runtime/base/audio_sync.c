// The audio renderer's output follows the game's pace (audio_sync.h has the why).
//
// Measuring (the render threads, every call, under g_mu; the lowest renderer that called within the last 100 ms measures, so a closed renderer 0 hands over):
//   - game time: each presented frame adds 1 / fps, kept with the frame's real time (audio_sync_frame, present thread);
//   - the pace q: game time / real time between two presented frames about 0.5 s apart (both ends at a frame: where a render call falls between two frames does not count,
//     and sampling at render calls put the pace up to a frame off, 0.97-1.03 at a steady 60 fps); qs: q smoothed over about 2 s;
//   - the lead e: sound consumed by the renderer minus game time, summed while the pace is the game's (a load, a pause, no frame for 250 ms or a pace outside
//     0.45-1.05 is not, and sets e back to 0: the game shows no timeline then).
// The tempo T = q - e / 2 s (e smoothed over 0.5 s), within 0.5-1.03, moving at most 30 % a second; outside the game's pace it goes back to 1. By default T = qs - e / 2 s
// within 0.99-1 from when qs falls below 0.998 until it is above 0.999 again, and 1 otherwise: a game at its full rate plays its sound untouched (the AYN Thor's 59.84 Hz
// panel, 0.9973 of 60, is followed).
// Playing at T: the pitch part p = T within 0.99-1 goes to a 16-tap windowed-sinc resampler, the rest w = T / p to a WSOLA time-stretch (30 ms sequences,
// 8 ms cross-fades, the best of 10 ms of offsets by normalized cross-correlation). At w = 1 the stretch takes the continuing offset, so its output is its input
// 40 ms later, sample for sample; at p = 1 the resampler passes frames untouched (once it has resampled, it first glides to a whole frame, then hands on what it holds).
// The stretch hands on its output at the call's own share (its frames / w), so every block is about as long as the last.
// Each renderer has its own stretch and resampler, emptied when its render thread starts (audio_sync_start).
#include "audio_sync.h"
#include "dm.h"
#include <math.h>
#include <stdatomic.h>
#include <time.h>

enum { AS_R = 4, RATE = 48000 };   // AS_R: renderers, as hle_audren.c's AR_MAX
// the resampler; GLIDE: back at p = 1, how much faster than a frame per frame it moves on to a whole frame (0.4 %, inaudible)
enum { TAPS = 16, HALF = TAPS / 2, PH = 512, RBUF = 8192 };
#define GLIDE (1.0 / 240)
// the stretch: sequence, cross-fade and search in frames of 48 kHz; its input holds a sequence and the search plus a call's frames, its output a few sequences
enum { WS_S = 1440, WS_O = 384, WS_W = 480, WS_IN = 8192, WS_OUT = 8192 };
// the measurement
#define HIST 11                  // samples of (real, game) time ...
#define SAMPLE_NS 50000000ull    // ... at frames at least 50 ms apart: a 0.5 s window
#define STALE_NS 250000000ull    // no frame for this long: not the game's pace
#define MASTER_STALE_NS 100000000ull   // the measuring renderer has not called for this long (closed): the next one that calls measures
#define Q_LO 0.45
#define Q_HI 1.05
#define T_LO 0.5
#define T_HI 1.03
#define P_LO 0.99                // the resampler's share of the tempo (pitch)
#define FULL_PACE 0.998          // the default: a game whose pace over 2 s falls below this runs slow, and the tempo follows it ...
#define FOLLOW_OFF 0.999         // ... until that pace is above this again (a game near the line does not switch back and forth)
#define TAU_S 2.0                // the lead is taken back over this long
#define LEAD_SMOOTH_S 0.5        // the lead the tempo takes back is smoothed over this long
#define LEAD_RESET_NS 400000000.0   // a lead this large is not drift: start over
#define SLEW_PER_S 0.30
#define RESYNC_WINDOW_NS 60000000000ull   // two resyncs this close together while the game runs slow are worth a log line

static pthread_mutex_t g_frame_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_game_ns, g_frame_ns, g_frame_step;   // the last presented frame: game time, real time, and its game time (1 / fps) (present thread → render threads, under g_frame_mu)
static _Atomic int g_on = -1;    // DM_AUDIO_FOLLOW: 0 off, 1 within 1 %, 2 in full (cfg stores it last, after the taps)
static pthread_mutex_t g_cfg_mu = PTHREAD_MUTEX_INITIALIZER;   // cfg runs once; its first callers can be a render thread and the game's thread (audio_sync_resync) at once
static _Atomic int g_told;       // the game looked as if it keeps its sound in step with its frames (logged once, nothing changes)
static _Atomic uint64_t g_rs_t;  // the last resync seen while the game ran slow (audio_sync_resync)
static float g_h[PH + 1][TAPS];
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { uint64_t real, game; } g_hist[HIST]; static int g_hn, g_hw;
static uint64_t g_last_sample, g_last_step, g_last_log, g_prev_game;
static double g_t = 1.0, g_q = 1.0, g_e, g_force;
// g_es: the lead smoothed (the tempo takes back this one: the lead itself falls by a frame, 16.7 ms, at each presented frame and rises by a block, 5 ms, at each render,
// and taken back as it was, it swung the tempo by 0.4 % about the game's pace at the Thor's 59.84 Hz); g_follow: the default follows the game's pace (FULL_PACE, FOLLOW_OFF)
static double g_es; static int g_follow;
static int g_master = -1; static uint64_t g_master_ns;   // the renderer that measures, and when it last called
static _Atomic uint64_t g_qs_bits;   // the pace smoothed over about 2 s (for audio_sync_resync, which runs on the game's thread)
static double g_qs = 1.0;
static int was_coupled;   // the mode tempo_step last ran in (render threads, under g_mu)
static _Atomic uint64_t g_t_bits;

typedef struct {
    // resampler
    float x[2][RBUF]; int len, active; double pos; int16_t tail[TAPS * 2]; int ntail;
    // stretch
    float in[2][WS_IN]; int ws_on, in_len, have_mid, prev_off, prev_skip; float mid[2][WS_O]; double skip_acc;
    int16_t out[WS_OUT * 2]; int out_len; double share;   // share: the part of a frame a call's share left over, for the next one
} as_t;
static as_t *g_st[AS_R];

#ifdef AUDIO_SYNC_TEST_CLOCK
static uint64_t g_test_now;   // t_audio_sync's clock: the test moves it, so its game and renderers run in virtual time on one thread
static uint64_t mono_ns(void) { return g_test_now; }
#else
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
#endif

void audio_sync_frame(int fps) {
    if (fps <= 0) fps = 60;
    uint64_t now = mono_ns();
    pthread_mutex_lock(&g_frame_mu);
    g_frame_step = 1000000000ull / (uint64_t)fps; g_game_ns += g_frame_step; g_frame_ns = now;
    pthread_mutex_unlock(&g_frame_mu);
}

static double bessel_i0(double x) { double s = 1, t = 1; for (int k = 1; k < 30; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; }
static void taps_init(void) {
    const double beta = 7.0;
    for (int p = 0; p <= PH; p++) {
        double frac = (double)p / PH, sum = 0, h[TAPS];
        for (int j = 0; j < TAPS; j++) {   // tap j reads the frame at floor(pos) + j - (HALF - 1)
            double t = (j - (HALF - 1)) - frac, u = t / HALF;
            double s = fabs(t) < 1e-9 ? 1 : sin(M_PI * t) / (M_PI * t);
            double w = fabs(u) >= 1 ? 0 : bessel_i0(beta * sqrt(1 - u * u)) / bessel_i0(beta);
            h[j] = s * w; sum += h[j];
        }
        for (int j = 0; j < TAPS; j++) g_h[p][j] = (float)(h[j] / sum);   // unity gain at DC in every phase
    }
}

static void cfg(void) {
    if (atomic_load_explicit(&g_on, memory_order_acquire) >= 0) return;
    pthread_mutex_lock(&g_cfg_mu);   // a second first caller waits here, not reading the taps while the first one writes them
    if (atomic_load_explicit(&g_on, memory_order_relaxed) >= 0) { pthread_mutex_unlock(&g_cfg_mu); return; }
    const char *e = getenv("DM_AUDIO_FOLLOW");
    int on = e ? atoi(e) : 1;
    if (on < 0 || on > 2) on = 1;
    if (on) taps_init();
    LOG("audio sync: the sound follows the game's pace %s", on == 0 ? "off (DM_AUDIO_FOLLOW=0)" : on == 2 ? "in full (DM_AUDIO_FOLLOW=2)"
        : "within 1 % (DM_AUDIO_FOLLOW=1; 2 follows in full, 0 off)");
    atomic_store_explicit(&g_on, on, memory_order_release);
    pthread_mutex_unlock(&g_cfg_mu);
}

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

// The tempo (caller holds g_mu); consumed_ns: the sound renderer `index` just handed over. Returns whether this renderer measures
static int tempo_step(int index, double consumed_ns) {
    pthread_mutex_lock(&g_frame_mu); uint64_t game = g_game_ns, lf = g_frame_ns, fstep = g_frame_step; pthread_mutex_unlock(&g_frame_mu);
    uint64_t now = mono_ns();   // after the frame was read: lf <= now
    // The game time now, for the lead: the last frame's, and the real time since, up to the next frame's (a frame-locked game moves on by one frame however long it takes).
    // The frame's alone made the lead fall by a frame at each frame and rise by a block at each render, about a level set by where the lead started between two frames:
    // up to 8 ms either way, which the tempo then took back for seconds
    uint64_t game_now = lf ? game + (now - lf < fstep ? now - lf : fstep) : game;
    uint64_t mdt = now - g_master_ns;
    if (g_master < 0 || index < g_master || (index != g_master && mdt > MASTER_STALE_NS)) { g_master = index; g_e = g_es = 0; g_prev_game = game_now; mdt = 0; }   // its lead starts over
    int master = index == g_master;
    if (master) g_master_ns = now;
    if (!g_last_step) { g_last_step = now; g_prev_game = game_now; }
    if (lf && lf - g_last_sample >= SAMPLE_NS) {   // a sample at a presented frame: the real and the game time of the same frame
        g_last_sample = lf;
        g_hist[g_hw].real = lf; g_hist[g_hw].game = game;
        g_hw = (g_hw + 1) % HIST; if (g_hn < HIST) g_hn++;
    }
    int pace = 0;
    if (g_hn == HIST && lf && now - lf < STALE_NS) {
        int newest = (g_hw + HIST - 1) % HIST, oldest = g_hw;
        uint64_t dr = g_hist[newest].real - g_hist[oldest].real, dg = g_hist[newest].game - g_hist[oldest].game;
        g_q = dr ? (double)dg / (double)dr : 1.0;
        pace = g_q >= Q_LO && g_q <= Q_HI;
    } else g_q = 1.0;
    int coupled = g_on == 2;   // the default keeps to the inaudible part, whatever the game shows
    if (coupled != was_coupled) { was_coupled = coupled; g_e = g_es = 0; }   // the lead built up while only the inaudible part followed is the game's to resync, not ours to take back
    double dt = (now - g_last_step) / 1e9; g_last_step = now;
    if (dt > 0.1) dt = 0.1;
    if (master) {
        if (game_now < g_prev_game) g_prev_game = game_now;   // a frame rate change (30 → 60) can take back up to a frame of the interpolated game time
        if (pace) { g_e += consumed_ns - (double)(game_now - g_prev_game); if (fabs(g_e) > LEAD_RESET_NS) g_e = g_es = 0; }
        else g_e = 0;
        g_prev_game = game_now;
        double qdt = mdt / 1e9 > 0.1 ? 0.1 : mdt / 1e9;   // the time since this renderer last measured (dt counts every renderer's calls)
        g_qs += ((pace ? g_q : 1.0) - g_qs) * (qdt / 2.0); uint64_t qb; memcpy(&qb, &g_qs, 8); atomic_store_explicit(&g_qs_bits, qb, memory_order_relaxed);
    }
    // The lead is taken back at most 5 % off the game's pace. The default follows the 2 s pace, in its inaudible part only (the resampler alone), and not at all at the
    // game's full rate: the 0.5 s pace is still up to 0.6 % off with the jitter of the present, and following it the tempo went up and down by that much
    g_es = pace ? g_es + (g_e - g_es) * fmin(dt / LEAD_SMOOTH_S, 1.0) : 0;
    if (g_qs < FULL_PACE) g_follow = 1; else if (g_qs > FOLLOW_OFF) g_follow = 0;
    double target = 1.0;
    if (pace) target = clampd((coupled ? g_q : g_qs) - clampd(g_es / (TAU_S * 1e9), -0.05, 0.05), T_LO, T_HI);
    if (!coupled) target = g_follow ? clampd(target, P_LO, 1.0) : 1.0;
    if (g_force > 0) target = g_force;
    double step = g_force > 0 ? 1 : SLEW_PER_S * dt;
    g_t = g_t < target ? (g_t + step > target ? target : g_t + step) : (g_t - step < target ? target : g_t - step);
    uint64_t bits; memcpy(&bits, &g_t, 8); atomic_store_explicit(&g_t_bits, bits, memory_order_relaxed);
    if (master && now - g_last_log >= 5000000000ull && (fabs(g_t - 1) > 0.001 || fabs(g_e) > 20e6)) {
        g_last_log = now;
        LOGQ(audio, "audio sync: game %.3f of real time over 0.5 s (%.3f over 2 s), sound %.0f ms ahead, tempo %.3f", g_q, g_qs, g_e / 1e6, g_t);
    }
    return master;
}

// ---- the stretch (WSOLA) ----
static void ws_push(as_t *s, const int16_t *b, int n) {
    if (s->in_len + n > WS_IN) n = WS_IN - s->in_len;   // (never: the input holds a sequence and the search plus a few calls)
    for (int i = 0; i < n; i++) { s->in[0][s->in_len + i] = b[2 * i]; s->in[1][s->in_len + i] = b[2 * i + 1]; }
    s->in_len += n;
}
// The offset in [0, WS_W) whose first WS_O frames match the last sequence's tail best (normalized cross-correlation of L + R)
static int ws_best(const as_t *s) {
    float m[WS_O];
    for (int i = 0; i < WS_O; i++) m[i] = s->mid[0][i] + s->mid[1][i];
    double best = -1e300; int bo = 0;
    for (int o = 0; o < WS_W; o += 2) {   // every other offset first ...
        double c = 0, n = 0;
        for (int i = 0; i < WS_O; i += 2) { float v = s->in[0][o + i] + s->in[1][o + i]; c += m[i] * v; n += v * v; }
        c = c / sqrt(n + 1e-9);
        if (c > best) { best = c; bo = o; }
    }
    int lo = bo > 0 ? bo - 1 : 0, hi = bo + 1 < WS_W ? bo + 1 : bo; best = -1e300; int b2 = bo;
    for (int o = lo; o <= hi; o++) {   // ... then its neighbours, every frame
        double c = 0, n = 0;
        for (int i = 0; i < WS_O; i++) { float v = s->in[0][o + i] + s->in[1][o + i]; c += m[i] * v; n += v * v; }
        c = c / sqrt(n + 1e-9);
        if (c > best) { best = c; b2 = o; }
    }
    return b2;
}
static int16_t s16(float v) { long l = lrintf(v); return (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l); }
static void ws_run(as_t *s, double w) {
    while (s->in_len >= WS_W + WS_S && s->out_len + (WS_S - WS_O) <= WS_OUT) {
        int off, cont = s->prev_off + (WS_S - WS_O) - s->prev_skip;
        if (!s->have_mid) off = 0;
        else if (w == 1.0 && cont >= 0 && cont < WS_W) off = cont;   // the continuing offset: the output is the input, sample for sample
        else off = ws_best(s);
        int16_t *o = s->out + 2 * s->out_len;
        int i = 0;
        if (s->have_mid) for (; i < WS_O; i++) {   // cross-fade from the last sequence's tail
            float a = (float)i / WS_O;
            o[2 * i] = s16(s->mid[0][i] * (1 - a) + s->in[0][off + i] * a);
            o[2 * i + 1] = s16(s->mid[1][i] * (1 - a) + s->in[1][off + i] * a);
        }
        for (; i < WS_S - WS_O; i++) { o[2 * i] = s16(s->in[0][off + i]); o[2 * i + 1] = s16(s->in[1][off + i]); }
        s->out_len += WS_S - WS_O;
        for (int k = 0; k < WS_O; k++) { s->mid[0][k] = s->in[0][off + WS_S - WS_O + k]; s->mid[1][k] = s->in[1][off + WS_S - WS_O + k]; }
        s->have_mid = 1; s->prev_off = off;
        s->skip_acc += w * (WS_S - WS_O);
        int sk = (int)s->skip_acc; s->skip_acc -= sk;
        if (sk > s->in_len) sk = s->in_len;
        memmove(s->in[0], s->in[0] + sk, (size_t)(s->in_len - sk) * sizeof(float));
        memmove(s->in[1], s->in[1] + sk, (size_t)(s->in_len - sk) * sizeof(float));
        s->in_len -= sk; s->prev_skip = sk;
    }
}

// ---- the resampler (in place; buf holds n frames and room for cap) ----
static int rs_run(as_t *s, int16_t *buf, int n, int cap, double r) {
    if (!s->active) {
        if (r == 1.0 || n > RBUF - TAPS * 2) {   // passes untouched; its last TAPS frames are kept for a seamless start
            if (n >= TAPS) { memcpy(s->tail, buf + 2 * (n - TAPS), TAPS * 4); s->ntail = TAPS; return n; }
            int keep = s->ntail + n > TAPS ? TAPS - n : s->ntail;
            memmove(s->tail, s->tail + 2 * (s->ntail - keep), (size_t)keep * 4);
            memcpy(s->tail + 2 * keep, buf, (size_t)n * 4); s->ntail = keep + n;
            return n;
        }
        s->active = 1; s->len = TAPS;   // the history is the frames already played (zeros before the first ones); the first new frame is next
        for (int i = 0; i < TAPS; i++) {
            int j = i - (TAPS - s->ntail);
            s->x[0][i] = j >= 0 ? s->tail[2 * j] : 0; s->x[1][i] = j >= 0 ? s->tail[2 * j + 1] : 0;
        }
        s->pos = TAPS;
    }
    if (s->len + n > RBUF) n = RBUF - s->len;
    for (int i = 0; i < n; i++) { s->x[0][s->len + i] = buf[2 * i]; s->x[1][s->len + i] = buf[2 * i + 1]; }
    s->len += n;
    int m = 0;
    while (m < cap) {
        int i = (int)s->pos;
        if (r == 1.0 && s->pos == i && m + (s->len - i) <= cap) {   // a tempo of 1 at a whole frame: the frames it holds are played as they came, and it passes frames untouched again
            for (int j = 0; j < s->len - i; j++) { buf[2 * (m + j)] = (int16_t)s->x[0][i + j]; buf[2 * (m + j) + 1] = (int16_t)s->x[1][i + j]; }
            m += s->len - i;
            int nt = s->len < TAPS ? s->len : TAPS;   // the frames played last, for a seamless start the next time
            for (int j = 0; j < nt; j++) { s->tail[2 * j] = (int16_t)s->x[0][s->len - nt + j]; s->tail[2 * j + 1] = (int16_t)s->x[1][s->len - nt + j]; }
            s->ntail = nt; s->active = 0; s->len = 0; s->pos = 0;
            return m;
        }
        if (i + HALF >= s->len) break;   // the last tap reads x[i + HALF]
        double fp = (s->pos - i) * PH; int p = (int)fp; float f = (float)(fp - p);
        const float *a = g_h[p], *b = g_h[p + 1], *x0 = &s->x[0][i - (HALF - 1)], *x1 = &s->x[1][i - (HALF - 1)];
        float l = 0, rr = 0;
        for (int j = 0; j < TAPS; j++) { float c = a[j] + f * (b[j] - a[j]); l += c * x0[j]; rr += c * x1[j]; }
        buf[2 * m] = s16(l); buf[2 * m + 1] = s16(rr);
        m++;
        if (r == 1.0) {   // back at a tempo of 1: on to the next whole frame, GLIDE of a frame faster per frame at most
            double d = ceil(s->pos) - s->pos;
            s->pos += 1 + (d < GLIDE ? d : GLIDE);
            if (fabs(s->pos - nearbyint(s->pos)) < 1e-9) s->pos = nearbyint(s->pos);
        } else s->pos += r;
    }
    int k0 = (int)s->pos - (HALF - 1);   // the first frame a later output still reads
    if (k0 > 0) {
        memmove(s->x[0], s->x[0] + k0, (size_t)(s->len - k0) * sizeof(float));
        memmove(s->x[1], s->x[1] + k0, (size_t)(s->len - k0) * sizeof(float));
        s->len -= k0; s->pos -= k0;
    }
    return m;
}

void audio_sync_start(int index) {
    if (index >= 0 && index < AS_R && g_st[index]) memset(g_st[index], 0, sizeof *g_st[index]);
}

int audio_sync_follow(int index, int16_t *buf, int n, int cap) {
    cfg();
    if (!g_on || index < 0 || index >= AS_R || n < 0) return n;
    as_t *s = g_st[index];
    if (!s && !(s = g_st[index] = calloc(1, sizeof *s))) return n;
    pthread_mutex_lock(&g_mu);
    int master = tempo_step(index, n * (1e9 / RATE));
    double p = clampd(g_t, P_LO, 1.0), w = g_t / p;
    if (fabs(w - 1) < 1e-9) w = 1.0;
    if (!s->ws_on && w != 1.0 && master) g_e -= (WS_W + WS_S) * (1e9 / RATE);   // the stretch's look-ahead is taken, not played
    pthread_mutex_unlock(&g_mu);
    if (!s->ws_on && w == 1.0) return rs_run(s, buf, n, cap, p);   // the stretch is not needed yet: no look-ahead, no latency
    s->ws_on = 1;   // from its first use on it stays in the chain (40 ms of look-ahead; at a tempo of 1 its output is its input)
    ws_push(s, buf, n);
    ws_run(s, w);
    // What the stretch has ready goes on to the resampler at this call's share, its n frames / w (the stretch makes as much from them), as much as fits `cap`
    // after the resampler (it lengthens by up to 1 / P_LO). The stretch makes a sequence at a time (22 ms); a call it has less ready for hands on what there is,
    // and the rest is not made up later: it stays as a cushion, and after the first few sequences the next one is always ready in time. Handing on all it had
    // made gave blocks of 0 0 1007 60 0 0 1007 frames: an empty block moves the render clock by nothing, so 3 or 4 renders and renderer events came back to
    // back, then none for 20 ms
    s->share += n / w;
    int k = (int)s->share, room = (int)((cap - TAPS) * P_LO);
    s->share -= k;
    if (k > s->out_len) k = s->out_len;
    if (k > room) k = room;
    memcpy(buf, s->out, (size_t)k * 4);
    memmove(s->out, s->out + 2 * k, (size_t)(s->out_len - k) * 4); s->out_len -= k;
    return rs_run(s, buf, k, cap, p);
}

double audio_sync_tempo(void) { uint64_t b = atomic_load_explicit(&g_t_bits, memory_order_relaxed); double r; memcpy(&r, &b, 8); return b ? r : 1.0; }

void audio_sync_resync(void) {
    cfg();
    if (g_on != 1 || atomic_load(&g_told)) return;
    uint64_t qb = atomic_load_explicit(&g_qs_bits, memory_order_relaxed); double q; memcpy(&q, &qb, 8);
    if (!qb || !(q < 0.98)) return;   // the game ran at 98 % of its pace or more over the last 2 s: the inaudible part keeps up, a resync then has another reason
    uint64_t now = mono_ns(), last = atomic_exchange(&g_rs_t, now);
    if (!last || now - last > RESYNC_WINDOW_NS) return;
    atomic_store(&g_told, 1);   // only said, not acted on: the sound keeps its speed (a frame rate cap below the game's rate is the usual reason)
    LOG("audio sync: the game paused and restarted its sound twice within %.1f s while it ran at %.3f of its pace: it may keep its sound in step with its frames; "
        "the sound keeps its speed (DM_AUDIO_FOLLOW=2 follows the game's pace in full)", (now - last) / 1e9, q);
}

void audio_sync_force(double t) { pthread_mutex_lock(&g_mu); g_force = t > 0 ? t : 0; pthread_mutex_unlock(&g_mu); }

void audio_sync_reset(void) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < AS_R; i++) { free(g_st[i]); g_st[i] = NULL; }
    g_hn = g_hw = 0; g_last_sample = g_last_step = g_last_log = g_prev_game = 0; g_t = 1.0; g_q = 1.0; g_qs = 1.0; g_e = 0; g_force = 0; was_coupled = 0;
    g_master = -1; g_master_ns = 0; g_es = 0; g_follow = 0;
    atomic_store(&g_qs_bits, 0); atomic_store(&g_on, -1); atomic_store(&g_told, 0); atomic_store(&g_rs_t, 0); atomic_store(&g_t_bits, 0);
    pthread_mutex_lock(&g_frame_mu); g_game_ns = g_frame_ns = g_frame_step = 0; pthread_mutex_unlock(&g_frame_mu);
    pthread_mutex_unlock(&g_mu);
}
