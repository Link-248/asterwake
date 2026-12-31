// Exercise the host boundary independently of the redraw worker and Android window.
#include <assert.h>
#include "extras/companion.c"

static module_t main_module;
static uint8_t *main_img; static size_t main_img_len;   // main's image (main() makes it)
module_t *g_mod = &main_module;
int g_nmod = 1;
__thread dm_guest_local_memory dm_guest_local;
static int ticks, paused, creates, closes;
static AwRtConfig config;
int dm_guest_suspended(void) { return paused; }
void dm_guest_heap_range(uint64_t *base, size_t *len) { *base = 0; *len = 0; }
int dm_guest_copy_checked(uint64_t addr, void *p, size_t len, int write, const dm_guest_local_memory *t) {
    assert(t == &dm_guest_local);
    if (addr < (uintptr_t)main_img || addr + len > (uintptr_t)main_img + main_img_len) return -1;   // only main's image is the game's here
    if (write) memcpy((void *)(uintptr_t)addr, p, len); else memcpy(p, (void *)(uintptr_t)addr, len);
    return 0;
}
int dm_guest_copy_checked_nowait(uint64_t addr, void *p, size_t len, int write, const dm_guest_local_memory *t) { return dm_guest_copy_checked(addr, p, len, write, t); }
// The load plan's host side: main's folder with its tables, the stop of every game thread, room for helper code
static char main_dir[64] = "/tmp/t_companion.XXXXXX";
pthread_key_t g_key18;
static int stop_ret, stops, resumes;
const char *dm_main_dir(void) { return main_dir; }
int dm_guest_stop_all(uint64_t timeout_ns) { stops++; return stop_ret; }
void dm_guest_resume_all(void) { resumes++; }
int dm_guest_stopped_in(uint64_t lo, uint64_t hi) { return 0; }
void dm_guest_code_range(uint64_t lo, uint64_t hi) {}
// main's image, then the module arena's tail after it, as the loader lays them out
static uint8_t test_region[0xC000] __attribute__((aligned(0x4000)));
static uint8_t *const block = test_region + 0x4000;
void *dm_module_arena_tail(size_t size) { return size <= 0x8000 ? block : NULL; }
static void put(const char *name, const void *bytes, size_t len) {
    char p[128]; snprintf(p, sizeof p, "%s/%s", main_dir, name);
    FILE *f = fopen(p, "wb"); assert(f && fwrite(bytes, 1, len, f) == len); fclose(f);
}
AwRt *aw_companion_create(const AwRtConfig *cfg) { config = *cfg; creates++; return (AwRt *)&config; }
void aw_companion_destroy(AwRt *rt) { if (rt) closes++; }
void aw_companion_tick(AwRt *rt) { assert(rt); ticks++; }
void aw_companion_set_panel(AwRt *rt, unsigned w, unsigned h) { assert(rt && w && h); }
void aw_companion_touch(AwRt *rt, unsigned id, unsigned x, unsigned y, int down) { assert(rt); }
void aw_companion_set_present(AwRt *rt, int shown) { assert(rt); }
AwRtServices companion_services(void) { return (AwRtServices){0}; }
void companion_services_close(void) {}
companion_image *companion_image_open(const char *path) { return NULL; }
void companion_image_provider(companion_image *image, AwRtRomfs *provider) { assert(0); }
void companion_image_close(companion_image *image) { assert(!image); }

