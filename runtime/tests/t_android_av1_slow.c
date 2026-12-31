// A movie the phone's hardware AV1 decoder decodes slower than it plays (hle_movie_av1.c mav1_note_slow): dav1d takes the running stream over at its next key frame with every picture shown once and
// in order, and the game's next start begins on dav1d. Compiled with stand-ins for MediaCodec (stub_mediacodec/) and dav1d (below: a picture comes DELAY packets after its own)
#include "base/plat.h"
#include <unistd.h>
#define sysconf(k) 8   // the cores of a phone, whatever runs the test
#include "media/hle_movie_av1.c"
static int checks, fails;
#define CHECK(c, ...) do { checks++; int ok = !!(c); fails += !ok; printf("%s ", ok ? "✓" : "✗"); printf(__VA_ARGS__); printf("\n"); } while (0)
enum { DELAY = 3 };
struct Dav1dContext { struct { uint8_t v; int64_t ts; } q[64]; int n, drain; };
static int g_opened; static Dav1dSequenceHeader g_seqh;
const char *dav1d_version(void) { return "test"; }
void dav1d_default_settings(Dav1dSettings *s) { memset(s, 0, sizeof *s); }
int dav1d_open(Dav1dContext **c, const Dav1dSettings *s) { (void)s; *c = calloc(1, sizeof **c); g_opened++; return 0; }
void dav1d_close(Dav1dContext **c) { free(*c); *c = NULL; }
void dav1d_flush(Dav1dContext *c) { c->n = c->drain = 0; }
uint8_t *dav1d_data_create(Dav1dData *d, size_t n) { memset(d, 0, sizeof *d); d->sz = n; return (uint8_t *)(d->data = malloc(n)); }
void dav1d_data_unref(Dav1dData *d) { free((void *)d->data); memset(d, 0, sizeof *d); }
int dav1d_send_data(Dav1dContext *c, Dav1dData *d) { c->q[c->n].v = d->data[d->sz - 1]; c->q[c->n++].ts = d->m.timestamp; c->drain = 0; dav1d_data_unref(d); return 0; }
int dav1d_get_picture(Dav1dContext *c, Dav1dPicture *p) {
    if (!c->n || (c->n <= DELAY && !c->drain)) { c->drain = 1; return DAV1D_ERR(EAGAIN); }
    uint8_t *m = malloc(384); memset(m, c->q[0].v, 384); p->data[0] = m; p->data[1] = m + 256; p->data[2] = m + 320; p->stride[0] = 16; p->stride[1] = 8;
    p->p.w = p->p.h = 16; p->p.bpc = 8; p->p.layout = DAV1D_PIXEL_LAYOUT_I420; p->seq_hdr = &g_seqh; p->m.timestamp = c->q[0].ts;
    memmove(c->q, c->q + 1, (size_t)--c->n * sizeof c->q[0]); return 0;
}
void dav1d_picture_unref(Dav1dPicture *p) { free(p->data[0]); memset(p, 0, sizeof *p); }

