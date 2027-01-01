// The Switch 2's video decoder API as the host serves it (hle_codec_video.c), without a guest: the buffer protocol, results, sync handles, sync point events and the
// readback, on synthetic red key frames: 16x16 VP9 and VP8 (the ones t_movie_vpx.c decodes) and a 64x64 H.264 baseline frame (stub MediaCodec supplies its red NV12 picture). The SystemEvent functions are stubs that record each event's state.
#include "guest/hle.h"
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#include "media/hle_movie.c"
// The initializer reports the guest's input and output formats in this log.
static char init_log[256];
#pragma push_macro("LOGQ")
#undef LOGQ
#define LOGQ(group, ...) ((void)snprintf(init_log, sizeof init_log, __VA_ARGS__))
#include "media/hle_codec_video.c"
#pragma pop_macro("LOGQ")
#define drain avc_drain   // hle_codec_video.c has its own drain
#include "media/movie_avc_android.c"
#undef drain
#include <assert.h>
void *objmap_get(const void *k) { (void)k; return NULL; } void objmap_put(const void *k, void *v) { (void)k; (void)v; } void *objmap_del(const void *k) { (void)k; return NULL; }   // hle_os.c: 32-bit games only

uint64_t g_t0_ns; uint64_t now_ns(void) { return 1; }
__thread _Atomic int dm_host_work;   // hle_thread.c
static void (*preview_buffer)(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) {
    assert(id == OBS_KIRBY_PREVIEW_BUFFER);
    preview_buffer = fn;
}
static struct { void *ev; int bound, set; } g_ev[16];
static int ev_slot(void *e) { for (int i = 0; i < 16; i++) if (g_ev[i].ev == e) return i; for (int i = 0; i < 16; i++) if (!g_ev[i].ev) { g_ev[i].ev = e; return i; } abort(); }
void hle_bind_system_event(void *e, int autoclear) { (void)autoclear; g_ev[ev_slot(e)].bound = 1; }
void hle_signal_system_event(void *e) { g_ev[ev_slot(e)].set = 1; }
void hle_clear_system_event(void *e) { g_ev[ev_slot(e)].set = 0; }
static int ev_set(void *e) { return g_ev[ev_slot(e)].set; }
static void destroy_ev(void *e) { g_ev[ev_slot(e)].bound = g_ev[ev_slot(e)].set = 0; }   // nn::os::DestroySystemEvent: closing the handle unbinds the event
void *guest_sym(const char *n) { return !strcmp(n, "_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE") ? (void *)destroy_ev : NULL; }
// AV1 (hle_movie_av1.c, MediaCodec or dav1d) is not linked here: its decoders are made and freed through these stand-ins, and decode nothing
static int g_av1_live;
mav1 *mav1_new(void) { g_av1_live++; return (mav1 *)&g_av1_live; }
void mav1_free(mav1 *a) { assert(a == (mav1 *)&g_av1_live); g_av1_live--; }
void mav1_reset(mav1 *a) { (void)a; }
int mav1_decode(mav1 *a, const uint8_t *data, size_t n, mav1_picture *out) { (void)a; (void)data; (void)n; (void)out; return 0; }
const char *mav1_backend(const mav1 *a) { (void)a; return "none (test)"; }
void mav1_set_time(mav1 *a, int64_t ts) { (void)a; (void)ts; }
static int g_fp;   // 1: frame-parallel dav1d, whose packets give no picture and two in turn; 2: every picture so far at the end of the stream
int mav1_async(const mav1 *a) { (void)a; return g_fp; }
void mav1_note_slow(mav1 *a) { (void)a; }
int mav1_key_switch(mav1 *a, const uint8_t *d, size_t n) { (void)a; (void)d; (void)n; return 0; }
static int64_t g_fly[8]; static int g_nfly;
int mav1_flush(mav1 *a, mav1_emit emit, void *ctx) {
    static uint8_t px[16 * 16]; mav1_picture p = {.y = px, .uv = px, .ystride = 16, .uvstride = 16, .w = 16, .h = 16, .matrix = 1}; int n = g_nfly; (void)a;
    for (int i = 0; i < n; i++) emit(ctx, &p, g_fly[i]);
    g_nfly = 0; return n;
}
int mav1_send(mav1 *a, const uint8_t *data, size_t n, int64_t ts, mav1_emit emit, void *ctx) { (void)data; (void)n; g_fly[g_nfly++] = ts; return g_nfly == (g_fp == 1 ? 2 : 8) ? mav1_flush(a, emit, ctx) : 0; }

static const uint8_t vp8[] = {
    0xf0,0x02,0x00,0x9d,0x01,0x2a,0x10,0x00,0x10,0x00,0x00,0x47,0x08,0x85,0x85,0x88,
    0x85,0x84,0x88,0x02,0x02,0x02,0x75,0xaa,0x03,0xf8,0x03,0xfa,0x02,0x0d,0x4d,0x18,
    0x00,0xfe,0xfd,0x6e,0xf3,0xff,0xe3,0x99,0x37,0x30,0xc4,0xff,0x8e,0x6d,0xff,0xf1,
    0x61,0x3c,0x0e,0x28,0xc8,0xff,0xf1,0x51,0x00,
};
static const uint8_t h264[] = {   // Annex B: SPS, PPS, one IDR slice
    0x00,0x00,0x00,0x01,0x67,0x42,0xc0,0x0a,0xdc,0x42,0x6c,0x04,0x40,0x00,0x00,0x03,0x00,0x40,0x00,0x00,0x0c,0xa3,0xc4,0x89,
    0xe0,0x00,0x00,0x00,0x01,0x68,0xce,0x0f,0xc8,0x00,0x00,0x01,0x65,0x88,0x84,0x3a,0x11,0x8a,0x00,0x02,0x18,0xf1,0xc0,0x00,
    0x40,0xf6,0x38,0x00,0x08,0x79,0x49,0xc9,0xc9,0xd7,0x5d,0x75,0xd7,0x5d,0x75,0xd7,0x5d,0x75,0xe0,
};
static const uint8_t vp9[] = {
    0x82,0x49,0x83,0x42,0x00,0x00,0xf0,0x00,0xf6,0x00,0x38,0x24,0x1c,0x18,0x4a,0x00,
    0x00,0x30,0x60,0x00,0x00,0x10,0xbf,0xff,0xf7,0x1d,0xaf,0xff,0xff,0xff,0x5f,0xdf,
    0xff,0xff,0xff,0xf2,0x2a,0xc0,0x00,
};

