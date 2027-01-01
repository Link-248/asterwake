// Exercise the legacy client wire format through the same HIPC entry points as a game.
#include "guest/hle.h"
#include <assert.h>
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, name, ...) static ret name(__VA_ARGS__)
#undef HLE_FORCE_BIG
#define HLE_FORCE_BIG HLE_FORCE
void dm_host_helper_qos(plat_qos_t q) { (void)q; }
#include "guest/handle_table.h"
#include "services/hle_sf.c"
#include "media/hle_audren.c"
#include "media/hle_audren_svc.c"
#include "guest/hle_svc.c"

static int sdk, event_ends, events_full;
static _Atomic int outputs, closed, signals;
static int16_t heard[2*FRAME*2];
static const void *output;
static void *audio;
void audren_pull(void *out, int16_t *dst, size_t bytes);
__thread _Atomic int dm_host_work;
static uint8_t original_param[32] = {0x55}; // shorter than the CPU/manual SDK's parameter
static int client_calls, client_with_event;
static size_t client_size(const uint8_t *p) { assert(p == original_param); client_calls++; return 4096; }
static Result client_open(void **h, const uint8_t *p, void *w, size_t sz) {
    assert(!client_with_event && p == original_param && sz == 4096); client_calls++; return RES_OK;
}
static Result client_open_ev(void **h, void *ev, const uint8_t *p, void *w, size_t sz) {
    assert(client_with_event && !ev && p == original_param && sz == 4096); client_calls++; return RES_OK;
}
static void client_close(void *o, void *s) { client_calls++; }
void *guest_sym(const char *name) {
    if (sdk && strstr(name, sdk == 1 ? "AudioRenderSystem29Execute" : "AudioRendererImpl29Execute")) return &sdk;
    if (strstr(name, "GetAudioRendererWorkBufferSize")) return client_size;
    if (strstr(name, "17OpenAudioRenderer")) {
        if (strstr(name, "SystemEvent")) { assert(client_with_event); return client_open_ev; }
        assert(!client_with_event); return client_open;
    }
    if (strstr(name, "18CloseAudioRenderer")) return client_close;
    return NULL;
}
void *objmap_get(const void *key) { assert(key == output); return audio; }
void objmap_put(const void *key, void *value) { assert(!output); output = key; audio = value; atomic_fetch_add(&outputs, 1); }
void *objmap_del(const void *key) { assert(key == output); output = NULL; atomic_fetch_add(&closed, 1); return audio; }
int dm_sdk_ounce(void) { return 0; }
int dm_guest_suspended(void) { return 1; }   // keep the silent sink idle: the test drives pull
void hle_signal_system_event(void *ev) { abort(); }
void *dm_bigstack_caller(void *ra) { return ra; }
static module_t regions[8];
module_t *g_mod = regions;
int g_nmod;
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++)
        if (memory_contains((uintptr_t)regions[i].base, regions[i].size, (uintptr_t)p, 1)) return &regions[i];
    return NULL;
}
static void register_buffer(void *p, size_t n, int writable) {
    assert(g_nmod < sizeof regions / sizeof *regions);
    regions[g_nmod++] = (module_t){.base=p, .size=n, .data_off=writable ? 0 : n, .loaded=1};
}
__thread dm_guest_local_memory dm_guest_local;
struct dm_flags g_flag;
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) {}
void hlecount_svc(int num) {}
void dm_backtrace(uint64_t fp) { abort(); }
uint64_t guest_ticks(void) { abort(); }
uint64_t guest_ns(void) { abort(); }
void guest_clock_read_wait(void) { abort(); }
uint64_t dm_entropy64(void) { abort(); }
int thr_limit_used(void) { abort(); }
void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t stack) { abort(); }
void dm_guest_thread_join(void *thread) { abort(); }
static int g_mode_t = 1, ad_signals; static void *ad_signaled;
int dm_opmode(void) { return g_mode_t; }
int hle_signal_bound_system_event(void *ev) { ad_signals++; ad_signaled = ev; return 1; }
static uint64_t ad_binding;
static void *ad_bound;
void hle_bind_system_event(void *ev, int autoclear) { (void)autoclear; ad_bound = ev; ad_binding++; }
uint64_t hle_system_event_binding(void *ev) { return ev == ad_bound ? ad_binding : 0; }
int hle_signal_system_event_binding(uint64_t id) { return id && id == ad_binding && hle_signal_bound_system_event(ad_bound); }
uint64_t g_t0_ns;
uint32_t hle_new_event(uint32_t *write_end) {
    if (!write_end) { event_ends++; return 43; }
    event_ends += 2;
    *write_end = 41;
    return 40;
}
uint32_t hle_dup_readable_handle(uint32_t h) { assert(h == 40); event_ends++; return 42; }
uint32_t hle_try_new_event(uint32_t *write_end) { return events_full ? 0 : hle_new_event(write_end); }
uint32_t hle_try_dup_readable_handle(uint32_t h) { return events_full ? 0 : hle_dup_readable_handle(h); }
int svc_thread(int num, uint64_t *regs) {
    if (num == 0x16) { assert(regs[0] >= 40 && regs[0] <= 43 && event_ends > 0); event_ends--; }
    else {
        assert(num == 0x11 && regs[0] == 41);
        if (atomic_load(&signals) == 1) audren_pull((void *)output, heard, sizeof heard);
        atomic_fetch_add(&signals, 1);
    }
    return 1;
}
static void *forbidden_prepare;
void dm_guest_write_prepare(void *addr, size_t n) { assert(addr != forbidden_prepare); }
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec*1000000000ull + t.tv_nsec; }

