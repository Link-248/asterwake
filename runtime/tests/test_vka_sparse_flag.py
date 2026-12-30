"""Textures with the SPARSE flag outside a virtual pool follow what the CPU writes, like any other."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.parts import whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

GFX = Path(__file__).resolve().parents[1]


def source():
    s = whole(GFX / 'vulkan/vka_tex.c')
    start = s.index('static int cpu_storage(')
    stop = s.index('// Whether a new image starts with no content', start)
    return TYPES + s[start:stop] + TEST


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class SparseFlag(unittest.TestCase):
    def test_streamed_texture_is_tracked(self):
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / 'sparse.c'
            f.write_text(source())
            subprocess.run(['cc', '-std=gnu11', '-w', *INCLUDES, '-I', str(GFX / 'gpu'), str(f), '-o', 'sparse'], cwd=tmp, check=True)
            subprocess.run(['./sparse'], cwd=tmp, check=True)


TYPES = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "gpu/nvn.h"
enum { ST_ZERO, ST_FILL, ST_TRACK, ST_SPARSE };
typedef struct { unsigned flags, target, samples, levels, width, height, depth, format; int pkg_layout; } nvn_texdesc;
typedef struct { nvn_texdesc d; const uint8_t *mem; const void *pool; struct { uint64_t size; int tileH, tileD; } L; int has_layout; uint64_t serial; } tex_t;
typedef struct { int kind, bpb, bw; } vka_fmt;
#define VKTL_PARK_ONCE_MAX 65536
#define VKA_ENV(name, d) (d)
#define LOG_ON(x) 0
#define VLOG(...) ((void)0)
#define VLOGQ(...) ((void)0)
#define DM_GAME_TEX_DIRTY_UPLOAD 0
#define vka_nvn2() 0
static unsigned pool_flags; static int pool_sparse_, filled;
static int nvn_pool_live(const void *p, unsigned *pf, int *sp) { *pf = pool_flags; *sp = pool_sparse_; return 1; }
static int sparse_sampled(const tex_t *t, const vka_fmt *f) { return 1; }
static int compressed(const vka_fmt *f) { return f->bw > 1; }
static int dm_codec_is_video_mem(const void *p, uint64_t n, void *o) { return 0; }
static int mem_any_mapped(const uint8_t *c, const tex_t *t) { return filled; }
static int nvn2_sampled_content(const tex_t *t, const vka_fmt *f, unsigned pf, int s) { return 0; }
static int gpu_image_over(const uint8_t *m) { return 0; }
static uint64_t gpu_drawn_over(const uint8_t *m, uint64_t n, const void *x) { return 0; }
static int nvn_flushed(const void *p, uint64_t n) { return 0; }
static const void *nvn_dirty_span(const void *p, uint64_t n) { return p; }
"""

TEST = r"""
int main(void) {
    static uint8_t mem[64]; static int pool; vka_fmt astc = {.kind = 0, .bpb = 16, .bw = 4};
    tex_t t = {.d = {.flags = NVN_TEXTURE_FLAGS_SPARSE, .target = NVN_TEXTURE_TARGET_2D, .levels = 9, .width = 256, .height = 256}, .mem = mem, .pool = &pool, .L = {.size = 64}};
    pool_flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    for (filled = 0; filled < 2; filled++) assert(storage_mode(&t, mem, &astc, 0, 1) == ST_TRACK);   // written before its first draw or only after it
    pool_flags |= NVN_MEMORY_POOL_FLAGS_VIRTUAL; filled = 1;
    assert(storage_mode(&t, mem, &astc, 0, 1) != ST_TRACK);   // its pages lie elsewhere
    pool_sparse_ = 1; assert(storage_mode(&t, mem, &astc, 0, 1) == ST_SPARSE);
    return 0;
}
"""


if __name__ == '__main__':
    unittest.main()
