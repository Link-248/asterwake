// The hardware Opus decoder hooks (hle_codec.c) over a stand-in for the sdk's software OpusDecoder C interface. The stand-in lays its OpusDecoderType out as SDK 21's
// InitializeOpusDecoderImpl does (Ocarina of Time's sdk+0x327750: the work buffer at +0 and +8, its size at +0x10, rate and channels at +0x18). No game module is needed.
// Checked: ResetHardwareOpusDecoder and FinalizeHardwareOpusDecoder of the older interface reach the software decoder's own state, not its work buffer (0.3.12 reset the work
// buffer as a decoder: Ocarina of Time's sound streams decoded to silence), and a manager's decoder (SDK 21) still enqueues, decodes, dequeues, resets and finalizes.
// Also: a decoder the software class built in the game's object (the OpusDecoder vtable at hw - 8, nothing in objmap) is decoded, reset and finalized in place by the C hooks,
// and an object without that vtable, or whose word before it is not readable, is not taken for one.
#include "media/hle_codec.c"
#include <assert.h>
#include <sys/mman.h>
#include <unistd.h>
uint64_t g_t0_ns;
uint64_t now_ns(void) { static uint64_t t; return t += 3000000000ull; }   // each call 3 s on: the 10 s window lines come within a test

// The test runs on the host stack and has no loaded guest modules.
__asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(dm_bigstack_enter) "\n"
        PLAT_ASM_SYM(dm_bigstack_enter) ":\n    br x16\n");
module_t *g_mod;
int g_nmod;
void *module_sym(module_t *m, const char *name) { (void)m; (void)name; return NULL; }

static int checks, fails;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)

// objmap (hle_os.c) as a small table
static const void *om_k[64]; static void *om_v[64];
void *objmap_get(const void *k) { for (int i = 0; i < 64; i++) if (om_k[i] == k) return om_v[i]; return NULL; }
void objmap_put(const void *k, void *v) { for (int i = 0; i < 64; i++) if (!om_k[i]) { om_k[i] = k; om_v[i] = v; return; } abort(); }
void *objmap_del(const void *k) { for (int i = 0; i < 64; i++) if (om_k[i] == k) { om_k[i] = NULL; return om_v[i]; } return NULL; }
void hle_bind_system_event(void *ev, int autoclear) { (void)ev; (void)autoclear; }
static uint64_t binding_id = 1;
uint64_t hle_system_event_binding(void *ev) { (void)ev; return binding_id; }
static int signals;
int hle_signal_system_event_binding(uint64_t binding) { if (binding != binding_id) return 0; signals++; return 1; }

