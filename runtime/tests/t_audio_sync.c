// The audio renderer's output at the game's pace (runtime/base/audio_sync.c, included).
// 1. Fixed tempos (audio_sync_force) on a sine: the output's length is the input's / tempo, its pitch stays (only the resampler's 1 % below 0.99), no step larger than
//    the sine's own (no click where the stretch starts, splices or stops). Back at a tempo of 1 after resampling, the resampler passes frames untouched again, without a click.
// 2. A tempo of 1 on noise: the output is the input, sample for sample. DM_AUDIO_FOLLOW=0 leaves the frames alone.
// 3. The time-stretch hands on blocks of about its share each call (no empty ones once it has started, none much longer than the rest). A renderer opened again
//    plays nothing of the last one's sound.
// 4. The default, with the game and its renderers in virtual time on this thread (presents up to 2 ms late, render calls 0-3 ms late, both at random from a fixed seed):
//    a game at its full rate (60 and 30 fps) keeps the tempo at exactly 1 and the sound untouched; a game at 57 fps or 0.85 of its pace keeps the sound within 1 % of
//    real time, also after two resyncs (which are only logged); at the Thor's 59.84 Hz and at 0.998 of its pace the tempo follows steadily, not switching back to 1; a
//    game going from 30 to 60 fps keeps its lead; a game at its full pace is not taken for one that resyncs; with renderer 0 closed, renderer 1 measures.
#define AUDIO_SYNC_TEST_CLOCK   // mono_ns() reads g_test_now, which the test moves
#include "base/audio_sync.c"

static int g_fail;
static void check(int ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); g_fail += !ok; fflush(stdout); }

static int16_t g_in[48000 * 12], g_out[48000 * 12];
static unsigned g_seed = 1;
static unsigned rnd(void) { g_seed = g_seed * 1103515245 + 12345; return g_seed >> 8; }
static int16_t noise(void) { return (int16_t)((rnd() & 0x7fff) - 16384); }

// A sine at hz through `frames` renderer frames at a fixed tempo; length ratio, measured frequency and the largest step
static void sine(double tempo, double hz, int frames, double *len, double *freq, double *step, double *sine_step) {
    audio_sync_reset(); setenv("DM_AUDIO_FOLLOW", "2", 1); audio_sync_force(tempo);
    double ph = 0, w = 2 * M_PI * hz / 48000; long in = 0, out = 0, zc = 0; int16_t last = 0; int have = 0; double mx = 0;
    for (int f = 0; f < frames; f++) {
        int16_t buf[1024 * 2];
        for (int i = 0; i < 240; i++) { int16_t v = (int16_t)lrint(12000 * sin(ph)); ph += w; buf[2 * i] = buf[2 * i + 1] = v; }
        in += 240;
        int m = audio_sync_follow(0, buf, 240, 1024);
        for (int i = 0; i < m; i++) {
            if (have) { if ((last < 0) != (buf[2 * i] < 0)) zc++; double d = fabs((double)buf[2 * i] - last); if (d > mx) mx = d; }
            last = buf[2 * i]; have = 1;
        }
        out += m;
    }
    // the stretch holds its look-ahead (WS_W + WS_S frames) back: count it as given out
    *len = (double)(out + (tempo < P_LO || tempo > 1.0 ? (WS_W + WS_S) / tempo : 0)) / in; *freq = zc / 2.0 / (out / 48000.0); *step = mx; *sine_step = 12000 * w;
    unsetenv("DM_AUDIO_FOLLOW");
}

