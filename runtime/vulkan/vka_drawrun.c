// Vertex input and descriptor binding, including runs of instanced draws.
#if defined(__ANDROID__)
#include "vka_draw_ctx.h"
// Vertex input: an attribute per input location the vertex shader reads (Location = NVN attribute index), each from its stream; an input no attribute feeds reads the
// default buffer (vka_vdef.h, at binding VI.zb with stride 0): (0, 0, 0, 1.0) as raw words when the attribute is absent, zeros when its format is not mapped.
// With VK_EXT_vertex_input_dynamic_state the descriptions are set per draw, else they go into the pipeline key
static struct { VkVertexInputBindingDescription2EXT b[33]; VkVertexInputAttributeDescription2EXT a[32]; uint32_t nb, na, used, zb; int zero; } VI;
static uint32_t g_vi_ser;   // raised at each vin_build: VI may have changed
static void vin_build(const vka_dstate *d, const vka_shader *vs, vka_gkey *k) {
    VI.nb = VI.na = VI.used = 0; VI.zero = 0; g_vi_ser++;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    uint32_t defaults = 0;
#endif
    VI.zb = V.max_vin_bindings > 32 ? 31 : V.max_vin_bindings > 16 ? V.max_vin_bindings - 1 : 15;   // the default buffer's binding: past the 16 streams when the device has room
    for (uint32_t loc = 0; loc < 32; loc++) {
        if (!(vs->e->vin_mask >> loc & 1)) continue;
        int want = (int)(vs->e->vin_types >> (2 * loc) & 3), changed = 0, retype = 0;
        const va_st *a = (int)loc < d->nattr ? &d->attr[loc] : NULL;
        VkFormat f = a && a->fmt ? vin_device(vin_format(a->fmt, want, &changed, &retype)) : VK_FORMAT_UNDEFINED;
        if (V.vin_raw && retype != VIN_CONVERT) retype = 0;
        // An integer input fed another class: the translator declares an input an integer when the shader only moves its bits, and Maxwell's fetch gives those of the float a UNORM format
        // decodes to (a SINT one's sign in every bit). Where the fetch goes by the format alone the attribute's own format gives them.
        // ponytail: elsewhere the bits stay those of the integer of that width (the red line below); the reverse of vka_spv_vin_retype when a log shows it
        if (V.vin_raw && changed && want != DMSH_VK_TYPE_FLOAT) { int c, r; VkFormat own = vin_device(vin_format(a->fmt, DMSH_VK_TYPE_FLOAT, &c, &r)); if (own && r != VIN_CONVERT) { f = own; changed = 0; } }
        if (retype == DMSH_VK_TYPE_UINT) k->vin_u |= 1u << loc; else if (retype == DMSH_VK_TYPE_SINT) k->vin_s |= 1u << loc; else if (retype == VIN_CONVERT) { k->vin_u |= 1u << loc; k->vin_s |= 1u << loc; }
        if (a && a->fmt && !f) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("vertex attribute format %#x is not mapped: the input reads zeros", a->fmt); }   // (absent: (0, 0, 0, 1.0))
        if (changed) { static uint64_t seen[4]; unsigned b = a->fmt & 255; if (!(seen[b >> 6] >> (b & 63) & 1)) { seen[b >> 6] |= 1ull << (b & 63);
            VRED("vertex attribute format %#x feeds a %s input: bound as VkFormat %d of that class (values may differ from Maxwell's fetch)", a->fmt, want == 0 ? "float" : want == 1 ? "sint" : "uint", f); } }
        if (!f) {
            f = want == DMSH_VK_TYPE_UINT ? VK_FORMAT_R32G32B32A32_UINT : want == DMSH_VK_TYPE_SINT ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT;
            // 4 x 32 bits of the input's type: the words unchanged (W = 0x3f800000 for integer inputs too, vka_vdef.h)
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
            defaults |= 1u << VI.na;
#endif
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, loc, VI.zb, f, vka_vdef_offset(a ? a->fmt : 0)};
            VI.zero = 1; continue;
        }
        uint32_t st = a->stream & 15;
        VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, loc, st, f, a->offset};
        VI.used |= 1u << st;
    }
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // On a 16-binding device the default vector may share the preferred
    // slot with a real stream. Move only the default attributes to a free slot.
    if (defaults && (VI.used >> VI.zb & 1u)) {
        uint32_t available = ~VI.used & ((1u << VI.zb) - 1u);
        if (available) {
            VI.zb = (uint32_t)__builtin_ctz(available);
            for (; defaults; defaults &= defaults - 1) VI.a[__builtin_ctz(defaults)].binding = VI.zb;
        }
    }