// The software decoder stand-in: the state as the sdk writes it; each call records the state it was given
typedef struct { void *work0, *work8; size_t size; int rate, ch; } soft_state;
static const void *last_reset, *last_fini; static int resets, finis;
static size_t s_wsize(int rate, int ch) { (void)rate; return 0x100 * (size_t)ch; }
static int s_init(void *st, int rate, int ch, void *buf, size_t size) { soft_state *s = st; s->work0 = s->work8 = buf; s->size = size; s->rate = rate; s->ch = ch; memset(buf, 0x5a, size); return 0; }
static void s_fini(void *st) { last_fini = st; finis++; }
static void s_reset(void *st) { last_reset = st; resets++; }
static int s_rate(const void *st) { return ((const soft_state *)st)->rate; }
static int s_ch(const void *st) { return ((const soft_state *)st)->ch; }
static int s_decode(void *st, size_t *used, int *samples, int16_t *out, size_t out_size, const void *in, size_t in_size) {
    const soft_state *s = st; assert(s->size && s->work0 == s->work8);
    *used = in_size; *samples = 960; for (size_t i = 0; i < 960u * (size_t)s->ch && (i + 1) * 2 <= out_size; i++) out[i] = 1000; return 0;
}
// The multi-stream software decoder stand-in: rate and channels where the single-stream one has them; its frames hold 2000
static int ms_finis, ms_resets, ms_streams, ms_stereo; static const uint8_t *ms_mapping;
static size_t m_wsize(int rate, int ch, int streams, int stereo) { (void)rate; (void)ch; return 0x100 * (size_t)(streams + stereo); }
static int m_init(void *st, int rate, int ch, int streams, int stereo, const uint8_t *mapping, void *buf, size_t size) { ms_streams = streams; ms_stereo = stereo; ms_mapping = mapping; return s_init(st, rate, ch, buf, size); }
static void m_fini(void *st) { (void)st; ms_finis++; }
static void m_reset(void *st) { (void)st; ms_resets++; }
static int m_total(const void *st) { (void)st; return ms_streams; }
static int m_stereo(const void *st) { (void)st; return ms_stereo; }
static uint8_t ms_last;   // the first byte after the packet's header
static int m_decode(void *st, size_t *used, int *samples, int16_t *out, size_t out_size, const void *in, size_t in_size) {
    int ch = ((soft_state *)st)->ch; assert(out_size >= 2880u * 2 * (size_t)ch); ms_last = ((const uint8_t *)in)[8];
    *used = in_size; *samples = 960; for (int i = 0; i < 960 * ch; i++) out[i] = 2000; return 0;
}
static void *soft_vtbl[4], *soft_ms_vtbl[4];   // the software classes' vtable symbols; an object's vtable pointer is the symbol + 0x10
void *guest_sym(const char *name) {
    static const struct { const char *n; void *f; } t[] = {
        {OPUS_VTBL, soft_vtbl}, {OPUS_MS_VTBL, soft_ms_vtbl},
        {"_ZN2nn5codec28GetOpusDecoderWorkBufferSizeEii", s_wsize},
        {"_ZN2nn5codec21InitializeOpusDecoderEPNS0_15OpusDecoderTypeEiiPvm", s_init},
        {"_ZN2nn5codec19FinalizeOpusDecoderEPNS0_15OpusDecoderTypeE", s_fini},
        {"_ZN2nn5codec16ResetOpusDecoderEPNS0_15OpusDecoderTypeE", s_reset},
        {"_ZN2nn5codec24GetOpusDecoderSampleRateEPKNS0_15OpusDecoderTypeE", s_rate},
        {"_ZN2nn5codec26GetOpusDecoderChannelCountEPKNS0_15OpusDecoderTypeE", s_ch},
        {"_ZN2nn5codec21DecodeOpusInterleavedEPNS0_15OpusDecoderTypeEPmPiPsmPKvm", s_decode},
        {"_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSizeEiiii", m_wsize},
        {"_ZN2nn5codec32InitializeOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeEiiiiPKhPvm", m_init},
        {"_ZN2nn5codec30FinalizeOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeE", m_fini},
        {"_ZN2nn5codec27ResetOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeE", m_reset},
        {"_ZN2nn5codec35GetOpusMultiStreamDecoderSampleRateEPKNS0_26OpusMultiStreamDecoderTypeE", s_rate},
        {"_ZN2nn5codec37GetOpusMultiStreamDecoderChannelCountEPKNS0_26OpusMultiStreamDecoderTypeE", s_ch},
        {"_ZN2nn5codec41GetOpusMultiStreamDecoderTotalStreamCountEPKNS0_26OpusMultiStreamDecoderTypeE", m_total},
        {"_ZN2nn5codec42GetOpusMultiStreamDecoderStereoStreamCountEPKNS0_26OpusMultiStreamDecoderTypeE", m_stereo},
        {"_ZN2nn5codec32DecodeOpusMultiStreamInterleavedEPNS0_26OpusMultiStreamDecoderTypeEPmPiPsmPKvm", m_decode},
    };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, name)) return t[i].f;
    return NULL;
}