static void test_preview_first_picture(void *pool) {
    static struct { uint8_t reserved[0x18]; _Alignas(8) uint8_t decoder[0x400]; } player;
    struct { uint8_t reserved[0x98]; cv_sync ready; uint8_t pad[0x18]; uint32_t index; } buffer = {0};
    struct { uint8_t reserved[0x18]; void *output; } frame = {.output = &buffer};
    uint64_t r[31] = {[8] = 3, [21] = (uintptr_t)&player, [29] = (uintptr_t)&frame}, id;
    uint16_t w, h, cw, ch; int64_t ts; bool eos;
    void *dec = player.decoder;
    assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3));
    assert(!h_cv_vp9reg(dec, 0, pool, 0));
    assert(!h_cv_vp9acq(&buffer.index, &buffer.ready, dec));
    assert(!h_cv_vp9start(dec) && h_gs_trywait(&buffer.ready));
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 4312, false));
    assert(cv_of(dec)->nheld == 1 && cv_of(dec)->pictures == 0);
    preview_buffer(r, 0);
    assert(r[8] == 2);
    h_cv_vp9rel(dec, buffer.index, (cv_sync){0});
    assert(!h_cv_vp9acq(&buffer.index, &buffer.ready, dec) && h_gs_trywait(&buffer.ready));
    r[8] = 3;
    preview_buffer(r, 0);
    assert(r[8] == 3 && cv_of(dec)->pictures == 1);
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, buffer.index));
    assert(w == 16 && h == 16 && ts == 4312 && !eos);
    uint8_t rgba[16 * 16 * 4];
    assert(!h_cv_rgba(pool, 0, 0, 0, 16, 16, rgba, 64, sizeof rgba));
    for (size_t i = 0; i < sizeof rgba; i += 4) assert(rgba[i] >= 250 && rgba[i+1] <= 5 && rgba[i+2] <= 5 && rgba[i+3] == 255);
    h_cv_vp9rel(dec, buffer.index, (cv_sync){0});
    assert(!h_cv_vp9acq(&buffer.index, &buffer.ready, dec) && !h_gs_trywait(&buffer.ready));
    preview_buffer(r, 0);
    assert(r[8] == 3);
    assert(!h_cv_vp9fin(dec));
}

// The same start without the game's own gate: the player reads the initial buffer it never released, and gets the first picture, on the submitting thread or the decode thread
static void test_initial_buffer_read(void *pool, const char *thread) {
    static _Alignas(16) uint8_t dec[0x400]; uint32_t idx; cv_sync sync; uint16_t w, h, cw, ch; int64_t ts; bool eos; uint64_t id;
    setenv("DM_CODEC_THREAD", thread, 1); memset(dec, 0, sizeof dec);
    assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3) && !h_cv_vp9reg(dec, 0, pool, 0) && !h_cv_vp9acq(&idx, &sync, dec) && !h_cv_vp9start(dec));
    assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) == CV_NONE);   // nothing sent yet: no picture to give
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 77, false));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) && w == 16 && ts == 77);
    h_cv_vp9rel(dec, 0, sync);   // released after its picture: the ordinary protocol from here on
    assert(!h_cv_vp9acq(&idx, &sync, dec) && !h_gs_trywait(&sync) && h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) == CV_NONE);
    assert(!h_cv_vp9fin(dec));
    setenv("DM_CODEC_THREAD", "0", 1);
}
// nn::movie's player (built into Kirby Air Riders, 1.3.3 main+0xc5f09c): its worker sleeps on a sync point event for each buffer, starting with the empty ones it just registered. Woken for an
// empty one it recycles it, but only while the player is not started: Start winning that race made it read a picture that was not there, a stored error and a null picture (main+0xc624d8).
// So the event of a buffer never released comes with a picture, and Stop still lets go of it
static void test_initial_buffer_event(void *pool, const char *thread) {
    static _Alignas(16) uint8_t dec[0x400], ev[2][0x80]; uint32_t idx[2]; cv_sync sync[2]; uint16_t w, h, cw, ch; int64_t ts; bool eos; uint64_t id;
    setenv("DM_CODEC_THREAD", thread, 1); memset(dec, 0, sizeof dec);
    assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3));
    for (int i = 0; i < 2; i++) {
        assert(!h_cv_vp9reg(dec, (uint32_t)i, (uint8_t *)pool + i * 0x40, 0) && !h_cv_vp9acq(&idx[i], &sync[i], dec) && idx[i] == (uint32_t)i && !sync[i].gen);
        assert(!h_spt_create(ev[i])); }
    assert(!h_spt_request(ev[0], &sync[0]) && !ev_set(ev[0]));   // nothing to wake for: no picture yet
    assert(!h_cv_vp9start(dec) && !ev_set(ev[0]) && !h_gs_trywait(&sync[0]));
    for (int i = 0; i < 2; i++) assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 100 + i, false));
    for (int k = 0; k < 5000 && !ev_set(ev[0]); k++) usleep(1000);
    assert(ev_set(ev[0]) && h_gs_trywait(&sync[0]) && !h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) && w == 16 && ts == 100);
    assert(!h_spt_request(ev[1], &sync[1]));   // the next one, asked for after Start, takes the second picture
    for (int k = 0; k < 5000 && !ev_set(ev[1]); k++) usleep(1000);
    assert(ev_set(ev[1]) && !h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) && ts == 101);
    assert(!h_cv_vp9fin(dec));
    // Read without waiting for the event, right after the packet: the read waits for the picture, as without an event
    memset(dec, 0, sizeof dec); assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3) && !h_cv_vp9reg(dec, 0, pool, 0) && !h_cv_vp9acq(&idx[0], &sync[0], dec) && !h_spt_request(ev[0], &sync[0]));
    assert(!h_cv_vp9start(dec) && !h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 7, false) && !h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) && ts == 7 && !h_cv_vp9fin(dec));
    // Stop before any picture: the event fires, the buffer is recycled over and over, and after Start each buffer waits once
    memset(dec, 0, sizeof dec); assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3) && !h_cv_vp9reg(dec, 0, pool, 0) && !h_cv_vp9acq(&idx[0], &sync[0], dec));
    assert(!h_spt_request(ev[0], &sync[0]) && !ev_set(ev[0]) && !h_cv_vp9start(dec) && !h_cv_vp9stop(dec) && ev_set(ev[0]) && h_gs_trywait(&sync[0]));
    for (int i = 0; i < 3; i++) { h_cv_vp9rel(dec, 0, sync[0]); assert(!h_cv_vp9acq(&idx[0], &sync[0], dec) && h_gs_trywait(&sync[0])); }
    assert(cv_of(dec)->pcount == 1 && !h_cv_vp9start(dec) && !h_gs_trywait(&sync[0]));
    assert(!h_cv_vp9fin(dec));
    // Start again with the same initial handle, without releasing it during Stop. Rearming the event must
    // not queue the same buffer twice or the second picture overwrites the first before the client returns it.
    memset(dec, 0, sizeof dec);
    assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3) && !h_cv_vp9reg(dec, 0, pool, 0) && !h_cv_vp9acq(&idx[0], &sync[0], dec));
    assert(!h_cv_vp9start(dec) && !h_spt_request(ev[0], &sync[0]) && !ev_set(ev[0]));
    assert(!h_cv_vp9stop(dec) && ev_set(ev[0]) && !h_cv_vp9start(dec));
    assert(!h_spt_request(ev[0], &sync[0]) && !ev_set(ev[0]));
    cv_dec *d = cv_of(dec);
    for (int i = 0; i < 2; i++) assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 201 + i, false));
    struct timespec until; clock_gettime(CLOCK_REALTIME, &until); until.tv_sec += 5;
    pthread_mutex_lock(&d->mu);
    while (d->nq) assert(!pthread_cond_timedwait(&d->idle, &d->mu, &until));
    pthread_mutex_unlock(&d->mu);
    assert(ev_set(ev[0]) && !h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) && ts == 201);
    assert(d->pcount == 0 && d->nheld == 1 && d->pictures == 1);
    h_cv_vp9rel(dec, 0, sync[0]);
    assert(!h_cv_vp9acq(&idx[0], &sync[0], dec) && h_gs_trywait(&sync[0]));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) && ts == 202 && !h_cv_vp9fin(dec));
    for (int i = 0; i < 2; i++) memset(&g_ev[ev_slot(ev[i])], 0, sizeof g_ev[0]);
    setenv("DM_CODEC_THREAD", "0", 1);
}
static void test_slow_hardware(void) {   // 30 fps stream: 45 ms a packet is too slow, 20 ms is not, and one long packet is no verdict
    cv_dec d = {0}; int hit = 0;
    for (int i = 0; i < 200; i++) hit += cv_too_slow(&d, 45000000, i * 33333333ll);
    assert(hit == 1);
    memset(&d, 0, sizeof d);
    for (int i = 0; i < 200; i++) assert(!cv_too_slow(&d, i == 90 ? 400000000 : 20000000, i * 33333333ll));
    memset(&d, 0, sizeof d);
    for (int i = 0; i < 200; i++) assert(!cv_too_slow(&d, 45000000, 0));   // no usable times
}


