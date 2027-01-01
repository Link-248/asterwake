// Set 0 on a pipeline layout cache miss (vka_pso.c). Sorted by binding: descriptor offsets on
// Turnip and the names of saved shader parts both depend on this order.
#pragma once

typedef struct { uint16_t binding; uint8_t desc, pad; uint16_t count, stages; } lbind;
typedef struct {
    uint32_t n, pc;   // pc: the stages with push constants
    lbind b[DMSH_VK_MAX_DESCRIPTORS];
    uint32_t set0_only;
} lkey;
// The old hash includes every unused zero out to the end of the 384 records.
enum { LEGACY_KEY_BYTES = offsetof(lkey, b[6 * DMSH_VK_STAGE_BINDINGS]) };
_Static_assert(LEGACY_KEY_BYTES == 3080, "saved pipeline layout IDs");
static kmap g_layouts = {.klen = LEGACY_KEY_BYTES}, g_large_layouts = {.klen = sizeof(lkey)};

static int stage_overflow(const vka_shader *s) {
    if (!s || s->e->bind_count <= DMSH_VK_STAGE_BINDINGS) return 0;
    for (unsigned i = 0; i < s->e->bind_count; i++)
        if (s->b[i].set == DMSH_VK_SET_DRAW && s->b[i].binding >= DMSH_VK_OVERFLOW_BASE) return 1;
    return 0;
}

static int add_binding(lkey *k, unsigned binding, unsigned desc, unsigned count, unsigned stages) {
    if (k->n == DMSH_VK_MAX_DESCRIPTORS) {
        VRED_ONCE("more than %u set-0 bindings in one pipeline", k->n);
        return 0;
    }
    k->b[k->n++] = (lbind){.binding = binding, .desc = desc, .count = count, .stages = stages};
    return 1;
}

static int host_bindings(lkey *k, const vka_shader *s, unsigned stages) {
    const unsigned storage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    if (vka_tf_shader(s)) {
        uint32_t mask = vka_tf_bindings(s);
        for (unsigned i = 0; i < 5; i++) if ((mask & (1u << i)) && !add_binding(k, TF_JOB_BINDING + i, storage, 1, stages)) return 0;
    }
    if (s->memu) {   // the arena, and for the compute form the control words, records, push constant and optional occlusion test
        int cf = s->memu == 1 || s->memu == 3;
        if (cf && !add_binding(k, VKA_MEMU_CTL_BINDING, storage, 1, stages)) return 0;
        if (!add_binding(k, VKA_MEMU_ARENA_BINDING, storage, 1, stages)) return 0;
        if (cf && !add_binding(k, VKA_MEMU_REC_BINDING, storage, 1, stages)) return 0;
        if (cf) k->pc |= stages;
        if (s->memu == 3 && !add_binding(k, VKA_MEMU_OCC_BINDING, storage, 1, stages)) return 0;
    }
    return s->gs_fx <= 0 || add_binding(k, s->gs_binding, storage, 1, stages);
}

// 1 ready, 0 invalid stage combination, -1 past the host's descriptor capacity.
static int layout_key(lkey *k, vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, uint32_t *ndesc) {
    int pool = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        const vka_shader *s = sh[st];
        if (!s || (st == 5) != (compute != 0)) continue;
        unsigned stages = stage_bit(s->e->stage);
        if (!stages) return 0;
        for (unsigned i = 0; i < s->e->bind_count; i++) {
            const dmsh_vk_bind *b = &s->b[i];
            if (b->set != DMSH_VK_SET_DRAW || b->kind == DMSH_VK_KIND_TEX_POOL || b->kind == DMSH_VK_KIND_SAMP_POOL) { pool = 1; continue; }
            if (vka_r64_image(b->dim) && !V.image_atomic64 && vka_pfb_layout()) pool = 1;   // emulated atomics use the bitmap in set 2
            if (!add_binding(k, b->binding, b->desc, b->count ? b->count : 1, stages)) return -1;
            *ndesc += b->count ? b->count : 1;
        }
        unsigned before = k->n;
        if (!host_bindings(k, s, stages)) return -1;
        *ndesc += k->n - before;
    }
    if (!compute && sh[4] && !sh[3]) {
        if (k->pc || sh[7]) return 0;
        k->pc = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    }
    uint32_t start = compute ? 0 : pad ? pad : vs_units(sh);
    if (start) {   // nobody writes the padding descriptors
        uint32_t used = 0;
        for (uint32_t i = 0; i < k->n; i++) if (k->b[i].binding < VKA_PAD_BINDING) used += vka_pad_size(k->b[i].desc, V.ssbo_units) * k->b[i].count;
        if (start > used && !add_binding(k, VKA_PAD_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, start - used, VK_SHADER_STAGE_FRAGMENT_BIT)) return -1;
    }
    for (uint32_t i = 1; i < k->n; i++) {
        lbind b = k->b[i]; uint32_t j = i;
        while (j && k->b[j - 1].binding > b.binding) { k->b[j] = k->b[j - 1]; j--; }
        k->b[j] = b;
    }
    // Ordinary layouts always have the pool sets. For a large stage, leave their capacity to
    // set 0 when no stage uses them. The key includes that choice on these new layouts.
    k->set0_only = !pool && k->n && k->b[k->n - 1].binding >= DMSH_VK_OVERFLOW_BASE;
    return 1;
}
