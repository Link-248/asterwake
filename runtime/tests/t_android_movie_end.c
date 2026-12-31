// The Android movie decoders with stub_mediacodec: each output has its input's last byte and time, two packets late.
// Drive the movie and nn::codec queues through their entry points. The player gives back just one output at a time.
#include "guest/hle.h"
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#undef PLAT_APPLE
#define PLAT_APPLE 0
#include "media/aac_android.h"
static int refuse_once;
static maac *test_maac_new(int *rate, int *ch, const uint8_t *asc, int n) {
    if (refuse_once) { refuse_once = 0; return NULL; }
    return maac_new(rate, ch, asc, n);
}
#define maac_new test_maac_new
#include "media/hle_movie.c"
#undef maac_new
#include "media/hle_codec_video.c"
#undef PLAT_ANDROID
#define PLAT_ANDROID 1
#include "media/hle_movie_av1.c"
#include <assert.h>

uint64_t g_t0_ns; uint64_t now_ns(void) { return 1; }
__thread _Atomic int dm_host_work;
void dm_host_lock(pthread_mutex_t *m) { pthread_mutex_lock(m); }
void dm_host_helper_qos(plat_qos_t q) {}
void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t stack) { return NULL; }
void *objmap_get(const void *k) { return NULL; }
void *objmap_del(const void *k) { return NULL; }
void objmap_put(const void *k, void *v) {}
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) {}
void hle_bind_system_event(void *e, int autoclear) {}
void hle_signal_system_event(void *e) {}
void hle_clear_system_event(void *e) {}
static void destroy_ev(void *e) {}
void *guest_sym(const char *name) { return !strcmp(name, "_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE") ? (void *)destroy_ev : NULL; }
// Only the phone decoder should run here.
const char *dav1d_version(void) { abort(); }
void dav1d_default_settings(Dav1dSettings *s) { abort(); }
int dav1d_open(Dav1dContext **c, const Dav1dSettings *s) { abort(); }
void dav1d_close(Dav1dContext **c) { abort(); }
void dav1d_flush(Dav1dContext *c) { abort(); }
uint8_t *dav1d_data_create(Dav1dData *d, size_t n) { abort(); }
void dav1d_data_unref(Dav1dData *d) { abort(); }
int dav1d_send_data(Dav1dContext *c, Dav1dData *d) { abort(); }
int dav1d_get_picture(Dav1dContext *c, Dav1dPicture *p) { abort(); }
void dav1d_picture_unref(Dav1dPicture *p) { abort(); }

