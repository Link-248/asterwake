// Older packs leave the texture slot unset when the texture handle is in a game uniform
// buffer and its separate sampler is in c2, and give a buffer texture there no kind. The original descriptor names survive in SPIR-V.
#pragma once
#include "gpu/dmsh_abi.h"
#include "gpu/dmsh_abi_vk.h"
#include <stdlib.h>
#include <string.h>

// The library records OpTypeSampledImage as combined even when the underlying image
// has Dim Buffer. Vulkan takes a uniform texel buffer for that type. Keep the NVN
// handle source and array indexing. A NULL output only checks whether a copy is needed.
static inline int vka_texel_bindings(const dmsh_vk_bind *bindings, unsigned count, dmsh_vk_bind *copy) {
    int fixed = 0;
    for (unsigned i = 0; i < count; i++) {
        const dmsh_vk_bind *b = &bindings[i];
        if (b->set != DMSH_VK_SET_DRAW || b->desc != 1 /* combined image sampler */ || (b->dim & DMSH_VK_DIM_MASK) != 5) continue;
        if (!copy) return 1;
        copy[i].desc = 4;  // VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER
        copy[i].skind = 0;
        fixed++;
    }
    return fixed;
}

static inline int vka_mixed_candidate(const dmsh_vk_bind *b) {
    return b->set == DMSH_VK_SET_DRAW && b->desc == 1 /* combined image sampler */ &&
           b->kind == DMSH_VK_KIND_TEX && b->reg == -1 && (b->flags & DMSH_VK_BF_NOSLOT) &&
           b->skind == DMSH_VK_KIND_SAMP && b->sreg >= 0 && b->sreg < DMSH_C2_SEP_SLOTS;
}

static inline int vka_mixed_source(const char *name, int *bank, int *offset, int *sampler) {
    const char *type = name + strspn(name, "abcdefghijklmnopqrstuvwxyz");
    if (type == name || type[0] != '_' || type[1] != 't') return 0;
    const char *shape = type + 2;
    const char *field = shape + strspn(shape, "abcdefghijklmnopqrstuvwxyz0123456789");
    if (strncmp(field, "_cb", 3) || field[3] < '0' || field[3] > '9') return 0;
    char *end;
    unsigned long slots = strtoul(field + 3, &end, 10);
    if (*end != '_' || slots < 0x30003 || slots > 0x30010) return 0;
    const char *hex = end + 1;
    if (*hex != '1' || strlen(hex) != 8) return 0;
    unsigned long h = strtoul(hex, &end, 16);
    if (*end || h >> 28 != 1) return 0;
    unsigned sw = (unsigned)(h >> 14 & 0x3fff) * 4;
    if (sw < DMSH_C2_SAMP || sw >= DMSH_C2_SAMP + DMSH_C2_ROW * DMSH_C2_SEP_SLOTS ||
        (sw - DMSH_C2_SAMP) % DMSH_C2_ROW) return 0;
    *bank = (int)(slots & 0xffff) - 3;
    *offset = (int)(h & 0x3fff) * 4;
    *sampler = (int)(sw - DMSH_C2_SAMP) / DMSH_C2_ROW;
    return 1;
}

// A buffer texture whose handle the game keeps in its own uniform buffer: earlier builds gave it no kind, or no slot when its (unused) sampler half is in c2.
static inline int vka_buffer_candidate(const dmsh_vk_bind *b) {
    return b->set == DMSH_VK_SET_DRAW && b->desc == 4 /* uniform texel buffer */ &&
           (b->kind == DMSH_VK_KIND_UNKNOWN || (b->kind == DMSH_VK_KIND_TBUF && (b->flags & DMSH_VK_BF_NOSLOT)));
}

