#include <assert.h>
#include "vka.h"
#include "vka_spvpatch.h"
#undef VLOG
#undef VLOGQ
#define VLOG(...) ((void)0)
#define VLOGQ(...) ((void)0)
const dmsh_vk_module *vka_shlib_module(const vka_shlib *lib, const dmsh_vk_entry *e, int variant) {
    static dmsh_vk_module modules[6]; modules[variant].variant = variant; return &modules[variant];
}
#define vka_spv_exchanges(...) (assert(V.subgroup_size != 32 && V.subgroup_size != 64 && !expected_pin), vka_spv_exchanges(__VA_ARGS__))
extern unsigned expected_pin, expected_variant;
extern uint32_t *input;
extern size_t bytes;
uint32_t *vka_shlib_spirv(const vka_shlib *lib, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *nb, char *err, size_t errn) {
    assert(m->variant == expected_variant);
    *nb = bytes;
    return memcpy(malloc(bytes), input, bytes);
}

int vka_wide_locked;
unsigned vka_tex_pfb_flags(void) { return 0; }
#include "vka_shader.c"

void plan(unsigned sg) {
    vka_shader_sg_plan(sg); shuffle_plan(); half_bcast_plan(sg);
}
