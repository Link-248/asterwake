#ifdef __APPLE__
#define RUSAGE_THREAD RUSAGE_SELF
#endif
#pragma clang diagnostic ignored "-Wincompatible-pointer-types-discards-qualifiers"
#include "vka_tex.c"
#include <assert.h>

void init_texture(vka_img *im) {
    im->serial = 1;
    assert(vksm_put(&g_smap, 1, im));
}
