"""Exercise the pool move and its recovery with allocation and extent failures."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


VKA = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


class FileBack(unittest.TestCase):
    def test_pool_move_requires_matching_host_pages(self):
        """Page queries and fixed replacements both need one kernel page per pool page."""
        src = (VKA / "vka_memfile.c").read_text()
        a = src.index("static int g_fb_follow;")
        code = r"""
#include "vulkan/vka_fbcopy.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static long page;
#define sysconf(key) (assert((key) == _SC_PAGESIZE), page)
#define nvn_shader_pools_deferred() 1
static uint64_t ram;
#define vka_mem_total() ram
#define vktl_8gb(total) ((total) <= 9ull << 30)
#define VKA_ENV(name, dflt) (getenv(name) ? atoi(getenv(name)) : (dflt))
static int64_t left;
#define rk_avail_mb() left
#include "vulkan/vka_reskeep.h"
#include <stdatomic.h>
static _Atomic unsigned vka_env_gen;
#define VLOG(...) ((void)0)
#define VLOGQ(...) ((void)0)
#define VRED(...) ((void)0)
""" + src[a:src.index("static int64_t proc_write_bytes(", a)] + r"""
int main(int argc, char **argv) {
    page = atol(argv[1]); ram = strtoull(argv[3], 0, 0) << 30;
    int kinds = fb_kinds();
    if (kinds != atoi(argv[2]) || fb_kinds() != kinds) return 1;
    // a 640 MiB texture pool: with room it waits; short of it RAM saver comes on at 8 GB, unless the player or a switch chose
    int may = ram == 8ull << 30 && kinds && !getenv("DM_VK_RAM_SAVER") && !getenv("DM_MEM_FILEBACK_KINDS");
    left = 2800; if (fb_saver(640ull << 20)) return 2;
    left = 2217; if (fb_saver(640ull << 20) != may || (may && (fb_kinds() != (kinds | 2) || fb_saver(640ull << 20)))) return 3;
    setenv("DM_VK_RAM_SAVER", "1", 1);   // on by itself during the run: only an unset choice follows it
    return fb_kinds() != (kinds && !getenv("DM_MEM_FILEBACK_KINDS") ? kinds | 2 : kinds);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "kinds"
            subprocess.run(["cc", "-std=gnu11", "-Werror", *INCLUDES, "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            for page in (4096, 16384, -1):
                for settings, kinds, ram in (({}, 1, 16), ({}, 1, 12), ({}, 1, 8), ({"DM_VK_RAM_SAVER": "0"}, 1, 8), ({"DM_VK_RAM_SAVER": "1"}, 3, 8), ({"DM_VK_RAM_SAVER": "2"}, 3, 16),
                                        ({"DM_MEM_FILEBACK": "1", "DM_MEM_FILEBACK_KINDS": "texture"}, 2, 16), ({"DM_MEM_FILEBACK_KINDS": "shader"}, 1, 8),
                                        ({"DM_MEM_FILEBACK": "0"}, 0, 8)):
                    with self.subTest(page=page, settings=settings, ram=ram):
                        expected = kinds if page == 4096 else 0
                        subprocess.run([exe, str(page), str(expected), str(ram)], env=settings, check=True, timeout=5)

    def test_copy_over_split_pools(self):
        hdr = (VKA / "vka_fileback.h").read_text()
        code = r"""
#include "vulkan/vka_fbcopy.h"
#include <assert.h>
#include <string.h>
static int g_fbmu, g_fb_fd, calls, release_tail, resident;
static uint64_t cleared;
#define pthread_mutex_lock(m) assert(!(*(m))++)
#define pthread_mutex_unlock(m) assert((*(m))-- == 1)
#define mono_ns() 0
#define fr_report() ((void)0)
#define mincore(a,n,v) (assert(!g_fbmu), memset(v, resident, (n)/VKFB_PG), 0)
static void release_pieces(void);
static int vkfb_unwrite(int fd, uint64_t off, uint64_t n) {
    assert(!g_fbmu && !(off % VKFB_PG) && !(n % VKFB_PG));
    uint64_t mask = ((1ULL << (n/VKFB_PG)) - 1) << (off/VKFB_PG);
    assert(!(mask & cleared));
    cleared |= mask;
    calls++;
    if (release_tail) release_pieces();
    return 0;
}
"""
        a = hdr.index("typedef struct { uintptr_t lo, hi; uint64_t off; } vkfb_piece;")
        code += hdr[a:hdr.index("} vkfb_tab;", a)] + "} vkfb_tab;\nstatic vkfb_tab g_fb;\n"
        code += "static void release_pieces(void) { g_fb.n = 0; }\n"
        a = hdr.index("static inline uint64_t vkfb_fresh(")
        code += hdr[a:hdr.index("\n}", a) + 2]
        code += take('runtime/vulkan/vka_mem.c', 'FR_MIN fr_count g_fr fr_add fb_fresh')
        code += r"""
int main(void) {
    const size_t p = VKFB_PG;
    vkfb_piece parts[] = {{p, 9*p, 32*p}, {9*p, 17*p, 0}, {20*p, 28*p, 16*p}};
    g_fb.p = parts;
    g_fb.n = 3;
    // Whole pages only, with adjacent pieces, an unmapped gap and unrelated file offsets.
    fb_fresh(p+1, 64*p, 27*p-2);
    assert(calls == 3 && cleared == 0xfe007f00ffULL);
    assert(g_fr.n == 1 && g_fr.fresh == 22*p && !g_fbmu);
    assert(g_fr.bytes == 24*p-2);  // partial pages count, the gap does not
    cleared = calls = 0;
    fb_fresh(17*p, 64*p, 3*p);
    assert(!calls && g_fr.n == 1);
    fb_fresh(9*p, 10*p, 8*p);
    assert(!calls && !g_fbmu);
    fb_fresh(9*p, 64*p, 13*p);
    assert(calls == 1 && cleared == 255 && g_fr.runs.bytes == 2*p);
    assert(g_fr.bytes == 34*p-2);
    cleared = calls = 0;
    resident = 1;
    fb_fresh(p, 64*p, 27*p);
    assert(!calls && !g_fbmu);
    resident = 0;
    release_tail = 1;
    fb_fresh(p, 64*p, 27*p);
    assert(calls == 1 && cleared == 0xff00000000ULL && !g_fbmu);
    assert(g_fr.bytes == 66*p-2);  // last copy saw only the first piece
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "copy"
            subprocess.run(["cc", "-std=gnu11", "-fsanitize=address,undefined", "-Werror",
                            *INCLUDES, "-I", str(VKA), "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)

    def test_overlapping_guest_copy(self):
        """The game's memcpy inside one buffer never reaches the phone's memcpy, which may be wrong there."""
        code = """
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static int plain;
static void *phone_memcpy(void *d, const void *s, size_t n) {
    assert((char *)d + n <= (const char *)s || (const char *)s + n <= (char *)d || !n);
    plain++; return memmove(d, s, n);
}
#define memcpy phone_memcpy
#define VLOG(...) printf(__VA_ARGS__)
""" + take('runtime/vulkan/vka_mem.c', 'g_overlaps overlap_copy guest_copy') + """
int main(void) {
    char b[80] = "XTake-Two Interactive group of companies";
    guest_copy(b, b + 1, strlen(b));
    assert(!strcmp(b, "Take-Two Interactive group of companies") && !plain);
    guest_copy(b + 3, b, 20); assert(!memcmp(b, "TakTake-Two Interactive", 23) && !plain && g_overlaps == 2);
    guest_copy(b + 40, b, 40); guest_copy(b, b + 40, 40); guest_copy(b, b, 0); assert(plain == 3);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "overlap"
            subprocess.run(["cc", "-std=gnu11", "-fsanitize=address,undefined", "-Werror",
                            "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)

    def test_copy_skips_untouched_pages(self):
        hdr = (VKA / "vka_fileback.h").read_text()
        code = r"""
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#define VKFB_PG 4096
static int64_t shift;   // the fake page map starts at the source's first page
#define pread(fd, b, n, o) pread(fd, b, n, (o) - shift)
"""
        a = hdr.index("static inline void vkfb_touched(")
        code += hdr[a:hdr.index("// The raw system calls", a)]
        code += r"""
int main(int argc, char **argv) {
    enum { CP = 1030, TAIL = 100 };   // over two blocks of 512, and a length that ends inside a page
    const size_t PG = VKFB_PG, n = (CP - 1) * PG + TAIL;
    uint8_t *src = mmap(NULL, CP * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), *to = malloc(n);
    int fake = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0600);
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
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "touched"
            subprocess.run(["cc", "-std=gnu11", "-fsanitize=address,undefined", "-Werror",
                            "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe, Path(tmp) / "pagemap"], check=True, timeout=10)

    def test_new_alias_mapping(self):
        host = (VKA.parents[1] / "runtime/guest/hle_svc.c").read_text()
        s = host[host.index("static int fresh_alias_enabled("):host.index("extern int dm_gfx_fresh_alias(")]
        s += take('runtime/vulkan/vka_mem.c', 'fresh_alias_fd dm_gfx_fresh_alias')
        code = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <assert.h>
#include <string.h>
#define PLAT_GUEST_MAP (MAP_ANON|MAP_PRIVATE)
static int fault, placed, over, calls, waits, pending;
static struct { uintptr_t lo, hi; } g_sg[1], g_give_region[2];
static _Atomic uint64_t fresh_committed, fresh_wait, fresh_calls, fresh_failed;
static pthread_mutex_t g_pl=PTHREAD_MUTEX_INITIALIZER, g_fbmu=PTHREAD_MUTEX_INITIALIZER;
static int g_fb;
static int sg_find(uintptr_t p){return placed?0:-1;}
static int vka_ok(void){return 1;}
static void give_map_wait(uintptr_t l,uintptr_t h,int d){assert(!d);waits++;if(pending){placed=1;pending=0;}}
static int vkfb_overlaps(int *t,uintptr_t lo,uintptr_t hi){return over;}
static uint64_t mono_ns(void){return 1;}
static void dm_prot_known(uintptr_t a,size_t n,int prot){assert(prot==(PROT_READ|PROT_WRITE));calls++;}
static void plat_mem_name_guest(void *p,size_t n){}
static void *wrap_mmap(void *p,size_t n,int prot,int flags,int fd,off_t off){
  if(fault==1 && fd>=0){assert(!munmap(p,n)); errno=ENOMEM;return MAP_FAILED;}
  return mmap(p,n,prot,flags,fd,off);
}
static int64_t vkfb_alloc(int fd,uint64_t *size,uint64_t n){
 if(fault==2)return -ENOSPC;
 assert(n>0 && !ftruncate(fd,*size+n)); *size+=n;return *size-n;
}
static int host_open(char *tmp,int fl){return mkstemp(tmp);}
static int host_space(int fd,struct statvfs *st){st->f_bavail=(1u<<21)-(fault==7);st->f_frsize=4096;return 0;}
#define mkostemp host_open
#define fstatvfs(fd,st) host_space(fd,st)
#define mmap wrap_mmap
""" + s + r"""
#undef mmap
int main(int argc,char **argv) {
 fault=atoi(argv[1]); size_t n=65536;
 setenv("TMPDIR",argv[2],1);
 setenv("DM_MEM_ALIAS_TRIAL","1",1);
 setenv("DM_VK_RAM_SAVER","0",1);
 assert(!fresh_alias_enabled(4096));
 setenv("DM_VK_RAM_SAVER","1",1);
 assert(fresh_alias_enabled(4096)&&!fresh_alias_enabled(16384));
 setenv("DM_MEM_ALIAS_TRIAL","0",1);
 assert(!fresh_alias_enabled(4096));
 if(fault==3)setenv("DM_MEM_ALIAS_TRIAL","0",1);
 else if(fault==1)setenv("DM_MEM_ALIAS_TRIAL","1",1);
 else unsetenv("DM_MEM_ALIAS_TRIAL");
 if(fault==5)unsetenv("DM_VK_RAM_SAVER");
 else setenv("DM_VK_RAM_SAVER",fault==4?"1":"2",1);
 int enabled=fresh_alias_enabled(fault==6?16384:4096);
 assert(enabled==(fault<3 || fault==7));
 if(!enabled)return 0;
 unsigned char *p=mmap(NULL,4*n,PROT_NONE,PLAT_GUEST_MAP,-1,0);
 assert(p!=MAP_FAILED); uintptr_t a=(uintptr_t)p;g_give_region[1].lo=a;g_give_region[1].hi=a+4*n;
 assert(!dm_gfx_fresh_alias(a,4096)&&!dm_gfx_fresh_alias(a+1,n)&&!dm_gfx_fresh_alias(a+4*n,n));
 if(fault>=2){assert(!dm_gfx_fresh_alias(a,n));assert(!calls && fresh_failed==(fault==2));return 0;}
 pending=1;g_sg[0].hi=a+n;assert(!dm_gfx_fresh_alias(a,n) && !pending);placed=0;
 over=1;assert(!dm_gfx_fresh_alias(a,n));over=0;
 assert(dm_gfx_fresh_alias(a,n)==1 && calls==1 && waits==3);
 for(int i=0;i<n;i++)assert(p[i]==0);
 memset(p,0x23,n);
 if(fault){assert(fresh_failed==1&&!fresh_committed);return 0;}
 assert(dm_gfx_fresh_alias(a+n,n)==1);memset(p+n,0x99,n);
 assert(mmap(p,n,PROT_NONE,PLAT_GUEST_MAP|MAP_FIXED,-1,0)==p);
 assert(dm_gfx_fresh_alias(a,n)==1 && fresh_committed==3*n);
 for(int i=0;i<n;i++)assert(!p[i] && p[n+i]==0x99);
 assert(!munmap(p,4*n));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "alias"
            source = out.with_suffix(".c")
            source.write_text(code)
            subprocess.run(["cc", "-std=gnu11", "-fsanitize=address,undefined", str(source), "-o", str(out)], check=True)
            for fault in range(8):
                subprocess.run([str(out), str(fault), tmp], check=True)

    def test_failed_move_preserves_original_bytes(self):
        src = whole(VKA / "vka_mem.c")
        hdr = (VKA / "vka_fileback.h").read_text()
        # Simulate two pages and one reserved extent. Use the production recovery
        # path and extent walker, including the final replacement of guest bytes.
        code = r"""
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#ifndef SEEK_DATA
#define SEEK_DATA 3
#define SEEK_HOLE 4
#endif
enum { VKFB_PG = 4096, MAXRUN = 1 };
typedef struct { uintptr_t lo, hi; int prot; } vkfb_run, prun;
static unsigned char arena[2 * VKFB_PG];
static int punched, moves, temp, lookup_error, mapped, table_fail, held, g_pl, g_fbmu;
static int allocations;
static void *grow(void *p, size_t n) { return table_fail ? NULL : realloc(p, n); }
static struct { int pools, moved, kept, fails, gone, cut, back, back_fails; } g_fbs;
#define realloc grow
static int fail_move, fail_anon, fail_file;
static void *vkfb_mmap(void *a, size_t n, int flags, int fd, uint64_t off) {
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
#define vkfb_zero_page(a) 0
static off_t extent(int fd, off_t at, int op) {
    if (op == SEEK_HOLE) return VKFB_PG;
    if (!mapped || at >= VKFB_PG) { errno = lookup_error ? lookup_error : ENXIO; return -1; }
    return 0;
}
#define lseek extent
static void *vkfb_mremap_to(void *t, size_t n, uintptr_t lo) {
    if (fail_move) { errno = ENOMEM; return MAP_FAILED; }
    memcpy((void *)lo, t, n);
    munmap(t, n);
    moves++;
    return (void *)lo;
}
#define vkfb_mapped(lo,n) 0
// A clean file page can be absent from both RAM and swap.
static int reclaimed;
#define vkfb_touched(pm,a,k,tb) memset(tb,!reclaimed || (pm) < 0,k)
#define VKFB_DROP (64 << 20)
#define vkfb_drop(...) ((void)0)
"""
        start = hdr.index("static inline int vkfb_move(")
        code += hdr[start:hdr.index("// The copies in the file", start)]
        start = hdr.index("static inline int vkfb_to_file(")
        code += hdr[start:hdr.index("\n}", start) + 2]
        start = hdr.index("static inline int vkfb_to_anon(")
        code += hdr[start:hdr.index("\n}", start) + 2]
        start = hdr.index("typedef struct { uintptr_t lo, hi; uint64_t off; } vkfb_piece;")
        code += hdr[start:hdr.index("\n}", hdr.index("static inline int vkfb_take(", start)) + 2]
        start = hdr.index("enum { VKFB_NOTES")
        code += "\n" + hdr[start:hdr.index("// Bytes the file holds on disk", start)]
        code += r"""
static vkfb_tab g_fb, g_fbk;
static vkfb_notes g_fb_notes;
#define fb_cut(...) (punched++)   // (its thread needs the phone's kernel: sync_file_range)
#define vkfb_alloc(...) (allocations++,0)
#define pthread_mutex_lock(m) assert(!(*(m))++)
#define pthread_mutex_unlock(m) assert((*(m))-- == 1)
#define nvn_dirty_hold(a,n) (held = 1)
#define nvn_dirty_unhold() (held = 0)
#define fb_runs(l,h,p,np,rr,nr) (*(np)=*(nr)=1,rr[0]=(vkfb_run){l,h},1)
#define fb_keep(n,a) 0
#define swap_begin(a,b) ((void)0)
#define prot_readonly(a,b) ((void)0)
#define prot_apply(a,b) ((void)0)
#define sw_mprotect(a,b,c) ((void)0)
#define plat_mem_name_guest(a,b) ((void)0)
#define swap_end_ok(a) ((void)0)
#define swap_end() ((void)0)
#define g_fb_pm 42
static struct { uintptr_t lo, hi; } g_give_region[2];
static int fresh_committed;
#define atomic_load(x) (*(x))
#define vkfb_mark(...) assert(g_pl && g_fbmu && !g_fb.reserved)
#define atomic_store(a,b) ((void)0)
#define atomic_fetch_add(a,b) 0
#define rk_on() 0
#define vkfb_punch(...) (punched++)
#define fb_line(...) ((void)0)
#define VRED(...) ((void)0)
#define VLOGQ(...) ((void)0)
static void run(void) {
    uintptr_t lo = (uintptr_t)arena, hi = lo + sizeof arena;
    size_t size = sizeof arena;
    const void *mem = arena;
    int g_fb_fd = 1, placed = 0, over = 0, kind = 2;
    g_pl = g_fbmu = 1;
    punched = moves = 0;
"""
        a = src.index("    int no_slot = ", src.index("void dm_gfx_pool_fileback("))
        code += src[a:src.index("    if (!r) sync_file_range", a)]
        code += r"""
    assert(!temp && !held && !g_pl && !g_fbmu);
}
static int g_fb_fd = 1, deny_malloc;
#define atomic_load_explicit(...) g_fb.n
#define mono_ns() 0
#define malloc(n) (deny_malloc ? NULL : malloc(n))
#undef vkfb_mark
#define vkfb_mark(...) assert(g_fbmu)
"""
        code += take('runtime/vulkan/vka_mem.c', 'fb_take fb_forget fb_placed fb_gone')
        code += r"""
typedef struct { uintptr_t mem; uint64_t size, pbytes; int lazy; uint64_t *gmap; } pool_ent;
#define part_gran() VKFB_PG
"""
        code += take('runtime/vulkan/vka_mem.c', 'parts_placed')
        code += r"""
static void finish(uintptr_t lo, uintptr_t hi, int segments, int lazy, uint64_t bytes, uint64_t mask) {
    pool_ent e = {lo, hi-lo, bytes, lazy, mask ? &mask : NULL};
    struct { int list; } work = {segments};
"""
        stop = src.index("    free(e.gmap);", src.index("void mtl_pool_del("))
        unlock = "    pthread_mutex_unlock(&g_pmu);"
        code += src[src.rindex(unlock, 0, stop) + len(unlock):stop]
        code += r"""
    fb_gone(e.mem, e.mem + e.size, 1);
}
int main(void) {
    memset(arena, 0xac, sizeof arena);
    run();  // staging allocation failed before any data reached the file
    for (int i = 0; i < sizeof arena; i++) assert(arena[i] == 0xac);
    assert(!moves && punched == 1);
    assert(!g_fb.n && !g_fb.reserved);
    free(g_fb.p);
    g_fb = (vkfb_tab){0};
    table_fail = mapped = 1;
    run();  // table full, no file or mapping work
    assert(!g_pl && !g_fbmu && !g_fb.n && !g_fb.reserved && !punched);
    assert(allocations == 1 && arena[0] == 0xac);
    table_fail = 0;
    reclaimed = fresh_committed = 1;
    g_give_region[1].lo = (uintptr_t)arena;
    g_give_region[1].hi = (uintptr_t)arena + sizeof arena;
    fail_move = fail_anon = fail_file = 1;
    run();  // the guest range could not be restored, preserve the only file copy
    assert(!punched && !g_fb.n && !g_fb.reserved);
    fail_anon = 0;
    run();  // anonymous recovery succeeded
    assert(punched == 1 && !g_fb.n && arena[VKFB_PG] == 0xac);
    fail_anon = 1;
    fail_file = 0;
    run();  // staging has been freed, direct file mapping succeeds
    assert(g_fb.n == 1 && !g_fb.reserved && !punched);
    reclaimed = 0;
    // A release splits a different piece while the last slot is reserved.
    g_fb.cap = 2;
    g_fb.reserved = 1;
    vkfb_piece cut;
    uintptr_t lo = (uintptr_t)arena;
    uintptr_t end;
    assert(vkfb_take(&g_fb, lo + 1024, lo + 2048, 0, &cut, &end) == 1);
    assert(g_fb.n == 2 && g_fb.cap >= 3 && g_fb.p[1].off == 2048);
    free(g_fb.p);
    vkfb_run rr = {lo, lo + sizeof arena};
    uint64_t copied; int lost;
    lookup_error = EIO;  // extent lookup failed after the first page
    assert(vkfb_to_anon(1, 0, lo, sizeof arena, &rr, 1, &copied, &lost) == -EIO);
    assert(!moves && !temp && arena[VKFB_PG] == 0xac);
    lookup_error = 0;
    assert(vkfb_to_anon(1, 0, lo, sizeof arena, &rr, 1, &copied, &lost) == -ENOMEM);
    assert(lost == 0 && !temp);  // direct mapping kept the range file-backed
    fail_file = 1;
    assert(vkfb_to_anon(1, 0, lo, sizeof arena, &rr, 1, &copied, &lost) == -ENOMEM);
    assert(lost < 0 && !temp);
    fail_move = fail_anon = fail_file = 0;  // valid trailing hole
    memset(arena + VKFB_PG, 0, VKFB_PG);
    assert(!vkfb_to_anon(1, 0, lo, sizeof arena, &rr, 1, &copied, &lost));
    assert(moves == 1 && !temp && copied == VKFB_PG);
    for (int i = 0; i < sizeof arena; i++) assert(arena[i] == (i < VKFB_PG ? 0xac : 0));

    // The old file has a hole in page two. A release under pressure must
    // forget both pages before the guest reuses the same addresses.
    g_fb = (vkfb_tab){0};
    assert(vkfb_tab_add(&g_fb, lo, lo + sizeof arena, 0));
    deny_malloc = table_fail = 1;
    fb_gone(lo, lo + sizeof arena, 0);
    deny_malloc = table_fail = 0;
    memset(arena, 0x73, sizeof arena);
    fb_gone(lo, lo + sizeof arena, 1);
    assert(arena[VKFB_PG] == 0x73);
    assert(g_fb.n == 0 && !g_pl && !g_fbmu);

    // A partial restore needs room for two live ends and the rollback entry.
    assert(vkfb_tab_add(&g_fb, lo, lo + 3 * VKFB_PG, 0));
    g_fb.cap = 2;
    table_fail = 1;
    fb_gone(lo + VKFB_PG, lo + 2 * VKFB_PG, 1);
    assert(g_fb.n == 1 && !g_fb.reserved && g_fb.p[0].hi == lo + 3 * VKFB_PG);
    assert(g_fbs.back_fails == 1);
    // An irreversible release must remove the middle even during allocation failure.
    g_fb.reserved = 1;
    assert(vkfb_take(&g_fb, lo + VKFB_PG, lo + 2 * VKFB_PG, 0, &cut, &end) == 1);
    assert(g_fb.n == 1 && g_fb.reserved == 1 && g_fb.p[0].hi == lo + VKFB_PG);
    assert(cut.off == VKFB_PG && cut.hi == lo + 2 * VKFB_PG && end == lo + 3 * VKFB_PG);
    assert(!vkfb_overlaps(&g_fb, lo + VKFB_PG, lo + 2 * VKFB_PG));
    assert(vkfb_overlaps(&g_fb, lo + 2 * VKFB_PG, lo + 3 * VKFB_PG));
    assert(!vkfb_overlaps(&g_fb, lo + 3 * VKFB_PG, lo + 4 * VKFB_PG));
    g_fb.reserved = 0;
    // Restore failed after detaching. Leave the file entry for the next release.
    lookup_error = EIO;
    fail_move = fail_anon = 1;
    fb_gone(lo, lo + VKFB_PG, 1);
    assert(g_fb.n == 1 && !g_fb.reserved && g_fb.p[0].lo == lo && g_fb.p[0].off == 0);
    assert(g_fbs.back_fails == 2 && !g_pl && !g_fbmu && !temp);
    fb_gone(lo, lo + VKFB_PG, 0);
    assert(!g_fb.n && !g_fb.reserved);
    // A placement can span more than the former fixed list of 16 pieces.
    table_fail = 0;
    for (int i = 0; i < 24; i++) assert(vkfb_tab_add(&g_fb, lo+i*VKFB_PG, lo+(i+1)*VKFB_PG, i*VKFB_PG));
    punched = 0;
    deny_malloc = table_fail = 1;
    fb_placed(lo, lo + 24 * VKFB_PG);
    assert(!g_fb.n && punched == 24 && !g_fbmu);
    for (int i = 0; i < 24; i++) assert(vkfb_noted(&g_fb_notes, lo+i*VKFB_PG, lo+(i+1)*VKFB_PG));   // each is left alone from now on
    assert(!vkfb_noted(&g_fb_notes, lo, lo + 2 * VKFB_PG));

    // A single move can feed successive placements. A release in between
    // must not count as a placement, even if a new pool reuses the address.
    deny_malloc = table_fail = fail_move = fail_anon = fail_file = lookup_error = 0;
    uintptr_t mid = lo + VKFB_PG, hi = lo + sizeof arena;
    g_fb_notes = (vkfb_notes){0};
    run();
    assert(g_fb.n == 1);
    fb_placed(lo, mid);
    assert(!vkfb_noted(&g_fb_notes, lo, hi));
    fb_gone(mid, hi, 0);
    run();
    fb_placed(mid, hi);
    fb_gone(lo, mid, 0);
    assert(!g_fb.n && !vkfb_noted(&g_fb_notes, lo, hi));
    run();
    fb_placed(lo, mid);
    fb_gone(lo, mid, 0);
    fb_placed(mid, hi);
    assert(!g_fb.n && !vkfb_noted(&g_fb_notes, lo, hi));
    run();
    fb_placed(lo, mid);
    assert(!vkfb_noted(&g_fb_notes, lo, hi));
    fb_placed(mid, hi);
    assert(!g_fb.n && vkfb_noted(&g_fb_notes, lo, hi));
    // An anonymous reuse has no file pieces. Only keep skipping the move
    // if the replacement pool also went to the GPU in full.
    finish(lo, hi, 2, 1, hi-lo, 0);  // no bitmap
    assert(vkfb_noted(&g_fb_notes, lo, hi));
    finish(lo, hi, 2, 0, mid-lo, 1);  // finished by a whole placement
    assert(vkfb_noted(&g_fb_notes, lo, hi));
    finish(lo, hi, 2, 1, mid-lo, 3);  // one granule borrowed from another pool
    assert(vkfb_noted(&g_fb_notes, lo, hi));
    finish(lo, hi, 1, 1, mid-lo, 1);  // used only the prefix
    assert(!vkfb_noted(&g_fb_notes, lo, hi));
    run();
    fb_placed(lo, hi);
    assert(vkfb_noted(&g_fb_notes, lo, hi));
    finish(lo, hi, 0, 1, 0, 0);
    assert(!vkfb_noted(&g_fb_notes, lo, hi));
    // Finalizing another pool must not clear a collision in the table.
    uintptr_t delta = VKFB_PG;
    while (vkfb_note_at(lo+delta, hi+delta) != vkfb_note_at(lo, hi)) {
        delta += VKFB_PG;
        assert(delta <= 65536ull * VKFB_PG);
    }
    vkfb_note(&g_fb_notes, lo+delta, hi+delta);
    finish(lo, hi, 0, 1, 0, 0);
    assert(vkfb_noted(&g_fb_notes, lo+delta, hi+delta));
    assert(!g_pl && !g_fbmu && !temp && !held);
    free(g_fb.p);

    // Repeated area load. The 16, 32 and 123.6 MiB pieces must all belong
    // to this move. A hole or a different file extent must keep it eligible.
    const uintptr_t base = 0x509fc5f000, size = 0xab9e000;
    const uint64_t off = 0x100000000ull;
    g_fb_notes = (vkfb_notes){0};
    vkfb_moved(&g_fb_notes, base, base + size, off);
    vkfb_placed(&g_fb_notes, base, base+0x1000000, off);
    vkfb_placed(&g_fb_notes, base+0x3000000, base+size, off+0x3000000);
    assert(!vkfb_noted(&g_fb_notes, base, base+size));
    vkfb_placed(&g_fb_notes, base+0x1000000, base+0x3000000, off+0x1000000);
    vkfb_placed(&g_fb_notes, base+0x3000000, base+size, off+0x4000000);
    assert(!vkfb_noted(&g_fb_notes, base, base+size));
    vkfb_placed(&g_fb_notes, base+0x3000000, base+size, off+0x3000000);
    assert(vkfb_noted(&g_fb_notes, base, base+size));
    assert(!vkfb_noted(&g_fb_notes, base, base+size-VKFB_PG));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src_file = Path(tmp) / "fileback.c"
            src_file.write_text(code)
            exe = src_file.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-fsanitize=address,undefined", "-Werror",
                            str(src_file), "-o", exe], check=True)
            subprocess.run([exe], check=True, timeout=10)
