#include "fixture.h"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "vka_drawbind.c"

VkCommandBuffer g_draw_cb;
int vka_wide_locked;
static int made, wrong_format, views;
static vka_img images[9];
uint64_t nvn_new_serial(void) { static uint64_t serial; return ++serial; }
vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb) {
    (void)cb; assert(made < 9);
    assert(t->d.width == 1 && t->d.height == 1 && t->d.levels == 1);
    assert(t->d.flags & NVN_TEXTURE_FLAGS_IMAGE);
    vka_img *im = &images[made++];
    switch (t->d.format) {
    case NVN_FORMAT_RGBA8: im->f.vk = VK_FORMAT_R8G8B8A8_UNORM; break;
    case NVN_FORMAT_RGBA8I: im->f.vk = VK_FORMAT_R8G8B8A8_SINT; break;
    case NVN_FORMAT_RGBA8UI: im->f.vk = VK_FORMAT_R8G8B8A8_UINT; break;
    default: assert(0);
    }
    im->layers = t->d.target == NVN_TEXTURE_TARGET_3D ? 1 : 6;
    return im;
}
vka_img *vka_tex_ref(vka_img *im) { im->holds++; return im; }
// A cold image with only its own format allowed: no learned pairs and
// no driver null descriptors to hide an invalid integer placeholder.
VkImageView vka_view(vka_img *im, VkFormat fmt, VkImageViewType type,
        VkImageAspectFlags aspect, uint32_t l, uint32_t nl, uint32_t a, uint32_t na, const VkComponentMapping *swz) {
    (void)aspect; (void)swz; assert(l == 0 && nl == 1 && a == 0);
    assert(im->holds == 1 && na <= im->layers);
    if (type == VK_IMAGE_VIEW_TYPE_CUBE || type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) assert(na == 6);
    if (fmt != im->f.vk) { wrong_format++; return VK_NULL_HANDLE; }
    return (VkImageView)(uintptr_t)++views;
}

uint64_t vka_frame(void) { return 1; }
void vka_tex_id_peek(int id, char *b, size_t n) { snprintf(b, n, "slot %d", id); }

static void peek_views(void) {
    assert(tex_peek_new(0) && !tex_peek_new(0));   // an empty table slot must still remember a zero key
    assert(setenv("DM_VK_TEX_PEEK", "all", 1) == 0);
    vka_res r = {.tid=1, .dim=3};
    for (int i = 0; i < 2; i++) {
        tex_peek(0, 1, &r, (VkImageView)1, 0);
        tex_peek(0, 1, &r, VK_NULL_HANDLE, 0);
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "peek")) { peek_views(); return 0; }
    const uint8_t shapes[] = {1, 1 | DMSH_VK_DIM_ARRAY, 2, 3, 3 | DMSH_VK_DIM_ARRAY};
    const uint8_t classes[] = {0, DMSH_VK_DIM_SINT, DMSH_VK_DIM_UINT};
    for (int storage = 0; storage < 2; storage++)
        for (unsigned s = 0; s < sizeof shapes; s++)
            for (unsigned c = 0; c < sizeof classes; c++) {
                uint8_t dim = shapes[s] | classes[c];
                VkImageView v = placeholder(dim, storage);
                assert(v != VK_NULL_HANDLE);
                assert(placeholder(dim, storage) == v);
            }
    assert(wrong_format == 0 && made == 6);
    for (int i = 0; i < made; i++) assert(images[i].holds == 1);
    assert(!placeholder(0, 0));
    assert(!placeholder(1 | DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT, 1));
    vka_wide_locked = 1;   // the changed shader reads it as unsigned words
    assert(placeholder(1 | DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT, 1) == placeholder(1 | DMSH_VK_DIM_UINT, 1));
    assert(!placeholder(1 | DMSH_VK_DIM_MS, 0));
    assert(made == 6);
    return 0;
}
