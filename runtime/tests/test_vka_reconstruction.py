"""Check reconstruction size arithmetic and work image ownership during resize."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


DM = Path(__file__).resolve().parents[2]


class Reconstruction(unittest.TestCase):
    def run_fixture(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "resize"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-fsanitize=address,undefined",
                            *INCLUDES, "-I", DM / "third_party/vulkan-headers/include",
                            "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)

    def test_output_rounding(self):
        source = whole(DM / 'runtime/nvn/hle_nvn.c')
        start = source.index("static inline int dlss_ceil_div(")
        code = "#include <assert.h>\n#include <limits.h>\n#include <stdint.h>\n#include <stddef.h>\n"
        code += source[start:source.index("}", start) + 1]
        self.run_fixture(code + r"""
int main(void) {
    const int widths[] = {1, 2, 3, 65, 1921, INT_MAX-1, INT_MAX};
    for (int d=1; d<=3; ++d) {
        for (size_t i=0; i<sizeof widths / sizeof *widths; ++i) {
            int w=widths[i];
            assert(dlss_ceil_div(w,d) == w/d + (w%d != 0));
        }
    }
}
""")

    def test_unmet_dlss_flags_are_told(self):
        source = whole(DM / 'runtime/nvn/hle_nvn.c')
        start = source.index("static const char *dlss_unmet(")
        code = "#include <assert.h>\n#include <stdint.h>\n#include <stddef.h>\n" + source[start:source.index("\n}", start) + 2]
        self.run_fixture(code + r"""
int main(void) {
    const uint32_t met[] = {0, 8, 0x48, 0x42, 0xa, 0x4a, 2, 3, 0x6b};   // Red Dead Redemption's, PRAGMATA's, Fire Emblem Fortune's Weave's
    for (size_t i = 0; i < sizeof met / sizeof *met; ++i) assert(!dlss_unmet(met[i]));
    const uint32_t unmet[] = {4, 6, 0x46, 0x12, 0x82, 0x80};
    for (size_t i = 0; i < sizeof unmet / sizeof *unmet; ++i) assert(dlss_unmet(unmet[i]));
}
""")

    def test_resize_transaction(self):
        source = (DM / 'runtime/vulkan/vka_dlss.c').read_text()
        start = source.index("typedef struct { wimg *image;")
        slots = source[start:source.index("// The scaling copy", start)]
        code = r"""
#include <assert.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

typedef struct { VkImage img; uint32_t w, h; } wimg;
static struct {
    wimg t, e, r, ycc, mda[2], mdc, luma[2], h[2];
    VkExtent3D work_limit;
} D;
static struct { VkPhysicalDevice pd; VkPhysicalDeviceProperties props; } V;
static int attempts, fail, live, clears, retired, reject_copy;
static uintptr_t id;
static VkResult wimg_new(wimg *out, uint32_t w, uint32_t h) {
    *out = (wimg){(VkImage)++id, w, h};
    live++;
    return ++attempts == fail ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
static void wimg_destroy(wimg *w) { if (w->img) live--; }
static void wimg_retire(void *data) {
    for (wimg *p=data; p->img; ++p) { wimg_destroy(p); retired++; }
}
static int vka_after_copy(uint64_t f, void (*fn)(void *), void *p, size_t n) {
    if (reject_copy) return 0;
    assert(n >= 2*sizeof(wimg) && !((wimg *)p)[n/sizeof(wimg)-1].img);
    fn(p);
    return 1;
}
#define vka_fence_use() 1
#define VRED_ONCE(...) ((void)0)
#define vka_img_barrier(...) ((void)0)
enum { WORK_USAGE = VK_IMAGE_USAGE_STORAGE_BIT };
static void clear(VkCommandBuffer cb, VkImage img, VkImageLayout layout, const VkClearColorValue *value,
                  uint32_t n, const VkImageSubresourceRange *range) {
    assert(img && n == 1 && layout == VK_IMAGE_LAYOUT_GENERAL);
    clears++;
}
static struct {
    PFN_vkGetPhysicalDeviceImageFormatProperties vkGetPhysicalDeviceImageFormatProperties;
    PFN_vkCmdClearColorImage vkCmdClearColorImage;
} vk = {.vkCmdClearColorImage = clear};
"""
        code += slots
        code += r"""
int main(void) {
    D.work_limit = (VkExtent3D){4096,4096,1};
    V.props.limits.maxComputeWorkGroupCount[0] = 512;
    V.props.limits.maxComputeWorkGroupCount[1] = 512;
    assert(work_get(0, gsr_work, 33,19,65,37) == 2);
    assert(live == 10 && clears == 10);
    unsigned char before[sizeof D];
    memcpy(before, &D, sizeof D);
    for (int i=1; i<=11; ++i) {
        fail=i;
        attempts=0;
        reject_copy=(i==11);
        assert(!work_get(0, gsr_work, 961,541,1921,1081));
        assert(attempts == (reject_copy ? 10 : i));
        assert(live == 10 && clears == 10 && !retired);
        assert(!memcmp(before, &D, sizeof D));
    }
    fail=reject_copy=attempts=0;
    assert(work_get(0, gsr_work, 33,19,65,37) == 1 && attempts == 0);
    assert(!work_get(0, gsr_work, 33,19,4097,37) && attempts == 0);
    assert(work_get(0, gsr_work, 33,19,67,39) == 2 && attempts == 4);
    assert(work_get(0, gsr_work, 22,13,67,39) == 2 && attempts == 10);
    assert(live == 10 && clears == 20 && retired == 10);
    assert(work_get(0, fsr_work, 22,13,67,39) == 1 && attempts == 11);
    assert(live == 11 && clears == 21 && retired == 10);
}
"""
        self.run_fixture(code)


if __name__ == "__main__":
    unittest.main()
