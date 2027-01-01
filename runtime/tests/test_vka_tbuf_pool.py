"""Buffer textures read through the texture pool (runtime/vulkan/vka_tbuf.c): which get an image in their slot, for how long, and how much is copied a submission."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
STUBS = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
typedef void *VkImageView; typedef void *VkCommandBuffer; typedef struct { int kind; } vka_fmt; typedef struct { int id; uint64_t bytes; vka_fmt f; } tb_t;
#define VK_NULL_HANDLE 0
#define DMSH_VK_DIM_UINT 128
#define DMSH_VK_DIM_SINT 64
#define VRED_ONCE(...) ((void)0)
#define VLOGQ(...) ((void)0)
static uint64_t frame = 1, sub = 1, copies; static int buffer[600]; static uint64_t size[600];
static uint64_t vka_frame(void) { return frame; }
static uint64_t vka_rp_sub(void) { return sub; }
static int tbuf_mode(void) { return 1; }
static int vka_tex_id_is_buffer(int id) { return buffer[id]; }
static int tb_of(int id, tb_t *t) { *t = (tb_t){id, size[id], {0}}; return 1; }
static void refreshed(int id);
static void vka_tbuf_refresh(int id, uint8_t dim, VkCommandBuffer cb) { (void)cb; assert(dim == 1); copies++; refreshed(id); }
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static _Atomic int g_pool_stale; static uint64_t done = 100;
typedef struct { int laid, dirty; uint64_t first, copied_sub, pool, asked; VkImageView v; } timg; static timg image[600];
static _Atomic uint64_t g_pool_gen = 1;
static int pool_bound(const timg *x) { return x->pool == g_pool_gen; }
static timg *img_find(const tb_t *t, int is2d) { assert(is2d); return &image[t->id]; }
static uint64_t vka_done(void) { return done; }

'''
MAIN = r'''
static void refreshed(int id) { image[id].laid = 1; image[id].dirty = 0; image[id].copied_sub = sub; image[id].v = (VkImageView)(uintptr_t)id; }
int main(void) {
    for (int i = 1; i < 600; i++) { buffer[i] = 1; size[i] = 1 << 10; }
    assert(!vka_tbuf_pool_view(5, 0, sub, 0) && !vka_tbuf_pool_id(0));            // nobody read it: the null view stays
    vka_tbuf_pool_read(5); vka_tbuf_pool_read(6); vka_tbuf_pool_read(5);
    assert(vka_tbuf_pool_id(0) == 5 && vka_tbuf_pool_id(1) == 6 && !vka_tbuf_pool_id(2));
    assert(vka_tbuf_pool_view(5, 0, sub, 0) == (VkImageView)5 && copies == 1);
    image[5].first = 105; assert(!vka_tbuf_pool_view(5, 0, sub, 0));   // a part recorded before the first copy can still run: it would read the image unfilled
    done = 104; sub++; assert(vka_tbuf_pool_view(5, 0, sub, 0));
    copies = 1; image[5].dirty = 1; vka_tbuf_pool_refresh(0); assert(copies == 1);        // no pool image was written
    g_pool_stale = 1; vka_tbuf_pool_refresh(0); assert(copies == 2 && !vka_tbuf_pool_stale());   // copied again before the next read, once
    g_pool_stale = 1; vka_tbuf_pool_refresh(0); assert(copies == 2); copies = 1;
    size[6] = POOL_BYTES; assert(!vka_tbuf_pool_view(6, 0, sub, 0) && copies == 1);   // over a submission's share
    sub++; assert(vka_tbuf_pool_view(6, 0, sub, 0) == (VkImageView)6);
    buffer[5] = 0; assert(vka_tbuf_pool_id(0) == 6 && !vka_tbuf_pool_id(1));  // registered for an ordinary texture since
    frame += POOL_IDLE; sub++; assert(vka_tbuf_pool_view(6, 0, sub, 0));
    frame++; sub++; assert(!vka_tbuf_pool_view(6, 0, sub, 0) && !vka_tbuf_pool_id(0));   // no longer read
    for (int i = 10; i < 10 + POOL_IDS + 3; i++) vka_tbuf_pool_read(i);
    assert(vka_tbuf_pool_id(POOL_IDS - 1) && !vka_tbuf_pool_id(POOL_IDS));
    puts("ok"); return 0;
}
'''


class BufferTexturesThroughThePool(unittest.TestCase):
    def test_slots(self):
        text = (ROOT / 'runtime/vulkan/vka_tbuf.c').read_text()
        part = text[text.index('// ---------- Buffer textures read through the pool'):]
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 't.c', Path(tmp) / 't'
            src.write_text(STUBS + part + MAIN)
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-o', exe, src], check=True)
            self.assertEqual(subprocess.run([exe], capture_output=True, text=True, check=True).stdout, 'ok\n')


if __name__ == '__main__':
    unittest.main()
