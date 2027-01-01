#include "fixture.h"
#include "vka_spvpatch.h"
#undef VRED
static int fail, errors, buffers, allocations;
static uint8_t data[128];
#define VRED(...) (++errors)
#define vka_mem_type(...) (fail == 2 ? UINT32_MAX : 0u)
// Failed calls may overwrite output handles. A handle is owned only on success.
static VkResult create(VkDevice d, const VkBufferCreateInfo *b, const VkAllocationCallbacks *a, VkBuffer *out) {
    *out = (VkBuffer)(uintptr_t)(9 + buffers);
    if (fail == 1) return VK_ERROR_OUT_OF_HOST_MEMORY;
    ++buffers; return VK_SUCCESS;
}
static void req(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){.size = 4u<<20}; }
static VkResult alloc(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *out) {
    *out = (VkDeviceMemory)(uintptr_t)10;
    if (fail == 3) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    ++allocations; return VK_SUCCESS;
}
static VkResult attach(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) {
    return fail == 4 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
static VkResult map(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize n, VkMemoryMapFlags f, void **p) {
    *p = data; return fail == 5 ? VK_ERROR_MEMORY_MAP_FAILED : VK_SUCCESS;
}
static void destroy(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { assert(buffers == 2); --buffers; }
static void release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { assert(allocations == 2); --allocations; }

static int made, asked, least;
static VkResult make(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    *m = (VkShaderModule)&made; made++; return VK_SUCCESS;
}
#define vka_spv_gs_vertices(w,n) 3
#define vka_spv_gs_min(w,n) (assert((w) && (n) == 1), least)
#define vka_spv_gs_input(w,n,vertices,on,err,errn) ((vertices) == 2 ? NULL : (*(on)=1, calloc(1,4)))
#define vka_memu_vs_words(...) (abort(), NULL)
#define vka_shlib_find(L,k) (((const vka_shlib *)(L))->ent)
#define vka_shlib_close(...) abort()
const dmsh_vk_module *vka_shlib_module(const vka_shlib *lib, const dmsh_vk_entry *e, int variant) {
    return variant ? NULL : lib->mod;
}
uint32_t *vka_shlib_spirv(const vka_shlib *lib, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *nb, char *err, size_t n) {
    asked++;
    *nb = 4;
    return calloc(1,4);
}
int vka_importing, vka_wide_locked;
unsigned vka_tex_pfb_flags(void) { return 0; }
uint32_t vka_vs_base, vka_large_last;
uint32_t vka_shlib_vs_base(const vka_shlib *lib, const dmsh_vk_entry *e) { return 0; }
#define vka_shlib_entry_hash(...) 1
#include "vka_shader.c"
static void blocks(void) {
    vka_span span;
    assert(vka_static(16, 16, &span) && span.ptr == data);
    for (fail = 1; fail <= 5; ++fail) {
        assert(!vka_static(4u<<20, 16, &span));
        assert(buffers == 1 && allocations == 1 && errors == fail);
        assert(vka_static(16, 16, &span) && span.ptr == data + fail * 16);
    }
    fail = 0;
    VkBuffer first = span.buf;
    assert(vka_static(4u<<20, 16, &span) && buffers == 2 && allocations == 2);
    assert(!span.off && span.buf != first);
    // A buffer used in full has no room for the next shader constant.
    assert(vka_static(16, 32, &span) && span.buf == first && span.off == 96);
    assert(buffers == 2 && allocations == 2);
}
static void constants(void) {
    dmsh_vk_entry e = {.key = 7, .stage = DMSH_VK_STAGE_VS, .c1_len = 16};
    dmsh_vk_module module = {0}; dmsh_vk_bind bind = {0};
    uint8_t constants[16] = {8, 6, 7, 5}, tail[16] = {0};
    vka_shlib lib = {.ent = &e, .bind = &bind, .mod = &module, .blob = constants};
    g_st = (stblk){.buf = (VkBuffer)(uintptr_t)1, .ptr = tail, .size = sizeof tail};
    // Two misses before publication. Only the second compiler wins the key.
    vka_shader *a = make_new(&lib, 7, 0), *b = make_new(&lib, 7, 0);
    assert(sh_settle(7, &lib, 0, b, NULL) == b);
    assert(sh_settle(7, &lib, 0, a, NULL) == b);
    assert(vka_shader_make(&lib, 7) == b && g_shn == 1);
    assert(b->c1_len == sizeof constants && !memcmp(b->c1.ptr, constants, sizeof constants));
    assert(!allocations && !buffers && b->c1.ptr == tail);
    // A private parent never publishes a game uniform buffer. A failed growth
    // still caches the failure and cannot overwrite the published constants.
    vka_shader *private = make_new(&lib, 7, 1);
    assert(private && !private->c1_len && !allocations);
    free(private);
    dmsh_vk_entry e2 = e; e2.key = 8; lib.ent = &e2; fail = 1;
    assert(!vka_shader_make(&lib, 8) && g_shn == 2);
    assert(!vka_shader_make(&lib, 8) && g_shn == 2 && !memcmp(tail, constants, sizeof tail));
    free(sh_find(8, &lib, 0)->sh); free(b); free(g_sh);
}

static void geometry(void) {
    dmsh_vk_module module = {0};
    dmsh_vk_entry e = {.stage=DMSH_VK_STAGE_GS};
    vka_shlib lib = {.mod=&module, .ent=&e};
    enum { N = 300 };
    static vka_shader s[N]; static vka_shader *v[N];
    for (int i = 0; i < N; i++) { s[i].lib = &lib; s[i].e = &e; s[i].key = i + 1; assert(vka_shader_gs_input(&s[i], 3) == &s[i]); v[i] = vka_shader_gs_input(&s[i], 1); assert(v[i] && v[i] != &s[i] && v[i]->gs_in == 1); }
    for (int i = 0; i < N; i++) { vka_shader *six = vka_shader_gs_input(&s[i], 6); assert(six && six->gs_in == 6 && vka_shader_gs_input(&s[i], 1) == v[i] && vka_shader_gs_input(&s[i], 6) == six); }
    assert(made == 2 * N && !errors);
    assert(!vka_shader_gs_input(&s[0], 2) && errors == 1); int had = asked;
    assert(!vka_shader_gs_input(&s[0], 2) && errors == 1 && asked == had);
    for (least = 0; least <= 3; least++) {
        vka_shader t = {.key = 1000, .lib=&lib, .e=&e};
        int start = asked, extra = least == 3 ? 0 : least;
        assert(vka_shader_gs_min(&t) == extra && vka_shader_gs_min(&t) == extra);
        assert(vka_shader_gs_input(&t, 3) == &t && asked == start + 1);
    }
}

int main(int argc, char **argv) {
    vk.vkCreateBuffer = create;
    vk.vkGetBufferMemoryRequirements = req;
    vk.vkAllocateMemory = alloc;
    vk.vkBindBufferMemory = attach;
    vk.vkMapMemory = map;
    vk.vkDestroyBuffer = destroy;
    vk.vkFreeMemory = release;
    vk.vkCreateShaderModule = make;
    if (!strcmp(argv[1], "blocks")) blocks();
    else if (!strcmp(argv[1], "constants")) constants();
    else geometry();
}
