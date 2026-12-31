// Synthetic 16x16 red key frames encoded with ffmpeg's libvpx encoders; no game data.
// Include the real decoder, without registering unrelated SDK hooks in this test.
#include "guest/hle.h"
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#include "media/hle_movie.c"
#include "media/aac_android.c"
#include <assert.h>
void *objmap_get(const void *k) { (void)k; return NULL; } void objmap_put(const void *k, void *v) { (void)k; (void)v; } void *objmap_del(const void *k) { (void)k; return NULL; }   // hle_os.c: 32-bit games only

static const uint8_t vp8[] = {
    0xf0,0x02,0x00,0x9d,0x01,0x2a,0x10,0x00,0x10,0x00,0x00,0x47,0x08,0x85,0x85,0x88,
    0x85,0x84,0x88,0x02,0x02,0x02,0x75,0xaa,0x03,0xf8,0x03,0xfa,0x02,0x0d,0x4d,0x18,
    0x00,0xfe,0xfd,0x6e,0xf3,0xff,0xe3,0x99,0x37,0x30,0xc4,0xff,0x8e,0x6d,0xff,0xf1,
    0x61,0x3c,0x0e,0x28,0xc8,0xff,0xf1,0x51,0x00,
};
static const uint8_t vp9[] = {
    0x82,0x49,0x83,0x42,0x00,0x00,0xf0,0x00,0xf6,0x00,0x38,0x24,0x1c,0x18,0x4a,0x00,
    0x00,0x30,0x60,0x00,0x00,0x10,0xbf,0xff,0xf7,0x1d,0xaf,0xff,0xff,0xff,0x5f,0xdf,
    0xff,0xff,0xff,0xf2,0x2a,0xc0,0x00,
};
static void decode(int type, int format, const uint8_t *packet, int size) {
    mdec_t d = { .incap = MD_INCAP, .type = type, .fmt = format, .w = 16, .h = 16 };
    assert(md_vpx(&d, packet, size, 0) == 1);
    const uint8_t *p = d.out[0].frm;
    if (format == MD_FMT_NV12) {
        assert(d.out[0].cap == 16 * 16 * 3 / 2);
        for (int i = 0; i < 256; i++) assert(abs(p[i] - 81) <= 3);
        for (int i = 256; i < 384; i += 2) { assert(abs(p[i] - 90) <= 3); assert(abs(p[i+1] - 240) <= 3); }
    } else {
        assert(d.out[0].cap == 16 * 16 * 4);
        for (int i = 0; i < 1024; i += 4) assert(p[i] >= 250 && p[i+1] <= 5 && p[i+2] <= 5 && p[i+3] == 255);
    }
    vpx_codec_destroy(&d.vpx);
    free(d.out[0].frm);
}
// The frame step's movie signal (dm_movie_playing): a video picture handed out raises it for MD_PLAYING_NS; an audio output does not
static uint64_t test_now = 1000000000ull;
uint64_t now_ns(void) { return test_now; }
__thread _Atomic int dm_host_work;   // hle_thread.c
void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t stack) { (void)fn; (void)arg; (void)prio; (void)stack; return NULL; }   // hle_thread.c: no signalling thread here
void dm_host_lock(pthread_mutex_t *m) { pthread_mutex_lock(m); }
void mavc_drop(mavc *a) { (void)a; }   // no H.264 here
// Format 2 in the game's own memory: A, R, G, B bytes by the library's own factors. Before, the decoder refused it and the film never played
static uint8_t g_px[16 * 16 * 4]; static size_t g_cap = sizeof g_px; static int g_range;
static void *px_data(const void *b) { (void)b; return g_px; }
static size_t px_cap(const void *b) { (void)b; return g_cap; }
static void px_range(void *b, int off, int n) { (void)b; (void)off; g_range = n; }
int nvn_host_write_texture(const void *t, const void *src, int w, int h, size_t row, int *tw, int *th) { (void)t; (void)src; (void)w; (void)h; (void)row; (void)tw; (void)th; return -1; }
int nvn_host_signal_sync(void *s) { (void)s; return 0; }
void *guest_sym(const char *n) { (void)n; return NULL; }
static void argb(void) {
    static mdec_t d = { .incap = MD_INCAP, .type = MD_TYPE_VP9, .fmt = MD_FMT_NV12, .mode = 1, .argb = 1, .w = 16, .h = 16, .nout = MD_NOUT_VIDEO, .started = 1 };
    void *self[2] = { NULL, &d }; int size = 0, mode = 0, buf = 0;
    G.data = px_data; G.cap = px_cap; G.set_range = px_range;
    assert(!h_movie_OutSize(self, &size, &mode) && size == 16 * 16 * 4 && mode == 1);
    assert(md_vpx(&d, vp9, sizeof vp9, 0) == 1); d.out[0].pic = 1;
    assert(!h_movie_GetOut(self, 0, &buf) && g_range == size);
    for (int i = 0; i < size; i += 4) assert(g_px[i] == 255 && g_px[i + 1] >= 215 && g_px[i + 1] <= 230 && g_px[i + 2] <= 55 && g_px[i + 3] <= 10);   // Y 81, U 90, V 240: 224, 46, 0
    g_cap = 100; assert(h_movie_GetOut(self, 0, &buf) == 0x100b); g_cap = sizeof g_px;
    vpx_codec_destroy(&d.vpx); free(d.out[0].frm);
    puts("ARGB film pictures in the game's own memory");
}
static void playing(void) {
    static mdec_t video = { .incap = MD_INCAP, .type = MD_TYPE_VP9, .nout = MD_NOUT_VIDEO, .started = 1 }, audio = { .incap = MD_INCAP, .type = MD_TYPE_VORBIS, .nout = MD_NOUT, .started = 1 };
    pthread_mutex_init(&video.mu, NULL); pthread_mutex_init(&audio.mu, NULL);
    void *vs[2] = { NULL, &video }, *as[2] = { NULL, &audio };
    int idx, left; int64_t pts; uint32_t flags;
    assert(!dm_movie_playing());
    audio.outq[0] = 0; audio.noutq = 1;
    assert(!h_movie_AcqOut(as, &idx, &pts, &flags, &left) && idx == 0 && !dm_movie_playing());
    video.outq[0] = 3; video.noutq = 1;
    assert(!h_movie_AcqOut(vs, &idx, &pts, &flags, &left) && idx == 3 && dm_movie_playing());
    g_dfthr = 1; assert(!g_ndfq);   // no signalling thread: the queue is looked at here. Several outputs ready behind one notification: each one taken announces the rest
    video.outq[0] = 4; video.outq[1] = 5; video.noutq = 2;
    assert(!h_movie_AcqOut(vs, &idx, &pts, &flags, &left) && left == 1 && g_ndfq == 1 && g_dfq[0].ev == 1); g_ndfq = 0;
    assert(!h_movie_AcqOut(vs, &idx, &pts, &flags, &left) && !left && !g_ndfq); g_dfthr = 0;
    test_now += MD_PLAYING_NS - 1; assert(dm_movie_playing());
    assert(h_movie_AcqOut(vs, &idx, &pts, &flags, &left) == MD_NO_OUTPUT && dm_movie_playing());   // no picture ready: nothing handed out, the signal is not renewed
    test_now += 1; assert(!dm_movie_playing());
    puts("movie signal: a video picture raises it for half a second, audio outputs do not");
}
// A Flush (a seek, or a movie that loops) must not end the movie's Vorbis sound. A synthetic one-channel stream (both block sizes 64, all-zero residue; no game data), made as the demuxer hands it over:
// the identification and setup headers, then raw audio packets. Before the fix, stb_vorbis_flush_pushdata left the decoder searching for an Ogg page and it gave no sample again
typedef struct { unsigned char data[1024]; int bits; } vpkt;
static void vbits(vpkt *p, unsigned value, int n) { for (int i = 0; i < n; i++, p->bits++) p->data[p->bits / 8] |= ((value >> i) & 1) << (p->bits % 8); }
static void vhead(vpkt *p, int type) { vbits(p, type, 8); for (int i = 0; i < 6; i++) vbits(p, "vorbis"[i], 8); }
static void vcodebook(vpkt *p, int lookup) {
    vbits(p, 0x564342, 24); vbits(p, 1, 16); vbits(p, 1, 24);     // one dimension, one entry
    vbits(p, 0, 1); vbits(p, 0, 1); vbits(p, 0, 5);                // unordered, dense, one-bit code
    vbits(p, lookup, 4);
    if (lookup) { vbits(p, (788u << 21) | 1, 32); vbits(p, 0, 32); vbits(p, 0, 4); vbits(p, 0, 1); vbits(p, 0, 1); }   // minimum 1.0, delta 0.0, one-bit multiplicand, no sequence
}
static int vorbis_samples(mdec_t *d, vpkt *packets, int n) {
    int got = 0; for (int i = 0; i < n; i++) got += md_vorbis(d, packets[i].data, (packets[i].bits + 7) / 8, 0); return got;
}
// One channel, blocksizes as in the identification header (0x66: both 64; 0x86: 64 and 256), one mode per window size in use; packets as vaudio makes them
static void vstream(mdec_t *d, vpkt *id, vpkt *setup, int blocksizes, int modes) {
    vhead(id, 1); vbits(id, 0, 32); vbits(id, 1, 8); vbits(id, 48000, 32); for (int i = 0; i < 3; i++) vbits(id, 0, 32); vbits(id, blocksizes, 8); vbits(id, 1, 8);
    vhead(setup, 5); vbits(setup, 1, 8); vcodebook(setup, 0); vcodebook(setup, 1);
    vbits(setup, 0, 6); vbits(setup, 0, 16);                                          // one time configuration
    vbits(setup, 0, 6); vbits(setup, 1, 16); vbits(setup, 0, 5); vbits(setup, 0, 2); vbits(setup, 5, 4); vbits(setup, 0, 6);   // one floor 1, no partitions
    vbits(setup, 0, 16); vbits(setup, 0, 24); vbits(setup, 32, 24); vbits(setup, 31, 24); vbits(setup, 0, 6); vbits(setup, 0, 8);   // residue 0: partition size 32, classbook 0
    vbits(setup, 1, 3); vbits(setup, 0, 1); vbits(setup, 1, 8);                       // pass 0 uses vector codebook 1
    vbits(setup, 0, 6); vbits(setup, 0, 16); vbits(setup, 0, 1); vbits(setup, 0, 1); vbits(setup, 0, 2);   // one mapping, no coupling, reserved bits
    vbits(setup, 0, 8); vbits(setup, 0, 8); vbits(setup, 0, 8);
    vbits(setup, modes - 1, 6); for (int m = 0; m < modes; m++) { vbits(setup, m, 1); vbits(setup, 0, 16); vbits(setup, 0, 16); vbits(setup, 0, 8); }   // mode m: short (0) or long (1) window
    vbits(setup, 1, 1);
    d->vhdr[0] = id->data; d->vhdr_n[0] = (id->bits + 7) / 8; d->vhdr[1] = setup->data; d->vhdr_n[1] = (setup->bits + 7) / 8;
    pthread_mutex_init(&d->mu, NULL); pthread_mutex_init(&d->dmu, NULL);
}
static void vaudio(vpkt *p, int modes, int blockflag, int prev_long, int next_long) {   // the window flags are only in a long window's packet
    vbits(p, 0, 1);
    if (modes > 1) { vbits(p, blockflag, 1); if (blockflag) { vbits(p, prev_long, 1); vbits(p, next_long, 1); } }
    vbits(p, 1, 1); vbits(p, 255, 8); vbits(p, 255, 8); vbits(p, 0, 1); vbits(p, 0, 32);
}
static void vorbis_flush(void) {
    static vpkt id, setup, audio[8]; static mdec_t d = { .incap = MD_INCAP, .type = MD_TYPE_VORBIS, .nout = MD_NOUT, .started = 1 };
    vstream(&d, &id, &setup, 0x66, 1);
    for (int i = 0; i < 8; i++) vaudio(&audio[i], 1, 0, 0, 0);
    int before = vorbis_samples(&d, audio, 8);
    assert(before > 0);
    void *self[2] = { NULL, &d };
    assert(h_movie_Flush(self) == 0);
    assert(vorbis_samples(&d, audio, 8) == before);   // the stream starts afresh: the same samples again
    assert(h_movie_Flush(self) == 0 && h_movie_Flush(self) == 0);   // Dread and others flush twice in a row
    assert(vorbis_samples(&d, audio, 8) == before);
    puts("Vorbis movie sound: the samples come again after a Flush");
}

