"""vka_tex.c upload_mt and upload_: every level and layer of an array texture reaches the image with its own texels, in few copy regions (vka_uprun.h)."""
import pathlib, subprocess, tempfile, unittest
from tools.parts import whole
INCLUDES = [f'-I{pathlib.Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

DM = pathlib.Path(__file__).resolve().parents[2]
TEX = whole(DM / 'runtime/vulkan/vka_tex.c')

def function(start):
    a = TEX.index(start)
    return TEX[a:TEX.index("\n}\n", a) + 3]

HEAD = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vulkan/vka_uprun.h"
#include "vulkan/vka_hwm.h"
#define VKA_ENV(n, d) (!strcmp(n, "DM_VK_UPLOAD_MT") ? mt : (d))
#define VRED_ONCE(...) ((void)0)
#define VLOG(...) ((void)0)
#define VLOGQ(...) ((void)0)
#define UPMT_SMALL (4u << 20)
#define STAGE_BYTES (VKHW_LOAD_BATCH_MB << 20)
static int defer;
static size_t pending, capacity;
static uint64_t vka_scratch_bytes(uint32_t *blocks) { (void)blocks; return pending + capacity; }
static int vka_scr_up, loading, lose, resume, no_room, parallel, render_pass;
static unsigned batches, dispatches;
static size_t peak, copied;
static int vka_load_staging(void) { return loading; }
static int vka_rp_is_open(void) { return render_pass; }
enum { NVN_TEXTURE_FLAGS_LINEAR = 1, NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET = 2, NVN_TEXTURE_TARGET_3D = 2 };
typedef struct { int target, flags, format; uint32_t width, height, stride; } nvn_texdesc;
typedef struct { uint32_t bw, bh, bpb, kind; } vka_fmt;
typedef struct { nvn_texdesc d; const uint8_t *mem; uint64_t serial; struct { size_t size; } L; } tex_t;
typedef struct { nvn_texdesc d; vka_fmt f; uint32_t w, h, depth, levels, layers, base; int is_video, vpool, vbind, mip_pgen; VkImageAspectFlags aspect; VkImage img; uint64_t serial; } vka_img;
typedef struct { VkBuffer buf; uint8_t *ptr; VkDeviceSize off; } vka_span;
typedef struct up_part { const nvn_texdesc *d; const uint8_t *src; uint8_t *dst; size_t pitch; uint32_t lv, ly, y0, y1; _Atomic int *bad; } up_part;
typedef struct { nvn_texdesc d; up_part *p; uint32_t n; } up_job;
static up_job *g_up_job; static int mt, vka_grid_enabled, bad_layer = -1;
static uint8_t *stage; static size_t used; static unsigned copies;
static uint8_t seen[16][1024]; static vka_img *cur;
static int vka_nan_on(void) { return 0; }
static int mem_any(const void *p, size_t n) { (void)p; (void)n; return 1; }
static void first_read(void) {}
static void up_job_queue(up_job *j) { (void)j; }
static void grid_upload(vka_img *i, const uint8_t *p, size_t n) { (void)i; (void)p; (void)n; }
static int upload_sparse_parts(vka_img *i, VkCommandBuffer c, int a, int b, int d, int e) { (void)i; (void)c; (void)a; (void)b; (void)d; (void)e; return 0; }
static VkCommandBuffer vka_up_next(VkCommandBuffer cb, VkDeviceSize next) {
    if (!loading || !vka_scr_up || (used < STAGE_BYTES && used + next <= STAGE_BYTES)) return cb;
    assert(!render_pass);
    assert(cb == (VkCommandBuffer)(uintptr_t)(1 + batches));
    if (defer) pending += capacity;   // no fence has passed yet
    else memset(stage, 0xa5, used);   // immediately recycle and poison the old spans
    used = capacity = 0; batches++;
    if (resume) vka_scr_up = 0;   // a failed batch restart continues on the replay buffer
    return lose ? VK_NULL_HANDLE : (VkCommandBuffer)(uintptr_t)(1 + batches);
}
static VkCommandBuffer vka_up_point(VkCommandBuffer cb) { return vka_up_next(cb, 0); }
static int vka_scratch(VkDeviceSize n, VkDeviceSize al, vka_span *s) {
    if (no_room && batches) return 0;
    used = (used + al - 1) / al * al;
    if (defer && !used) capacity = vkhw_block_bytes(1, 1, n);
    if (defer) assert(used + n <= capacity);
    *s = (vka_span){(VkBuffer)1, stage + pending + used, used};
    used += n; assert(pending + used <= 256u << 20);
    if (used > peak) peak = used;
    return 1;
}
static uint8_t mark(uint32_t lv, uint32_t ly, uint32_t y) { return (uint8_t)(1 + lv * 41 + ly * 7 + y * 3); }
static int nvn_deswizzle_block_rows(const nvn_texdesc *d, uint32_t lv) { (void)d; uint32_t h = cur->h >> lv ? cur->h >> lv : 1; return (int)((h + cur->f.bh - 1) / cur->f.bh); }
static int nvn_deswizzle_rows(const nvn_texdesc *d, uint32_t lv, uint32_t ly, const uint8_t *src, uint8_t *dst, size_t pitch, uint32_t y0, uint32_t y1) {
    (void)src; if ((int)ly == bad_layer) return 1;
    for (uint32_t y = y0; y < y1; y++) memset(dst + y * pitch, mark(lv, ly, y), pitch);
    return 0;
}
static int nvn_deswizzle(const nvn_texdesc *d, uint32_t lv, uint32_t ly, const uint8_t *src, uint8_t *dst, size_t pitch) { return nvn_deswizzle_rows(d, lv, ly, src, dst, pitch, 0, (uint32_t)nvn_deswizzle_block_rows(d, lv)); }
static int up_parallel(up_part *p, uint32_t n, uint64_t total, int *fail) {
    if (!parallel) return 0;
    assert(n && total && total <= used);
    dispatches++;
    while (n) {
        up_part *q = &p[--n];
        if (nvn_deswizzle_rows(q->d, q->lv, q->ly, q->src, q->dst, q->pitch, q->y0, q->y1))
            *q->bad = *fail = 1;
    }
    return 1;
}
static void copy(VkCommandBuffer cb, VkBuffer b, VkImage im, VkImageLayout l, uint32_t n, const VkBufferImageCopy *c) {
    (void)b; (void)im; (void)l; assert(n == 1); copies++;
    assert(cb == (VkCommandBuffer)(uintptr_t)(1 + batches));
    size_t row = c->bufferRowLength / cur->f.bw * cur->f.bpb, rows = c->bufferImageHeight / cur->f.bh;
    copied += row * rows * c->imageSubresource.layerCount;
    uint32_t lv = c->imageSubresource.mipLevel, w = cur->w >> lv ? cur->w >> lv : 1;
    assert(!(c->bufferOffset % 16) && c->imageExtent.width == w && row == (w + cur->f.bw - 1) / cur->f.bw * cur->f.bpb);
    for (uint32_t k = 0; k < c->imageSubresource.layerCount; k++) {
        uint32_t ly = c->imageSubresource.baseArrayLayer + k; assert(ly < cur->layers); seen[lv][ly]++;
        for (size_t y = 0; y < rows; y++) for (size_t x = 0; x < row; x += row - 1 ? row - 1 : 1) assert(stage[pending + c->bufferOffset + (k * rows + y) * row + x] == mark(lv, ly, (uint32_t)y));
    }
}
static struct { void (*vkCmdCopyBufferToImage)(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout, uint32_t, const VkBufferImageCopy *); } vk = {copy};
static int upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes);
"""
MAIN = r"""
static unsigned run(uint32_t w, uint32_t layers, uint32_t levels, vka_fmt f, int threads, int want) {
    vka_img im = {.f = f, .w = w, .h = w, .depth = 1, .levels = levels, .layers = layers, .aspect = 1, .mip_pgen = 1}; tex_t t = {.mem = stage};
    cur = &im; mt = threads; used = copies = 0; memset(seen, 0, sizeof seen); uint64_t nb = 0;
    pending = capacity = copied = peak = batches = dispatches = 0;
    assert(upload_(&im, &t, (VkCommandBuffer)1, &nb) == want);
    if (want) for (uint32_t lv = 0; lv < levels; lv++) for (uint32_t ly = 0; ly < layers; ly++) assert(seen[lv][ly] == 1);
    assert(nb == copied);
    assert(!!im.mip_pgen == want);
    return copies;
}
int main(void) {
    stage = malloc(256u << 20); assert(stage);
    vka_fmt bc = {4, 4, 16, 0}, rgba = {1, 1, 4, 0}, r8 = {1, 1, 1, 0};
    for (int threads = 0; threads <= 3; threads += 3) {
        assert(run(256, 448, 9, bc, threads, 1) <= 17);    // 4,032 one layer at a time
        assert(run(64, 300, 7, rgba, threads, 1) <= 8);
        assert(run(33, 5, 6, r8, threads, 1) == 6);
        assert(run(2048, 1, 12, bc, threads, 1) == 12 && run(2048, 6, 1, bc, threads, 1) == 6);
        bad_layer = 3; run(256, 8, 9, bc, threads, 0); if (threads) assert(seen[0][2] == 1 && !seen[0][3] && !seen[1][0]); bad_layer = -1;
    }
    // 90 layers with 11 levels. Reuse the same staging bytes on each submitted batch.
    vka_fmt astc = {8, 8, 16, 0};
    vka_scr_up = 1;
    unsigned regions = run(1365, 90, 11, astc, 3, 1);
    assert(copied == 56365920 && peak == copied && batches == 0);
    loading = 1;
    for (parallel = 0; parallel <= 1; parallel++) {
        assert(run(1365, 90, 11, astc, 3, 1) == regions);
        assert(copied == 56365920 && batches == 3 && peak <= STAGE_BYTES);
        if (parallel) assert(dispatches == batches + 1);
    }
    parallel = 1;
    // Each new command buffer must start a fresh block while every earlier fence
    // is pending. Even then the large array should fit in four ordinary blocks.
    defer = 1;
    assert(run(1365, 90, 11, astc, 3, 1) == regions && batches == 3);
    assert(copied == 56365920 && vka_scratch_bytes(NULL) <= 4 * STAGE_BYTES);
    defer = 0;
    render_pass = 1; assert(run(1365, 90, 11, astc, 3, 1) == regions && !batches);
    render_pass = 0;
    // Once the first batch is sent, never restart at layer zero after an error.
    bad_layer = 45; run(1365, 90, 11, astc, 3, 0); bad_layer = -1;
    assert(copied == 45 * 467856 && batches == 1 && !seen[0][45] && !seen[1][0]);
    lose = 1; run(1365, 90, 11, astc, 3, 0); lose = 0;
    assert(batches == 1 && copied == 32 * 467856);
    no_room = 1; run(1365, 90, 11, astc, 3, 0); no_room = 0;
    assert(batches == 1 && copied == 32 * 467856);
    resume = 1; assert(run(1365, 90, 11, astc, 3, 1) == regions);
    assert(batches == 1 && copied == 56365920 && !vka_scr_up);
    assert(run(1365, 90, 11, astc, 3, 1) == regions && !batches && peak == copied);
    puts("ok"); return 0;
}
"""

class LayerUpload(unittest.TestCase):
    def test_all_layers_in_few_regions(self):
        groups = TEX[TEX.index("typedef struct up_piece {"):TEX.index("void vka_tex_first_stats(")]
        code = HEAD + groups + function("static int upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {") + MAIN
        with tempfile.TemporaryDirectory() as d:
            c, exe = pathlib.Path(d, "t.c"), pathlib.Path(d, "t")
            c.write_text(code)
            subprocess.run(["clang", "-O1", "-g", "-w", "-fsanitize=address,undefined", *INCLUDES, f"-I{DM}/third_party/vulkan-headers/include", f"-I{DM}/runtime/vulkan", str(c), "-o", str(exe)], check=True)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("ok", result.stdout)

if __name__ == "__main__":
    unittest.main()