#endif
    for (uint32_t st = 0; st < 16; st++) if (VI.used >> st & 1) {
        uint32_t div = d->stream[st].divisor;
        if (div > 1 && !V.divisor) { VRED_ONCE("instance divisor %u and no vertexAttributeInstanceRateDivisor: drawn with divisor 1", div); div = 1; }
        VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, st, d->stream[st].stride,
                                                               div ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX, div ? div : 1};
    }
    if (VI.zero) VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, VI.zb, 0, VK_VERTEX_INPUT_RATE_VERTEX, 1};
    if (!V.vin_dyn) {
        k->vin_static = 1;
        for (uint32_t i = 0; i < VI.na; i++) { uint32_t l = VI.a[i].location; k->va[l].fmt = VI.a[i].format; k->va[l].offset = VI.a[i].offset; k->va[l].binding = (uint8_t)VI.a[i].binding; k->va[l].used = 1; }
        for (uint32_t i = 0; i < VI.nb; i++) { uint32_t b = VI.b[i].binding; k->vb[b].stride = VI.b[i].stride; k->vb[b].divisor = VI.b[i].inputRate ? VI.b[i].divisor : 0; k->vb[b].used = 1; }
    }
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// The vertex buffers the command buffer holds (slot: buffer, offset, size): a draw binds only the slots that changed, consecutive ones in one call. Vulkan keeps vertex
// buffer bindings across pipeline binds and passes for the life of the command buffer; forgotten with the dynamic state (vka_dyn_invalidate: a new command buffer or
// part). Profile p2: vin_bind was 13 % of the replay thread, one vkCmdBindVertexBuffers2 a stream a draw. DM_VK_VB_FILTER=0 (live): every slot every draw
// Gathered vertex bytes belong only to this draw. Recheck any short binding.
static struct { uint32_t mask; int pending; geometry_epoch epoch; vka_span span[16]; } VG;
#endif
static struct { int valid, vin_stale; VkBuffer b[33]; VkDeviceSize o[33], sz[33]; uint32_t vnb, vna; VkVertexInputBindingDescription2EXT vb[33]; VkVertexInputAttributeDescription2EXT va[32]; } VB;
static void vb_set(uint32_t slot, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, uint32_t *n0, uint32_t *nn, VkBuffer *rb, VkDeviceSize *ro, VkDeviceSize *rs) {
    if (slot >= 33) return;
    if (VB.valid && g_vb_filter && VB.b[slot] == b && VB.o[slot] == o && VB.sz[slot] == sz) return;
    VB.b[slot] = b; VB.o[slot] = o; VB.sz[slot] = sz;
    if (*nn && *n0 + *nn != slot) { vk.vkCmdBindVertexBuffers2(g_draw_cb, *n0, *nn, rb, ro, rs, NULL); *nn = 0; }   // a run ends: bound in one call
    if (!*nn) *n0 = slot;
    rb[*nn] = b; ro[*nn] = o; rs[*nn] = sz; (*nn)++;
}
static inline void vin_descriptions(void) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    VG.pending = 0;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    // Instance runs can come here without vin_bind_kept. A descriptor
    // update between gather and bind may have retired the whole group.
    if (VG.mask && !geometry_current(&VG.epoch)) VG.mask = 0;
