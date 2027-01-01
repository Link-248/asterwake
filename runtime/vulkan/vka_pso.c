// Pipelines of the Vulkan replay. The device has no extended dynamic state 3 and no shader objects, so a graphics pipeline is keyed on the state those
// would have made dynamic: attachment formats and sample count, blending and write masks per attachment, logic operation, polygon mode, depth clamp, alpha to coverage, the
// topology class and the depth convention (SpecId 0 on the last pre-raster stage), with vertex input in the key only on a device without VK_EXT_vertex_input_dynamic_state.
// Everything else is dynamic (EDS1 / EDS2): viewport and scissor (one of each), cull mode, front face, topology, depth and stencil tests, depth bias, rasterizer discard,
// primitive restart, blend constants. Current pipelines and set layouts live as long as the process; the VkPipelineCache goes to the app's files (DM_TEMP, the game's own temp folder)
// so the next start builds from it. Layouts follow dmsh_abi_vk.h: set 0 the per-draw records of every stage (push descriptors when they fit), set 1 the pools (vka_tex.c)
#if defined(__ANDROID__)
#include "vka_pso_parts.h"

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
// Suspend (mtl_drain, the app going to the background): the prewarm and optimizer threads stop between pipelines until the game submits again (vka_pso_pause(0) at the next
// submission), so a backgrounded app does not keep compiling on the CPU for minutes
_Atomic int g_pso_paused;
void vka_pso_pause(int on) { atomic_store(&g_pso_paused, on != 0); }
_Static_assert(VKA_PW_TOPO_MAX == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST && VKA_PW_POLY_MAX == VK_POLYGON_MODE_POINT && VKA_PW_LOGIC_MAX == VK_LOGIC_OP_SET
               && VKA_PW_BLENDF_MAX == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA && VKA_PW_BLENDOP_MAX == VK_BLEND_OP_MAX && VKA_PW_FS_VARIANT_MAX == VKA_FS_RETYPE, "vka_pwlist.h bounds");
void km_put(kmap *m, const void *key, uint64_t h, void *val) {
    if (2 * (m->n + 1) > m->cap) {
        size_t nc = m->cap ? 2 * m->cap : 256; ment *n = calloc(nc, sizeof *n);
        for (size_t i = 0; i < m->cap; i++) if (m->e[i].key) { size_t j = m->e[i].h & (nc - 1); while (n[j].key) j = (j + 1) & (nc - 1); n[j] = m->e[i]; }
        free(m->e); m->e = n; m->cap = nc;
    }
    size_t j = h & (m->cap - 1); while (m->e[j].key) j = (j + 1) & (m->cap - 1);
    void *k = malloc(m->klen); memcpy(k, key, m->klen);
    m->e[j] = (ment){h, k, val}; m->n++;
}

// ---------- Layouts ----------
static VkShaderStageFlags stage_bit(int vks) {
    static const VkShaderStageFlags b[8] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
                                            VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT, VK_SHADER_STAGE_TASK_BIT_EXT, VK_SHADER_STAGE_MESH_BIT_EXT};
    return vks >= 0 && vks < 8 ? b[vks] : 0;
}
enum { MAXB = 6 * DMSH_VK_STAGE_BINDINGS };   // (task and mesh shaders take the tess control and vertex ranges: dmsh_abi_vk.h)
typedef struct { uint32_t n, pc; struct { uint16_t binding; uint8_t desc, pad; uint16_t count; uint16_t stages; } b[MAXB]; } lkey;   // pc: the push constant's stages (a task / mesh shader's compute form, vka_memu.c)
static kmap g_layouts = {.klen = sizeof(lkey)};
uint64_t g_nlayouts;
kmap g_lshort = {.klen = sizeof(skey)};
static int layout_pad(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *out);   // pad: the pixel shader's bindings start there, whoever its partner is (0: as these stages need)
int vka_layout_of(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out) { return layout_pad(sh, compute, 0, out); }
static int layout_pad(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *out) {
    skey sk; memset(&sk, 0, sizeof sk);
    for (int st = 0; st < VKA_NSTAGE; st++) if ((st == 5) == (compute != 0)) sk.sh[st] = sh[st];
    sk.compute = (uint64_t)(compute != 0) | (uint64_t)pad << 1;
    uint64_t h = fnv(&sk, sizeof sk, 1469598103934665603ull);
    pthread_mutex_lock(&g_mu);
    vka_layout *L = km_get(&g_lshort, &sk, h);
    if (L) { *out = *L; pthread_mutex_unlock(&g_mu); return out->layout != VK_NULL_HANDLE; }
    pthread_mutex_unlock(&g_mu);
    memset(out, 0, sizeof *out);
    int ok = layout_slow(sh, compute, pad, out, 1);
    L = malloc(sizeof *L); *L = *out;
    pthread_mutex_lock(&g_mu);
    if (!km_get(&g_lshort, &sk, h)) km_put(&g_lshort, &sk, h, L); else free(L);
    pthread_mutex_unlock(&g_mu);
    return ok;
}
hc_device g_hc;
// DM_VK_FREE_PARTS: shader parts that fit every partner. A compiled part holds its descriptors' offsets, so the stage whose bindings come second had a part for each size of its partner's:
// a pair the preparation did not know (Unreal's files name none: 0 of 677 pipelines of one game were in the 20,000 guessed pairs) was compiled in play. Now the vertex shader's
// bindings come first and the pixel shader's start at a multiple of VKA_PAD_UNITS descriptors: a binding nobody writes or reads fills what is between (VKA_PAD_BINDING). A vertex shader has one
// part then, a pixel shader one for each start its partners need, mostly one or two. Turnip only (part_layout_of): its offsets are the sizes of the bindings before, 64 bytes a unit
static uint32_t binding_units(const vka_shader *s) {
    uint32_t n = 0;
    for (unsigned i = 0; i < s->e->bind_count; i++) {
        const dmsh_vk_bind *b = &s->b[i];
        if (b->set == DMSH_VK_SET_DRAW && b->kind != DMSH_VK_KIND_TEX_POOL && b->kind != DMSH_VK_KIND_SAMP_POOL) n += vka_pad_size(b->desc, V.ssbo_units) * (b->count ? b->count : 1);
    }
    return n;
}
static uint32_t pad_units(const vka_shader *vs) { return vka_pad_start(binding_units(vs)); }   // where the pixel shader's bindings start behind vs alone
// Which start (pad_units / VKA_PAD_UNITS) vs can stand for in the pixel shaders' parts: 0 = none, as its pipelines keep the pair's layout (vs_units) or it is left out of the preparation
uint32_t pad_start_of(const vka_shader *vs) { return vs && vs->chash && !vka_tf_shader(vs) && !vka_pso_prep_skip(vs->key) ? pad_units(vs) / VKA_PAD_UNITS : 0; }
uint32_t vs_units(vka_shader *const sh[VKA_NSTAGE]) {   // the start in the layout of these stages, 0 = no padding
    if (!vka_free_parts || !sh[0] || !sh[1] || vka_tf_shader(sh[0])) return 0;
    uint32_t n = binding_units(sh[0]);
    for (int i = 2; i < VKA_NSTAGE; i++) if (sh[i]) {   // geometry and tessellation: their bindings lie before the pixel shader's too, so its part fits behind them as well
        if (i > 4 || vka_tf_shader(sh[i]) || sh[i]->gs_fx > 0) return 0;   // (gs_fx: VKA_GS_CLAIM_BINDING has the place)
        for (unsigned j = 0; j < sh[i]->e->bind_count; j++) if (sh[i]->b[j].binding == VKA_PAD_BINDING) return 0;   // (its place is taken)
        n += binding_units(sh[i]);
    }
    return vka_pad_start(n);
}
int layout_make(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *out, int keep_fail, const hc_device *target) {
    lkey k; memset(&k, 0, sizeof k);
    uint32_t ndesc = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        const vka_shader *s = sh[st];
        if (!s || (st == 5) != (compute != 0)) continue;
        for (unsigned i = 0; i < s->e->bind_count; i++) {
            const dmsh_vk_bind *b = &s->b[i];
            if (b->set != DMSH_VK_SET_DRAW || b->kind == DMSH_VK_KIND_TEX_POOL || b->kind == DMSH_VK_KIND_SAMP_POOL) continue;
            if (k.n == MAXB) { VRED_ONCE("more than %d set-0 bindings in one pipeline", MAXB); return 0; }
            k.b[k.n].binding = b->binding; k.b[k.n].desc = b->desc; k.b[k.n].count = b->count ? b->count : 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage);
            ndesc += k.b[k.n].count; k.n++;
        }
        if (vka_tf_shader(s)) {
            uint32_t mask = vka_tf_bindings(s);
            if (k.n + __builtin_popcount(mask) > MAXB) return 0;
            for (unsigned i = 0; i < 5; i++) if (mask & (1u << i)) {
                k.b[k.n++] = (typeof(k.b[0])){.binding = TF_JOB_BINDING + i, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                              .count = 1, .stages = (uint16_t)stage_bit(s->e->stage)};
                ndesc++;
            }
        }
        if (s->memu && k.n + (s->memu == 3 ? 4 : 3) <= MAXB) {   // a task / mesh shader drawn through compute (vka_memu.c): the arena, and for its compute form the control words, the records and the push constant
            int cf = s->memu == 1 || s->memu == 3;   // (3: a task shader's, which also binds the occlusion test's buffer)
            if (cf) { k.b[k.n].binding = VKA_MEMU_CTL_BINDING; k.b[k.n].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++; }
            k.b[k.n].binding = VKA_MEMU_ARENA_BINDING; k.b[k.n].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++;
            if (cf) { k.b[k.n].binding = VKA_MEMU_REC_BINDING; k.b[k.n].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++;
                      k.pc |= (uint32_t)stage_bit(s->e->stage); }
            if (s->memu == 3) { k.b[k.n].binding = VKA_MEMU_OCC_BINDING; k.b[k.n].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++; }
        }
        if (s->gs_fx > 0 && k.n < MAXB) {   // the claim words of a geometry shader that writes memory (vka_spv_gs_claim)
            k.b[k.n].binding = VKA_GS_CLAIM_BINDING; k.b[k.n].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++;
        }
    }
    if (!compute && sh[4] && !sh[3]) {
        if (k.pc || sh[7]) return 0;
        k.pc = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    }
    if (!compute) {   // (not counted as descriptors: none is written, and Turnip takes push sets of any size)
        uint32_t used = 0, start = pad ? pad : vs_units(sh);
        for (uint32_t i = 0; i < k.n; i++) if (k.b[i].binding < VKA_PAD_BINDING) used += vka_pad_size(k.b[i].desc, V.ssbo_units) * k.b[i].count;
        if (start > used) {
            if (k.n == MAXB) return 0;
            k.b[k.n++] = (typeof(k.b[0])){.binding = VKA_PAD_BINDING, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .count = (uint16_t)(start - used), .stages = VK_SHADER_STAGE_FRAGMENT_BIT};
        }
    }
    // Sorted by binding, so the same set of records gives the same key whatever the order of stages
    for (uint32_t i = 1; i < k.n; i++) for (uint32_t j = i; j > 0 && k.b[j - 1].binding > k.b[j].binding; j--) { typeof(k.b[0]) t = k.b[j]; k.b[j] = k.b[j - 1]; k.b[j - 1] = t; }
    VkDevice dev = target ? target->dev : V.dev;
    const vka_fns *fn = target ? &target->fn : &vk;
    vka_layout *L = out;
    uint64_t h = 0;
    if (!target) {
        h = fnv(&k, sizeof k, 1469598103934665603ull);
        pthread_mutex_lock(&g_mu);
        L = km_get(&g_layouts, &k, h);
        if (L) { *out = *L; pthread_mutex_unlock(&g_mu); return out->layout != VK_NULL_HANDLE; }
        L = calloc(1, sizeof *L);
        if (!L) { pthread_mutex_unlock(&g_mu); return 0; }
    }
    L->ndesc = ndesc; L->push = V.push_desc && ndesc <= V.max_push; L->id = h;
    VkDescriptorSetLayoutBinding *lb = calloc(k.n ? k.n : 1, sizeof *lb);
    if (!lb) {
        if (!target) { free(L); pthread_mutex_unlock(&g_mu); }
        return 0;
    }
    for (uint32_t i = 0; i < k.n; i++) lb[i] = (VkDescriptorSetLayoutBinding){k.b[i].binding, (VkDescriptorType)k.b[i].desc, k.b[i].count, k.b[i].stages, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = L->push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = k.n, .pBindings = lb};
    VkResult r = fn->vkCreateDescriptorSetLayout(dev, &li, NULL, &L->set0);
    free(lb);
    if (r) L->set0 = VK_NULL_HANDLE;
    if (!r) {
        // set 1 the pool (bindless tables), set 2 the pool reads' bitmap when they are reported (vka_tex.c "Texture pool reads")
        VkDescriptorSetLayout sets[3] = {L->set0, target ? target->pool : vka_bindless_layout(), target ? target->bitmap : vka_pfb_layout()};
        VkPushConstantRange pr = {(VkShaderStageFlags)k.pc, 0, k.pc == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT ? 24 : VKA_MEMU_PUSH_BYTES};
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = !sets[1] ? 1 : sets[2] ? 3 : 2, .pSetLayouts = sets, .pushConstantRangeCount = k.pc ? 1 : 0, .pPushConstantRanges = &pr};
        r = fn->vkCreatePipelineLayout(dev, &pi, NULL, &L->layout);
    }
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pipeline layout of %u bindings (%u descriptors): %d", k.n, ndesc, r); L->layout = VK_NULL_HANDLE; }
    if (target) return !r;
    if (r && !keep_fail) { if (L->set0) vk.vkDestroyDescriptorSetLayout(V.dev, L->set0, NULL); free(L); pthread_mutex_unlock(&g_mu); return 0; }
    km_put(&g_layouts, &k, h, L); g_nlayouts++;
    *out = *L;
    pthread_mutex_unlock(&g_mu);
    return out->layout != VK_NULL_HANDLE;
}
// The graphics frame path can need a queued job after all. The worker only compares this hint to queued entries.
static _Atomic(gval *) g_as_needed;
static kmap g_gfx = {.klen = sizeof(gkey_full)};
pthread_cond_t g_busy_cv = PTHREAD_COND_INITIALIZER;
// A pstate from calloc: its shaders' modules are given back when no other build uses them (vka_modhold.h), then the state is freed
void pstate_free(pstate *P) {
    if (P && P->generated) vk.vkDestroyShaderModule(V.dev, P->generated, NULL);
    if (P && P->pinned) vka_shader_unpin(P->sh, VKA_NSTAGE);
    free(P);
}

