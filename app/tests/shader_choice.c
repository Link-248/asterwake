#include "vulkan/vka_shlib.h"
#include "versions.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>

#define VLOGQ(...) ((void)0)
#include "vulkan/vka_library_choice.h"

int main(int argc, char **argv) {
    char best[1024], path[1024];
    if (argc != 3) return 2;
    snprintf(path, sizeof path, "%s/shaders/" DMSH_VK_DIR_PREFIX "%s/" DMSH_VK_LIB_FILE, argv[1], DM_SHADERS_VERSION);
    library_fallback(argv[1], path, argv[2], best);
    puts(best);
    return !*best;
}