static int fails;
// Reuse a decoder for tracks whose demuxers supply different AAC headers.
typedef struct { const char *key; uint8_t *bytes; size_t n; int rate, ch; } track;
static int track_buf(const void *md, const char *key, void **out) {
    const track *t = md;
    if (!t->key || strcmp(key, t->key)) return 0;
    *out = (void *)t; return 1;
}
static void *track_data(const void *b) { return ((const track *)b)->bytes; }
static size_t track_size(const void *b) { return ((const track *)b)->n; }
static int track_get(const void *md, const char *key, int *out) {
    const track *t = md;
    int v = !strcmp(key, "sample-rate") ? t->rate : !strcmp(key, "channel-count") ? t->ch : 0;
    if (!v) return 0;
    *out = v; return 1;
}
static void track_set(void *md, const char *key, int v) {
    track *t = md;
    if (!strcmp(key, "sample-rate")) t->rate = v;
    if (!strcmp(key, "channel-count")) t->ch = v;
}
static void check_format(void *self, int rate, int ch, int bytes) {
    track out = {0}; int size, mode;
    assert(!h_movie_OutFmt(self, &out) && !h_movie_OutSize(self, &size, &mode));
    printf("AAC format: %d Hz, %d ch, %d bytes (expected %d, %d, %d)\n", out.rate, out.ch, size, rate, ch, bytes);
    if (out.rate != rate || out.ch != ch || size != bytes) fails++;
}
static void audio_restart(void *self) {
    uint8_t he[] = {0x2b,0x11,0x88,0}, lc[] = {0x13,0x10};
    // ES descriptor with a mono 44.1 kHz AAC-LC AudioSpecificConfig.
    uint8_t esds[] = {3,25,0,1,0, 4,17,0x40,0x15,0,0,0,0,0,0,0,0,0,0,0, 5,2,0x12,0x08, 6,1,2};
    G.find_buf = track_buf; G.data = track_data; G.size = track_size; G.find_i32 = track_get; G.set_i32 = track_set;
    assert(!h_movie_Stop(self));
    assert(!h_movie_Configure(self, &(track){"csd-0", he, sizeof he, 24000, 2}));
    assert(!h_movie_Start(self) && !h_movie_Flush(self));
    check_format(self, 48000, 2, 8192);
    assert(!h_movie_Reset(self) && !h_movie_Start(self));  // Restart the same track without Configure.
    check_format(self, 48000, 2, 8192);
    assert(!h_movie_Stop(self));
    assert(!h_movie_Configure(self, &(track){"esds", esds, sizeof esds, 0, 1}));
    check_format(self, 44100, 1, 2048);
    assert(!h_movie_Reset(self));
    assert(!h_movie_Configure(self, &(track){"csd-0", lc, sizeof lc}));
    check_format(self, 24000, 2, 4096);
}
static void audio(int with_data, int (*restart)(void *)) {
    mdec_t d = {.incap = 8, .type = MD_TYPE_AAC, .fmt = MD_FMT_PCM16, .rate = 48000, .ch = 2, .nout = 1, .started = 1, .ninfree = MD_NIN};
    uint8_t packets[MD_NIN][8];
    for (int i = 0; i < MD_NIN; i++) { d.in[i] = packets[i]; d.infree[i] = i; }
    pthread_mutex_init(&d.mu, NULL); pthread_mutex_init(&d.dmu, NULL); pthread_mutex_init(&d.wmu, NULL); pthread_cond_init(&d.wcv, NULL);
    assert(!pthread_create(&d.wk, NULL, md_worker, &d));
    void *self[2] = {NULL, &d}; int idx, left, count = 0, ends = 0; int64_t pts, first = -1; uint32_t flags;
    if (restart) {
        // Only the initial open fails. Another packet in the same stream must not try again.
        refuse_once = 1;
        for (int i = 0; i < 2; i++) {
            assert(!h_movie_AcqIn(self, &idx, &left));
            d.in[idx][0] = 9;
            assert(!h_movie_SendIn(self, idx, 0, 1, 99000, 0));
        }
        assert(!refuse_once && !d.aac);
        assert(!restart(self) && !h_movie_Start(self));
    }
    for (int i = 1; i <= 4; i++) {
        assert(!h_movie_AcqIn(self, &idx, &left));
        d.in[idx][0] = (uint8_t)i;
        assert(!h_movie_SendIn(self, idx, 0, i == 4 && !with_data ? 0 : 1, i * 21000, i == 4 ? 4 : 0));
    }
    assert(h_movie_AcqIn(self, &idx, &left) == MD_NO_INPUT);
    while (!h_movie_AcqOut(self, &idx, &pts, &flags, &left)) {
        assert(count + ends < 6 && !ends);
        if (d.out[idx].pic) {
            int16_t *pcm = (int16_t *)d.out[idx].frm;
            if (!count) first = pts;
            count++;
            if (d.out[idx].bytes != 16 || pcm[0] != count || pcm[7] != count || pts != count * 21000) fails++;
        }
        if (flags & 4) { ends++; if (pts != 84000 || d.out[idx].pic != with_data) fails++; }
        assert(!h_movie_RelOut(self, idx));
    }
    if (restart) printf("After refusal and %s: ", restart == h_movie_Flush ? "Flush" : restart == h_movie_Reset ? "Reset" : "Stop");
    printf("AAC (%s end packet): first time %lld, %d of %d frames, %d end flags\n", with_data ? "data" : "empty", (long long)first, count, 3 + with_data, ends);
    if (count != 3 + with_data || ends != 1 || d.ninfree != MD_NIN) fails++;
    if (restart) assert(!h_movie_Stop(self));
    else if (with_data) audio_restart(self);
    md_job(&d, MDJ_QUIT); pthread_join(d.wk, NULL); free(d.out[0].frm); free(d.vhdr[0]);
    pthread_mutex_destroy(&d.mu); pthread_mutex_destroy(&d.dmu); pthread_mutex_destroy(&d.wmu); pthread_cond_destroy(&d.wcv);
}

