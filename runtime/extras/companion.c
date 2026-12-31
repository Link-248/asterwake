// The page worker owns the runtime. Its redraw thread publishes into a single latest-frame buffer.
#if defined(__ANDROID__) || defined(COMPANION_UNIT_TEST)
#include "base/dm.h"
#include "companion.h"
#include "companion_image.h"
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "companion_services.h"
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000   // (Linux 4.17; an older kernel takes it as a hint and the address check below refuses)
#endif

// The page worker waits for the first frame before consulting the loaded module table
static _Atomic int companion_waiting;
void companion_frame_tick(uint64_t ticket) {   // each frame shown (vka_present.c)
    if (atomic_load_explicit(&companion_waiting, memory_order_relaxed) && ticket)
        atomic_store_explicit(&companion_waiting, 0, memory_order_release);
}
static AwRt *runtime;
static companion_image *image;
static _Atomic int pulse;
static pthread_mutex_t frame_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t *frame;
static unsigned width, height;
static int fresh;

// main's code as its file has it. The process runs main rewritten (prepare/rewrite/patch_nso.py), so its bytes differ from the file's at the runs of main.changed.tsv; a package's
// module that hashes a function to know the build, or decodes its instructions, then fails on every function with such a run. main.orig.bin (OrigFill.java, made from the
// game's file once) holds the file's bytes of those runs in the table's order: a read gets them in place of the rewritten ones. The table alone also says where a load plan
// may not patch main (code_rewritten). Both are loaded once a process: main does not change
typedef struct { uint64_t a; uint32_t len, pos; } orig_run;
static orig_run *g_or; static int g_nor, g_or_tried; static uint8_t *g_orig; static uint64_t g_or_lo, g_or_hi;
static void orig_load(uint64_t main_base) {
    if (g_or_tried) return;
    g_or_tried = 1;
    const char *d = dm_main_dir(); char p[1100]; snprintf(p, sizeof p, "%s/main.changed.tsv", d);
    FILE *f = fopen(p, "r"); if (!f) { LOGQ(host, "companion: no main.changed.tsv: a load plan's patches of main are refused"); return; }
    int cap = 0, n = 0; orig_run *r = NULL; uint32_t pos = 0; char line[128];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        char *e; uint64_t off = strtoull(line, &e, 16); if (e == line) continue;
        uint64_t len = strtoull(e, NULL, 16); if (!len || len > (1u << 24)) continue;
        if (n && main_base + off < r[n - 1].a + r[n - 1].len) { free(r); fclose(f); LOG("[RED] companion: main.changed.tsv is not in order: a load plan's patches of main are refused"); return; }
        if (n == cap) { cap = cap ? cap * 2 : 1024; orig_run *nr = realloc(r, (size_t)cap * sizeof *r); if (!nr) { free(r); fclose(f); return; } r = nr; }
        r[n++] = (orig_run){main_base + off, (uint32_t)len, pos}; pos += (uint32_t)len;
    }
    fclose(f);
    if (!n) { free(r); g_nor = 0; g_or = NULL; g_or_lo = g_or_hi = 0; return; }
    g_or = r; g_nor = n; g_or_lo = r[0].a; g_or_hi = r[n - 1].a + r[n - 1].len;
    snprintf(p, sizeof p, "%s/main.orig.bin", d);
    int fd = open(p, O_RDONLY); uint8_t *b = fd >= 0 ? malloc(pos) : NULL;
    ssize_t got = b ? read(fd, b, pos) : -1; char one; int more = b && read(fd, &one, 1) == 1;
    if (fd >= 0) close(fd);
    if (got != (ssize_t)pos || more) {
        LOGQ(host, "companion: %s (%d rewritten runs of main, %u bytes): main's code is read as rewritten", fd < 0 ? "no main.orig.bin" : "main.orig.bin is not the size main.changed.tsv says", n, pos);
        free(b); return;
    }
    g_orig = b;
    LOGQ(host, "companion: main's code is read as its file has it (%d rewritten runs, %u bytes from main.orig.bin)", n, pos);
}
static int orig_first_after(uint64_t addr) {   // the first rewritten run that ends after addr (g_nor when none does)
    int lo = 0, hi = g_nor;
    while (lo < hi) { int mid = (lo + hi) / 2; if (g_or[mid].a + g_or[mid].len <= addr) lo = mid + 1; else hi = mid; }
    return lo;
}
static void orig_apply(uint64_t addr, uint8_t *buf, size_t len) {
    if (!g_orig || addr >= g_or_hi || addr + len <= g_or_lo) return;
    for (int i = orig_first_after(addr); i < g_nor && g_or[i].a < addr + len; i++) {
        uint64_t a = g_or[i].a > addr ? g_or[i].a : addr, b = g_or[i].a + g_or[i].len < addr + len ? g_or[i].a + g_or[i].len : addr + len;
        memcpy(buf + (a - addr), g_orig + g_or[i].pos + (a - g_or[i].a), (size_t)(b - a));
    }
}
// While every game thread is stopped (guest_stop) a copy does not wait for the memory lock: a stopped thread inside a memory SVC can hold it until the resume. It fails
// instead, as a copy of memory the game does not own does
static _Atomic int g_world;
// The helper's block (code_block: its code, stubs, then the mailbox the game's patched code fills): host pages that belong to no module, so the checked copy refuses them, and
// the package's module could not read its mailbox ("live data unavailable", Z-A 2.0.2). Copies inside it go straight to its pages
static _Atomic uint64_t g_blk_lo, g_blk_hi;
static int guest_copy(uint64_t address, void *p, size_t size, int write) {
    uint64_t lo = atomic_load(&g_blk_lo), hi = atomic_load(&g_blk_hi);
    if (lo && address >= lo && address < hi && size <= hi - address) return write ? plat_mem_write(address, p, size) : plat_mem_read(address, p, size);
    return atomic_load(&g_world) ? dm_guest_copy_checked_nowait(address, p, size, write, &dm_guest_local) : dm_guest_copy_checked(address, p, size, write, &dm_guest_local);
}
static int guest_read(void *user, uint64_t address, void *out, size_t size) {
    if (guest_copy(address, out, size, 0)) return 0;
    orig_apply(address, out, size);
    return 1;
}
static int guest_write(void *user, uint64_t address, const void *in, size_t size) { return !guest_copy(address, (void *)in, size, 1); }
// The companion runtime reads guest memory a page at a time through a host pointer (its get_read_pointer, GetPointerSilent; a package's module may read only that way, as Z-A's
// does for its live data). The helper's block gives its own pages: the mailbox's atomic loads and stores need them. Any other page is copied, from the address to the page's end,
// through the checked read (main's file bytes over the rewritten runs, as guest_read) into this thread's buffer: a game page can be unmapped under a held pointer, a copy cannot fault
// ponytail: the copy holds until this thread's next call, which every caller (one page, used at once) respects; a module that kept a pointer would see it change
static uint8_t *guest_pointer(void *user, uint64_t address, size_t size) {
    uint64_t lo = atomic_load(&g_blk_lo), hi = atomic_load(&g_blk_hi);
    if (lo && address >= lo && address < hi) return size <= hi - address ? (uint8_t *)(uintptr_t)address : NULL;
    static _Thread_local _Alignas(16) uint8_t page[0x1000];
    size_t n = 0x1000 - (size_t)(address & 0xFFF);
    return size && size <= n && guest_read(user, address, page, n) ? page : NULL;
}
// A load plan's checks (the companion runtime's load_plan_helper.cpp): 1 when [addr, addr + len) holds a run of main the rewriter changed, or when there is no table
static int code_rewritten(void *user, uint64_t addr, size_t len) {
    if (!g_nor) return 1;
    if (addr >= g_or_hi || addr + len <= g_or_lo) return 0;
    int i = orig_first_after(addr);
    return i < g_nor && g_or[i].a < addr + len;
}
// Room for a package's helper code, within a branch's reach of all of main: the gap the loader leaves between main's patch area and its base (a main with the patch area
// before the base), else the module arena's tail (loader.c), else free pages just past the last module. The block is game code for the thread pause from now on
void *dm_module_arena_tail(size_t size);
static uint64_t code_block_find(size_t size) {
    module_t *m = NULL;
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].loaded && !strcmp(g_mod[i].name, "main")) { m = &g_mod[i]; break; }
    if (!m || !size || (size & 0x3FFF)) return 0;
    if (m->patch_off < 0 && (uint64_t)-m->patch_off >= m->patch_len + size && m->text_end + size <= (120u << 20)) {
        uint8_t *a = (uint8_t *)m->base - size;
        if (mprotect(a, size, PROT_READ | PROT_WRITE)) return 0;
        memset(a, 0, size);
        return (uint64_t)(uintptr_t)a;
    }
    void *t = dm_module_arena_tail(size);
    if (t && (uint64_t)(uintptr_t)t + size - (uint64_t)(uintptr_t)m->base <= (120u << 20)) return (uint64_t)(uintptr_t)t;
    uint64_t top = (uint64_t)(uintptr_t)m->base + m->size, lim = (uint64_t)(uintptr_t)m->base + (120u << 20);
    for (int i = 0; i < g_nmod; i++) if (!g_mod[i].nro && (uint64_t)(uintptr_t)g_mod[i].base + g_mod[i].size > top) top = (uint64_t)(uintptr_t)g_mod[i].base + g_mod[i].size;
    for (uint64_t at = (top + 0xFFFF) & ~0xFFFFull; at + size <= lim; at += 0x10000) {
        void *p = mmap((void *)(uintptr_t)at, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == (void *)(uintptr_t)at) return at;
        if (p != MAP_FAILED) munmap(p, size);
    }
    return 0;
}
static uint64_t code_block(void *user, size_t size) {
    // Once a process: main may branch into the block from then on, and a second load plan would be given the same pages to overwrite
    static _Atomic int taken; if (atomic_exchange(&taken, 1)) return 0;
    uint64_t at = code_block_find(size);
    if (at) { dm_guest_code_range(at, at + size); atomic_store(&g_blk_hi, at + size); atomic_store(&g_blk_lo, at); }
    else { static _Atomic int once; if (!atomic_exchange(&once, 1)) LOG("[RED] companion: no room within a branch's reach of main for a load plan's helper code (%zu bytes)", size); }
    return at;
}
// Every game thread stopped for the runtime's writes "with the guest stopped" (hle_thread.c dm_guest_stop_all). 1 stopped, 0 not all in time, -1 another stop
static int guest_stop(void *user, uint32_t timeout_ms) {
    int r = dm_guest_stop_all((uint64_t)timeout_ms * 1000000ull);
    if (r == 0) atomic_store(&g_world, 1);
    return r == 0 ? 1 : r == -2 ? -1 : 0;
}
static void guest_resume(void *user) { atomic_store(&g_world, 0); dm_guest_resume_all(); }
static int guest_stopped_in(void *user, uint64_t lo, uint64_t hi) { return dm_guest_stopped_in(lo, hi); }
static void heap_range(void *user, uint64_t *base, uint64_t *length) {
    size_t size;
    dm_guest_heap_range(base, &size);
    *length = size;
}
static void publish(void *user, uint32_t w, uint32_t h, const uint32_t *pixels, const int32_t rect[4]) {
    if (!w || !h || (uint64_t)w * h > (16u << 20)) return;
    pthread_mutex_lock(&frame_lock);
    if (w != width || h != height) {
        uint32_t *resized = realloc(frame, (size_t)w * h * 4);
        if (!resized) { pthread_mutex_unlock(&frame_lock); return; }
        frame = resized; width = w; height = h; rect = NULL;
    }
    uint32_t x = 0, y = 0, end_x = w, end_y = h;
    if (rect && rect[0] >= 0 && rect[1] >= 0 && rect[2] > 0 && rect[3] > 0 &&
        (uint64_t)rect[0] + rect[2] <= w && (uint64_t)rect[1] + rect[3] <= h) {
        x = rect[0]; y = rect[1]; end_x = x + rect[2]; end_y = y + rect[3];
    }
    for (; y < end_y; y++) {
        size_t row = (size_t)y * w;
        for (unsigned i = x; i < end_x; i++) {
            uint32_t c = pixels[row + i];
            frame[row + i] = (c & 0xff00ff00) | ((c >> 16) & 255) | ((c & 255) << 16);
        }
    }
    fresh = 1;
    pthread_mutex_unlock(&frame_lock);
}
static void whole(void *u, uint32_t w, uint32_t h, const uint32_t *pixels) { publish(u, w, h, pixels, NULL); }
static void clear(void *u) {
    pthread_mutex_lock(&frame_lock);
    free(frame); frame = NULL; width = height = 0; fresh = 0;
    pthread_mutex_unlock(&frame_lock);
}
static void haptic(void *u, float amp, uint32_t ms, int respect_system, int kind) {
    atomic_store(&pulse, 1 + kind + (respect_system ? 16 : 0));
}
void nxhost_companion_arm(void) { atomic_store(&companion_waiting, 1); }