#endif
#endif
    if (!VB.valid) memset(&VB, 0, sizeof VB);
    // The vertex input state too only when it changed (it was set every draw: up to 65 descriptions copied into the encoder's ring and the driver), and again after
    // every pipeline bind: Vulkan keeps dynamic vertex input across vkCmdBindPipeline, but drivers have lost it there before (hardening; the buffers stay filtered)
    if (V.vin_dyn) {
        int same = VB.valid && !VB.vin_stale && g_vb_filter && VB.vnb == VI.nb && VB.vna == VI.na && !memcmp(VB.vb, VI.b, VI.nb * sizeof *VI.b) && !memcmp(VB.va, VI.a, VI.na * sizeof *VI.a);
        if (!same) { vk.vkCmdSetVertexInputEXT(g_draw_cb, VI.nb, VI.b, VI.na, VI.a); VB.vnb = VI.nb; VB.vna = VI.na; memcpy(VB.vb, VI.b, VI.nb * sizeof *VI.b); memcpy(VB.va, VI.a, VI.na * sizeof *VI.a); }
        VB.vin_stale = 0;
    }
}
static void vin_bind(const vka_dstate *d) {
    vin_descriptions();
    VkBuffer rb[33]; VkDeviceSize ro[33], rs[33]; uint32_t n0 = 0, nn = 0;
    for (uint32_t st = 0; st < 16; st++) if (VI.used >> st & 1) {   // each stream at its address, as far as it is bound and placed
        VkBuffer b = g_zero.buf; VkDeviceSize o = g_zero.off, sz = 65536;
        uint64_t addr = d->vbuf[st].address, size = d->vbuf[st].size;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (VG.mask & (1u << st)) {
            vb_set(st, VG.span[st].buf, VG.span[st].off, size, &n0, &nn, rb, ro, rs);
            continue;
        }
#endif
        if (addr) { VkBuffer cb; VkDeviceSize co; uint64_t run = vka_addr_run(addr, size ? size : 1ull << 30, &cb, &co);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
                    // Unplacement waits for reserved fences only. Inline replay has
                    // no reservation until commit, so keep its existing fallback.
                    if (!run && size && addr <= UINT64_MAX - size && vka_rp_prep_fence()) {
                        uint64_t pages = nvn_sparse_gen(), segments = vka_mem_gen(), physical;
                        if (vka_buffer_run(addr, size, &cb, &co, &physical) == size &&
                            physical <= UINT64_MAX - size && physical != addr &&
                            !(UB.n && vka_ub_overlaps(physical, size)) &&
                            pages == nvn_sparse_gen() && segments == vka_mem_gen()) run = size;
                    }
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
                    // A transfer would end the current pass. A native alias
                    // can still represent the current pages at bind time.
                    if (!run && size && size <= (1ull << 30) && vka_rp_prep_fence()) {
                        if (nvn_sparse_buffer_candidate(addr)) {
                            VG.pending = 1;
                            if (!UB.n && vka_geometry_view(addr, size, 1, 0, &cb, &co)) {
                                run = size;
                                static uint64_t restored;
                                ++restored;
                                if (!(restored & (restored - 1)))
                                    VLOG("geometry vertex refresh #%llu stream %u bytes %llu",
                                        (unsigned long long)restored, st, (unsigned long long)size);
                            }
                        }
                    }
#endif
                    if (size && run < size && size <= NVN_INDEX_GATHER_BYTES) VG.pending = 1;
#endif
                    if (run) { b = cb; o = co; sz = run; late_note(0, 100, (int)st, addr, size); }   // (stage 100: a vertex stream)
                    else {
                        geometry_miss(size ? GEO_VERTEX : GEO_VERTEX_UNKNOWN, addr, size, 1);
                        VRED_ONCE("vertex stream at %#llx is not in placed guest RAM: it reads zeros", (unsigned long long)addr);
                    }
        }
        vb_set(st, b, o, sz, &n0, &nn, rb, ro, rs);
    }
    if (VI.zero) vb_set(VI.zb, g_vdef.buf, g_vdef.off, VKA_VDEF_SIZE, &n0, &nn, rb, ro, rs);
    if (nn) vk.vkCmdBindVertexBuffers2(g_draw_cb, n0, nn, rb, ro, rs, NULL);
    VB.valid = 1;
}
// The vertex input unchanged since the last draw (DM_VK_VIN_SKIP, live from the next submission, default 1; 0: built and compared every draw, as before). With vertex input
// dynamic state the descriptions (VI) are a function of the vertex shader and the attribute and stream records alone (vin_build), so a draw with the same shader and no
// such record since (d->s_vfmt) keeps VI and the key's retyped inputs (VC). And vin_bind of an unchanged VI, with no vertex buffer record since (d->s_vbuf) and no segment
// come or gone (vka_mem_gen: the address lookups), into a command buffer that holds what the last vin_bind bound (VB.valid, no pipeline bind since: vin_stale), sets and
// binds nothing (every slot equal to the bound one, DM_VK_VB_FILTER), so it is not run (VBC). Any other vin_bind (an instanced run's) forgets VBC
uint64_t g_vin_kept, g_vin_built, g_vb_kept, g_vb_bound;
static struct { int valid; const vka_shader *vs; uint64_t s_vfmt; uint32_t vin_u, vin_s; } VC;
static struct { int valid; uint32_t ser; uint64_t s_vbuf, mg; } VBC;
static void vin_build_kept(const vka_dstate *d, const vka_shader *vs, vka_gkey *k) {
    if (g_vin_skip && V.vin_dyn && VC.valid && VC.vs == vs && VC.s_vfmt == d->s_vfmt) { k->vin_u = VC.vin_u; k->vin_s = VC.vin_s; g_vin_kept++; return; }
    vin_build(d, vs, k); g_vin_built++;
    VC.valid = 1; VC.vs = vs; VC.s_vfmt = d->s_vfmt; VC.vin_u = k->vin_u; VC.vin_s = k->vin_s;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
static void vertex_gather(const vka_dstate *d) {
    static uint64_t pages;
    VG.mask = 0;
    if (!VI.used || !vka_rp_prep_fence()) return;
    uint64_t sg = nvn_sparse_gen();
    if (!VG.pending && VB.valid && VBC.valid && VBC.ser == g_vi_ser && VBC.s_vbuf == d->s_vbuf &&
        VBC.mg == vka_mem_gen() && pages == sg) return;
    pages = sg;
    // A mapping can change while preparing a later stream. Re-resolve the
    // group once in that case. Never bind scratch from two generations.
    for (int attempt = 0; attempt < 2; ++attempt) {
        geometry_epoch batch = {0};
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        int copied = 0;
#endif
        for (uint32_t streams = VI.used; streams; streams &= streams - 1) {
            unsigned st = (unsigned)__builtin_ctz(streams);
            uint64_t a = d->vbuf[st].address, n = d->vbuf[st].size;
            if (!a || !n) continue;
            vka_span s = {0};
            // Restrict reuse to bytes already gathered for this draw. A partial
            // overlap still needs its own placement and pool checks.
            for (uint32_t prior = VG.mask; prior; prior &= prior - 1) {
                unsigned i = (unsigned)__builtin_ctz(prior);
                uint64_t base = d->vbuf[i].address, size = d->vbuf[i].size;
                if (a < base || n > size || a - base > size - n) continue;
                s = VG.span[i];
                s.off += a - base;
                if (s.ptr) s.ptr += a - base;
                break;
            }
            if (!s.buf) geometry_gather(a, n, 1, 0, 1, &batch, &s);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
            if (s.buf && s.ptr) copied = 1;
            if (!s.buf && !UB.n) {
                VkBuffer buf; VkDeviceSize off;
                if (nvn_sparse_buffer_candidate(a) && vka_buffer_run(a, n, &buf, &off, NULL) != n) {
                    geometry_epoch now = {vka_rp_fence(), nvn_sparse_gen(), vka_mem_gen(), nvn_pool_fin()};
                    if (vka_geometry_view(a, n, 1, 0, &s.buf, &s.off) && !VG.mask) batch = now;
                }
            }
#endif
            if (s.buf) { VG.span[st] = s; VG.mask |= 1u << st; }
        }
        if (!VG.mask) return;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        if (copied) vka_barrier(g_draw_cb);
#else
        vka_barrier(g_draw_cb);
#endif
        VBC.valid = 0;
        if (geometry_current(&batch)) { VG.epoch = batch; return; }
        VG.mask = 0;
    }
}
#endif
static void vin_bind_kept(const vka_dstate *d) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // A remap can leave the same Vulkan segments and vertex records in place.
    static uint64_t pages;
    static int reserved;
    uint64_t now = nvn_sparse_gen();
    int have_fence = !!vka_rp_prep_fence();
    if (VG.mask && !geometry_current(&VG.epoch)) VG.mask = 0;
    if (pages != now || reserved != have_fence) {
        VBC.valid = 0; pages = now; reserved = have_fence;
    }
#endif
    uint64_t mg = vka_mem_gen();
    if (g_vin_skip && V.vin_dyn && g_vb_filter && VB.valid && !VB.vin_stale && VBC.valid && VBC.ser == g_vi_ser && VBC.s_vbuf == d->s_vbuf && VBC.mg == mg) { g_vb_kept++; return; }
    vin_bind(d); g_vb_bound++;
    VBC.valid = 1; VBC.ser = g_vi_ser; VBC.s_vbuf = d->s_vbuf; VBC.mg = mg;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    if (VG.mask || VG.pending) VBC.valid = 0;
#else
    if (VG.mask) VBC.valid = 0;
#endif
#endif
}
static inline void draw_bind_pipeline(VkPipeline p, const vka_dstate *d) {
    vk.vkCmdBindPipeline(g_draw_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    DY.pipe = p;
    // Adreno 740 can lose a held wide width across a triangle pipeline. Restore it even on a late instancing fallback.
    // Changed widths and a fresh command buffer get their normal dynamic setter below.
    if (d->line_width != 1.0f && DY.valid && g_dyn_filter && DY.line_width == d->line_width)
        vk.vkCmdSetLineWidth(g_draw_cb, d->line_width);
}
// ---------- Instanced runs (DM_VK_INSTANCE) ----------
// Donkey Kong Bananza draws many objects as runs of draws that repeat one mesh (the same pipeline, index range, base vertex and vertex streams) and differ only in where one
// 256-byte uniform block sits: the object's constants, read by the vertex shader and by the pixel shader through one binding each, moved by the same amount (a third of the
// level's draws, in runs of 32 on average). On an Adreno 740 (AYN Odin 2 Portal) every draw costs the GPU about 1-1.5 us however small, so such a run
// is drawn as one instanced draw: from its second draw on, the shaders are instanced variants (vka_spv_instance: the block read at data[i + d], d per instance
// from a uint vertex input at location 30, passed to the pixel shader as a flat input), the block is bound as a window from the run's first offset, and each further draw
// only writes its d into the run's table (an instance-rate vertex buffer) and raises the instance count of the run's indirect draw, in host-visible memory before the
// submission. A draw joins only when nothing was recorded since the run's last one (the encoder's call count): anything else closes the run and the draw is drawn alone.
// Variants are rewritten from the library's SPIR-V when a run first asks for them; a pair without both is never instanced. DM_VK_INSTANCE=1 turns the runs on (live; off by default)
uint64_t vka_enc_total(void);
int vka_enc_on(void);
enum { INST_LOC = 30, INST_BIND = 31, INST_CAP = 256 };
_Static_assert(INST_LOC == 30 && INST_BIND == 31, "inst_device_ok checks the device limits against these");
typedef struct { uint32_t binding, type; uint64_t a, b, c; } ikw;   // a write as compared: buffer, offset, range / sampler, view, layout
typedef struct {
    int valid; VkPipeline p; VkBuffer ib; VkDeviceSize io; VkIndexType it; uint32_t cnt, cut; int32_t bv; uint64_t mark;
    uint32_t nw; ikw w[64]; uint64_t ad[64];
    uint32_t nb, na, used, zb; int zero; VkVertexInputBindingDescription2EXT b[33]; VkVertexInputAttributeDescription2EXT a[32]; uint64_t va[16], vs[16];
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    uint64_t placement;
#endif
} isnap;
static isnap g_ia;   // the last direct indexed draw drawn alone that a run could start from
static struct { int open; isnap base; VkPipeline ipipe; uint32_t wv, wp; VkDeviceSize win_v, win_p; uint32_t *args, *table, n; uint64_t mark;
    // the fast join (inst_fast): the moved block's uniform slots and their addresses at the run's first draw, the state generation, the draw's own records
    int fast, iv, ip; vka_range uv, up; uint32_t gen; uint64_t ibuf; int32_t prim, itype; int has_rt, has_sc; p_set_rt rt; p_scissor sc; } RUN;
uint64_t g_inst_runs, g_inst_joined, g_inst_falls, g_inst_fast;
static int inst_snap(isnap *s, VkPipeline p, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
    if (g_w.n > 64) return s->valid = 0;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // A join skips vertex and index binding. Only snapshot complete ordinary
    // placements, including the index range chosen earlier by inst_ib.
    if ((unsigned)di->itype > 2 || di->count <= 0) return s->valid = 0;
    uint64_t n = (uint64_t)di->count << di->itype;
    VkBuffer check; VkDeviceSize off;
    s->placement = vka_mem_gen();
    if (vka_addr_run(di->ibuf, n, &check, &off) != n || check != ib || off != io) return s->valid = 0;
    for (int st = 0; st < 16; st++) if ((VI.used >> st & 1) && d->vbuf[st].address && d->vbuf[st].size) {
        n = d->vbuf[st].size;
        if (vka_addr_run(d->vbuf[st].address, n, &check, &off) != n) return s->valid = 0;
    }
    if (s->placement != vka_mem_gen()) return s->valid = 0;
#endif
    s->p = p; s->ib = ib; s->io = io; s->it = it; s->cnt = (uint32_t)di->count; s->cut = d->restart.index; s->bv = di->base_vertex; s->nw = g_w.n;
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i]; ikw *k = &s->w[i]; k->binding = w->dstBinding | w->dstArrayElement << 16; k->type = w->descriptorType;
        if (w->pBufferInfo) { k->a = (uint64_t)w->pBufferInfo->buffer; k->b = w->pBufferInfo->offset; k->c = w->pBufferInfo->range; }
        else if (w->pImageInfo) { k->a = (uint64_t)w->pImageInfo->sampler; k->b = (uint64_t)w->pImageInfo->imageView; k->c = w->pImageInfo->imageLayout; }
        else { k->a = w->pTexelBufferView ? (uint64_t)*w->pTexelBufferView : 0; k->b = k->c = 0; }
        s->ad[i] = g_w.ad[i];
    }
    s->nb = VI.nb; s->na = VI.na; s->used = VI.used; s->zb = VI.zb; s->zero = VI.zero;
    memcpy(s->b, VI.b, VI.nb * sizeof *VI.b); memcpy(s->a, VI.a, VI.na * sizeof *VI.a);
    for (int st = 0; st < 16; st++) { s->va[st] = VI.used >> st & 1 ? d->vbuf[st].address : 0; s->vs[st] = VI.used >> st & 1 ? d->vbuf[st].size : 0; }
    return s->valid = 1;
}
// The same draw as snapshot s apart from its descriptors: index range, base vertex, vertex input and streams
static int inst_same_draw(const isnap *s, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (s->placement != vka_mem_gen()) return 0;
#endif
    if (d->restart.on && s->cut != d->restart.index) return 0;
    if (!s->valid || s->ib != ib || s->io != io || s->it != it || s->cnt != (uint32_t)di->count || s->bv != di->base_vertex) return 0;
    if (s->nb != VI.nb || s->na != VI.na || s->used != VI.used || s->zb != VI.zb || s->zero != VI.zero) return 0;
    if (memcmp(s->b, VI.b, VI.nb * sizeof *VI.b) || memcmp(s->a, VI.a, VI.na * sizeof *VI.a)) return 0;
    for (int st = 0; st < 16; st++) if (VI.used >> st & 1 && (s->va[st] != d->vbuf[st].address || s->vs[st] != d->vbuf[st].size)) return 0;
    return 1;
}
// g_w against snapshot s: 2 = the same but for one vertex uniform write and one pixel uniform write moved by the same amount (*wv, *wp, *delta); 0 = otherwise.
// With want_v / want_p given (a run's moved writes) only those may differ
static int inst_cmp(const isnap *s, uint32_t *wv, uint32_t *wp, int64_t *delta, int fixed) {
    if (g_w.n != s->nw) return 0;
    int nd = 0; uint32_t m[2] = {0, 0};
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i]; const ikw *k = &s->w[i];
        if ((w->dstBinding | w->dstArrayElement << 16) != k->binding || w->descriptorType != k->type) return 0;
        uint64_t a, b, c;
        if (w->pBufferInfo) { a = (uint64_t)w->pBufferInfo->buffer; b = w->pBufferInfo->offset; c = w->pBufferInfo->range; }
        else if (w->pImageInfo) { a = (uint64_t)w->pImageInfo->sampler; b = (uint64_t)w->pImageInfo->imageView; c = w->pImageInfo->imageLayout; }
        else { a = w->pTexelBufferView ? (uint64_t)*w->pTexelBufferView : 0; b = c = 0; }
        if (a == k->a && b == k->b && c == k->c) continue;
        if (w->descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || a != k->a || c != k->c || nd == 2) return 0;
        m[nd++] = i;
    }
    if (nd == 0 && fixed) { *delta = 0; return 2; }   // the run's base again
    if (nd != 2) return 0;
    uint32_t v = m[0], f = m[1];
    if (g_w.w[v].dstBinding < vka_vs_base || g_w.w[v].dstBinding >= vka_vs_base + DMSH_VK_STAGE_BINDINGS || g_w.w[f].dstBinding < DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS || g_w.w[f].dstBinding >= (DMSH_VK_STAGE_FS + 1) * DMSH_VK_STAGE_BINDINGS) return 0;
    int64_t dv = (int64_t)g_w.bi[v].offset - (int64_t)s->w[v].b, dp = (int64_t)g_w.bi[f].offset - (int64_t)s->w[f].b;
    if (dv != dp) return 0;
    if (fixed && (v != *wv || f != *wp)) return 0;
    *wv = v; *wp = f; *delta = dv; return 2;
}
// The instanced variant of shader s with the block at binding moved (NULL = none: the rewrite refused it)
static vka_shader *inst_variant_make(vka_shader *s, uint32_t binding);
// The frame path and the prewarm threads (instanced variants in the prewarm list: vka_inst_variant) share the cache, so one variant is made once
static pthread_mutex_t g_ivmu = PTHREAD_MUTEX_INITIALIZER;
static vka_shader *inst_variant(vka_shader *s, uint32_t binding) { pthread_mutex_lock(&g_ivmu); vka_shader *v = inst_variant_make(s, binding); pthread_mutex_unlock(&g_ivmu); return v; }
vka_shader *vka_inst_variant(vka_shader *s, uint32_t binding) { return VKA_ENV("DM_VK_INSTANCE", 0) && inst_device_ok() ? inst_variant(s, binding) : NULL; }
static vka_shader *inst_variant_make(vka_shader *s, uint32_t binding) {
    static struct { uint64_t key; uint32_t binding; vka_shader *v; } cache[128]; static int ncache;
    for (int i = 0; i < ncache; i++) if (cache[i].key == s->key && cache[i].binding == binding) return cache[i].v;
    if (ncache == 128) return NULL;
    vka_shader *v = NULL;
    {   // made from the library's SPIR-V (vka_spv_instance)
        VkShaderModule m = vka_shader_inst_module(s, binding, 30);
        if (m && (v = calloc(1, sizeof *v))) {
            vka_shader_own_init(v, s, m); v->key = s->key ^ VKA_INST_KEY_XOR; v->inst_bind = binding + 1;
            static _Atomic int nm; if (atomic_fetch_add(&nm, 1) < 32) VLOG("instanced runs: variant of %016llx (binding %u) made", (unsigned long long)s->key, binding);
        } else if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    cache[ncache].key = s->key; cache[ncache].binding = binding; cache[ncache++].v = v;
    return v;
}
static void inst_close(void) { RUN.open = 0; }
void vka_draw_run_break(void) { inst_close(); }
void inst_reset(void) { RUN.open = 0; g_ia.valid = 0; }
void inst_reset_on_ub(void) { inst_reset(); }
// A draw that joins the open run without its walk: nothing but the run's two uniform slots was bound since the run's last draw, nothing was recorded, the same
// draw record, targets and scissor; the slots moved by one amount inside the windows. Every other draw takes the full path (which may still join)
static int inst_fast(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw_idx *di) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (RUN.base.placement != vka_mem_gen()) return 0;
#endif
    if (d->bind_gen != RUN.gen || (d->restart.on && RUN.base.cut != d->restart.index)) return 0;
    if (RUN.n >= INST_CAP) return 0;
    if (vka_enc_total() != RUN.mark) return 0;
    if (di->ind || di->mdi_cnt || di->ibuf != RUN.ibuf || di->count != (int32_t)RUN.base.cnt || di->base_vertex != RUN.base.bv || di->itype != RUN.itype || di->prim != RUN.prim
        || di->instances > 1 || di->base_instance || d->b.base_instance) return 0;
    for (int st = 0; st < VKA_NSTAGE; st++) { uint32_t allow = st == 0 ? 1u << RUN.iv : st == 1 ? 1u << RUN.ip : 0; /* NVN stages: 0 vertex, 1 fragment */ if (d->ubo_dirty[st] & ~allow) return 0; }
    if (has_rt != RUN.has_rt || (has_rt && memcmp(rt, &RUN.rt, sizeof *rt)) || has_sc != RUN.has_sc || (has_sc && memcmp(sc, &RUN.sc, sizeof *sc))) return 0;
    vka_range v = d->b.ubo[0][RUN.iv], f = d->b.ubo[1][RUN.ip];
    int64_t dv = (int64_t)v.addr - (int64_t)RUN.uv.addr, dp = (int64_t)f.addr - (int64_t)RUN.up.addr;
    if (dv != dp || dv < 0 || (dv & 15) || v.size != RUN.uv.size || f.size != RUN.up.size) return 0;
    if ((uint64_t)dv + RUN.base.w[RUN.wv].c > RUN.win_v || (uint64_t)dv + RUN.base.w[RUN.wp].c > RUN.win_p) return 0;
    RUN.table[RUN.n++] = (uint32_t)(dv / 16); RUN.args[1] = RUN.n;
    memset(d->ubo_dirty, 0, sizeof d->ubo_dirty);
    g_inst_joined++; g_inst_fast++; g_draws++;
    return 1;
}
// After a run's first draw or a full-path join: what inst_fast compares against
static void inst_fast_arm(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw_idx *di, int first) {
    if (first) {
        RUN.fast = 0; RUN.iv = RUN.ip = -1;
        for (int i = 0; i < 16; i++) { if (RUN.iv < 0 && d->b.ubo[0][i].addr == g_w.ad[RUN.wv]) RUN.iv = i; if (RUN.ip < 0 && d->b.ubo[1][i].addr == g_w.ad[RUN.wp]) RUN.ip = i; }
        if (RUN.iv < 0 || RUN.ip < 0 || !g_w.ad[RUN.wv] || !g_w.ad[RUN.wp]) {
            static int n; if (n++ < 3) { char b[600]; size_t o = 0; for (int i = 0; i < 16; i++) o += (size_t)snprintf(b + o, sizeof b - o, " %llx/%llx", (unsigned long long)d->b.ubo[0][i].addr, (unsigned long long)d->b.ubo[1][i].addr);
                VLOG("fast join not armed: moved addresses %llx %llx (writes %u %u), slots vs/fs:%s", (unsigned long long)g_w.ad[RUN.wv], (unsigned long long)g_w.ad[RUN.wp], RUN.wv, RUN.wp, b); }
            return; }
        RUN.uv = d->b.ubo[0][RUN.iv]; RUN.up = d->b.ubo[1][RUN.ip];
        RUN.ibuf = di->ibuf; RUN.prim = di->prim; RUN.itype = di->itype;
        RUN.has_rt = has_rt; if (has_rt) RUN.rt = *rt; RUN.has_sc = has_sc; if (has_sc) RUN.sc = *sc;
        RUN.fast = VKA_ENV("DM_VK_INSTANCE_FAST", 1) != 0;
    }
    RUN.gen = d->bind_gen; memset(d->ubo_dirty, 0, sizeof d->ubo_dirty);
}
// The index buffer of a direct indexed draw as the draw would bind it; 0 = not one a run can take
static int inst_ib(const p_draw_idx *di, VkBuffer *ib, VkDeviceSize *io, VkIndexType *it) {
    *it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
    if (*it == VK_INDEX_TYPE_UINT8 && !V.idx8) return 0;
    return di->count > 0 && vka_addr(di->ibuf, isz * (uint64_t)di->count, ib, io, NULL) && !(*io % isz);
}