int main(void) {
    strcpy(main_module.name, "main");
    main_module.loaded = 1;
    // main as rewritten: 0x10-byte runs at +0x20 and +0x40 differ from its file, whose bytes main.orig.bin holds in the table's order
    uint8_t *image = test_region; enum { IMG = 0x100 };
    memset(image, 0xEE, IMG); main_img = image; main_img_len = IMG;
    main_module.base = image; main_module.size = IMG; main_module.text_end = IMG;
    assert(mkdtemp(main_dir));
    const char table[] = "# BUILD_ID 0123\n0x20\t0x10\n0x40\t0x10\n";
    uint8_t orig[0x20]; memset(orig, 0x11, 0x10); memset(orig + 0x10, 0x22, 0x10);
    put("main.changed.tsv", table, sizeof table - 1); put("main.orig.bin", orig, sizeof orig); put("main.orig.bin.part", "", 0);
    companion_frame_tick(1);
    nxhost_companion_tick();
    assert(creates == 0 && ticks == 0);
    nxhost_companion_arm();
    companion_frame_tick(0);
    assert(nxhost_companion_open("pkg", "data", 1, "", 8, 4) == 0 && !creates);
    companion_frame_tick(2);
    // main.orig.bin still being made: the start waits for it
    assert(nxhost_companion_open("pkg", "data", 1, "", 8, 4) == 0 && !creates);
    { char p[128]; snprintf(p, sizeof p, "%s/main.orig.bin.part", main_dir); assert(!unlink(p)); }
    assert(nxhost_companion_open("pkg", "data", 1, "", 8, 4) == 1 && creates == 1);
    // where a load plan may patch main: not over a rewritten run, anywhere else
    uint64_t b = (uintptr_t)image;
    int (*rewritten)(void *, uint64_t, size_t) = config.helper.code_rewritten;
    assert(!rewritten(NULL, b, 0x20) && rewritten(NULL, b + 0x1c, 8) && rewritten(NULL, b + 0x2f, 1) && !rewritten(NULL, b + 0x30, 0x10));
    assert(rewritten(NULL, b + 0x30, 0x11) && !rewritten(NULL, b + 0x50, 0x10) && rewritten(NULL, b, 0x100));
    assert(config.helper.text_end == IMG && config.helper.code_block && !config.helper.sites_tsv);
    // a read of main gives its file's bytes over the runs, the rewritten ones elsewhere; the same through the kernel while every thread is stopped
    for (int world = 0; world < 2; world++) {
        if (world) { stop_ret = -2; assert(config.guest.stop(NULL, 5) == -1); stop_ret = 0; assert(config.guest.stop(NULL, 5) == 1); }
        uint8_t got[0x40];
        assert(config.memory.read(NULL, b + 0x18, got, sizeof got));
        for (int i = 0; i < 0x40; i++) { int o = 0x18 + i; assert(got[i] == (o >= 0x20 && o < 0x30 ? 0x11 : o >= 0x40 && o < 0x50 ? 0x22 : 0xEE)); }
        uint8_t w = 0x5A; assert(config.memory.write(NULL, b + 0x80, &w, 1) && image[0x80] == 0x5A);
    }
    config.guest.resume(NULL);
    // the helper's block (here the arena tail): the checked copy refuses it, the package still reads and writes its mailbox there
    uint64_t blk = config.helper.code_block(NULL, 0x4000); assert(blk == (uintptr_t)block);
    uint32_t mail = 0xC0FFEE, back = 0; assert(config.memory.write(NULL, blk + 0x3ff0, &mail, 4) && config.memory.read(NULL, blk + 0x3ff0, &back, 4) && back == mail);
    assert(config.memory.pointer_at(NULL, blk + 0x3ff0, 4) == (uint8_t *)(uintptr_t)(blk + 0x3ff0) && !config.memory.pointer_at(NULL, blk + 0x3ffe, 4));   // (its loads: a pointer, none past the end
    main_img_len = 0x1000;   // (a page of the game's: a copy to the page's end, main's file bytes over the rewritten runs; a page that is not the game's: none)
    const uint8_t *pg = config.memory.pointer_at(NULL, b + 0x18, 1);
    assert(pg && pg != image + 0x18 && pg[0] == 0xEE && pg[8] == 0x11 && pg[0x28] == 0x22 && pg[0xfe7] == 0);
    assert(!config.memory.pointer_at(NULL, (uintptr_t)test_region + 0x8008, 1) && !config.memory.pointer_at(NULL, b + 0x18, 0xfe9));
    main_img_len = IMG;
    assert(!config.memory.read(NULL, blk + 0x3ffe, &back, 4) && !config.helper.code_block(NULL, 0x4000));   // (past its end: refused; a second block: none)
    assert(stops == 2 && resumes == 1 && !atomic_load(&g_world));
    uint32_t source[] = {0xff123456, 0xff345678}, out[2];
    config.ui.publish_ui(NULL, 2, 1, source);
    assert(nxhost_companion_frame_size() == (2ull << 32) + 1);
    assert(!nxhost_companion_frame(out, 4, 2, 1, 0));
    assert(nxhost_companion_frame(out, sizeof out, 2, 1, 0));
    assert(out[0] == 0xff563412 && out[1] == 0xff785634);
    assert(!nxhost_companion_frame(out, sizeof out, 2, 1, 0));
    source[0] = source[1] = 0xffabcdef;
    config.ui.publish_ui_partial(NULL, 2, 1, source, (int32_t[]){1,0,1,1});
    assert(nxhost_companion_frame(out, sizeof out, 2, 1, 0));
    assert(out[0] == 0xff563412 && out[1] == 0xffefcdab);
    assert(nxhost_companion_frame(out, sizeof out, 2, 1, 1));
    config.haptics.pulse(NULL, .5f, 10, 1, 7);
    assert(nxhost_companion_haptic() == 24 && nxhost_companion_haptic() == 0);
    paused = 1; nxhost_companion_tick(); assert(ticks == 0);
    paused = 0; nxhost_companion_tick(); assert(ticks == 1);
    nxhost_companion_close();
    assert(closes == 1 && !nxhost_companion_frame_size());
    puts("companion: OK");
}
