// Stand-in for the NDK's MediaCodec for the movie tests: a decoder that gives one output for each input, STUB_DELAY inputs later, and answers only errors once it has been taken
// away (stub_take). By default a picture is 16x16 NV12 filled with the packet's last byte and audio is 4 stereo samples of it. A video decoder gives nothing before a key frame
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
typedef int media_status_t;
typedef struct { int32_t offset, size; int64_t presentationTimeUs; uint32_t flags; } AMediaCodecBufferInfo;
typedef struct { int w, h, ch; } AMediaFormat;
static int stub_audio_frames = 4;
typedef struct AMediaCodec { int video, lost, keyed, n, eos, fmt; AMediaFormat format; uint8_t in[256], out[6 * 1024 * 2]; struct { uint8_t v; int64_t pts; } q[64]; } AMediaCodec;
enum { AMEDIA_OK = 0, AMEDIA_ERROR_UNKNOWN = -10000 };
enum { AMEDIACODEC_INFO_TRY_AGAIN_LATER = -1, AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED = -2, AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED = -3, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM = 4 };
#define STUB_DELAY 2
#define K(n) static const char *const AMEDIAFORMAT_KEY_##n __attribute__((unused)) = #n;
K(MIME) K(WIDTH) K(HEIGHT) K(COLOR_FORMAT) K(MAX_INPUT_SIZE) K(STRIDE) K(SLICE_HEIGHT) K(DISPLAY_CROP) K(COLOR_STANDARD) K(COLOR_RANGE) K(SAMPLE_RATE) K(CHANNEL_COUNT) K(IS_ADTS) K(PCM_ENCODING)
static AMediaCodec *g_codec[2]; static int g_made, g_refuse;   // the newest audio [0] and video [1] decoder; decoders made; the next that many cannot be made
static void stub_take(int video) { if (g_codec[video]) g_codec[video]->lost = 1; }
static AMediaFormat *AMediaFormat_new(void) { return calloc(1, sizeof(AMediaFormat)); }
static void AMediaFormat_delete(AMediaFormat *f) { free(f); }
static void AMediaFormat_setString(AMediaFormat *f, const char *k, const char *v) { (void)f; (void)k; (void)v; }
static void AMediaFormat_setInt32(AMediaFormat *f, const char *k, int32_t v) {
    if (!strcmp(k, "WIDTH")) f->w = v;
    if (!strcmp(k, "HEIGHT")) f->h = v;
    if (!strcmp(k, "CHANNEL_COUNT")) f->ch = v;
}
static void AMediaFormat_setBuffer(AMediaFormat *f, const char *k, const void *p, size_t n) { (void)f; (void)k; (void)p; (void)n; }
static bool AMediaFormat_getInt32(AMediaFormat *f, const char *k, int32_t *v) { if (!strcmp(k, "WIDTH") || !strcmp(k, "HEIGHT")) { *v = f->w == 64 && f->h == 64 ? 64 : 16; return true; } return false; }
static bool __attribute__((unused)) AMediaFormat_getRect(AMediaFormat *f, const char *k, int32_t *l, int32_t *t, int32_t *r, int32_t *b) { (void)f; (void)k; (void)l; (void)t; (void)r; (void)b; return false; }
static AMediaCodec *AMediaCodec_createDecoderByType(const char *mime) {
    if (g_refuse > 0) { g_refuse--; return NULL; }
    AMediaCodec *c = calloc(1, sizeof *c); c->video = !strncmp(mime, "video", 5); c->fmt = c->video; c->keyed = !strcmp(mime, "video/av01"); g_codec[c->video] = c; g_made++; return c;
}
static media_status_t AMediaCodec_configure(AMediaCodec *c, AMediaFormat *f, void *w, void *x, uint32_t fl) { c->format = *f; (void)w; (void)x; (void)fl; return AMEDIA_OK; }
static media_status_t AMediaCodec_start(AMediaCodec *c) { (void)c; return AMEDIA_OK; }
static media_status_t AMediaCodec_stop(AMediaCodec *c) { return c->lost ? AMEDIA_ERROR_UNKNOWN : AMEDIA_OK; }
static media_status_t AMediaCodec_delete(AMediaCodec *c) { if (g_codec[c->video] == c) g_codec[c->video] = NULL; free(c); return AMEDIA_OK; }
static media_status_t __attribute__((unused)) AMediaCodec_flush(AMediaCodec *c) { if (c->lost) return AMEDIA_ERROR_UNKNOWN; c->n = c->eos = c->keyed = 0; return AMEDIA_OK; }
static media_status_t AMediaCodec_getName(AMediaCodec *c, char **n) { (void)c; *n = NULL; return AMEDIA_OK; }
static void AMediaCodec_releaseName(AMediaCodec *c, char *n) { (void)c; (void)n; }
static AMediaFormat *AMediaCodec_getOutputFormat(AMediaCodec *c) { AMediaFormat *f = AMediaFormat_new(); *f = c->format; return f; }
static ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec *c, int64_t us) { (void)us; return c->lost ? AMEDIA_ERROR_UNKNOWN : 0; }
static uint8_t *AMediaCodec_getInputBuffer(AMediaCodec *c, size_t i, size_t *cap) { (void)i; *cap = sizeof c->in; return c->in; }
static media_status_t AMediaCodec_queueInputBuffer(AMediaCodec *c, size_t i, off_t o, size_t n, uint64_t pts, uint32_t fl) {
    (void)i; (void)o; if (c->lost) return AMEDIA_ERROR_UNKNOWN;
    if (fl & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) { c->eos = 1; return AMEDIA_OK; }
    if (c->video && (c->in[4] & 31) == 5) c->keyed = 1;
    if (n && (c->keyed || !c->video)) { c->q[c->n].v = c->in[n - 1]; c->q[c->n++].pts = (int64_t)pts; }
    return AMEDIA_OK;
}
static ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec *c, AMediaCodecBufferInfo *info, int64_t us) {
    (void)us; if (c->lost) return AMEDIA_ERROR_UNKNOWN;
    if (c->fmt) { c->fmt = 0; return AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED; }
    *info = (AMediaCodecBufferInfo){0};
    if (!c->n && c->eos) { info->flags = AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM; return 0; }
    if (!c->n || (c->n <= STUB_DELAY && !c->eos)) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    if (!c->video) {
        int n = stub_audio_frames * c->format.ch;
        if ((size_t)n > sizeof c->out / 2) abort();
        for (int k = 0; k < n; k++) ((int16_t *)(void *)c->out)[k] = c->q[0].v;
        info->size = n * 2;
    } else if (c->format.w == 64 && c->format.h == 64) {   // t_codec_video's red IDR
        memset(c->out, 81, 4096);
        for (int k = 4096; k < 6144; k += 2) { c->out[k] = 90; c->out[k + 1] = 240; }
        info->size = 6144;
    } else { memset(c->out, c->q[0].v, 384); info->size = 384; }
    info->presentationTimeUs = c->q[0].pts;
    memmove(c->q, c->q + 1, (size_t)--c->n * sizeof c->q[0]); return 0;
}
static uint8_t *AMediaCodec_getOutputBuffer(AMediaCodec *c, size_t i, size_t *n) { (void)i; *n = sizeof c->out; return c->out; }
static media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec *c, size_t i, bool r) { (void)c; (void)i; (void)r; return AMEDIA_OK; }
