// Textures kept from draw to draw. A draw asks about each texture of its shaders several times: is its image made, is it drawn into by the open pass, its format's class, its
// view and its sampler. In two of three stages every texture is the one the stage had at the draw before, so the answers stand until one of the things they came from moves:
// the ID's or the sampler's registration, the serial's image, an image replaced in place, the frame and fence an image is marked as used in. Recording thread only
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
#include "vka_texkeep.h"
uint64_t vka_frame(void);
texkeep g_texkeep[VKA_NSTAGE];
int vka_texkeep_on;
uint64_t g_texkeep_kept, g_texkeep_asked;

static int is_texture(const vka_res *r) { return r->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r->desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || r->desc == VK_DESCRIPTOR_TYPE_SAMPLER; }
static int is_other_image(const vka_res *r) { return r->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || r->desc == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || r->desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER; }
static int stands(const texkeep_one *t) {
    return (!t->tid || (atomic_load_explicit(&g_tver[t->tid], memory_order_acquire) == t->ver && vksm_stamp_valid(g_map_epochs, (vksm_stamp){t->bucket, t->epoch})))
        && (!t->sid || atomic_load_explicit(&g_sver[t->sid], memory_order_acquire) == t->sver);
}
int vka_texkeep_check(int st, const vka_shader *sh, const vka_res *r, int n, int pool) {
    texkeep *k = &g_texkeep[st];
    k->same = 0;
    if (k->sh != sh || k->n != n || k->pool != pool || k->gen != atomic_load_explicit(&g_tgen, memory_order_acquire) || k->frame != vka_frame() || k->fence != vka_rp_fence()) return 0;
    for (const texkeep_one *t = k->t, *end = t + k->nt; t < end; t++)
        if (r[t->at].tid != t->tid || r[t->at].sid != t->sid || !stands(t)) return 0;
    return k->same = 1;
}
const texkeep *vka_texkeep(int st) {
    const texkeep *k = &g_texkeep[st];
    return k->same && !(k->images & g_fb_bits) ? k : NULL;   // (bits two images share only cost a lookup)
}
void vka_texkeep_fill(int st, const vka_shader *sh, const vka_res *r, int n, int pool, const VkDescriptorImageInfo *ii) {
    texkeep *k = &g_texkeep[st];
    k->sh = NULL; k->same = 0; k->nt = 0; k->images = 0; k->gen = atomic_load_explicit(&g_tgen, memory_order_acquire);
    for (int i = 0; i < n; i++) {
        if (is_other_image(&r[i])) return;
        if (!is_texture(&r[i])) continue;
        if (!k->nt) g_texkeep_asked++;
        if (k->nt == TEXKEEP_MAX || i > UINT8_MAX) return;
        texkeep_one *t = &k->t[k->nt++];
        *t = (texkeep_one){.tid = r[i].tid, .sid = r[i].sid, .at = (uint8_t)i, .dim = r[i].dim, .ii = ii[i]};
        if (t->sid && (t->sid < 0 || t->sid >= SAMP_IDS || !g_sver)) return;
        if (t->sid) t->sver = atomic_load_explicit(&g_sver[t->sid], memory_order_acquire);
        if (t->tid && !vka_tex_memo_stamp(t->tid, t->dim, ii[i].imageView, &k->images, &t->ver, &t->bucket, &t->epoch)) return;
    }
    k->n = n; k->pool = pool; k->frame = vka_frame(); k->fence = vka_rp_fence(); k->sh = sh;
}
#endif