// The game in virtual time: a frame every 1 / (fps x pace) s on a grid (moving on by the pace in force), each presented up to `late` ns after its place at random
static struct { int fps; double pace, due; uint64_t late, at; unsigned seed; } g_p;
static uint64_t g_next;   // the render clock (render below)
static void frame_next(void) {
    g_p.due += 1e9 / (g_p.fps * g_p.pace);
    g_p.seed = g_p.seed * 1103515245 + 12345;
    g_p.at = (uint64_t)g_p.due + (g_p.late ? (g_p.seed >> 8) % g_p.late : 0);
}
static void present(int fps, double pace, uint64_t late) {
    audio_sync_reset(); g_p.fps = fps; g_p.pace = pace; g_p.late = late; g_p.due = (double)g_test_now; g_p.seed = 7; frame_next(); g_next = g_test_now;
}
// The renderers in `mask` (bit i: renderer i) for `secs` of virtual time, called as hle_audren.c's render thread calls them: the next call later by the frames the last
// one gave out (the lowest renderer's), each call 0-3 ms late at random, the game's frames presented in between; noise in. From `settle` s on, counts the calls, those after which the tempo was not 1, those whose output was not their input,
// those at a tempo of exactly 1 and the switches between 1 and another tempo; the tempo's range and its largest change from one call to the next; the 0.5 s pace's range
typedef struct { long calls, not_one, changed, ones, flips; double tmin, tmax, dmax, qmin, qmax; } run_t;
static run_t render(double secs, double settle, int mask) {
    run_t r = {0, 0, 0, 0, 0, 2, 0, 0, 2, 0}; uint64_t t0 = g_test_now; double last = -1;
    while (g_test_now - t0 < secs * 1e9) {
        uint64_t call = g_next + rnd() % 3000000;
        if (call < g_test_now) call = g_test_now;   // (an empty block: the next call at once)
        while (g_p.at <= call) { g_test_now = g_p.at; audio_sync_frame(g_p.fps); frame_next(); }
        g_test_now = call;
        int f = -1, counted = call - t0 >= settle * 1e9;
        for (int k = 0; k < AS_R; k++) if (mask >> k & 1) {
            int16_t in[480], buf[2048];
            for (int i = 0; i < 480; i++) in[i] = noise();
            memcpy(buf, in, sizeof in);
            int m = audio_sync_follow(k, buf, 240, 1024);
            double t = audio_sync_tempo();
            if (f < 0) f = m;
            if (!counted) continue;
            r.calls++; r.not_one += t != 1.0; r.changed += m != 240 || memcmp(buf, in, sizeof in) != 0; r.ones += t == 1.0;
            if (last >= 0) { r.flips += (t == 1.0) != (last == 1.0); if (fabs(t - last) > r.dmax) r.dmax = fabs(t - last); }
            last = t; if (t < r.tmin) r.tmin = t; if (t > r.tmax) r.tmax = t;
            if (g_q < r.qmin) r.qmin = g_q; if (g_q > r.qmax) r.qmax = g_q;   // (1 until 0.5 s of frames are in)
        }
        g_next += (uint64_t)f * 5000000 / 240;
    }
    return r;
}

