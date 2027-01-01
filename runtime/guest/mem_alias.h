#pragma once
#include <stdlib.h>
#include <string.h>

static inline int fresh_alias_enabled(size_t pg) {
    const char *saver = getenv("DM_VK_RAM_SAVER"), *trial = getenv("DM_MEM_ALIAS_TRIAL");
    if (pg != 4096 || !saver) return 0;
    if (!trial) return !strcmp(saver, "2");
    // Allow an isolated comparison on Normal without changing its default or Off.
    return !strcmp(trial, "1") && (!strcmp(saver, "1") || !strcmp(saver, "2"));
}
