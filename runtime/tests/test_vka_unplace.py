"""Count writes into the fresh guest map when a pool is returned synchronously."""
import subprocess
import tempfile
import unittest
from pathlib import Path

from tools.parts import take

ROOT = Path(__file__).resolve().parents[2]
VKA = ROOT / "runtime/vulkan"


class Unplace(unittest.TestCase):
    def test_returned_pages(self):
        header = (VKA / "vka_giveback.h").read_text()
        code = r"""
#include "vulkan/vka_fbcopy.h"
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { MAXRUN = 4, VK_WHOLE_SIZE = 0 };
typedef struct { uintptr_t lo, hi; int prot; } prun;
typedef struct { uintptr_t lo, hi; int fd_alias, mem, head, join_fd; } seg_t;
static struct { int dev; } V;
static struct { int (*vkMapMemory)(int,int,int,int,int,void **); void (*vkUnmapMemory)(int,int); } vk;
static _Atomic uint32_t vka_seg_gen;
static int saver, force_sparse, split, retired, fail_bitmap, permissions;
static size_t written, writes, length;
static uint8_t *guest;
#define VKA_ENV(key,d) (!strcmp(key, "DM_VK_RAM_SAVER") ? saver : !strcmp(key, "DM_VK_UNPLACE_SPARSE") ? force_sparse : (d))
#define mono_ns() 0
#define VRED_ONCE(...) abort()
#define VRED(...) abort()
#define VLOGQ(...) ((void)0)
#define VLOG(...) ((void)0)
#define prot_warm(a,b) ((void)0)
#define nvn_dirty_give_hold(p,n) 1
#define nvn_dirty_give_unhold(u) ((void)0)
#define prot_runs_text(a,b,p,m) 0
#define prot_known(p,n,a,b) 1
#define swap_begin(a,b) ((void)0)
#define prot_readonly(p,n) ((void)0)
#define unmap_placed(m) ((void)0)
#define sw_hole_check(...) ((void)0)
#define sw_mprotect(a,n,p) (++permissions)
#define swap_end_ok(ok) assert(ok)
#define swap_end() ((void)0)
#define vka_mem_placed_bytes(p) 0
static int prot_runs(uintptr_t a, uintptr_t b, prun *p, int max) {
    if (!split) { *p = (prun){a, b, PROT_READ | PROT_WRITE}; return 1; }
    p[0] = (prun){a, a + 2*VKFB_PG, PROT_READ};
    p[1] = (prun){p[0].hi, a + 3*VKFB_PG, PROT_NONE};
    p[2] = (prun){p[1].hi, b, PROT_READ | PROT_WRITE};
    return 3;
}
static void unplace_free(const seg_t *s, int waited, uint64_t fence) {
    assert(!retired++ && waited && fence == 7);
}
static void *sw_mmap_fixed(uintptr_t a, size_t n) {
    assert((uint8_t *)a == guest && n == length);
    return memset(guest, 0, n);
}
static void *record(void *d, const void *s, size_t n) {
    if ((uintptr_t)d - (uintptr_t)guest < length) { written += n; writes++; }
    return memcpy(d, s, n);
}
#define memcpy record
#define calloc(n,s) (fail_bitmap ? NULL : calloc(n,s))
"""
        code += header[header.index("static inline size_t vkg_"):header.index("static inline void *vkg_publish")]
        code += take(VKA / "vka_mem.c", "unplace_after")
        code += r"""
#undef memcpy
#undef calloc
static void check(size_t pages, int dense, int alias) {
    length = pages * VKFB_PG;
    guest = calloc(1, length);
    assert(guest);
    size_t live = 0;
    for (size_t i = 0; i < pages; i++) {
        int data = dense == 1 || (dense == 2 && (i == 0 || i + 1 == pages || (i >= 62 && i < 193)));
        if (data || (split && i == 2)) guest[(i+1)*VKFB_PG-1] = 0x45;
        live += data && !(split && i == 2);
    }
    uint8_t *expected = malloc(length);
    memcpy(expected, guest, length);
    if (split) memset(expected + 2*VKFB_PG, 0, VKFB_PG);
    seg_t seg = {(uintptr_t)guest, (uintptr_t)guest + length, alias};
    written = writes = retired = permissions = 0;
    unplace_after(&seg, 7, 1, alias);
    assert(retired == 1 && permissions == 2*split);
    assert(!memcmp(expected, guest, length));
    assert(written == ((saver || force_sparse) && !fail_bitmap ? live * VKFB_PG : length));
    if (live == pages) assert(writes == 1);
    if (dense == 2 && pages == 257 && (saver || force_sparse)) assert(writes <= 7);
    free(expected);
    free(guest);
}
int main(void) {
    for (force_sparse = 0; force_sparse <= 1; force_sparse++)
        for (saver = 0; saver <= 2; saver++)
            for (split = 0; split <= 1; split++)
                for (int d = 0; d <= 2; d++) {
                    check(257, d, 0);
                    check(65, d, 1);
                }
    split = 1;
    saver = 1;
    for (force_sparse = 0; force_sparse <= 1; force_sparse++)
        for (fail_bitmap = 0; fail_bitmap <= 1; fail_bitmap++)
            check(8193, 2, 1);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "unplace"
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                            "-I", ROOT / "runtime", "-x", "c", "-", "-o", exe],
                           text=True, input=code, check=True)
            subprocess.run([exe], timeout=30, check=True)
