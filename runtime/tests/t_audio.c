// hle_audio.c unit test (silent sink): 3 buffers of 100 ms each -> released in order at about 100/200/300 ms, each release triggering the event.
// Expected values are computed directly from the sample rate and block length: 4800 frames / 48 kHz = 100 ms.
#include "media/hle_audio.c"
#include <assert.h>
#include <time.h>
#include <sys/mman.h>
__thread _Atomic int dm_host_work;   // defined by the graphics host in a full build
uint64_t g_t0_ns; uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static struct { const void *k; void *v; } om[8];
static int ounce; int dm_sdk_ounce(void) { return ounce; }
void *objmap_get(const void *k) { for (int i = 0; i < 8; i++) if (om[i].k == k) return om[i].v; return NULL; }
void objmap_put(const void *k, void *v) { for (int i = 0; i < 8; i++) if (!om[i].k) { om[i].k = k; om[i].v = v; return; } }
void *objmap_del(const void *k) { for (int i = 0; i < 8; i++) if (om[i].k == k) { om[i].k = 0; return om[i].v; } return NULL; }
static _Atomic int g_sig;
uint64_t hle_system_event_binding(void *ev) { return (uintptr_t)ev; }
int hle_signal_system_event_binding(uint64_t id) { hle_signal_system_event((void *)(uintptr_t)id); return 1; }
void hle_signal_system_event(void *g) { (void)g; atomic_fetch_add_explicit(&g_sig, 1, memory_order_seq_cst); }
// Schedule another open between the last AudioOut's capacity check and publication.
static void *competing_out;
static Result competing_result;
void hle_bind_system_event(void *g, int autoclear) {
    (void)g; (void)autoclear;
    if (competing_out) {
        uint8_t param[8] = {0};
        competing_result = h_au_OpenDef0(competing_out, param);
    }
}
module_t *module_of(const void *p) { (void)p; return NULL; }   // call sites in the log: no guest modules in the unit test
int dm_guest_as_contains(uintptr_t a) { (void)a; return 0; }   // hle_svc.c: no guest address space in the unit test, so the big-stack take-overs (Start / Stop / CloseAudioOut, hle_bigstack.c) run on the calling host stack
void dm_host_helper_qos(qos_class_t q) { (void)q; }   // hle_thread.c: the helper threads keep the default class in the unit test

