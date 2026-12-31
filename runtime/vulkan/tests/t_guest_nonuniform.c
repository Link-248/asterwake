// t_guest_nonuniform <in.spv> <out.spv>: marks descriptor indices that vary in a shader (vka_guestnu.h); prints how many words were added, 0 for a shader left as it is. test_guest_nonuniform.py runs it
#include <stdio.h>
#include "vulkan/vka_guestnu.h"
int main(int c, char **v) {
    static uint32_t w[1 << 20]; size_t out = 0; FILE *f = c > 2 ? fopen(v[1], "rb") : NULL; if (!f) return 2;
    size_t n = fread(w, 4, sizeof w / 4, f); fclose(f);
    uint32_t *o = vka_gvk_nonuniform(w, n, 15, &out); printf("%zu\n", o ? out - n : 0);
    if (o) { f = fopen(v[2], "wb"); fwrite(o, 4, out, f); fclose(f); free(o); }
    return 0;
}