// <stage>_t<shape>_cb<slots>_<handle>: the bank is the low half of slots, the texture's word the low 14 bits of the handle; type 2 keeps the texture in c2
static inline int vka_buffer_source(const char *name, int *bank, int *offset) {
    const char *shape = name + strspn(name, "abcdefghijklmnopqrstuvwxyz");
    if (shape == name || shape[0] != '_' || shape[1] != 't') return 0;
    const char *field = strstr(shape, "_cb");
    if (!field || field[3] < '0' || field[3] > '9') return 0;
    char *end;
    unsigned long slots = strtoul(field + 3, &end, 10);
    if (*end != '_' || !end[1] || strlen(end + 1) > 8) return 0;
    unsigned long h = strtoul(end + 1, &end, 16), b = slots & 0xffff;
    if (*end || h >> 28 > 3 || h >> 28 == 2 || !((b >= 3 && b <= 16) || b == DMSH_PUSH_BANK)) return 0;
    *bank = (int)b - 3;
    *offset = (int)(h & 0x3fff) * 4;
    return 1;
}

// Does a record need its descriptor's name (and so a copy of the records)?
static inline int vka_needs_names(const dmsh_vk_bind *b, unsigned count) {
    for (unsigned i = 0; b && i < count; i++) if (b[i].kind == DMSH_VK_KIND_UNKNOWN || vka_mixed_candidate(&b[i]) || vka_buffer_candidate(&b[i])) return 1;
    return 0;
}

static inline const dmsh_vk_bind *vka_unplaced(const dmsh_vk_bind *b, unsigned count) {
    for (unsigned i = 0; i < count; i++) if (b[i].kind == DMSH_VK_KIND_UNKNOWN) return &b[i];
    return NULL;
}

static inline int vka_mixed_bindings(const uint32_t *w, size_t n, dmsh_vk_bind *bindings, unsigned count) {
    // SPIR-V puts names and decorations before functions. Scan that prefix only and
    // match each named variable by both descriptor set and binding.
    if (n < 5 || w[0] != 0x07230203u) return 0;
    size_t limit = 5;
    while (limit < n) {
        uint32_t len = w[limit] >> 16;
        if (!len || len > n - limit) return 0;
        if ((w[limit] & 0xffff) == 54) break; // OpFunction
        limit += len;
    }
    int fixed = 0;
    for (size_t i = 5; i < limit; i += w[i] >> 16) {
        uint32_t len = w[i] >> 16;
        if ((w[i] & 0xffff) != 5 || len < 3) continue; // OpName
        const char *name = (const char *)(w + i + 2);
        int bank, offset, sampler = -1;
        if (!memchr(name, 0, (len - 2) * sizeof *w)) continue;
        const int mixed = vka_mixed_source(name, &bank, &offset, &sampler);
        if (!mixed && !vka_buffer_source(name, &bank, &offset)) continue;
        uint32_t set = UINT32_MAX, binding = UINT32_MAX;
        int uniform_constant = 0;
        for (size_t j = i + len; j < limit; j += w[j] >> 16) {
            if ((w[j] & 0xffff) == 59 && w[j] >> 16 >= 4 && w[j + 2] == w[i + 1] && w[j + 3] == 0) uniform_constant = 1; // OpVariable UniformConstant
            if (w[j] != ((4u << 16) | 71u) || w[j + 1] != w[i + 1]) continue; // OpDecorate
            if (w[j + 2] == 34) set = w[j + 3];
            if (w[j + 2] == 33) binding = w[j + 3];
        }
        if (set != DMSH_VK_SET_DRAW || !uniform_constant) continue;
        for (unsigned k = 0; k < count; k++) {
            dmsh_vk_bind *b = bindings + k;
            if (b->binding == binding && ((mixed && vka_mixed_candidate(b) && b->sreg == sampler) || vka_buffer_candidate(b))) {
                b->kind = DMSH_VK_KIND_TEX_UBO; b->reg = (int16_t)bank; b->off = (uint16_t)offset;
                b->flags &= (uint8_t)~DMSH_VK_BF_NOSLOT;
                fixed++;
            }
        }
    }
    return fixed;
}