#include "vka_tess_default.h"
static VkShaderModule default_control(const vka_shader *vs, const vka_shader *tes, uint32_t cp) {
    if (!vs || !tes || !vs->lib || !tes->lib || !vs->e || !tes->e || vs->own_mod || tes->own_mod || vs->memu ||
        vs->e->stage != DMSH_VK_STAGE_VS || tes->e->stage != DMSH_VK_STAGE_TES || vka_tf_shader(vs) ||
        !V.tess || !cp || cp > VKA_MAX_PATCH_SIZE || cp > V.props.limits.maxTessellationPatchSize ||
        V.props.limits.maxTessellationControlPerPatchOutputComponents < 6 || V.props.limits.maxPushConstantsSize < 24) return VK_NULL_HANDLE;
    const dmsh_vk_module *vm = vka_shlib_module(vs->lib, vs->e, DMSH_VK_MOD_BASE);
    const dmsh_vk_module *tm = vka_shlib_module(tes->lib, tes->e, DMSH_VK_MOD_BASE);
    char err[128];
    size_t nv = 0, nt = 0, n = 0;
    uint32_t *a = vm ? vka_shlib_spirv(vs->lib, vm, &nv, err, sizeof err) : NULL;
    uint32_t *b = tm ? vka_shlib_spirv(tes->lib, tm, &nt, err, sizeof err) : NULL;
    const VkPhysicalDeviceLimits *l = &V.props.limits;
    uint32_t per = l->maxTessellationControlPerVertexInputComponents;
    if (per > l->maxTessellationControlPerVertexOutputComponents) per = l->maxTessellationControlPerVertexOutputComponents;
    if (per > l->maxVertexOutputComponents) per = l->maxVertexOutputComponents;
    if (per > l->maxTessellationEvaluationInputComponents) per = l->maxTessellationEvaluationInputComponents;
    uint32_t *w = vka_default_control(a, nv/4, b, nt/4, cp, per, l->maxTessellationControlTotalOutputComponents, &n);
    free(a); free(b);
    if (!w) { VRED_ONCE("default tessellation levels: unsupported patch interface or limits"); return VK_NULL_HANDLE; }
    VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n * sizeof *w, .pCode = w};
    VkShaderModule mod = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateShaderModule(V.dev, &info, NULL, &mod);
    free(w);
    if (r) { VRED_ONCE("default tessellation control module failed (%d)", r); return VK_NULL_HANDLE; }
    return mod;
}

// A VkFormat's class for colour outputs: 1 UINT, 2 SINT, 0 the rest (float, normalized, scaled)
static int vkf_int_class(uint32_t f) {
    static const uint16_t u[] = {13, 20, 27, 34, 41, 48, 55, 62, 68, 74, 81, 88, 95, 98, 101, 104, 107, 110, 113, 116, 119};
    for (size_t i = 0; i < sizeof u / sizeof *u; i++) { if (f == u[i]) return 1; if (f == u[i] + 1u) return 2; }
    return 0;
}
// VKA_FS_RETYPE: the pixel shader's float outputs (fout_types) that it writes (fout_mask) into UINT / SINT attachments of the key: retyped in its module (vka_shader_fout_module)
static void fout_masks(const vka_shader *fs, const vka_gkey *k, uint32_t *um, uint32_t *sm) {
    *um = *sm = 0;
    for (uint32_t i = 0; i < k->ncolor && i < 8; i++) {
        int c = vkf_int_class(k->cfmt[i]);
        if (c && (fs->e->fout_mask >> i & 1) && (fs->e->fout_types >> (2 * i) & 3) == DMSH_VK_TYPE_FLOAT) { if (c == 1) *um |= 1u << i; else *sm |= 1u << i; }
    }
}

int conservative_supported(const vka_gkey *k, vka_shader *const sh[VKA_NSTAGE]) {
    if (!k->conservative) return 1;
    if (!V.conservative || k->conservative > 5) return 0;
    // Without point and line support require a known triangle output topology.
    if (!V.cons_lines && (k->poly_mode != VK_POLYGON_MODE_FILL || k->topo != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
            sh[2] || sh[3] || sh[4] || sh[7])) return 0;
    return k->conservative == 5 ? V.cons_under : vka_cons_quarters(k->conservative - 1);
}

// The layout the pre-rasterization part of these stages is made with. The pipeline's own (lay) is the union of both shaders' bindings, so a vertex shader drawn with pixel
// shaders of different bindings was compiled once for each of their layouts: 15,850 vertex shaders of Ocarina of Time in 21,562 parts, the largest most often. Its code is
// the same in all of them: set 0 is sorted by binding, the vertex shader's come first (DMSH_VK_STAGE_BINDINGS a stage), so what the pixel shader adds moves none of its
// descriptors, and sets 1 and 2 are the same in every layout. So the part is made with the vertex shader's bindings alone, and joined under the union (gpl_link).
// Vulkan wants the same set 0 in both parts of a join; Turnip compiles offsets into the code and takes the layout of the join from the join itself (tu_pipeline.cc), so it
// needs only the offsets to agree. Another driver may not: there it stays off. DM_VK_PRE_LAYOUT=0 / 1 (restart). A vertex and a pixel shader alone (nearly every pipeline)
int pre_layout_on(void) {
    static _Atomic int v = -1; int r = atomic_load(&v);
    if (r < 0) { r = VKA_ENV("DM_VK_PRE_LAYOUT", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) != 0 && !vka_classic_rp(); atomic_store(&v, r); }
    return r;
}
// The stage whose bindings come first has the part that serves every partner; the other's descriptors move with the partner's number. The vertex shader came first until
// PRAGMATA (2026-12-23): 18,235 pixel shaders in 28,963 parts, the 800 KB ones that compile for 20 s in three layouts each. Pixel shaders are the larger and slower ones, so in
// a new store of parts they come first: the vertex shaders' bindings lie behind them (vka_vs_base). DM_VK_PIXEL_FIRST=0 / 1 (restart) says which; unset, a store that holds
// parts keeps the order it was made in (vka_psoparts.c vka_parts_options), so no prepared game is prepared again for this. The codes differ in descriptor numbers alone
vka_layout part_layout_of(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, int fs) {
    if (sh[4] && !sh[3]) return *lay;   // both libraries keep the generated control stage's 24-byte push range
    const uint32_t start = vs_units(sh);   // (0: no fixed place)
    for (int i = 2; i < VKA_NSTAGE; i++) if (sh[i] && !(fs && start)) return *lay;   // (with more stages than two only the pixel shader's part has a layout of its own)
    if (!sh[0] || !sh[1] || !pre_layout_on() || (!vka_free_parts && fs != (vka_vs_base != 0)) || vka_tf_shader(sh[0])) return *lay;
    if (!fs && sh[0]->memu) return *lay;   // a mesh draw's generated vertex shader reads the arena at VKA_MEMU_ARENA_BINDING, behind the pixel shader's bindings in every order
    vka_shader *own[VKA_NSTAGE] = {0}; vka_layout o; own[fs] = sh[fs];
    return layout_pad(own, 0, fs ? start : 0, &o) ? o : *lay;
}

