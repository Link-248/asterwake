"""A present whose submission the driver rejects (vka_present.c): the slot's reset fence is never waited for, the next present makes a new swapchain, and the acquire
semaphore that stayed signalled is replaced. The code is cut from the renderer and built with stand-ins. After 3decker-NX's test_vk_submit_safety (GPL-3.0-or-later)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[2] / 'runtime/vulkan/vka_present.c'

PRE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s (log \"%s\")\n", __LINE__, #x, g_log); exit(1); } } while (0)
#define VRED(...) ((void)0)
#define VRED_ONCE(...) ((void)0)
enum { VK_SUCCESS = 0, VK_TIMEOUT = 2, VK_TRUE = 1, VK_ERROR_DEVICE_LOST = -4, NFRAME = 3, MAXIMG = 8 };
#define VK_NULL_HANDLE 0
#define _Atomic
#define atomic_fetch_add(p, n) ((*(p) += (n)) - (n))
typedef int VkResult; typedef uintptr_t VkSemaphore, VkCommandBuffer, VkFence, VkSwapchainKHR, VkSurfaceKHR, VkImageView;
typedef struct { int refs, presented; } vka_img; typedef struct { int sType; } VkSemaphoreCreateInfo; enum { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
static char g_log[64]; static void note(char c) { size_t k = strlen(g_log); if (k < 60) { g_log[k] = c; g_log[k + 1] = 0; } }
static struct { int dev, inst; } V = {1, 1};
static struct { VkCommandBuffer cb; VkFence fence; VkSemaphore acq; vka_img *held; int submitted, stale_acq; } g_fr[NFRAME];
static VkSwapchainKHR g_swap = 5; static VkSurfaceKHR g_surf = 6; static VkSemaphore g_sdone[MAXIMG], next_sem = 100; static VkImageView g_sview[MAXIMG]; static uint32_t g_nimg;
static int g_hung, g_recreate, idle_ok = 1, wait_r, waits;
static int vka_hung(void) { return g_hung; }
static int vka_queue_idle(void) { note('i'); return idle_ok; }
static void fsr_free(unsigned k) {} static void vka_tex_drop(vka_img *i) { if (i) i->refs--; }
static void vka_device_lost(const char *w) { note('L'); g_hung = 1; }
static void d_sem(int d, VkSemaphore s, void *a) { if (s) note('a'); } static void d_view(int d, VkImageView v, void *a) {}
static void d_swap(int d, VkSwapchainKHR s, void *a) { note('w'); } static void d_surf(int d, VkSurfaceKHR s, void *a) { note('u'); }
static VkResult c_sem(int d, const VkSemaphoreCreateInfo *i, void *a, VkSemaphore *o) { *o = next_sem++; return 0; }
static VkResult wait_f(int d, uint32_t n, const VkFence *f, int all, uint64_t ns) { if (++waits > 5) { printf("waits for good\n"); exit(1); } return wait_r; }
static struct { void (*vkDestroySemaphore)(int, VkSemaphore, void *); void (*vkDestroyImageView)(int, VkImageView, void *); void (*vkDestroySwapchainKHR)(int, VkSwapchainKHR, void *);
    void (*vkDestroySurfaceKHR)(int, VkSurfaceKHR, void *); VkResult (*vkWaitForFences)(int, uint32_t, const VkFence *, int, uint64_t);
    VkResult (*vkCreateSemaphore)(int, const VkSemaphoreCreateInfo *, void *, VkSemaphore *); } vk = {d_sem, d_view, d_swap, d_surf, wait_f, c_sem};
"""

MAIN = r"""
static int slot(unsigned k, vka_img *im) {   // present_one up to its slot being free
@SLOT@
    return !vka_hung();
}
static int submitted(unsigned k, vka_img *im, VkResult r) {   // present_one after vkQueueSubmit returned r
@SENT@
    return 1;
}
int main(void) {
    vka_img im = {9}, held = {1};
    CHECK(slot(0, &im) && !waits && g_fr[0].acq == 100);              // the first use of a slot: nothing to wait for
    CHECK(submitted(0, &im, 0) && !g_recreate && g_fr[0].held == &im && im.presented == 1);
    CHECK(slot(0, &im) && waits == 1 && !im.presented);                                // on the queue: waited for
    g_fr[0].submitted = 0; waits = 0; wait_r = VK_TIMEOUT;            // the fence reset, the next submission rejected
    CHECK(!submitted(0, &im, -1) && g_recreate && g_fr[0].stale_acq);
    g_log[0] = 0; swap_destroy(0);                                    // the next present: a new swapchain, the signalled semaphore gone after the old one
    CHECK(!strcmp(g_log, "iwa") && !g_fr[0].acq && !g_fr[0].stale_acq && !g_swap && g_surf && im.presented == 0);
    CHECK(slot(0, &im) && !waits && g_fr[0].acq == 101);              // no wait for good, a fresh semaphore
    g_fr[1].acq = 50; g_fr[1].stale_acq = 1; idle_ok = 0; g_log[0] = 0; swap_destroy(0);
    CHECK(!strchr(g_log, 'a') && !g_fr[1].acq);                       // the queue may still use it: not destroyed, not used again
    g_fr[2].acq = 51; g_fr[2].submitted = 1; g_fr[2].held = &held; wait_r = -1; int refs = im.refs;
    CHECK(!slot(2, &im) && g_fr[2].submitted && held.refs == 1 && im.refs == refs - 1 && !g_hung);   // an error is no completion
    wait_r = VK_ERROR_DEVICE_LOST; CHECK(!slot(2, &im) && g_hung);
    return 0;
}
"""


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class RejectedPresent(unittest.TestCase):
    def test_slot_recovers(self):
        s = SRC.read_text()

        def cut(a, b):
            i = s.index(a)
            return s[i:s.index(b, i)]
        destroy = cut('static void swap_destroy(int surface_too) {', 'static int swap_create(void)')
        slot = cut("    if (!g_fr[k].acq) {", '    if (g_fsr.mid[k]')
        sent = cut('    g_fr[k].held = im; g_fr[k].submitted', '    if (!r) vka_ctl_shot_done') + cut('    if (r) { static _Atomic int n;', '    if (pr == VK_ERROR_OUT_OF_DATE_KHR)')
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / 't.c'
            f.write_text(PRE + destroy + MAIN.replace('@SLOT@', slot).replace('@SENT@', sent))
            subprocess.run(['cc', '-std=gnu11', '-w', str(f), '-o', 't'], cwd=tmp, check=True)
            r = subprocess.run(['./t'], cwd=tmp, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout)


if __name__ == '__main__':
    unittest.main()