static void video(int codec, int threaded, int with_data, int frames) {
    static const uint8_t ps[] = {0,0,0,1,0x67,0x42,0xc0,0x0a,0xdc,0x7e,0x40,0,0,0,1,0x68,0xce,0x0f,0xc8};
    _Alignas(16) uint8_t dec[0x400] = {0}, pool[0x40] = {0}, mem[CV_NATIVE_ALIGN];
    uint64_t id; uint32_t idx; cv_sync sync; cv_pref pref = h_cv_pref(16, 16, 3, 0);
    setenv("DM_CODEC_THREAD", threaded ? "1" : "0", 1);
    assert(!h_cv_pool(pool, mem, sizeof mem, &pref, 1, 0));
    assert(!cv_dec_init("test", dec, codec, 16, 16, 1, 3, ps, codec == CV_H264 ? sizeof ps : 0));
    assert(!cv_dec_reg(dec, 0, pool, 0) && !cv_dec_acq(&idx, &sync, dec));
    cv_dec *d = cv_of(dec); assert(d->th_ok == threaded);
    int last = frames + !with_data;
    for (int i = 1; i <= last; i++) {
        uint8_t au[] = {0, 0, 0, 1, (uint8_t)(i == 1 ? 0x65 : 0x41), 0x80, (uint8_t)i};
        // AV1 sequence header for a 16 by 16 stream followed by a frame OBU.
        uint8_t av1[] = {0x0a,12,0,0,0,1,0x9f,0xf8,0,0,0,0,0,0,0x32,2,0,(uint8_t)i};
        const uint8_t *p = codec == CV_H264 ? au : av1;
        size_t size = codec == CV_H264 ? sizeof au : sizeof av1;
        assert(!cv_dec_submit(&id, dec, p, i > frames ? 0 : size, i * 1000000, i == last));
    }
    // Wait for the decoder to fill its last free slot before making any room.
    struct timespec limit; clock_gettime(CLOCK_REALTIME, &limit); limit.tv_sec += 2;
    pthread_mutex_lock(&d->mu);
    while (d->nq && d->nheld < CV_HOLD) assert(!pthread_cond_timedwait(&d->idle, &d->mu, &limit));
    pthread_mutex_unlock(&d->mu);
    int got = 0; bool eos = false;
    while (!eos && got < last + 1) {
        uint16_t w, h, cw, ch; int64_t ts;
        cv_dec_rel(dec, 0, sync); assert(!cv_dec_acq(&idx, &sync, dec));
        for (int k = 0; k < 1000 && !h_gs_trywait(&sync); k++) usleep(1000);
        assert(h_gs_trywait(&sync) && !cv_dec_props(&w, &h, &cw, &ch, &ts, &eos, dec, idx));
        got++;
        assert(w == 16 && h == 16 && ts == got * 1000000 && pool_of(pool)->img[0]->planes[0][0] == got);
    }
    printf("%s (thread %d, %s end packet): end on picture %d of %d\n", k_cv_name[codec], threaded, with_data ? "data" : "empty", got, frames);
    if (!eos || got != frames) fails++;
    cv_dec_rel(dec, 0, sync); assert(!cv_dec_acq(&idx, &sync, dec) && !h_gs_trywait(&sync));
    assert(!cv_dec_reset(dec, "flush"));
    assert(!cv_dec_fin(dec)); h_cv_poolfin(pool);
}
int main(void) {
    setenv("DM_AV1_DAV1D_FP", "0", 1);
    for (int data = 0; data <= 1; data++) {
        audio(data, NULL);
        audio(data, h_movie_Flush);
        audio(data, h_movie_Reset);
        audio(data, h_movie_Stop);
        for (int codec = CV_H264; codec <= CV_AV1; codec++)
            for (int thread = 0; thread <= 1; thread++) {
                video(codec, thread, data, CV_HOLD);
                video(codec, thread, data, CV_HOLD + 1 + data);
            }
    }
    printf("== Android movie end: %d failures ==\n", fails);
    return fails != 0;
}