// The keys of the two shader parts of the pipeline this thread makes now, both made already (parts_known): pstate_fill then makes no shader module, and gpl_keys takes these. NULL: none
_Thread_local const void *t_known;
// 0 = a stage's module is missing (logged by vka_shader_module). The stage modules are the caller's until its pstate_free, also after a 0
// Preparing independent GPL parts can borrow the other stage for layout. Keep the entire pair
// for keys and interfaces, but fetch modules only for the requested parts (1 pre, 2 fragment).
int pstate_fill_parts(pstate *P, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, unsigned parts) {
    memset(P, 0, sizeof *P);
    memcpy(P->sh, sh, sizeof P->sh); P->lay_id = lay->id; P->pre_lay = part_layout_of(sh, lay, 0); P->fs_lay = part_layout_of(sh, lay, 1);
    vka_shader_pin(P->sh, VKA_NSTAGE); P->pinned = 1;
    // Stages: vertex, tess control, tess evaluation, geometry, fragment; the GL depth constant on the last of the first four. A mesh pipeline (NVN2 task and mesh programs,
    // nvnCommandBufferDrawMeshTasks): task (optional), mesh, fragment, the GL depth constant on the mesh stage; it has no vertex input or input assembly state
    static const int ovtx[5] = {0, 3, 4, 2, 1}, omesh[5] = {6, 7, 1, -1, -1};
    const int mesh = sh[7] != NULL, *order = mesh ? omesh : ovtx, nord = mesh ? 3 : 5;
    int last_pre = -1;
    for (int i = 0; i < nord - 1; i++) if (sh[order[i]]) last_pre = order[i];
    P->gl_true = VK_TRUE; P->me = (VkSpecializationMapEntry){DMSH_VK_SPEC_GL_DEPTH, 0, sizeof(VkBool32)}; P->spec = (VkSpecializationInfo){1, &P->me, sizeof P->gl_true, &P->gl_true};
    P->afunc = k->alpha_func; P->ae = (VkSpecializationMapEntry){DMSH_VK_SPEC_ALPHA_FUNC, 0, sizeof(uint32_t)};   // the alpha test's function on an F_ALPHA_TEST pixel shader
    P->aspec = (VkSpecializationInfo){1, &P->ae, sizeof P->afunc, &P->afunc};
    for (int i = 0; i < nord && !t_known; i++) {
        if (!(parts & (order[i] == 1 ? 2u : 1u))) continue;
        vka_shader *s = sh[order[i]];
        if (order[i] == 3 && !s && sh[4]) {
            if (k->topo != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) return 0;
            P->generated = default_control(sh[0], sh[4], k->patch_cp);
            if (!P->generated) return 0;
            P->ss[P->ns++] = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, .module = P->generated, .pName = "main"};
        }
        if (!s) continue;
        int fs = order[i] == 1, gl = k->gl_depth && order[i] == last_pre && (s->e->flags & DMSH_VK_F_GL_DEPTH);
        uint32_t fu = 0, fsm = 0; if (fs && k->fs_variant == VKA_FS_RETYPE) fout_masks(s, k, &fu, &fsm);
        int capture = (order[i] == 0 || order[i] == 2) && vka_tf_shader(s);
        // GL's depth range by the viewport, as the game's GPU does it: the shader is then the same in both conventions, so one part serves both. Not where the position is also
        // captured, and not a mesh shader's, whose constants are folded into its module
        if (gl && V.clip_ctl && !mesh && !capture) {
            gl = 0; P->clip = (VkPipelineViewportDepthClipControlCreateInfoEXT){VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, .negativeOneToOne = VK_TRUE};
        }
        int slot = fs && sh[0] && sh[0]->memu == 2 && sh[0]->memu_id ? vka_memu_fragment_slot(sh[0], s) : 0;
        if (slot < 0) return 0;
        int rg = vka_shader_tex_range(s);
        // The viewport swizzle goes into the last stage before the pixels, where that is a library module this file does not rewrite otherwise
        uint32_t swz = order[i] == last_pre && !capture && !mesh && !s->own_mod && !(order[i] == 2 && k->gs_fx) ? k->vp_swz : 0; VkShaderModule mod, swzmod = VK_NULL_HANDLE;
        // The compute path has replaced the mesh stage with a vertex shader. Only native mesh draws use PerPrimitiveEXT copies.
        int shared = fs && mesh && !s->own_mod && (s->e->flags & DMSH_VK_F_MESH_SHARED) && (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM);
        if (slot || shared) {
            if (rg < 0 || rg >= 5) return 0;
            uint16_t variant = k->fs_variant == VKA_FS_RETYPE ? DMSH_VK_MOD_BASE : k->fs_variant;
            if (shared) variant |= DMSH_VK_MOD_MESH;
            vka_texmod_key tk = {.variant = variant, .id_slot = (uint16_t)slot,
                                 .fout_u = fu, .fout_s = fsm, .frz = -1, .tex_u = k->tex_u[rg], .tex_s = k->tex_s[rg]};
            mod = vka_shader_tex_module(s, &tk);
        } else mod = capture ? vka_tf_module(s, k) : (order[i] == 0 && (k->vin_u | k->vin_s)) || swz ? (swzmod = vka_shader_vin_module(s, order[i] == 0 ? k->vin_u : 0, order[i] == 0 ? k->vin_s : 0, swz)) : order[i] == 2 && k->gs_fx ? vka_shader_gs_module(s)
                           : fs && k->fs_variant == VKA_FS_RETYPE ? (fu | fsm ? vka_shader_fout_module(s, fu, fsm) : vka_shader_module(s, DMSH_VK_MOD_BASE))
                           : vka_shader_module(s, fs ? k->fs_variant : DMSH_VK_MOD_BASE);
        if (!mod && swz) mod = vka_shader_module(s, DMSH_VK_MOD_BASE);   // refused swizzle: the base, as for a refused input retype
        if (!mod && order[i] == 2 && k->gs_fx) mod = vka_shader_module(s, DMSH_VK_MOD_BASE);   // no module with the claim (logged): the shader as it is
        if (mod && order[i] == 2 && sh[1]) {   // the pixel shader's inputs the geometry shader does not write, added (vka_shader_gs_link_module); none: the module above
            VkShaderModule lm = vka_shader_gs_link_module(s, sh[0], sh[1], k->gs_fx && mod == vka_shader_gs_module(s));
            if (lm) mod = lm;
        }
        if (!mod) return 0;
        // A task or mesh module that reads its subgroup lanes, with its specialization constants folded in instead of VkSpecializationInfo (vka_shader_spec_module)
        VkShaderModule frz = order[i] >= 6 ? vka_shader_spec_module(s, gl) : VK_NULL_HANDLE;
        if (frz) mod = frz;
        // Float textures and images bound to integer texture views (vka_draw.c tex_masks): the module above with them retyped (vka_shader_tex_module); not with the geometry claim
        if (!slot && !shared && !capture && rg >= 0 && rg < 5 && (k->tex_u[rg] | k->tex_s[rg])) {
            vka_texmod_key tk = {.variant = fs && k->fs_variant != VKA_FS_RETYPE ? k->fs_variant : DMSH_VK_MOD_BASE,
                                 .vin_u = order[i] == 0 ? k->vin_u : 0, .vin_s = order[i] == 0 ? k->vin_s : 0,
                                 .fout_u = fu, .fout_s = fsm, .frz = frz ? gl : -1, .tex_u = k->tex_u[rg], .tex_s = k->tex_s[rg]};
            VkShaderModule t = order[i] == 2 && k->gs_fx ? VK_NULL_HANDLE : vka_shader_tex_module(s, &tk);
            if (t) mod = t;
            else VRED_ONCE("%016llx: a stage module with its textures retyped was not made: its integer texture views are read as floats", (unsigned long long)s->key);
        }
        // A pixel module that reports its pool reads was given early depth tests where they give the late ones' result; alpha to coverage, or its alpha test on, takes the
        // twin without them (vka_shader.c "Texture pool reads")
        if (order[i] == last_pre && k->vp_swz) {
            P->picked[0] = swzmod && mod == swzmod;
            if (!P->picked[0]) VRED_ONCE("viewport swizzle %#x not applied: stage %d of %016llx is made another way", (unsigned)k->vp_swz, order[i], (unsigned long long)s->key);
        }
        if (fs) mod = vka_shader_pfb_pick(mod, k->a2c & 1, k->alpha_func, k->samples, &P->picked[1]);
        uint32_t n = P->ns++;
        P->ss[n] = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = (VkShaderStageFlagBits)stage_bit(s->e->stage), .module = mod, .pName = "main",
                                                    .pSpecializationInfo = frz ? NULL : gl ? &P->spec : fs && P->afunc && (s->e->flags & DMSH_VK_F_ALPHA_TEST) ? &P->aspec : NULL};
        uint32_t pin = (s->e->flags & DMSH_VK_F_SUBGROUP) ? vka_shader_sg_pin(s->e->stage) : 0;   // subgroup shaders of a stage whose size the device varies: pinned to the library's (vka_shader_sg_pin)
        if (pin) { P->rsg[n] = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = pin};
                   P->ss[n].pNext = &P->rsg[n]; }
    }
    uint32_t nvb = 0, nva = 0, nvd = 0;
    if (k->vin_static) {
        for (uint32_t i = 0; i < 32; i++) if (k->va[i].used) P->va[nva++] = (VkVertexInputAttributeDescription){i, k->va[i].binding, (VkFormat)k->va[i].fmt, k->va[i].offset};
        for (uint32_t i = 0; i < 33; i++) if (k->vb[i].used) {
            P->vb[nvb++] = (VkVertexInputBindingDescription){i, k->vb[i].stride, k->vb[i].divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
            if (k->vb[i].divisor > 1) P->vd[nvd++] = (VkVertexInputBindingDivisorDescription){i, k->vb[i].divisor};
        }
    }
    P->vds = (VkPipelineVertexInputDivisorStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO, .vertexBindingDivisorCount = nvd, .pVertexBindingDivisors = P->vd};
    P->vi = (VkPipelineVertexInputStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .pNext = nvd ? &P->vds : NULL, .vertexBindingDescriptionCount = nvb, .pVertexBindingDescriptions = P->vb,
                                                   .vertexAttributeDescriptionCount = nva, .pVertexAttributeDescriptions = P->va};
    P->ia = (VkPipelineInputAssemblyStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = (VkPrimitiveTopology)k->topo};
    P->tess = !mesh && (sh[3] || sh[4]); P->mesh = mesh;
    if (P->tess) {
        P->ts.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO;
        if (k->topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
            P->ts.patchControlPoints = k->patch_cp;
            P->domain_origin.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO;
            P->domain_origin.domainOrigin = VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT;
            P->ts.pNext = &P->domain_origin;
        } else P->ts.patchControlPoints = 3;   // pre-rasterization libraries made speculatively without a draw topology
    }
    P->vp = (VkPipelineViewportStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};   // one viewport, unless
    if (parts & 1) { vka_shader *last = mesh ? sh[7] : sh[2] ? sh[2] : sh[4] ? sh[4] : sh[0]; if (last && vka_shader_multi_vp(last)) P->vp.viewportCount = P->vp.scissorCount = 16; }   // the last stage before the rasterizer picks one
    if (P->clip.negativeOneToOne) P->vp.pNext = &P->clip;
    P->rs = (VkPipelineRasterizationStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .depthClampEnable = k->depth_clamp && V.depth_clamp,
        .polygonMode = (VkPolygonMode)k->poly_mode, .lineWidth = 1.0f};
    if (k->provoking_last && V.provoking_last) {
        P->provoking = (VkPipelineRasterizationProvokingVertexStateCreateInfoEXT){
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT,
            .provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT};
        P->rs.pNext = &P->provoking;
    }
    if (k->conservative) {
        if (conservative_supported(k, sh)) {
            int inner = k->conservative == 5;
            P->conservative = (VkPipelineRasterizationConservativeStateCreateInfoEXT){
                VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT, .pNext = P->rs.pNext,
                .conservativeRasterizationMode = inner ? VK_CONSERVATIVE_RASTERIZATION_MODE_UNDERESTIMATE_EXT :
                    VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT,
                .extraPrimitiveOverestimationSize = inner ? 0 : (k->conservative - 1) * 0.25f};
            P->rs.pNext = &P->conservative;
        } else VRED_ONCE("conservative rasterization unavailable for this pipeline");
    }
    P->ms = (VkPipelineMultisampleStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1), .alphaToCoverageEnable = k->a2c & 1,
        .sampleShadingEnable = k->a2c >> 1, .minSampleShading = 1};
    if (k->own_pos && V.sample_pos) {   // the positions themselves are set at the draw
        P->own_pos = (VkPipelineSampleLocationsStateCreateInfoEXT){VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT, .sampleLocationsEnable = VK_TRUE,
            .sampleLocationsInfo = {VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT, .sampleLocationsPerPixel = P->ms.rasterizationSamples, .sampleLocationGridSize = {1, 1}}};
        P->ms.pNext = &P->own_pos;
    }
    int mask_dyn = V.sample_mask_dyn && k->samples > 1 && k->samples <= 16;
    if (!mask_dyn && k->disabled_samples) {
        P->sample_mask = ~(VkSampleMask)k->disabled_samples;
        P->ms.pSampleMask = &P->sample_mask;
    }
    P->ds = (VkPipelineDepthStencilStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .maxDepthBounds = 1.0f};
    for (int i = 0; i < k->ncolor; i++)
        P->cb[i] = (VkPipelineColorBlendAttachmentState){k->att[i].en, (VkBlendFactor)k->att[i].src, (VkBlendFactor)k->att[i].dst, (VkBlendOp)k->att[i].op,
                                                          (VkBlendFactor)k->att[i].srca, (VkBlendFactor)k->att[i].dsta, (VkBlendOp)k->att[i].opa, k->att[i].mask};
    P->bs = (VkPipelineColorBlendStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .logicOpEnable = k->logic_en, .logicOp = (VkLogicOp)k->logic_op, .attachmentCount = k->ncolor, .pAttachments = P->cb};
    static const VkDynamicState base[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
        VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
        VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_LINE_WIDTH};
    _Static_assert(sizeof base / sizeof *base + 5 <= sizeof P->dyn / sizeof *P->dyn, "dynamic state capacity");
    uint32_t nd = 0;
    if (mask_dyn) P->dyn[nd++] = VK_DYNAMIC_STATE_SAMPLE_MASK_EXT;
    for (size_t i = 0; i < sizeof base / sizeof *base; i++)   // (a mesh pipeline may not name the primitive topology or restart: it has no input assembly)
        if (!mesh || (base[i] != VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY && base[i] != VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE)) P->dyn[nd++] = base[i];
    if (!k->vin_static && !mesh) P->dyn[nd++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
    if (V.shading_rate) P->dyn[nd++] = VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;
    if (V.depth_bounds) P->dyn[nd++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;   // NVN's SetDepthBounds, set at the draw (vka_draw.c); the pipeline's own (0, 1) otherwise
    if (k->exclusive && V.discard_rect) P->dyn[nd++] = VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT;
    if (P->ms.pNext) P->dyn[nd++] = VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT;
    P->dy = (VkPipelineDynamicStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = nd, .pDynamicStates = P->dyn};
    for (int i = 0; i < k->ncolor; i++) P->cf[i] = (VkFormat)k->cfmt[i];
    P->ri = (VkPipelineRenderingCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = k->ncolor, .pColorAttachmentFormats = P->cf,
                                            .depthAttachmentFormat = (VkFormat)k->dfmt, .stencilAttachmentFormat = (VkFormat)k->sfmt};
    P->ci = (VkGraphicsPipelineCreateInfo){VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = vka_classic_rp() ? P->ri.pNext : &P->ri, .stageCount = P->ns, .pStages = P->ss, .pVertexInputState = mesh ? NULL : &P->vi,
        .pInputAssemblyState = mesh ? NULL : &P->ia,
        .pTessellationState = P->tess ? &P->ts : NULL, .pViewportState = &P->vp, .pRasterizationState = &P->rs, .pMultisampleState = &P->ms, .pDepthStencilState = &P->ds, .pColorBlendState = &P->bs,
        .pDynamicState = &P->dy, .layout = lay->layout};
    if (vka_classic_rp()) { P->ci.renderPass = vka_rp_compat(P->cf, k->ncolor, (VkFormat)k->dfmt, (VkFormat)k->sfmt, k->samples); P->ci.subpass = 0; }   // DM_VK_CLASSIC_RP
    if (k->exclusive && V.discard_rect) {
        P->discard = (VkPipelineDiscardRectangleStateCreateInfoEXT){
            VK_STRUCTURE_TYPE_PIPELINE_DISCARD_RECTANGLE_STATE_CREATE_INFO_EXT, .pNext = P->ci.pNext,
            .discardRectangleMode = VK_DISCARD_RECTANGLE_MODE_EXCLUSIVE_EXT, .discardRectangleCount = 1};
        P->ci.pNext = &P->discard;
    }
    if (k->representative && representative_supported(k, sh)) {
        P->representative = (VkPipelineRepresentativeFragmentTestStateCreateInfoNV){
            VK_STRUCTURE_TYPE_PIPELINE_REPRESENTATIVE_FRAGMENT_TEST_STATE_CREATE_INFO_NV,
            .pNext = P->ci.pNext, .representativeFragmentTestEnable = VK_TRUE};
        P->ci.pNext = &P->representative;
    }
    P->set0 = lay->set0;
    return 1;
}
struct build_state g_build[NBUILD];   // id: the shaders as the crash record names them (crash_ids)
void vka_pso_wait_dump(void) {
    uint64_t t = now_ns(); int n = 0;
    for (int i = 0; i < NBUILD; i++) { pid_t id = atomic_load(&g_build[i].tid); if (!id) continue; n++;
        fprintf(stderr, "[dm] [vk] %s being made by thread %d for %.1f s: shaders %016llx %016llx\n", atomic_load(&g_build[i].what) ? atomic_load(&g_build[i].what) : "a pipeline", (int)id, (t - atomic_load(&g_build[i].t0)) / 1e9,
                (unsigned long long)atomic_load(&g_build[i].vs), (unsigned long long)atomic_load(&g_build[i].fs)); }
    if (!n) fprintf(stderr, "[dm] [vk] no pipeline being made\n");
}
// The whole pipeline (optimized), with creation feedback (core in 1.3) for the line of a slow one: whether the pipeline cache had it and each stage's share. how: NULL = on the
// frame path (counted as the frame's), else where it was made (" in the background", " (prewarm)")
VkPipeline full_pipeline(pstate *P, vka_shader *const sh[VKA_NSTAGE], const char *how) {
    uint64_t id[2]; if (crash_skip_sh(sh, id)) return VK_NULL_HANDLE;
    VkPipelineCreationFeedback fb_all = {0}, fb_st[5]; memset(fb_st, 0, sizeof fb_st);
    VkPipelineCreationFeedbackCreateInfo fbi = {VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, .pNext = P->ci.pNext, .pPipelineCreationFeedback = &fb_all,
                                                .pipelineStageCreationFeedbackCount = P->ns, .pPipelineStageCreationFeedbacks = fb_st};
    P->ci.pNext = &fbi;
    uint64_t t0 = now_ns();
    VkPipeline p = VK_NULL_HANDLE;
    const vka_shader *pre0 = P->mesh ? sh[7] : sh[0];
    int bslot = build_begin("whole graphics pipeline", pre0 ? pre0->key : 0, sh[1] ? sh[1]->key : 0, id);
    VkResult r = pc_graphics(g_pc, &P->ci, &p);
    build_end(bslot);
    P->ci.pNext = fbi.pNext;
    if (r == VK_SUCCESS && sh[1] && pipe_code_want(sh[1]->key)) {
        VkGraphicsPipelineCreateInfo ci = P->ci; VkPipeline q = VK_NULL_HANDLE; ci.flags |= PIPE_CODE_FLAGS;
        if (pc_graphics(VK_NULL_HANDLE, &ci, &q) == VK_SUCCESS) { pipe_code_write(q, sh[1]->key); vk.vkDestroyPipeline(V.dev, q, NULL); }
    }
    uint64_t dns = now_ns() - t0; double ms_ = dns / 1e6;
    pthread_mutex_lock(&g_mu);
    if (r) { p = VK_NULL_HANDLE; g_nfail++; } else { g_ngfx++; g_made++; if (!how) g_frame_made++; }
    g_create_ms += ms_; if (!how) g_create_ns += dns;   // made in the background or by prewarm: not the frame's time
    pthread_mutex_unlock(&g_mu);
    if (r < 0) vka_rp_refused(P->ci.renderPass, r);   // classic render passes: that render pass is given to no later pipeline (VK_NULL_HANDLE with dynamic rendering: nothing)
    if (!how && !r && ms_ > 1000) vka_pso_save(2);   // a slow one on the frame path: saved within seconds, not at the next submission (see vka_pso_save)
    const vka_shader *pre = P->mesh ? sh[7] : sh[0];   // the vertex shader, or a mesh pipeline's mesh shader
    if (r) {   // every stage named: a geometry or tessellation shader in the pipeline is as likely to be the one the driver's compiler refused (DKB's terrain pipeline, 2026-11-07)
        static _Atomic int n;
        if (atomic_fetch_add(&n, 1) < 16) {
            char mid[96]; size_t o = 0; mid[0] = 0;
            if (!P->mesh && sh[3]) o += (size_t)snprintf(mid + o, sizeof mid - o, " tess control %016llx", (unsigned long long)sh[3]->key);
            if (!P->mesh && sh[4] && o < sizeof mid) o += (size_t)snprintf(mid + o, sizeof mid - o, " tess evaluation %016llx", (unsigned long long)sh[4]->key);
            if (!P->mesh && sh[2] && o < sizeof mid) o += (size_t)snprintf(mid + o, sizeof mid - o, " geometry %016llx", (unsigned long long)sh[2]->key);
            VRED("graphics pipeline (%s %016llx%s fragment %016llx, %u colour targets, topology %u): %d; its draws are skipped", P->mesh ? "mesh" : "vertex",
                 pre ? (unsigned long long)pre->key : 0ull, mid, sh[1] ? (unsigned long long)sh[1]->key : 0ull, P->ri.colorAttachmentCount, P->mesh ? 0u : P->ia.topology, r);
        }
    }
    else if (P->mesh) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32) VLOGQ(pso, "mesh pipeline: task %016llx mesh %016llx fragment %016llx, %.1f ms%s", sh[6] ? (unsigned long long)sh[6]->key : 0ull,
                                                                                      (unsigned long long)sh[7]->key, sh[1] ? (unsigned long long)sh[1]->key : 0ull, ms_, how ? how : ""); }
    else if (ms_ > 50) {
        static _Atomic int n;
        if (atomic_fetch_add(&n, 1) < 200) {
            char st[160]; size_t o = 0; st[0] = 0;
            for (uint32_t i = 0; i < P->ns && o < sizeof st; i++)
                o += (size_t)snprintf(st + o, sizeof st - o, "%s%s %.0f ms%s", i ? ", " : "", stage_name(P->ss[i].stage), (fb_st[i].flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) ? fb_st[i].duration / 1e6 : -1.0,
                                      (fb_st[i].flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) ? " (cached)" : "");
            VLOGQ(pso, "graphics pipeline (%s %016llx fragment %016llx) took %.0f ms%s (pipeline cache %s; %s)", P->mesh ? "mesh" : "vertex", pre ? (unsigned long long)pre->key : 0ull, sh[1] ? (unsigned long long)sh[1]->key : 0ull, ms_, how ? how : "",
                 !(fb_all.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) ? "?" : (fb_all.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) ? "hit" : "miss", st[0] ? st : "no stage times");
        }
    }
    return p;
}