static uint32_t msg[128], work_handle;
static void lend_work(uint64_t size) {
    static _Alignas(4096) uint8_t work[4 << 20];
    assert(!g_nmap && size <= sizeof work);
    g_heap = work; g_heap_cur = sizeof work;
    uint64_t args[4] = {0, (uintptr_t)work, size, 0};
    assert(!create_transfer(args));
    work_handle = (uint32_t)args[1];
}
static void close_work(void) {
    dm_transfer_memory *t = dm_handle_take(work_handle, DM_TRANSFER_MEMORY);
    assert(t);
    dm_object_release(t);
}
static void put_alias(uint32_t *p, aud_buffer b) {
    p[0] = (uint32_t)b.size; p[1] = (uint32_t)b.addr;
    p[2] = (uint32_t)(b.addr >> 32 & 15) << 28 | (uint32_t)(b.addr >> 36) << 2 | (uint32_t)(b.size >> 32) << 24;
}
static Result call(uint32_t h, unsigned obj, unsigned cmd, const void *raw, size_t n, unsigned copies, aud_buffer in, aud_buffer out) {
    memset(msg, 0, sizeof msg);
    msg[0] = 4 | (!!in.addr << 20) | (!!out.addr << 24);
    size_t pos = 2;
    if (copies) {
        msg[1] = 1u << 31;
        msg[pos++] = 1 | copies << 1;
        pos += 2; // PID
        assert(copies == 2);
        msg[pos++] = obj ? 0xffff8001u : work_handle;
        msg[pos++] = obj ? work_handle : 0xffff8001u;
    }
    if (in.addr) { put_alias(msg + pos, in); pos += 3; }
    if (out.addr) { put_alias(msg + pos, out); pos += 3; }
    size_t data = pos;
    pos = (pos + 3) & ~(size_t)3;
    if (obj) { msg[pos] = 1 | (16 + (unsigned)n) << 16; msg[pos+1] = obj; pos += 4; }
    msg[pos] = 0x49434653; msg[pos+2] = cmd; pos += 4;
    if (n) memcpy(msg + pos, raw, n);
    msg[1] |= pos + (n+3)/4 - data;
    Result rc = h_sf_Send(h, msg, sizeof msg);
    if (rc) { assert(msg[pos-4] == 0x49434653); return rc; }
    pos = obj ? 8 : 4;
    assert(msg[pos] == 0x4f434653);
    return msg[pos+2];
}
static Result simple(uint32_t h, unsigned obj, unsigned cmd) {
    return call(h, obj, cmd, NULL, 0, 0, (aud_buffer){0}, (aud_buffer){0});
}
static uint64_t value(unsigned obj) { uint64_t n; memcpy(&n, msg + (obj ? 12 : 8), 8); return n; }
static void u32(void *dst, unsigned v) { memcpy(dst, &v, 4); }
static void f32(void *dst, float v) { memcpy(dst, &v, 4); }
static void u64(void *dst, uint64_t v) { memcpy(dst, &v, 8); }
static uint32_t get32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t get64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static void guest_ranges(void) {
    enum { PAGE = 4096 };
    static uint8_t pages[3*PAGE], copy[sizeof pages];
    uintptr_t addr = (uintptr_t)pages;
    _Atomic uint64_t mapped = 5;   // an inaccessible middle page between two readable pages
    g_alias = pages; g_alias_cap = sizeof pages; g_alias_bits = &mapped;
    forbidden_prepare = pages;
    assert(dm_guest_read_checked(addr, copy, sizeof copy));
    assert(dm_guest_write_checked(addr, copy, sizeof copy));
    forbidden_prepare = NULL;
    mapped = 7;
    assert(!dm_guest_write_checked(addr, copy, sizeof copy));
    g_alias = NULL; g_alias_bits = NULL; g_alias_cap = 0;

    g_heap = pages; g_heap_cur = PAGE;
    map_add(addr + PAGE, PAGE, addr, 0x0b);
    assert(dm_guest_read_checked(addr, copy, 1)); // borrowed source is inaccessible
    assert(!dm_guest_write_checked(addr + PAGE, copy, PAGE));
    assert(dm_guest_write_checked(addr + PAGE, copy, PAGE + 1));
    map_del(0); g_heap = NULL; g_heap_cur = 0;

    dm_guest_local.main_stack = (dm_guest_span){addr, sizeof pages};
    dm_guest_local.caller_sp = addr + PAGE;
    assert(!dm_guest_read_checked(addr + PAGE, copy, PAGE));
    assert(dm_guest_read_checked(addr + PAGE - 1, copy, 2));
    assert(dm_guest_read_checked(addr + sizeof pages - 1, copy, 2));
    dm_guest_local.main_stack = (dm_guest_span){0}; dm_guest_local.caller_sp = 0;
}

enum { POOLS = 9, RESOURCE = 0x50 + 0x20*POOLS, VOICE = RESOURCE + 2*0x70, EFFECT = VOICE + 2*0x170,
       MIX = EFFECT + 0xc0, SINK = MIX + 3*0x930, IN_SIZE = SINK+0x140+0x10,
       VOICE_STATUS = 0x40 + POOLS*0x10, OUT_SIZE = VOICE_STATUS + 2*0x10 + 0x10 + 0x20 + 0x10 + 0xb0 };