// 0 while waiting for a game frame, 1 when loaded, -1 when the manifest cannot be used.
int nxhost_companion_open(const char *path, const char *data, uint64_t title, const char *build, int w, int h) {
    if (atomic_load_explicit(&companion_waiting, memory_order_acquire)) return 0;
    module_t *main = NULL;
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].loaded && !strcmp(g_mod[i].name, "main")) { main = &g_mod[i]; break; }
    if (!main) return -1;
    // main.orig.bin being made from the game's file (OrigFill.java, started with this game): wait for it, up to a minute from the .part's creation, so this start already
    // reads main's code as its file has it
    { char part[1100]; struct stat pst; snprintf(part, sizeof part, "%s/main.orig.bin.part", dm_main_dir());
      if (!stat(part, &pst) && time(NULL) - pst.st_mtime < 60) return 0; }
    orig_load((uintptr_t)main->base);
    static char sites[1100]; snprintf(sites, sizeof sites, "%s/main.sites.tsv", dm_main_dir());
    AwRtConfig c = {.package_dir = path, .title_id = title, .data_dir = data, .build_id_hex = main->build_id,
        .main_base = (uintptr_t)main->base, .main_size = main->size, .panel_w = w, .panel_h = h,
        .save_dir = getenv("DM_SAVE"), .romfs_overlay_dirs = getenv("DM_ROMFS_OVERLAY"),
        .services = companion_services(),
        .memory = {.read = guest_read, .write = guest_write, .pointer_at = guest_pointer, .heap_range = heap_range},
        .ui = {.publish_ui = whole, .publish_ui_partial = publish, .clear_ui = clear},
        .haptics = {.pulse = haptic}, .log_level = 2,
        // A package's load plan: where main may be patched, the guest's x18 slot, room for its helper code, main's text and the rewriter's moved sequences
        .helper = {.code_rewritten = code_rewritten, .slot18_offset = (uint32_t)plat_slot_key_entry(PLAT_SLOT_K18), .code_block = code_block, .text_end = main->text_end,
                   .sites_tsv = access(sites, R_OK) ? NULL : sites},
        .guest = {.stop = guest_stop, .resume = guest_resume, .stopped_in = guest_stopped_in}};
    if (build && *main->build_id && !strncasecmp(build, main->build_id, strlen(main->build_id))) c.build_id_hex = build;
    const char *romfs = getenv("DM_ROMFS");
    struct stat st;
    if (romfs && !stat(romfs, &st) && S_ISDIR(st.st_mode)) c.romfs_dir = romfs;
    else if (romfs && (image = companion_image_open(romfs))) companion_image_provider(image, &c.romfs);
    runtime = aw_companion_create(&c);
    if (!runtime) { companion_image_close(image); image = NULL; }
    return runtime ? 1 : -1;
}
void nxhost_companion_close(void) {
    atomic_store(&companion_waiting, 0);
    aw_companion_destroy(runtime); runtime = NULL;
    companion_image_close(image); image = NULL;
    companion_services_close();
    clear(NULL); atomic_store(&pulse, 0);
}
void nxhost_companion_tick(void) { if (runtime && !dm_guest_suspended()) aw_companion_tick(runtime); }
void nxhost_companion_present(int shown) {
    if (runtime) aw_companion_set_present(runtime, shown);
    if (!shown) atomic_store(&pulse, 0);
}
void nxhost_companion_panel(int w, int h) { if (runtime && w > 0 && h > 0) aw_companion_set_panel(runtime, w, h); }
void nxhost_companion_touch(int id, int x, int y, int down) {
    if (runtime) aw_companion_touch(runtime, id, x < 0 ? 0 : x, y < 0 ? 0 : y, down);
}
int nxhost_companion_haptic(void) { return atomic_exchange(&pulse, 0); }
uint64_t nxhost_companion_frame_size(void) {
    pthread_mutex_lock(&frame_lock);
    uint64_t size = ((uint64_t)width << 32) | height;
    pthread_mutex_unlock(&frame_lock);
    return size;
}
int nxhost_companion_frame(void *rgba, size_t bytes, int w, int h, int refresh) {
    pthread_mutex_lock(&frame_lock);
    int copy = rgba && frame && (fresh || refresh) && width == (unsigned)w && height == (unsigned)h && bytes >= (size_t)width * height * 4;
    if (copy) { memcpy(rgba, frame, (size_t)width * height * 4); fresh = 0; }
    pthread_mutex_unlock(&frame_lock);
    return copy;
}
#endif