int draw_fast_join(draw_ctx *x) {
    return RUN.open && RUN.fast && x->di && !x->dw && inst_fast(x->d, x->rt, x->has_rt, x->sc, x->has_sc, x->di);
}
void vka_dyn_invalidate(void) { DY.valid = 0; VB.valid = 0; VBC.valid = 0; draw_index_reset(); g_pd[0].n = g_pd[1].n = 0; inst_reset(); }
uint32_t draw_used_streams(void) { return VI.used; }

int draw_inputs(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // Resolve only streams used by the shader, before opening the pass.
    if (!x->mesh) {
        vin_build_kept(d, sh[0], &x->k);
        if (VI.nb > V.max_vin_bindings) {
            VRED_ONCE("vertex inputs require %u bindings, device allows %u", VI.nb, V.max_vin_bindings);
            DRAW_COUNT_SKIP(1878, VKS_OTHER); return 0;
        }
        vertex_gather(d);
    }
    if (x->gathered_index.buf && !geometry_current(&x->index_epoch)) {
        // Images and vertex inputs were prepared after the index copy. A changed
        // mapping can now be contiguous, split differently or no longer backed.
        for (int retry = 0; ; ++retry) {
            x->gathered_index.buf = VK_NULL_HANDLE;
            index_gather(x->di, !!x->ind, &x->index_epoch, &x->gathered_index);
            if (x->mesh || !VG.mask || geometry_current(&VG.epoch)) break;
            // A second change invalidated the vertex copies during the refresh.
            // Resolve both inputs again, and decline a draw that still changes after
            // GATHER_TRIES: a game's loading threads change a mapping twice in a row.
            enum { GATHER_TRIES = 8 };
            if (retry == GATHER_TRIES) { DRAW_COUNT_SKIP(1893, VKS_OTHER); return 0; }
            vertex_gather(d);
        }
    }
#endif
    return 1;
}

