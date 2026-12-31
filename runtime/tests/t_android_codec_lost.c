// The movie decoders on Android when the phone's decoder is taken away inside a movie (Android does it to an app in the background): the pictures go on with none missing and none
// twice, and the sound goes on. Compiled with a stand-in for the NDK's MediaCodec (stub_mediacodec/)
#include <stdio.h>
#ifdef T_AAC
#include "media/aac_android.c"
#else
#include "media/movie_avc_android.c"
#endif
static int checks, fails;
#define CHECK(c, ...) do { checks++; int ok = !!(c); fails += !ok; printf("%s ", ok ? "✓" : "✗"); printf(__VA_ARGS__); printf("\n"); } while (0)
#ifdef T_AAC
int main(void) {
    int rate = 48000, ch = 2; maac *m = maac_new(&rate, &ch, NULL, 0); int16_t o[64]; int last = 0, got = 0, order = 1;
    for (int i = 1; i <= 40; i++) {
        if (i == 20) stub_take(0);
        uint8_t f[4] = {0, 0, 0, (uint8_t)i}; int64_t pts = i * 1000; int n = maac_decode(m, f, 4, &pts, 0, o, 64);
        if (n) { got += n / 8; order &= o[0] > last && pts == o[0] * 1000; last = o[n - 1]; }
    }
    CHECK(g_made == 2 && order && last == 38, "decoder taken at frame 20: one new decoder, sound in order up to frame %d", last);
    CHECK(got == 38 - STUB_DELAY, "only the %d frames inside the lost decoder are missing (%d of 38 heard)", STUB_DELAY, got);
    stub_take(0); g_refuse = 1000; int made = g_made, quiet = 1;
    for (int i = 0; i < 20; i++) quiet &= maac_decode(m, (uint8_t[]){0, 0, 0, 50}, 4, &(int64_t){0}, 0, o, 64) == 0;
    CHECK(quiet && g_made == made && g_refuse == 1000 - TRIES_MAX, "no decoder to be had: silence, and it stops asking after %d", TRIES_MAX);
    maac_free(m);
    g_refuse = 0; m = maac_new(&rate, &ch, NULL, 0);
    int64_t pts = 4500;
    CHECK(maac_decode(m, (uint8_t[]){7}, 1, &pts, 1, o, 5) == 4 && o[0] == 7 && pts == 4500 && maac_pending(m), "a short slot takes two complete stereo samples");
    CHECK(maac_decode(m, NULL, 0, &pts, 0, o, 64) == 4 && o[0] == 7 && pts == 4541 && !maac_pending(m), "the rest keeps its time plus two samples at 48 kHz");
    maac_free(m);
#else
static uint8_t pic[384]; static int seen[256], nseen;
static void take_all(mavc *a, int flush) { int64_t p; while (mavc_take(a, flush, pic, 16, 16, &p)) { if (nseen < 256) seen[nseen] = pic[0]; nseen++; } }
static int packet(mavc *a, int id, int key) { uint8_t au[] = {0, 0, 0, 1, (uint8_t)(key ? 0x65 : 0x41), 0x80, (uint8_t)id}; return mavc_decode(a, au, sizeof au, id * 1000); }
static int in_order(int from, int to) { if (nseen != to - from + 1) return 0; for (int i = 0; i < nseen; i++) if (seen[i] != from + i) return 0; return 1; }
static mavc *fresh(void) {
    static const uint8_t ps[] = {0, 0, 0, 1, 0x67, 1, 2, 3, 0, 0, 0, 1, 0x68, 1, 2, 3};
    mavc *a = mavc_new(); mavc_param_sets(a, ps, sizeof ps); nseen = 0; g_made = 0; return a;
}
int main(void) {
    for (int at = 1; at <= 41; at++) {   // taken before packet `at` of a stream with a key frame every 16 pictures; the pictures from before the key frame that were still inside may be lost
        mavc *a = fresh();
        for (int i = 1; i <= 40; i++) { if (i == at) stub_take(1); packet(a, i, i % 16 == 1); take_all(a, 0); }
        if (at == 41) stub_take(1);
        take_all(a, 1);
        int edge = at > 16 && (at % 16 == 1 || at % 16 == 2), last = seen[nseen - 1], dup = 0;
        for (int i = 1; i < nseen; i++) dup |= seen[i] <= seen[i - 1];
        if (edge ? dup || last != 40 || nseen < 40 - STUB_DELAY : !in_order(1, 40)) CHECK(0, "taken before packet %d: %d pictures, last %d", at, nseen, last);
        else if (at % 10 == 1) CHECK(1, "taken before packet %d: pictures 1 to 40 each once%s", at, edge ? " (but for those inside at the key frame)" : "");
        mavc_free(a);
    }
    mavc *a = fresh();
    for (int i = 1; i <= 30; i++) { if (i == 10 || i == 12) stub_take(1); packet(a, i, i == 1); take_all(a, 0); }
    take_all(a, 1);
    CHECK(in_order(1, 30) && g_made == 3, "taken twice before the next key frame: pictures 1 to 30 each once");
    mavc_free(a); a = fresh();
    for (int i = 1; i <= 10; i++) { packet(a, i, i == 1); take_all(a, 0); }
    stub_take(1); mavc_drop(a); nseen = 0;
    for (int i = 50; i <= 60; i++) { packet(a, i, i == 50); take_all(a, 0); }
    take_all(a, 1);
    CHECK(in_order(50, 60), "taken, then a seek: the new position plays from its key frame");
    mavc_free(a); a = fresh();
    for (int i = 1; i <= 10; i++) { packet(a, i, i == 1); take_all(a, 0); }
    stub_take(1); g_refuse = 1000;
    for (int i = 11; i <= 40; i++) packet(a, i, 0);
    CHECK(g_refuse == 1000 - TRIES_MAX, "no decoder to be had: it stops asking after %d until the next key frame", TRIES_MAX);
    g_refuse = 0; nseen = 0;
    for (int i = 41; i <= 60; i++) { packet(a, i, i == 41); take_all(a, 0); }
    take_all(a, 1);
    CHECK(in_order(41, 60), "a decoder is there again: pictures from the next key frame");
    mavc_free(a);
#endif
    printf("== android codec lost %d checks, %d failed ==\n", checks, fails); return fails != 0;
}
