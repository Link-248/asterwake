// File moves use a simulated kernel. The alias and page-map tests use temporary files.
#include "memory_host.h"
#include "guest/mem_alias.h"
#include <sys/statvfs.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/mman.h>
#include "vka_fbcopy.h"
static int fault, calls, waits, pending, release_tail, resident;
static uint64_t cleared;
static int punched, moves, temp, lookup_error, mapped, table_fail, allocations, deny_malloc;
static int reclaimed;
static long page = VKFB_PG;
static int64_t shift;   // the fake page map starts at the source's first page
static void *grow(void *p, size_t n) { return table_fail ? NULL : realloc(p, n); }
static int fail_move, fail_anon, fail_file;
static void *host_map(void *a, size_t n, int flags, int fd, uint64_t off) {
    if (!a) {
        if (fd >= 0 && !mapped) { errno = ENOMEM; return MAP_FAILED; }
        temp++;
        return calloc(1, n);
    }
    if (fd >= 0) assert(!temp);
    if (fd >= 0 ? fail_file : fail_anon) { errno = ENOMEM; return MAP_FAILED; }
    return a;
}
#define munmap(t,n) (temp--, free(t))

#ifndef SEEK_HOLE
#define SEEK_HOLE 4
#define SEEK_DATA 3
#endif
static off_t extent(int fd, off_t at, int op) {
    if (op == SEEK_HOLE) return VKFB_PG;
    if (!mapped || at >= VKFB_PG) { errno = lookup_error ? lookup_error : ENXIO; return -1; }
    return 0;
}

static void *host_move(void *t, size_t n, uintptr_t lo) {
    if (fail_move) { errno = ENOMEM; return MAP_FAILED; }
    memcpy((void *)lo, t, n);
    munmap(t, n);
    moves++;
    return (void *)lo;
}

static int file_space(int fd, int flags, off_t off, off_t n);
static int pages(void *a, size_t n, unsigned char *v);
static ssize_t page_read(int fd, void *p, size_t n, off_t at) {
    if (shift) return pread(fd,p,n,at-shift);
    for (size_t i = 0; i < n/8; i++) ((uint64_t *)p)[i] = reclaimed ? 0 : 1ull << 63;
    return n;
}
#undef fallocate
#undef syscall
#undef mincore
#undef sync_file_range
#undef posix_fadvise
#define syscall(op,...) ((long)host_##op(__VA_ARGS__))
#define host___NR_mremap(t,n,z,f,a) host_move(t,n,a)
#define host___NR_mmap(a,n,p,f,d,o) host_map(a,n,f,d,o)
#define fallocate file_space
#define sync_file_range(...) 0
#define posix_fadvise(...) 0
#define madvise(...) 0
#define msync(...) (errno=ENOMEM, -1)
#define mincore pages
#define pread page_read
#define realloc grow
#define lseek extent
#include "vka_fileback.h"
#undef munmap
#undef syscall
#undef realloc
#undef lseek
#undef pread
#undef msync
#define syscall(...) (abort(), -1L)
#include "vka_mem_parts.h"
// No segment loses its last reference during finalization here.
#define give_async() 1
#define give_all(...) abort()
#include "vka_mem.c"
#undef give_all
#undef give_async