// MediaCodec holds two packets. A seek must discard them and give the first PCM block again.
static void aac_flush(unsigned ch) {
    stub_audio_frames = 1024;
    mdec_t d = {.incap = MD_INCAP, .type = MD_TYPE_AAC, .nout = MD_NOUT_AAC, .started = 1, .ch = (int)ch, .rate = 48000};
    pthread_mutex_init(&d.dmu, NULL); pthread_mutex_init(&d.mu, NULL);
    int16_t first[1024 * 6]; size_t first_n = 1024 * ch * 2;
    for (uint8_t i = 1; i <= 12; i++) {
        assert(md_aac(&d, &i, 1, 0) == (i > STUB_DELAY));
        if (i <= STUB_DELAY) continue;
        assert(d.out[0].bytes == first_n);
        for (unsigned j = 0; j < 1024 * ch; j++) assert(((int16_t *)d.out[0].frm)[j] == i - STUB_DELAY);
        if (i == STUB_DELAY + 1) memcpy(first, d.out[0].frm, first_n);
    }
    // Without a flush the next block still belongs to the previous position.
    assert(md_aac(&d, (uint8_t[]){1}, 1, 0));
    assert(d.out[0].bytes == first_n && memcmp(first, d.out[0].frm, first_n));
    void *self[2] = {NULL, &d};
    for (int repeat = 0; repeat < 3; repeat++) {
        assert(!h_movie_Flush(self));
        for (uint8_t i = 1; i <= STUB_DELAY + 1; i++) assert(md_aac(&d, &i, 1, 0) == (i > STUB_DELAY));
        assert(d.out[0].bytes == first_n && !memcmp(first, d.out[0].frm, first_n));
    }
    md_aac_close(&d); free(d.out[0].frm);
    pthread_mutex_destroy(&d.dmu); pthread_mutex_destroy(&d.mu);
    printf("AAC %u channels: seek / repeated Flush restarts with the original PCM and frame count\n", ch);
}
// HE-AAC in an ES descriptor as the SDK's demuxer hands it over in "esds". A 24 kHz core with SBR decodes to 2,048 samples a packet at 48 kHz
static void aac_he(void) {
    static const uint8_t lc[] = {0x13, 0x10}, he[] = {0x2b, 0x11, 0x88, 0x00}, both[] = {0x13, 0x10, 0x56, 0xe5, 0x98}, ps[] = {0xeb, 0x09, 0x88, 0x00};   // 24 kHz: AAC-LC; SBR first; SBR after; parametric stereo
    aac_info in;
    assert(aac_config(lc, 2, &in) && in.rate == 24000 && in.ch == 2 && !in.sbr);
    assert(aac_config(he, 4, &in) && in.rate == 48000 && in.ch == 2 && in.sbr);
    assert(aac_config(both, 5, &in) && in.rate == 48000 && in.ch == 2 && in.sbr);
    assert(aac_config(ps, 4, &in) && in.rate == 48000 && in.ch == 2 && in.sbr);
    assert(!aac_config(lc, 1, &in));
    uint8_t box[] = {0,0,0,0, 3,24,0,1,0, 4,19,0x40,0x15,0,0,0,0,0,0,0,0,0,0,0, 5,4,0x2b,0x11,0x88,0};
    size_t cn = sizeof box - 4;
    size_t an = 0, bn = 0; const uint8_t *asc = aac_esds(box + 4, cn, &an), *boxed = aac_esds(box, cn + 4, &bn);
    assert(asc && asc == boxed && an == bn && an >= 2 && aac_config(asc, an, &in) && in.sbr && in.rate == 48000);
    for (size_t cut = 0; cut < (size_t)(asc - (box + 4)) + an; cut++) assert(!aac_esds(box + 4, cut, &bn));   // cut short anywhere: refused
    mdec_t d = {.incap = MD_INCAP, .type = MD_TYPE_AAC, .nout = MD_NOUT_AAC, .mode = 1, .started = 1, .ch = 2, .rate = 24000};   // what the demuxer says: the core's rate
    d.vhdr[0] = malloc(an); memcpy(d.vhdr[0], asc, an); d.vhdr_n[0] = (int)an;
    md_aac_config(&d, NULL); assert(d.rate == 48000 && d.sbr);
    void *self[2] = {NULL, &d}; int size = 0, mode = 0; assert(!h_movie_OutSize(self, &size, &mode) && size == 2048 * 2 * 2);
    stub_audio_frames = 2048;
    for (uint8_t i = 1; i <= 8; i++) {
        assert(md_aac(&d, &i, 1, 0) == (i > STUB_DELAY));
        if (i > STUB_DELAY) assert(d.out[0].bytes == 2048 * 2 * 2);
    }
    assert(d.aac->an == sizeof he && !memcmp(d.aac->asc, he, sizeof he));
    md_aac_close(&d); free(d.out[0].frm); free(d.vhdr[0]);
    puts("HE-AAC: the configuration is read from esds, and a packet is 2,048 samples at the full rate");
}
// At a window change each packet leaves with (previous blocksize + its blocksize) / 4 samples. With blocksizes 64 / 256, stb_vorbis gives 176 and 32 for a long window before a short one and the short one,
// where the specification has 128 and 80. Samples kept across a change do not survive a Flush
static void vorbis_window_change(void) {
    static vpkt id, setup, audio[11]; static mdec_t d = { .incap = MD_INCAP, .type = MD_TYPE_VORBIS, .nout = MD_NOUT, .started = 1 };
    static const int window[11] = { 256, 256, 256, 64, 64, 256, 256, 64, 256, 64, 256 };
    vstream(&d, &id, &setup, 0x86, 2);
    for (int i = 0; i < 11; i++) vaudio(&audio[i], 2, window[i] == 256, i && window[i - 1] == 256, i == 10 || window[i + 1] == 256);
    void *self[2] = { NULL, &d };
    for (int run = 0; run < 2; run++) {
        assert(!md_vorbis(&d, audio[0].data, (audio[0].bits + 7) / 8, 0));   // the first packet only primes the overlap
        for (int i = 1; i < 11; i++) {
            assert(md_vorbis(&d, audio[i].data, (audio[i].bits + 7) / 8, 0));
            assert(d.out[0].bytes == (size_t)(window[i - 1] + window[i]) / 4 * sizeof(int16_t));
        }
        assert(!d.hold_n);   // the last window has a long one after it: nothing lies past its centre
        assert(h_movie_Flush(self) == 0);
        for (int i = 0; i < 3; i++) md_vorbis(&d, audio[i].data, (audio[i].bits + 7) / 8, 0);
        assert(d.hold_n);    // the long window before a short one left samples behind
        assert(h_movie_Flush(self) == 0 && !d.hold_n && !d.vb_prev);
    }
    puts("Vorbis movie sound: outputs as long as the specification says at a window change");
}
// An output takes the values asked for and leaves the rest for the next one; at most what is kept
static void vorbis_split(void) {
    static mdec_t d = { .incap = MD_INCAP, .type = MD_TYPE_VORBIS, .nout = MD_NOUT, .started = 1 };
    d.hold_cap = 1472 + 128; d.hold = malloc(d.hold_cap * sizeof *d.hold); d.hold_n = d.hold_cap;
    for (size_t i = 0; i < d.hold_n; i++) d.hold[i] = (int16_t)i;
    assert(md_vorbis_emit(&d, 0, 1024) && d.out[0].bytes == 1024 * sizeof *d.hold && d.hold_n == 576);
    assert(((int16_t *)d.out[0].frm)[1023] == 1023 && d.hold[0] == 1024);
    assert(md_vorbis_emit(&d, 0, 1024) && d.out[0].bytes == 576 * sizeof *d.hold && !d.hold_n);
    assert(!md_vorbis_emit(&d, 0, 1024));
    puts("Vorbis movie sound: an output takes the length asked for and leaves the rest");
}
// Pure red, green and blue in the colours of an HDR film (BT.2020) come out as such; 18 wide: the vector and the single-pixel loops
static void wide_colours(void) {
    static const uint8_t yuv[3][3] = {{74, 97, 240}, {164, 47, 25}, {29, 240, 119}};
    for (int c = 0; c < 3; c++) {
        uint8_t y[18 * 2], u[9], v[9], out[18 * 2 * 4];
        memset(y, yuv[c][0], sizeof y); memset(u, yuv[c][1], sizeof u); memset(v, yuv[c][2], sizeof v);
        vpx_image_t im = {.fmt = VPX_IMG_FMT_I420, .cs = VPX_CS_BT_2020, .range = VPX_CR_STUDIO_RANGE, .d_w = 18, .d_h = 2, .planes = {y, u, v}, .stride = {18, 9, 9}};
        md_rgba(&im, out, 18, 2);
        for (int i = 0; i < 18 * 2; i++) for (int k = 0; k < 3; k++) assert(k == c ? out[4 * i + k] > 250 : out[4 * i + k] < 5);
    }
}
int main(void) {
    wide_colours();
    argb(); playing();
    vorbis_flush();
    aac_flush(2); aac_flush(6); aac_he();
    vorbis_window_change();
    vorbis_split();
    int w = 0, h = 0;
    assert(!vp8_size(vp8, 9, &w, &h));
    assert(vp8_size(vp8, sizeof vp8, &w, &h) && w == 16 && h == 16);
    for (int format = MD_FMT_ABGR; format <= MD_FMT_NV12; format++) {
        decode(3, format, vp9, sizeof vp9);
        decode(2, format, vp8, sizeof vp8);
    }
    puts("VP8 and VP9 key frames: NV12 and RGBA pixels match");
}