static int match(const mavc *a) {
    return a->nsps == 4 && !memcmp(a->sps,"\x67\x42\x00\x1e",4)
        && a->npps == 2 && !memcmp(a->pps,"\x68\xc0",2);
}
static void packet(mavc *a, const uint8_t *data, size_t n) {
    au_ctx c = {a,0,0,0};
    each_nal(data, n, au_add, &c, a->nal_width);
    assert(c.picture && c.key && c.len == 6 && !memcmp(a->au,"\x00\x00\x00\x01\x65\x88",6));
}
static void test_avc_config(void) {
    const uint8_t annex[]={0,0,0,1,0x67,0x42,0,0x1e,0,0,1,0x68,0xc0,0,0};
    const uint8_t lengths[]={0,0,0,4,0x67,0x42,0,0x1e,0,0,0,2,0x68,0xc0};
    const uint8_t pic[]={0,0,0,1,0x65,0x88};
    const uint8_t idr[]={0,0,0,2,0x65,0x88};
    uint8_t record[]={1,0x42,0,0x1e,0xff,0xe1,0,4,0x67,0x42,0,0x1e,1,0,2,0x68,0xc0};
    mavc a={0};
    mavc_param_sets(&a,annex,sizeof annex); assert(match(&a)); packet(&a,pic,sizeof pic);
    a.dirty=0; mavc_param_sets(&a,lengths,sizeof lengths); assert(match(&a) && !a.dirty);
    packet(&a,idr,sizeof idr);
    free(a.au); a=(mavc){0};
    mavc_avcc(&a,record,sizeof record); assert(match(&a)); packet(&a,idr,sizeof idr); free(a.au);
    a=(mavc){0};
    mavc_param_sets(&a,annex+4,4); mavc_param_sets(&a,annex+11,2); assert(match(&a));
    for (unsigned width=1; width<=4; width*=2) {
        record[4]=(uint8_t)(0xfc+width-1);
        for (int direct=0;direct<2;direct++) {
            a=(mavc){0};
            (direct ? mavc_avcc : mavc_param_sets)(&a,record,sizeof record);
            assert(match(&a) && a.dirty);
            packet(&a,idr+4-width,2+width);
            packet(&a,pic,sizeof pic);
            a.dirty=0; mavc_param_sets(&a,record,sizeof record); assert(match(&a) && !a.dirty);
            free(a.au);
        }
    }
    a=(mavc){0};
    mavc_param_sets(&a,annex,sizeof annex); a.dirty=0;
    record[9]=0x64;
    for (size_t n=0;n<sizeof record;n++) {
        mavc_avcc(&a,record,n); assert(match(&a) && !a.dirty);
        mavc_param_sets(&a,record,n); assert(match(&a) && !a.dirty);
    }
    record[4]=0xfe; mavc_param_sets(&a,record,sizeof record); assert(match(&a) && !a.dirty);
    record[4]=0xff; record[15]=0x65; mavc_avcc(&a,record,sizeof record); assert(match(&a) && !a.dirty);
    record[15]=0x68; record[13]=0x7f; mavc_avcc(&a,record,sizeof record); assert(match(&a) && !a.dirty);
    record[13]=0; mavc_avcc(&a,record,sizeof record); assert(a.dirty && a.sps[1]==0x64);
    // A four-byte size of 0x00000102 must not become a three-byte start code.
    uint8_t long_nal[262]={0,0,1,2,0x65,0x88}; long_nal[261]=0x81;
    au_ctx c={&a,0,0,0}; const uint8_t *data=long_nal; size_t n=sizeof long_nal;
    each_nal(data, n, au_add, &c, a.nal_width);
    assert(c.picture && c.len==262 && a.au[4]==0x65 && a.au[261]==0x81);
    // Only an IDR picture is a point a new decoder can start from.
    const uint8_t slice[]={0,0,0,1,0x41,0x88};
    c=(au_ctx){&a,0,0,0}; data=slice; n=sizeof slice;
    each_nal(data, n, au_add, &c, a.nal_width);
    assert(c.picture && !c.key && c.len==6); free(a.au);
}