// Exercise the actual device callback, not just a mixing helper. A stereo
// device must hear every channel of a 5.1 guest buffer and release the complete
// six-channel buffers at the same frame count, including a split inside a block.
static int test_surround_output(void) {
    enum { FRAMES = 273, SPLIT = 17 };
    const int16_t expected[8][2] = {
        {10000, 0}, {0, 10000}, {7070, 7070}, {2509, 2509},
        {7070, 0}, {0, 7070}, {32767, 32767}, {-32768, -32768}
    };
    for (int test = 0; test < 8; test++) {
        int16_t in[FRAMES * 6] = {0}, out[FRAMES * 2];
        for (int f = 0; f < FRAMES; f++) for (int ch = 0; ch < 6; ch++)
            in[f * 6 + ch] = test < 6 ? (test == ch ? 10000 : 0) : test == 6 ? 32767 : -32768;
        memset(out, 0xa5, sizeof out);
        gbuf b[2] = {{0, in, SPLIT * 12, SPLIT * 12}, {0, in + SPLIT * 6, (FRAMES - SPLIT) * 12, (FRAMES - SPLIT) * 12}};
        aout a = {.ch = 6, .rate = RATE};
        atomic_init(&a.state, STATE_STARTED); atomic_init(&a.vol, 0x3f800000u);
        a.q[0] = b; a.q[1] = b + 1; atomic_init(&a.q_tail, 2);
        struct aa_out stream = {.a = &a, .rate = RATE, .ch = device_channels(&a)};
        aa_render(NULL, &stream, out, FRAMES);
        for (int f = 0; f < FRAMES; f++) for (int ch = 0; ch < 2; ch++) {
            if (out[f * 2 + ch] != expected[test][ch]) {
                printf("FAIL surround callback: case %d frame %d channel %d expected %d got %d\n", test, f, ch, expected[test][ch], out[f * 2 + ch]); return 1;
            }
        }
        if (atomic_load(&a.q_head) != 2 || atomic_load(&a.rel_tail) != 2 || a.rel[0] != b || a.rel[1] != b + 1 || a.pos || atomic_load(&a.under_n)) {
            puts("FAIL surround callback: guest buffer consumption / release order"); return 1;
        }
    }
    puts("surround callback: all six channels audible, saturation and split-buffer release verified");
    return 0;
}
// The guest AudioOut's front as the SDK fills it (out_info), and its lifetime under a guard like the middleware's: open, play, go to the background, close only if the first word says open,
// make the PCM inaccessible (a consumer left running would fault on it) and come back, 12 times (PR #109). Old pages stay mapped PROT_NONE, so no new buffer lands at a stale address
static int test_output_lifetime(void) {
    enum { CYCLES = 12 };
    uint32_t out[16] = {0}; uint8_t prm[16];
    size_t page = (size_t)getpagesize(), bytes = page * 4;
    void *pcm[CYCLES]; gbuf *buf[CYCLES];
    h_au_InitParam(prm);
    for (int i = 0; i < CYCLES; i++) {
        pcm[i] = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        buf[i] = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (pcm[i] == MAP_FAILED || buf[i] == MAP_FAILED) return 1;
        memset(out, 0, sizeof out);
        if (h_au_OpenDef0(out, prm)) return 1;
        if (out[0] != RATE || out[1] != 2 || out[2] != FMT_PCM16 || out[3] != STATE_STOPPED) {
            printf("FAIL AudioOut open: guest fields %u %u %u %u, expected %u 2 %u %u as the SDK writes them\n", out[0], out[1], out[2], out[3], RATE, FMT_PCM16, STATE_STOPPED); return 1;
        }
        h_au_SetBuf(buf[i], pcm[i], bytes, bytes);
        if (!h_au_Append(out, buf[i])) return 1;
        h_au_Start(out); usleep(1000); dm_audio_suspend(1);
        if (out[0]) { if (h_au_State(out) == STATE_STARTED) h_au_Stop(out); h_au_Close(out); }
        if (out[0] != RATE || out[3] != STATE_STOPPED || objmap_get(out)) { puts("FAIL AudioOut close: state not stopped or the host output still open"); return 1; }
        for (int k = 0; k < AOMAX; k++) if (g_aos[k]) { puts("FAIL AudioOut close: a consumer is still registered"); return 1; }
        if (mprotect(pcm[i], bytes, PROT_NONE) || mprotect(buf[i], page, PROT_NONE)) return 1;
        dm_audio_suspend(0); usleep(10000);
    }
    for (int i = 0; i < CYCLES; i++) { munmap(pcm[i], bytes); munmap(buf[i], page); }
    printf("AudioOut fields and lifetime (%s): %d guarded open / close / unmap / resume cycles, no consumer left\n", real_audio() ? "real output" : "silent sink", CYCLES);
    return 0;
}
// The app's volume: DM_AUDIO_VOLUME gives the start value until a live change, and it multiplies the output's own volume in the device callback, buffers released as before.
// Runs first: the first callback of any test takes the start value
static int test_app_volume(void) {
    enum { FRAMES = 16 };
    setenv("DM_AUDIO_VOLUME", "50", 1);
    uint32_t bits = app_vol_bits(); float g; memcpy(&g, &bits, 4);
    unsetenv("DM_AUDIO_VOLUME");
    if (g != 0.5f) { printf("FAIL app volume: DM_AUDIO_VOLUME=50 gave %.3f\n", g); return 1; }
    int16_t in[FRAMES * 2], out[FRAMES * 2];
    for (int i = 0; i < FRAMES * 2; i++) in[i] = (i & 1) ? -10000 : 10000;
    const float app[4] = {-1.f, 0.5f, 0.25f, 0.f}, own[4] = {1.f, 1.f, 0.5f, 1.f};
    const int16_t want[4] = {5000, 5000, 1250, 0};   // the first case keeps the start value: no live change yet
    for (int t = 0; t < 4; t++) {
        gbuf b = {.ptr = in, .cap = sizeof in, .size = sizeof in};
        aout a = {.ch = 2, .rate = RATE};
        atomic_init(&a.state, STATE_STARTED); atomic_init(&a.vol, 0x3f800000u);
        a.q[0] = &b; atomic_init(&a.q_tail, 1);
        int key = 1; objmap_put(&key, &a);
        h_au_SetVol(&key, own[t]);
        if (t) dm_audio_set_volume(app[t]);
        memset(out, 0x5a, sizeof out);
        struct aa_out stream = {.a = &a, .rate = RATE, .ch = device_channels(&a)};
        aa_render(NULL, &stream, out, FRAMES);
        float back = h_au_GetVol(&key);
        objmap_del(&key);
        if (back != own[t]) { printf("FAIL app volume case %d: GetAudioOutVolume %.3f, set %.3f\n", t, back, own[t]); return 1; }
        for (int i = 0; i < FRAMES * 2; i++)
            if (out[i] != ((i & 1) ? -want[t] : want[t])) { printf("FAIL app volume case %d sample %d: expected %d got %d\n", t, i, (i & 1) ? -want[t] : want[t], out[i]); return 1; }
        if (atomic_load(&a.q_head) != 1 || atomic_load(&a.rel_tail) != 1 || atomic_load(&a.under_n)) { printf("FAIL app volume case %d: buffer not released\n", t); return 1; }
    }
    const float in_g[3] = {-1.f, 2.5f, 0.f / 0.f}, out_g[3] = {0.f, 1.f, 0.f};
    for (int t = 0; t < 3; t++) {
        dm_audio_set_volume(in_g[t]); bits = app_vol_bits(); memcpy(&g, &bits, 4);
        if (g != out_g[t]) { printf("FAIL app volume: %.3f kept as %.3f, expected %.3f\n", in_g[t], g, out_g[t]); return 1; }
    }
    dm_audio_set_volume(1.f);
    puts("app volume: start value, gain times the output's volume, mute and range verified");
    return 0;
}
// FlushAudioOutBuffers: on a stopped output the buffers appended since the stop come back in order and it answers true; on a playing one the queue stays and it answers false
static int test_flush(void) {
    uint32_t out[16] = {0}; uint8_t prm[16]; gbuf b[3]; static int16_t pcm[3][48000 * 2];
    h_au_InitParam(prm);
    if (h_au_OpenDef0(out, prm)) return 1;
    for (int i = 0; i < 3; i++) h_au_SetBuf(&b[i], pcm[i], sizeof pcm[i], sizeof pcm[i]);
    if (!h_au_Append(out, &b[0]) || !h_au_Append(out, &b[1])) return 1;
    if (h_au_Flush(out) || h_au_BufCount(out) != 2 || h_au_Released(out)) { puts("FAIL flush before the first start: the queue changed or it answered true"); return 1; }
    h_au_Start(out);
    if (!h_au_Flush(out)) { puts("FAIL flush while playing: answered false"); return 1; }
    if (h_au_Released(out) != &b[0] || h_au_Released(out) != &b[1] || h_au_Released(out) || h_au_BufCount(out)) { puts("FAIL flush while playing: buffers not released in order"); return 1; }
    if (h_au_State(out) != STATE_STARTED) { puts("FAIL flush while playing: the output stopped"); return 1; }
    if (!h_au_Append(out, &b[2]) || !h_au_Flush(out) || h_au_Released(out) != &b[2]) { puts("FAIL flush of a buffer appended after a flush"); return 1; }
    if (!h_au_Flush(out) || h_au_Released(out) || h_au_State(out) != STATE_STARTED) { puts("FAIL flush of a playing output with nothing queued"); return 1; }
    h_au_Stop(out);
    if (!h_au_Append(out, &b[0]) || h_au_Flush(out) || h_au_BufCount(out) != 1) { puts("FAIL flush right after stop: the queue changed or it answered true"); return 1; }
    h_au_Close(out);
    puts("FlushAudioOutBuffers: a playing output hands back its queue in order and keeps playing; a stopped one keeps it");
    return 0;
}
static int test_contains(void) {
    uint32_t out[16] = {0}; uint8_t prm[16]; int16_t pcm[2] = {10, -10}, played[2]; gbuf b = {0}, other = {0};
    h_au_SetBuf(&b, pcm, sizeof pcm, sizeof pcm); h_au_InitParam(prm);
    if (h_au_Rate(out) || h_au_Ch(out) || h_au_Fmt(out) || h_au_State(out) || h_au_Contains(out, &b)) { puts("FAIL AudioOut queries before the open"); return 1; }
    if (h_au_Open(out, NULL, NULL, prm)) return 1;
    int ok = !h_au_Contains(out, &b) && h_au_Append(out, &b) && h_au_Contains(out, &b) && !h_au_Contains(out, &other);
    atomic_store(&ao(out)->state, STATE_STARTED);
    pull(ao(out), (uint8_t *)played, sizeof played);
    ok &= h_au_Contains(out, &b) && h_au_Released(out) == &b && !h_au_Contains(out, &b);   // played, then taken back
    h_au_Close(out);
    ok &= h_au_Rate(out) == RATE && h_au_Ch(out) == 2 && h_au_Fmt(out) == FMT_PCM16 && h_au_State(out) == STATE_STOPPED;
    if (!ok) { puts("FAIL ContainsAudioOutBuffer or the queries after the close"); return 1; }
    return 0;
}
static int test_microphone(void) {   // the built-in microphone, muted
    char names[2][0x100]; uint8_t s[0x40], props[0x110]; os_format f = {OS_PCM16, 2, RATE}, bad = {99, 2, RATE}; int16_t pcm[8];
    memset(names, 0xaa, sizeof names); memset(props, 0xbb, sizeof props);
    int ok = h_is_List(names[0], 2) == 1 && !strcmp(names[0], "RawAudioIn") && (uint8_t)names[1][0] == 0xaa && h_is_List(names[0], 0) == 0;
    ok &= h_is_Props(props, names[0]) == RES_OK && !strcmp((char *)props, "RawAudioIn") && props[0x10c] == 0xbb && h_is_Props(props, "Other") == RES_FAIL;
    ok &= h_is_FmtOk(names[0], &f) && !h_is_FmtOk(names[0], &bad);
    ok &= h_is_State(s) == OS_NONE && h_is_Start(s) == RES_FAIL && h_is_Read(s, pcm, 4) == 0 && h_is_GetGain(s) == 1.0f;   // never opened (Ocarina of Time)
    ok &= h_is_Open(s, NULL, 0, "Other", &f, 1920) == RES_FAIL && h_is_Open(s, NULL, 0, names[0], &bad, 1920) == RES_FAIL;
    const os_format *unopened = h_is_Format(s);
    ok &= unopened && unopened->format == OS_PCM16 && unopened->channels == 1 && unopened->rate == RATE;
    ok &= h_is_Open(s, NULL, 0, names[0], &f, 1920) == RES_OK && h_is_State(s) == OS_STOPPED && h_is_Capacity(s) == 1920;
    const os_format *format = h_is_Format(s);
    uint8_t other[0x40];
    f = (os_format){OS_FLOAT, 1, 44100};
    ok &= h_is_Open(other, NULL, 0, names[0], &f, 480) == RES_OK;
    const os_format *second = h_is_Format(other);
    ok &= second && second->format == OS_FLOAT && second->channels == 1 && second->rate == 44100;
    ok &= format && format == h_is_Format(s) && format->format == OS_PCM16 && format->channels == 2 && format->rate == RATE;
    h_is_Close(other);
    ok &= h_is_Start(s) == RES_OK && h_is_State(s) == OS_STARTED && h_is_Filled(s) == 0 && h_is_Read(s, pcm, 4) == 0 && h_is_Free(s) == 1920;
    h_is_SetGain(s, 0.5f, 0); ok &= h_is_GetGain(s) == 0.5f;
    char sn[64]; h_is_SetName(s, "voice"); h_is_GetName(sn, s); ok &= !strcmp(sn, "voice");
    h_is_Stop(s); ok &= h_is_State(s) == OS_STOPPED; h_is_Close(s); ok &= h_is_State(s) == OS_NONE;
    ok &= h_is_Format(s) == unopened;
    if (!ok) { puts("FAIL the muted built-in microphone"); return 1; }
    return 0;
}
// What an open that cannot be answers: the console's error, and the game goes on
static int open_errors(void) {
    uint32_t a[128] = {0}, b[9][128] = {{0}}; uint8_t p[8] = {0}; int bad = 0;
    *(int32_t *)p = 1000; bad |= h_au_OpenDef0(a, p) != 0x699;            // a rate no output has: ResultInvalidSampleRate
    *(int32_t *)p = RATE_MAX;
    *(uint16_t *)(p + 4) = 9;
    if (h_au_OpenDef0(a, p) != AUD_BAD_CHANNELS || objmap_get(a)) { puts("FAIL oversized AudioOut channel count"); return 1; }
    *(uint16_t *)(p + 4) = 8;
    if (h_au_OpenDef0(a, p) || h_au_Ch(a) != 8) return 1;
    h_au_Close(a);
    *(uint16_t *)(p + 4) = 0;
    *(int32_t *)p = 0;
    for (int i = 0; i < 7; i++) bad |= h_au_OpenDef0(b[i], p) != 0;
    competing_out = b[8];
    bad |= h_au_OpenDef(b[7], a, p) != 0;
    competing_out = NULL;
    bad |= competing_result != AUD_OUT_OF_RESOURCE || objmap_get(b[8]) != NULL;
    bad |= h_au_OpenDef0(b[8], p) != 0xa99;                                // one more than there is room for: ResultOutOfResource
    for (int i = 1; i < 8; i++) h_au_Close(b[i]);
    ounce = 1; bad |= h_au_OpenDef0(b[0], p) != 0x1299; ounce = 0;         // open already: ResultAlreadyOpen
    h_au_Close(b[0]);
    bad |= h_au_OpenDef0(b[8], p) != 0;
    h_au_Close(b[8]);
    bad |= h_ai_OpenDef(a, NULL, p) != 0xc99 || h_ai_Open(a, NULL, "BuiltInHeadset", p) != 0x299;   // no microphone: no default one, none of that name
    printf("open errors: %s\n", bad ? "FAIL" : "PASS");
    return bad;
}
// A game may go on with an output whose open failed, or one it closed: every call answers, none ends the game
static int test_not_open(void) {
    static uint32_t g[64]; gbuf b = {0}; char name[64]; int16_t pcm[4] = {0}; void *gs[1] = { g };
    if (!h_au_Start(g) || h_au_Append(g, &b) || h_au_Released(g) || h_au_BufCount(g) || h_au_Played(g) || h_au_Flush(g) || h_au_GetVol(g) != 1.f) { puts("FAIL a closed AudioOut"); return 1; }
    h_au_SetVol(g, 0.5f); h_au_Stop(g); h_au_Close(g);
    if (!h_os_Start(g) || !h_os_StartN(gs, 1) || h_os_Free(g) || h_os_Write(g, pcm, 1) || h_os_Filled(g) || h_os_Cap(g) || h_os_Format(g)->rate || h_os_GetGain(g) != 1.f) { puts("FAIL a closed stream"); return 1; }
    h_os_Gain(g, 1.f, 0); h_os_Purge(g); h_os_Stop(g); h_os_SetName(g, "x"); h_os_GetName(name, g); h_os_Close(g);
    return name[0] != 0;
}
// A stream under construction must still be private to the opening thread.
static void check_open(void *ctx) {
    aout *pending = ((struct aa_out *)ctx)->a;
    pthread_mutex_lock(&g_aos_lock);
    for (int i = 0; i < AOMAX; i++) assert(g_aos[i] != pending);
    pthread_mutex_unlock(&g_aos_lock);
}
int main(void) {
    setenv("DM_AUDIO", "0", 1);
    if (open_errors()) return 1;
    if (test_not_open() || test_app_volume() || test_flush() || test_surround_output() || test_output_lifetime() || test_contains() || test_microphone()) return 1;
    char out[64], ev[64]; uint8_t prm[16]; gbuf b[3]; static int16_t pcm[3][4800 * 2];
    h_au_InitParam(prm);
    if (h_au_Open(out, ev, NULL, prm)) return 1;
    if (h_au_Ch(out) != 2 || h_au_Rate(out) != 48000 || h_au_State(out) != STATE_STOPPED) { puts("FAIL parameters"); return 1; }
    for (int i = 0; i < 3; i++) { h_au_SetBuf(&b[i], pcm[i], sizeof pcm[i], sizeof pcm[i]); if (!h_au_Append(out, &b[i])) return 1; }
    if (h_au_Released(out)) { puts("FAIL buffers released before start"); return 1; }
    uint64_t t0 = now_ns(); h_au_Start(out);
    int got = 0, fail = 0;
    while (got < 3 && now_ns() - t0 < 10000000000ull) {
        gbuf *r = h_au_Released(out);
        if (!r) { usleep(1000); continue; }
        int ok = r == &b[got];
        printf("release #%d: expected block %d in order → got block %ld %s\n", got, got, (long)(r - b), ok ? "✓" : "✗");
        fail |= !ok; got++;
    }
    h_au_Close(out);
    int sig1 = atomic_load_explicit(&g_sig, memory_order_acquire);
    printf("released %d/3, event signaled %d times (expected 3)\n", got, sig1);
    if (fail || got != 3 || sig1 != 3) return 1;

    // Scenario 2: the real audio output sink (PCM all 0, inaudible) plays 6 blocks of 100 ms each, pausing at 150 ms (app to background / incoming call) and resuming at 350 ms.
    // Expected: during the pause the silent sink takes over and consumes in real time, all 6 blocks are released in order with 6 events; total duration ~ 600 ms (real time, neither stalled by the pause nor sped up).
    stub_aaudio_open = check_open;
    setenv("DM_AUDIO_STALL_MS", "200", 1);
    setenv("DM_AUDIO", "1", 1);
    if (test_output_lifetime()) return 1;
    char out2[64]; gbuf b2[6]; static int16_t pcm2[6][4800 * 2]; g_sig = 0;
    if (h_au_Open(out2, ev, NULL, prm)) return 1;
    for (int i = 0; i < 6; i++) { h_au_SetBuf(&b2[i], pcm2[i], sizeof pcm2[i], sizeof pcm2[i]); h_au_Append(out2, &b2[i]); }
    t0 = now_ns(); h_au_Start(out2);
    int got2 = 0, order_ok = 1, susp = 0, resumed = 0;
    while (got2 < 6 && now_ns() - t0 < 10000000000ull) {
        uint64_t ms = (now_ns() - t0) / 1000000;
        if (!susp && ms >= 150) { dm_audio_suspend(1); susp = 1; }
        if (susp && !resumed && ms >= 350) { dm_audio_suspend(0); resumed = 1; }
        gbuf *r = h_au_Released(out2);
        if (!r) { usleep(1000); continue; }
        order_ok &= r == &b2[got2]; got2++;
    }
    double total = (now_ns() - t0) / 1e6;
    h_au_Close(out2);
    int sig2 = atomic_load_explicit(&g_sig, memory_order_acquire);
    int ok2 = got2 == 6 && order_ok && sig2 == 6 && total > 520;
    printf("suspend / resume: released %d/6 in order=%d events %d (expected 6), total duration lower bound 520 ms, got %.0f ms %s\n", got2, order_ok, sig2, total, ok2 ? "✓" : "✗");
    if (!ok2) return 1;

    // Scenario 3: stop callbacks behind the host's back at 150 ms. After 200 ms the silent sink takes over.
    // Check that all 20 blocks of 100 ms come back in order and callbacks resume after the watchdog restarts the stream.
    char out3[64]; gbuf b3[20]; static int16_t pcm3[20][4800 * 2]; g_sig = 0;
    if (h_au_Open(out3, ev, NULL, prm)) return 1;
    for (int i = 0; i < 20; i++) h_au_SetBuf(&b3[i], pcm3[i], sizeof pcm3[i], sizeof pcm3[i]);
    int app3 = 0; for (; app3 < 20 && h_au_Append(out3, &b3[app3]); app3++) ;
    aout *a3 = ao(out3); t0 = now_ns(); h_au_Start(out3);
    int got3 = 0, order3 = 1, cut = 0, standins = 0, sink = 0, restarted = 0, back = 0; uint64_t cb_restart = 0; double total3 = 0;
    while (!(got3 == 20 && back) && now_ns() - t0 < 20000000000ull) {
        uint64_t ms = (now_ns() - t0) / 1000000;
        // The watchdog changes the backend under g_aos_lock, and a restart comes at least 1 s after the silent sink stood in, so a 1 ms poll sees every stand-in and every restart
        pthread_mutex_lock(&g_aos_lock);
        if (!cut && ms >= 150) { AAudioStream_requestStop(a3->stream->s); cut = 1; }
        if (cut && a3->backend == BK_NULL && a3->stalled) { standins += !sink; sink = 1; restarted = 0; }
        else if (standins && a3->backend == BK_STREAM && !a3->stalled) {
            uint64_t n = atomic_load(&a3->cb_n); sink = 0;
            if (!restarted) { restarted = 1; cb_restart = n; } else if (n > cb_restart) back = 1;   // callbacks counted after the restart was seen
        }
        pthread_mutex_unlock(&g_aos_lock);
        gbuf *r = got3 < 20 ? h_au_Released(out3) : NULL;
        if (!r) { usleep(1000); continue; }
        order3 &= r == &b3[got3];
        if (++got3 == 20) total3 = (now_ns() - t0) / 1e6;
        if (app3 < 20) h_au_Append(out3, &b3[app3++]);
    }
    double waited3 = (now_ns() - t0) / 1e6;
    h_au_Close(out3);
    int ok3 = got3 == 20 && order3 && total3 > 1900 && total3 < 5000 && back;
    printf("device stall: released %d/20 in order=%d in %.0f ms (expected 1900-5000), stream restarted and calling back again=%d (silent sink stood in %d times, %.0f ms) %s\n", got3, order3, total3, back, standins, waited3, ok3 ? "✓" : "✗");
    return !ok3;
}
