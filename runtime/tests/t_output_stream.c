// hle_audio.c unit test: SDK 21's OutputStream on the host's AudioOut. A write of interleaved float frames becomes one 16-bit interleaved block,
// the free frame count is the capacity less the frames queued, played blocks come back (the release event fires) and the count recovers; a purge after a stop
// drops what was queued; the states are 0 not open, 1 stopped, 2 started.
// A copy out of a queued block that takes 3 ms while g_slow is set, and a free that notices when that block is given away meanwhile
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static _Atomic int g_slow, g_lost; static const char *_Atomic g_from;
static void slow_copy(void *d, const void *s, size_t n) {
    if (atomic_load(&g_slow)) { atomic_store(&g_from, (const char *)s); usleep(3000); atomic_store(&g_from, NULL); if (atomic_load(&g_lost)) return; }
    memcpy(d, s, n);
}
static void watch_free(void *p, size_t span) { const char *f = atomic_load(&g_from); if (f && f >= (char *)p && f < (char *)p + span) atomic_store(&g_lost, 1); free(p); }
#undef memcpy
#define memcpy(d, s, n) slow_copy(d, s, n)
#define free(p) watch_free(p, sizeof *(p) + 4 * 960)
#include "media/hle_audio.c"
#undef memcpy
#undef free
#include <time.h>
__thread _Atomic int dm_host_work;   // defined by the graphics host in a full build
uint64_t g_t0_ns; uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static struct { const void *k; void *v; } om[8];
int dm_sdk_ounce(void) { return 0; }
void *objmap_get(const void *k) { for (int i = 0; i < 8; i++) if (om[i].k == k) return om[i].v; return NULL; }
void objmap_put(const void *k, void *v) { for (int i = 0; i < 8; i++) if (!om[i].k) { om[i].k = k; om[i].v = v; return; } }
void *objmap_del(const void *k) { for (int i = 0; i < 8; i++) if (om[i].k == k) { om[i].k = 0; return om[i].v; } return NULL; }
static _Atomic int g_sig;
uint64_t hle_system_event_binding(void *ev) { return (uintptr_t)ev; }
int hle_signal_system_event_binding(uint64_t id) { hle_signal_system_event((void *)(uintptr_t)id); return 1; }
void hle_signal_system_event(void *g) { (void)g; atomic_fetch_add_explicit(&g_sig, 1, memory_order_seq_cst); }
void hle_bind_system_event(void *g, int autoclear) { (void)g; (void)autoclear; }
module_t *module_of(const void *p) { (void)p; return NULL; }
int dm_guest_as_contains(uintptr_t a) { (void)a; return 0; }
void dm_host_helper_qos(qos_class_t q) { (void)q; }