static void draw_bind_state(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_draw_idx *di = x->di;
    vka_shader **sh = x->sh;
    VkPipeline p = x->p;
    int mesh = x->mesh;
    // DM_VK_INSTANCE: a direct indexed draw of one instance with only vertex and pixel shaders, their base modules and no retyped inputs may join the open run (its
    // instanced pipeline stays bound) or start one (decided at the sets, below)
    x->icand = g_inst_on && x->last_vp->multi_vp != 1 && !x->compact_list && !x->recut && !d->exclusive_on && !x->lighting.info.buffer && !mesh && di && !di->ind && !x->expand && di->instances <= 1 && d->b.base_instance == 0 && sh[1] && !sh[2] && !sh[3] && !sh[4] && !d->rast_discard
                && !(x->k.vin_u | x->k.vin_s) && x->k.fs_variant == DMSH_VK_MOD_BASE && x->lay.push && vka_enc_on() && inst_ib(di, &x->i_ib, &x->i_io, &x->i_it);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (VG.mask) x->icand = 0;
#endif
    // Instance runs share one draw, including its sample mask.
    x->same_mask = DY.mask_state == x->mask_state;
    x->ijoin = x->icand && x->same_mask && RUN.open && p == RUN.base.p && DY.valid && DY.pipe == RUN.ipipe && vka_enc_total() == RUN.mark && inst_same_draw(&RUN.base, x->i_ib, x->i_io, x->i_it, di, d);
    if (!x->ijoin) {
        if (RUN.open) inst_close();
        if (!DY.valid || !g_dyn_filter || DY.pipe != p) { draw_bind_pipeline(p, d); VB.vin_stale = 1; }
        if (x->k.own_pos) {
            VkSampleLocationEXT at[NVN_SAMPLE_POS]; for (int i = 0; i < NVN_SAMPLE_POS; i++) at[i] = (VkSampleLocationEXT){(d->b.sample_pos[i] & 15) / 16.0f, (d->b.sample_pos[i] >> 4) / 16.0f};
            vk.vkCmdSetSampleLocationsEXT(g_draw_cb, &(VkSampleLocationsInfoEXT){VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT, .sampleLocationsPerPixel = (VkSampleCountFlagBits)x->k.samples, .sampleLocationGridSize = {1, 1}, .sampleLocationsCount = x->k.samples, .pSampleLocations = at});
        }
        if (x->mask_state && (!DY.valid || !g_dyn_filter || !x->same_mask)) {
            VkSampleMask mask = ~(VkSampleMask)(uint16_t)x->mask_state;
            vk.vkCmdSetSampleMaskEXT(g_draw_cb, (VkSampleCountFlagBits)x->k.samples, &mask);
        }
        DY.mask_state = x->mask_state;   // also forget the dynamic mask across a single-sample pipeline
    }
    if (vka_nan_on()) vka_nan_draw(mesh ? sh[7]->key : sh[0]->key, x->fs ? x->fs->key : 0);
    PT(5);
}

