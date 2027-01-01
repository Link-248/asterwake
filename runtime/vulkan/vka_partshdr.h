// The head of the shader parts store (vka_psoparts.c): parts made before play are found only while it stays the same byte for byte, so a change here makes every game build
// its parts again. Free of Vulkan, so runtime/tests/t_android_libsahead.c checks it
#pragma once
#include "vka_pwlist.h"

// Module choices stored in the settings file. A change can reuse parts that still fit.
typedef struct { int order, raw_pages, paired_fs; } vka_part_options;
vka_part_options vka_parts_options(void);

typedef struct { char magic[8]; uint8_t uuid[16]; uint64_t options; uint32_t gkey_size, layout; } vkpt_hdr;
static inline void vkpt_header(vkpt_hdr *h, const uint8_t uuid[16]) {   // the driver's cache UUID
    memset(h, 0, sizeof *h); memcpy(h->magic, "NXVKPT02", 8); memcpy(h->uuid, uuid, 16);
    h->gkey_size = sizeof(vka_gkey); h->layout = vka_pw_layout();
}
// Whether a store's head is this one. Its options (the driver's compile options, which builds up to Dev 992 wrote) are not asked: they threw a whole store away when one was switched.
// They are a line of the store's settings now, so each part is tried in the driver first
static inline int vkpt_same(vkpt_hdr have, const vkpt_hdr *want) { have.options = 0; return !memcmp(&have, want, sizeof have); }
// What of TU_DEBUG changes a compiled part, as a hash (0: nothing). The flags of Game settings > GPU driver features act only while commands are recorded: with one of them
// changed the stored parts stay right, so they are left out
static inline uint64_t vkpt_tu_debug(const char *s) {
    static const char *const RECORD_ONLY[] = {"nocb", "forcecb", "no_eocb_clean", "no_tess_gmem", "no_copy_batch", "no_pipeline_draw_state"};
    uint64_t h = 0;
    for (s = s ? s : ""; *s; s += strspn(s, ", \n")) {
        size_t n = strcspn(s, ", \n"); int skip = !n;
        for (size_t i = 0; i < sizeof RECORD_ONLY / sizeof *RECORD_ONLY; i++) skip |= strlen(RECORD_ONLY[i]) == n && !memcmp(s, RECORD_ONLY[i], n);
        if (!skip) h = vka_pw_fnv(s, n, h ? vka_pw_fnv(",", 1, h) : VKA_PW_FNV0);
        s += n;
    }
    return h;
}
