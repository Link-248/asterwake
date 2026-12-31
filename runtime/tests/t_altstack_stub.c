// crash.c can resolve one test image when the test supplies it.
#include "base/dm.h"
module_t *g_mod;
int g_nmod;
module_t *module_of(const void *p) {
    return g_nmod && (uintptr_t)p - (uintptr_t)g_mod->base < g_mod->size ? g_mod : NULL;
}