static int signalled(int since) { for (int i = 0; i < 500 && atomic_load(&g_sig) == since; i++) usleep(1000); return atomic_load(&g_sig) != since; }   // the notify thread signals
static uint64_t wall_ms(uint64_t since) { return (now_ns() - since) / 1000000; }
#define FAIL(...) do { printf("FAIL " __VA_ARGS__); puts(""); return 1; } while (0)
int main(void) {
    enum { CAP = 4800, FRAMES = 960 };   // capacity 100 ms, writes of 20 ms
    char stream[0x350] = {0}, ev[64], name[0x100];
    h_os_DefaultDev(name);
    if (!name[0]) FAIL("no default virtual device name");
    if (h_os_State(stream) != OS_NONE) FAIL("state of a stream never opened");
    int32_t fmt[3] = {OS_FLOAT, 2, 48000};
    if (h_os_Open(stream, ev, NULL, 0, name, fmt, CAP, CAP - FRAMES, 0)) FAIL("open");
    if (h_os_State(stream) != OS_STOPPED || h_os_Free(stream) != CAP) FAIL("after open: state %d, free %d", h_os_State(stream), h_os_Free(stream));
    int32_t bad[3] = {6, 2, 48000};   // ADPCM
    char other[0x350] = {0};
    if (!h_os_Open(other, NULL, NULL, 0, name, bad, CAP, 0, 0) || h_os_State(other) != OS_NONE || h_os_FmtOk(name, (const os_format *)bad)) FAIL("an ADPCM stream opened");
    for (int i = 0; i < 2; i++) {
        int32_t wide[] = {OS_PCM16, i ? 0x10002 : 9, RATE_MAX};
        if (h_os_FmtOk(name, (const os_format *)wide)) FAIL("offered %d output channels", wide[1]);
        if (h_os_OpenPoll(other, NULL, 0, name, wide, CAP) != AUD_BAD_CHANNELS || h_os_State(other) != OS_NONE) FAIL("opened %d output channels", wide[1]);
    }
    // every linear format, at another rate: the queue is played at the stream's own rate, and a query agrees with the open
    { static const uint8_t p8[2] = {0x40, 0x80}, p24[6] = {9, 0, 0x40, 9, 0, 0x80}; static const int32_t p32[2] = {0x40000009, INT32_MIN}; static const int16_t p16[2] = {0x4000, INT16_MIN};
      const void *in[] = {p8, p16, p24, p32}; char label[64] = "movie", got[64];
      for (int f = OS_PCM8; f <= OS_PCM32; f++) {
          int32_t fm[3] = {f, 2, 44100};
          if (!h_os_FmtOk(name, (const os_format *)fm) || h_os_Open(other, NULL, NULL, 0, name, fm, CAP, 0, 0)) FAIL("format %d at 44.1 kHz", f);
          ostream *s = os_of(other); aout *out = ao(s->key);
          if (h_os_Write(other, in[f - 1], 1) != 1) FAIL("format %d: write", f);
          const int16_t *q = ((oblock *)out->q[0])->pcm;
          if (out->rate != 44100 || h_os_Format(other)->rate != 44100 || q[0] != 0x4000 || q[1] != INT16_MIN) FAIL("format %d: rate %d, samples %d %d", f, out->rate, q[0], q[1]);
          h_os_Gain(other, 0.5f, 0); h_os_SetName(other, label); h_os_GetName(got, other);
          if (h_os_GetGain(other) != 0.5f || h_os_Cap(other) != CAP || strcmp(got, "movie")) FAIL("gain, capacity or name");
          void *const all[] = {other}; h_os_StopN(all, 1); h_os_Purge(other); h_os_Close(other);
      } }

    // interleaved float, as the game writes it (Xenoblade Chronicles 2's Switch 2 program; read as planar, all its sound came out an octave low): the block keeps the order, scaled to 16 bits and clamped
    static float pcm[2 * FRAMES];
    for (int i = 0; i < FRAMES; i++) { pcm[2 * i] = (float)i / FRAMES; pcm[2 * i + 1] = i == 1 ? 2.0f : -0.5f; }
    if (h_os_Write(stream, pcm, FRAMES) != FRAMES) FAIL("write");
    if (h_os_Free(stream) != CAP - FRAMES) FAIL("free after one write: %d", h_os_Free(stream));
    ostream *o = os_of(stream); aout *a = ao(o->key);
    oblock *k = (oblock *)a->q[0];
    if (k->b.size != FRAMES * 2 * 2 || k->pcm[0] != 0 || k->pcm[1] != -16383 || k->pcm[3] != 32767 || k->pcm[2 * 480] != (int16_t)(0.5f * 32767.0f))
        FAIL("block layout: size %llu, %d %d %d %d", (unsigned long long)k->b.size, k->pcm[0], k->pcm[1], k->pcm[3], k->pcm[960]);
    for (int i = 1; i < CAP / FRAMES; i++) if (h_os_Write(stream, pcm, FRAMES) != FRAMES) FAIL("write %d", i);
    if (h_os_Free(stream) != 0 || h_os_Write(stream, pcm, FRAMES) != 0) FAIL("a full stream took more frames");

    // a stream that starts has room at once: its event fires before any block has played (eFootball Kick-Off! waits for it before the first write)
    { char s2[0x350] = {0}, ev2[64]; int32_t f2[3] = {OS_PCM16, 2, 0};
      if (h_os_OpenPoll(s2, NULL, 0, name, f2, CAP) || h_os_Format(s2)->rate != 48000 || h_os_Format(s2)->format != OS_PCM16) FAIL("open without an event, or its format");
      h_os_Close(s2);
      if (h_os_Open(s2, ev2, NULL, 0, name, fmt, CAP, 0, 0)) FAIL("second open");
      int before = atomic_load(&g_sig);
      if (h_os_Start(s2) || !signalled(before)) FAIL("no event at the start");
      h_os_Stop(s2); h_os_Close(s2); atomic_store(&g_sig, 0); }

    // started, AAudio plays the 100 ms in real time: the frames come back and the event fired
    if (h_os_Start(stream) || h_os_State(stream) != OS_STARTED) FAIL("start");
    uint64_t t0 = now_ns();
    while (h_os_Free(stream) != CAP && now_ns() - t0 < 5000000000ull) usleep(2000);
    uint64_t ms = (now_ns() - t0) / 1000000;
    if (h_os_Free(stream) != CAP) FAIL("frames not played back in 5 s: free %d", h_os_Free(stream));
    if (ms < 60) FAIL("100 ms of frames played in %llu ms", (unsigned long long)ms);
    if (!atomic_load(&g_sig)) FAIL("no release event");

    // a purge while the output plays: the block it is reading stays until it has stopped, and it plays on afterwards
    for (int i = 0; i < 20; i++) {
        if (h_os_Write(stream, pcm, FRAMES) != FRAMES) FAIL("write %d before a purge", i);
        atomic_store(&g_slow, 1); t0 = now_ns(); while (!atomic_load(&g_from) && now_ns() - t0 < 1000000000ull) usleep(100);
        h_os_Purge(stream); atomic_store(&g_slow, 0);
        if (atomic_load(&g_lost)) FAIL("a purge freed the block that was being played");
        if (h_os_Free(stream) != CAP || h_os_State(stream) != OS_STARTED) FAIL("purge %d of a playing stream", i);
    }
    if (h_os_Write(stream, pcm, FRAMES) != FRAMES) FAIL("write after the purges");
    t0 = now_ns(); while (h_os_Free(stream) != CAP && now_ns() - t0 < 5000000000ull) usleep(2000);
    if (h_os_Free(stream) != CAP) FAIL("silent after a purge");

    // stopped with frames queued, a purge drops them
    if (h_os_Write(stream, pcm, FRAMES) != FRAMES || h_os_Write(stream, pcm, FRAMES) != FRAMES) FAIL("write after playing");
    h_os_Stop(stream);
    if (h_os_State(stream) != OS_STOPPED) FAIL("stop");
    h_os_Purge(stream);
    if (h_os_Free(stream) != CAP) FAIL("purge left %d frames queued", CAP - h_os_Free(stream));
    h_os_Close(stream);
    if (h_os_State(stream) != OS_NONE) FAIL("state after close");
    // AudioOut at 44.1 kHz: played at its own rate, and each buffer taken back while others wait fires the event again
    char out[0x100] = {0}, ev3[64]; int32_t param[2] = {44100, 2}; static int16_t tone[4][2 * 4410]; static gbuf blk[4];
    if (h_au_Open(out, ev3, "", (const uint8_t *)param)) FAIL("AudioOut at 44.1 kHz");
    if (h_au_Rate(out) != 44100) FAIL("rate %d", h_au_Rate(out));
    for (int i = 0; i < 4; i++) { h_au_SetBuf(&blk[i], tone[i], sizeof tone[i], sizeof tone[i]); if (!h_au_Append(out, &blk[i])) FAIL("append"); }
    if (*(uint64_t *)((char *)&blk[0] + 0x10) != sizeof tone[0]) FAIL("the SDK's own accessor reads the buffer size at +0x10");
    if (h_au_Start(out)) FAIL("start at 44.1 kHz");
    t0 = now_ns(); while (h_au_Played(out) < 4 * 4410 && wall_ms(t0) < 5000) usleep(1000);
    uint64_t ms44 = wall_ms(t0);
    if (h_au_Played(out) != 4 * 4410 || ms44 < 340) FAIL("400 ms at 44.1 kHz: %llu frames in %llu ms", (unsigned long long)h_au_Played(out), (unsigned long long)ms44);
    usleep(20000);
    for (int i = 0; i < 4; i++) {
        int before = atomic_load(&g_sig);
        if (h_au_Released(out) != &blk[i]) FAIL("release order");
        if (i < 3 && !signalled(before)) FAIL("no event with %d buffers still to take back", 3 - i);
    }
    if (h_au_Released(out)) FAIL("a fifth buffer");
    h_au_Stop(out); h_au_Close(out);
    // A gain change with a time slides over it: 10 ms from full to silent, the same for both channels, then silence
    { static char s3[0x350]; static int16_t loud[2 * 960], heard[2 * 960]; int32_t f3[3] = {OS_PCM16, 2, 48000};
      for (int i = 0; i < 2 * 960; i++) loud[i] = 10000;
      if (h_os_OpenPoll(s3, NULL, 0, name, f3, CAP) || h_os_Write(s3, loud, 960) != 960) FAIL("open for the fade");
      aout *a = ao(os_of(s3)->key); atomic_store(&a->state, STATE_STARTED);
      h_os_Gain(s3, 0, 10000000); pull(a, (uint8_t *)heard, sizeof heard / 2); pull(a, (uint8_t *)heard + sizeof heard / 2, sizeof heard / 2);
      if (heard[0] < 9950 || abs(heard[2 * 240] - 5000) > 60 || heard[2 * 240] != heard[2 * 240 + 1] || heard[2 * 480] || h_os_GetGain(s3) != 0) FAIL("fade: %d %d %d", heard[0], heard[2 * 240], heard[2 * 480]);
      atomic_store(&a->state, STATE_STOPPED); h_os_Close(s3); }
    printf("OutputStream: 100 ms played in %llu ms, %d release events\n", (unsigned long long)ms, atomic_load(&g_sig));
    return 0;
}