#include "swap_host.h"
static int plain;
static uint64_t ram, left_mb;   // the device's memory, and what of it is available
static void *phone_memcpy(void *d, const void *s, size_t n) {
    assert((char *)d + n <= (const char *)s || (const char *)s + n <= (char *)d || !n);
    plain++;
    return memmove(d, s, n);
}
static void *wrap_mmap(void *p, size_t n, int prot, int flags, int fd, off_t off) {
    if (fault == 1 && fd >= 0) {
        assert(!munmap(p, n));
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return mmap(p, n, prot, flags, fd, off);
}
static int host_open(char *tmp, int fl) { return mkstemp(tmp); }
static uint64_t room;   // the free bytes of a nearly full phone, 0: plenty
static int host_space(int fd, struct statvfs *st) {
    st->f_bavail = room ? room / 4096 : (1u << 21) - (fault == 7);
    st->f_frsize = 4096;
    return 0;
}
static int locked(pthread_mutex_t *lock) {
    if (pthread_mutex_trylock(lock)) return 1;
    pthread_mutex_unlock(lock);
    return 0;
}
#define vkfb_mark(t,l,h,on) do { assert(locked(&g_fbmu)); if (on && held) assert(locked(&g_pl) && !g_fb.reserved); vkfb_mark(t,l,h,on); } while (0)
#define malloc(n) (deny_malloc ? NULL : malloc(n))
#define sysconf(key) (assert((key) == _SC_PAGESIZE), page)
#define nvn_shader_pools_deferred() 1
#define vka_mem_total() (ram ? ram : 16ull << 30)
#define memcpy phone_memcpy
#define mkostemp host_open
#define fstatvfs(fd,st) host_space(fd,st)
#define mmap wrap_mmap
#include "vka_memfile.c"
#undef mmap
#undef memcpy
#undef malloc

int vka_ok(void) { return 1; }
int give_async(void) { return 0; }
int rk_on(void) { return 0; }
void give_map_wait(uintptr_t a, uintptr_t b, int release) {
    assert(!release); waits++;
    if (pending) { g_nsg = 1; pending = 0; }
}
void dm_prot_known(uintptr_t a, size_t n, int prot) { assert(prot == (PROT_READ | PROT_WRITE)); calls++; }
void plat_mem_name_guest(void *p, size_t n) {}
long sw_mprotect(uintptr_t a, size_t n, int prot) { return 0; }
static int pages(void *a, size_t n, unsigned char *v) {
    assert(!locked(&g_fbmu));
    memset(v, resident, n/VKFB_PG); return 0;
}
static int file_space(int fd, int flags, off_t off, off_t n) {
    if (!flags) {
        allocations++;
        if (fault == 2) { errno = ENOSPC; return -1; }
        if (room) { assert((uint64_t)n <= room); room -= n; }
        return fd == 1 ? 0 : ftruncate(fd, off+n);
    }
    if (flags & FALLOC_FL_PUNCH_HOLE) { punched++; return 0; }
    assert(flags & FALLOC_FL_ZERO_RANGE);
    assert(!locked(&g_fbmu) && !(off % VKFB_PG) && !(n % VKFB_PG));
    uint64_t mask = ((1ULL << (n/VKFB_PG)) - 1) << (off/VKFB_PG);
    assert(!(mask & cleared));
    cleared |= mask;
    calls++;
    if (release_tail) g_fb.n = 0;
    return 0;
}

#include "file_moves.inc"
static void split(void) {
    const size_t p = VKFB_PG;
    vkfb_piece parts[] = {{p, 9*p, 32*p}, {9*p, 17*p, 0}, {20*p, 28*p, 16*p}};
    g_fb.p = parts;
    g_fb.n = 3;
    // Whole pages only, with adjacent pieces, an unmapped gap and unrelated file offsets.
    fb_fresh(p+1, 64*p, 27*p-2);
    assert(calls == 3 && cleared == 0xfe007f00ffULL);
    assert(g_fr.n == 1 && g_fr.fresh == 22*p && !locked(&g_fbmu));
    assert(g_fr.bytes == 24*p-2);  // partial pages count, the gap does not
    cleared = calls = 0;
    fb_fresh(17*p, 64*p, 3*p);
    assert(!calls && g_fr.n == 1);
    fb_fresh(9*p, 10*p, 8*p);
    assert(!calls && !locked(&g_fbmu));
    fb_fresh(9*p, 64*p, 13*p);
    assert(calls == 1 && cleared == 255 && g_fr.runs.bytes == 2*p);
    assert(g_fr.bytes == 34*p-2);
    cleared = calls = 0;
    resident = 1;
    fb_fresh(p, 64*p, 27*p);
    assert(!calls && !locked(&g_fbmu));
    resident = 0;
    release_tail = 1;
    fb_fresh(p, 64*p, 27*p);
    assert(calls == 1 && cleared == 0xff00000000ULL && !locked(&g_fbmu));
    assert(g_fr.bytes == 66*p-2);  // last copy saw only the first piece
}
// Nearly full storage: the parts of a pool that fit go to the file, the rest keeps its bytes in memory, and the phone keeps its reserve.
static void full(void) {
    const uint64_t mb = 1 << 20, n = 256 * mb;
    uint8_t *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(p != MAP_FAILED);
    for (uint64_t i = 0; i < n; i += 16 * mb) p[i] = 1 + i / (16 * mb);
    set_number("DM_MEM_FILEBACK_KEEP_MB", 0);
    set_number("DM_VK_RAM_SAVER", 1);
    g_fb_pm = 42; g_fb_fd = 1; mapped = 1;
    const int want[][2] = {{100, 0}, {511, 0}, {586, 64}, {700, 128}, {767, 192}, {768, 256}};   // free MiB, MiB in the file
    for (int k = 0; k < 6; k++) {
        room = want[k][0] * mb;
        dm_gfx_pool_fileback(p, n, 2);
        assert(vkfb_tab_bytes(&g_fb) == want[k][1] * mb && room == (want[k][0] - want[k][1]) * mb);
        assert(!temp && !held && !g_fb.reserved && !locked(&g_pl) && !locked(&g_fbmu));
        for (uint64_t i = 0; i < n; i += 16 * mb) assert(p[i] == 1 + i / (16 * mb));
        free(g_fb.p);
        g_fb = (vkfb_tab){0};
    }
    assert(!munmap(p, n));
}
static void overlap(void) {
    char b[80] = "XTake-Two Interactive group of companies";
    guest_copy(b, b + 1, strlen(b));
    assert(!strcmp(b, "Take-Two Interactive group of companies") && !plain);
    guest_copy(b + 3, b, 20); assert(!memcmp(b, "TakTake-Two Interactive", 23) && !plain && g_overlaps == 2);
    guest_copy(b + 40, b, 40); guest_copy(b, b + 40, 40); guest_copy(b, b, 0); assert(plain == 3);
}
static void touched(void) {
    enum { CP = 1030, TAIL = 100 };   // over two blocks of 512, and a length that ends inside a page
    const size_t PG = VKFB_PG, n = (CP - 1) * PG + TAIL;
    uint8_t *src = mmap(NULL, CP * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), *to = malloc(n);
    int fake = open("pagemap", O_RDWR | O_CREAT | O_TRUNC, 0600);
    assert(src != MAP_FAILED && to && fake >= 0);
    shift = (int64_t)((uintptr_t)src / PG * 8);
    uint64_t want = 0;
    for (int p = 0; p < CP; p++) {
        int kind = p % 7 < 3 ? 0 : p % 2 ? 1 : 2;   // untouched, present, swapped
        memset(src + p * PG, 0x5A, PG);   // data under "untouched" pages shows that they are not read
        uint64_t e = kind ? 1ull << (kind == 1 ? 63 : 62) : 0;
        if (!kind) want += p == CP - 1 ? TAIL : PG;
        assert(write(fake, &e, 8) == 8);
    }
    memset(to, 0xEE, n);
    assert(vkfb_copy_touched(fake, to, (uintptr_t)src, n) == want);
    for (size_t i = 0; i < n; i++) assert(to[i] == ((i / PG) % 7 < 3 ? 0 : 0x5A));
    memset(to, 0xEE, n);   // a page map that ends early: those pages are copied
    assert(!ftruncate(fake, 512 * 8));
    vkfb_copy_touched(fake, to, (uintptr_t)src, n);
    assert(!to[0] && !memcmp(to + 512 * PG, src + 512 * PG, n - 512 * PG));
    assert(!vkfb_copy_touched(-1, to, (uintptr_t)src, n) && !memcmp(to, src, n));   // no page map: all copied
    assert(vkfb_line_anon("7a00000000-7a10000000 rw-p 00000000 00:00 0 \n"));
    assert(vkfb_line_anon("7a00000000-7a10000000 r--p 00000000 00:00 0    [anon:guest]\n"));
    assert(!vkfb_line_anon("7a00000000-7a10000000 rw-s 00000000 00:01 77 /memfd:x (deleted)\n"));
    assert(!vkfb_line_anon("7a00000000-7a10000000 rw-p 00000000 fe:01 77 /data/x\n"));
    assert(!vkfb_line_anon("7a00000000-7a10000000 rw-s 00000000 00:00 0 \n"));
    assert(!vkfb_line_anon("7a00000000-7a10000000"));
    free(to); close(fake); munmap(src, CP * PG);
}
static void alias(int scenario) {
    assert(!setenv("TMPDIR", ".", 1));
    seg_t seg = {0}; g_sg = &seg;
    fault = scenario;
    size_t n = 65536;
    setenv("DM_MEM_ALIAS_TRIAL", "1", 1);
    setenv("DM_VK_RAM_SAVER", "0", 1);
    assert(!fresh_alias_enabled(4096));
    setenv("DM_VK_RAM_SAVER", "1", 1);
    assert(fresh_alias_enabled(4096) && !fresh_alias_enabled(16384));
    setenv("DM_MEM_ALIAS_TRIAL", "0", 1);
    assert(!fresh_alias_enabled(4096));
    if (fault == 3) setenv("DM_MEM_ALIAS_TRIAL", "0", 1);
    else if (fault == 1) setenv("DM_MEM_ALIAS_TRIAL", "1", 1);
    else unsetenv("DM_MEM_ALIAS_TRIAL");
    if (fault == 5) unsetenv("DM_VK_RAM_SAVER");
    else setenv("DM_VK_RAM_SAVER", fault == 4 ? "1" : "2", 1);
    int enabled = fresh_alias_enabled(fault == 6 ? 16384 : 4096);
    assert(enabled == (fault < 3 || fault == 7));
    if (!enabled) return;
    unsigned char *p = mmap(NULL, 4 * n, PROT_NONE, PLAT_GUEST_MAP, -1, 0);
    assert(p != MAP_FAILED);
    uintptr_t a = (uintptr_t)p;
    g_give_region[1].lo = a;
    g_give_region[1].hi = a + 4 * n;
    assert(!dm_gfx_fresh_alias(a, 4096) && !dm_gfx_fresh_alias(a + 1, n) && !dm_gfx_fresh_alias(a + 4 * n, n));
    if (fault >= 2) {
        assert(!dm_gfx_fresh_alias(a, n));
        assert(!calls && fresh_failed == (fault == 2));
        return;
    }
    pending = 1;
    g_sg[0].hi = a + n;
    assert(!dm_gfx_fresh_alias(a, n) && !pending);
    g_nsg = 0;
    assert(vkfb_tab_add(&g_fb, a, a + n, 0));
    assert(!dm_gfx_fresh_alias(a, n));
    free(g_fb.p);
    g_fb = (vkfb_tab){0};
    assert(dm_gfx_fresh_alias(a, n) == 1 && calls == 1 && waits == 3);
    for (int i = 0; i < n; i++)
        assert(p[i] == 0);
    memset(p, 0x23, n);
    if (fault) {
        assert(fresh_failed == 1 && !fresh_committed);
        return;
    }
    assert(dm_gfx_fresh_alias(a + n, n) == 1);
    memset(p + n, 0x99, n);
    assert(mmap(p, n, PROT_NONE, PLAT_GUEST_MAP | MAP_FIXED, -1, 0) == p);
    assert(dm_gfx_fresh_alias(a, n) == 1 && fresh_committed == 3 * n);
    for (int i = 0; i < n; i++)
        assert(!p[i] && p[n + i] == 0x99);
    assert(!munmap(p, 4 * n));
}

int main(int argc, char **argv) {
    if (!strcmp(argv[1], "alias")) alias(atoi(argv[2]));
    else if (!strcmp(argv[1], "move")) move_failure();
    else if (!strcmp(argv[1], "overlap")) overlap();
    else if (!strcmp(argv[1], "split")) split();
    else if (!strcmp(argv[1], "full")) full();
    else if (!strcmp(argv[1], "touched")) touched();
    else {
        page = atol(argv[1]);
        int kinds = atoi(argv[2]);
        ram = strtoull(argv[3], 0, 0) << 30;
        for (int i = 4; i < argc; i += 2) setenv(argv[i], argv[i+1], 1);
        assert(fb_kinds() == kinds && fb_kinds() == kinds);
        // A 640 MiB texture pool: with room it waits. Short of it RAM saver comes on at 8 GB, unless the player or a switch chose.
        int asked = getenv("DM_MEM_FILEBACK_KINDS") != NULL, may = ram == 8ull << 30 && kinds && !getenv("DM_VK_RAM_SAVER") && !asked;
        left_mb = 2800; assert(!fb_saver(640ull << 20));
        left_mb = 2217; assert(fb_saver(640ull << 20) == may);
        if (may) assert(fb_kinds() == (kinds | 2) && !fb_saver(640ull << 20));
        setenv("DM_VK_RAM_SAVER", "1", 1);   // on by itself during the run: only an unset choice follows it
        assert(fb_kinds() == (kinds && !asked ? kinds | 2 : kinds));
    }
}
_Atomic uint64_t fresh_committed, fresh_calls, fresh_wait, fresh_failed;
void rk_start(void) {}
void svc_guest_range(uint8_t **base, size_t *size) { abort(); }
void vka_ram_now(uint64_t *total, uint64_t *avail) { assert(ram); *total = ram; *avail = left_mb << 20; }