int main(void) {
    char what[300]; double len, freq, step, sstep;
    g_test_now = 1000000000ull;   // (a frame at 0 would read as none)
    const double tempos[] = {0.995, 0.9, 0.5, 1.03};
    for (size_t k = 0; k < sizeof tempos / sizeof *tempos; k++) {
        double t = tempos[k], hz = 440;
        sine(t, hz, 3000, &len, &freq, &step, &sstep);
        double want_pitch = hz * (t < P_LO ? P_LO : t > 1 ? 1 : t);
        snprintf(what, sizeof what, "tempo %.3f: length x%.4f (want x%.4f), %.1f Hz (want %.1f), largest step %.0f (the sine's %.0f)", t, len, 1 / t, freq, want_pitch, step, sstep);
        check(fabs(len - 1 / t) < 0.004 && fabs(freq - want_pitch) < 1.0 && step <= sstep * 1.01, what);
    }

    // back at a tempo of 1 after resampling (the default, a sine at 0.993 then at 1): the resampler passes the frames untouched again, without a click
    {
        audio_sync_reset(); audio_sync_force(0.993);
        double ph = 0, w = 2 * M_PI * 440 / 48000, mx = 0; int16_t last = 0; int have = 0, first_same = -1, same = 0;
        for (int f = 0; f < 400; f++) {
            if (f == 200) audio_sync_force(1.0);
            int16_t in[480], buf[2048];
            for (int i = 0; i < 240; i++) { in[2 * i] = in[2 * i + 1] = (int16_t)lrint(12000 * sin(ph)); ph += w; }
            memcpy(buf, in, sizeof in);
            int m = audio_sync_follow(0, buf, 240, 1024);
            for (int i = 0; i < m; i++) { if (have) { double d = fabs((double)buf[2 * i] - last); if (d > mx) mx = d; } last = buf[2 * i]; have = 1; }
            int untouched = m == 240 && !memcmp(buf, in, sizeof in);
            if (f >= 200 && untouched && first_same < 0) first_same = f - 200;
            if (f >= 200 && first_same >= 0) same += untouched;
        }
        snprintf(what, sizeof what, "tempo 0.993 then 1: the calls at 1 pass the frames untouched from call %d on (%d of the %d from there), largest step %.0f (the sine's %.0f)",
            first_same, same, first_same >= 0 ? 200 - first_same : 0, mx, 12000 * w);
        check(first_same >= 0 && first_same <= 2 && same == 200 - first_same && !g_st[0]->active && mx <= 12000 * w * 1.01, what);
    }

    // a tempo of 1 on noise: sample for sample
    audio_sync_reset(); setenv("DM_AUDIO_FOLLOW", "2", 1); audio_sync_force(1.0);
    unsigned seed = 1; long ni = 0, no = 0;
    for (int f = 0; f < 2000; f++) {
        int16_t buf[2048];
        for (int i = 0; i < 240; i++) { seed = seed * 1103515245 + 12345; int16_t v = (int16_t)(((seed >> 16) & 0x7fff) - 16384); buf[2 * i] = v; buf[2 * i + 1] = (int16_t)-v; g_in[ni + i] = v; }
        ni += 240;
        int m = audio_sync_follow(0, buf, 240, 1024);
        for (int i = 0; i < m; i++) g_out[no + i] = buf[2 * i];
        no += m;
    }
    long diff = 0; for (long k = 0; k < no; k++) diff += g_out[k] != g_in[k];
    snprintf(what, sizeof what, "tempo 1: %ld of %ld frames differ from the input", diff, no);
    check(no == ni && diff == 0, what);
    // off: the frames as they came, at any forced tempo
    audio_sync_reset(); setenv("DM_AUDIO_FOLLOW", "0", 1); audio_sync_force(0.5);
    { int16_t buf[2048]; for (int i = 0; i < 480; i++) buf[i] = (int16_t)i;
      int m = audio_sync_follow(0, buf, 240, 1024), same = 1; for (int i = 0; i < 480; i++) same &= buf[i] == i;
      check(m == 240 && same, "DM_AUDIO_FOLLOW=0: the frames pass untouched"); }

    // the time-stretch's blocks: empty only while it fills its look-ahead, then each about its share (240 / tempo); from 0.3 s on within 3 % of it
    for (size_t k = 0; k < sizeof tempos / sizeof *tempos; k++) {
        double t = tempos[k], share = 240 / t; if (t >= P_LO && t <= 1.0) continue;   // (the resampler alone: no stretch)
        audio_sync_reset(); setenv("DM_AUDIO_FOLLOW", "2", 1); audio_sync_force(t);
        int started = 0, empty = 0, mn = 99999, mx = 0;
        for (int f = 0; f < 1000; f++) {
            int16_t buf[2048];
            for (int i = 0; i < 480; i++) buf[i] = noise();
            int m = audio_sync_follow(0, buf, 240, 1024);
            if (started) empty += !m;
            started |= m > 0;
            if (f >= 60) { if (m < mn) mn = m; if (m > mx) mx = m; }
        }
        snprintf(what, sizeof what, "the stretch at tempo %.3f: %d empty blocks after its first, blocks of %d-%d frames from 0.3 s on (its share %.1f)", t, empty, mn, mx, share);
        check(started && !empty && mn >= share * 0.97 && mx <= share * 1.03, what);
    }
    // a renderer opened again (audio_sync_start) plays nothing of the last one's sound: the stretch held up to 170 ms of it
    {
        audio_sync_reset(); setenv("DM_AUDIO_FOLLOW", "2", 1); audio_sync_force(0.9);
        double ph = 0, w = 2 * M_PI * 440 / 48000; long loud = 0;
        for (int f = 0; f < 100; f++) {
            int16_t buf[2048];
            for (int i = 0; i < 240; i++) { buf[2 * i] = buf[2 * i + 1] = (int16_t)lrint(12000 * sin(ph)); ph += w; }
            audio_sync_follow(0, buf, 240, 1024);
        }
        audio_sync_start(0);
        for (int f = 0; f < 100; f++) {
            int16_t buf[2048] = {0};
            int m = audio_sync_follow(0, buf, 240, 1024);
            for (int i = 0; i < 2 * m; i++) loud += buf[i] != 0;
        }
        snprintf(what, sizeof what, "a renderer opened again: %ld samples of the last one's sound in its first 0.5 s", loud);
        check(loud == 0, what);
    }
    unsetenv("DM_AUDIO_FOLLOW");

    // the default (DM_AUDIO_FOLLOW unset)
    // a game at its full rate: the 0.5 s pace is measured between frames, within 1.5 % (taken at the
    // render calls, it was up to a frame off: 0.97-1.03 at 60 fps), the tempo is 1 throughout and every block is played as it came
    const int fpss[] = {60, 30};
    for (int k = 0; k < 2; k++) {
        present(fpss[k], 1.0, 2000000); run_t r = render(1.5, 0, 1);
        snprintf(what, sizeof what, "default, a game at its full %d fps: pace %.4f-%.4f, tempo not 1 after %ld of %ld calls (lowest %.4f), %ld blocks not played as they came", fpss[k],
            r.qmin, r.qmax, r.not_one, r.calls, r.tmin, r.changed);
        check(r.qmin > 0.985 && r.qmax < 1.015 && r.not_one == 0 && r.changed == 0, what);
    }
    present(60, 57.0 / 60, 2000000); render(1.5, 0, 1);
    snprintf(what, sizeof what, "default, a game at 57 fps: tempo %.4f (the inaudible part only, 0.99)", audio_sync_tempo());
    check(fabs(audio_sync_tempo() - P_LO) < 0.002, what);
    // a game at its full rate on the AYN Thor's 59.84 Hz panel, and one at 0.998 of its pace, by the line where following starts. The 2 s pace
    // starts at the game's (as after a few seconds of play, which this saves): from 1.5 s on the tempo follows steadily, and never goes back to 1. Four runs each, the
    // render calls 0, 4, 8 and 12 ms after the frames (where the lead starts between two frames), the worst of them
    const double near[] = {59.84 / 60, 0.998}, seed_qs[] = {59.84 / 60, 0.9975};
    for (int k = 0; k < 2; k++) {
        run_t r = {0, 0, 0, 0, 0, 2, 0, 0, 2, 0}; int empty = 0;   // empty: a phase that counted no call (its ranges would pass on their initial values)
        for (int ph = 0; ph < 4; ph++) {
            present(60, near[k], 2000000); g_qs = seed_qs[k]; g_next += ph * 4000000ull; run_t o = render(3.0, 1.5, 1);
            r.calls += o.calls; empty += o.calls == 0;
            r.ones += o.ones; r.flips += o.flips; r.dmax = fmax(r.dmax, o.dmax); r.tmin = fmin(r.tmin, o.tmin); r.tmax = fmax(r.tmax, o.tmax);
        }
        snprintf(what, sizeof what, "default, a game at %.4f of its pace: tempo %.5f-%.5f, at most %.5f from one call to the next, %ld calls at 1 of %ld, %ld switches to or from 1",
            near[k], r.tmin, r.tmax, r.dmax, r.ones, r.calls, r.flips);
        check(!empty && r.ones == 0 && r.flips == 0 && r.dmax < 0.0003 && r.tmin > near[k] - 0.002 && r.tmax < near[k] + 0.002, what);
    }
    // renderer 0 closes while renderer 1 plays on: renderer 1 measures (the game then slows to 0.9 of its pace)
    present(60, 1.0, 2000000); render(0.8, 0, 3); g_p.pace = 0.9; render(1.2, 0, 2);
    snprintf(what, sizeof what, "default, renderer 0 closed and the game at 0.9 of its pace: tempo %.4f (0.99), measured by renderer %d", audio_sync_tempo(), g_master);
    check(fabs(audio_sync_tempo() - P_LO) < 0.002 && g_master == 1, what);

    // the game from 30 to 60 fps while its sound is ahead (a game at 0.95 of its pace, the tempo held at 1): the first 60 fps frame's game time is short of where the
    // time since the last 30 fps frame had taken it; the lead goes on from where it was (0.1 s later 5 ms more), not from 0
    {
        present(30, 0.95, 0); audio_sync_force(1.0); render(2.0, 0, 1);
        double before = g_e; g_p.fps = 60; render(0.1, 0, 1);
        snprintf(what, sizeof what, "a game from 30 to 60 fps: the lead %.1f ms, 0.1 s later %.1f ms", before / 1e6, g_e / 1e6);
        check(before > 30e6 && fabs(g_e - before) < 20e6, what);
    }

    present(60, 0.85, 2000000); render(1.5, 0, 1);
    snprintf(what, sizeof what, "default, a game at 0.85 of its pace: tempo %.3f (the inaudible part only, 0.99)", audio_sync_tempo());
    check(fabs(audio_sync_tempo() - P_LO) < 0.002, what);
    audio_sync_resync(); render(0.2, 0, 1); audio_sync_resync(); render(0.5, 0, 1);
    snprintf(what, sizeof what, "after two resyncs within 60 s (a frame rate cap below the game's rate): tempo %.3f stays the inaudible part, the finding only logged", audio_sync_tempo());
    check(fabs(audio_sync_tempo() - P_LO) < 0.002 && atomic_load(&g_told), what);
    present(60, 1.0, 2000000); render(1.0, 0, 1); audio_sync_resync(); render(0.1, 0, 1); audio_sync_resync(); render(0.1, 0, 1);
    snprintf(what, sizeof what, "a game at its full pace: two resyncs are not taken as the game's (tempo %.3f)", audio_sync_tempo());
    check(!atomic_load(&g_told) && audio_sync_tempo() >= P_LO && audio_sync_tempo() <= 1.0, what);

    printf("%s\n", g_fail ? "FAILED" : "audio sync: fixed tempos, sample-exact tempo 1, off, the stretch's blocks, a reopened renderer, and the default passed");
    return g_fail != 0;
}