static int draw_sets(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_draw_idx *di = x->di;
    vka_shader **sh = x->sh;
    VkPipeline p = x->p;
    uint32_t i_wv = 0, i_wp = 0;
    x->istart = 0;
    if (x->ijoin || (x->icand && g_ia.valid)) {
        x->i_d = 0;
        x->i_ta = (vka_span){0}; x->i_aa = (vka_span){0};
        g_sets_dry = 1; int ok = bind_sets(d, sh, &x->lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, 0, NULL); g_sets_dry = 0;
        if (!ok) { if (x->ijoin) inst_close(); DRAW_COUNT_SKIP(2054, VKS_BIND); return 0; }
        if (x->ijoin) {
            i_wv = RUN.wv; i_wp = RUN.wp;
            x->ijoin = !g_dry_pool && inst_cmp(&RUN.base, &i_wv, &i_wp, &x->i_d, 1) == 2 && x->i_d >= 0 && !(x->i_d & 15) && RUN.n < INST_CAP
                    && (VkDeviceSize)x->i_d + g_w.bi[i_wv].range <= RUN.win_v && (VkDeviceSize)x->i_d + g_w.bi[i_wp].range <= RUN.win_p;
            if (!x->ijoin) {   // not the run's draw after all: drawn alone with its own pipeline
                inst_close(); g_inst_falls++;
                draw_bind_pipeline(p, d); VB.valid = 0; g_pd[0].n = 0;
                if (!sets_push(&x->lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { DRAW_COUNT_SKIP(2062, VKS_BIND); return 0; }
            }
        } else {   // a run from the last draw drawn alone: the same draw with the object block moved
            x->istart = x->same_mask && !g_dry_pool && p == g_ia.p && DY.pipe == p && vka_enc_total() == g_ia.mark && inst_same_draw(&g_ia, x->i_ib, x->i_io, x->i_it, di, d)
                     && inst_cmp(&g_ia, &i_wv, &i_wp, &x->i_d, 0) == 2 && !(VI.zero && VI.zb == INST_BIND) && VI.nb < 33 && VI.na < 32;
            vka_shader *vv = x->istart ? inst_variant(sh[0], g_w.w[i_wv].dstBinding) : NULL, *vp = vv ? inst_variant(sh[1], g_w.w[i_wp].dstBinding) : NULL;
            VkPipeline ip = VK_NULL_HANDLE; VkDeviceSize wv = 0, wp = 0;
            if (vp) { vka_shader *ishv[VKA_NSTAGE]; memcpy(ishv, sh, sizeof ishv); ishv[0] = vv; ishv[1] = vp; ip = vka_gfx_pipeline(ishv, &x->lay, &x->k); }
            if (ip) {   // the windows: the block's buffer from the run's first offset, up to 64 KB (the translator's data[4096])
                VkBuffer b; VkDeviceSize o; uint64_t r;
                if (g_w.ad[i_wv] && (r = vka_addr_run(g_w.ad[i_wv], 65536, &b, &o)) && b == g_w.bi[i_wv].buffer && o == g_w.bi[i_wv].offset) wv = (r > 65536 ? 65536 : r) & ~(VkDeviceSize)15;
                if (g_w.ad[i_wp] && (r = vka_addr_run(g_w.ad[i_wp], 65536, &b, &o)) && b == g_w.bi[i_wp].buffer && o == g_w.bi[i_wp].offset) wp = (r > 65536 ? 65536 : r) & ~(VkDeviceSize)15;
                if (wv > V.ub_range) wv = V.ub_range & ~(VkDeviceSize)15; if (wp > V.ub_range) wp = V.ub_range & ~(VkDeviceSize)15;
            }
            x->istart = ip && wv >= g_w.bi[i_wv].range && wp >= g_w.bi[i_wp].range && inst_snap(&RUN.base, p, x->i_ib, x->i_io, x->i_it, di, d)
                     && vka_scratch(4 * INST_CAP, 16, &x->i_ta) && vka_scratch(20, 4, &x->i_aa);
            if (x->istart) {
                draw_bind_pipeline(ip, d); VB.valid = 0;
                g_w.bi[i_wv].range = wv; g_w.bi[i_wp].range = wp;
                vk.vkCmdPushDescriptorSetKHR(g_draw_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, x->lay.layout, 0, g_w.n, g_w.w); g_pd[0].n = 0;
                RUN.open = 1; RUN.ipipe = ip; RUN.wv = i_wv; RUN.wp = i_wp; RUN.win_v = wv; RUN.win_p = wp; RUN.n = 1;
                RUN.table = (uint32_t *)x->i_ta.ptr; RUN.args = (uint32_t *)x->i_aa.ptr; RUN.table[0] = 0;
            } else if (!sets_push(&x->lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { DRAW_COUNT_SKIP(2084, VKS_BIND); return 0; }
        }
    } else if (!bind_sets(d, sh, &x->lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, x->capture, &x->lighting)) { DRAW_COUNT_SKIP(2086, VKS_BIND); return 0; }
    return 1;
}

int draw_bind(draw_ctx *x) {
    vka_dstate *d = x->d;
    draw_bind_state(x);
    if (!draw_sets(x)) return 0;
    PT(6);
    if (!x->mesh && !x->ijoin) {
        if (x->istart) {   // the run's table as an instance-rate input at INST_LOC
            VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, INST_BIND, 4, VK_VERTEX_INPUT_RATE_INSTANCE, 1};
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, INST_LOC, INST_BIND, VK_FORMAT_R32_UINT, 0};
            vin_bind(d); VBC.valid = 0;
            VI.nb--; VI.na--;
            VkDeviceSize tsz = 4 * INST_CAP; vk.vkCmdBindVertexBuffers2(g_draw_cb, INST_BIND, 1, &x->i_ta.buf, &x->i_ta.off, &tsz, NULL);
        } else vin_bind_kept(d);
    }
    return 1;
}

int draw_join_or_fallback(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_scissor *sc = x->sc;
    int has_sc = x->has_sc;
    const p_draw_idx *di = x->di;
    // the run's next object: its offset in the table, one more instance; nothing recorded unless something was since the run's last draw
    if (vka_enc_total() == RUN.mark) { RUN.table[RUN.n++] = (uint32_t)(x->i_d / 16); RUN.args[1] = RUN.n; g_inst_joined++; g_draws++; inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 0); PT(8); return 0; }
    inst_close(); g_inst_falls++;   // (a dynamic state was set for it): drawn alone after all
    draw_bind_pipeline(x->p, d); VB.valid = 0; g_pd[0].n = 0;
    vin_bind(d); VBC.valid = 0;
    if (!sets_push(&x->lay, VK_PIPELINE_BIND_POINT_GRAPHICS, 0)) { DRAW_COUNT_SKIP(2398, VKS_BIND); return 0; }
    x->ijoin = 0;
    return 1;
}

void draw_run_first(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_scissor *sc = x->sc;
    int has_sc = x->has_sc;
    const p_draw_idx *di = x->di;
    RUN.args[0] = (uint32_t)di->count; RUN.args[1] = 1; RUN.args[2] = 0; RUN.args[3] = (uint32_t)di->base_vertex; RUN.args[4] = 0;
    vk.vkCmdDrawIndexedIndirect(g_draw_cb, x->i_aa.buf, x->i_aa.off, 1, 20); RUN.mark = vka_enc_total(); g_inst_runs++;
    inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 1);
}

void draw_run_remember(draw_ctx *x) {
    if (x->icand && !x->istart && !RUN.open) { if (inst_snap(&g_ia, x->p, x->i_ib, x->i_io, x->i_it, x->di, x->d)) g_ia.mark = vka_enc_total(); } else g_ia.valid = 0;   // a run may start from this draw
}
#if !defined(DM_VK_GEOM_TRIAL) || !DM_VK_GEOM_TRIAL
void draw_static_inputs(draw_ctx *x) { vin_build_kept(x->d, x->sh[0], &x->k); }
#endif
#endif
