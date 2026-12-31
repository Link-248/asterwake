"""Give a Vulkan game its own allocator. A driver may free each object with the callbacks on its destroy call."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from tools.parts import definitions

ROOT = Path(__file__).resolve().parents[2]
OBJECTS = ('CommandPool', 'PipelineCache', 'Image', 'PipelineLayout')


def guest_calls():
    # As in guest_fn: a GVK entry wins, everything else goes straight to the driver.
    names = {f'vk{op}{kind}' for kind in OBJECTS for op in ('Create', 'Destroy')}
    calls = []
    for file in ('vka_guestvk.c', 'vka_guestonce.h', 'vka_guestlate.h'):
        for body, plain in definitions('runtime/vulkan/' + file):
            m = re.match(r'\s*GVKB?\((\w+),', plain)
            if m and m[1] in names:
                calls.append(body)
                names.remove(m[1])
    return '\n'.join(calls + [f'#define h_{name} driver_{name}' for name in sorted(names)])


DRIVER = r"""
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static _Alignas(4096) unsigned char heap[4096];   // one live block
static int wrong, made, freed;
static void *allocate(void *user, size_t n, size_t align, VkSystemAllocationScope scope) {
    assert(user == heap && n <= sizeof heap && align <= 4096 && made == freed);
    made++;
    return heap;
}
static void *resize(void *user, void *p, size_t n, size_t align, VkSystemAllocationScope scope) {
    assert(p == heap && n <= sizeof heap);
    return p;
}
static void release(void *user, void *p) {
    if (p != heap) { fprintf(stderr, "guest given a driver allocation\n"); wrong++; }
    else freed++;
}
static const VkAllocationCallbacks guest = {heap, allocate, resize, release};
static void *create(const VkAllocationCallbacks *a) {
    return a ? a->pfnAllocation(a->pUserData, 64, 16, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) : malloc(64);
}
static void destroy(void *p, const VkAllocationCallbacks *a) {
    if (a) a->pfnFree(a->pUserData, p);
    else if (p == heap) { fprintf(stderr, "driver given a guest allocation\n"); wrong++; freed++; }
    if (p != heap) free(p);
}
#define DRIVER(kind) \
static VkResult driver_vkCreate##kind(VkDevice d, const Vk##kind##CreateInfo *ci, const VkAllocationCallbacks *a, Vk##kind *out) { \
    *out = create(a); return VK_SUCCESS; } \
static void driver_vkDestroy##kind(VkDevice d, Vk##kind h, const VkAllocationCallbacks *a) { destroy(h, a); }
DRIVER(CommandPool) DRIVER(PipelineCache) DRIVER(Image) DRIVER(PipelineLayout)
#define GVK(name, ret, ...) static ret h_##name(__VA_ARGS__)
#define GVKB GVK
#define DRV(name) driver_##name
#define H64(h) ((uintptr_t)(h))
static struct { uint32_t qf; } V;
static int g_wr, deferred, layout_drops;
static void forget(int *map, uintptr_t image) { assert(map == &g_wr && image); (*map)++; }
enum { DEAD_LAYOUT };
static int later(int what, uint64_t h) { assert(what == DEAD_LAYOUT && h); layout_drops++; return deferred; }
"""

PROGRAM = r"""
#define CHECK(kind) do { \
    Vk##kind h = VK_NULL_HANDLE; Vk##kind##CreateInfo ci = {0}; int before = wrong; \
    assert(h_vkCreate##kind(NULL, &ci, a, &h) == VK_SUCCESS && h); \
    h_vkDestroy##kind(NULL, h, a); \
    if (wrong != before) fprintf(stderr, #kind " changed allocator\n"); \
} while (0)
int main(void) {
    void *p = create(&guest); destroy(p, &guest);
    assert(made == 1 && freed == 1);
    for (int i = 0; i < 2; i++) {
        const VkAllocationCallbacks *a = i ? &guest : NULL;
        CHECK(CommandPool); CHECK(PipelineCache); CHECK(Image); CHECK(PipelineLayout);
        VkPipelineLayout layout; VkPipelineLayoutCreateInfo ci = {0};
        assert(!h_vkCreatePipelineLayout(NULL, &ci, a, &layout));
        deferred = 1; h_vkDestroyPipelineLayout(NULL, layout, a);
        deferred = 0; h_vkDestroyPipelineLayout(NULL, layout, NULL);   // bury on the worker
    }
    assert(g_wr == 2 && layout_drops == 6);
    assert(made == freed);
    return wrong;
}
"""


class GuestAllocation(unittest.TestCase):
    def test_create_and_destroy_use_the_same_heap(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'guest'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-Wall', '-Werror', '-fsanitize=address,undefined',
                            '-I', ROOT / 'third_party/vulkan-headers/include', '-', '-o', exe],
                           input=DRIVER + guest_calls() + PROGRAM, text=True, check=True)
            subprocess.run([exe], check=True)
