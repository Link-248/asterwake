#include "fixture.h"
#include "vulkan/vka_ndsr.c"

const char *vka_shader_lib_path(void) { return "./dmsh_vk.lib"; }

int main(int argc, char **argv) {
    assert(argc == 5);
    for (int i = 1; i <= 3; i++)
        assert(vka_is_ndve_key(strtoull(argv[i], NULL, 16)) == argv[4][i - 1] - '0');
}
