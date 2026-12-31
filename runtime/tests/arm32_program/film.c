// A film of one picture through the movie decoder of a 32-bit game: its buffers, media data and events are 32-bit objects, made by movie.c's code
#include "guest/hle.h"
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#include "media/hle_movie.c"
#include <assert.h>
static struct { const void *k; void *v; } om[8];   // hle_os.c
void *objmap_get(const void *k) { for (int i = 0; i < 8; i++) if (om[i].k == k) return om[i].v; return NULL; }
void objmap_put(const void *k, void *v) { for (int i = 0; i < 8; i++) if (!om[i].k) { om[i].k = k; om[i].v = v; return; } abort(); }
void *objmap_del(const void *k) { for (int i = 0; i < 8; i++) if (om[i].k == k) { om[i].k = NULL; return om[i].v; } return NULL; }
int nvn_host_write_texture(const void *t, const void *src, int w, int h, size_t row, int *tw, int *th) { (void)t; (void)src; (void)w; (void)h; (void)row; (void)tw; (void)th; return -1; }
int nvn_host_signal_sync(void *s) { (void)s; return 0; }
static const uint8_t vp9[] = {   // 16x16, red (t_movie_vpx.c)
    0x82,0x49,0x83,0x42,0x00,0x00,0xf0,0x00,0xf6,0x00,0x38,0x24,0x1c,0x18,0x4a,0x00,0x00,0x30,0x60,0x00,0x00,0x10,0xbf,0xff,0xf7,0x1d,0xaf,0xff,0xff,0xff,0x5f,0xdf,0xff,0xff,0xff,0xf2,0x2a,0xc0,0x00,
};
static uint32_t *words(size_t n) { uint32_t *w = arm32_ptr(arm32_alloc_aux(n * 4, 16)); memset(w, 0, n * 4); return w; }
static void wait_for(uint32_t *count, uint32_t n) { for (int i = 0; i < 2000 && atomic_load((_Atomic uint32_t *)count) < n; i++) usleep(1000); assert(atomic_load((_Atomic uint32_t *)count) >= n); }

void film(void) {
    uint32_t *self = words(4), *events = words(4), *count = words(4), *media = words(24 * 5 + 1), *format = words(24 * 5 + 1), *buffer = words(4);
    for (int i = 0; i < 4; i++) events[i] = arm32_out(GUEST_P(count + i));
    uint8_t *picture = (uint8_t *)words(16 * 16 * 3 / 2 / 4), *input;
    for (int round = 0; round < 2; round++) {
        self[1] = self[2] = 0x1234; memset(count, 0, 16);
        h_movie_Decoder(self, MD_TYPE_VP9, MD_FMT_NV12, 1, 0);
        assert(self[0] == arm32_out(GUEST_P(guest_sym("_ZTVN5movie7DecoderE"))) + 8 && self[1] == 0x1234 && self[2] == 0x1234 && md_of(self));
        G.set_i32(media, "width", 16); G.set_i32(media, "height", 16);
        assert(!h_movie_Configure(self, media) && md_of(self)->w == 16 && !h_movie_RegEv(self, events) && !h_movie_Start(self));
        wait_for(count, 1);
        int i, left, size, mode; int64_t time; uint32_t flags;
        assert(!h_movie_AcqIn(self, &i, &left) && !h_movie_GetIn(self, i, buffer) && G.cap(buffer) == MD_INCAP && G.size(buffer) == MD_INCAP);
        input = G.data(buffer); assert(arm32_out(GUEST_P(input)) == buffer[0]);
        memcpy(input, vp9, sizeof vp9);
        assert(!h_movie_SendIn(self, i, 0, sizeof vp9, 40000, 0));
        wait_for(count + 1, 1); assert(count[2] == 1 && !count[3]);
        assert(!h_movie_AcqOut(self, &i, &time, &flags, &left) && time == 40000 && !h_movie_OutSize(self, &size, &mode) && size == 16 * 16 * 3 / 2);
        G.set_data(buffer, picture, (size_t)size); memset(picture, 0, (size_t)size);
        assert(!h_movie_GetOutFmt(self, i, buffer, format) && G.size(buffer) == (size_t)size);
        int v = 0; assert(G.find_i32(format, "nv12-uv-offset", &v) && v == 256 && !G.find_i32(format, "nothing", &v));
        assert(G.find_i32(format, "crop", &v) && !v && format[24 + 4 * 2 + 2] == 15 && format[24 + 4 * 2 + 3] == 15);   // the third key
        for (int k = 0; k < 256; k++) assert(abs(picture[k] - 81) <= 3);
        for (int k = 256; k < size; k += 2) assert(abs(picture[k] - 90) <= 3 && abs(picture[k + 1] - 240) <= 3);
        assert(!h_movie_RelOut(self, i) && !h_movie_Stop(self));
        h_movie_DecD1(self); assert(!md_of(self) && h_movie_Start(self));
    }
    int blocks = 0; for (md_block *b = g_md_blocks[1]; b; b = b->next) blocks++;
    assert(blocks == MD_NIN);   // the first film's memory served the second
    // Sound: the codec's data comes out of the media data as a buffer
    static const uint8_t lc[] = {0x13, 0x10}; uint32_t *sound = words(24 * 5 + 1), *csd = words(4); uint8_t *asc = (uint8_t *)words(1); memcpy(asc, lc, 2);
    h_movie_Decoder(self, MD_TYPE_AAC, MD_FMT_PCM16, 1, 0); assert(md_of(self) && md_of(self)->incap == MD_INCAP_AUDIO32);
    G.set_data(csd, asc, 2); G.set_range(csd, 0, 2); G.set_i32(sound, "csd-0", (int)arm32_out(GUEST_P(csd)));
    assert(!h_movie_Configure(self, sound) && md_of(self)->rate == 24000 && md_of(self)->ch == 2 && md_of(self)->vhdr_n[0] == 2);
    h_movie_DecD1(self);
}