// All transfer, remote and original initializers use the same host decoder.
static void test_decoder_initializers(void) {
    _Alignas(16) uint8_t target[0x400] = {0};
    const uint8_t record[] = {1,0x42,0,0x1e,0xff,0xe1,0,4,0x67,0x42,0,0x1e,1,0,2,0x68,0xc0};
    size_t size = 0;
#define INIT(tag, kind, call) do { \
        init_log[0] = 0; \
        assert(!(call)); \
        assert(strstr(init_log, "1280x720, input format 3, output format 4")); \
        cv_dec *d = cv_of(target); \
        assert(d && d->codec == kind && d->w == 1280 && d->h == 720 && d->csd_n == size); \
        if (size) assert(!memcmp(d->csd, record, size) && d->avc && match(d->avc) && d->avc->nal_width == 4); \
        assert(!h_cv_##tag##fin(target) && !cv_of(target)); \
    } while (0)
#define FAMILY(tag, kind, ...) do { \
        INIT(tag, kind, h_cv_##tag##init(target,target,4096,512,1280,720,2,3,4, ##__VA_ARGS__)); \
        INIT(tag, kind, h_cv_##tag##init2(target,512,1280,720,2,3,4, ##__VA_ARGS__)); \
        INIT(tag, kind, h_cv_##tag##tm(target,target,4096,512,1280,720,2,3,4,5, ##__VA_ARGS__)); \
        INIT(tag, kind, h_cv_##tag##rm(target,512,1280,720,2,3,4,5, ##__VA_ARGS__)); \
        INIT(tag, kind, h_cv_##tag##rm19(target,512,4096,1280,720,2,3,4, ##__VA_ARGS__)); \
    } while (0)
    FAMILY(av1, CV_AV1);
    FAMILY(vp8, CV_VP8);
    FAMILY(vp9, CV_VP9);
    for (int config = 0; config < 2; config++) {
        const void *p = config ? record : NULL;
        size = config ? sizeof record : 0;
        FAMILY(h264, CV_H264, p, size);
        INIT(h264, CV_H264, h_cv_h264init3(target,target,4096,512,1280,720,2,3,4,5,p,size));
    }
#undef FAMILY
#undef INIT
}

int main(void) {
    _Alignas(16) static uint8_t dec[0x400], pool[3][0x40], spt[0x80], mem[16 * 16 * 4];
    uint64_t size, align, id; uint32_t idx; cv_sync sync; uint16_t w, h, cw, ch; int64_t ts; bool eos;
    setenv("DM_CODEC_THREAD", "0", 1);   // the protocol below on the submitting thread, where a picture is in its buffer when Submit returns; the decode thread at the end

    test_avc_config();
    test_decoder_initializers();

    // Pools: one picture each, NV12 (format 3, as Bananza asks)
    cv_pref pref = h_cv_pref(16, 16, 3, 0);
    assert(!h_cv_poolsize(&size, &align, &pref, 1) && size >= 16 * 16 * 4 && align == CV_NATIVE_ALIGN);   // a native image's picture on its own 16 KB page
    for (int i = 0; i < 3; i++) assert(!h_cv_pool(pool[i], mem, size, &pref, 1, 0) && pool_of(pool[i]));

    // Decoder: the submission-ready event is bound in its type and signalled
    assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3));
    cv_dec *d = cv_of(dec); assert(d && d->vpx_ok);
    void *ev = NULL; assert(!h_cv_vp9event(&ev, dec) && ev == dec + CV_EVENT_OFF && g_ev[ev_slot(ev)].bound && ev_set(ev));

    // Registering makes a buffer acquirable at once, its sync handle signalled; an empty queue answers 3604
    for (uint32_t i = 0; i < 2; i++) assert(!h_cv_vp9reg(dec, i, pool[i], 0));
    for (uint32_t i = 0; i < 2; i++) { assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == i && sync.magic == CV_SYNC && sync.gen == 0 && h_gs_trywait(&sync)); }
    assert(h_cv_vp9acq(&idx, &sync, dec) == CV_NONE);
    assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) == CV_NONE);

    // Released: acquirable again with a new handle that signals once a picture is in the buffer; the picture's properties and its NV12 / RGBA readback
    h_cv_vp9rel(dec, 0, sync);
    assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 0 && sync.gen == 1 && !h_gs_trywait(&sync));
    assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) == CV_NONE);
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 1000, false) && id == 1);
    assert(h_gs_trywait(&sync));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) && w == 16 && h == 16 && cw == 16 && ch == 16 && ts == 1000 && !eos);
    uint8_t nv12[16 * 16 * 3 / 2], rgba[16 * 16 * 4];
    assert(!h_cv_nv12(pool[0], 0, 0, 0, 16, 16, nv12, 16, 256, nv12 + 256, 16, 128));
    for (int i = 0; i < 256; i++) assert(abs(nv12[i] - 81) <= 3);
    for (int i = 256; i < 384; i += 2) { assert(abs(nv12[i] - 90) <= 3); assert(abs(nv12[i + 1] - 240) <= 3); }
    uint8_t y[256], uv[128];   // separate planes
    assert(!h_cv_nv12(pool[0], 0, 0, 0, 16, 16, y, 16, 256, uv, 16, 128) && !memcmp(y, nv12, 256) && !memcmp(uv, nv12 + 256, 128));
    assert(!h_cv_rgba(pool[0], 0, 0, 0, 16, 16, rgba, 64, sizeof rgba));
    for (int i = 0; i < 1024; i += 4) assert(rgba[i] >= 250 && rgba[i + 1] <= 5 && rgba[i + 2] <= 5 && rgba[i + 3] == 255);
    // A part of it with rows further apart, in the other colour orders, in 10 bits and in half floats
    uint8_t part[3 * 40]; uint32_t ten[8 * 8]; __fp16 half[4 * 8 * 8]; memset(part, 7, sizeof part);
    assert(!h_cv_bgra(pool[0], 0, 4, 2, 8, 3, part, 40, sizeof part) && part[0] <= 5 && part[2] >= 250 && part[3] == 255 && part[32] == 7 && part[40 * 2 + 30] >= 250);
    assert(!h_cv_rgbahdr(pool[0], 0, 0, 0, 16, 16, rgba, 64, sizeof rgba) && rgba[0] >= 250 && rgba[3] == 255);   // an 8-bit pool: the same as Rgba
    pool_of(pool[0])->fmt = 6;
    assert(!h_cv_rgbahdr(pool[0], 0, 8, 8, 8, 8, ten, 32, sizeof ten) && (ten[63] & 1023) >= 1000 && (ten[63] >> 10 & 1023) <= 20 && ten[63] >> 30 == 3);
    pool_of(pool[0])->fmt = 3;
    assert(!h_cv_rgbahdrf(pool[0], 0, 0, 0, 8, 8, half, 64, sizeof half) && half[0] > 0.98f && half[1] < 0.02f && half[3] == 1);
    memset(part, 7, sizeof part);
    assert(!h_cv_nv12(pool[0], 0, 2, 2, 8, 2, part, 40, 48, part + 80, 40, 8) && abs(part[40] - 81) <= 3 && part[8] == 7 && abs(part[80] - 90) <= 3 && abs(part[87] - 240) <= 3);

    // No released buffer: pictures wait; the event goes down at CV_READY waiting, packets are refused (3603) at CV_HOLD; a release takes the oldest, and the event stays
    // down until fewer than CV_READY wait
    for (int i = 0; i < CV_HOLD; i++) { assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 2000 + i, false)); assert(ev_set(ev) == (d->nheld < CV_READY)); }
    assert(d->nheld == CV_HOLD && !ev_set(ev));
    assert(h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 9999, false) == CV_BUSY);
    h_cv_vp9rel(dec, 1, sync);
    assert(d->nheld == CV_HOLD - 1 && !ev_set(ev));
    assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 1 && h_gs_trywait(&sync));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) && ts == 2000);

    // Sync point event: armed on an unfilled buffer, signalled when the picture lands; one armed on a filled buffer is signalled at once
    assert(!h_spt_create(spt) && g_ev[ev_slot(spt)].bound);
    h_cv_vp9rel(dec, 0, sync);   // buffer 0 takes the next waiting picture at once
    assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 0);
    assert(!h_spt_request(spt, &sync) && ev_set(spt) && !SPT(spt)->armed);
    assert(!h_cv_vp9reg(dec, 2, pool[2], 0) && !h_cv_vp9acq(&idx, &sync, dec) && idx == 2);
    for (uint32_t i = 0; d->nheld; i ^= 1) { h_cv_vp9rel(dec, i, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == i); assert(ev_set(ev) == (d->nheld < CV_READY)); }   // the other waiting pictures go out; below CV_READY the event is up again
    h_cv_vp9rel(dec, 2, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 2 && !h_gs_trywait(&sync));
    assert(!h_spt_request(spt, &sync) && !ev_set(spt) && SPT(spt)->armed);
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 3000, false) && ev_set(spt) && !SPT(spt)->armed && h_gs_trywait(&sync));

    // End of stream with no data: the next released buffer carries it, with no picture
    assert(!h_cv_vp9submit(&id, dec, NULL, 0, 0, true) && d->eos_pending);
    h_cv_vp9rel(dec, 2, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 2 && h_gs_trywait(&sync));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 2) && eos && w == 0 && h == 0);
    // A player may have more input slots in flight when its movie ends.
    assert(!h_cv_vp9submit(&id, dec, NULL, 0, 0, true));
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 3500, false));
    assert(!d->eos_pending && !d->nheld && !ev_set(ev));
    assert(!h_cv_vp9flush(dec) && ev_set(ev));

    // A pool finalized while its buffer is still registered: the buffer keeps working, its picture has nowhere to go (ASan checks no freed pool is written)
    h_cv_poolfin(pool[1]); assert(!pool_of(pool[1]) && d->buf[1].pool == NULL);
    h_cv_vp9rel(dec, 1, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 1 && !h_gs_trywait(&sync));
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 4000, false) && h_gs_trywait(&sync));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) && ts == 4000 && w == 16);
    // A flush drops the waiting pictures and restarts the decoder; finalize frees it and destroys its event
    assert(!h_cv_vp9flush(dec) && d->nheld == 0 && d->vpx_ok && ev_set(ev));
    assert(!h_cv_vp9fin(dec) && !cv_of(dec) && !g_ev[ev_slot(ev)].bound);
    test_preview_first_picture(pool[0]);
    test_initial_buffer_event(pool, "0"); test_initial_buffer_event(pool, "1");
    test_initial_buffer_read(pool[0], "0"); test_initial_buffer_read(pool[0], "1"); test_slow_hardware();
    // A decoder initialised again in the same memory, cleared in between (Donkey Kong Bananza's second movie): its event is bound anew
    memset(dec, 0, sizeof dec);
    assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3) && cv_of(dec) && g_ev[ev_slot(ev)].bound && ev_set(ev));
    // The session's second decoder and later (Donkey Kong Bananza's guide movies): every packet gives its picture, and the decoder reports no end of stream the player did not
    // send. Ended by the host after 4 packets (the default before), and again at every later packet, the second movie's player aborted (main+0xe1ae94)
    d = cv_of(dec); assert(d->seq >= 2 && !getenv("DM_MOVIE_SKIP"));
    for (int i = 0; i < 2; i++) assert(!h_cv_vp9reg(dec, i, pool[2 * i], 0) && !h_cv_vp9acq(&idx, &sync, dec) && idx == (uint32_t)i);
    for (int i = 0; i < 8; i++) {
        uint32_t k = (uint32_t)i & 1; h_cv_vp9rel(dec, k, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == k && !h_gs_trywait(&sync));
        assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 10000 + i, false) && h_gs_trywait(&sync));
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, k) && w == 16 && ts == 10000 + i && !eos);
    }
    assert(!d->eos_pending && !d->input_ended && d->pictures == 8);
    // DM_MOVIE_SKIP=all (a diagnostic): the stream ends once, on the 5th packet; the packets the player still sends are dropped with no picture and no second end of stream;
    // a flush starts a new stream
    setenv("DM_MOVIE_SKIP", "all", 1);
    assert(!h_cv_vp9flush(dec) && !d->input_ended && !d->stream_pkts);
    for (int i = 0; i < 5; i++) {
        uint32_t k = (uint32_t)i & 1; h_cv_vp9rel(dec, k, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == k);
        assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 20000 + i, false) && h_gs_trywait(&sync));
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, k) && w == 16 && ts == 20000 + i && eos == (i == 4));
    }
    assert(d->input_ended);
    h_cv_vp9rel(dec, 1, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 1);
    for (int i = 0; i < 3; i++) assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 30000 + i, false));
    assert(!h_gs_trywait(&sync) && h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) == CV_NONE && !d->eos_pending && !d->nheld);
    assert(!h_cv_vp9flush(dec) && !d->input_ended);
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 40000, false) && h_gs_trywait(&sync));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) && ts == 40000 && !eos);
    unsetenv("DM_MOVIE_SKIP");
    for (int i = 0; i < 2; i++) assert(!h_cv_vp9unreg(dec, i));
    assert(!h_cv_vp9fin(dec) && !cv_of(dec) && !g_ev[ev_slot(ev)].bound);
    for (int i = 0; i < 3; i += 2) { h_cv_poolfin(pool[i]); assert(!pool_of(pool[i])); }
    // VP8 (libvpx) and H.264 (MediaCodec) take the same protocol: one released buffer, one key frame, its picture read back red
    {   _Alignas(16) static uint8_t d8[0x400], p8[0x40], m8[16 * 16 * 4];
        assert(!h_cv_poolsize(&size, &align, &pref, 1) && !h_cv_pool(p8, m8, size, &pref, 1, 0));
        assert(!h_cv_vp8init2(d8, 0x10000, 16, 16, 1, 1, 3) && cv_of(d8) && cv_of(d8)->codec == CV_VP8 && cv_of(d8)->vpx_ok);
        assert(!h_cv_vp8reg(d8, 0, p8, 0) && !h_cv_vp8acq(&idx, &sync, d8) && idx == 0);
        h_cv_vp8rel(d8, 0, sync); assert(!h_cv_vp8acq(&idx, &sync, d8) && !h_gs_trywait(&sync));
        assert(!h_cv_vp8submit(&id, d8, vp8, sizeof vp8, 7000, false) && h_gs_trywait(&sync));
        assert(!h_cv_vp8props(&w, &h, &cw, &ch, &ts, &eos, d8, 0) && w == 16 && h == 16 && ts == 7000);
        assert(!h_cv_nv12(p8, 0, 0, 0, 16, 16, nv12, 16, 256, nv12 + 256, 16, 128));
        for (int i = 0; i < 256; i++) assert(abs(nv12[i] - 81) <= 3);
        for (int i = 256; i < 384; i += 2) { assert(abs(nv12[i] - 90) <= 4); assert(abs(nv12[i + 1] - 240) <= 4); }
        // Unregistered: no longer acquirable or filled
        h_cv_vp8rel(d8, 0, sync); assert(!h_cv_vp8unreg(d8, 0) && h_cv_vp8acq(&idx, &sync, d8) == CV_NONE && !cv_of(d8)->buf[0].reg);
        assert(!h_cv_vp8fin(d8) && !cv_of(d8)); h_cv_poolfin(p8);
    }
    // SDK 21 / 22 names (Mario Kart World 1.8.0, hle_codec_video.c's "SDK 22" forms): preference with a tiling mode in a 0x40-byte slot, pool without a codec mode, Initialize…ByTransferMemory / ByRemoteMemory,
    // the submission-ready event returned; a VP9 picture goes through as with the older names. (Called from C here: the AAPCS64 stack slots of out / mode, which the hooks take
    // as uint64_t so that Apple's arm64 ABI reads them at sp+0 / sp+8 too, are checked against the SDK's prologues, not by this test)
    {   _Alignas(16) static uint8_t d9[0x400], p9[0x40], m9[16 * 16 * 4]; _Alignas(16) uint8_t slot[0x40]; memset(slot, 0xee, sizeof slot);
        cv_pref p21 = h_cv_pref22(16, 16, 3, 1); assert(sizeof p21 <= sizeof slot); memcpy(slot, &p21, sizeof p21);
        assert(!h_cv_poolsize(&size, &align, (const cv_pref *)slot, 1) && size >= 16 * 16 * 4 && !h_cv_pool22(p9, m9, size, (const cv_pref *)slot, 1) && pool_of(p9));
        assert(!h_cv_vp9tm(d9, m9, 0, 0x10000, 16, 16, 1, 1, 3, 0) && cv_of(d9) && cv_of(d9)->codec == CV_VP9 && cv_of(d9)->vpx_ok);
        void *e21 = h_cv_vp9ev22(d9); assert(e21 == d9 + CV_EVENT_OFF && ev_set(e21));
        assert(!h_cv_vp9reg(d9, 0, p9, 0) && !h_cv_vp9acq(&idx, &sync, d9) && idx == 0);
        h_cv_vp9rel(d9, 0, sync); assert(!h_cv_vp9acq(&idx, &sync, d9) && !h_gs_trywait(&sync));
        assert(!h_cv_vp9submit(&id, d9, vp9, sizeof vp9, 8000, false) && h_gs_trywait(&sync));
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, d9, 0) && w == 16 && h == 16 && ts == 8000);
        // Returning an image for its next picture cannot revoke the fence for the picture already delivered.
        cv_sync first_picture = sync;
        h_cv_vp9rel(d9, idx, first_picture);
        assert(!h_cv_vp9acq(&idx, &sync, d9) && idx == 0 && !h_gs_trywait(&sync));
        assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, d9, idx) == CV_NONE);
        assert(h_gs_trywait(&first_picture));
        assert(!h_spt_request(spt, &first_picture) && ev_set(spt) && !SPT(spt)->armed);
        assert(!h_spt_request(spt, &sync) && !ev_set(spt) && SPT(spt)->armed);
        assert(!h_cv_vp9submit(&id, d9, vp9, sizeof vp9, 9000, false));
        assert(h_gs_trywait(&sync) && ev_set(spt) && !SPT(spt)->armed);
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, d9, idx) && ts == 9000);
        // Released buffers wait for a picture; Flush leaves them waiting, Stop passes their handles (Kirby Air Riders' menu waits for them before Finalize), and so does a release
        // until Start. The buffer still has no picture. From Start on the same handle waits for one again
        cv_sync filled = sync;
        h_cv_vp9rel(d9, 0, sync); assert(!h_cv_vp9acq(&idx, &sync, d9) && !h_gs_trywait(&sync) && !h_spt_request(spt, &sync) && SPT(spt)->armed);
        assert(!h_cv_vp9flush(d9) && !h_gs_trywait(&sync) && !ev_set(spt));
        assert(!h_cv_vp9stop(d9) && h_gs_trywait(&sync) && ev_set(spt) && !SPT(spt)->armed);
        assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, d9, 0) == CV_NONE);
        h_cv_vp9rel(d9, 0, sync); assert(!h_cv_vp9acq(&idx, &sync, d9) && h_gs_trywait(&sync) && !h_spt_request(spt, &sync) && ev_set(spt));
        assert(!h_cv_vp9start(d9) && !h_gs_trywait(&sync) && h_gs_trywait(&filled));
        assert(!h_cv_vp9submit(&id, d9, vp9, sizeof vp9, 9500, false) && h_gs_trywait(&sync));
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, d9, idx) && ts == 9500);
        assert(!h_cv_vp9stop(d9) && !h_cv_vp9start(d9) && h_gs_trywait(&sync));   // a filled buffer is not touched
        assert(!h_cv_vp9fin(d9) && !cv_of(d9));
        memset(d9, 0, sizeof d9); assert(!h_cv_vp9rm(d9, 0x10000, 16, 16, 1, 1, 3, 0) && cv_of(d9) && h_cv_vp9ev22(d9) == d9 + CV_EVENT_OFF);
        assert(!h_cv_vp9fin(d9) && !cv_of(d9) && h_cv_vp9ev22(d9) == NULL);
        memset(d9, 0, sizeof d9); assert(!h_cv_av1tm(d9, m9, 0, 0x10000, 16, 16, 1, 1, 3, 0) && cv_of(d9) && cv_of(d9)->codec == CV_AV1 && cv_of(d9)->av1 && h_cv_av1ev22(d9) == d9 + CV_EVENT_OFF);
        assert(!h_cv_av1fin(d9) && !cv_of(d9) && !g_av1_live);
        memset(d9, 0, sizeof d9); assert(!h_cv_av1rm(d9, 0x10000, 16, 16, 1, 1, 3, 0) && cv_of(d9) && cv_of(d9)->codec == CV_AV1 && !h_cv_av1fin(d9) && !g_av1_live);
        _Alignas(16) uint8_t pa[0x40]; memset(pa, 0x55, sizeof pa); assert(h_cv_aliaspool(pa) == CV_R(2004) && !pool_of(pa));
        h_cv_poolfin(p9);
    }
    {   _Alignas(16) static uint8_t dh[0x400], ph[0x40], mh[64 * 64 * 4]; static uint8_t yuv[64 * 64 * 3 / 2];
        cv_pref p64 = h_cv_pref(64, 64, 3, 0);
        assert(!h_cv_poolsize(&size, &align, &p64, 1) && !h_cv_pool(ph, mh, size, &p64, 1, 0));
        assert(!h_cv_h264init2(dh, 0x10000, 64, 64, 1, 1, 3, NULL, 0) && cv_of(dh) && cv_of(dh)->codec == CV_H264 && cv_of(dh)->avc);
        assert(!h_cv_h264reg(dh, 0, ph, 0) && !h_cv_h264acq(&idx, &sync, dh));
        h_cv_h264rel(dh, 0, sync); assert(!h_cv_h264acq(&idx, &sync, dh) && !h_gs_trywait(&sync));
        assert(!h_cv_h264submit(&id, dh, h264, sizeof h264, 5000000, true) && h_gs_trywait(&sync));   // the end drains the delayed picture
        // The Android decoder sends the parameter sets separately and prefixes the IDR with a four-byte start code.
        mavc *a = cv_of(dh)->avc;
        assert(a->nsps == 21 && !memcmp(a->sps, h264 + 4, 21) && a->npps == 4 && !memcmp(a->pps, h264 + 29, 4));
        assert(!memcmp(a->c->in, "\0\0\0\1", 4) && !memcmp(a->c->in + 4, h264 + 36, sizeof h264 - 36));
        assert(!h_cv_h264props(&w, &h, &cw, &ch, &ts, &eos, dh, 0) && w == 64 && h == 64 && ts == 5000000 && eos);
        assert(!h_cv_nv12(ph, 0, 0, 0, 64, 64, yuv, 64, 4096, yuv + 4096, 64, 2048));
        for (int i = 0; i < 4096; i++) assert(abs(yuv[i] - 81) <= 4);
        for (int i = 4096; i < 6144; i += 2) { assert(abs(yuv[i] - 90) <= 6); assert(abs(yuv[i + 1] - 240) <= 6); }
        assert(!h_cv_h264fin(dh) && !cv_of(dh)); h_cv_poolfin(ph);
    }
    // The decode thread (the default): Submit returns at once and the picture comes from the thread; the thread decodes while the pictures have room (CV_HOLD waiting), the
    // packets queue apart and Submit refuses at CV_QMAX of them; a flush drops the queued packets and waits for a decode running; finalize ends the thread
    unsetenv("DM_CODEC_THREAD");
    {   _Alignas(16) static uint8_t dt[0x400], pt[0x40], mt[16 * 16 * 4];
        assert(!h_cv_poolsize(&size, &align, &pref, 1) && !h_cv_pool(pt, mt, size, &pref, 1, 0));
        assert(!h_cv_vp9init2(dt, 0x10000, 16, 16, 1, 1, 3) && cv_of(dt) && cv_of(dt)->th_ok);
        assert(!h_cv_vp9reg(dt, 0, pt, 0) && !h_cv_vp9acq(&idx, &sync, dt) && idx == 0);
        for (int i = 0; i < 4; i++) {
            h_cv_vp9rel(dt, 0, sync); assert(!h_cv_vp9acq(&idx, &sync, dt) && idx == 0);
            assert(!h_cv_vp9submit(&id, dt, vp9, sizeof vp9, 50000 + i, false));
            for (int k = 0; k < 5000 && !h_gs_trywait(&sync); k++) usleep(1000);
            assert(h_gs_trywait(&sync) && !h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dt, 0) && w == 16 && ts == 50000 + i && !eos);
        }
        h_cv_vp9rel(dt, 0, sync); assert(!h_cv_vp9acq(&idx, &sync, dt));
        assert(!h_cv_vp9submit(&id, dt, vp9, sizeof vp9, 55000, true));
        assert(!h_cv_vp9submit(&id, dt, NULL, 0, 0, true));
        assert(!h_cv_vp9submit(&id, dt, vp9, sizeof vp9, 55001, false));
        for (int k = 0; k < 5000 && !h_gs_trywait(&sync); k++) usleep(1000);
        assert(h_gs_trywait(&sync) && !h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dt, 0) && ts == 55000 && eos);
        assert(cv_of(dt)->stream_pkts == 5 && !ev_set(cv_of(dt)->event));
        assert(!h_cv_vp9stop(dt) && ev_set(cv_of(dt)->event) && !h_cv_vp9start(dt));
        int n = 0;   // buffer 0 holds a picture the game has not released: CV_HOLD pictures wait, then CV_QMAX packets queue
        for (; n < CV_HOLD; n++) assert(!h_cv_vp9submit(&id, dt, vp9, sizeof vp9, 60000 + n, false));
        for (int k = 0; k < 5000 && cv_of(dt)->nheld < CV_HOLD; k++) usleep(1000);
        assert(cv_of(dt)->nheld == CV_HOLD);
        while (n < CV_HOLD + CV_QMAX + 8 && !h_cv_vp9submit(&id, dt, vp9, sizeof vp9, 60000 + n, false)) n++;
        assert(n == CV_HOLD + CV_QMAX && cv_of(dt)->nq == CV_QMAX && cv_of(dt)->nheld == CV_HOLD);
        assert(h_cv_vp9submit(&id, dt, vp9, sizeof vp9, 70000, true) == CV_BUSY && !cv_of(dt)->input_ended);
        assert(!h_cv_vp9flush(dt) && !cv_of(dt)->nq && !cv_of(dt)->busy && !cv_of(dt)->nheld);
        h_cv_vp9rel(dt, 0, sync); assert(!h_cv_vp9acq(&idx, &sync, dt) && idx == 0);   // after the flush the stream starts again at the next key frame
        assert(!h_cv_vp9submit(&id, dt, vp9, sizeof vp9, 80000, false));
        for (int k = 0; k < 5000 && !h_gs_trywait(&sync); k++) usleep(1000);
        assert(h_gs_trywait(&sync) && !h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dt, 0) && ts == 80000);
        for (int i = 0; i < 3; i++) (void)h_cv_vp9submit(&id, dt, vp9, sizeof vp9, 90000 + i, false);   // finalize with packets still queued
        assert(!h_cv_vp9fin(dt) && !cv_of(dt)); h_cv_poolfin(pt);
    }
    {   _Alignas(16) uint8_t da[0x400]; memset(da, 0xab, sizeof da);   // AV1: a host decoder (MediaCodec or dav1d; the stand-ins here), freed with it
        assert(!h_cv_av1init2(da, 0x10000, 16, 16, 1, 1, 3) && cv_of(da) && cv_of(da)->codec == CV_AV1 && !h_cv_av1fin(da) && !cv_of(da) && !g_av1_live); }
    for (g_fp = 1; g_fp <= 2; g_fp++) {   // frame-parallel dav1d while the player takes nothing (Ocarina loading behind its title film): however many pictures a packet brings, none is lost
        _Alignas(16) static uint8_t df[0x400], pf[0x40], mf[16 * 16 * 4]; memset(df, 0, sizeof df); g_nfly = 0;
        assert(!h_cv_poolsize(&size, &align, &pref, 1) && !h_cv_pool(pf, mf, size, &pref, 1, 0));
        assert(!h_cv_av1init2(df, 0x10000, 16, 16, 1, 1, 3) && cv_of(df)->th_ok && !h_cv_av1reg(df, 0, pf, 0) && !h_cv_av1acq(&idx, &sync, df));
        for (int i = 0; i < 40; i++) { assert(!h_cv_av1submit(&id, df, vp9, sizeof vp9, 100 + i, i == 39)); if (i % 3 == 0) usleep(2000); }
        usleep(50000);
        for (int i = 0; i < 40; i++) {
            h_cv_av1rel(df, 0, sync); assert(!h_cv_av1acq(&idx, &sync, df));
            for (int k = 0; k < 2000 && !h_gs_trywait(&sync); k++) usleep(1000);
            assert(h_gs_trywait(&sync) && !h_cv_av1props(&w, &h, &cw, &ch, &ts, &eos, df, 0));
            if (ts != 100 + i || eos != (i == 39)) { printf("picture %d of a stalled film (%d): time %lld, last %d\n", i, g_fp, (long long)ts, eos); return 1; }
        }
        assert(!h_cv_av1fin(df)); h_cv_poolfin(pf);
    }
    g_fp = 0;
    printf("t_codec_video: all passed\n");
    return 0;
}