static int bits(uint8_t *o, int at, uint32_t v, int n) { while (n--) { if (v >> n & 1) o[at / 8] |= (uint8_t)(0x80 >> at % 8); at++; } return at; }
static size_t unit(uint8_t *o, int id, int key) {   // a temporal unit: for a key frame the sequence header of a 16x16 stream first, then a frame OBU that ends in id
    size_t n = 0;
    if (key) { memset(o, 0, 14); o[n++] = 0x0a; o[n++] = 12; int at = bits(o + n, 0, 0, 3 + 4 + 5 + 12 + 5); at = bits(o + n, at, 3, 4); at = bits(o + n, at, 3, 4); at = bits(o + n, at, 15, 4); bits(o + n, at, 15, 4); n += 12; }
    o[n++] = 0x32; o[n++] = 2; o[n++] = 0; o[n++] = (uint8_t)id; return n;
}
static int seen[256], nseen, badtime;
static void got(void *c, const mav1_picture *p, int64_t ts) { (void)c; if (nseen < 256) seen[nseen] = p->y[0]; nseen++; badtime += ts != p->y[0] * 1000; }
static void packet(mav1 *a, int id, int key) {   // as hle_codec_video.c cv_decode
    uint8_t u[32]; size_t n = unit(u, id, key); mav1_picture p;
    if (!mav1_async(a)) mav1_key_switch(a, u, n);
    if (mav1_async(a)) { mav1_send(a, u, n, id * 1000, got, NULL); return; }
    mav1_set_time(a, id * 1000);
    if (mav1_decode(a, u, n, &p) == 1) got(NULL, &p, p.has_pts ? p.pts : id * 1000);
}
static void end(mav1 *a) { mav1_picture p; if (mav1_async(a)) mav1_flush(a, got, NULL); else while (mav1_decode(a, NULL, 0, &p) == 1) got(NULL, &p, p.pts); }
static int in_order(int to) { int ok = nseen == to && !badtime; for (int i = 0; ok && i < to; i++) ok = seen[i] == i + 1; return ok; }
static void restart(void) { g_mc_slow = -1; g_mc_av1 = -1; g_made = g_opened = nseen = badtime = 0; }

int main(void) {
    const char *tmp = getenv("TMPDIR"); char note[1024], film[1040];
    snprintf(note, sizeof note, "%s/t_av1_slow.%d", tmp ? tmp : "/tmp", (int)getpid()); snprintf(film, sizeof film, "%s.film", note); remove(film);
    setenv("DM_AUTO_FILE", note, 1);
    restart(); mav1 *a = mav1_new();
    for (int i = 1; i <= 40; i++) packet(a, i, i % 16 == 1);
    end(a); CHECK(in_order(40) && !mav1_async(a) && g_made == 1 && !g_opened, "a decoder that keeps up: 40 pictures from it, dav1d never opened");
    mav1_free(a);
    int all = 1;
    for (int at = 1; at <= 32; at++) {   // slow is noticed after packet `at`
        remove(film); restart(); a = mav1_new();
        for (int i = 1; i <= 60; i++) { packet(a, i, i % 16 == 1); if (i == at) mav1_note_slow(a); if (i == at && mav1_async(a)) all = 0; }
        end(a); int ok = in_order(60) && mav1_async(a) && g_made == 1; if (!ok) printf("  noticed after packet %d: %d pictures, %d at a wrong time\n", at, nseen, badtime);
        all &= ok; mav1_free(a);
    }
    CHECK(all, "slow noticed after any of the packets 1 to 32: dav1d from the next key frame, pictures 1 to 60 each once, in order, each at its packet's time");
    restart(); a = mav1_new(); for (int i = 1; i <= 20; i++) packet(a, i, i == 1);
    end(a); CHECK(in_order(20) && mav1_async(a) && !g_made, "the game's next start: dav1d from the first packet, the hardware decoder not opened");
    mav1_free(a);
    remove(film); restart(); a = mav1_new();
    for (int i = 1; i <= 30; i++) { packet(a, i, i == 1); if (i == 5) mav1_note_slow(a); }
    end(a); CHECK(in_order(30) && !mav1_async(a), "a movie with one key frame plays to its end on the decoder it began on");
    mav1_reset(a); nseen = 0; for (int i = 1; i <= 20; i++) packet(a, i, i == 1);
    end(a); CHECK(in_order(20) && mav1_async(a), "and the next movie begins on dav1d");
    mav1_free(a);
    setenv("DM_AV1_SLOW_DAV1D", "0", 1); restart(); a = mav1_new();
    for (int i = 1; i <= 40; i++) { packet(a, i, i % 16 == 1); if (i == 5) mav1_note_slow(a); }
    end(a); CHECK(in_order(40) && !mav1_async(a), "DM_AV1_SLOW_DAV1D=0: neither the note nor the switch");
    mav1_free(a); remove(film);
    printf("== android av1 slow %d checks, %d failed ==\n", checks, fails); return fails != 0;
}
