// Textures kept from draw to draw. A draw asks about each texture of its shaders several times: is its image made, is it drawn into by the open pass, its format's class, its view
// and its sampler. Most stages have a shader and textures that an earlier draw had, so the answers stand until one of the things they came from moves: the ID's or the
// sampler's registration, the serial's image, an image replaced in place. The images are marked as used once a frame and fence. Recording thread only
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
#include "vka_texkeep.h"
uint64_t vka_frame(void);
enum { KEPT_BITS = 10 };
static texkeep g_kept[VKA_NSTAGE][1 << KEPT_BITS];   // (by stage: one stage of a draw never takes the place of another)
texkeep_now g_texkeep[VKA_NSTAGE];
int vka_texkeep_on;
uint64_t g_texkeep_kept, g_texkeep_asked;

static int is_texture(const vka_res *r) { return r->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r->desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || r->desc == VK_DESCRIPTOR_TYPE_SAMPLER; }
static int is_other_image(const vka_res *r) { return r->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || r->desc == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || r->desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER; }
static int stands(const texkeep_one *t) {
    return (!t->tid || (atomic_load_explicit(&g_tver[t->tid], memory_order_acquire) == t->ver && vksm_stamp_valid(g_map_epochs, (vksm_stamp){t->bucket, t->epoch})))
        && (!t->sid || atomic_load_explicit(&g_sver[t->sid], memory_order_acquire) == t->sver);
}
static int all_stand(const texkeep *k, const vka_shader *sh, const vka_res *r, int n, int pool) {
    if (k->sh != sh || k->n != n || k->pool != pool || k->gen != atomic_load_explicit(&g_tgen, memory_order_acquire)) return 0;
    for (const texkeep_one *t = k->t, *end = t + k->nt; t < end; t++)
        if (r[t->at].tid != t->tid || r[t->at].sid != t->sid || !stands(t)) return 0;
    return 1;
}
static void mark_used(texkeep *k) {
    uint64_t frame = vka_frame(), fence = vka_rp_fence();
    if (k->frame == frame && k->fence == fence) return;
    for (int i = 0; i < k->nt; i++) if (k->t[i].im) vka_tex_read(k->t[i].im);
    k->frame = frame; k->fence = fence;
}
static int drawn_into(const texkeep *k) {
    if (!(k->images & g_fb_bits)) return 0;
    for (int i = 0; i < k->nt; i++) for (int j = 0; j < g_nfb; j++) if (k->t[i].im && k->t[i].im->img == g_fb_im[j]) return 1;
    return 0;
}
void vka_texkeep_check(int st, const vka_shader *sh, const vka_res *r, int n, int pool) {
    uint64_t h = (uint64_t)(uintptr_t)sh;
    for (int i = 0; i < n; i++) if (is_texture(&r[i])) h = (h ^ (uint64_t)(uint32_t)r[i].tid << 16 ^ (uint64_t)(uint32_t)r[i].sid) * UINT64_C(0x9e3779b97f4a7c15);
    texkeep *k = &g_kept[st][(h * UINT64_C(0x9e3779b97f4a7c15)) >> (64 - KEPT_BITS)];
    int same = all_stand(k, sh, r, n, pool);
    if (same) mark_used(k); else k->sh = NULL;   // (this draw writes its own, or none when it is skipped)
    g_texkeep[st] = (texkeep_now){k, same, same && drawn_into(k)};
}
void vka_texkeep_fill(int st, const vka_shader *sh, const vka_res *r, int n, int pool, const VkDescriptorImageInfo *ii) {
    if (g_texkeep[st].same) return;   // (kept, but in the open pass: its views are cut for that pass only)
    texkeep *k = g_texkeep[st].k;
    k->nt = 0; k->images = 0; k->gen = atomic_load_explicit(&g_tgen, memory_order_acquire);
    for (int i = 0; i < n; i++) {
        if (is_other_image(&r[i])) return;
        if (!is_texture(&r[i])) continue;
        if (!k->nt) g_texkeep_asked++;
        if (k->nt == TEXKEEP_MAX || i > UINT8_MAX) return;
        texkeep_one *t = &k->t[k->nt++];
        *t = (texkeep_one){.tid = r[i].tid, .sid = r[i].sid, .at = (uint8_t)i, .dim = r[i].dim, .ii = ii[i]};
        if (t->sid && (t->sid < 0 || t->sid >= SAMP_IDS || !g_sver)) return;
        if (t->sid) t->sver = atomic_load_explicit(&g_sver[t->sid], memory_order_acquire);
        if (t->tid && !vka_tex_memo_stamp(t->tid, t->dim, ii[i].imageView, &t->im, &t->ver, &t->bucket, &t->epoch)) return;
        if (t->im) k->images |= fb_bit(t->im->img);
    }
    k->n = n; k->pool = pool; k->frame = vka_frame(); k->fence = vka_rp_fence(); k->sh = sh;
}
#endif