int main(void) {
    // The older interface (Ocarina of Time imports only it): Reset and Finalize reach the software state
    static uint8_t game_dec[0x40], work[0x200];
    size_t ws = h_codec_HwOpusWorkSize(48000, 2, 0);
    CHECK(ws == 0x200, "work buffer size from the software decoder");
    CHECK(h_codec_HwOpusInit(game_dec, 48000, 2, work, ws, 0) == 0, "older interface: initialize");
    void *state = objmap_get(game_dec);
    CHECK(state && ((soft_state *)state)->work0 == work, "older interface: the software state holds the game's work buffer");
    h_codec_HwOpusReset(game_dec);
    CHECK(resets == 1 && last_reset == state, "older interface: Reset resets the software decoder's state (not its work buffer)");
    uint8_t probe[0x200]; memset(probe, 0x5a, sizeof probe);
    CHECK(!memcmp(work, probe, sizeof work), "older interface: Reset leaves the game's work buffer (libopus state) alone");
    CHECK(((soft_state *)state)->size == ws && h_codec_HwOpusRate(game_dec) == 48000 && h_codec_HwOpusCh(game_dec) == 2, "older interface: the state survives Reset");
    int16_t pcm[960 * 2]; size_t used = 0; int samples = 0; uint8_t pkt[16] = {0};
    CHECK(h_codec_HwOpusDecode(game_dec, &used, &samples, pcm, sizeof pcm, pkt, sizeof pkt) == 0 && samples == 960 && pcm[0] == 1000, "older interface: decodes after Reset");
    h_codec_HwOpusFini(game_dec);
    CHECK(finis == 1 && last_fini == state && !objmap_get(game_dec), "older interface: Finalize finalizes the software state and forgets it");

    // SDK 21's manager interface
    static uint8_t gm[0x18], gd[0x30], ev[0x40]; uint8_t mbuf[0x1000];
    CHECK(h_codec_HwOpusMgrInit(gm, ev, 48000, 2, 20000000, 2, 4, mbuf, sizeof mbuf) == 0, "manager: initialize");
    CHECK(h_codec_HwOpusMgrDecInit(gd, 48000, 2, 20000000, gm) == 0, "manager: decoder");
    CHECK(h_codec_HwOpusRate(gd) == 48000 && h_codec_HwOpusCh(gd) == 2, "manager: its decoder's rate and channels");
    CHECK(h_codec_HwOpusFrame(gd) == 20000000 && h_codec_HwOpusMgrOf(gd) == gm, "manager: its decoder's frame time and manager");
    CHECK(h_codec_HwOpusMgrFits(gm, 48000, 2, 20000000) && h_codec_HwOpusMgrFits(gm, 48000, 1, 20000000) && !h_codec_HwOpusMgrFits(gm, 48000, 3, 20000000), "manager: a decoder no larger than its own fits");
    CHECK(!objmap_get(gd), "manager: its decoder is not in objmap (the older interface's map)");
    uint8_t mp[8 + 16] = {0}; size_t c = 0;
    CHECK(h_codec_HwOpusEnqueue(gd, &c, mp, sizeof mp) == 0 && c == sizeof mp, "manager: enqueue");
    CHECK(h_codec_HwOpusWaiting(gd) == 1 && h_codec_HwOpusMgrFreeIo(gm) == 3, "manager: one waiting, one I/O buffer used");
    CHECK(h_codec_HwOpusMgrUsingIo(gm) == 1 && h_codec_HwOpusMgrTotalIo(gm) == 4, "manager: one of four I/O buffers in use");
    CHECK(h_codec_HwOpusMgrUsingDec(gm) == 1 && h_codec_HwOpusMgrFreeDec(gm) == 1 && h_codec_HwOpusMgrTotalDec(gm) == 2, "manager: one of two decoders in use");
    CHECK(h_codec_HwOpusExecute(gm) == 0 && signals == 1 && h_codec_HwOpusCompleted(gd) == 1, "manager: execute decodes and signals");
    samples = 0;
    CHECK(h_codec_HwOpusDequeue(gd, &samples, pcm, sizeof pcm) == 0 && samples == 960 && pcm[0] == 1000, "manager: dequeue");
    CHECK(h_codec_HwOpusMgrFreeIo(gm) == 4, "manager: the I/O buffer is back");
    CHECK(h_codec_HwOpusMgrUsingIo(gm) == 0, "manager: no I/O buffer in use");
    int r0 = resets;
    CHECK(!h_codec_HwOpusEnqueue(gd, &c, mp, sizeof mp), "manager: enqueue before event replacement");
    binding_id++;   // a different event now occupies the original storage
    CHECK(!h_codec_HwOpusExecute(gm) && signals == 1, "a delayed completion cannot signal the replacement");
    CHECK(!h_codec_HwOpusDequeue(gd, &samples, pcm, sizeof pcm) && samples == 960, "the completed packet remains available");
    CHECK(h_codec_HwOpusEnqueue(gd, &c, mp, sizeof mp) == 0, "manager: enqueue again");
    h_codec_HwOpusReset(gd);
    CHECK(resets == r0 + 1 && h_codec_HwOpusWaiting(gd) == 0 && h_codec_HwOpusMgrFreeIo(gm) == 4, "manager: Reset drops its requests");
    int f0 = finis;
    h_codec_HwOpusFini(gd);
    CHECK(finis == f0 + 1 && !opus_mdec_find(gd, 0), "manager: Finalize finalizes its decoder and forgets it");
    CHECK(h_codec_HwOpusMgrUsingDec(gm) == 0 && h_codec_HwOpusMgrFreeDec(gm) == 2, "manager: the decoder is free again");
    h_codec_HwOpusMgrFini(gm);

    // The same manager for multi-stream decoders (5.1 music: four streams, two of them stereo)
    static uint8_t mm[0x18], md[0x30]; static const uint8_t map[6] = {0, 4, 1, 2, 3, 5}; static int16_t pcm6[2880 * 6]; int s0 = signals;
    CHECK(h_codec_HwOpusMsMgrWorkSize(48000, 6, 4, 2, 20000000, 1, 2) > 0, "multi-stream manager: work buffer size");
    CHECK(h_codec_HwOpusMsMgrInit(mm, ev, 48000, 6, 4, 2, 20000000, 1, 2, mbuf, sizeof mbuf) == 0, "multi-stream manager: initialize");
    CHECK(h_codec_HwOpusMsMgrFits(mm, 48000, 6, 4, 2, 20000000) && !h_codec_HwOpusMsMgrFits(mm, 48000, 8, 5, 3, 20000000), "multi-stream manager: a decoder no larger than its own fits");
    CHECK(h_codec_HwOpusMsMgrDecInit(md, 48000, 6, 4, 2, map, 20000000, mm) == 0 && ms_mapping == map, "multi-stream manager: decoder");
    CHECK(h_codec_HwOpusMsRate(md) == 48000 && h_codec_HwOpusMsCh(md) == 6 && h_codec_HwOpusMsTotal(md) == 4 && h_codec_HwOpusMsStereo(md) == 2, "multi-stream manager: its decoder's parameters");
    CHECK(h_codec_HwOpusMsFrame(md) == 20000000 && h_codec_HwOpusMsMgrOf(md) == mm, "multi-stream manager: its decoder's frame time and manager");
    CHECK(h_codec_HwOpusMsMgrTotalDec(mm) == 1 && h_codec_HwOpusMsMgrUsingDec(mm) == 1 && h_codec_HwOpusMsMgrFreeDec(mm) == 0, "multi-stream manager: its only decoder in use");
    static uint8_t big[0x2000]; big[8] = 77;   // four streams' bytes pass one stream's limit
    CHECK(h_codec_HwOpusMsEnqueue(md, &c, big, sizeof big) == 0 && c == sizeof big && h_codec_HwOpusMsWaiting(md) == 1, "multi-stream manager: enqueue");
    CHECK(h_codec_HwOpusMsMgrTotalIo(mm) == 2 && h_codec_HwOpusMsMgrUsingIo(mm) == 1 && h_codec_HwOpusMsMgrFreeIo(mm) == 1, "multi-stream manager: one of two I/O buffers in use");
    CHECK(h_codec_HwOpusMsExecute(mm) == 0 && signals == s0 + 1 && ms_last == 77 && h_codec_HwOpusMsExecuting(md) == 0 && h_codec_HwOpusMsCompleted(md) == 1, "multi-stream manager: execute decodes and signals");
    samples = 0;
    CHECK(h_codec_HwOpusMsDequeue(md, &samples, pcm6, sizeof pcm6) == 0 && samples == 960 && pcm6[960 * 6 - 1] == 2000 && !pcm6[960 * 6], "multi-stream manager: dequeue a frame of six channels");
    h_codec_HwOpusMsReset(md); h_codec_HwOpusMsFini(md);
    CHECK(ms_resets == 1 && ms_finis == 1 && h_codec_HwOpusMsMgrFreeDec(mm) == 1, "multi-stream manager: reset and finalize reach its decoder");
    h_codec_HwOpusMsMgrFini(mm); CHECK(!*(void **)mm, "multi-stream manager: finalize");

    // A decoder the software class built in the game's object (Just Dance 2022: HardwareOpusDecoder::Initialize, then DecodeOpusInterleavedWithHardware(this + 0x08)): the
    // vtable pointer, then the software OpusDecoderType the class initialized, and nothing in objmap
    static struct { void *vptr; uint8_t dec[0x28]; } cls; static uint8_t cls_work[0x200];
    cls.vptr = (uint8_t *)soft_vtbl + 0x10;
    s_init(cls.dec, 48000, 2, cls_work, sizeof cls_work);
    samples = 0;
    CHECK(h_codec_HwOpusDecode(cls.dec, &used, &samples, pcm, sizeof pcm, pkt, sizeof pkt) == 0 && samples == 960 && pcm[0] == 1000 && !objmap_get(cls.dec),
          "class-built decoder: decoded in place, nothing added to objmap");
    CHECK(h_codec_HwOpusRate(cls.dec) == 48000 && h_codec_HwOpusCh(cls.dec) == 2, "class-built decoder: rate and channels read from the game's object");
    h_codec_HwOpusReset(cls.dec);
    CHECK(last_reset == cls.dec, "class-built decoder: reset in place");
    f0 = finis;
    h_codec_HwOpusFini(cls.dec);
    CHECK(finis == f0 + 1 && last_fini == cls.dec, "class-built decoder: finalized in place (the game's object, not freed)");
    // Not a decoder of the class asked for: the other class's vtable, an unreadable word before the object, a null or low address
    cls.vptr = (uint8_t *)soft_ms_vtbl + 0x10;
    CHECK(!opus_class_member(cls.dec, OPUS_VTBL) && opus_class_member(cls.dec, OPUS_MS_VTBL), "the vtable pointer decides the class");
    size_t ps = (size_t)sysconf(_SC_PAGESIZE);
    uint8_t *pages = mmap(NULL, 2 * ps, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    assert(pages != MAP_FAILED && !mprotect(pages, ps, PROT_NONE));
    CHECK(!opus_class_member(pages + ps, OPUS_VTBL), "an object at the start of a mapping is checked without a fault");
    munmap(pages, 2 * ps);
    CHECK(!opus_class_member(NULL, OPUS_VTBL) && !opus_class_member((const void *)0x100, OPUS_VTBL), "null and low addresses are not decoders");

    // Calls out of order: each ended the game before. Unknown objects answer as ones that hold nothing; a second Initialize without a Finalize replaces the first
    static uint8_t um[0x18], ud[0x30], u2[0x30]; samples = 5; c = 5;
    CHECK(h_codec_HwOpusMgrFreeIo(um) == 0 && h_codec_HwOpusMgrTotalDec(um) == 0 && h_codec_HwOpusExecute(um) == 0, "a manager never made: no buffers, nothing to decode");
    CHECK(h_codec_HwOpusMgrDecInit(ud, 48000, 2, 20000000, um) != 0, "a manager never made: a decoder on it fails");
    CHECK(h_codec_HwOpusEnqueue(ud, &c, mp, sizeof mp) != 0 && !c && h_codec_HwOpusDequeue(ud, &samples, pcm, sizeof pcm) != 0 && !samples && !h_codec_HwOpusWaiting(ud) && !h_codec_HwOpusFrame(ud),
          "a decoder never made: enqueue and dequeue fail, nothing waits");
    r0 = resets; h_codec_HwOpusReset(u2); h_codec_HwOpusFini(u2); h_codec_HwOpusMsReset(u2);
    CHECK(resets == r0 && !h_codec_HwOpusRate(u2) && !h_codec_HwOpusMsCh(u2) && h_codec_HwOpusMsDecode(u2, &c, &samples, pcm, sizeof pcm, pkt, sizeof pkt) != 0, "the older interface: the same");
    CHECK(!h_codec_HwOpusMgrInit(um, ev, 48000, 2, 20000000, 2, 4, mbuf, sizeof mbuf) && !h_codec_HwOpusMgrDecInit(ud, 48000, 2, 20000000, um) && !h_codec_HwOpusEnqueue(ud, &c, mp, sizeof mp), "a decoder with a packet waiting");
    CHECK(!h_codec_HwOpusMgrDecInit(ud, 48000, 1, 20000000, um) && h_codec_HwOpusMgrUsingDec(um) == 1 && h_codec_HwOpusMgrFreeIo(um) == 4 && h_codec_HwOpusCh(ud) == 1, "initialized again: one decoder, the new one, and its buffer back");
    h_codec_HwOpusFini(ud); h_codec_HwOpusMgrFini(um);

    CHECK(atomic_load(&g_op_live) == 0, "the live decoder count of the log lines returns to 0 after both interfaces finalized");
    CHECK(atomic_load(&g_op_peak) <= 32767 && atomic_load(&g_op_fail) == 0, "the window figures hold no failure and no peak past 16 bits");
    printf("opus_hw: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