static uint8_t input[IN_SIZE], status[OUT_SIZE];
static int16_t pcm[240];
static uint8_t adpcm[8] = {0x12, 0x1f, 0x27, 0xe8, 0, 0, 0, 0};
static int16_t coef[16];
static aud_buffer ib, ob;
static uint32_t renderer, object;
static Result update(void) { return call(renderer, object, 4, NULL, 0, 0, ib, ob); }
// What the pitch filter makes of `x` at unchanged speed, the voice's first sample being x[0]
static float pitched(const int16_t *x, int n, int j) {
    float y = 0;
    for (int k = 0; k < 4; k++) if (j - 4 + k >= 0 && j - 4 + k < n) y += (float)x[j - 4 + k] * pitch_slow[0][k];
    return y / 32768;
}
static int near(float want, int got) { return fabsf(want - got) <= 1.01f; }
// A 32-bit client sends offsets from the base of its window, including inside the update.
static uintptr_t client_addr(const void *p) {
    if (!g_is_arm32) return (uintptr_t)p;
    assert(arm32_ptr(arm32_addr(p)) == p);
    return arm32_addr(p);
}
static void fixture(int format) {
    memset(input, 0, sizeof input);
    uint32_t header[16] = {0x32564552, 16, POOLS*0x20, 2*0x170, 2*0x70, 0xc0, 3*0x930, 0x140, 16};
    header[15] = IN_SIZE;
    memcpy(input, header, 64); u32(input+0x40, header[0]);
    uint8_t *res = input+RESOURCE, *v = input+VOICE, *w = v+0x60, *s = input+SINK;
    res[0x64] = 1; f32(res+4, 0.5f);
    v[8] = v[9] = 1; v[11] = format; u32(v+12, 48000); u32(v+0x18, 1);
    f32(v+0x1c, 1); f32(v+0x20, 0.5f); u32(v+0x3c, 1); u32(v+0x58, 2);
    void *samples = format == 2 ? (void *)pcm : adpcm;
    size_t bytes = format == 2 ? sizeof pcm : sizeof adpcm;
    u64(input+0x50, client_addr(samples)); u64(input+0x58, bytes); u32(input+0x60, 4);
    u64(w, client_addr(samples)); u64(w+8, bytes); u32(w+0x14, format == 2 ? FRAME : 14);
    if (format == 6) {
        u64(v+0x48, client_addr(coef)); u64(v+0x50, sizeof coef);
        u64(input+0x70, client_addr(coef)); u64(input+0x78, sizeof coef); u32(input+0x80, 4);
    }
    for (int i = 0; i < 3; i++) {
        uint8_t *m = input+MIX+i*0x930;
        f32(m, 1); u32(m+4, 48000); u32(m+8, i ? 1 : 2); m[12] = 1; u32(m+16, i);
        u32(m+0x924, i ? i-1 : 0x7fffffff); f32(m+0x24, 1);
        if (i == 1) f32(m+0x28, -0.5f);
    }
    s[0] = s[1] = 1; u32(s+0x120, 2); s[0x125] = 1;
}
static void malformed(void) {
    uint8_t *v = input+VOICE, *w = v+0x60;
    memset(status, 0xa7, sizeof status);
    const unsigned sections[] = {1,2,3,4,5,6,7,8,9,15};
    for (size_t k = 0; k < sizeof sections / sizeof *sections; k++) {
        uint8_t *p = input + 4*sections[k]; unsigned good = get32(p);
        u32(p, UINT32_MAX); assert(update() == AUD_BAD_UPDATE); u32(p, good);
    }
    u32(v+0x18, 0x80000000); assert(update() == AUD_BAD_UPDATE); u32(v+0x18, 1);
    f32(v+0x1c, NAN); assert(update() == AUD_BAD_UPDATE); f32(v+0x1c, 1);
    u32(w+0x14, 241); assert(update() == AUD_BAD_ADDRESS); u32(w+0x14, FRAME);
    if (g_is_arm32) {
        input[0x48] = 1;  // no pool check, but the entire range still has to fit in the window
        u64(w, client_addr(pcm) + (1ull << 32)); assert(update() == AUD_BAD_ADDRESS);
        u64(w, client_addr(pcm)); u64(w+8, 1ull << 32); assert(update() == AUD_BAD_ADDRESS);
        u64(w+8, sizeof pcm); input[0x48] = 0;
    }
    u64(w, 1); assert(update() == AUD_BAD_ADDRESS); u64(w, client_addr(pcm));
    input[EFFECT] = input[EFFECT+2] = 1; u32(input+EFFECT+0xb0, 25);
    assert(update() == AUD_BAD_UPDATE); input[EFFECT] = 0;
    u32(input+MIX+0x930+0x924, 2); assert(update() == AUD_BAD_GRAPH); u32(input+MIX+0x930+0x924, 0);
    input[SINK+0x124] = 2; assert(update() == AUD_BAD_UPDATE); input[SINK+0x124] = 0;
    ib.size--; assert(update() == AUD_BAD_UPDATE); ib.size++;
    ob.size--; assert(update() == AUD_BAD_UPDATE); ob.size++;
    ob.addr = 1; assert(update() == AUD_BAD_ADDRESS); ob.addr = client_addr(status);
    module_t *out = module_of(status), *in = module_of(input), *samples = module_of(pcm);
    forbidden_prepare = status;
    out->size--; assert(update() == AUD_BAD_ADDRESS); out->size++;
    out->data_off = out->size; assert(update() == AUD_BAD_ADDRESS); out->data_off = 0;
    out->loaded = 0; assert(update() == AUD_BAD_ADDRESS); out->loaded = 1;
    forbidden_prepare = NULL;
    in->loaded = 0; assert(update() == AUD_BAD_ADDRESS); in->loaded = 1;
    samples->loaded = 0; assert(update() == AUD_BAD_ADDRESS);
    input[0x48] = 1; assert(update() == AUD_BAD_ADDRESS); input[0x48] = 0;
    samples->loaded = 1;
    for (size_t j = 0; j < sizeof status; j++) assert(status[j] == 0xa7);
}
// A click of 16000 in the voice, one effect on its mix. The numbers are those of an SDK's own effect code, run in an emulator (its rounding aside).
static void click(aud_renderer *r, int type, const void *p, size_t n, float *heard, int frames) {
    int16_t out[2*FRAME], keep[FRAME];
    memcpy(keep, pcm, sizeof keep);
    memset(pcm, 0, sizeof pcm); pcm[0] = 16000;
    fixture(2);
    f32(input+VOICE+0x20, 1); f32(input+RESOURCE+4, 1);
    input[EFFECT] = type; input[EFFECT+1] = input[EFFECT+2] = 1;
    memcpy(input+EFFECT+0x20, p, n);
    assert(!update() && status[VOICE_STATUS+32] == 3 && !get32(status+OUT_SIZE-0x10));
    input[VOICE+8] = input[EFFECT+1] = 0; u32(input+VOICE+0x3c, 0);
    if (type != FX_AUX) input[EFFECT+0x20+n-1] = FX_KEEP;     // the status byte ends the others; the game moves it on after an update
    for (int f = 0; f < frames; f++) {
        render_frame(r, out);
        for (int j = 0; j < FRAME; j++) heard[f*FRAME+j] = out[2*j];
        assert(!update());
    }
    memcpy(pcm, keep, sizeof keep);
}
static void effects(aud_renderer *r) {
    static float y[20*FRAME];
    enum { AT = 3, ONE = 16384 };      // the click leaves the pitch filter three samples late
    fx_delay_in d = {.io = {.max_channels = 1, .channels = 1}, .max_ms = 20, .ms = 10, .rate = 48000*ONE, .in = ONE, .feedback = ONE/2, .wet = ONE/2, .dry = ONE};
    click(r, FX_DELAY, &d, sizeof d, y, 10);
    assert(near(15937, (int)y[AT]) && near(7968, (int)y[AT+480]) && near(3984, (int)y[AT+960]) && !y[AT+700]);
    // Even a zero maximum needs the delay line for the minimum one-sample tap.
    d.max_ms = d.ms = 0; d.dry = d.feedback = 0; d.wet = ONE;
    click(r, FX_DELAY, &d, sizeof d, y, 1);
    assert(near(15937, (int)y[AT+1]));
    // A click of 20000 through an SDK's own reverb gave these; the pitch filter leaves 15937 of our 16000
    static const int echo[][2] = {{0, 8000}, {481, 2799}, {649, 2719}, {860, 2799}, {1080, 6719}, {1416, 3294}, {1704, 3294}, {1752, -1384}};
    fx_reverb_in v = {.io = {.max_channels = 6, .channels = 1}, .rate = 48*ONE, .early_gain = ONE/2, .pre_ms = 10*ONE, .late_gain = ONE/2, .decay = 2*ONE,
        .hf_ratio = 9830, .color = 4915, .reverb_gain = ONE/2, .wet = 13107, .dry = 6553};
    click(r, FX_REVERB, &v, sizeof v, y, 10);
    for (int k = 0; k < 8; k++) assert(fabsf(y[AT+echo[k][0]] - echo[k][1] * 15937 / 20000.0f) < 20);
    static const int hall[][2] = {{0, 10000}, {865, -4151}, {866, -799}};
    fx_i3dl2_in w = {.io = {.max_channels = 6, .channels = 1}, .rate = 48000, .room_hf = -100, .hf_reference = 5000, .decay = 1.49f, .hf_ratio = 0.83f, .room = -1000,
        .reflections = -2602, .reverb = 200, .diffusion = 100, .reflection_delay = 0.007f, .reverb_delay = 0.011f, .density = 100, .dry = 0.5f};
    click(r, FX_I3DL2, &w, sizeof w, y, 10);
    for (int k = 0; k < 3; k++) assert(fabsf(y[AT+hall[k][0]] - hall[k][1] * 15937 / 20000.0f) < 20);
    fx_biquad_in half = {.k = {ONE/2}, .channels = 1};
    click(r, FX_BIQUAD, &half, sizeof half, y, 1);
    assert(near(7968, (int)y[AT]));

    // The game's own effect: what the mix sends lies in its ring, what it returns replaces the mix
    static struct { uint8_t head[0x80]; int32_t pcm[3*FRAME]; } send, back;
    register_buffer(&send, sizeof send, 1); register_buffer(&back, sizeof back, 1);
    for (int j = 0; j < 3*FRAME; j++) back.pcm[j] = 100 + j;
    fx_aux_in a = {.channels = 1, .rate = 48000, .storage = 3*FRAME, .max_channels = 1, .send_info = client_addr(&send), .return_info = client_addr(&back)};
    click(r, FX_AUX, &a, sizeof a, y, 2);
    assert(near(15937, send.pcm[AT]) && get32(send.head+0x44) == 2*FRAME && get32(back.head+0x40) == 2*FRAME);
    assert(y[0] == 100 && y[2*FRAME-1] == 99 + 2*FRAME);
    input[EFFECT+2] = 0; assert(!update());
    int16_t out[2*FRAME]; render_frame(r, out);
    assert(!get32(send.head+0x44) && !get32(back.head+0x40) && !out[0]);
    g_nmod -= 2;
    a.channels = 25; memcpy(input+EFFECT+0x20, &a, sizeof a); input[EFFECT+2] = 1;
    assert(!update() && status[VOICE_STATUS+32] == 4 && get32(status+OUT_SIZE-0xb0) == AUD_BAD_UPDATE);

    // Volumes slide over a frame, and a paused voice fades out instead of stopping dead
    int16_t keep[FRAME]; memcpy(keep, pcm, sizeof keep);
    for (int j = 0; j < FRAME; j++) pcm[j] = 8000;
    fixture(2);
    input[VOICE+0x60+0x18] = 1; f32(input+VOICE+0x20, 1); f32(input+RESOURCE+4, 1);
    assert(!update()); render_frame(r, out); render_frame(r, out);
    float level = out[0];
    assert(level > 7900 && level <= 8000);
    input[VOICE+8] = 0; u32(input+VOICE+0x3c, 0); f32(input+VOICE+0x20, 0.5f);
    assert(!update()); render_frame(r, out);
    assert(near(level, out[0]) && near(level*0.75f, out[FRAME]) && out[2*FRAME-2] < level*0.503f);
    input[VOICE+10] = 2;
    assert(!update()); render_frame(r, out);
    assert(abs(out[0] - (int)(level/2*0.962189f)) < 20);
    assert(out[2] < out[0] && out[40] > 1000 && !out[2*FRAME-2]);
    input[VOICE+10] = 0;
    assert(!update()); render_frame(r, out);
    assert(!out[0] && near(level/4, out[FRAME]));
    memcpy(pcm, keep, sizeof keep);
}
static void play(aud_renderer *r) {
    int16_t out[2*FRAME];
    for (int i = 0; i < FRAME; i++) pcm[i] = (int16_t)(8*i-800);
    fixture(2);
    assert(!update() && get32(status+0x3c) == OUT_SIZE && get32(status+0x40) == 5);
    malformed();  // the previous frame must survive even a failure after a new wave was copied
    render_frame(r, out);
    for (int j = 0; j < FRAME; j++) { assert(near(pitched(pcm, FRAME, j)/4, out[2*j])); assert(near(-pitched(pcm, FRAME, j)/8, out[2*j+1])); }
    input[VOICE+8] = 0; input[VOICE+0x60+0x1a] = 1;
    assert(!update() && get64(status+VOICE_STATUS) == FRAME && get32(status+VOICE_STATUS+8) == 1);

    fixture(2);
    input[EFFECT] = input[EFFECT+2] = 1;
    input[EFFECT+0x38] = 1; f32(input+EFFECT+0x50, 0.75f); u32(input+EFFECT+0xb0, 1);
    assert(!update() && status[VOICE_STATUS + 32] == 3);
    render_frame(r, out);
    assert(near(pitched(pcm, FRAME, 9)/4, out[18]) && near(pitched(pcm, FRAME, 9)/16, out[19]));
    input[EFFECT+2] = 0;
    assert(!update() && status[VOICE_STATUS + 32] == 4);
    input[EFFECT] = 7; input[EFFECT+2] = 1;
    assert(!update() && status[VOICE_STATUS + 32] == 4);
    assert(get32(status+OUT_SIZE-0xb0) == AUD_UNSUPPORTED && get32(status+OUT_SIZE-0x10) == 1);
    fixture(2); assert(!update());
    render_frame(r, out);
    assert(near(pitched(pcm, FRAME, 9)/4, out[18]) && near(-pitched(pcm, FRAME, 9)/8, out[19]));
    effects(r);
    fixture(6);
    // Predictor 1 uses half the previous sample. Nibbles +1,-1,+2,+7,-2,-8 at scale 4.
    coef[2] = 1024;
    f32(input+VOICE+0x20, 1); f32(input+RESOURCE+4, 1);
    module_t *coefficients = module_of(coef);
    coefficients->size--; assert(update() == AUD_BAD_ADDRESS); coefficients->size++;
    static int16_t context[3];
    register_buffer(context, sizeof context - 1, 0);
    u64(input+VOICE+0x60+0x20, client_addr(context));
    u64(input+VOICE+0x60+0x28, 6);
    input[0x48] = 1; // bypassing pool membership still requires readable context bytes
    assert(update() == AUD_BAD_ADDRESS);
    regions[g_nmod-1].size++;
    assert(!update());
    g_nmod--;
    render_frame(r, out);
    int16_t expected[] = {4,-2,7,32,8,-28,-14,-7,-3,-1};
    for (int k = 0; k < 9; k++) assert(near(pitched(expected, 10, k), out[2*k]));
    for (int j = 18; j < FRAME; j++) assert(!out[2*j] && !out[2*j+1]);

    fixture(2);
    uint8_t *v = input+VOICE;
    v[0x24] = 1; int16_t b0 = 8192; memcpy(v+0x26, &b0, 2); // half-gain biquad
    v[0x60+0x18] = 1; f32(v+0x1c, 0.5f);
    assert(!update()); render_frame(r, out);
    // Half speed: every other sample lies on one of the wave's own, the ones between are weighed over four
    assert(!out[0] && near(pcm[10]/4.0f/2, out[2*26]) && near((pcm[10]+pcm[11])/16.0f, out[2*27]));
    v[8] = 0; v[10] = 2; v[0x60+0x1a] = 1;
    assert(!update() && get64(status+VOICE_STATUS) == 120);
    render_frame(r, out);
    assert(!update() && get64(status+VOICE_STATUS) == 120 && !get32(status+VOICE_STATUS+8));
    v[10] = 1;
    assert(!update() && get64(status+VOICE_STATUS) == 0 && get32(status+VOICE_STATUS+8) == 1);
}
static void stereo_ring(aud_renderer *r) {
    fixture(2);
    uint8_t *v = input+VOICE, *a = v+0x60, *b = a+3*0x38;
    uint8_t *res = input+RESOURCE, *other = res+0x70;
    int16_t out[2*FRAME];
    u32(v+0x3c, 0); // a fresh, empty ring still has the previous descriptor's bytes
    assert(!update()); render_frame(r, out);
    for (int i = 0; i < 2*FRAME; i++) assert(!out[i]);
    uint16_t head = 3;
    memcpy(v+0x40, &head, 2); u32(v+0x3c, 2);
    u32(v+0x18, 2); u32(v+0x144, 1); u32(v+0x58, 0); f32(v+0x20, 1);
    f32(res+4, 1); u32(other, 1); other[0x64] = 1; f32(other+8, 1);
    memcpy(b, a, 0x38); u32(b+0x14, 32); u32(a+0x10, 32); u32(a+0x14, 120);
    u32(a + 2*0x38 + 0x14, UINT32_MAX); // stale slot outside the wrapped submission
    assert(!update());
    v[8] = 0; u32(v+0x3c, 0);
    assert(!update()); // leave both queued waves alone, even with unsent descriptors
    render_frame(r, out);
    int16_t side[2][120];
    for (int i = 0; i < 240; i++) side[i & 1][i / 2] = pcm[i];
    for (int i = 0; i < 2*FRAME; i++) assert(near(pitched(side[i & 1], 120, i / 2), out[i]));
    v[8] = 0; a[0x1a] = b[0x1a] = 1;
    assert(!update() && get64(status+VOICE_STATUS) == 120 && get32(status+VOICE_STATUS+8) == 2);
    // The pool remains attached when a client omits a transition in its next update.
    memset(input+0x50, 0, 0x20); memcpy(a+0x38, b, 0x38); a[0x38+0x1a] = 0;
    head = 1; memcpy(v+0x40, &head, 2); u32(v+0x3c, 1);
    assert(!update()); render_frame(r, out);
    for (int i = 0; i < 64; i++) assert(near(pitched(side[i & 1], 32, i / 2), out[i]));
}
static void bad_ipc(uint32_t h) {
    memset(msg, 0, sizeof msg);
    msg[0] = 4 | 15u << 16 | 15u << 20 | 15u << 24; msg[1] = 0x800003ff; msg[2] = 0x1ff;
    assert(h_sf_Send(h, msg, 64) == 0xe401);
    msg[0] = 4; msg[1] = 0;
    assert(h_sf_Send(h, msg, sizeof msg) == 0xe401);
    msg[1] = 8; msg[4] = 0x49434653;
    dm_guest_local.tlr.size--;
    assert(h_sf_Send(h, msg, sizeof msg) == 0xe401 && msg[4] == 0x49434653);
    dm_guest_local.tlr.size = 0;
    register_buffer(msg, sizeof msg, 0);
    forbidden_prepare = msg;
    assert(h_sf_Send(h, msg, sizeof msg) == 0xe401 && msg[4] == 0x49434653);
    forbidden_prepare = NULL;
    g_nmod--; dm_guest_local.tlr.size = sizeof msg;
}
static void session(int domain) {
    int before = atomic_load(&outputs);
    uint32_t manager, root = 0, dup;
    assert(!h_sf_Connect(&manager, "audren:u"));
    bad_ipc(manager);
    if (domain) assert(!h_sf_ToDomain(&root, manager) && root == 1);
    uint32_t raw[18] = {48000,240,4,2,2,1,1};
    raw[12] = 0x32564552;
    assert(!call(manager, root, 1, raw, 0x34, 0, (aud_buffer){0}, (aud_buffer){0}));
    uint64_t work = value(root);
    assert(work && !(work & 4095) && atomic_load(&outputs) == before);
    lend_work(work);
    assert(call(manager, root, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}) == AUD_SMALL_WORK);
    u64(raw+14, work + 4096);
    assert(call(manager, root, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}) == AUD_SMALL_WORK);
    memcpy(raw+14, &work, 8);
    events_full = 1;
    assert(call(manager, root, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}) == 0xce01);
    assert(!(msg[1] >> 31) && !event_ends && !renderers);
    events_full = 0;
    close_work();
    assert(!g_nmap);   // failed opens keep no copy
    assert(call(manager, root, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}) == 0xe401 && !renderers);
    lend_work(work);
    dm_guest_local.tlr.size = 0; register_buffer(msg, sizeof msg, 0);
    assert(call(manager, root, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}) == 0xe401 && !renderers);
    g_nmod--; dm_guest_local.tlr.size = sizeof msg;
    assert(!call(manager, root, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}));
    close_work();
    assert(g_nmap == 1);   // the renderer owns the remaining reference
    if (domain) { assert(msg[4] == 1); renderer = manager; object = msg[12]; assert(object != root); }
    else { assert(msg[2] == 1u<<5); renderer = msg[3]; object = 0; h_sf_Close(manager); }
    assert(!h_sf_Dup(&dup, renderer));
    h_sf_Close(renderer); renderer = dup;
    assert(!simple(renderer, object, 0) && value(object) == 48000);
    assert(!simple(renderer, object, 3) && value(object) == 1);
    assert(!simple(renderer, object, 7) && msg[2] == 2 && msg[3] == 42);
    aud_service_close_event(msg[3]);
    events_full = 1;
    assert(simple(renderer, object, 7) == 0xce01 && !(msg[1] >> 31));
    events_full = 0;
    assert(simple(renderer, object, 0x10000) == SF_UNKNOWN_COMMAND);
    if (domain) assert(simple(renderer, 123, 0) == SF_NO_OBJECT);
    sf_session *owner = dm_handle_get(renderer, DM_SESSION);
    sf_channel *session = owner->channel;
    dm_object_release(owner);
    aud_renderer *r = session->objects[domain ? 1 : 0].object.audio.renderer;
    play(r);
    stereo_ring(r);
    fixture(2);
    input[VOICE+0x60+0x18] = 1;
    assert(!update());
    atomic_store(&signals, 0);
    assert(!simple(renderer, object, 5));
    for (int i = 0; i < 1000 && atomic_load(&signals) < 2; i++) usleep(1000);
    assert(atomic_load(&signals) >= 2);
    assert(!simple(renderer, object, 6));
    int16_t loop[2*FRAME];
    memcpy(loop, pcm, sizeof pcm); memcpy(loop + FRAME, pcm, sizeof pcm);
    for (int j = 0; j < 2*FRAME; j++) {
        assert(near(pitched(loop, 2*FRAME, j)/4, heard[2*j]));
        assert(near(-pitched(loop, 2*FRAME, j)/8, heard[2*j+1]));
    }
    if (domain) {
        memset(msg, 0, sizeof msg); msg[0] = 4; msg[1] = 8; msg[4] = 2; msg[5] = object;
        assert(!h_sf_Send(renderer, msg, sizeof msg));
        assert(simple(renderer, object, 3) == SF_NO_OBJECT);
    }
    h_sf_Close(renderer);
    assert(!g_nmap && !event_ends && !renderers && atomic_load(&outputs) == atomic_load(&closed));
}
static void renderer_sizes(void) {
    uint32_t manager, raw[18] = {48000, 240, 132, 19, 138, 1, 16};
    int before = atomic_load(&outputs);
    assert(!h_sf_Connect(&manager, "audren:u"));
    // Same service measurements as t_audren_work, in the IPC layout.
    raw[9] = 85; raw[10] = 1800;
    const struct { unsigned revision, work; } cases[] = {
        {8, 0x61d000}, {9, 0x61e000}, {12, 0x5f7000}, {14, 0x621000}, {15, 0x6a4000}
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        raw[12] = 0x30564552 + (cases[i].revision << 24);
        assert(!call(manager, 0, 1, raw, 0x34, 0, (aud_buffer){0}, (aud_buffer){0}));
        assert(value(0) == cases[i].work);
    }
    raw[12] = REV1;
    assert(call(manager, 0, 1, raw, 0x34, 0, (aud_buffer){0}, (aud_buffer){0}) == AUD_UNSUPPORTED);
    raw[12] = 0x38564552; raw[10] = UINT32_MAX;
    assert(call(manager, 0, 1, raw, 0x34, 0, (aud_buffer){0}, (aud_buffer){0}) == AUD_FAILED);
    raw[9] = raw[10] = 0; raw[12] = 0x38564552;
    assert(!call(manager, 0, 1, raw, 0x34, 0, (aud_buffer){0}, (aud_buffer){0}));
    assert(value(0) && value(0) < cases[0].work);
    // Computing the budget doesn't enable an unimplemented update layout.
    assert(call(manager, 0, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}) == AUD_UNSUPPORTED);
    raw[12] = 0x40564552;
    assert(call(manager, 0, 1, raw, 0x34, 0, (aud_buffer){0}, (aud_buffer){0}) == AUD_UNSUPPORTED);
    assert(!renderers && atomic_load(&outputs) == before);
    h_sf_Close(manager);
}
static void rev2_startup(void) {
    enum { voices = 128, pools = 512, reply_size = 0x2920 };
    uint32_t manager, raw[18] = {48000, 240, 2, 0, voices, 1};
    const uint32_t revision = 0x32564552;
    raw[12] = revision;
    assert(!h_sf_Connect(&manager, "audren:u"));
    assert(!call(manager, 0, 1, raw, 0x34, 0, (aud_buffer){0}, (aud_buffer){0}));
    u64(raw+14, value(0));
    lend_work(value(0));
    assert(!call(manager, 0, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}));
    close_work();
    uint32_t handle = msg[3];
    uint32_t header[16] = {revision, 16, pools*0x20, voices*0x170, voices*0x70, 0, 0x930, 0x140, 16};
    unsigned size = sizeof header;
    for (unsigned i = 1; i <= 8; i++) size += header[i];
    header[15] = size;
    uint8_t *in = calloc(1, size), *out = calloc(1, reply_size);
    assert(in && out);
    register_buffer(in, size, 0);
    register_buffer(out, reply_size, 1);
    memcpy(in, header, sizeof header); u32(in+0x40, revision);
    assert(!call(handle, 0, 4, NULL, 0, 0, (aud_buffer){(uintptr_t)in, size}, (aud_buffer){(uintptr_t)out, reply_size}));
    assert(get32(out) == revision && get32(out+8) == pools*0x10 &&
           get32(out+12) == voices*0x10 && get32(out+0x3c) == reply_size);
    g_nmod -= 2;
    free(in); free(out);
    h_sf_Close(handle); h_sf_Close(manager);
    assert(!g_nmap);
}
static void lower_rate(void) {
    uint32_t manager, raw[18] = {32000,160,4,2,2,1,1};
    raw[12] = REV1;
    assert(!h_sf_Connect(&manager, "audren:u"));
    assert(!call(manager, 0, 1, raw, 0x34, 0, (aud_buffer){0}, (aud_buffer){0}));
    u64(raw+14, value(0));
    lend_work(value(0));
    assert(!call(manager, 0, 0, raw, sizeof raw, 2, (aud_buffer){0}, (aud_buffer){0}));
    close_work();
    renderer = msg[3]; object = 0;
    sf_session *owner = dm_handle_get(renderer, DM_SESSION);
    aud_renderer *r = owner->channel->objects[0].object.audio.renderer;
    dm_object_release(owner);
    fixture(2);
    u32(input, REV1); u32(input+0x40, REV1); u32(input+VOICE+12, 32000);
    for (int i = 0; i < 3; i++) u32(input+MIX+i*0x930+4, 32000);
    assert(!update());
    int16_t block[FRAME*2]; render_frame(r, block);
    assert(!block[0] && near(pitched(pcm, FRAME, 9)/4, block[2*15]));
    render_frame(r, block);
    assert(near(pitched(pcm, FRAME, 159)/4, block[0]) && near(pitched(pcm, FRAME, 161)/4, block[6]));
    h_sf_Close(renderer); h_sf_Close(manager);
}
static void devices(void) {   // which output plays, its volume, and the event at a change
    char names[4][AUD_DEVICE_NAME];
    assert(h_ad_List(names[0], 4) == 4 && !strcmp(names[1], "AudioBuiltInSpeakerOutput") && !strcmp(names[3], "AudioUsbDeviceOutput") && h_ad_List(names[0], 0) == 0);
    h_ad_Active(names[0]); assert(!strcmp(names[0], "AudioTvOutput"));
    h_ad_SetVol("AudioTvOutput", 0.5f); assert(h_ad_GetVol("AudioTvOutput") == 0.5f && h_ad_GetVol("AudioBuiltInSpeakerOutput") == 1);
    h_ad_SetVol("AudioStereoJackOutput", 0.25f); assert(h_ad_GetVol("AudioUsbDeviceOutput") == 0.25f);   // USB follows the headphones
    h_ad_SetVol("AudioUsbDeviceOutput", 0.75f); h_ad_SetVol("AudioStereoJackOutput", 1); assert(h_ad_GetVol("AudioUsbDeviceOutput") == 0.75f);
    int16_t s = 1000;
    g_mode_t = 0; h_ad_Active(names[0]); assert(!strcmp(names[0], "AudioBuiltInSpeakerOutput"));
    aud_device_apply(&s, 1); assert(s == 1000);   // the television's volume is not the speaker's
    g_mode_t = 1; h_ad_SetVol("AudioTvOutput", 0); aud_device_apply(&s, 1); assert(!s);
    h_ad_SetVol("AudioTvOutput", 1); h_ad_SetVol("unknown", 0.5f); assert(h_ad_GetVol("unknown") == 1);
    int ev; dm_audio_opmode_changed(); assert(!ad_signals);
    assert(!h_ad_Notify(&ev)); dm_audio_opmode_changed(); assert(ad_signals == 1 && ad_signaled == &ev);
    hle_bind_system_event(&ev, 0);   // a new event at the same address
    dm_audio_opmode_changed(); assert(ad_signals == 1);
    h_ad_NotifyEnd(&ev); dm_audio_opmode_changed(); assert(ad_signals == 1);
    h_ad_Notify7(&ev); dm_audio_opmode_changed(); assert(ad_signals == 2);
    hle_bind_system_event(&ev, 0);
    dm_audio_opmode_changed(); assert(ad_signals == 2);
}
static void device(void) {
    uint32_t manager, h;
    uint64_t aruid = 1;
    assert(!h_sf_Connect(&manager, "audren:u"));
    assert(!call(manager, 0, 2, &aruid, 8, 0, (aud_buffer){0}, (aud_buffer){0}));
    h = msg[3]; h_sf_Close(manager);
    char name[256] = {0};
    register_buffer(name, sizeof name, 1);
    assert(!call(h, 0, 0, NULL, 0, 0, (aud_buffer){0}, (aud_buffer){(uintptr_t)name, sizeof name}));
    assert(!strcmp(name, "AudioStereoJackOutput") && value(0) == 1);   // room for one of the four
    assert(!call(h, 0, 3, NULL, 0, 0, (aud_buffer){0}, (aud_buffer){(uintptr_t)name, sizeof name}) && !strcmp(name, "AudioTvOutput"));
    assert(!simple(h, 0, 5) && value(0) == 2);
    const unsigned event_commands[] = {4, 11, 12};
    for (unsigned i = 0; i < 3; i++) {
        events_full = 1;
        assert(simple(h, 0, event_commands[i]) == 0xce01 && !(msg[1] >> 31));
        events_full = 0;
        assert(!simple(h, 0, event_commands[i]) && msg[2] == 2 && msg[3] == 43);
        aud_service_close_event(msg[3]);
    }
    // If a copied handle cannot be delivered, the service releases it.
    dm_guest_local.tlr.size = 0; register_buffer(msg, sizeof msg, 0);
    memset(msg, 0, sizeof msg); msg[0] = 4; msg[1] = 8; msg[4] = 0x49434653; msg[6] = 4;
    assert(h_sf_Send(h, msg, sizeof msg) == 0xe401 && !event_ends);
    g_nmod--; dm_guest_local.tlr.size = sizeof msg;
    float volume = 0.75f, got;
    aud_buffer device_name = {(uintptr_t)name, sizeof name};
    assert(!call(h, 0, 1, &volume, 4, 0, device_name, (aud_buffer){0}));
    assert(!call(h, 0, 2, NULL, 0, 0, device_name, (aud_buffer){0}));
    memcpy(&got, msg+8, 4); assert(got == volume);
    int16_t two[2] = {1000, -1000}; aud_device_apply(two, 2); assert(two[0] == 750 && two[1] == -750);   // the active one is heard
    aud_device_set_volume(name, 1); two[0] = 1000; aud_device_apply(two, 1); assert(two[0] == 1000);
    assert(simple(h, 0, 99) == SF_UNKNOWN_COMMAND);
    // Auto-select C descriptor with an empty B descriptor.
    memset(msg, 0, sizeof msg); memset(name, 0, sizeof name);
    msg[0] = 4 | 1u<<24; msg[1] = 8 | 3u<<10;
    msg[8] = 0x49434653; msg[10] = 10;
    uintptr_t addr = (uintptr_t)name;
    msg[13] = (uint32_t)addr; msg[14] = (uint32_t)(addr >> 32) | sizeof name << 16;
    assert(!h_sf_Send(h, msg, sizeof msg) && !msg[6] && !strcmp(name, "AudioTvOutput"));
    assert(h_sf_Send(h, (void *)(uintptr_t)1, 256) == 0xe401);
    g_nmod--;
    h_sf_Close(h);
}
int main(void) {
    setenv("DM_AUDIO", "0", 1); unsetenv("DM_AUDIO_DUMP"); dm_audio_set_volume(1);
    guest_ranges();
    dm_guest_local.tlr = (dm_guest_span){(uintptr_t)msg, sizeof msg};
    register_buffer(input, sizeof input, 0);
    register_buffer(status, sizeof status, 1);
    register_buffer(pcm, sizeof pcm, 0);
    register_buffer(adpcm, sizeof adpcm, 0);
    register_buffer(coef, sizeof coef, 0);
    ib = (aud_buffer){client_addr(input), sizeof input}; ob = (aud_buffer){client_addr(status), sizeof status};
    sdk = 1; detect_sdk_renderer(); assert(sdk_renderer_present);
    sdk = 2; detect_sdk_renderer(); assert(sdk_renderer_present);
    sdk = 0; assert(!sdk_has_renderer());
    assert(h_ar_WorkSize(original_param) == 4096);
    assert(!h_ar_Open0(NULL, original_param, NULL, 4096));
    client_with_event = 1;
    assert(!h_ar_Open(NULL, NULL, original_param, NULL, 4096));
    h_ar_Close(NULL, NULL); assert(client_calls == 4 && !atomic_load(&outputs));
    devices(); device(); session(0); session(1); lower_rate(); rev2_startup(); renderer_sizes();
    g_is_arm32 = 1;
    g_guest32_base = (uint8_t *)((uintptr_t)input - 0x70000000);
    ib.addr = client_addr(input); ob.addr = client_addr(status);
    session(0); session(1); renderer_sizes();
    assert(!client_address(0, 0x50) && client_address(client_addr(pcm), sizeof pcm) == (uintptr_t)pcm);
    puts("audren service: 32-bit and 64-bit IPC sessions and domains, output and events, PCM16, ADPCM, pitch and other filters, echo and reverb, the game's own effect, submixes and rejected updates passed");
}
