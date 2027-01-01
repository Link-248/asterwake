static void pair(VkFormat u, VkFormat s, uint32_t max) {
    for (int sign = 0; sign <= 1; sign++) {
        vka_img im = { .f = sign ? (vka_fmt){.vk=s, .kind=2} : (vka_fmt){.vk=u, .kind=1} };
        vka_fmt f = sign ? (vka_fmt){.vk=u, .kind=1} : (vka_fmt){.vk=s, .kind=2};
        VkClearColorValue pos = {.uint32 = {max, max/2+1, 0, max/2}};
        VkClearColorValue neg = {.uint32 = {UINT32_MAX, 0u-(max/2+1), 0, max/2}};
        VkClearColorValue v = sign ? pos : neg;
        VkFormat wanted = f.vk;
        im.fl.any = 1;
        clear_integer_view(&im, &f, &v);
        assert(f.vk == wanted && !memcmp(&v, sign ? &pos : &neg, sizeof v));
        im.fl = (vkfl){.x = {wanted}, .nx = 1};
        clear_integer_view(&im, &f, &v);
        assert(f.vk == wanted && !memcmp(&v, sign ? &pos : &neg, sizeof v));
        im.fl = (vkfl){0};
        clear_integer_view(&im, &f, &v);
        assert(f.vk == im.f.vk && f.kind == im.f.kind && !memcmp(&v, sign ? &neg : &pos, sizeof v));
    }
}
static void integer_views(void) {
#define CHECK_PAIR(name, max) pair(VK_FORMAT_##name##_UINT, VK_FORMAT_##name##_SINT, max)
    CHECK_PAIR(R8, 255); CHECK_PAIR(R8G8, 255); CHECK_PAIR(R8G8B8A8, 255);
    CHECK_PAIR(R16, 65535); CHECK_PAIR(R16G16, 65535); CHECK_PAIR(R16G16B16A16, 65535);
    CHECK_PAIR(R32, UINT32_MAX); CHECK_PAIR(R32G32, UINT32_MAX);
    CHECK_PAIR(R32G32B32, UINT32_MAX); CHECK_PAIR(R32G32B32A32, UINT32_MAX);
    vka_img im = { .f = {.vk=VK_FORMAT_R8G8_SINT, .kind=2} };
    vka_fmt other[] = {{.vk=VK_FORMAT_R16_UINT, .kind=1}, {.vk=VK_FORMAT_R8G8_UNORM, .kind=0}, im.f};
    for (int i = 0; i < 3; i++) {
        vka_fmt f = other[i];
        VkClearColorValue v = {.uint32 = {255}};
        clear_integer_view(&im, &f, &v);
        assert(f.vk == other[i].vk && v.uint32[0] == 255);
    }
}
