"""vka_tex.c upload_mt and upload_: every level and layer of an array texture reaches the image with its own texels, in few copy regions (vka_uprun.h)."""
import pathlib, subprocess, tempfile, unittest

DM = pathlib.Path(__file__).resolve().parents[2]
TEX = (DM / "gfx/vk_android/vka_tex.c").read_text()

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
#include "vka_uprun.h"
#define VKA_ENV(n, d) (!strcmp(n, "DM_VK_UPLOAD_MT") ? mt : (d))
#define VRED_ONCE(...) ((void)0)
#define VLOG(...) ((void)0)
#define VLOGQ(...) ((void)0)
#define UPMT_SMALL (4u << 20)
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
static int vka_deswz_upload(vka_img *i, const tex_t *t, VkCommandBuffer c, uint64_t *n) { (void)i; (void)t; (void)c; (void)n; return 0; }
static VkCommandBuffer vka_up_point(VkCommandBuffer cb) { return cb; }
static int vka_scratch(VkDeviceSize n, VkDeviceSize al, vka_span *s) { used = (used + al - 1) / al * al; *s = (vka_span){(VkBuffer)1, stage + used, used}; used += n; assert(used <= 256u << 20); return 1; }
static uint8_t mark(uint32_t lv, uint32_t ly, uint32_t y) { return (uint8_t)(1 + lv * 41 + ly * 7 + y * 3); }
static int nvn_deswizzle_block_rows(const nvn_texdesc *d, uint32_t lv) { (void)d; uint32_t h = cur->h >> lv ? cur->h >> lv : 1; return (int)((h + cur->f.bh - 1) / cur->f.bh); }
static int nvn_deswizzle_rows(const nvn_texdesc *d, uint32_t lv, uint32_t ly, const uint8_t *src, uint8_t *dst, size_t pitch, uint32_t y0, uint32_t y1) {
    (void)src; if ((int)ly == bad_layer) return 1;
    for (uint32_t y = y0; y < y1; y++) memset(dst + y * pitch, mark(lv, ly, y), pitch);
    return 0;
}
static int nvn_deswizzle(const nvn_texdesc *d, uint32_t lv, uint32_t ly, const uint8_t *src, uint8_t *dst, size_t pitch) { return nvn_deswizzle_rows(d, lv, ly, src, dst, pitch, 0, (uint32_t)nvn_deswizzle_block_rows(d, lv)); }
static int up_parallel(up_part *p, uint32_t n, uint64_t total, int *fail) { (void)p; (void)n; (void)total; (void)fail; return 0; }
static void copy(VkCommandBuffer cb, VkBuffer b, VkImage im, VkImageLayout l, uint32_t n, const VkBufferImageCopy *c) {
    (void)cb; (void)b; (void)im; (void)l; assert(n == 1); copies++;
    size_t row = c->bufferRowLength / cur->f.bw * cur->f.bpb, rows = c->bufferImageHeight / cur->f.bh;
    uint32_t lv = c->imageSubresource.mipLevel, w = cur->w >> lv ? cur->w >> lv : 1;
    assert(!(c->bufferOffset % 16) && c->imageExtent.width == w && row == (w + cur->f.bw - 1) / cur->f.bw * cur->f.bpb);
    for (uint32_t k = 0; k < c->imageSubresource.layerCount; k++) {
        uint32_t ly = c->imageSubresource.baseArrayLayer + k; assert(ly < cur->layers); seen[lv][ly]++;
        for (size_t y = 0; y < rows; y++) for (size_t x = 0; x < row; x += row - 1 ? row - 1 : 1) assert(stage[c->bufferOffset + (k * rows + y) * row + x] == mark(lv, ly, (uint32_t)y));
    }
}
static struct { void (*vkCmdCopyBufferToImage)(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout, uint32_t, const VkBufferImageCopy *); } vk = {copy};
static int upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes);
"""
MAIN = r"""
static unsigned run(uint32_t w, uint32_t layers, uint32_t levels, vka_fmt f, int threads, int want) {
    vka_img im = {.f = f, .w = w, .h = w, .depth = 1, .levels = levels, .layers = layers, .aspect = 1, .mip_pgen = 1}; tex_t t = {.mem = stage};
    cur = &im; mt = threads; used = copies = 0; memset(seen, 0, sizeof seen); uint64_t nb = 0;
    assert(upload_(&im, &t, (VkCommandBuffer)1, &nb) == want);
    if (want) for (uint32_t lv = 0; lv < levels; lv++) for (uint32_t ly = 0; ly < layers; ly++) assert(seen[lv][ly] == 1);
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
    puts("ok"); return 0;
}
"""

class LayerUpload(unittest.TestCase):
    def test_all_layers_in_few_regions(self):
        code = HEAD + function("static int upload_mt(vka_img *im") + function("static int upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {") + MAIN
        with tempfile.TemporaryDirectory() as d:
            c, exe = pathlib.Path(d, "t.c"), pathlib.Path(d, "t")
            c.write_text(code)
            subprocess.run(["clang", "-O1", "-g", "-w", "-fsanitize=address,undefined", f"-I{DM}/third_party/vulkan-headers/include", f"-I{DM}/gfx/vk_android", str(c), "-o", str(exe)], check=True)
            self.assertIn("ok", subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout)

if __name__ == "__main__":
    unittest.main()
