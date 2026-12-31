// Which SDK supplies the startup calls, and what that module says about its ABI.
#pragma once
#include "base/dm.h"
#include <limits.h>

typedef struct { module_t *image; int major, ounce; } module_sdk_t;

static inline module_sdk_t module_sdk_info(module_t *m) {
    module_sdk_t info = {.image = m};
    if (!m) return info;
    uint64_t end = m->key_page_off;
    if (m->file_image_len && m->file_image_len < end) end = m->file_image_len;   // avoid a large zero-fill area in main
    if (m->ro_off >= end || end > m->size) return info;
    const char *b = (const char *)m->base + m->ro_off, *e = (const char *)m->base + end;
    // The FS_ACCESS string distinguishes Ounce from NX even at the same SDK release.
    info.ounce = memmem(b, e - b, "spec: Ounce", 11) != NULL;
    for (const char *p = b; (p = memmem(p, e - p, "_nnSdk-", 7)); p += 7) {
        if (p - b < 11 || strncasecmp(p - 11, "NintendoSDK", 11)) continue;   // NintendoSdk_ on SDK 12
        const char *v = p + 7;
        while (v < e && ((*v >= 'A' && *v <= 'Z') || (*v >= 'a' && *v <= 'z'))) v++;
        if (v > p + 7 && v < e && *v == '_') v++;   // nnSdk-Generic_20_5_19
        if (v == e || *v < '0' || *v > '9') continue;
        int n = 0;
        while (v < e && *v >= '0' && *v <= '9') {
            if (n > (INT_MAX - (*v - '0')) / 10) { n = -1; break; }
            n = n * 10 + (*v++ - '0');
        }
        if (n < 0) continue;
        info.major = n ? n : 1;   // SDK 0.12 is old. Reserve zero for an unknown version.
        int len = e - (p + 7) < 20 ? (int)(e - (p + 7)) : 20;
        LOG("sdk: NintendoSDK nnSdk-%.*s (major %d)", len, p + 7, info.major);
        break;
    }
    return info;
}

static inline module_sdk_t module_sdk_find(module_t *mods, int count) {
    module_t *sdk = NULL;
    for (int i = 0; i < count; i++) if (!mods[i].nro && !strcmp(mods[i].name, "sdk")) { sdk = &mods[i]; break; }
    module_sdk_t info = module_sdk_info(sdk);
    if (info.major || info.ounce) return info;
    // Match guest_sym("nnosInitialize") at boot. A middleware library's version
    // string alone says nothing about the ABI used to initialize the process.
    for (int i = 0; i < count; i++) if (!mods[i].nro && module_sym(&mods[i], "nnosInitialize")) {
        if (&mods[i] != sdk) info = module_sdk_info(&mods[i]);
        break;
    }
    return info;
}