// ---------- Graphics pipelines: the lookup ----------
// The entry of a key, made by this thread when no one has it (made = 1). A key another thread is making (busy): the frame path waits for it (the time goes to the [longframe]
// line's prewarm wait), a prewarm thread goes on to its next key
// The frame path waits for another thread making the same key (caller holds g_mu). A prewarm thread runs at nice 10, under the game's threads, so the frame waited for a
// low-priority build (a priority inversion, worse than making it itself): that thread is raised to the waiter's priority for the rest of its build (pw_main puts itself back
// at nice 10 before its next key)
void busy_wait(gval *g) {
    uint64_t t0 = now_ns();
    if (g->pw && g->tid > 0) { errno = 0; int me = getpriority(PRIO_PROCESS, 0); if (!(me == -1 && errno)) setpriority(PRIO_PROCESS, (id_t)g->tid, me); }
    while (g->busy) pthread_cond_wait(&g_busy_cv, &g_mu);
    atomic_fetch_add(&g_pw_wait_ns, now_ns() - t0);
}
// DM_VK_PSO_ASYNC=N (restart; default 0 = off; without it DM_VK_PSO_ASYNC_BLEND, below, still sends the draws that can come late here): a stopgap for frame-path pipelines on slow compilers (Turnip on the Adreno 740 made Donkey Kong Bananza's fragment shader
// libraries in 77-213 ms, 96 pipelines and 13.7 s of frame waits in 40 s of wall punching). The frame path still makes the cache-only try (a fraction of a millisecond when
// the pipeline cache has it); on a miss the entry is made on one of N background threads (at most 4) and its draws are skipped until it is there, as Eden's asynchronous
// shaders do. A skipped draw is missing from that frame only where the game draws its targets again every frame; a pass into a target the game drew in neither of the two
// frames before (one it draws once and keeps: Unreal Engine 5's colour grading volume, whose skipped draw left Orbitals' menus black) waits for its pipeline instead
// (vka_pso_redrawn, vka_draw.c pass_redrawn; counted as "waited"). Mesh pipelines are still made on the frame path; compute pipelines go through the same queue
// (DM_VK_CS_ASYNC, cs_obtain). Open: the cause, slow library compiles on Turnip, is not addressed. cs: a compute job (sh[5] its shader, g an entry of g_cs; len, k unused)
int vka_pso_redrawn = 1;
int vka_pso_defer;
static _Atomic uint64_t g_as_kept, g_as_kept_ns, g_as_kept_max;   // frame-path builds for passes whose targets are not drawn every frame, the frame's time in them and the longest
// Which targets those were, by size and format, and how much of the time went to one the game then drew in 8 frames in a row: a picture of its every frame after all, whose
// draws could have been left out as anywhere else (the first frame of a new scene looks like a picture drawn once). Logged at each further whole second
vka_img *vka_pso_kept_im;
static _Atomic uint64_t g_kept_every_ns;
void vka_pso_kept_every(uint64_t ns) { atomic_fetch_add(&g_kept_every_ns, ns); }
static void kept_target(uint64_t d) {   // (the frame path is one thread)
    static struct { uint32_t w, h, layers, fmt, n; uint64_t ns; } t[32]; static int nt; static uint64_t logged;
    vka_img *im = vka_pso_kept_im; if (!im) return;
    int i = 0; while (i < nt && !(t[i].w == im->w && t[i].h == im->h && t[i].layers == im->layers && t[i].fmt == (uint32_t)im->d.format)) i++;
    if (i == nt) { if (nt < 31) nt++; else i = 31; t[i].w = im->w; t[i].h = im->h; t[i].layers = im->layers; t[i].fmt = (uint32_t)im->d.format; }   // (the last row takes what does not fit)
    t[i].n++; t[i].ns += d; im->kept_ns += d;
    uint64_t all = atomic_load(&g_as_kept_ns); if (all / 1000000000 == logged) return;
    logged = all / 1000000000;
    char b[500]; size_t o = 0; uint32_t used = 0; b[0] = 0;
    for (int k = 0; k < 6; k++) {
        int best = -1; for (int j = 0; j < 32; j++) if (t[j].n && !(used >> j & 1) && (best < 0 || t[j].ns > t[best].ns)) best = j;
        if (best < 0) break;
        used |= 1u << best; o += (size_t)snprintf(b + o, sizeof b - o, "%s%ux%ux%u format %#x: %u in %.0f ms", k ? ", " : "", t[best].w, t[best].h, t[best].layers, t[best].fmt, t[best].n, t[best].ns / 1e6);
        if (o >= sizeof b) break;
    }
    VLOGQ(pso, "waited for pipelines of pictures not drawn in the two frames before: %.1f s, %.1f s of them for pictures then drawn every frame; by target: %s", all / 1e9, atomic_load(&g_kept_every_ns) / 1e9, b);
}
static void kept_time(uint64_t t0) {
    uint64_t d = now_ns() - t0, m = atomic_load(&g_as_kept_max);
    atomic_fetch_add(&g_as_kept_ns, d); while (d > m && !atomic_compare_exchange_weak(&g_as_kept_max, &m, d)) {}
    kept_target(d);
}
as_job *g_as_head, **g_as_tail = &g_as_head;
pthread_mutex_t g_as_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_as_cv = PTHREAD_COND_INITIALIZER;
_Atomic uint64_t g_as_queued, g_as_made, g_as_skips, g_as_ns, g_as_lat_max_ns;
_Atomic int g_as_depth, g_as_depth_max;
_Atomic uint64_t g_csw_n, g_csw_late, g_csw_ns;   // dispatches that waited, those whose pipeline was not made in time, the frame's time waiting
// The queue's order (vka_psogate.h vkpg_take_oldest): the job of least predicted cost first, the oldest in its turn. DM_VK_PSO_ORDER=0 (restart): arrival order, as
// before 2026-11-11. DM_VK_PSO_FAIR_MS (restart, 2000; 0 never): how long the oldest job waits before it takes turns with the cheapest. Under g_as_mu: g_as_credit (ns)
static int g_as_order = -1;
static uint64_t g_as_fair_ns;
static int64_t g_as_credit;
static uint64_t g_as_cheap_n, g_as_old_n, g_as_needed_n, g_as_lat_cheap_ns, g_as_lat_old_ns;
// A job's predicted cost: the SPIR-V bytes of its stages (a library part's compile on Turnip grew with them: ~25-170 ms under 70 KB, 1.6-3.8 s for the market's
// shaders of 88-130 KB), a shader in the .heavy list (it took DM_VK_PREWARM_HEAVY_MS or more before) counted as 64 MiB more, so after every unknown one
uint64_t as_cost(vka_shader *const sh[VKA_NSTAGE]) {
    uint64_t c = 0;
    for (int i = 0; i < VKA_NSTAGE; i++) {   // every stage: a mesh pipeline's task and mesh shaders (6, 7) too
        const vka_shader *s = sh[i]; if (!s) continue;
        const dmsh_vk_module *m = s->lib && s->e ? vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE) : NULL;
        c += m ? m->size : 65536;
        if (heavy_has(s->key)) c += 64ull << 20;
    }
    return c;
}
static void gfx_build(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int prewarm, int async, uint64_t t_make);
// 1 = both shader parts of j are made, or stored and loaded here. *P is j's state, the caller's to free once its build is done: it holds the shaders' modules, so the build makes none again
static int parts_ready(const as_job *j, pstate **P) {
    const vka_gkey *k = &j->k; gpl_parts G; *P = NULL;
    if (j->cs || !gpl_on() || j->sh[7] || k->exclusive || k->own_pos || k->conservative || k->representative || !VKA_ENV("DM_VK_PSO_JOIN", 1)) return 0;
    if (!(*P = calloc(1, sizeof **P)) || !pstate_fill(*P, j->sh, &j->lay, k) || ((*P)->generated && !parts_on())) return 0;
    gpl_keys(*P, k, &G);
    return gpl_ready(&G) || parts_load(*P, k, &G, 0);
}
int parts_stored(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {   // 1 = the first draw of k joins it without a compile (nothing is compiled here)
    as_job j = {.lay = *lay, .k = *k}; pstate *P; memcpy(j.sh, sh, sizeof j.sh);
    t_part_wait = 1; int ok = parts_ready(&j, &P); t_part_wait = 0;
    if (ok) { gpl_parts G; gpl_keys(P, k, &G); parts_note(P, k, &G); }
    pstate_free(P);
    return ok;
}
static void *as_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-psoasync"); vka_fp_host("vk-psoasync");
    setpriority(PRIO_PROCESS, 0, 10);   // as the prewarm threads, under the game
    for (;;) {
        pause_point();
        pthread_mutex_lock(&g_as_mu);
        while (!g_as_head) pthread_cond_wait(&g_as_cv, &g_as_mu);
        // Keep arrival order and the oldest job's earned turn. Before the cheapest pick, look once for the pipeline
        // the frame is now waiting for. A worker may already have taken it.
        as_job **pp = &g_as_head; int oldest = 1, needed = 0;
        if (g_as_order && !vkpg_take_oldest(now_ns() - g_as_head->t0, g_as_fair_ns, g_as_credit)) {
            if (atomic_load_explicit(&g_as_needed, memory_order_relaxed)) {
                gval *want = atomic_exchange_explicit(&g_as_needed, NULL, memory_order_relaxed);
                for (as_job **q = &g_as_head; *q; q = &(*q)->next) {
                    if ((*q)->g == want) { pp = q; needed = 1; g_as_needed_n++; break; }
                }
            }
            if (!needed) {
                for (as_job **q = &g_as_head; *q; q = &(*q)->next) if ((*q)->cost < (*pp)->cost) pp = q;
                oldest = pp == &g_as_head;
            }
        }
        as_job *j = *pp; *pp = j->next;
        if (g_as_tail == &j->next) g_as_tail = pp;
        pthread_mutex_unlock(&g_as_mu);
        const vka_shader *pre = j->cs ? j->sh[5] : j->sh[7] ? j->sh[7] : j->sh[0];
        uint64_t key = pre ? pre->key : (j->sh[1] ? j->sh[1]->key : 0);
        // A join of parts that are made or stored compiles nothing, so it does not wait for the gate either: in Mario Kart World's first play (the Thor, 2026-12-22) seven pipelines
        // of 11 ms in all waited up to 810 ms there behind the optimizer's compiles, and 510 draws were left out
        pstate *held; int joins = parts_ready(j, &held);
        int tok = joins ? -1 : gate_enter(1, gate_heavy(pre, j->cs ? NULL : j->sh[1]), NULL);   // the frame's: its draws (dispatches) are skipped until it is made, so it goes before the speculative ones
        if (!joins) gate_hold(tok, key);
        uint64_t t0 = now_ns();
        if (j->cs) cs_build(j->g, j->sh[5], &j->lay, j->umask, j->smask, 0, 1);
        else gfx_build(j->g, j->len, j->sh, &j->lay, &j->k, 0, 1, j->t0);
        gate_leave(tok); pstate_free(held);
        uint64_t t1 = now_ns(), lat = t1 - j->t0, cur = atomic_load(&g_as_lat_max_ns);
        while (lat > cur && !atomic_compare_exchange_weak(&g_as_lat_max_ns, &cur, lat)) {}
        pthread_mutex_lock(&g_as_mu);
        if (!needed) {
            if (oldest) { g_as_credit -= (int64_t)(t1 - t0); g_as_old_n++; g_as_lat_old_ns += lat; }
            else { g_as_credit += (int64_t)(t1 - t0); g_as_cheap_n++; g_as_lat_cheap_ns += lat; }
        }
        if (g_as_credit > (int64_t)g_as_fair_ns) g_as_credit = (int64_t)g_as_fair_ns;   // (cheap time saved up while nothing was old does not buy a run of oldest picks later)
        pthread_mutex_unlock(&g_as_mu);
        atomic_fetch_add(&g_as_ns, t1 - t0); atomic_fetch_add(&g_as_made, 1); atomic_fetch_sub(&g_as_depth, 1);
        free(j);
    }
    return NULL;
}
static int g_as_n;
static void as_start(void) {
    int v = VKA_ENV("DM_VK_PSO_ASYNC", 0); v = v < 0 ? 0 : v > 4 ? 4 : v;
    g_as_order = VKA_ENV("DM_VK_PSO_ORDER", 1) != 0; { int f = VKA_ENV("DM_VK_PSO_FAIR_MS", 2000); g_as_fair_ns = f > 0 ? (uint64_t)f * 1000000ull : (uint64_t)INT64_MAX; }   // (0: the oldest never takes a turn)
    for (int i = 0; i < v; i++) { pthread_t th; if (!vka_compiler_thread(&th, as_main, NULL)) { pthread_detach(th); g_as_n++; } }
    if (v) VLOGQ(pso, "asynchronous pipelines: %d of %d background threads (DM_VK_PSO_ASYNC): a pipeline the cache lacks is made off the frame path and its draws are skipped until then", g_as_n, v);
}
int as_threads(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, as_start); return g_as_n; }
static void as_queue(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, uint64_t t0) {
    as_job *j = malloc(sizeof *j);
    if (!j) { gfx_build(g, len, sh, lay, k, 0, 0, t0); return; }
    j->next = NULL; j->g = g; j->len = len; memcpy(j->sh, sh, sizeof j->sh); j->lay = *lay; j->k = *k; j->t0 = t0; j->cost = as_cost(sh); j->cs = 0;
    int d = atomic_fetch_add(&g_as_depth, 1) + 1, m = atomic_load(&g_as_depth_max);
    while (d > m && !atomic_compare_exchange_weak(&g_as_depth_max, &m, d)) {}
    atomic_fetch_add(&g_as_queued, 1);
    pthread_mutex_lock(&g_as_mu); *g_as_tail = j; g_as_tail = &j->next; pthread_cond_signal(&g_as_cv); pthread_mutex_unlock(&g_as_mu);
}
// DM_VK_PSO_ASYNC_BLEND (restart; default 1, 0 = off: every draw waits as with DM_VK_PSO_ASYNC=0): without DM_VK_PSO_ASYNC threads, the draws that can come late
// (vka_lateblend.h: blended into every target they write, no depth or stencil write, no memory write, no mesh pipeline) still go to the background when their pipeline
// is new: one thread (as_main: nice 10, the shared gate and its DM_VK_PSO_SLOTS), started at the first such miss, makes it and those draws are skipped until then; every
// other draw waits on the frame path as before, and a pass into a target the game keeps waits whatever its draws (vka_pso_redrawn). Killing a Peahat in Ocarina of Time
// the first time froze the game 4.6 s over four frames for 30 new pipelines, 29 of them its particle effect's (docs/reference/rendering.md "Blended effect draws
// waited on the frame path for their pipelines"). The effect then appears a few frames late the first time; an opaque first-sight pipeline still waits.
// With DM_VK_PSO_ASYNC on this mode does nothing (those threads take every draw already)
vklb_draw vka_pso_late = {.depth_write = 1};   // (until a draw fills it: not late)
static _Atomic int g_lb_n;   // the late-draw thread started (1) or not
static _Atomic uint64_t g_lb_linked;   // draws joined on the frame path instead of left out, their two shader parts made already (DM_VK_PSO_JOIN, gfx_obtain)
static int g_lb_on, g_lb_layer;
// DM_VK_PSO_ASYNC_LAYER (restart; default 1, 0 = off: only the blend rule): with the mode on, a draw whose program has a shader of the run-time layer may come late too, whatever
// its blend. Its draws were skipped for seconds until the layer had the shader, and when a layer arrived the programs it completed all made their pipelines on the frame path in
// the same frames, the game standing still for each new one (Turnip: 0.1-0.3 s each on the Thor, as the Peahat's 30 above). Now the scene fills in over the next frames instead;
// a pass into a target the game keeps still waits (vka_pso_redrawn), and a pipeline the cache has is made at once on the frame path as for any late draw
static void lb_conf(void) { g_lb_on = VKA_ENV("DM_VK_PSO_ASYNC_BLEND", 1) != 0 && as_threads() == 0; g_lb_layer = VKA_ENV("DM_VK_PSO_ASYNC_LAYER", 1) != 0; }
int vka_pso_late_on(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, lb_conf); return g_lb_on; }
static void lb_start(void) {
    pthread_t th;
    if (!vka_compiler_thread(&th, as_main, NULL)) { pthread_detach(th); atomic_store(&g_lb_n, 1); }
    VLOGQ(pso, "late blended draws: %s (DM_VK_PSO_ASYNC_BLEND): a draw that blends into its targets and writes no depth or stencil is skipped while its new pipeline is made in the background; "
         "every other draw waits for its pipeline", atomic_load(&g_lb_n) ? "one background thread" : "no thread could be started, every draw waits");
}
static int lb_threads(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, lb_start); return atomic_load(&g_lb_n); }
static int layer_prog(vka_shader *const sh[VKA_NSTAGE]) {
    if (!g_lb_layer) return 0;
    for (int i = 0; i < VKA_NSTAGE; i++) if (vka_shader_from_layer(sh[i])) return 1;
    return 0;
}
// This draw may come late (the pass's rule, vka_pso_redrawn, is the caller's): the mode in effect, not a mesh pipeline, and the rule on the key's blend and the draw's state,
// or a program with a shader of the run-time layer (DM_VK_PSO_ASYNC_LAYER)
static inline int late_draw(vka_shader *const sh[VKA_NSTAGE], const vka_gkey *k) { return !sh[7] && vka_pso_late_on() && (vka_pso_defer > 0 || vklb_late_ok(k, &vka_pso_late) || layer_prog(sh)); }
void vka_pso_async_line(char *out, size_t n) {
    if (!n) return;
    out[0] = 0;
    int blend = as_threads() <= 0;
    if (blend && atomic_load(&g_lb_n) <= 0) return;
    pthread_mutex_lock(&g_as_mu);
    uint64_t cn = g_as_cheap_n, on = g_as_old_n, nn = g_as_needed_n; double cl = cn ? g_as_lat_cheap_ns / 1e6 / cn : 0.0, ol = on ? g_as_lat_old_ns / 1e6 / on : 0.0;
    pthread_mutex_unlock(&g_as_mu);
    if (blend) {
        snprintf(out, n, "late blended draws (DM_VK_PSO_ASYNC_BLEND): %llu skipped while their pipeline was made in the background (%llu pipelines queued, %llu made, %.0f ms in all, "
                 "longest wait from the miss %.0f ms), %llu made on the frame path for targets not drawn every frame (%.0f ms, longest %.0f), %llu joined at the draw from shader parts already made (DM_VK_PSO_JOIN), %llu picked for a waiting draw",
                 (unsigned long long)atomic_load(&g_as_skips), (unsigned long long)atomic_load(&g_as_queued), (unsigned long long)atomic_load(&g_as_made), atomic_load(&g_as_ns) / 1e6,
                 atomic_load(&g_as_lat_max_ns) / 1e6, (unsigned long long)atomic_load(&g_as_kept), atomic_load(&g_as_kept_ns) / 1e6, atomic_load(&g_as_kept_max) / 1e6,
                 (unsigned long long)atomic_load(&g_lb_linked), (unsigned long long)nn);
        return;
    }
    snprintf(out, n, "asynchronous: %llu queued, %llu made (%.0f ms in all, longest wait from the miss %.0f ms), deepest queue %d, draws skipped waiting %llu, "
             "%llu made on the frame path for targets not drawn every frame (%.0f ms, longest %.0f), %llu joined at the draw from shader parts already made (DM_VK_PSO_JOIN); "
             "background compiles %d at once (%s), their gate held the frame's %.0f ms and the speculative ones %.0f ms; "
             "taken %s: %llu cheapest (mean wait %.0f ms), %llu oldest (mean wait %.0f ms), %llu picked for a waiting draw; "
             "compute dispatches that waited for their pipeline %llu, %llu of them not made in time, %.0f ms in all (DM_VK_CS_WAIT_MS)",
             (unsigned long long)atomic_load(&g_as_queued), (unsigned long long)atomic_load(&g_as_made), atomic_load(&g_as_ns) / 1e6, atomic_load(&g_as_lat_max_ns) / 1e6,
             atomic_load(&g_as_depth_max), (unsigned long long)atomic_load(&g_as_skips), (unsigned long long)atomic_load(&g_as_kept), atomic_load(&g_as_kept_ns) / 1e6,
             atomic_load(&g_as_kept_max) / 1e6, (unsigned long long)atomic_load(&g_lb_linked), atomic_load(&g_gate_slots), pso_overlap() ? "ungated: DM_VK_PREWARM_OVERLAP=1" : "by memory, DM_VK_PSO_SLOTS",
             atomic_load(&g_gate_frame_wait_ns) / 1e6, atomic_load(&g_gate_spec_wait_ns) / 1e6,
             g_as_order ? "least cost first, the oldest in turn (DM_VK_PSO_ORDER)" : "in arrival order (DM_VK_PSO_ORDER=0)",
             (unsigned long long)cn, cl, (unsigned long long)on, ol, (unsigned long long)nn,
             (unsigned long long)atomic_load(&g_csw_n), (unsigned long long)atomic_load(&g_csw_late), atomic_load(&g_csw_ns) / 1e6);
}
gval *gfx_obtain(const gkey_full *fk, uint64_t h, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int prewarm, int *made) {
    *made = 0;
    int async = !prewarm && !sh[7] && as_threads() > 0, kept = (async && (vka_pso_defer < 0 || (!vka_pso_redrawn && !vka_pso_defer))) || vka_tf_shader(sh[0]);
    if (kept) async = 0;   // a pass into a target the game keeps: its draws must not be skipped (vka_draw.c pass_redrawn)
    if (!async && !kept && !prewarm && late_draw(sh, k)) {   // DM_VK_PSO_ASYNC_BLEND: a draw that can come late, in a pass the game draws again (else it waits, counted as kept)
        if (vka_pso_defer < 0 || (!vka_pso_redrawn && !vka_pso_defer)) kept = 1; else async = lb_threads() > 0;
    }
    pthread_mutex_lock(&g_mu);
    gval *g = km_get(&g_gfx, fk, h);
    if (g) {
        if (!prewarm) pw_used(g);
        if (g->busy && (prewarm || async)) { pthread_mutex_unlock(&g_mu); return prewarm ? NULL : g; }
        if (g->busy && kept) atomic_fetch_add(&g_as_kept, 1);
        if (g->busy) {
            if (!g->pw) atomic_store_explicit(&g_as_needed, g, memory_order_relaxed);
            uint64_t t0 = now_ns();
            busy_wait(g);
            if (kept) kept_time(t0);
            if (!g->pw) atomic_store_explicit(&g_as_needed, NULL, memory_order_relaxed);
        }
        pthread_mutex_unlock(&g_mu);
        return g;
    }
    g = calloc(1, sizeof *g); g->busy = 1; g->pw = (uint8_t)(prewarm != 0); g->tid = prewarm ? gettid() : 0; g->pw_hash = prewarm ? g_pw_build_hash : 0; km_put(&g_gfx, fk, h, g);
    pthread_mutex_unlock(&g_mu);
    uint64_t t_make = now_ns();
    if (async) {
        pc_open();
        VkPipeline p = VK_NULL_HANDLE; int ready = gpl_on() && VKA_ENV("DM_VK_PSO_JOIN", 1) && parts_known(sh, lay, k);
        pstate *P = ready ? NULL : calloc(1, sizeof *P);
        uint64_t id[2];
        if (P && gpl_on() && (!sh[4] || sh[3] || parts_on()) && !crash_skip_sh(sh, id) && pstate_fill(P, sh, lay, k)) {   // (the cache-only try needs pipelineCreationCacheControl, which GPL is on with)
            P->ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
            uint64_t t0 = now_ns();
            int bs = build_begin("graphics pipeline (cache probe)", 0, 0, id);
            VkResult r = pc_graphics(g_pc, &P->ci, &p);
            build_end(bs);
            uint64_t dns = now_ns() - t0;
            if (r != VK_SUCCESS) p = VK_NULL_HANDLE;
            if (r < 0) vka_rp_refused(P->ci.renderPass, r);   // (a refusal, not VK_PIPELINE_COMPILE_REQUIRED)
            pthread_mutex_lock(&g_mu);
            if (p) { g_ngfx++; g_made++; g_frame_made++; g_probe_hit++; g_create_ms += dns / 1e6; } else { g_probe_miss++; g_probe_miss_ns += dns; }
            g_create_ns += dns;
            pthread_mutex_unlock(&g_mu);
            // DM_VK_PSO_JOIN (live, 1): when both shader parts exist (made this run for another state, or in the driver's cache from an earlier one), the join compiles no
            // shader (Turnip on the Adreno 740: 0.02 ms, 0.19 at most, the tries 0.05 ms each), so the draw is made now instead of left out. About half of the pipelines
            // queued here were such joins (1,104 of 41 device logs: 53 % ready within 7 ms of the miss). A driver that compiles before it answers a cache-only try shows it
            // in the try above (DRV_PROBE_NS): there only parts made this run are used
            // Turnip answers before it compiles (tu_pipeline.cc: VK_PIPELINE_COMPILE_REQUIRED), so there a slow try is only this thread waiting for a core
            enum { DRV_PROBE_NS = 2000000 };
            if (!p && !P->mesh && !k->exclusive && !k->own_pos && !k->conservative && !k->representative && VKA_ENV("DM_VK_PSO_JOIN", 1)) {
                gpl_parts G; VkPipeline part[2]; uint32_t np = 0; gpl_keys(P, k, &G); const int quick = V.driver_id == VK_DRIVER_ID_MESA_TURNIP || dns < DRV_PROBE_NS;
                ready = quick ? gpl_shader_parts(P, &G, part, &np, PART_CACHED) || parts_load(P, k, &G, 1) : gpl_ready(&G);
                if (!ready && !quick) atomic_fetch_add(&g_late[LATE_PROBE], 1);
            }
        }
        if (ready) gfx_build(g, len, sh, lay, k, 0, 2, t_make);   // (published before it returns: never skipped. P still holds the shaders' modules, so they are not made a second time)
        pstate_free(P);
        if (p) {
            pw_note(VKA_PW_GFX, sh, k, (uint32_t)(len - offsetof(gkey_full, k)), now_ns() - t_make); pw_explain(VKA_PW_GFX, sh, k, (uint32_t)(len - offsetof(gkey_full, k)), (now_ns() - t_make) / 1e6, 0, " on the frame path", "");
            pthread_mutex_lock(&g_mu); __atomic_store_n(&g->p, p, __ATOMIC_RELEASE); __atomic_store_n(&g->busy, 0, __ATOMIC_RELEASE); pthread_cond_broadcast(&g_busy_cv); pthread_mutex_unlock(&g_mu);
            *made = 1;
            return g;
        }
        if (ready) { atomic_fetch_add(&g_lb_linked, 1); *made = 1; return g; }
        as_queue(g, len, sh, lay, k, t_make);
        *made = 1;
        return g;
    }
    if (kept) atomic_fetch_add(&g_as_kept, 1);
    gfx_build(g, len, sh, lay, k, prewarm, 0, t_make);
    if (kept) kept_time(t_make);
    *made = 1;
    return g;
}
// A new entry g (busy) made and published. async: 1 a frame-path miss made on a background thread (as_main): linked from parts like the frame path, its time not the
// frame's; 2 on the frame path, gfx_obtain's cache-only try having just missed (a late draw whose shader libraries are made already): not tried again
static void gfx_build(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int prewarm, int async, uint64_t t_make) {
    pc_open();
    uint64_t compile_start = now_ns();
    VkPipeline p = VK_NULL_HANDLE; int linked = 0, bg = async == 1, ready = -1;   // ready: a frame-path link's shader libraries were made already (-1: no such link)
    pstate *P = calloc(1, sizeof *P);
    if (P && !prewarm && gpl_on() && VKA_ENV("DM_VK_PSO_JOIN", 1) && (t_known = parts_known(sh, lay, k))) {   // (the whole pipeline follows from the optimizer's thread, from the driver's cache when it is there)
        if (pstate_fill(P, sh, lay, k)) p = gpl_link(P, k, NULL);
        t_known = NULL;
        if (p) { uint64_t d = now_ns() - compile_start; linked = 1; pthread_mutex_lock(&g_mu); g_ngfx++; g_create_ms += d / 1e6; if (!bg) { g_frame_made++; g_create_ns += d; } pthread_mutex_unlock(&g_mu); }
        else { pstate_free(P); P = calloc(1, sizeof *P); }
    }
    if (!p && P && pstate_fill(P, sh, lay, k)) {   // (else logged by vka_shader_module)
        // These raster overrides use the full pipeline. Keep these
        // whole until the pre-raster library and its key carry the same state.
        if (bg && gpl_on() && (!P->generated || parts_on()) && !P->mesh && !k->exclusive && !k->own_pos && !k->conservative && !k->representative) {
            uint64_t t1 = now_ns();
            p = gpl_link(P, k, NULL);
            if (p) { linked = 1; pthread_mutex_lock(&g_mu); g_ngfx++; g_create_ms += (now_ns() - t1) / 1e6; pthread_mutex_unlock(&g_mu); }
        }
        else if (!prewarm && !bg && gpl_on() && (!P->generated || parts_on()) && !P->mesh && !k->exclusive && !k->own_pos && !k->conservative && !k->representative) {   // (a mesh pipeline is made whole: the libraries here are cut for vertex input pipelines)
            // The pipeline cache may already hold the optimized one (made in an earlier run): then it is made at once (a fraction of a millisecond), else linked from parts
            VkResult r = VK_PIPELINE_COMPILE_REQUIRED; uint64_t dns = 0, id[2];
            if (async != 2 && !crash_skip_sh(sh, id)) {
                P->ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
                uint64_t t0 = now_ns();
                int bs = build_begin("graphics pipeline (cache probe)", 0, 0, id);
                r = pc_graphics(g_pc, &P->ci, &p);
                build_end(bs);
                P->ci.flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
                if (r < 0) vka_rp_refused(P->ci.renderPass, r);   // (a refusal, not VK_PIPELINE_COMPILE_REQUIRED)
                dns = now_ns() - t0;
            }
            if (r == VK_SUCCESS && p) { pthread_mutex_lock(&g_mu); g_ngfx++; g_made++; g_frame_made++; g_probe_hit++; g_create_ms += dns / 1e6; g_create_ns += dns; pthread_mutex_unlock(&g_mu); }
            else {
                // A miss that took long: the driver compiled before answering COMPILE_REQUIRED (the try then costs a compile and saves nothing)
                if (async != 2) { pthread_mutex_lock(&g_mu); g_probe_miss++; g_probe_miss_ns += dns; g_create_ns += dns; pthread_mutex_unlock(&g_mu); }
                p = VK_NULL_HANDLE;
                uint64_t t1 = now_ns();
                p = gpl_link(P, k, la_on() ? &ready : NULL);
                if (ready >= 0) { atomic_fetch_add(&g_la_flinks, 1); if (ready) atomic_fetch_add(&g_la_fready, 1); }
                if (p) { uint64_t d2 = now_ns() - t1; linked = 1; pthread_mutex_lock(&g_mu); g_ngfx++; g_frame_made++; g_create_ms += d2 / 1e6; g_create_ns += d2; pthread_mutex_unlock(&g_mu); }
                else { uint64_t d2 = now_ns() - t1; pthread_mutex_lock(&g_mu); g_create_ns += d2; pthread_mutex_unlock(&g_mu); }   // the refused parts' time is the frame's too
            }
        }
        if (!p && !linked) p = full_pipeline(P, sh, prewarm ? " (prewarm)" : bg ? " in the background (asynchronous)" : NULL);
    }
    pstate_free(P);
    if (!prewarm) { int kind; vka_shader *s5[5]; pw_slots(sh, s5, &kind);
                    // With the libraries made ahead, the frame path's line says whether its program was known before this pipeline (pw_note adds it) and whether the link
                    // found its shader libraries made
                    char extra[96] = "";
                    if (!bg && kind == VKA_PW_GFX && la_on()) {
                        uint64_t k5[5]; for (int i = 0; i < 5; i++) k5[i] = !s5[i] ? 0 : vka_shader_is_variant(s5[i]) ? s5[i]->e->key : s5[i]->key;
                        snprintf(extra, sizeof extra, "; program %s%s", la_known(k5) ? "known before" : "new", ready < 0 ? "" : ready ? ", shader libraries ready" : ", shader libraries compiled");
                    }
                    if (p) pw_note(kind, s5, k, (uint32_t)(len - offsetof(gkey_full, k)), now_ns() - compile_start);
                    pw_explain(kind, s5, k, (uint32_t)(len - offsetof(gkey_full, k)), (now_ns() - t_make) / 1e6, linked, bg ? " in the background" : " on the frame path", extra); }
    pthread_mutex_lock(&g_mu);
    __atomic_store_n(&g->linked, (uint8_t)linked, __ATOMIC_RELEASE); __atomic_store_n(&g->p, p, __ATOMIC_RELEASE); __atomic_store_n(&g->busy, 0, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&g_busy_cv);
    pthread_mutex_unlock(&g_mu);
    if (linked && !bg) atomic_store(&g_opt_burst, now_ns());
    if (linked) opt_queue(g, sh, lay, k);
}
static VkPipeline graphics_from_cache(VkPipelineCache cache, VkPipelineCreateFlags flags, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {
    VkPipeline p = VK_NULL_HANDLE;
    pstate *P = calloc(1, sizeof *P);
    uint64_t id[2];
    if (P && !crash_skip_sh(sh, id) && pstate_fill(P, sh, lay, k)) {
        P->ci.flags |= flags;
        int bs = build_begin(NULL, 0, 0, id);
        if (pc_graphics(cache, &P->ci, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
        build_end(bs);
    }
    pstate_free(P);
    return p;
}
// A speculative build over the maps' share (gate_enter's cached): the whole pipeline, made only if the driver's pipeline cache holds it
// (FAIL_ON_PIPELINE_COMPILE_REQUIRED: nothing is compiled), and entered in the map already made, so that no draw waits for it or meets it unmade.
// 1: the key has its entry (*made: this call made it); 0: the cache lacks it or it cannot be made this way: the caller's to compile or to leave
int gfx_cached(const gkey_full *fk, uint64_t h, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int *made) {
    *made = 0;
    pthread_mutex_lock(&g_mu); int have = km_get(&g_gfx, fk, h) != NULL; pthread_mutex_unlock(&g_mu);
    if (have) return 1;
    pc_open();
    uint64_t t0 = now_ns();
    VkPipeline p = graphics_from_cache(g_pc, VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, sh, lay, k);
    if (!p) return 0;
    gval *g = calloc(1, sizeof *g);
    pthread_mutex_lock(&g_mu);
    int mine = g && !km_get(&g_gfx, fk, h);   // (else a draw made it meanwhile: that one stays)
    if (mine) { g->p = p; g->pw = 1; g->pw_hash = g_pw_build_hash; km_put(&g_gfx, fk, h, g); g_ngfx++; g_made++; g_create_ms += (now_ns() - t0) / 1e6; }
    pthread_mutex_unlock(&g_mu);
    if (!mine) { int there = g != NULL; free(g); vk.vkDestroyPipeline(V.dev, p, NULL); return there; }
    *made = 1; return 1;
}
_Thread_local int vka_pso_wait;   // set by the pipeline calls of a draw or dispatch: the NULL they return is a pipeline still being made on the asynchronous threads (not a refusal), vka.h
static inline VkPipeline gval_use(gval *g) {
    vka_pso_wait = 0;
    if (!g) return VK_NULL_HANDLE;
    if (__atomic_load_n(&g->linked, __ATOMIC_ACQUIRE)) { atomic_fetch_add_explicit(&g_hy_draws, 1, memory_order_relaxed); __atomic_fetch_add(&g->drawn, 1, __ATOMIC_RELAXED); }
    VkPipeline p = __atomic_load_n(&g->p, __ATOMIC_ACQUIRE);
    if (!p) {
        if (__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE)) { atomic_fetch_add_explicit(&g_as_skips, 1, memory_order_relaxed); vka_pso_wait = 1; }
        else p = __atomic_load_n(&g->p, __ATOMIC_ACQUIRE);   // the worker may have published p between the first read and clearing busy
    }
    return p;
}
VkPipeline vka_gfx_pipeline(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {
    static gkey_full fk, last; static gval *last_g;
    // With vertex input dynamic state the key's static vertex input (va, vb: two thirds of it) stays zero: only what comes before it is hashed and compared with the
    // previous draw's key (draws in a row often share their pipeline). The entry's pipeline is read at each draw: the optimized one replaces a linked one in place
    size_t len = k->vin_static ? sizeof fk : offsetof(gkey_full, k.va);
    memset(&fk, 0, len);   // (the rest stays zero: vin_static is the device's, the same for every key)
    memcpy(fk.sh, sh, sizeof fk.sh); fk.layout = lay->layout; memcpy(&fk.k, k, len - offsetof(gkey_full, k));
    // Identical pipeline keys can span different targets. A busy hit in a pass the game keeps must take gfx_obtain's wait path.
    // The blend worker also needs the current draw's permission to come late. A finished hit needs neither check.
    if (last_g && !memcmp(&fk, &last, len)
        && (!__atomic_load_n(&last_g->busy, __ATOMIC_ACQUIRE)
            || (vka_pso_defer >= 0 && (vka_pso_redrawn || vka_pso_defer) && (!atomic_load_explicit(&g_lb_n, memory_order_relaxed) || late_draw(sh, k))))) return gval_use(last_g);
    int made;
    gval *g = gfx_obtain(&fk, fnv(&fk, len, 1469598103934665603ull), len, sh, lay, k, 0, &made);
    memcpy(&last, &fk, len); last_g = g;
    return gval_use(g);
}
typedef struct { uint64_t hit, miss, unknown, typed, create_ns, failed; } cs_feedback;
static cs_feedback g_cs_feedback[CS_PATHS];
static pthread_mutex_t g_cs_feedback_mu = PTHREAD_MUTEX_INITIALIZER;

void cs_measure(unsigned path, VkPipelineCreationFeedback fb, VkResult result, uint64_t ns, int typed) {
    pthread_mutex_lock(&g_cs_feedback_mu);
    cs_feedback *s = &g_cs_feedback[path];
    if (result == VK_SUCCESS) {
        if (!(fb.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT)) s->unknown++;
        else if (fb.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) s->hit++;
        else s->miss++;
        s->typed += typed;
        s->create_ns += ns;
    } else {
        s->failed++;
    }
    pthread_mutex_unlock(&g_cs_feedback_mu);
}

__attribute__((visibility("default"))) void nxhost_compute_feedback(uint64_t values[6]) {
    pthread_mutex_lock(&g_cs_feedback_mu);
    cs_feedback s = g_cs_feedback[CS_FRAME];
    pthread_mutex_unlock(&g_cs_feedback_mu);
    values[0] = s.hit; values[1] = s.miss; values[2] = s.unknown;
    values[3] = s.typed; values[4] = s.create_ns; values[5] = s.failed;
}

void vka_compute_report_log(void) {
    cs_feedback snap[CS_PATHS];
    pthread_mutex_lock(&g_cs_feedback_mu);
    memcpy(snap, g_cs_feedback, sizeof snap);
    pthread_mutex_unlock(&g_cs_feedback_mu);
    const char *paths[] = {"frame", "async", "preparation"};
    for (unsigned i = 0; i < CS_PATHS; i++) {
        cs_feedback s = snap[i];
        if ((s.hit || s.miss || s.unknown || s.failed) && (LOG_ON(pso) || vka_hung()))
            VLOG("compute cache report: %s hit=%llu miss=%llu unknown=%llu typed=%llu create_ms=%.1f failed=%llu",
                 paths[i], (unsigned long long)s.hit, (unsigned long long)s.miss, (unsigned long long)s.unknown,
                 (unsigned long long)s.typed, s.create_ns / 1e6, (unsigned long long)s.failed);
    }
}
// The order of the bindings, before any shader is made (vka_vs_base; part_layout_of)
int vka_importing;
_Atomic int vka_cache_full;
void vka_order_init(void) {
    const vka_part_options opt = pre_layout_on() ? vka_parts_options() : (vka_part_options){0};
    const int order = opt.order;
    V.paired_fs = V.paired_fs && opt.paired_fs;
    V.raw_pages = opt.raw_pages && V.driver_id == VK_DRIVER_ID_MESA_TURNIP &&
                  VKA_ENV("DM_VK_RAWLOAD", 1) == 1 && VKA_ENV("DM_VK_RAWGROUP", 1) == 1;
    vka_free_parts = pre_layout_on() && VKA_ENV("DM_VK_FREE_PARTS", order == 2 && V.ssbo_units) != 0;
    if (!V.ssbo_units) V.ssbo_units = 1;   // (the switch alone, on a driver of other sizes: a test)
    vka_vs_base = pre_layout_on() && !vka_free_parts && VKA_ENV("DM_VK_PIXEL_FIRST", order != 0) ? VKA_VS_LAST : 0;
    if (vka_free_parts) VLOGQ(pso, "descriptors: the pixel shader's start at a fixed place, so its shader parts fit every vertex shader (DM_VK_FREE_PARTS)");
    if (vka_vs_base) VLOGQ(pso, "descriptors: the pixel shader's come first (DM_VK_PIXEL_FIRST)");
}
VkPipeline vka_cs_pipeline_frame(vka_shader *cs, const vka_layout *lay) { int made; return cs_obtain(cs, lay, 0, &made, 0, 0, 1); }
VkPipeline vka_cs_pipeline_img(vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask) { int made; return cs_obtain(cs, lay, 0, &made, umask, smask, 1); }
#endif
