// A low-latency output with one callback thread per playing stream. Stop waits for the last callback.
#include <aaudio/AAudio.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

struct AAudioStreamBuilder { int ch, rate; AAudioStream_dataCallback callback; void *ctx; };
struct AAudioStream { AAudioStreamBuilder cfg; pthread_t thread; _Atomic int running; };
void (*stub_aaudio_open)(void *ctx);
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b) { *b = calloc(1, sizeof **b); return *b ? AAUDIO_OK : AAUDIO_ERROR_NO_MEMORY; }
const char *AAudio_convertResultToText(aaudio_result_t r) { (void)r; return "stub"; }
const char *AAudio_convertStreamStateToText(aaudio_stream_state_t s) { (void)s; return "stub"; }
void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int v) { b->ch = v; }
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int v) { b->rate = v; }
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback f, void *c) { b->callback = f; b->ctx = c; }
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback f, void *c) { (void)b; (void)f; (void)c; }
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **s) {
    if (stub_aaudio_open) stub_aaudio_open(b->ctx);
    *s = calloc(1, sizeof **s); if (!*s) return AAUDIO_ERROR_NO_MEMORY;
    (*s)->cfg = *b;
    return AAUDIO_OK;
}
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { free(b); return AAUDIO_OK; }
int32_t AAudioStream_getFramesPerBurst(AAudioStream *s) { return s->cfg.rate / 200; }
static int64_t now_us(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static void *play(void *p) {
    AAudioStream *s = p; int frames = AAudioStream_getFramesPerBurst(s);
    int16_t pcm[frames * s->cfg.ch];
    int64_t next = now_us();
    while (atomic_load(&s->running)) {
        s->cfg.callback(s, s->cfg.ctx, pcm, frames);
        next += (int64_t)frames * 1000000 / s->cfg.rate;
        int64_t wait = next - now_us();
        if (wait > 0) usleep((useconds_t)wait);
    }
    return NULL;
}
aaudio_result_t AAudioStream_requestStart(AAudioStream *s) {
    atomic_store(&s->running, 1);
    if (!pthread_create(&s->thread, NULL, play, s)) return AAUDIO_OK;
    atomic_store(&s->running, 0); return AAUDIO_ERROR_NO_MEMORY;
}
aaudio_result_t AAudioStream_requestStop(AAudioStream *s) {
    if (atomic_exchange(&s->running, 0)) pthread_join(s->thread, NULL);
    return AAUDIO_OK;
}
aaudio_result_t AAudioStream_close(AAudioStream *s) { AAudioStream_requestStop(s); free(s); return AAUDIO_OK; }
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *s) { return 4 * AAudioStream_getFramesPerBurst(s); }
int32_t AAudioStream_getDeviceId(AAudioStream *s) { return 1; }
int32_t AAudioStream_getPerformanceMode(AAudioStream *s) { return AAUDIO_PERFORMANCE_MODE_LOW_LATENCY; }
int32_t AAudioStream_getSampleRate(AAudioStream *s) { return s->cfg.rate; }
int32_t AAudioStream_getSharingMode(AAudioStream *s) { return AAUDIO_SHARING_MODE_SHARED; }
aaudio_stream_state_t AAudioStream_getState(AAudioStream *s) { return atomic_load(&s->running) ? AAUDIO_STREAM_STATE_STARTED : AAUDIO_STREAM_STATE_STOPPED; }
aaudio_result_t AAudioStream_setBufferSizeInFrames(AAudioStream *s, int32_t n) { return n; }
aaudio_result_t AAudioStream_waitForStateChange(AAudioStream *s, aaudio_stream_state_t i, aaudio_stream_state_t *o, int64_t t) { abort(); }
