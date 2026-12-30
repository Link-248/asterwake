// ---------- Jobs of one shader in one dispatch (DM_VK_CS_JOIN; included by vka_draw.c) ----------
// A GPU may run the workgroups of one dispatch side by side, but the Adreno 740 runs dispatches one after another, whatever their size (32 workgroups: 81 to 95 us in one dispatch,
// 675 to 2,654 us in 32). Between two barriers a frame has up to 276 dispatches of a workgroup or a few each: up to 69 of one shader in PRAGMATA's corridor, 12 in Kirby Air Riders, there
// mixed with those of other shaders. NVN gives them no order, so up to VKA_MEMU_MANY_MAX jobs of one shader become one dispatch of x by y by jobs (vka_spv_many): the shader takes each
// buffer that differs between jobs from an array, by WorkgroupId.z. Jobs are held here with their descriptor writes, a row for each shader and size; what ends the rows records them all:
// a barrier, a replay command that is not plain state (vka_exec.c), or, as the net under both, any command of the replay's (vka_gbar.c). Holding begins with a shader's second job since a
// barrier, or its first once its jobs were joined before. A job that touches what a held one writes, or writes what it reads, ends the rows too: joined, it could run before it or beside it (join_clash). The textures and
// images must be the same in all jobs of a dispatch.
// Not joined: indirect dispatches, z above 1, spilled shared memory, texture pools, retyped images, and shaders vka_spv_many refuses
enum { JOIN_BINDS = 24, JOIN_PROGS = 512, JOIN_FORMS = 3, JOIN_ROWS = 64, JOIN_RANGES = 1024 };   // JOIN_FORMS: modules made for one program while its set of differing buffers grows; the last has every buffer in an array
typedef struct { const vka_shader *of; uint64_t same; vka_shader *cs; vka_layout lay; int forms, no; uint64_t seen; } join_prog;   // same: bit b = set 0's binding b was the same in every job of each row so far
static join_prog g_jp[JOIN_PROGS];
typedef struct {
    vka_shader *sh; join_prog *g; vka_layout lay; VkPipeline p; uint32_t x, y, nw; int n;
    VkWriteDescriptorSet w[JOIN_BINDS]; VkDescriptorImageInfo ii[JOIN_BINDS]; VkBufferView bv[JOIN_BINDS]; VkDescriptorBufferInfo bi[JOIN_BINDS][VKA_MEMU_MANY_MAX];
} join_row;
static join_row g_jr[JOIN_ROWS]; static int g_jr_n; static VkCommandBuffer g_join_cb;
int vka_join_n;   // the jobs held (the replay thread's)
typedef struct { uint64_t lo[JOIN_RANGES], hi[JOIN_RANGES]; int n; } join_mem;
static join_mem g_jrd, g_jwr;   // guest memory the held jobs read, and may write
static uint64_t g_join_seg;   // counts the barriers between jobs
static join_prog *join_find(const vka_shader *sh) {
    for (int k = 0, i = (int)(sh->key % JOIN_PROGS); k < JOIN_PROGS; k++, i = (i + 1) % JOIN_PROGS) {
        if (g_jp[i].of == sh) return &g_jp[i];
        if (!g_jp[i].of) { g_jp[i] = (join_prog){.of = sh, .same = ~0ull}; return &g_jp[i]; }
    }
    return NULL;   // ponytail: the first 512 programs of a session; Kirby Air Riders has 208
}
// The program's module for its present set of differing buffers. 0: not to be had
static int join_make(join_prog *g, vka_shader *s) {
    unsigned ub = 0, sb = 0, all = 0; const VkPhysicalDeviceLimits *l = &V.props.limits; const unsigned most = VKA_MEMU_MANY_MAX;
    if (++g->forms >= JOIN_FORMS || V.cs_join == 2) for (unsigned i = 0; i < s->e->bind_count; i++)
        if (s->b[i].set == DMSH_VK_SET_DRAW && s->b[i].binding < 64 && (s->b[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || s->b[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)) g->same &= ~(1ull << s->b[i].binding);
    #define JOIN_ARR(b) ((b)->set == DMSH_VK_SET_DRAW && (b)->binding < 64 && !(g->same >> (b)->binding & 1))
    char err[256] = "more buffers than the device takes"; size_t nb = 0, on = 0; uint32_t *w = NULL, *o = NULL; g->cs = NULL;
    for (unsigned i = 0; i < s->e->bind_count; i++) {
        const dmsh_vk_bind *b = &s->b[i]; if (b->set != DMSH_VK_SET_DRAW) continue;
        unsigned c = JOIN_ARR(b) ? most : b->count ? b->count : 1; all += c;
        if (b->desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) ub += c; else if (b->desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) sb += c;
    }
    if (V.cs_join > 1 || (ub <= l->maxPerStageDescriptorUniformBuffers && ub <= l->maxDescriptorSetUniformBuffers && sb <= l->maxPerStageDescriptorStorageBuffers &&
                          sb <= l->maxDescriptorSetStorageBuffers && all <= l->maxPerStageResources)) {   // (2 and 3, tests: the Mac's drivers take more buffers than the limits they give)
        w = vka_shader_memu_words(s, &nb, err, sizeof err); if (w) o = vka_spv_many(w, nb / 4, g->same, &on, err, sizeof err);
    }
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o}; VkShaderModule mod = VK_NULL_HANDLE;
    vka_shader *v = o ? calloc(1, sizeof *v + sizeof(dmsh_vk_entry) + s->e->bind_count * sizeof *s->b) : NULL;
    if (v && !vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod)) {
        dmsh_vk_entry *e = (dmsh_vk_entry *)(v + 1); dmsh_vk_bind *b = (dmsh_vk_bind *)(e + 1);
        vka_shader_own_init(v, s, mod); v->joined = 1; v->chash = 0; *e = *s->e; memcpy(b, s->b, e->bind_count * sizeof *b);
        e->key = v->key = s->key ^ 0x4a4f494e4a4f494eull ^ (uint64_t)g->forms;
        for (unsigned i = 0; i < e->bind_count; i++) if (JOIN_ARR(&b[i])) b[i].count = most;
        v->e = e; v->b = b;
        vka_shader *sh[VKA_NSTAGE] = {[5] = v}; if (vka_layout_of(sh, 1, &g->lay) && !g->lay.push) g->cs = v; else snprintf(err, sizeof err, "a layout the driver would take pushed");   // (over 32 descriptors: never pushed on Turnip; MoltenVK pushes more but binds 31. v stays: the layout table has it)
    } else free(v);
    #undef JOIN_ARR
    free(w); free(o);
    static int n; if (++n <= 40) VLOGQ(draw, "compute shader %016llx: %s (DM_VK_CS_JOIN; %u descriptors)", (unsigned long long)s->key, g->cs ? "its jobs in a row may share a dispatch" : err, all);
    if (!g->cs) g->no = 1;
    return g->cs != NULL;
}
static int join_bind(join_row *J, const vka_layout *lay, VkPipeline p) {   // the row's writes, whole: they are apart from g_w, which the caller may be filling
    if (lay->push) vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, lay->layout, 0, J->nw, J->w);
    else {
        VkDescriptorSet set = vka_set_alloc(lay->set0); if (!set) return 0;
        for (uint32_t k = 0; k < J->nw; k++) J->w[k].dstSet = set;
        vk.vkUpdateDescriptorSets(V.dev, J->nw, J->w, 0, NULL);
        vk.vkCmdBindDescriptorSets(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, lay->layout, 0, 1, &set, 0, NULL);
    }
    g_pd[1].n = 0;   // (the replay's last compute push is forgotten)
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    return 1;
}
static void join_record(join_row *J) {
    enum { skip_dispatch = 1 };   // (COUNT_SKIP)
    int n = J->n; join_prog *g = J->g; VkPipeline p = VK_NULL_HANDLE;
    if ((n > 1 || V.cs_join == 2) && !g->no) {
        uint64_t same = g->same;
        for (uint32_t k = 0; k < J->nw; k++) if (J->w[k].pBufferInfo) for (int i = 1; i < n; i++) if (memcmp(&J->bi[k][i], &J->bi[k][0], sizeof J->bi[k][0])) { same &= ~(1ull << J->w[k].dstBinding); break; }
        if ((same == g->same && g->cs) || (g->same = same, join_make(g, J->sh))) p = V.cs_join == 2 ? vka_cs_pipeline_frame(g->cs, &g->lay) : vka_cs_pipeline_spare(g->cs, &g->lay);
    }
    if (vka_hung()) return;   // device lost during the probe or compile
    vka_crumb(g_cb, CR_DISPATCH, J->sh->key);
    if (vka_gp_active) vka_gp_note('c', J->sh->key, 0, (uint64_t)J->x * J->y * (uint64_t)n);
    if (p) {
        for (uint32_t k = 0; k < J->nw; k++) if (J->w[k].pBufferInfo && !(g->same >> J->w[k].dstBinding & 1)) {
            for (int i = n; i < VKA_MEMU_MANY_MAX; i++) J->bi[k][i] = J->bi[k][0];   // (every element is a valid buffer)
            J->w[k].descriptorCount = VKA_MEMU_MANY_MAX;
        }
        if (join_bind(J, &g->lay, p)) { vk.vkCmdDispatch(g_cb, J->x, J->y, (uint32_t)n); vka_join_jobs += (uint64_t)n; vka_join_disp++; return; }
    }
    // A joined layout may need an allocation even when the originals can push descriptors. Restore their single-buffer writes.
    for (int i = 0; i < n && !vka_hung(); i++) {
        for (uint32_t k = 0; k < J->nw; k++) if (J->w[k].pBufferInfo) { J->w[k].descriptorCount = 1; J->w[k].pBufferInfo = &J->bi[k][i]; }
        if (join_bind(J, &J->lay, J->p)) vk.vkCmdDispatch(g_cb, J->x, J->y, 1); else COUNT_SKIP(VKS_BIND);
    }
}
void vka_join_flush(void) {
    int n = g_jr_n; if (!vka_join_n) return;
    vka_join_n = g_jr_n = g_jrd.n = g_jwr.n = 0;   // first: the commands below come through vka_gbar.c's net
    if (g_join_cb != g_cb) return;   // (a recording given up after a hang)
    for (int i = 0; i < n && !vka_hung(); i++) join_record(&g_jr[i]);
}
static int join_hit(const join_mem *t, uint64_t lo, uint64_t hi, int but_same) {   // but_same: the very same range does not count
    int hit = 0; for (int i = 0; i < t->n; i++) hit |= (lo < t->hi[i]) & (t->lo[i] < hi) & !(but_same & (lo == t->lo[i]) & (hi == t->hi[i]));
    return hit;
}
static inline uint64_t join_hi(uint64_t a, uint64_t sz) { return (!sz || sz > ~0ull - a) ? ~0ull : a + sz; }
static inline uint64_t join_hi_el(uint64_t a, uint32_t el) { uint64_t sz = (uint64_t)el > (~0ull / 16ull) ? ~0ull : 16ull * (uint64_t)el; return join_hi(a, sz); }
// What binding r touches: 0 nothing to compare, 1 read, 2 perhaps written.
// Tracks SSBO ranges (with saturating 64-bit bounds), buffer-backed textures and storage images by guest address range, 2D/3D storage images (writable: all memory; read-only: clashes with writable images),
// and raw BDA global memory (VKA_R_GMEM_MAP read / rw, VKA_R_GMEM_LOG write: all memory).
static int join_range(const vka_res *r, uint64_t *lo, uint64_t *hi) {
    uint32_t el; int fm; uint64_t a;
    int rw = (r->flags & (DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC)) != 0;
    if (r->what == VKA_R_GMEM_LOG) { *lo = 0; *hi = ~0ull; return 2; }
    if (r->what == VKA_R_GMEM_MAP) { *lo = 0; *hi = ~0ull; return rw ? 2 : 1; }
    if (r->what == VKA_R_IMG) {
        int b = r->tid && vka_tex_id_is_buffer(r->tid) && vka_tex_id_buffer(r->tid, &a, &el, &fm);
        if (b) { *lo = a; *hi = join_hi_el(a, el); return rw ? 2 : 1; }
        *lo = rw ? 0 : ~0ull - 1; *hi = ~0ull; return rw ? 2 : 1;
    }
    if (r->what == VKA_R_TEX) {
        int b = r->tid && vka_tex_id_is_buffer(r->tid) && vka_tex_id_buffer(r->tid, &a, &el, &fm);
        *lo = b ? a : ~0ull - 1; *hi = b ? join_hi_el(a, el) : ~0ull; return 1;   // (a buffer texture: elements of at most 16 bytes)
    }
    if (r->what != VKA_R_BUF || !r->addr) return 0;
    *lo = r->addr; *hi = join_hi(r->addr, r->size); return rw ? 2 : 1;
}
// Whether the job of g_wk may not change places with the held ones or run beside them. Two that both write one whole buffer count too, though the game set no barrier: Kirby Air Riders' particle jobs
// (191 shaders) load and store records of one 1.25 MB buffer without atomics, at an index only the shader knows, and a job that follows the records' links never ends if one leads back
// DM_VK_CS_JOIN=4: two jobs that write the same whole buffer may change places and run side by side, as the game asks by setting no barrier between them; anything else still counts. In 111 logged
// frames of Kirby Air Riders' races none of 16,039 particle jobs shares its emitter with another one before the next barrier
static int g_join_free;
static int join_clash(void) {
    const vka_res *r = g_wk.r[5]; uint64_t lo, hi;
    for (int i = 0; i < g_wk.n[5]; i++) {
        int k = join_range(&r[i], &lo, &hi);
        if (k && (join_hit(&g_jwr, lo, hi, k == 2 && g_join_free && r[i].what == VKA_R_BUF && r[i].size) || (k == 2 && join_hit(&g_jrd, lo, hi, 0)))) return 1;
    }
    return 0;
}
static void join_touch(void) {
    const vka_res *r = g_wk.r[5]; uint64_t lo, hi;
    for (int i = 0; i < g_wk.n[5]; i++) {
        int k = join_range(&r[i], &lo, &hi); if (!k) continue;
        join_mem *t = k == 2 ? &g_jwr : &g_jrd; int n = 0; while (n < t->n && (t->lo[n] != lo || t->hi[n] != hi)) n++;
        if (n < t->n) continue;
        t->n++; t->lo[n] = lo; t->hi[n] = hi;
    }
}
static int join_fits(const join_row *J, const vka_shader *sh, const vka_layout *lay, VkPipeline p, uint32_t x, uint32_t y) {
    int fits = J->sh == sh && J->p == p && J->lay.layout == lay->layout && J->x == x && J->y == y && J->nw == g_w.n && J->n < VKA_MEMU_MANY_MAX;
    for (uint32_t k = 0; fits && k < g_w.n; k++) {
        const VkWriteDescriptorSet *w = &g_w.w[k], *h = &J->w[k];
        fits = w->dstBinding == h->dstBinding && w->descriptorType == h->descriptorType && !w->pBufferInfo == !h->pBufferInfo && !w->pImageInfo == !h->pImageInfo &&
               (!w->pImageInfo || (w->pImageInfo->imageView == J->ii[k].imageView && w->pImageInfo->sampler == J->ii[k].sampler && w->pImageInfo->imageLayout == J->ii[k].imageLayout)) &&
               (w->pBufferInfo || w->pImageInfo || *w->pTexelBufferView == J->bv[k]);
    }
    return fits;
}
// The job whose writes are in g_w, held. 0: not one to hold (the caller's command records what is held before it)
static int join_add(join_prog *g, vka_shader *sh, const vka_layout *lay, VkPipeline p, uint32_t x, uint32_t y) {
    int ok = g_w.n > 0 && g_w.n <= JOIN_BINDS;
    for (uint32_t k = 0; ok && k < g_w.n; k++) {
        const VkWriteDescriptorSet *w = &g_w.w[k];
        ok = w->descriptorCount == 1 && !w->dstArrayElement && w->dstBinding < 64 && (w->pBufferInfo ? w->pBufferInfo->buffer != VK_NULL_HANDLE : w->pImageInfo ? w->pImageInfo->imageView != VK_NULL_HANDLE : w->pTexelBufferView && *w->pTexelBufferView);
    }
    if (!ok) { if (vka_join_n) vka_join_flush(); return 0; }
    int row = g_jr_n - 1; while (row >= 0 && !join_fits(&g_jr[row], sh, lay, p, x, y)) row--;
    if (vka_join_n && (join_clash() || (row < 0 && g_jr_n == JOIN_ROWS) || g_jrd.n + g_wk.n[5] > JOIN_RANGES || g_jwr.n + g_wk.n[5] > JOIN_RANGES)) { vka_join_flush(); row = -1; }
    if (g_wk.n[5] > JOIN_RANGES) { if (vka_join_n) vka_join_flush(); return 0; }
    if (row < 0) { row = g_jr_n++; join_row *J = &g_jr[row]; g_join_cb = g_cb; J->sh = sh; J->g = g; J->lay = *lay; J->p = p; J->x = x; J->y = y; J->nw = g_w.n; J->n = 0; }
    join_row *J = &g_jr[row];
    for (uint32_t k = 0; k < g_w.n; k++) {
        const VkWriteDescriptorSet *w = &g_w.w[k];
        if (w->pBufferInfo) J->bi[k][J->n] = *w->pBufferInfo;
        if (J->n) continue;
        J->w[k] = *w;
        if (w->pBufferInfo) J->w[k].pBufferInfo = J->bi[k]; else if (w->pImageInfo) { J->ii[k] = *w->pImageInfo; J->w[k].pImageInfo = &J->ii[k]; } else { J->bv[k] = *w->pTexelBufferView; J->w[k].pTexelBufferView = &J->bv[k]; }
    }
    join_touch(); J->n++; vka_join_n++; vka_n_jobs++;
    return 1;
}
