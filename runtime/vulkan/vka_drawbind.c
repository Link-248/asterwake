// Drawing, one part: what a draw or dispatch reads and writes (buffers in guest memory, textures, samplers) becomes its descriptors
#if defined(__ANDROID__)
#include "vka_draw_parts.h"
extern int vka_samp_filter;   // set at device initialization
static vka_span ub_spans[UB_SHADOW_COUNT];

// ---------- Guest memory as descriptors ----------
int cpu_read(uint64_t addr, void *out, size_t n) {   // guest bytes as the CPU sees them now, overlaid with any inline updates deferred in the open pass
    int ok = vka_addr(addr, n, NULL, NULL, NULL) ? (memcpy(out, (const void *)(uintptr_t)addr, n), 1) : !plat_mem_read(addr, out, n);
    if (ok && UB.n) ub_apply(addr, out, n);
    return ok;
}
int rd_cb(void *ctx, uint64_t addr, void *out, size_t n) {
    (void)ctx;   // Only SBUF_UBO reads eight bytes. A possible shader store keeps the CPU read of the whole pointer.
    return (n == 8 && VKA_ENV("DM_VK_PTR_PENDING", 1) && vka_tex_storage_pointer(addr, out)) || cpu_read(addr, out, n);
}
static int rd_compute(void *ctx, uint64_t addr, void *out, size_t n) {
    return (n == 4 && vka_tex_compute_handle(addr, out)) || rd_cb(ctx, addr, out, n);
}
int vka_cpu_read(uint64_t addr, void *out, size_t n) { return cpu_read(addr, out, n); }
// DM_VK_TEX_STATS_TABLE (vka_nanscan.c has the format): the bindless textures a draw reads through a record table of handles in a storage buffer, added to ims / bs / ts
// (m used of cap); returns the new count. Words are read as the CPU sees them now (the records are the CPU's). Every texture is scanned once a frame (the draw's own inputs too)
static const vka_res *res_buf(const vka_res *r, int n, int binding) { for (int i = 0; i < n; i++) if (r[i].what == VKA_R_BUF && r[i].binding == binding) return &r[i]; return NULL; }
// A uniform word of the fragment stage: guest memory (VKA_R_BUF) or a driver segment the host fills (VKA_R_DRV, c0 / c2: the words the shader reads, from vka_drv_fill). The
// table's base is c0's storage buffer table, a driver segment, so a VKA_R_BUF-only read never found it. 1 = read, 0 = binding not there (-1 in *why) or word past its end
static int res_word(const vka_bstate *s, const vka_res *r, int n, int binding, int word, uint32_t *v) {
    for (int i = 0; i < n; i++) {
        if (r[i].binding != binding || word < 0) continue;
        if (r[i].what == VKA_R_BUF) return (!r[i].size || (uint64_t)word * 4 + 4 <= r[i].size) && cpu_read(r[i].addr + (uint64_t)word * 4, v, 4);
        if (r[i].what == VKA_R_DRV) {
            _Static_assert(sizeof s->push.graphics <= DMSH_DRV_SIZE, "push blocks fit the driver segment");
            static uint8_t seg[DMSH_DRV_SIZE];
            size_t sz = vka_drv_size(1, r[i].bank); if ((size_t)word * 4 + 4 > sz) return 0;
            vka_drv_fill(s, 1, r[i].bank, 0, seg); memcpy(v, seg + (size_t)word * 4, 4); return 1;
        }
        return 0;
    }
    return 0;
}
static const char *res_what(const vka_res *r, int n, int binding) {   // for the failure line: what the walk found at that binding
    static const char *nm[] = {"null", "buffer", "c1", "support", "driver segment", "texture", "image", "buffer texture", "gmem map", "gmem log", "shared spill"};
    for (int i = 0; i < n; i++) if (r[i].binding == binding) return r[i].what < sizeof nm / sizeof *nm ? nm[r[i].what] : "other";
    return "absent";
}
int texstats_table(const vka_bstate *s, uint64_t fs, const vka_res *r, int n, vka_img **ims, int *bs, int *ts, int m, int cap) {
    uint64_t vka_frame(void);
    int k0 = 0;   // the draw's own inputs: each texture once a frame (DM_VK_TEX_STATS_DRAWS > 1 scans several draws that share most of them)
    for (int i = 0; i < m; i++) if (vka_texstats_table_new(ts[i])) { ims[k0] = ims[i]; bs[k0] = bs[i]; ts[k0++] = ts[i]; }
    m = k0;
    char e[160]; if (!vka_env_str("DM_VK_TEX_STATS_TABLE", e, sizeof e) || !*e) return m;
    int sb, bu, bw, au, aw, iu, iw[4], ni = 0, off[4], no = 0; char *q = e, *x;
    sb = (int)strtol(q, &x, 10); if (*x != ',') return m; q = x + 1;
    bu = (int)strtol(q, &x, 10); if (*x != ':') return m; bw = (int)strtol(x + 1, &x, 10); if (*x != ',') return m; q = x + 1;
    au = (int)strtol(q, &x, 10); if (*x != ':') return m; aw = (int)strtol(x + 1, &x, 10); if (*x != ',') return m; q = x + 1;
    iu = (int)strtol(q, &x, 10); if (*x != ':') return m;
    do { iw[ni++] = (int)strtol(x + 1, &x, 10); } while (*x == '/' && ni < 4);
    if (*x != ',') return m;
    do { off[no++] = (int)strtol(x + 1, &x, 10); } while (*x == '/' && no < 4);
    const vka_res *t = res_buf(r, n, sb); uint32_t base = 0, bias = 0;
    int okb = res_word(s, r, n, bu, bw, &base), oka = res_word(s, r, n, au, aw, &bias);
    if (!t || !okb || !oka) {
        if (vka_texstats_room()) VLOG("tex stats table: frame %llu fragment %016llx: not readable: storage binding %d %s (%s), base word %d:%d %s (%s), bias word %d:%d %s (%s)", (unsigned long long)vka_frame(), (unsigned long long)fs,
                                      sb, t ? "ok" : "missing", res_what(r, n, sb), bu, bw, okb ? "ok" : "missing", res_what(r, n, bu), au, aw, oka ? "ok" : "missing", res_what(r, n, au));
        return m;
    }
    for (int k = 0; k < ni; k++) {
        uint32_t v = 0; if (!res_word(s, r, n, iu, iw[k], &v)) continue;
        uint64_t rec = (v & 0xC0000000u) == 0x80000000u ? (uint64_t)(((v & 0xFFFFFu) + bias) << 5) : 0, a = t->addr + (base & 63u) + rec;
        uint32_t w[8] = {0}; int ok = cpu_read(a, w, sizeof w);
        char hb[200] = ""; size_t o = 0;
        for (int j = 0; j < no && o < sizeof hb - 48; j++) {
            uint32_t h = 0; if (ok && off[j] >= 0 && off[j] + 4 <= 32) memcpy(&h, (const uint8_t *)w + off[j], 4);
            int tid = (int)(h & 0xFFFFFu), sid = (int)(h >> 20);
            o += (size_t)snprintf(hb + o, sizeof hb - o, "; +%d: handle %#x (texture ID %d sampler %d)", off[j], h, tid, sid);
            if (!tid || m >= cap || !vka_texstats_table_new(tid)) continue;
            ims[m] = vka_tex_id_img(tid, g_draw_cb); bs[m] = 1000 + 100 * k + off[j]; ts[m++] = tid;
            if (vka_texstats_desc_new(fs, bs[m - 1], tid)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why); vka_img *im = ims[m - 1];
                VLOG("tex stats: fragment %016llx table binding %d texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", (unsigned long long)fs, bs[m - 1], tid, sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); }
        }
        if (vka_texstats_room())
            VLOG("tex stats table: frame %llu fragment %016llx index %d:%d = %#x (%s), bias %#x, base %#x: record %#llx at %#llx%s: %08x %08x %08x %08x %08x %08x %08x %08x%s", (unsigned long long)vka_frame(), (unsigned long long)fs,
                 iu, iw[k], v, (v & 0xC0000000u) == 0x80000000u ? "a record" : "none: record 0", bias, base, (unsigned long long)rec, (unsigned long long)a, ok ? "" : " (not readable)", w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], hb);
    }
    return m;
}
// DM_VK_TEX_STATS_HANDLES=<binding>:<first word>:<stride words>:<count> (live, with DM_VK_TEX_STATS): also the bindless textures named by a plain array of combined handles
// in the fragment stage's buffer at that binding (Kirby Air Riders' lit materials: a 32 KiB uniform table, one handle every 4 words), read as the CPU sees it now. Texture ID =
// low 20 bits. Each texture not yet scanned this frame is scanned as an input, logged with binding 2000 + its place in the array, and described once with its handle
int texstats_handles(uint64_t fs, const vka_res *r, int n, vka_img **ims, int *bs, int *ts, int m, int cap) {
    char e[64]; int b, first, stride, cnt;
    if (!vka_env_str("DM_VK_TEX_STATS_HANDLES", e, sizeof e) || sscanf(e, "%d:%d:%d:%d", &b, &first, &stride, &cnt) != 4 || stride < 1) return m;
    const vka_res *t = res_buf(r, n, b);
    if (!t) { if (vka_texstats_room()) VLOG("tex stats handles: fragment %016llx: binding %d is %s", (unsigned long long)fs, b, res_what(r, n, b)); return m; }
    for (int i = 0; i < cnt && m < cap; i++) {
        uint64_t off = (uint64_t)(first + i * stride) * 4; uint32_t h = 0;
        if ((t->size && off + 4 > t->size) || !cpu_read(t->addr + off, &h, 4)) break;
        int tid = (int)(h & 0xFFFFFu), sid = (int)(h >> 20);
        if (!tid || !vka_texstats_table_new(tid)) continue;
        ims[m] = vka_tex_id_img(tid, g_draw_cb); bs[m] = 2000 + first + i * stride; ts[m++] = tid;
        if (vka_texstats_desc_new(fs, bs[m - 1], tid)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why); vka_img *im = ims[m - 1];
            VLOG("tex stats: fragment %016llx handle word %d (%#x) binding %d texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", (unsigned long long)fs, first + i * stride, h,
                 bs[m - 1], tid, sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); }
    }
    return m;
}
int vka_mesh_on(void) { return V.mesh && !V.memu; }
// A uniform buffer over virtual pages that lie apart, or that reaches a hole (it reads zeros there)
// ponytail: the CPU's bytes, so what the GPU wrote and has not finished is missing; copy the pieces on the GPU if a game fills such constants with it
static int ubo_gather(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi) {
    vka_span s; if (!vka_scratch(size, V.ub_align, &s)) return 0;
    for (uint64_t at = 0, k; at < size; at += k) {
        VkBuffer b; VkDeviceSize o; uint64_t p; uint8_t *to = (uint8_t *)s.ptr + at;
        k = vka_buffer_run(addr + at, size - at, &b, &o, &p);
        if (k && cpu_read(p, to, (size_t)k)) { late_host(LH_GATHER, addr, p, k); continue; }
        if (!k) { k = 4096 - (addr + at) % 4096; if (k > size - at) k = size - at; }
        memset(to, 0, (size_t)k);
    }
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, size}; return 1;
}
// A uniform buffer: bound in place when Vulkan's offset alignment allows (and no inline update is deferred over it in the open pass), else a scratch copy
static int ubo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi) {
    if (!size || size > V.ub_range) size = size ? V.ub_range : 65536 < V.ub_range ? 65536 : V.ub_range;
    VkBuffer b; VkDeviceSize o; uint64_t physical;
    uint64_t run = vka_buffer_run(addr, size, &b, &o, &physical);
    if (run && physical != addr) {   // in a virtual pool: at its pages' own address, or a copy when they lie apart
        if (run < size) return ubo_gather(addr, size, bi);
        addr = physical;
    }
    if (UB.n && vka_ub_overlaps(addr, run ? run : size)) {
        uint64_t sz = run && run < size ? run : size;
        if (V.ub_shadows) {
            int i = ub_memo_find(&ub_shadows, addr, sz, vka_ub_write_epoch());
            if (i >= 0) { *bi = (VkDescriptorBufferInfo){ub_spans[i].buf, ub_spans[i].off, sz}; return 1; }
        } else if (ub_shadow.valid && ub_shadow.m_seq == ub_shadow.seq && ub_shadow.addr == addr && ub_shadow.size == sz) { *bi = (VkDescriptorBufferInfo){ub_shadow.span.buf, ub_shadow.span.off, sz}; return 1; }
        vka_span s; if (!vka_scratch(sz, V.ub_align, &s)) return 0;
        int known = vka_tex_gw_read(addr, sz, s.ptr);
        if (!known && !cpu_read(addr, s.ptr, (size_t)sz)) memset(s.ptr, 0, (size_t)sz);
        if (!ub_shadow_owned(&UB, addr, sz)) late_host(LH_INLINE, addr, addr, sz);   // (vka_tex_gw_read takes the CPU's bytes too)
        if (V.ub_shadows) {
            if (known && ub_shadow_owned(&UB, addr, sz)) ub_spans[ub_memo_put(&ub_shadows, addr, sz)] = s;
        } else { ub_shadow.valid = 1; ub_shadow.m_seq = ub_shadow.seq; ub_shadow.addr = addr; ub_shadow.size = sz; ub_shadow.span = s; }
        *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz}; return 1;
    }
    if (run && !(o % V.ub_align) && !(addr % V.ub_align)) { *bi = (VkDescriptorBufferInfo){b, o, run}; return 1; }
    vka_span s; if (!vka_scratch(size, V.ub_align, &s)) return 0;
    late_host(LH_ALIGN, addr, addr, size);
    if (!cpu_read(addr, s.ptr, size)) { memset(s.ptr, 0, size); VRED_ONCE("uniform buffer at %#llx is not readable: it reads zeros", (unsigned long long)addr); }
    else if (run) VRED_ONCE("uniform buffer at %#llx is not %llu-byte aligned: bound as a copy of the CPU's bytes", (unsigned long long)addr, (unsigned long long)V.ub_align);
    else VRED_ONCE("uniform buffer at %#llx is not in placed guest RAM: bound as a copy of the CPU's bytes", (unsigned long long)addr);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, size}; return 1;
}
// DM_VK_SB_PEEK=<hex key>[,…] (diagnostic): the storage buffers those shaders may write, as the CPU sees them when the draw or dispatch is recorded and again once its
// submission has completed (vka_draw_peek_commit), to follow sums a shader leaves for the CPU (agl's scene analysis). The first DM_VK_SB_PEEK_LINES (default 200) lines from frame DM_VK_SB_PEEK_FROM (default 0) are logged
typedef struct sb_peek { struct sb_peek *next; uint64_t key, addr, size, frame, fence; int st, binding, flags, n; uint32_t w[64]; } sb_peek;
static sb_peek *g_peek;   // this submission's, handed to the completion at its commit
static _Atomic int g_peek_lines;
static int peek_room(void) {   // counts a line only while below the limit, so a larger DM_VK_SB_PEEK_LINES set later gives room again
    int lim = VKA_ENV("DM_VK_SB_PEEK_LINES", 200), n = atomic_load(&g_peek_lines);
    while (n < lim) if (atomic_compare_exchange_weak(&g_peek_lines, &n, n + 1)) return 1;
    return 0;
}
// DM_VK_SB_PEEK_AT / DM_VK_UB_PEEK_AT=<word>[,<word>…] (live): the first word of each window logged, one line per window (at most 8; default 0)
static int peek_ats(const char *key, int *at) {
    char b[128]; int n = 0;
    if (vka_env_str(key, b, sizeof b)) for (const char *q = b; *q && n < 8;) { char *e; long v = strtol(q, &e, 10); if (e == q) break; at[n++] = v < 0 ? 0 : (int)v; q = *e == ',' ? e + 1 : e; }
    if (!n) at[n++] = 0;
    return n;
}
static void peek_line1(const sb_peek *p, const char *when, uint64_t fence, int at) {
    int nz = 0; for (int i = 0; i < p->n; i++) nz += p->w[i] != 0;
    if (at < 0 || at + 8 > p->n) at = 0;   // the first of the 8 words shown
    const uint32_t *w = p->w + at;
    float f[8] = {0}; memcpy(f, w, sizeof f);
    VLOG("sb peek %s: frame %llu shader %016llx stage %d binding %d flags %#x addr %#llx size %#llx fence %llu: %d of %d words non-zero; words %d-%d %08x %08x %08x %08x %08x %08x %08x %08x (%g %g %g %g %g %g %g %g)", when,
         (unsigned long long)p->frame, (unsigned long long)p->key, p->st, p->binding, p->flags, (unsigned long long)p->addr, (unsigned long long)p->size, (unsigned long long)fence, nz, p->n, at, at + 7,
         w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
}
static void peek_line(const sb_peek *p, const char *when, uint64_t fence) {   // one line per DM_VK_SB_PEEK_AT window (the caller counted the first)
    int at[8], n = peek_ats("DM_VK_SB_PEEK_AT", at);
    for (int i = 0; i < n; i++) if (i == 0 || peek_room()) peek_line1(p, when, fence, at[i]); else break;
}
static void peek_done(void *arg) {
    for (sb_peek *p = arg, *nx; p; p = nx) {
        nx = p->next;
        if (cpu_read(p->addr, p->w, (size_t)p->n * 4) && peek_room()) peek_line(p, "done", p->fence);
        free(p);
    }
}
void vka_draw_peek_commit(uint64_t fence) { sb_peek *p = g_peek; g_peek = NULL; for (sb_peek *q = p; q; q = q->next) q->fence = fence; if (p) vka_after(fence, peek_done, p); }
// DM_VK_LATE_WRITE=<KiB> (diagnostic, vka_late_write.h): the first KiB of every uniform, storage and vertex buffer a draw or dispatch reads, kept when it is recorded and compared when
// its GPU work ends, before the game is told: `late write` names what the CPU changed in between. A line for the 1st to 8th change of a shader's binding, then for each power of two;
// a total every 512 fences. For telling whether a one-frame fault is data the game reused too early (or we read too late)
static int late_read(uint64_t addr, void *out, size_t n) { return vka_addr(addr, n, NULL, NULL, NULL) ? (memcpy(out, (const void *)(uintptr_t)addr, n), 1) : !plat_mem_read(addr, out, n); }
void late_note(uint64_t key, int st, int binding, uint64_t addr, uint64_t size) {
    int kib = VKA_ENV("DM_VK_LATE_WRITE", 0); if (kib <= 0) return;
    uint64_t vka_frame(void); uint32_t max = (uint32_t)(kib > 1024 ? 1024 : kib) << 10; VkBuffer b; VkDeviceSize o;
    uint64_t run = vka_addr_run(addr, size && size < max ? size : max, &b, &o);
    lw_note(addr, run ? run : size, max, key, st, binding, vka_frame(), now_ns(), vka_rp_gate_last(), 0, cpu_read);
}
// Guest bytes the host copies while it records (LH_, below): behind a closed gate the game may still write them, and the copy keeps the old ones
void late_host(int what, uint64_t id, uint64_t addr, uint64_t size) {
    int kib = VKA_ENV("DM_VK_LATE_WRITE", 0); if (kib <= 0) return;
    uint64_t vka_frame(void), g = vka_rp_gate_last();
    if (g) lw_note(addr, size, (uint32_t)(kib > 1024 ? 1024 : kib) << 10, id, 200, what, vka_frame(), now_ns(), g, 1, late_read);
}
void vka_late_host_tex(uint64_t serial, const void *mem, uint64_t size) { late_host(LH_TEX, serial, (uint64_t)(uintptr_t)mem, size); }
static void late_hit(const lw_rec *r, uint32_t off, uint32_t was, uint32_t now, uint32_t words) {   // (under late_mu: the completion thread, or the one that opens a gate)
    static struct { uint64_t h; uint32_t n; } seen[4096]; uint64_t h = ((r->key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->st << 40) ^ (uint64_t)(uint32_t)r->binding) | 1; uint32_t i = (uint32_t)(h ^ h >> 29) & 4095, k = 0;
    while (seen[i].h && seen[i].h != h && k++ < 4096) i = (i + 1) & 4095;
    if (k > 4096) return;
    seen[i].h = h; uint32_t n = ++seen[i].n; if (n > 8 && (n & (n - 1))) return;
    float f[2]; memcpy(&f[0], &was, 4); memcpy(&f[1], &now, 4);
    if (r->host) {
        static const char *const what[] = {"constants gathered from pages apart", "constants under inline updates", "constants copied for their alignment", "indices", "a draw count", "bindings read from memory", "a texture"};
        VRED("host copy too early: frame %llu fence %llu %s (%#llx) addr %#llx+%#x of %#x: %08x -> %08x (%g -> %g), %u words written before its gate opened%s, %.2f ms after the copy; time %u for this one", (unsigned long long)r->frame,
             (unsigned long long)r->fence, what[r->binding], (unsigned long long)r->key, (unsigned long long)r->addr, off, r->n, was, now, f[0], f[1], words, lw_is_gpu(r->addr + off) ? " (the GPU writes in this block too)" : "", (double)(now_ns() - r->ns) / 1e6, n);
        return;
    }
    VLOG("late write: frame %llu fence %llu shader %016llx stage %d binding %d addr %#llx+%#x of %#x: %08x -> %08x (%g -> %g), %u words changed within %.2f ms of recording; change %u of this binding", (unsigned long long)r->frame,
         (unsigned long long)r->fence, (unsigned long long)r->key, r->st, r->binding, (unsigned long long)r->addr, off, r->n, was, now, f[0], f[1], words, (double)(now_ns() - r->ns) / 1e6, n);
}
void vka_late_gpu(uint64_t addr, uint64_t n) { if (VKA_ENV("DM_VK_LATE_WRITE", 0) > 0) lw_gpu(addr, n); }
void vka_late_commit(uint64_t fence) { if (VKA_ENV("DM_VK_LATE_WRITE", 0) > 0) lw_commit(fence); }
static pthread_mutex_t late_mu = PTHREAD_MUTEX_INITIALIZER;
static void late_hit_locked(const lw_rec *r, uint32_t off, uint32_t was, uint32_t now, uint32_t words) { pthread_mutex_lock(&late_mu); late_hit(r, off, was, now, words); pthread_mutex_unlock(&late_mu); }
void vka_late_gate(uint64_t gate) { if (VKA_ENV("DM_VK_LATE_WRITE", 0) > 0) lw_gate(gate, late_read, late_hit_locked); }
void vka_late_check(uint64_t done) {
    if (VKA_ENV("DM_VK_LATE_WRITE", 0) <= 0) return;
    lw_check(done, late_read, late_hit_locked);
    static uint64_t next; if (!LW.ranges || done < next) return;   // the first line says the check runs
    next = done + 512;
    VLOG("late write: total at fence %llu: %llu ranges, %llu MiB compared, %llu changed by the CPU, %llu left out (memory limit), %llu not readable; %llu written by the game before their gate opened (allowed); host copies behind a closed gate %llu, too early %llu", (unsigned long long)done, (unsigned long long)LW.ranges,
         (unsigned long long)(LW.bytes >> 20), (unsigned long long)LW.changed, (unsigned long long)LW.dropped, (unsigned long long)LW.unread, (unsigned long long)LW.filled, (unsigned long long)LW.hosts, (unsigned long long)LW.early);
}
// DM_VK_RANGE_WATCH=<hex addr>[+<hex bytes>] (diagnostic, default 16 bytes, at most 64): who writes those guest bytes, whatever the path (a storage binding, a store through a
// loaded address, a copy, a fill, inline data). In DM_VK_RANGE_WATCH_FRAMES (default 3) frames from DM_VK_RANGE_WATCH_FROM, the GPU copies the range into a slot of its own
// before the submission's first dispatch or transfer (vka_rw_pre) and after each one (vka_rw_point); once the submission is done, every step that changed the bytes is logged with its
// shader key or transfer (`range watch`), then the bytes the CPU reads. Draws are not separated: what a draw writes shows at the next step or the submission's end ('e')
enum { RW_SLOTS = 192, RW_SUBS = 8 };
typedef struct { vka_span s; uint64_t frame, fence, addr; int n, len, busy; uint8_t rec[64]; struct { uint64_t key, a, b; char kind; } ev[RW_SLOTS]; } rw_sub;
static rw_sub g_rws[RW_SUBS], *g_rwc;
static _Atomic int g_rw_lines;
// The range is parsed again when a switch changes (vka_env_gen): live, so a buffer whose address moves from launch to launch can be watched once a peek has named it
static int rw_range(uint64_t *addr, int *len) {
    static uint64_t a; static int n; static uint32_t gen = ~0u;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { const char *q = getenv("DM_VK_RANGE_WATCH"); char *e = NULL; a = q ? strtoull(q, &e, 16) : 0; n = 0;
        if (a) { n = e && *e == '+' ? (int)strtol(e + 1, NULL, 16) : 16; if (n <= 0) n = 16; if (n > 64) n = 64; n = (n + 3) & ~3; }
        gen = g; }
    *addr = a; *len = n; return n > 0;
}
static void rw_copy(VkCommandBuffer cb, rw_sub *w, uint64_t addr) {
    VkBuffer b; VkDeviceSize o; if (!vka_addr(addr, (uint64_t)w->len, &b, &o, NULL)) return;
    VkBufferCopy c = {o, w->s.off + (VkDeviceSize)w->n * 64, (VkDeviceSize)w->len}; vk.vkCmdCopyBuffer(cb, b, w->s.buf, 1, &c); vka_barrier(cb);
}
static int rw_on(VkCommandBuffer cb, uint64_t *addr, int *len) {
    uint64_t vka_frame(void);
    if (!cb || !rw_range(addr, len)) return 0;
    uint64_t f = vka_frame(), from = (uint64_t)VKA_ENV("DM_VK_RANGE_WATCH_FROM", 0);
    return f >= from && f < from + (uint64_t)VKA_ENV("DM_VK_RANGE_WATCH_FRAMES", 3);
}
// Before a dispatch or transfer: the submission's first one takes a slot set and copies the bytes before it (slot 0)
void vka_rw_pre(VkCommandBuffer cb) {
    uint64_t addr, vka_frame(void); int len; if (g_rwc || !rw_on(cb, &addr, &len)) return;
    for (int i = 0; i < RW_SUBS && !g_rwc; i++) if (!__atomic_load_n(&g_rws[i].busy, __ATOMIC_ACQUIRE)) g_rwc = &g_rws[i];
    if (!g_rwc) return;   // all in flight: this submission is not followed
    if (!g_rwc->s.ptr && !vka_static((VkDeviceSize)RW_SLOTS * 64, 64, &g_rwc->s)) { g_rwc = NULL; return; }
    g_rwc->busy = 1; g_rwc->n = 0; g_rwc->len = len; g_rwc->addr = addr; g_rwc->frame = vka_frame(); cpu_read(addr, g_rwc->rec, (size_t)len);
    g_rwc->ev[0].kind = 's'; vka_barrier(cb); rw_copy(cb, g_rwc, addr); g_rwc->n = 1;
}
// After a dispatch (kind 'd', key: its shader) or a transfer ('c' copy a -> b, 'f' fill of b, 'u' inline data into b, 't' a texture's bytes written into b) that the replay recorded into cb
void vka_rw_point(VkCommandBuffer cb, char kind, uint64_t key, uint64_t a, uint64_t b) {
    uint64_t addr; int len; if (!g_rwc || !rw_on(cb, &addr, &len) || g_rwc->n >= RW_SLOTS) return;
    g_rwc->ev[g_rwc->n].kind = kind; g_rwc->ev[g_rwc->n].key = key; g_rwc->ev[g_rwc->n].a = a; g_rwc->ev[g_rwc->n].b = b;
    vka_barrier(cb); rw_copy(cb, g_rwc, addr); g_rwc->n++;
}
static void rw_hex(const uint8_t *p, int n, char *o) { for (int i = 0; i < n; i += 4) { uint32_t v; memcpy(&v, p + i, 4); o += sprintf(o, "%s%08x", i ? " " : "", v); } }
static void rw_done(void *arg) {   // a submission whose bytes no step changed, which the CPU reads as the GPU left them and as it read them when recorded, is not logged
    rw_sub *w = arg; uint64_t addr = w->addr;
    char h[64 * 9 + 8], h2[64 * 9 + 8], fl[160]; uint8_t now[64];
    int any = 0; for (int i = 1; i < w->n && !any; i++) any = memcmp(w->s.ptr + (size_t)i * 64, w->s.ptr + (size_t)(i - 1) * 64, (size_t)w->len) != 0;
    int rd = cpu_read(addr, now, (size_t)w->len), last = w->n - 1;
    if (!any && rd && !memcmp(now, w->s.ptr + (size_t)last * 64, (size_t)w->len) && !memcmp(now, w->rec, (size_t)w->len)) { __atomic_store_n(&w->busy, 0, __ATOMIC_RELEASE); return; }
    if (atomic_fetch_add(&g_rw_lines, 1) < VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) { rw_hex(w->rec, w->len, h); rw_hex(w->s.ptr, w->len, h2);
        VLOG("range watch: frame %llu fence %llu: %d steps; at recording the CPU read %s, the GPU before the first step %s", (unsigned long long)w->frame, (unsigned long long)w->fence, w->n - 1, h, h2); }
    for (int i = 1; i < w->n; i++) {
        const uint8_t *p = w->s.ptr + (size_t)i * 64, *q = p - 64;
        if (!memcmp(p, q, (size_t)w->len) || atomic_fetch_add(&g_rw_lines, 1) >= VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) continue;
        rw_hex(p, w->len, h); fl[0] = 0; for (int j = 0; j < w->len / 4 && j < 8; j++) { float x; memcpy(&x, p + 4 * j, 4); snprintf(fl + strlen(fl), sizeof fl - strlen(fl), "%s%g", j ? " " : "", x); }
        if (w->ev[i].kind == 'd') VLOG("range watch: frame %llu step %d dispatch of %016llx wrote %s (%s)", (unsigned long long)w->frame, i, (unsigned long long)w->ev[i].key, h, fl);
        else if (w->ev[i].kind == 'e') VLOG("range watch: frame %llu step %d the submission's end (draws since the last step) wrote %s (%s)", (unsigned long long)w->frame, i, h, fl);
        else VLOG("range watch: frame %llu step %d %s %#llx -> %#llx wrote %s (%s)", (unsigned long long)w->frame, i, w->ev[i].kind == 'c' ? "copy" : w->ev[i].kind == 'f' ? "fill" : w->ev[i].kind == 'u' ? "inline data" : "texture to buffer",
                  (unsigned long long)w->ev[i].a, (unsigned long long)w->ev[i].b, h, fl);
    }
    if (rd && atomic_fetch_add(&g_rw_lines, 1) < VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) { rw_hex(now, w->len, h);
        VLOG("range watch: frame %llu fence %llu done: the CPU reads %s", (unsigned long long)w->frame, (unsigned long long)w->fence, h); }
    __atomic_store_n(&w->busy, 0, __ATOMIC_RELEASE);
}
void vka_rw_commit(uint64_t fence) { rw_sub *w = g_rwc; g_rwc = NULL; if (w) { w->fence = fence; vka_after(fence, rw_done, w); } }
// DM_VK_SB_WATCH=1 with DM_VK_SB_PEEK (diagnostic): the storage buffers the peeked shaders may write are watched, and every other shader's uniform or storage buffer binding
// over one of them is logged once (shader, stage, binding, uniform or storage, its range and whether a uniform buffer is bound in place or as a copy of the CPU's bytes), to
// find who consumes what the peeked shaders leave (agl's scene analysis). Reads through raw global memory or loaded addresses are not seen
static struct { uint64_t key, lo, hi; } g_sbw[64];
static _Atomic int g_nsbw;
static void sb_watch_add(uint64_t key, const vka_res *r) {
    if (!VKA_ENV("DM_VK_SB_WATCH", 0) || !(r->flags & DMSH_VK_BF_RW)) return;
    uint64_t lo = r->addr, hi = r->addr + (r->size ? r->size : 256);
    int n = atomic_load(&g_nsbw); for (int i = 0; i < n; i++) if (g_sbw[i].lo == lo && g_sbw[i].hi == hi) return;
    if (n >= 64) return;
    g_sbw[n].key = key; g_sbw[n].lo = lo; g_sbw[n].hi = hi; atomic_store(&g_nsbw, n + 1);   // (the recording thread only)
    VLOG("sb watch: shader %016llx binding %u writes %#llx-%#llx: watched", (unsigned long long)key, r->binding, (unsigned long long)lo, (unsigned long long)hi);
}
static int tex_peek_new(uint64_t h);
static void sb_watch_use(uint64_t key, int st, const vka_res *r, int storage, const VkDescriptorBufferInfo *bi) {
    int n = V.replay_hot ? atomic_load_explicit(&g_nsbw, memory_order_relaxed) : atomic_load(&g_nsbw); if (!n) return;
    uint64_t lo = r->addr, hi = r->addr + (r->size ? r->size : 65536);
    for (int i = 0; i < n; i++) {
        if (g_sbw[i].key == key || lo >= g_sbw[i].hi || hi <= g_sbw[i].lo) continue;
        if (!tex_peek_new(~((key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->binding << 48) ^ ((uint64_t)i << 32) ^ ((uint64_t)st << 40) ^ (uint64_t)storage))) continue;
        VkBuffer b; VkDeviceSize o; int inplace = 0;
        if (!storage && bi) inplace = vka_addr_run(r->addr, 1, &b, &o) && bi->buffer == b;
        uint64_t vka_frame(void);
        VLOG("sb watch: frame %llu shader %016llx stage %d binding %u %s %#llx size %#llx flags %#x reads what %016llx writes at %#llx-%#llx", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding,
             storage ? "storage" : inplace ? "uniform (in place)" : "uniform (a copy of the CPU's bytes)", (unsigned long long)r->addr, (unsigned long long)r->size, r->flags,
             (unsigned long long)g_sbw[i].key, (unsigned long long)g_sbw[i].lo, (unsigned long long)g_sbw[i].hi);
    }
}
// DM_VK_GMEM_REACH=<MiB> (diagnostic, with DM_VK_SB_PEEK): each 64-bit word of a peeked buffer's first 32 words that lies in a placed segment is taken as a pointer the
// shader loads (raw global memory, the GMEM_MAP table's search), and that pointer and the given MiB after it (a 64 KiB step) are classified as the table finds them: in no
// segment, by the hint of its 2 MiB chunk, by a search of the whole table, or also by a 6-step search (entries 0..63 only: libraries built before e5c087f6, whose
// simplify_helpers cut the search, docs/reference/shaders.md "Global memory at an address loaded from memory"). Logged as `gmem reach`
static void gmem_reach(uint64_t key, const sb_peek *p) {
    static int span = -1; if (span < 0) span = VKA_ENV("DM_VK_GMEM_REACH", 0);
    if (span <= 0) return;
    static uint64_t lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES];
    static uint32_t slot[DMSH_GMEM_MAP_ENTRIES];   // the hint each slot holds as gmem_map writes it: chunk << 13 | entry
    int k = vka_mem_chunks(lo, hi, bda, DMSH_GMEM_MAP_ENTRIES - 1);
    memset(slot, 0, sizeof slot);
    for (int i = 0; i < k; i++) {
        uint64_t sz = 1ull << DMSH_GMEM_HINT_SHIFT, first = (lo[i] + sz - 1) >> DMSH_GMEM_HINT_SHIFT, last = hi[i] >> DMSH_GMEM_HINT_SHIFT;
        for (uint64_t c = first; c < last && c < (1ull << (32 - 13)); c++) slot[c % DMSH_GMEM_MAP_ENTRIES] = (uint32_t)(c << 13 | (unsigned)(i + 1));
    }
    #define SEG(a, out) do { int l_ = 0, h_ = k - 1; out = -1; while (l_ <= h_) { int m_ = (l_ + h_) / 2; if ((a) < lo[m_]) h_ = m_ - 1; else if ((a) >= hi[m_]) l_ = m_ + 1; else { out = m_; break; } } } while (0)
    for (int w = 0; w + 1 < p->n && w < 32; w += 2) {
        uint64_t ptr = (uint64_t)p->w[w] | (uint64_t)p->w[w + 1] << 32; int s0; SEG(ptr, s0);
        if (s0 < 0) continue;
        int none = 0, hint = 0, srch6 = 0, lost = 0, n = 0, maxe = 0;
        for (uint64_t a = ptr; a < ptr + ((uint64_t)span << 20); a += 1u << 16, n++) {
            int s; SEG(a, s);
            if (s < 0) { none++; continue; }
            uint64_t c = a >> DMSH_GMEM_HINT_SHIFT; uint32_t h = slot[c % DMSH_GMEM_MAP_ENTRIES];
            int e = s + 1; if (e > maxe) maxe = e;
            if ((h & 8191) == (uint32_t)e && (h >> 13) == (uint32_t)c && (a >> 32) < 256) hint++;
            else if (e <= 63) srch6++;
            else lost++;
        }
        VLOG("gmem reach: frame %llu shader %016llx binding %d word %d pointer %#llx: table entry %d of %d (segment %#llx-%#llx); its %d MiB in 64 KiB steps: %d in no segment, %d by the hint, %d by a 6-step search, %d only by the whole-table search (entries up to %d)",
             (unsigned long long)p->frame, (unsigned long long)key, p->binding, w, (unsigned long long)ptr, s0 + 1, k, (unsigned long long)lo[s0], (unsigned long long)hi[s0], span, none, hint, srch6, lost, maxe);
    }
    #undef SEG
}
static void sb_peek_note(uint64_t key, int st, const vka_res *r) {
    static uint64_t keys[64]; static int nk = -1;
    if (nk < 0) { nk = 0; for (const char *q = getenv("DM_VK_SB_PEEK"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    int hit = 0; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    if (hit) sb_watch_add(key, r);
    if (!hit || atomic_load(&g_peek_lines) >= VKA_ENV("DM_VK_SB_PEEK_LINES", 200)) return;
    uint64_t vka_frame(void);
    if (vka_frame() < (uint64_t)VKA_ENV("DM_VK_SB_PEEK_FROM", 0)) return;   // not yet: the lines are kept for the frames asked for
    sb_peek *p = calloc(1, sizeof *p); if (!p) return;
    p->key = key; p->addr = r->addr; p->size = r->size; p->frame = vka_frame(); p->st = st; p->binding = (int)r->binding; p->flags = (int)r->flags;
    p->n = r->size && r->size < 256 ? (int)(r->size / 4) : 64;
    if (!cpu_read(p->addr, p->w, (size_t)p->n * 4)) { free(p); return; }
    if (peek_room()) { peek_line(p, "recorded", 0); gmem_reach(key, p); }
    p->next = g_peek; g_peek = p;
}
// DM_VK_UB_PEEK=<hex key>[,…] (diagnostic): the uniform buffers (constant buffers) those shaders' draws and dispatches bind from guest memory, as the CPU sees them when
// recorded: 16 words from word DM_VK_UB_PEEK_AT (default 0) as hex and float, to check a pass's parameters (a tone map's curve, a colour matrix). Shares DM_VK_SB_PEEK_FROM / _LINES
static void ub_peek_note(uint64_t key, int st, const vka_res *r) {
    static uint64_t keys[64]; static int nk = -1;
    if (nk < 0) { nk = 0; for (const char *q = getenv("DM_VK_UB_PEEK"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    int hit = 0; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    uint64_t vka_frame(void);
    if (!hit || vka_frame() < (uint64_t)VKA_ENV("DM_VK_SB_PEEK_FROM", 0) || !peek_room()) return;
    int ats[8], na = peek_ats("DM_VK_UB_PEEK_AT", ats);   // one line per window, each counted
    for (int i = 0; i < na; i++) {
        if (i && !peek_room()) return;
        int at = ats[i];
        uint32_t w[16]; float f[16];
        if (!cpu_read(r->addr + (uint64_t)at * 4, w, sizeof w)) { VLOG("ub peek: frame %llu shader %016llx stage %d binding %u addr %#llx: not readable", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, (unsigned long long)r->addr); return; }
        memcpy(f, w, sizeof f);
        VLOG("ub peek: frame %llu shader %016llx stage %d binding %u addr %#llx size %#llx words %d-%d %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x"
             " (%g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g)", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, (unsigned long long)r->addr, (unsigned long long)r->size, at, at + 15,
             w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15],
             f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
    }
}
// DM_VK_TEX_PEEK=<hex key>[,…] or `all` (diagnostic): each texture and image binding of those shaders' draws and dispatches (texture ID, what it stands for, its storage and its
// image, the view made or none), and the render targets of every pass that opens (rt_peek), to follow which textures share an image (a cube probe's faces and the lighting
// that samples it). The first DM_VK_TEX_PEEK_LINES (default 400) lines from frame DM_VK_TEX_PEEK_FROM (default 0)
static _Atomic int g_tpeek_lines;
static int tex_peek_on(uint64_t key) {
    static uint64_t keys[64]; static int nk = -1, all;
    if (nk < 0) { int n = 0; const char *q = getenv("DM_VK_TEX_PEEK");
        if (q && !strcmp(q, "all")) all = 1;
        else for (; q && *q && n < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[n++] = k; q = *e == ',' ? e + 1 : e; }
        nk = n; }
    if (!all && !nk) return 0;
    int hit = all || !key; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    uint64_t vka_frame(void);
    return hit && vka_frame() >= (uint64_t)VKA_ENV("DM_VK_TEX_PEEK_FROM", 0) && atomic_load(&g_tpeek_lines) < VKA_ENV("DM_VK_TEX_PEEK_LINES", 400);
}
static int tex_peek_room(void) { return atomic_fetch_add(&g_tpeek_lines, 1) < VKA_ENV("DM_VK_TEX_PEEK_LINES", 400); }
static int tex_peek_new(uint64_t h) {   // a line not logged yet (each binding, texture ID and outcome, each target and range: once a run)
    static _Atomic uint64_t seen[8192]; h |= 1;
    for (uint32_t i = (uint32_t)(h ^ h >> 29) & 8191, n = 0; n < 8192; i = (i + 1) & 8191, n++) {
        uint64_t o = 0; if (atomic_compare_exchange_strong(&seen[i], &o, h)) return 1;
        if (o == h) return 0;
    }
    return 0;
}
static void tex_peek(uint64_t key, int st, const vka_res *r, VkImageView v, int storage) {
    if (!tex_peek_on(key) || !tex_peek_new((key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->binding << 48) ^ ((uint64_t)(uint32_t)r->tid << 8) ^ (uint64_t)(v != 0) ^ ((uint64_t)st << 40)) || !tex_peek_room()) return;
    char why[400]; vka_tex_id_peek(r->tid, why, sizeof why);
    uint64_t vka_frame(void);
    VLOG("tex peek: frame %llu shader %016llx stage %d binding %u shape %#x%s texture ID %d sampler ID %d view %s: %s", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, r->dim,
         storage ? " (storage)" : "", r->tid, r->sid, v ? "made" : "none", why);
}
void rt_peek(const char *what, int i, const tex_t *t, const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl) {
    if (!tex_peek_on(0) || !tex_peek_new((t->serial * 0xC2B2AE3D27D4EB4Full) ^ ((uint64_t)lv << 56) ^ ((uint64_t)l0 << 40) ^ ((uint64_t)nl << 24) ^ (uint64_t)(uint8_t)what[0]) || !tex_peek_room()) return;
    uint64_t vka_frame(void);
    VLOG("rt peek: frame %llu %s %d: serial %llu target %d format %#x %ux%ux%u levels %u mem %p; drawn level %u layers %u+%u; image serial %llu mem %p %ux%u layers %u levels %u", (unsigned long long)vka_frame(), what, i,
         (unsigned long long)t->serial, t->d.target, t->d.format, t->d.width, t->d.height, t->d.depth, t->d.levels, (void *)t->mem, lv, l0, nl,
         im ? (unsigned long long)im->serial : 0ULL, im ? (const void *)im->mem : NULL, im ? im->w : 0, im ? im->h : 0, im ? im->layers : 0, im ? im->levels : 0);
}
// Only the first failed zero-length storage descriptor. Use the same stage metadata
// as walk_all. Never read the source buffer again or assume zero means indirect.
static __attribute__((cold, noinline)) void ssbo_origin(const vka_shader *sh, int st, const vka_res *res) {
    static _Atomic int once;
    if (atomic_load_explicit(&once, memory_order_relaxed) ||
        atomic_exchange_explicit(&once, 1, memory_order_relaxed)) return;
    const dmsh_vk_bind *src = NULL;
    for (unsigned j = 0; j < sh->e->bind_count; j++) {
        const dmsh_vk_bind *b = &sh->b[j];
        if (b->set != DMSH_VK_SET_DRAW || b->binding != res->binding || b->desc != res->desc ||
            res->elem >= (b->count ? b->count : 1)) continue;
        if (src) { src = NULL; break; }
        src = b;
    }
    const char *name = "unresolved";
    if (src && src->reg >= 0 && !(src->flags & DMSH_VK_BF_NOSLOT)) {
        switch (src->kind) {
        case DMSH_VK_KIND_SBUF_UBO: name = src->reg == DMSH_PUSH_BANK - 3 ? "sbuf_push" : "sbuf_ubo"; break;
        case DMSH_VK_KIND_SBUF: name = "sbuf"; break;
        case DMSH_VK_KIND_UBO_PTR: name = "ubo_ptr"; break;
        case DMSH_VK_KIND_CBUF: name = "cbuf"; break;
        }
    }
    extern void vka_storage_pool(uint64_t, char *, size_t);
    char pool[112]; vka_storage_pool(res->addr, pool, sizeof pool);
    VLOG("first size 0 storage miss at %#llx shader %016llx stage %d binding %u elem %u source %s reg %d off %d rw %d fallback %s, now %s",
         (unsigned long long)res->addr, (unsigned long long)sh->key, st, res->binding, res->elem, name, src ? src->reg : -1,
         src ? src->off : -1, !!(res->flags & DMSH_VK_BF_RW), V.null_desc ? "null" : "sink", pool);
}
__attribute__((weak)) void late_use(uint64_t a, uint64_t n) { (void)a; (void)n; }   // hle_nvnpool.c; the weak default is for the replay tools
static __attribute__((cold, noinline)) void ssbo_unplaced(uint64_t addr, uint64_t size, int mapped) {
    static _Atomic int once;
    if (atomic_exchange(&once, 1)) return;
    uint64_t gen;
    const char *page = nvn_sparse_buffer_snapshot(addr, &gen);
    VRED("storage buffer at %#llx is not in placed guest RAM: it is not bound (size %llu, sparse run %s, page now %s, mapping %llu)",
         (unsigned long long)addr, (unsigned long long)size, mapped ? "found" : "absent", page, (unsigned long long)gen);
}
// ponytail: only the first piece is marked as written for images over the same memory, as before views; mark every piece if a game samples what a split store wrote
static uint64_t ssbo_piece;   // bytes from *physical that are one physical piece (the last ssbo_desc)
int ssbo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi, uint64_t *physical) {
    VkBuffer b; VkDeviceSize o;
    uint64_t want = size && size < V.sb_range ? size : V.sb_range;
    uint64_t run = ssbo_piece = vka_buffer_run(addr, want, &b, &o, physical);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    if (!run && *physical == addr && vka_storage_after_hole(addr, want, bi, physical, &ssbo_piece)) return 1;
    if (run && *physical != addr && run < want) {
        VkBuffer vb; VkDeviceSize vo;
        uint64_t all = vka_storage_view(addr, want, &vb, &vo);
        if (all > run) { *bi = (VkDescriptorBufferInfo){vb, vo, all}; return 1; }
        if (!size) {   // of unknown size: bound below as its first piece alone, what lies behind it reads 0
            static _Atomic uint64_t cuts; uint64_t k = atomic_fetch_add_explicit(&cuts, 1, memory_order_relaxed) + 1;
            if (k <= 16 || !(k & (k - 1)))
                VLOG("storage buffer cut to its first piece #%llu: frame %llu, %#llx, %llu bytes", (unsigned long long)k, (unsigned long long)vka_frame(), (unsigned long long)addr, (unsigned long long)run);
        }
    }
#endif
    if (run && *physical != addr && size && run < want) {
        VRED_ONCE("storage buffer at %#llx spans separate physical ranges: it is not bound", (unsigned long long)addr);
        return 0;
    }
    if (!run) { late_use(addr, size); ssbo_unplaced(addr, size, *physical != addr); return 0; }   // (a pool left unplaced is there from the next draw on)
    *bi = (VkDescriptorBufferInfo){b, o, run}; return 1;
}
static vka_c2_src g_c2[VKA_NSTAGE];   // the handles g_dm[st][1].b was made from (kept across submissions: only the span is forgotten)
static struct { int valid; vka_span s; uint64_t k[4]; uint8_t b[DMSH_DRV_SIZE]; } g_dm[VKA_NSTAGE][3];   // k: what the bytes were filled from (drv_key)
static struct { int valid, count; uint64_t gen; vka_span s; } g_gm;
static struct { int valid; uint32_t ref; vka_span s; } g_sm_ref;   // the support buffer with the alpha test's reference (stage_writes)
static int g_drv_memo = 1, g_drv_stamp = 1;
uint64_t g_dm_hit, g_dm_miss, g_dm_stamp;
void drv_memo_reset(void) { for (int st = 0; st < VKA_NSTAGE; st++) for (int b = 0; b < 3; b++) g_dm[st][b].valid = 0; g_gm.valid = 0; g_sm_ref.valid = 0; g_drv_memo = VKA_ENV("DM_VK_DRV_MEMO", 1); g_drv_stamp = VKA_ENV("DM_VK_DRV_STAMP", 1); nvn_dirty_groups = VKA_ENV("DM_VK_DIRTY_GROUPS", 0); }
// What a graphics stage's segment is filled from (vka_bind.c vka_drv_fill), as stamps and values: c0 from the stage's storage buffers, the base instance and the sample
// count; c2 from the stage's texture, sampler and image handles (and the pools' bases when the shader reads the pools); the push bank from the pushed constants. The same
// key as the memo's: the same bytes, so the draw binds the memo's span without filling the segment and comparing it (DM_VK_DRV_STAMP, live from the next submission,
// default 1; 0: filled and compared every draw, as before). A c2 fill and compare is ~0.3 us a stage on the Mac (its 2.5 KB, 300 handle words)
// A reconstructed depth draw uses the colour draw's mesh bindings and the saved fragment bindings.
const vka_dstate *prepass_colour;
static const vka_dstate *stage_bindings(const vka_dstate *d, int st) {
    return prepass_colour && st != 1 ? prepass_colour : d;
}
static void drv_key(const vka_dstate *d, int st, int bi_, int pool, uint64_t k[4]) {
    k[3] = 0;
    if (bi_ == 0) { k[0] = d->s_ssbo[st]; k[1] = d->b.base_instance | (uint64_t)d->b.draw_number << 32; k[2] = d->b.samples | (uint64_t)d->b.mesh_groups[0] << 32; k[3] = d->b.mesh_groups[1] | (uint64_t)d->b.mesh_groups[2] << 32;
                   if (st == 1 && d->b.own_pos) { k[2] |= 1ull << 63; memcpy(&k[3], d->b.sample_pos, 8); } }
    else if (bi_ == 1) { k[0] = d->s_tex[st]; k[1] = pool ? (uint64_t)(uint32_t)d->b.tex_base | (uint64_t)(uint32_t)d->b.samp_base << 32 : 0; k[2] = (uint64_t)(pool != 0); }
    else { k[0] = d->s_push; k[1] = k[2] = 0; }
}
void vka_drv_fill_stage(const vka_bstate *, int, int, int, uint8_t *, int);
// AMapC0 places the compute image table and the remaining driver data in c2.
// A separate texture table, when present, bounds the translated tail.
static void compute_driver_tail(const vka_dstate *d, uint8_t *dst) {
    if (!d->cprog || !((d->b.message_bound & (1u << 5)) | d->b.accel_bound[5])) return;
    nvn_compute_tail t = nvn_prog_compute_tail(d->cprog);
    if (!t.tag) return;
    unsigned end = DMSH_C2_ROW * (t.images + t.accel), off = DMSH_C2_IMG + end;
    unsigned room = t.room_lo | (unsigned)t.room_hi << 8;
    unsigned limit = t.separate ? DMSH_C2_SEPTEX : DMSH_C2_SAMP;
    if (d->b.accel_bound[5] && t.accel) {
        if (t.accel > 32 || off > limit || end > room) {
            VRED_ONCE("compute acceleration rows outside translated driver layout");
            return;
        }
        memcpy(dst + off - 8u * t.accel, d->b.accel[5], 8u * t.accel);
    }
    if (!(d->b.message_bound & (1u << 5)) || !t.message) return;
    if (off + 16 > limit || end + 16 > room) {
        VRED_ONCE("compute message row outside translated driver layout");
        return;
    }
    memcpy(dst + off, &d->b.message[5], 16);
}
// What c0 says about the draw itself, kept in the binding state for vka_drv_fill_stage
void vka_draw_words(vka_bstate *b, const p_draw *dw, const p_draw_idx *di) {
    b->base_instance = (uint32_t)(dw ? dw->base_instance : di->base_instance);
    b->draw_number = (uint32_t)(dw ? dw->mdi_i : di->mdi_i);
    uint32_t yz = dw && dw->prim == NVN_PRIM_MESH && dw->instances > 0 ? (uint32_t)dw->instances : 0, y = yz & 0xffff, z = yz >> 16;
    b->mesh_groups[0] = y && z ? (uint32_t)dw->count / (y * z) : 0; b->mesh_groups[1] = z ? y : 0; b->mesh_groups[2] = z;
}
const c0_at *g_mesh_c0;   // by stage - 6: the c0 of an indirect mesh draw in three dimensions, its counts copied in by the GPU (vka_drawmesh.c); buf 0: none
static int drv_seg(const vka_dstate *d, int st, int bank, int pool, VkDescriptorBufferInfo *bi, c0_at *c0) {
    if (bank == 2) d = stage_bindings(d, st);
    size_t sz = vka_drv_size(st, bank); vka_span s;
    if (g_mesh_c0 && bank == 0 && (st == 6 || st == 7) && g_mesh_c0[st - 6].buf) { *bi = (VkDescriptorBufferInfo){g_mesh_c0[st - 6].buf, g_mesh_c0[st - 6].off, sz}; return 1; }
    // One memo slot per segment kind: c0, c2 and the push bank. Any other driver bank (an all-zero c17-style read of DMSH_DRV_SIZE bytes) takes the fill below: sharing
    // the push bank's slot, an all-zero push block matched it and the 0x100-byte span was bound with a 0xA00-byte range (other draws' scratch, or past the buffer)
    int bi_ = bank == 0 ? 0 : bank == 2 ? 1 : bank == DMSH_PUSH_BANK ? 2 : -1;
    if (g_drv_memo && bi_ >= 0 && st != 5 && sz <= DMSH_DRV_SIZE) {
        static uint8_t tmp[DMSH_DRV_SIZE];
        typeof(g_dm[0][0]) *m = &g_dm[st][bi_];
        uint64_t key[4]; drv_key(d, st, bi_, pool, key);
        if (g_drv_stamp && m->valid && !memcmp(m->k, key, sizeof key)) { g_dm_hit++; g_dm_stamp++; *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz}; return 1; }
        if (bi_ == 1 && VKA_ENV("DM_VK_DRV_ROWS", 0)) {   // (live; by default all of c2 is filled and compared, as below: the rows gave no speed on a Thor)
            if (vka_drv_c2(&d->b, st, pool, !(d->s_tex[st] & RECORDED_HANDLES), &g_c2[st], m->b)) m->valid = 0;
            memcpy(m->k, key, sizeof key);
            if (!m->valid) {
                if (!vka_scratch(sz, V.ub_align, &s)) return 0;
                memcpy(s.ptr, m->b, sz); m->s = s; m->valid = 1; g_dm_miss++;
            } else g_dm_hit++;
            *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz};
            return 1;
        }
        if (bi_ == 1) g_c2[st].valid = 0;
        vka_drv_fill_stage(&d->b, st, bank, pool, tmp, !(d->s_tex[st] & RECORDED_HANDLES));
        if (m->valid && !memcmp(m->b, tmp, sz)) { memcpy(m->k, key, sizeof key); g_dm_hit++; *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz}; return 1; }
        if (!vka_scratch(sz, V.ub_align, &s)) return 0;
        memcpy(s.ptr, tmp, sz); memcpy(m->b, tmp, sz); memcpy(m->k, key, sizeof key); m->s = s; m->valid = 1; g_dm_miss++;
        *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz};
        return 1;
    }
    if (!vka_scratch(sz, V.ub_align, &s)) return 0;
    vka_drv_fill_stage(&d->b, st, bank, pool, s.ptr, !(d->s_tex[st] & RECORDED_HANDLES));
    if (st == 5 && bank == 2) compute_driver_tail(d, s.ptr);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz};
    if (bank == 0 && c0) { c0->buf = s.buf; c0->off = s.off; }
    return 1;
}
// Raw global memory's table (dmsh_abi.h DMSH_GMEM_MAP_*): entry 0 empty (its last 8 bytes: the sink, vka_mem_sink), then the placed chunks and the sparse pools' mapped runs by address with delta = device address - guest address, unused entries at ~0,
// and the chunks' lookup hints in word 6 (vka_gmem.h)
// (kept while no segment or sparse mapping comes or goes: vka_mem_gen, nvn_sparse_gen, and DM_VK_DRV_MEMO)
uint64_t vka_mem_gen(void);
static int gmem_map(VkDescriptorBufferInfo *bi) {
    size_t n = (size_t)DMSH_GMEM_MAP_ENTRIES * DMSH_GMEM_MAP_ENTRY;
    uint64_t gen = vka_mem_gen() + nvn_sparse_gen();   // both only grow, so the sum stands only while both do
    if (g_drv_memo && g_gm.valid && g_gm.gen == gen) { *bi = (VkDescriptorBufferInfo){g_gm.s.buf, g_gm.s.off, n}; return 1; }
    // Across submissions too: the table is 256 KB and its rows a walk of every sparse pool's pages, and PRAGMATA has 26 submissions a frame. A table is written again only
    // once the last submission that read it is done; with none free, this submission gets a scratch one
    static struct { vka_span s; uint64_t gen, fence; int count, made; } kept[4]; static int failed;
    uint64_t fence = vka_rp_fence(), done = vka_done(); int at = -1;
    if (g_drv_memo && !failed) for (int i = 0; i < 4; i++) {
        if (kept[i].made && kept[i].gen == gen) {
            if (fence > kept[i].fence) kept[i].fence = fence;   // (a parked submission goes on with a lower one)
            g_gm.valid = 1; g_gm.count = kept[i].count; g_gm.gen = gen; g_gm.s = kept[i].s;
            *bi = (VkDescriptorBufferInfo){g_gm.s.buf, g_gm.s.off, n}; return 1;
        }
        if (kept[i].fence <= done && (at < 0 || kept[i].fence < kept[at].fence)) at = i;   // (never used: fence 0)
    }
    vka_span s;
    if (at >= 0 && !kept[at].s.ptr && !vka_static(n, V.sb_align, &kept[at].s)) { failed = 1; at = -1; }
    if (at >= 0) { s = kept[at].s; kept[at].made = 0; }
    else if (!vka_scratch(n, V.sb_align, &s)) return 0;
    memset(s.ptr, 0xff, n); memset(s.ptr, 0, DMSH_GMEM_MAP_ENTRY);
    { uint64_t sink = vka_mem_sink(); memcpy(s.ptr + 24, &sink, 8); }   // entry 0's last words: where an access in no pool goes (spv_gmem.py gmem_sink)
    static uint64_t lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES];
    int k = vka_mem_chunks(lo, hi, bda, DMSH_GMEM_MAP_ENTRIES - 1);
    for (int i = 0; i < k && i + 1 < DMSH_GMEM_MAP_ENTRIES; i++) { uint64_t e[4] = {lo[i], hi[i], bda[i] - lo[i], 0}; memcpy(s.ptr + (size_t)(i + 1) * DMSH_GMEM_MAP_ENTRY, e, sizeof e); }
    vka_gmem_hints(s.ptr, lo, hi, k);   // the 2 MiB chunks' lookup hints, none at entry 0 (the sink's words: vka_gmem.h)
    g_gm.valid = 1; g_gm.count = k; g_gm.gen = gen; g_gm.s = s;   // (a segment that came between the read of gen and the table: the next draw sees a new gen and builds it again)
    if (at >= 0) { kept[at].gen = gen; kept[at].fence = fence; kept[at].count = k; kept[at].made = 1; }
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, n}; return 1;
}
// A compute program's shared memory past the device's limit (DMSH_VK_KIND_SHARED_SPILL; Ryujinx StructuredIr/SharedSpillInfo.cs): one buffer for the process
// (DM_VK_SHARED_SPILL_MB, default 16 MiB, at least one slice), reused by every such dispatch: each dispatch ends with a barrier (vka_dispatch), so the next one finds it free.
// A dispatch binds slices for as many workgroups as it has, or as the buffer holds; workgroup w takes slice w mod the slices bound. A dispatch with more workgroups than
// that runs in parts (vkCmdDispatchBase, a barrier between them), each part's linear indices a contiguous run no longer than the slices, so no two workgroups that may run
// at once share a slice. An indirect dispatch's group count is known only on the GPU: it gets the whole buffer (open: correct while no two workgroups the buffer's slice
// count apart run at once, which in-order workgroup launch makes very likely but Vulkan does not promise)
static vka_span g_spill;
VkDeviceSize g_spill_cap, g_spill_range;
int spill_buf(uint32_t slice) {
    static int failed;
    if (!g_spill.buf && !failed) {   // made once, at the first such dispatch (one try: a failure is logged once and their dispatches are skipped)
        VkDeviceSize cap = (VkDeviceSize)VKA_ENV("DM_VK_SHARED_SPILL_MB", 16) << 20, lim = V.props.limits.maxStorageBufferRange;
        if (lim && cap > lim) cap = lim;
        if (cap < (VkDeviceSize)DMSH_VK_SHARED_MAX * 2) cap = (VkDeviceSize)DMSH_VK_SHARED_MAX * 2;   // at least one slice of any program the build moves (they declare under twice the limit)
        if ((lim && cap > lim) || !vka_static(cap, V.sb_align, &g_spill)) { failed = 1; g_spill.buf = VK_NULL_HANDLE; VRED("no shared memory spill buffer of %llu bytes", (unsigned long long)cap); return 0; }
        g_spill_cap = cap;
        VLOGQ(draw, "shared memory spill buffer: %llu KiB (%llu slices of the first program's %u bytes)", (unsigned long long)(cap >> 10), (unsigned long long)(cap / slice), slice);
    }
    return g_spill.buf && g_spill_cap >= slice;
}
void spill_dispatch(uint32_t x, uint32_t y, uint32_t z, uint64_t ns) {
    int first = 1;
    #define PART(bx, by, bz, cx, cy, cz) do { if (!first) vka_barrier(g_draw_cb); first = 0; vk.vkCmdDispatchBase(g_draw_cb, bx, by, bz, cx, cy, cz); } while (0)
    #define MIN(a, b) ((a) < (b) ? (a) : (b))
    if ((uint64_t)x * y <= ns) { uint32_t c = (uint32_t)(ns / ((uint64_t)x * y)); for (uint32_t z0 = 0; z0 < z; z0 += c) PART(0, 0, z0, x, y, MIN(c, z - z0)); }
    else if (x <= ns) { uint32_t c = (uint32_t)(ns / x); for (uint32_t zz = 0; zz < z; zz++) for (uint32_t y0 = 0; y0 < y; y0 += c) PART(0, y0, zz, x, MIN(c, y - y0), 1); }
    else for (uint32_t zz = 0; zz < z; zz++) for (uint32_t yy = 0; yy < y; yy++) for (uint32_t x0 = 0; x0 < x; x0 += (uint32_t)ns) PART(x0, yy, zz, MIN((uint32_t)ns, x - x0), 1, 1);
    #undef PART
    #undef MIN
}
// A dispatch whose first workgroup resets what the others add to (vka_spv_first.c): that workgroup alone, then the rest. DM_VK_FIRST_GROUP
void first_group_dispatch(uint32_t x, uint32_t y, uint32_t z) {
    uint32_t box[3][6]; int n = vka_after_first_group(x, y, z, box);
    vk.vkCmdDispatch(g_draw_cb, 1, 1, 1);
    vka_barrier(g_draw_cb);
    for (int i = 0; i < n; i++) vk.vkCmdDispatchBase(g_draw_cb, box[i][0], box[i][1], box[i][2], box[i][3], box[i][4], box[i][5]);
}
static int gmem_log(VkDescriptorBufferInfo *bi, const uint8_t *table, int count) {
    if (vka_tex_gml_take(bi, table, count)) return 1;   // read when the submission is done: the textures over the pages its stores wrote are uploaded again
#ifdef DM_GENERIC_HOST
    if (DM_GAME_RENDER_COND == 2) vka_rc_unlogged();   // the shader can still run with a scratch, sink or null log
#endif
    vka_span s; if (!vka_scratch(VKA_GML_BYTES, V.sb_align, &s)) return 0;   // (none free: a cleared one nobody reads)
    memset(s.ptr, 0, VKA_GML_BYTES);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, VKA_GML_BYTES}; return 1;
}

// Placeholders for unbound images when the device has no null descriptors: 1x1 images of the shapes a shader may declare, zero (float, sint and uint views)
static VkFormat placeholder_format(uint8_t dim) {
    return dim & DMSH_VK_DIM_SINT ? VK_FORMAT_R8G8B8A8_SINT : dim & DMSH_VK_DIM_UINT ? VK_FORMAT_R8G8B8A8_UINT : VK_FORMAT_R8G8B8A8_UNORM;
}
VkImageView placeholder(uint8_t dim, int storage) {
    if (vka_r64_image(dim)) { if (!vka_wide_locked) return VK_NULL_HANDLE; dim &= ~DMSH_VK_DIM_SINT; }   // no R64ui placeholder; under locks it is an image of unsigned words
    static vka_img *images[3][3]; static VkImageView cache[3][7][3];   // shape and numeric class each own their image
    int cls = dim & DMSH_VK_DIM_SINT ? 1 : dim & DMSH_VK_DIM_UINT ? 2 : 0, d = dim & DMSH_VK_DIM_MASK, a = (dim & DMSH_VK_DIM_ARRAY) != 0;
    if ((dim & DMSH_VK_DIM_MS) || d == 0) return VK_NULL_HANDLE;   // 1D shapes: the replay makes no 1D images (vka_tex.c img_create) and the translator declares none
    VkImageViewType vt = d == 0 ? (a ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D) : d == 2 ? VK_IMAGE_VIEW_TYPE_3D : d == 3 ? (a ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE) : a ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (cache[storage][vt][cls]) return cache[storage][vt][cls];
    // An integer placeholder has an integer image from its first use. A shared RGBA8 image has only its UNORM / sRGB formats in its format list:
    // SINT / UINT views of it fell back to UNORM ("which its format list does not have: viewed in its own format"). Unbound descriptors read a typed
    // zero without learning formats (rendering.md, Integer unbound-image placeholders using normalized views)
    int shape = d == 2 ? 1 : d == 0 ? 2 : 0;
    vka_img **pim = &images[shape][cls];
    if (!*pim) {   // a texture of our own, made through the same path as the game's (zeroed at first use)
        static const int formats[3] = {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8I, NVN_FORMAT_RGBA8UI};
        static tex_t t[3][3]; tex_t *tt = &t[shape][cls]; memset(tt, 0, sizeof *tt);
        tt->d.target = d == 2 ? NVN_TEXTURE_TARGET_3D : d == 0 ? NVN_TEXTURE_TARGET_1D_ARRAY : NVN_TEXTURE_TARGET_CUBEMAP_ARRAY; tt->d.format = formats[cls];
        tt->d.width = 1; tt->d.height = 1; tt->d.depth = d == 2 ? 1 : 6; tt->d.levels = 1; tt->d.flags = NVN_TEXTURE_FLAGS_IMAGE;
        nvn_tex_layout(&tt->d, &tt->L); tt->serial = nvn_new_serial();
        // The static view cache outlives recording and is never invalidated by a move.
        *pim = vka_tex_ref(vka_tex_get(tt, g_draw_cb));
        if (!*pim) return VK_NULL_HANDLE;
    }
    uint32_t na = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? 6 : vt == VK_IMAGE_VIEW_TYPE_2D_ARRAY || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? (*pim)->layers : 1;
    return cache[storage][vt][cls] = vka_view(*pim, placeholder_format(dim), vt, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, na, NULL);
}

// Where a draw's CPU time goes: the virtual counter at each phase boundary of vka_draw, in the draws timed (every draw with DM_VK_PROF=1, logged with the replay statistics;
// else one in DM_VK_PACE_PROF for the pace line). Cumulative; each reader keeps its own last reading. g_prof_n: draws timed, g_prof_tot: their whole time
uint64_t g_prof_last, g_prof_t[9], g_prof_s[6], g_prof_n, g_prof_tot;
writes_t g_w;
// Only replay writes these bounded tables. A hit means a recorded fallback
// on this same first byte, never proof that the shader would have stored.
// A collision may hide a hit but must never create one. No guest memory reads.
enum { CS_MISS_BUCKETS = 1024, CS_MISS_PENDING = 16 };
typedef struct {
    uint64_t address, physical, page, key;
    uint32_t slot, binding, marker, fallback;
} cs_missing;
static cs_missing g_prior_miss[CS_MISS_BUCKETS], g_pending_miss[CS_MISS_PENDING];
unsigned g_pending_count;
static unsigned cs_missing_bucket(uint64_t a, uint64_t gen) {
    return ((a >> 4) ^ (a >> 14) ^ gen) & (CS_MISS_BUCKETS - 1);
}
static __attribute__((cold, noinline)) void cs_missing_stage(const vka_res *res, uint64_t physical, uint32_t slot, uint64_t version) {
    if (res->size || res->elem || !(res->flags & DMSH_VK_BF_RW) || !physical ||
        physical == res->addr || g_pending_count >= CS_MISS_PENDING) return;
    // Demand and mapping can change between submissions. Only retain a lookup
    // whose sparse generation stayed fixed from before lookup to snapshot.
    uint64_t page = 0;
    nvn_sparse_buffer_snapshot(res->addr, &page);
    if (!page || version != nvn_sparse_gen()) return;
    g_pending_miss[g_pending_count++] = (cs_missing){.address=res->addr, .physical=physical, .page=page,
                                                     .slot=slot, .binding=res->binding};
}
__attribute__((visibility("hidden"))) void vka_cs_missing_record(uint64_t key, uint32_t marker, uint32_t indirect) {
    for (unsigned i = 0; i < g_pending_count; ++i) {
        cs_missing x = g_pending_miss[i];
        if (!marker || x.slot >= g_w.n) continue;
        const VkWriteDescriptorSet *w = &g_w.w[x.slot];
        const VkDescriptorBufferInfo *b = w->pBufferInfo;
        if (w->descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || w->dstBinding != x.binding ||
            w->dstArrayElement || w->descriptorCount != 1 || b != &g_w.bi[x.slot]) continue;
        if (!b->buffer && !b->offset && b->range == VK_WHOLE_SIZE) x.fallback = 4;
        else if (b->buffer && b->buffer == g_sink.buf && b->offset == g_sink.off && b->range == 65536) x.fallback = 8;
        else continue;
        x.key = key;
        // The actual dimensions of an indirect call are not yet known.
        if (indirect) x.fallback |= 16;
        x.marker = marker;
        g_prior_miss[cs_missing_bucket(x.address, x.page)] = x;
    }
    g_pending_count = 0;
}
static void cs_missing_previous(uint64_t address, uint64_t physical, uint64_t words[8]) {
    if ((words[0] & 19) != 3 || !words[3] || words[3] != words[4]) return;
    const cs_missing *x = &g_prior_miss[cs_missing_bucket(address, words[3])];
    if (!x->marker || x->address != address || x->physical != physical || x->page != words[3]) return;
    words[5] = x->marker;
    words[6] = x->key;
    words[7] = ((uint64_t)x->fallback << 32) | x->binding;
}
struct cs_meta_state g_cs_meta;
// Only the synchronous compute recorder reads these per-write flags.
// 0 unknown, 1 read only, 2 writable. Intent is not proof of a store.
uint8_t g_cs_intent[512];
__attribute__((visibility("hidden"))) unsigned vka_cs_intent(const VkWriteDescriptorSet *w, uint32_t k) {
    return k < 512 && k < g_w.n && w == &g_w.w[k] && w->pBufferInfo == &g_w.bi[k] &&
           w->descriptorCount == 1 ? g_cs_intent[k] : 0;
}
int cs_meta_pair(const vka_res *r, int n) {
    unsigned count = 0, first = 0;
    for (int i = 0; i < n; i++) if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
        if (++count > 2 || r[i].what != VKA_R_BUF || r[i].elem || (count == 2 && first == r[i].binding)) return 0;
        first = r[i].binding;
    }
    return count == 2;
}
static int cs_meta_desc(const vka_shader *sh, const vka_res *res, uint32_t k,
                        VkDescriptorBufferInfo *bi, uint64_t *physical) {
    if (k < 512) g_cs_intent[k] = (res->flags & DMSH_VK_BF_RW) ? 2 : 1;
    if (!g_cs_meta.pair && (res->size || res->elem || !(res->flags & DMSH_VK_BF_RW)))
        return ssbo_desc(res->addr, res->size, bi, physical);
    uint64_t before = 0, after, gen = nvn_sparse_gen();
    if (g_cs_meta.pair) nvn_sparse_buffer_snapshot(res->addr, &before);
    int ok = ssbo_desc(res->addr, res->size, bi, physical);
    if (!ok) cs_missing_stage(res, *physical, k, gen);
    if (!g_cs_meta.pair) return ok;
    nvn_sparse_buffer_snapshot(res->addr, &after);
    int changed = gen != nvn_sparse_gen(), translated = *physical != res->addr;
    if (g_cs_meta.n >= 2) { g_cs_meta.n = 3; return ok; }
    unsigned kind = 255;
    for (unsigned i = 0; i < sh->e->bind_count; ++i) {
        const dmsh_vk_bind *b = &sh->b[i];
        if (b->set != DMSH_VK_SET_DRAW || b->binding != res->binding || b->desc != res->desc) continue;
        if (kind != 255 || b->kind >= 255) { kind = 255; break; }
        kind = b->kind;
    }
    cs_meta_row *row = &g_cs_meta.row[g_cs_meta.n++];
    *row = (cs_meta_row){.k = k, .binding = res->binding,
        .words = {((uint64_t)kind << 8) | (changed ? 16 : 0) | (translated ? 2 : 0) | !!ok,
                  res->size, ok ? bi->range : 0, translated ? before : 0, translated ? after : 0}};
    if (ok) {
        row->guest = res->addr;
        row->bound = *bi;
        cs_missing_previous(res->addr, *physical, row->words);
    }
    return ok;
}
// Flags: 1 valid backing, 2 translated, 4 null, 8 sink, 16 sparse generation changed.
// Bits 8..15 source kind (255 unknown). Then requested, actual, first page gen before and after.
__attribute__((visibility("hidden"))) int vka_compute_ssbo_meta(uint32_t binding, uint64_t out[8], uint64_t *guest) {
    if (guest) *guest = 0;
    memset(out, 0, 8 * sizeof *out);
    if (!g_cs_meta.live || g_cs_meta.n != 2 || g_cs_meta.row[0].binding == g_cs_meta.row[1].binding) return 0;
    const cs_meta_row *r = &g_cs_meta.row[g_cs_meta.row[0].binding != binding];
    if (r->binding != binding || r->k >= g_w.n) return 0;
    const VkWriteDescriptorSet *w = &g_w.w[r->k];
    const VkDescriptorBufferInfo *b = w->pBufferInfo;
    if (w->descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || w->dstBinding != binding ||
        w->dstArrayElement || w->descriptorCount != 1 || b != &g_w.bi[r->k]) return 0;
    unsigned fallback = 0;
    if (r->words[0] & 1) {
        if (!b->buffer || b->buffer != r->bound.buffer || b->offset != r->bound.offset || b->range != r->bound.range) return 0;
    } else if (!b->buffer && !b->offset && b->range == VK_WHOLE_SIZE) fallback = 4;
    else if (b->buffer == g_sink.buf && b->offset == g_sink.off && b->range == 65536) fallback = 8;
    else return 0;
    memcpy(out, r->words, sizeof r->words);
    out[0] |= fallback;
    if (guest && !fallback && !(out[0] & 16)) *guest = r->guest;
    return 1;
}
#if DM_SSBO_DISPATCH_DIAG
// Replay scratch alongside g_w. First is the failed write index plus one, zero until a miss, negative after reporting.
struct cs_miss_state g_cs_miss;
static __attribute__((cold, noinline)) void cs_storage_miss(unsigned k, int translated) {
    if (!g_cs_miss.first) {
        memset(&g_cs_miss, 0, sizeof g_cs_miss);
        g_cs_miss.first = (int)k + 1;
    }
    uint64_t bit = UINT64_C(1) << (k % 64);
    g_cs_miss.bits[k / 64] |= bit;
    if (translated) g_cs_miss.translated[k / 64] |= bit;
}
// Compute starts with an empty write list. Read final descriptors after any null substitutions.
// Limit the window to ordinary storage buffer references, including explicitly empty slots.
__attribute__((cold, noinline)) void cs_storage_report(uint64_t key, const vka_res *r, int n) {
    int first = g_cs_miss.first - 1, before = 0, total = 0, missed = 0;
    if (n <= 0 || n > 512 || g_w.n != (unsigned)n || first < 0 || first >= n) return;
    for (int i = 0; i < n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i];
        if (w->descriptorType != r[i].desc || w->dstBinding != r[i].binding || w->dstArrayElement != r[i].elem || w->descriptorCount != 1) return;
        int miss = (g_cs_miss.bits[i / 64] >> (i % 64)) & 1;
        int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if ((miss && (!storage || r[i].what != VKA_R_BUF)) || (i == first && !miss)) return;
        if (!storage || (r[i].what != VKA_R_BUF && r[i].what != VKA_R_NULL)) continue;
        const VkDescriptorBufferInfo *b = &g_w.bi[i];
        if (w->pBufferInfo != b) return;
        if (miss || r[i].what == VKA_R_NULL) {
            if (b->buffer ? (b->buffer != g_sink.buf || b->offset != g_sink.off || b->range != 65536) : (b->offset || b->range != VK_WHOLE_SIZE)) return;
        } else if (!b->buffer || !b->range || b->range == VK_WHOLE_SIZE || b->range > V.sb_range) return;
        before += i < first;
        missed += miss;
        total++;
    }
    int start = before > 2 ? before - 2 : 0;
    if (start && total - start < 5) start = total > 5 ? total - 5 : 0;
    char line[208];
    size_t used = 0;
    for (int i = 0, j = 0; i < n && j < start + 5; i++) {
        if (r[i].desc != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || (r[i].what != VKA_R_BUF && r[i].what != VKA_R_NULL) || j++ < start) continue;
        for (int t = 0; t < n; t++) if (t != i && r[t].binding == r[i].binding && r[t].elem == r[i].elem) return;
        const VkDescriptorBufferInfo *b = &g_w.bi[i];
        const char *access = (r[i].flags & DMSH_VK_BF_RW) ? "rw" : "ro";
        int miss = (g_cs_miss.bits[i / 64] >> (i % 64)) & 1;
        // A failed unknown-length run either changed reference during lookup or showed no translation.
        // Known lengths can also fail on a short run. Compare aligned references only within this bind.
        const char *kind = "", *match = "";
        if (miss) {
            int changed = (g_cs_miss.translated[i / 64] >> (i % 64)) & 1;
            kind = r[i].size ? "/known" : changed ? "/xlat" : "/no-xlat";
            if (i != first) match = r[i].addr == r[first].addr ? "/eq" : "/ne";
        }
        int len = miss || r[i].what == VKA_R_NULL
            ? snprintf(line + used, sizeof line - used, " %u[%u]%s=%s-%s%s%s", r[i].binding, r[i].elem, access, miss ? "miss" : "empty", b->buffer ? "sink" : "null", kind, match)
            : snprintf(line + used, sizeof line - used, " %u[%u]%s=%lluB", r[i].binding, r[i].elem, access, (unsigned long long)b->range);
        if (len < 0 || (size_t)len >= sizeof line - used) return;
        used += (size_t)len;
    }
    g_cs_miss.first = -1;
    VRED("first compute storage miss shader %016llx binding %u elem %u missed %d/%d%s", (unsigned long long)key,
         r[first].binding, r[first].elem, missed, total, line);
}
#endif
// One per writable image descriptor at most (the same bound as g_w). A dry check, registration or skipped command alone cannot restore a pruned target.
static vka_img *g_outputs[512];
unsigned g_noutputs;
static VkImageView binding_view(int id, uint8_t dim, int view, VkImageLayout *layout) {
    if (!wbf_view_writes(view)) return vka_tex_id_view_rec(id, g_draw_cb, dim, view, layout);
    *layout = VK_IMAGE_LAYOUT_GENERAL;
    vka_img *im = NULL;
    VkImageView v = vka_tex_output_view(id, g_draw_cb, dim, &im);
    if (v && im && (!im->gpu_first || (im->mip_pgen && im->gpu_last != vka_rp_fence()))) g_outputs[g_noutputs++] = im;
    return v;
}
// Only real image views reach class_note (including combined descriptor memo hits).
// Commit the IDs only if this command actually made it into the command buffer.
static vka_atlas_binding g_atlas_bindings[512];
unsigned g_atlas_n;
void outputs_written(void) {
    if (g_atlas_n) vka_atlas_draw(g_atlas_bindings, g_atlas_n);
    for (unsigned i = 0; i < g_noutputs; i++) vka_img_drawn(g_outputs[i]);
}
// A texture or image read by a shader that declares it in another numeric class (float / uint / sint) than the view the game binds: logged once per shader, stage and binding
// (the first 64), with the texture. Such a binding is read through a view of the shader's class of the same texel size (vka_tex.c class_twin) unless its module is retyped
static void class_note(const vka_shader *sh, int st, const vka_res *r, int tid, int storage, VkImageView view) {
    if (vka_atlas_on()) g_atlas_bindings[g_atlas_n++] = (vka_atlas_binding){tid, view};
    static uint64_t seen[4096]; static int nlog, nseen;
    if (nseen >= 2048 || (V.replay_hot && nlog >= 64)) return;   // (a table that fills up costs a scan of all of it a texture bound: 3.6 ms a frame in Ocarina's Castle Town)
    int want = r->dim & DMSH_VK_DIM_SINT ? 2 : r->dim & DMSH_VK_DIM_UINT ? 1 : 0;
    uint64_t h = (sh->key ^ (uint64_t)st << 56 ^ (uint64_t)r->binding << 40 ^ (uint64_t)want << 38) | 1;
    uint32_t s = (uint32_t)(h * 0x9e3779b97f4a7c15ull >> 52);
    for (uint32_t n = 0; n < 4096; n++, s = (s + 1) & 4095) { if (seen[s] == h) return; if (!seen[s]) break; }
    if (nlog >= 64) return;
    seen[s] = h; nseen++;
    int have = vka_tex_id_class_rec(tid);
    if (have == want) return;
    nlog++;
    static const char *cn[3] = {"float", "uint", "sint"}; char why[320]; vka_tex_id_desc(tid, why, sizeof why);
    VLOGQ(draw, "class: shader %016llx stage %d binding %u declares a %s %s, texture ID %d is %s (%s)", (unsigned long long)sh->key, st, r->binding, cn[want], storage ? "image" : "texture", tid, cn[have], why);
}
VkImageView vka_tex_sampled_view_rec(int id, VkCommandBuffer cb, uint8_t dim, VkFormat *fmt);
VkImageView vka_tbuf_image_view_format(int id, uint8_t dim, VkFormat *fmt);
VkSampler vka_samp_view_rec(int id, const VkFormat *formats, int n);

// The walk emits a fixed row for each descriptor array element. Trace OpSampledImage's two
// operands back to those rows once per mixed-format shader, then reuse the pairs as views change.
typedef struct { uint32_t binding, index, literal, set; } sampler_operand;   // binding and integer literal plus one, 0 = unknown
static int operand_matches(const vka_res *r, sampler_operand op, const sampler_operand *ids) {
    return op.set == DMSH_VK_SET_DRAW && (!op.binding || op.binding == 1u + r->binding) &&
           (!ids[op.index].literal || ids[op.index].literal == 1u + r->elem);
}
static int read_sampler_pairs(const uint32_t *w, size_t words, const vka_res *r, int n, uint64_t *pairs) {
    enum { OpConstant = 43, OpLoad = 61, OpAccessChain = 65, OpInBoundsAccessChain = 66,
           OpDecorate = 71, OpCopyObject = 83, OpSampledImage = 86, Binding = 33, DescriptorSet = 34 };
    if (!w || words < 5 || !w[3] || w[3] > 0x3fffff) return 0;
    uint32_t bound = w[3];
    sampler_operand *ids = calloc(bound, sizeof *ids);
    if (!ids) return 0;
    size_t at = 5;
    while (at < words) {
        const uint32_t *p = w + at;
        unsigned len = p[0] >> 16, op = p[0] & 0xffff;
        if (!len || len > words - at) break;
        if (op == OpDecorate && len == 4 && p[1] < bound) {
            if (p[2] == Binding) ids[p[1]].binding = p[3] + 1;
            if (p[2] == DescriptorSet) ids[p[1]].set = p[3];
        }
        if (op == OpConstant && len == 4 && p[2] < bound) ids[p[2]].literal = p[3] + 1;
        if ((op == OpLoad || op == OpCopyObject) && len >= 4 && p[2] < bound && p[3] < bound)
            ids[p[2]] = ids[p[3]];
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && p[2] < bound && p[3] < bound && p[4] < bound)
            ids[p[2]] = (sampler_operand){.binding = ids[p[3]].binding, .index = p[4], .set = ids[p[3]].set};
        if (op == OpSampledImage && len == 5 && p[3] < bound && p[4] < bound) {
            sampler_operand image = ids[p[3]], sampler = ids[p[4]];
            for (int s = 0; s < n; s++) if (r[s].desc == VK_DESCRIPTOR_TYPE_SAMPLER && operand_matches(r + s, sampler, ids)) {
                uint64_t *row = pairs + s * ((n + 63) / 64);
                for (int i = 0; i < n; i++) if (r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && operand_matches(r + i, image, ids)) {
                    // Independently indexed arrays allow every combination. A shared index selects matching elements.
                    if (!image.index || image.index != sampler.index || r[i].elem == r[s].elem)
                        row[i / 64] |= UINT64_C(1) << (i % 64);
                }
            }
        }
        at += len;
    }
    free(ids);
    return at == words;
}
static const uint64_t *sampler_pairs(const vka_shader *sh, const vka_res *r, int n) {
    typedef struct pair_cache { struct pair_cache *next; const vka_shader *sh; uint64_t bits[]; } pair_cache;
    static pair_cache *cache[256];   // replay thread, same lifetime as the shaders
    pair_cache **slot = &cache[sh->key % 256];
    for (pair_cache *c = *slot; c; c = c->next) if (c->sh == sh) return c->bits;
    size_t bytes = n * ((n + 63) / 64) * sizeof(uint64_t);
    pair_cache *c = calloc(1, sizeof *c + bytes);
    if (!c) return NULL;
    const dmsh_vk_module *m = vka_shlib_module(sh->lib, sh->e, DMSH_VK_MOD_BASE);
    size_t nb = 0;
    uint32_t *w = m ? vka_shlib_spirv(sh->lib, m, &nb, NULL, 0) : NULL;
    if (!read_sampler_pairs(w, nb / 4, r, n, c->bits)) memset(c->bits, 0xff, bytes);
    free(w);
    c->sh = sh; c->next = *slot; *slot = c;
    return c->bits;
}
static uint64_t g_bind_frame, g_bind_fence;
// One stage's results as descriptor writes. 0 = the draw cannot run (logged)
static inline __attribute__((always_inline)) int stage_write_descriptors(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0, int filter_enabled, int meta) {
    VkDescriptorBufferInfo map = {0};
    const uint8_t *table = NULL;
    int count = -1;   // first raw-memory binding has yet to resolve this stage's table
    VkFormat paired = VK_FORMAT_UNDEFINED;
    VkFormat view_formats[512];
    int mixed = 0, separate = n;
    uint32_t start = g_w.n;
    for (int i = 0; i < n; i++) {
        if (g_w.n == 512) { VRED_ONCE("more than 512 descriptors in one draw"); return 0; }
        uint32_t k = g_w.n;
        VkWriteDescriptorSet *w = &g_w.w[k]; VkDescriptorBufferInfo *bi = &g_w.bi[k]; VkDescriptorImageInfo *ii = &g_w.ii[k];
        g_w.ad[k] = r[i].what == VKA_R_BUF ? r[i].addr : 0; g_w.dim[k] = r[i].dim;
        *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = r[i].binding, .dstArrayElement = r[i].elem, .descriptorCount = 1, .descriptorType = (VkDescriptorType)r[i].desc};
        int ok = 1;
        switch (r[i].desc) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: {
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            uint64_t physical;
            switch (r[i].what) {
            case VKA_R_BUF:
                ok = !storage ? ubo_desc(r[i].addr, r[i].size, bi) :
                     meta ? cs_meta_desc(sh, &r[i], k, bi, &physical) : ssbo_desc(r[i].addr, r[i].size, bi, &physical);
                if (ok && storage && (r[i].flags & DMSH_VK_BF_RW)) vka_tex_gw_opaque(physical, bi->range < ssbo_piece ? bi->range : ssbo_piece);   // the shader may store into it
                if (ok) late_note(sh->key, st, (int)r[i].binding, r[i].addr, r[i].size);
                if (ok && storage) sb_peek_note(sh->key, st, &r[i]);
                if (ok && !storage) ub_peek_note(sh->key, st, &r[i]);
                if (ok) sb_watch_use(sh->key, st, &r[i], storage, bi);
                break;
            case VKA_R_C1: if (sh->c1_len) *bi = (VkDescriptorBufferInfo){sh->c1.buf, sh->c1.off, (sh->c1_len + 15) & ~(VkDeviceSize)15}; else ok = 0; break;
            case VKA_R_SUPPORT:
                if (st == 1 && (sh->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) {   // word 0: the alpha test's reference
                    vka_span s;
                    if (g_drv_memo && g_sm_ref.valid && !memcmp(&g_sm_ref.ref, &d->alpha_ref, 4)) s = g_sm_ref.s;   // the same reference as the last alpha-tested draw: its copy (DM_VK_DRV_MEMO)
                    else { if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &s)) return 0;
                           memcpy(s.ptr, g_support.ptr, VKA_SUPPORT_SIZE); memcpy(s.ptr, &d->alpha_ref, 4);
                           g_sm_ref.valid = 1; memcpy(&g_sm_ref.ref, &d->alpha_ref, 4); g_sm_ref.s = s; }
                    *bi = (VkDescriptorBufferInfo){s.buf, s.off, VKA_SUPPORT_SIZE};
                } else *bi = (VkDescriptorBufferInfo){g_support.buf, g_support.off, VKA_SUPPORT_SIZE};
                break;
            case VKA_R_DRV: { uint64_t td_ = g_prof ? cntvct() : 0;
                if (!drv_seg(d, st, r[i].bank, pool, bi, c0)) return 0;
                if (g_prof) g_prof_s[3] += cntvct() - td_;
                break; }
            case VKA_R_GMEM_MAP: case VKA_R_GMEM_LOG:
                // Resolve the table once for both bindings, in either descriptor order.
                if (count < 0) {
                    count = 0;
                    if (gmem_map(&map)) { table = g_gm.s.ptr; count = g_gm.count; }
                }
                if (!table) ok = 0;
                else if (r[i].what == VKA_R_GMEM_MAP) *bi = map;
                else ok = gmem_log(bi, table, count);
                break;
            case VKA_R_SHARED_SPILL: ok = st == 5 && g_spill_range && g_spill.buf; if (ok) *bi = (VkDescriptorBufferInfo){g_spill.buf, g_spill.off, g_spill_range}; break;
            default: ok = 0; break;
            }
            if (!ok) {
#if DM_SSBO_DISPATCH_DIAG
                if (st == 5 && storage && r[i].what == VKA_R_BUF && g_cs_miss.first >= 0) cs_storage_miss(k, physical != r[i].addr);
#endif
                if (storage && r[i].what == VKA_R_BUF && !r[i].size) ssbo_origin(sh, st, &r[i]);
                if (V.null_desc) *bi = (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, VK_WHOLE_SIZE}; else *bi = (VkDescriptorBufferInfo){storage ? g_sink.buf : g_zero.buf, storage ? g_sink.off : g_zero.off, 65536};
            }
            w->pBufferInfo = bi;
            break; }
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_SAMPLER: case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: {
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; uint64_t ti_ = g_prof ? cntvct() : 0;
            int filter = filter_enabled && !storage;
            VkFormat fmt = VK_FORMAT_UNDEFINED;
            VkImageView v = VK_NULL_HANDLE; VkSampler s = VK_NULL_HANDLE; VkImageLayout lay = VK_IMAGE_LAYOUT_GENERAL;
            if (r[i].desc != VK_DESCRIPTOR_TYPE_SAMPLER) {
                int tid = r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG ? r[i].tid : 0;
                if (vka_grid_enabled) vka_grid_tag=(struct grid_tag){sh->key,tid,r[i].binding,st};
                int kept;
                if (V.descriptor_join && r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && (kept =
                    vka_slot_img_samp(VKA_SLOT(st, i), tid, r[i].sid, r[i].dim, filter, &g_bind_frame, &g_bind_fence, &v, &s))) {
                    if (vka_grid_enabled) vka_grid_tag.tid=0;
                    if (kept < 2 || vka_atlas_on()) class_note(sh, st, &r[i], tid, 0, v);   // (the same texture read as the same class: noted when the slot took it)
                    tex_peek(sh->key, st, &r[i], v, 0);
                    *ii = (VkDescriptorImageInfo){s, v, lay};
                    w->pImageInfo = ii;
                    if (g_prof) { g_prof_s[4] += cntvct() - ti_; g_prof_s[5]++; }
                    break;
                }
                if (tid && vka_tex_id_is_buffer(tid)) {   // a buffer texture read as an image: its copy (vka_tbuf.c, made in make_images); as a storage image, not done
                    if (!storage) v = filter ? vka_tbuf_image_view_format(tid, r[i].dim, &fmt) : vka_tbuf_image_view(tid, r[i].dim);
                    else { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("shader %016llx binding %u: buffer texture ID %d bound as a storage image: not done, it reads and writes nothing", (unsigned long long)sh->key, r[i].binding, tid); }
                    tid = 0;
                } else if (tid && filter) v = vka_tex_sampled_view_rec(tid, g_draw_cb, r[i].dim, &fmt);
                else if (tid) v = binding_view(tid, r[i].dim, wbf_view_of_binding(storage, r[i].flags, DMSH_VK_BF_RW), &lay);   // (a shader image only read: not a GPU write)
                if (vka_grid_enabled) vka_grid_tag.tid=0;
                if (tid && v) class_note(sh, st, &r[i], tid, storage, v);
                if (tid) tex_peek(sh->key, st, &r[i], v, storage);
                // A 2D texture in a 3D or cube slot: what the game leaves bound where a shader's branch does not sample (DKB's materials keep a 1x1 2D texture in their volume slot 12).
                // It reads as unbound, zeros; noted once. The same for a 3D texture in a 2D array slot (Ocarina of Time's menus: its fog volume, the shader's branch samples the 2D slot beside it). Other mismatches are reported
                int dd = r[i].dim & DMSH_VK_DIM_MASK, tt = tid && !v ? vka_tex_id_target(tid) : -1;
                if (tid && !v && (((dd == 2 || dd == 3) && (tt == NVN_TEXTURE_TARGET_2D || tt == NVN_TEXTURE_TARGET_2D_ARRAY)) || (dd == 3 && !vka_tex_id_can_cube(tid)) || (dd == 1 && tt == NVN_TEXTURE_TARGET_3D))) {
                    static _Atomic int noted; if (!atomic_exchange(&noted, 1)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why);
                        VLOGQ(draw, "%s binding fallback: shader %016llx binding %u, texture ID %d (%s): it reads as zeros (the shader may leave it unused)", dd == 1 ? "2D" : dd == 2 ? "3D" : "cube", (unsigned long long)sh->key, r[i].binding, tid, why); }
                } else if (tid && !v) { static _Atomic int nm; if (atomic_fetch_add(&nm, 1) < 8) { char why[320]; vka_tex_id_desc(tid, why, sizeof why);
                    VRED("shader %016llx binding %u: texture ID %d has no view of shape %#x%s: it reads as unbound (%s)", (unsigned long long)sh->key, r[i].binding, tid, r[i].dim, storage ? " (storage)" : "", why); } }
                if (!v && !V.null_desc) {
                    v = placeholder(r[i].dim, storage);
                    if (filter && v) fmt = placeholder_format(r[i].dim);
                }
                if (!v && !V.null_desc) { VRED_ONCE("an unbound image of shape %#x and no null descriptors: the draw is skipped", r[i].dim); g_skip_dev[VKS_FEATURE]++; return 0; }
                if (filter && r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
                    view_formats[i] = fmt;
                    if (!paired) paired = fmt;
                    else if (fmt && paired != fmt) mixed = 1;
                }
            }
            if (filter && r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER && r[i].sid) {
                if (i < separate) separate = i;   // its image descriptor may follow it
            } else if (r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER) {
                if (r[i].sid) {
                    if (!filter) s = vka_samp_id_rec(r[i].sid);
                    else if (fmt != VK_FORMAT_UNDEFINED) s = vka_samp_view_rec(r[i].sid, &fmt, 1);
                }
                if (!s) s = vka_samp_default();
            }
            *ii = (VkDescriptorImageInfo){s, v, lay};
            w->pImageInfo = ii; if (g_prof) { g_prof_s[4] += cntvct() - ti_; g_prof_s[5]++; }
            break; }
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {   // a buffer texture over guest memory (vka_tbuf.c)
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
            VkBufferView bv = r[i].tid ? vka_tbuf_view(r[i].tid, storage) : VK_NULL_HANDLE;
            if (r[i].tid && !bv && !vka_tex_id_is_buffer(r[i].tid)) VRED_ONCE("shader %016llx binding %u: texture ID %d in a buffer texture's slot is none, it reads as zeros", (unsigned long long)sh->key, r[i].binding, r[i].tid);
            if (!bv && !V.null_desc) { VRED_ONCE("an unbound texel buffer and no null descriptors: the draw is skipped"); g_skip_dev[VKS_FEATURE]++; return 0; }
            g_w.bv[k] = bv; w->pTexelBufferView = &g_w.bv[k];
            break; }
        default: VRED_ONCE("descriptor type %u in a binding record", r[i].desc); return 0;
        }
        g_w.n++;
    }
    // A stage reading the pools may use a standalone sampler with a pool image instead of a direct view.
    int trace = paired && (mixed || pool) && separate < n;
    const uint64_t *pairs = trace ? sampler_pairs(sh, r, n) : NULL;
    for (int i = separate; i < n; i++) if (r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER && r[i].sid) {
        VkFormat formats[512];
        int count = 0;
        if (trace) {
            const uint64_t *row = pairs ? pairs + i * ((n + 63) / 64) : NULL;
            for (int base = 0; base < n; base += 64) {
                uint64_t bits = row ? row[base / 64] : UINT64_MAX;
                for (; bits; bits &= bits - 1) {
                    int j = base + __builtin_ctzll(bits);
                    if (j >= n) break;
                    if (r[j].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && view_formats[j] && (!count || view_formats[j] != formats[count - 1]))
                        formats[count++] = view_formats[j];
                }
            }
        } else if (paired) formats[count++] = paired;
        VkSampler s = count ? vka_samp_view_rec(r[i].sid, formats, count) : vka_samp_id_rec(r[i].sid);
        g_w.ii[start + i].sampler = s ? s : vka_samp_default();
    }
    return 1;
}
// Specialize the loop at compile time. Device initialization fixes the sampler policy for both paths.
int stage_write_plain(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0) {
    return stage_write_descriptors(d, st, sh, r, n, pool, c0, 0, 0);
}
int stage_write_filtered(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0) {
    return stage_write_descriptors(d, st, sh, r, n, pool, c0, 1, 0);
}
// Keep the normal stage specializations free of metadata branches.
__attribute__((cold, noinline)) int cs_meta_writer(const vka_dstate *d, int st, const vka_shader *sh,
                                                        const vka_res *r, int n, int pool, c0_at *c0) {
    return stage_write_descriptors(d, st, sh, r, n, pool, c0, g_cs_meta.filter, st == 5);
}
__typeof__(&stage_write_plain) stage_writes = stage_write_plain;

// Each stage's bindings, walked once a draw or dispatch (walk_bindings): the images first used are made from them (make_images), then set 0 is written from them (bind_sets)
struct wk_state g_wk;
int draw_walk(const vka_dstate *d, int st, const dmsh_vk_entry *e, const dmsh_vk_bind *b, uint32_t align, uint64_t dev_align,
                     vka_read_fn rd, void *ctx, vka_res *out, int max, int *pool, char *why, size_t whyn) {
    uint64_t stamp = d->s_tex[st];
    return vka_walk_stage(&d->b, st, e, b, align, dev_align, rd, ctx, out, max, pool, why, whyn, stamp, !(stamp & RECORDED_HANDLES));
}
static inline __attribute__((always_inline)) void walk_bindings(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], vka_read_fn read) {
    uint64_t t0_ = g_prof ? cntvct() : 0;
    vka_texu_elem = VKA_ENV("DM_VK_TEXU_ELEM", 1);   // see vka_bind.h (live, A/B)
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st]; g_wk.n[st] = 0; g_wk.pool[st] = 0; if (!s) continue;
        g_wk.n[st] = draw_walk(stage_bindings(d, st), st, s->e, s->b, s->lib->h->ssbo_align, V.sb_align, read, NULL, g_wk.r[st], 512, &g_wk.pool[st], g_wk.why[st], sizeof g_wk.why[st]);
    }
    if (g_prof) g_prof_s[0] += cntvct() - t0_;
}
void walk_all(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]) { walk_bindings(d, sh, rd_cb); }
void walk_compute(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]) { walk_bindings(d, sh, rd_compute); }
// A graphics stage's float textures and images bound to texture views of an integer format (an R16G16_UINT, R32_UINT or RGBA8_UINT view): on the Switch the shader gets the
// integers' bits in its registers; the translator types them float (no shader facts), and a float view of the same size in their place (vka_tex.c class_twin) converts
// them (as half floats, as normalized bytes; an R32 float view may flush denormal or NaN patterns). So the draw's pipeline takes the stage's module with those bindings
// retyped (vka_shader_tex_module, vka_pso.c pstate_fill) and their records ask for views of the integer class. From the walk (walk_all, just before); a stage whose module
// the rewrite refuses keeps the class twins. DM_VK_TEX_RETYPE=0 (live): never, as before
// With V.tex_raw (DM_VK_TEX_RAW, off: PRAGMATA is drawn wrong with it on an Adreno 740) no module changes: the chip hands a shader the view's own words whatever type its instruction names, so only the records ask for integer views (raw_classes).
// The one exception is an image the shader writes in 16-bit integers: a store of floats converts them to halves on the way (seen on the Thor's Adreno 740, 2026-12-25; every read, and stores of 8, 10 and 32 bits, give the same words), so it keeps the retype
static int res_view_class(int st, int i) {   // binding i of stage st's walk as raw_classes binds it: 1 uint, 2 sint, 0 the shader's own type
    const vka_res *r = &g_wk.r[st][i];
    if (!r->tid || (r->dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT | DMSH_VK_DIM_DEPTH))) return 0;
    switch (r->desc) {
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: if (!vka_tex_id_is_buffer(r->tid)) return 0; break;
    default: return 0;
    }
    int c = vka_slot_class(VKA_SLOT(st, i), r->tid, r->dim);
    if (!c || !vka_bind_writes(r->desc, r->flags)) return c;
    for (int j = 0; j < g_wk.n[st]; j++) if (g_wk.r[st][j].binding == r->binding && g_wk.r[st][j].elem) return 0;   // (an array the shader writes: one type for all its elements, the retype's to judge)
    return vka_tex_id_bits16(r->tid) ? 0 : c;
}
int raw_classes(int st) {   // 1 = a binding got one
    int any = 0;
    for (int i = 0; i < g_wk.n[st]; i++) {
        int c = res_view_class(st, i);
        if (c) { g_wk.r[st][i].dim |= c == 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT; any = 1; }
    }
    return any;
}
void tex_masks(vka_shader *const sh[VKA_NSTAGE], uint64_t tu[5], uint64_t ts[5]) {
    if (!VKA_ENV("DM_VK_TEX_RETYPE", 1)) return;
    static const int st_of[] = {0, 1, 2, 3, 4, 6, 7};
    for (size_t j = 0; j < sizeof st_of / sizeof *st_of; j++) {
        int st = st_of[j]; vka_shader *s = sh[st]; if (!s) continue;
        if (V.tex_raw) raw_classes(st);   // (those it marks are passed over below)
        int rg = vka_shader_tex_range(s); if (rg < 0 || rg >= 5) continue;
        vka_res *r = g_wk.r[st]; uint64_t um = 0, sm = 0, fm = 0, lo = vka_shader_bind_base(s);
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (!r[i].tid || (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) continue;
            if (r[i].binding < lo || r[i].binding >= lo + 64) continue;
            uint64_t bit = 1ull << (r[i].binding - lo);
            switch (r[i].desc) {
            case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
            case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
                if (r[i].elem) fm |= bit;
                break;
            case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
                if (!vka_tex_id_is_buffer(r[i].tid)) continue;   // an unbound array element has no numeric class
                break;
            default: continue;
            }
            int c = vka_slot_class(VKA_SLOT(st, i), r[i].tid, r[i].dim);
            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
        }
        uint64_t mixed = (um & sm) | ((um | sm) & fm); um &= ~mixed; sm &= ~mixed;
        if (!(um | sm)) continue;
        vka_texmod_key tk = {.variant = DMSH_VK_MOD_BASE, .frz = -1, .tex_u = um, .tex_s = sm};   // (the rewrite's check on the base module; the pipeline's own module is made in pstate_fill)
        if (!vka_shader_tex_ok(s, &tk)) continue;
        tu[rg] |= um; ts[rg] |= sm;
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].binding >= lo && r[i].binding < lo + 64 && ((um | sm) >> (r[i].binding - lo) & 1))
            r[i].dim |= um >> (r[i].binding - lo) & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
    }
}
// Writes set 0 from the walk (walk_all, just before) and binds it (and set 1 for shaders that read the pools). c0: where the compute stage's c0 went (an indirect dispatch copies its counts there)
// The last push descriptor set per bind point, as the words that decide it (layout, each write's binding, type and count, each descriptor's info): a draw whose writes
// are the same word for word skips its push (DM_VK_PUSH_DEDUP=0: every draw pushes). Pushed descriptors stay bound across draws and pipeline binds while the layout stays
// the same (Vulkan's pipeline layout compatibility); a new command buffer or a set bound in their place forgets them (vka_dyn_invalidate, bind_sets)
struct pd_state g_pd[2];
void vka_compute_push_invalidate(void) { g_pd[1].n = 0; }
uint64_t g_pd_skip, g_pd_push, g_pd_skip_all, g_pd_push_all, g_pd_delta_w, g_pd_delta_all;
// The replay statistics' line: driver segments bound again (DM_VK_DRV_MEMO) and pushes skipped (DM_VK_PUSH_DEDUP) since the last line
void vka_drv_memo_stats(char *b, size_t n) {
    static uint64_t h0, m0, s0, p0;
    uint64_t h = g_dm_hit - h0, m = g_dm_miss - m0, sk = g_pd_skip_all - s0, pu = g_pd_push_all - p0;
    h0 = g_dm_hit; m0 = g_dm_miss; s0 = g_pd_skip_all; p0 = g_pd_push_all;
    if (!h && !m && !sk && !pu) { if (n) b[0] = 0; return; }
    snprintf(b, n, "descriptors: driver segments %.0f %% the same bytes as the draw before (bound again: DM_VK_DRV_MEMO); push descriptor sets %.0f %% skipped as the same (DM_VK_PUSH_DEDUP); "
             "partial pushes (DM_VK_PUSH_DELTA) wrote %.0f %% of their descriptors", h + m ? 100.0 * h / (double)(h + m) : 0.0, sk + pu ? 100.0 * sk / (double)(sk + pu) : 0.0,
             g_pd_delta_all ? 100.0 * g_pd_delta_w / (double)g_pd_delta_all : 0.0);
    g_pd_delta_w = g_pd_delta_all = 0;
}
static VkWriteDescriptorSet g_dw[512];
static uint32_t g_dwn;   // the writes that changed (push_same returns 2)
static inline void push_words(const VkWriteDescriptorSet *w, uint64_t out[4]) {
    *out++ = (uint64_t)w->dstBinding | (uint64_t)w->dstArrayElement << 16 | (uint64_t)w->descriptorType << 32 | (uint64_t)w->descriptorCount << 48;
    if (w->pBufferInfo) { *out++ = (uint64_t)w->pBufferInfo->buffer; *out++ = w->pBufferInfo->offset; *out++ = w->pBufferInfo->range; }
    else if (w->pImageInfo) { *out++ = (uint64_t)w->pImageInfo->sampler; *out++ = (uint64_t)w->pImageInfo->imageView; *out++ = w->pImageInfo->imageLayout; }
    else if (w->pTexelBufferView) { *out++ = (uint64_t)*w->pTexelBufferView; *out++ = 0; *out++ = 0; }
    else { *out++ = 1; *out++ = 1; *out++ = 1; }
}
static int push_same(VkPipelineBindPoint bp, VkPipelineLayout layout) {
    int c = bp == VK_PIPELINE_BIND_POINT_COMPUTE;
    size_t words = 2 + 4 * (size_t)g_w.n;
    if (V.replay_hot && g_pd[c].n == words && g_pd[c].w[0] == (uint64_t)layout) {
        int same_bindings = 1, changed = 0, delta = VKA_ENV("DM_VK_PUSH_DELTA", V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
        g_dwn = 0;
        for (uint32_t i = 0; i < g_w.n; i++) {
            const VkWriteDescriptorSet *w = &g_w.w[i];
            if (w->descriptorCount != 1) { g_pd[c].n = 0; return 0; }
            uint64_t next[4], *prev = &g_pd[c].w[2 + 4 * i];
            push_words(w, next);
            if (!memcmp(prev, next, sizeof next)) continue;
            changed = 1;
            if (prev[0] != next[0]) same_bindings = 0;
            if (delta && same_bindings) g_dw[g_dwn++] = *w;
            memcpy(prev, next, sizeof next);
        }
        if (!changed && VKA_ENV("DM_VK_PUSH_DEDUP", 1)) { g_pd_skip++; g_pd_skip_all++; return 1; }
        g_pd_push++; g_pd_push_all++;
        if (same_bindings && g_dwn) { g_pd_delta_w += g_dwn; g_pd_delta_all += g_w.n; return 2; }
        return 0;
    }
    static uint64_t *buf; static size_t cap;
    size_t need = 2 + (size_t)g_w.n * 5, k = 0;
    if (need > cap) {
        uint64_t *next = realloc(buf, need * 2 * sizeof *buf);
        if (!next) { g_pd[c].n = 0; return 0; }
        buf = next; cap = need * 2;
    }
    buf[k++] = (uint64_t)layout; buf[k++] = g_w.n;
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i];
        if (w->descriptorCount != 1) return (g_pd[bp == VK_PIPELINE_BIND_POINT_COMPUTE].n = 0), 0;   // (the walk writes one descriptor per write)
        push_words(w, &buf[k]); k += 4;
    }
    if (VKA_ENV("DM_VK_PUSH_DEDUP", 1) && g_pd[c].n == k && !memcmp(g_pd[c].w, buf, k * sizeof *buf)) { g_pd_skip++; g_pd_skip_all++; return 1; }
    // DM_VK_PUSH_DELTA (live, on with Turnip, where Ocarina of Time ran with it since 1.3.4; off with other drivers until phone-checked): the same layout and the same writes in the same order as the last push, some of them with other descriptors:
    // only those are pushed. Vulkan lets push descriptors be updated incrementally; the others stay as the last push left them (until the set is disturbed: a new command
    // buffer or part, a set bound in its place, which forget g_pd)
    g_dwn = 0;
    if (VKA_ENV("DM_VK_PUSH_DELTA", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) && g_pd[c].n == k && g_pd[c].w[0] == buf[0] && g_pd[c].w[1] == buf[1]) {
        int ok = 1;
        for (uint32_t i = 0; i < g_w.n && ok; i++) {
            const uint64_t *a = g_pd[c].w + 2 + 4 * (size_t)i, *b = buf + 2 + 4 * (size_t)i;
            if (a[0] != b[0]) ok = 0; else if (memcmp(a + 1, b + 1, 3 * sizeof *a)) g_dw[g_dwn++] = g_w.w[i];
        }
        if (!ok) g_dwn = 0;
    }
    if (k > g_pd[c].cap) {
        uint64_t *next = realloc(g_pd[c].w, k * 2 * sizeof *buf);
        if (!next) { g_pd[c].n = 0; return 0; }
        g_pd[c].w = next; g_pd[c].cap = k * 2;
    }
    memcpy(g_pd[c].w, buf, k * sizeof *buf); g_pd[c].n = k; g_pd_push++; g_pd_push_all++;
    if (g_dwn) { g_pd_delta_w += g_dwn; g_pd_delta_all += g_w.n; return 2; }
    return 0;
}
int g_sets_dry, g_dry_pool;   // DM_VK_INSTANCE: bind_sets only builds the writes (g_w) when g_sets_dry is set, and sets_push binds them later
// A set written with vkUpdateDescriptorSets (a layout with more descriptors than maxPushDescriptors) gets no null descriptor: an unbound image takes a placeholder (the
// 1x1 zero images of a device without null descriptors, placeholder()), an unbound buffer the zero or sink span. Null descriptors are valid there with robustness2's
// nullDescriptor, but Qualcomm's driver (Adreno 740, 1.3.128 build 69e13475cb) dereferences a null image view or buffer in vkUpdateDescriptorSets (SIGSEGV at 0x48,
// vkUpdateDescriptorSets+376: issue #249, Ocarina of Time in water and at area transitions) and takes the compositor down with it; its push descriptors take the same
// nulls. A workaround for that driver, made for every driver since it is valid everywhere and reads the same zeros: pushed sets keep their null descriptors.
// Texel buffers (bound only as null here) and 1D or multisampled images (no placeholder) stay null. DM_VK_SET_NULLS=1 writes null descriptors into sets as before
static void set_no_nulls(void) {
    static int on = -1; if (on < 0) on = !VKA_ENV("DM_VK_SET_NULLS", 0);
    if (!on || !V.null_desc) return;   // (without null descriptors stage_writes already wrote placeholders)
    VkImageView placeholder(uint8_t dim, int storage);
    for (uint32_t k = 0; k < g_w.n; k++) {
        VkWriteDescriptorSet *w = &g_w.w[k];
        if (w->pImageInfo && w->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER && !w->pImageInfo->imageView) {
            VkImageView v = placeholder(g_w.dim[k], w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
            if (v) { g_w.ii[k].imageView = v; g_w.ii[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL; w->pImageInfo = &g_w.ii[k]; }
        } else if (w->pBufferInfo && !w->pBufferInfo->buffer) {
            int st = w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            g_w.bi[k] = (VkDescriptorBufferInfo){st ? g_sink.buf : g_zero.buf, st ? g_sink.off : g_zero.off, 65536}; w->pBufferInfo = &g_w.bi[k];
        }
    }
}
// The writes of g_w bound: pushed (only what changed since the last push) or as a set, and the texture pool set
int sets_push(const vka_layout *lay, VkPipelineBindPoint bp, int any_pool) {
    uint64_t t2_ = g_prof ? cntvct() : 0;
    if (lay->push) { int ps = g_w.n ? push_same(bp, lay->layout) : 1;
                     if (ps == 0) vk.vkCmdPushDescriptorSetKHR(g_draw_cb, bp, lay->layout, 0, g_w.n, g_w.w);
                     else if (ps == 2) vk.vkCmdPushDescriptorSetKHR(g_draw_cb, bp, lay->layout, 0, g_dwn, g_dw); }
    else {
        g_pd[bp == VK_PIPELINE_BIND_POINT_COMPUTE].n = 0;   // set 0 bound as a set: the last push is no longer what the draws see
        VkDescriptorSet set = vka_set_alloc(lay->set0); if (!set) return 0;
        for (uint32_t i = 0; i < g_w.n; i++) g_w.w[i].dstSet = set;
        set_no_nulls();
        if (g_w.n) vk.vkUpdateDescriptorSets(V.dev, g_w.n, g_w.w, 0, NULL);
        vk.vkCmdBindDescriptorSets(g_draw_cb, bp, lay->layout, 0, 1, &set, 0, NULL);
    }
    if (g_prof) g_prof_s[2] += cntvct() - t2_;
    if (any_pool) vka_tex_null_flush(g_draw_cb);   // slots written with the null view whose storage now has an image (vka_tex.c "Texture objects over storage an image holds")
    if (any_pool) vka_tex_pfb_draw();   // (its pool reads are reported: this submission copies the bitmap out, vka_tex.c "Texture pool reads")
    if (any_pool) {   // set 1 the pool, and in the same call set 2 the pool reads' bitmap when they are reported (vka_tex.c "Texture pool reads")
        VkDescriptorSet ps[2] = {vka_bindless_set(), vka_pfb_set()};
        if (ps[0]) vk.vkCmdBindDescriptorSets(g_draw_cb, bp, lay->layout, 1, ps[1] ? 2 : 1, ps, 0, NULL); else VRED_ONCE("a shader reads the texture pool and there is no pool set");
    }
    return 1;
}

int bind_sets(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, VkPipelineBindPoint bp, c0_at *c0, uint32_t first_write,
                     const lighting_snapshot *lighting) {
    if (V.descriptor_join) g_bind_fence = UINT64_MAX;   // sampled once, on the first combined binding hit
    g_w.n = first_write;
    g_noutputs = g_atlas_n = 0;
    int any_pool = 0;
    uint64_t t1_ = g_prof ? cntvct() : 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st]; if (!s) continue;
        if (st == 1 && d->rast_discard) continue;   // no fragments: its stage's records are not read (the layout keeps them unwritten: partially bound is not needed for push descriptors)
        int n = g_wk.n[st];
        if (n < 0) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16) VRED("shader %016llx: %s; skipped", (unsigned long long)s->key, g_wk.why[st]); return 0; }
        any_pool |= g_wk.pool[st];
        // Read the dispatch inputs before stage_writes marks possible stores
        // through aliasing storage descriptors as opaque.
        if (st == 5 && g_wk.pool[st] && bp == VK_PIPELINE_BIND_POINT_COMPUTE && !g_sets_dry) {
            int hlog = VKA_ENV("DM_VK_POOL_HANDLES_LOG", 0) > 0 && bind_log_hit(sh[5]->key, 0);
            if (hlog || VKA_ENV("DM_VK_POOL_HANDLES", 1)) {   // its uniform buffers' handles: images made before it reads them (vka_tex.c "Handle tables")
                for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *x = &g_wk.r[5][i];
                    if (x->desc != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) continue;
                    static uint32_t wd[16384]; size_t n;
                    if (x->what == VKA_R_DRV && x->bank == DMSH_PUSH_BANK) {
                        n = sizeof d->b.push.compute / sizeof *wd;
                        memcpy(wd, d->b.push.compute, sizeof d->b.push.compute);
                    } else {
                        if (x->what != VKA_R_BUF || !x->addr || !x->size || x->size > sizeof wd) continue;
                        n = (size_t)(x->size / 4);
                        if (!vka_tex_handle_words(x->addr, wd, n)) continue;
                    }
                    if (hlog) vka_tex_handle_log(wd, n, sh[5]->key, (int)x->binding);
                    if (VKA_ENV("DM_VK_POOL_HANDLES", 1)) vka_tex_handle_prefetch(g_draw_cb, wd, n); }
            }
        }
        uint32_t first = g_w.n;
        if (!stage_writes(d, st, s, g_wk.r[st], n, g_wk.pool[st], st == 5 ? c0 : NULL)) return 0;
        if (st == 1 && lighting && lighting->info.buffer) g_w.bi[first + lighting->resource_index] = lighting->info;
    }
    if (g_prof) g_prof_s[1] += cntvct() - t1_;
    if (sh[2] && sh[2]->gs_fx > 0 && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {   // the claim words, zeroed (vka_spv_gs_claim); bound also when the draw takes no claim (the layout has them)
        if (g_w.n == 512) { VRED_ONCE("more than 512 descriptors in one draw"); return 0; }
        VkDeviceSize n = 4 * (VkDeviceSize)(g_claim_words ? g_claim_words : 1); vka_span cs;
        if (!vka_scratch(n, V.sb_align, &cs)) return 0;
        memset(cs.ptr, 0, (size_t)n);
        uint32_t k = g_w.n++;
        g_w.bi[k] = (VkDescriptorBufferInfo){cs.buf, cs.off, n};
        g_w.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = VKA_GS_CLAIM_BINDING, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &g_w.bi[k]};
    }
    if (sh[0] && sh[0]->memu == 2 && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) memu_bind_arena();   // a mesh draw through compute: the arena it draws (vka_drawmesh.c)
    if (g_sets_dry) { g_dry_pool = any_pool; return 1; }   // DM_VK_INSTANCE: the writes only (sets_push binds them)
    return sets_push(lay, bp, any_pool);
}
// Already resolved by the binding walk. Stop after eight distinct pending samples, leaving the real
// view and texel-buffer checks in their original order. An ID bound for storage too stays out.
int ahead_images(vka_shader *const sh[VKA_NSTAGE]) {
    int ids[RA_GROUP], n = 0;
    for (int st = 0; st < VKA_NSTAGE && n < RA_GROUP; st++) if (sh[st]) {
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st] && n < RA_GROUP; i++) {
            int id = r[i].tid;
            if (id <= 0 || r[i].what != VKA_R_TEX) continue;
            int j = 0; while (j < n && ids[j] != id) j++;
            if (j == n && vka_tex_id_pending(id)) ids[n++] = id;
        }
    }
    for (int st = 0; st < VKA_NSTAGE && n; st++) if (sh[st]) {
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_IMG)
            for (int j = 0; j < n; j++) if (ids[j] == r[i].tid) { memmove(ids + j, ids + j + 1, (--n - j) * sizeof *ids); break; }
    }
    return n && vka_tex_ahead(ids, n);
}
// Images first used by a draw (from the walk, walk_all), or remade with storage use (vka_tex.c img_storage_upgrade): dry = only whether there is one
int make_images(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int dry) {
    (void)d; int any = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st]) continue;
        if (g_wk.pool[st] && !R.on && vka_tbuf_pool_stale()) { any = 1; if (dry) return 1; vka_tbuf_pool_refresh(g_draw_cb); }
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (!r[i].tid || (r[i].what == VKA_R_TEX && vka_slot_ready(VKA_SLOT(st, i), r[i].tid, r[i].dim))) continue;
            if (vka_tex_id_pending_rec(r[i].tid, r[i].dim, r[i].what == VKA_R_TEX)) {
                any = 1; if (dry) return 1;
                vka_tex_id_view(r[i].tid, g_draw_cb, r[i].dim, wbf_view_of_binding(r[i].what == VKA_R_IMG, r[i].flags, DMSH_VK_BF_RW), NULL);
            }
            if ((r[i].what == VKA_R_TEX || r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) && vka_tbuf_pending(r[i].tid, r[i].dim)) {
                any = 1; if (dry) return 1;
                vka_tbuf_refresh(r[i].tid, r[i].dim, g_draw_cb);   // after the pass flushed its writes, only 1D/2D copies can still be pending
            }
        }
    }
    return any;
}

// The draw writes memory: a storage buffer or image it writes, raw global stores (their write log), a geometry shader's claimed writes (from the walk, walk_all)
int draw_writes(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (sh[2] && sh[2]->gs_fx > 0) return 1;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].flags & DMSH_VK_BF_RW) || r[i].what == VKA_R_IMG || r[i].what == VKA_R_GMEM_LOG) return 1;
    }
    return 0;
}
// Without a target the draw changes nothing: its bindings are all known and none writes memory, and no counter or transform feedback sees it
int draw_idle(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (d->tf_on || vka_oq_counting()) return 0;
    for (int st = 0; st < VKA_NSTAGE; st++) if (sh[st] && (g_wk.n[st] < 0 || g_wk.pool[st])) return 0;
    return !draw_writes(sh, d);
}
// After a game barrier taken inside the pass (vka_rp_game_barrier): this draw needs the pass ended first when it writes memory (earlier draws of the pass may read what it
// overwrites), reads the texture pool directly (any texture, the pass's targets among them), or samples a texture whose image the pass draws into
int bar_hazard(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (draw_writes(sh, d)) { g_pw[PW_WRITES]++; return 1; }
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.pool[st] || g_wk.n[st] < 0) { g_pw[PW_POOL]++; return 1; }
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_TEX && r[i].tid && !vka_slot_ready(VKA_SLOT(st, i), r[i].tid, r[i].dim) && vka_tex_id_in_pass_rec(r[i].tid, r[i].dim)) { g_pw[PW_TARGET]++; return 1; }
    }
    return 0;
}
int depth_sampled(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_TEX && r[i].tid && !vka_slot_ready(VKA_SLOT(st, i), r[i].tid, r[i].dim) && vka_tex_id_in_pass_rec(r[i].tid, r[i].dim) == 2) return 1;
    }
    return 0;
}
// Mode 3 paired with DM_VK_RT_LOG=skips@<frame>. Replay thread, just before
// this indirect index rejection enters the skip counters. Subtract adjacent rows
// for a half-open interval between failures, never a count of GPU primitives.
static void geometry_totals(uint64_t before) {
    static unsigned epoch, lines;
    static uint64_t last;
    rtl_update();
    if (!g_rtl_skips) return;
    if (epoch != g_rtl_epoch) { epoch = g_rtl_epoch; lines = 0; }
    if (lines >= 12) return;
    uint64_t frame = vka_frame();
    if (frame < g_rtl_first || (lines && frame < last + 60) || !rtl_room()) return;
    lines++;
    last = frame;
    vka_skip_counts skipped;
    uint64_t total = vka_draw_skip_counts(&skipped), draws = 0;
    for (int i = 0; i < VKS_REASONS; i++) draws += skipped.count[0][i];
    VLOG("geometry totals epoch=%u frame=%llu indexBefore=%llu draws=%llu drawSkips=%llu dispatches=%llu dispatchSkips=%llu",
         epoch, (unsigned long long)frame, (unsigned long long)before, (unsigned long long)g_draws, (unsigned long long)draws,
         (unsigned long long)g_dispatches, (unsigned long long)(total - draws));
}
__attribute__((cold, noinline)) uint64_t geometry_miss(unsigned kind, uint64_t addr, uint64_t bytes, unsigned alignment) {
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    int mode = VKA_ENV("DM_VK_GEOMETRY_MISS", 2);
#else
    int mode = VKA_ENV("DM_VK_GEOMETRY_MISS", 0);
#endif
    if (!mode) return 0;
    static const char *const names[] = {"vertex", "vertex-unknown", "index", "index-indirect"};
    static uint64_t hits[4];
    uint64_t count = ++hits[kind];
    if (mode == 3 && kind == GEO_INDEX_INDIRECT) geometry_totals(count - 1);
    if (count > (1u << 20) || (count & (count - 1))) return 0;
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), gen, p = 0;
    uint64_t probe = bytes && bytes < 65536 ? bytes : bytes ? 65536 : alignment;
    VkBuffer buf; VkDeviceSize off = 0;
    uint64_t direct = vka_addr_run(addr, probe, &buf, &off);
    uint64_t mapped = direct ? 0 : nvn_sparse_buffer_run(addr, probe, &p);
    uint64_t placed = mapped ? vka_addr_run(p, mapped, &buf, &off) : 0;
    const char *page = nvn_sparse_buffer_snapshot(addr, &gen);
    if (mode == 4 && ((kind == GEO_VERTEX && mapped) || (kind == GEO_INDEX_INDIRECT && !direct))) {
        extern void vka_geometry_projection(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, int);
        vka_geometry_projection(count, addr, bytes, sg, mg, kind == GEO_INDEX_INDIRECT);
    }
    // Mode 2 samples the first physical run, never a bound on GPU-generated indices.
    // One more byte distinguishes a split mapping from a hole or end of reservation.
    if ((mode == 2 || mode == 3) && mapped && (kind == GEO_VERTEX || kind == GEO_INDEX_INDIRECT)) {
        const uint64_t cap = 32ull << 20;
        uint64_t limit = bytes && bytes < cap ? bytes : cap;
        uint64_t base = 0, next = 0, run = nvn_sparse_buffer_run(addr, limit, &base);
        VkDeviceSize offset;
        uint64_t backed = run ? vka_addr_run(base, run, &buf, &offset) : 0;
        const char *end = run == limit ? (bytes && bytes <= cap ? "extent" : "cap") :
                          !run ? "lost" :
                          nvn_sparse_buffer_run(addr + run, 1, &next) ? "split" : "hole/end";
        VRED("geometry span %s #%llu limit %llu contiguous %llu backed %llu stop %s changed %d",
             names[kind], (unsigned long long)count, (unsigned long long)limit,
             (unsigned long long)run, (unsigned long long)backed, end,
             sg != nvn_sparse_gen() || mg != vka_mem_gen());
    }
    int changed = sg != nvn_sparse_gen() || mg != vka_mem_gen();
    VRED("geometry miss %s #%llu bytes %llu probe %llu direct %llu mapped %llu placed %llu align %u remainder %d page %s gen %llu changed %d",
         names[kind], (unsigned long long)count, (unsigned long long)bytes, (unsigned long long)probe,
         (unsigned long long)direct, (unsigned long long)mapped, (unsigned long long)placed, alignment,
         direct || placed ? (int)(off % alignment) : -1, page, (unsigned long long)gen, changed);
    return (mode == 2 || mode == 3) && kind == GEO_INDEX_INDIRECT ? count : 0;
}

// Mode 3 only, sampled rejected draws. Separate budgets for indices and streams.
__attribute__((cold, noinline)) void geometry_prefix_pair(const vka_dstate *d, unsigned used,
                                                               uint64_t sample, uint64_t ib) {
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), budget = 32ull << 20, cold, total = 0;
    unsigned runs, full = 0, short_span = 0, unknown = 0, pieces = 0;
    uint64_t prefix = nvn_geometry_prefix(ib, budget, &runs, &cold);
    uint64_t undemanded = 0;
    for (unsigned st = 0; st < 16; st++) if (used >> st & 1) {
        uint64_t a = d->vbuf[st].address, n = d->vbuf[st].size, unasked;
        VkBuffer b; VkDeviceSize off;
        unsigned parts;
        if (!a || !n || n > budget || vka_addr_run(a, n, &b, &off)) { unknown++; continue; }
        budget -= n;
        uint64_t k = nvn_geometry_prefix(a, n, &parts, &unasked);
        if (!k) { unknown++; continue; }
        if (k == n) full++; else short_span++;
        total += k;
        pieces += parts;
        undemanded += unasked;
    }
    VRED("geometry prefixes #%llu index %llu runs %u undemanded %llu vertex %llu runs %u undemanded %llu full %u short %u unknown %u changed %d",
         (unsigned long long)sample, (unsigned long long)prefix, runs, (unsigned long long)cold,
         (unsigned long long)total, pieces, (unsigned long long)undemanded, full, short_span, unknown,
         sg != nvn_sparse_gen() || mg != vka_mem_gen());
}
// Same rejected draw only. Limit the combined page walk across all used streams.
__attribute__((cold, noinline)) void geometry_pair(const vka_dstate *d, unsigned used, uint64_t sample,
                                                        int multi, unsigned records, int ready) {
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), budget = 32ull << 20;
    unsigned direct = 0, full = 0, backed = 0, broken = 0, unknown = 0;
    for (unsigned st = 0; st < 16; st++) if (used >> st & 1) {
        uint64_t a = d->vbuf[st].address, n = d->vbuf[st].size, p = 0;
        VkBuffer b; VkDeviceSize o;
        if (!a || !n) { unknown++; continue; }
        uint64_t raw = vka_addr_run(a, n, &b, &o);
        if (raw) { if (raw == n) direct++; else broken++; continue; }
        if (n > budget) { unknown++; continue; }
        budget -= n;
        if (nvn_sparse_buffer_run(a, n, &p) != n) { broken++; continue; }
        full++;
        backed += vka_addr_run(p, n, &b, &o) == n;
    }
    VRED("geometry pair #%llu multi %d records %u gpuArgs %d streams direct %u contiguous %u backed %u broken %u unknown %u changed %d",
         (unsigned long long)sample, multi, records, ready, direct, full, backed, broken, unknown,
         sg != nvn_sparse_gen() || mg != vka_mem_gen());
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
static index_tail_hit *index_tail_lookup(uint64_t addr) {
    // Unplacement retires resources against the last reserved submission.
    // Inline replay synthesizes last+1 and has no such reservation.
    uint64_t last = vka_fence_last();
    uint64_t f = vka_rp_fence();
    if (!addr || !f || f > last) return NULL;
    static __thread index_tail_hit cache[8];
    index_tail_hit *c = &cache[((addr >> 12) ^ (addr >> 4)) & 7];
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), fin = nvn_pool_fin();
    if (c->addr == addr && c->fence == f && c->mapping == sg && c->segment == mg && c->finalizations == fin)
        return c;

    index_tail_hit t = {.addr=addr, .fence=f, .mapping=sg, .segment=mg, .finalizations=fin};
    uint64_t p;
    VkBuffer b; VkDeviceSize off;
    // Reject absent or short placements before attempting a full page walk.
    if (vka_buffer_run(addr, 1, &b, &off, &p) == 1 && p != addr) {
        uint64_t n = nvn_sparse_index_remaining(addr);
        if (n && n <= UINT64_MAX - addr && n <= UINT64_MAX - p &&
            vka_addr(p, n, &b, &off, NULL) &&
            vka_buffer_run(addr, n, &t.buf, &t.off, &t.physical) == n &&
            t.physical == p && t.buf == b && t.off == off) t.span = n;
        else if (n <= NVN_INDEX_GATHER_BYTES) t.split = n;
    }
    if (sg != nvn_sparse_gen() || mg != vka_mem_gen() || fin != nvn_pool_fin()) return NULL;
    *c = t;
    return c;
}
const index_tail_hit *index_tail(uint64_t addr) {
    const index_tail_hit *t = index_tail_lookup(addr);
    return t && t->span ? t : NULL;
}
// Resolve every byte before ending a pass or recording a transfer. The GPU
// still owns the indirect arguments, so keep the base and all firstIndex values.
void geometry_gather(uint64_t a, uint64_t n, unsigned width, int indirect,
                            int vertex, geometry_epoch *batch, vka_span *out) {
    extern int vka_pool_covers(uint64_t, uint64_t);
    if (a % width || n > NVN_INDEX_GATHER_BYTES || a > UINT64_MAX - n) return;
    // Ordinary placements are page aligned (pg_align). Keep in-page binds and
    // any draw already covered by one segment out of the transfer path.
    if (!indirect && !nvn_sparse_buffer_candidate(a) &&
        (n <= 4096 - (a & 4095) || vka_addr(a, n, NULL, NULL, NULL))) return;
    uint64_t f = vka_rp_fence();
    if (!f || f > vka_fence_last()) return;
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), fin = nvn_pool_fin();
    int placed = 0;
    index_tail_hit *tail = NULL;
    if (indirect) {
        VkBuffer b; VkDeviceSize off;
        uint64_t first = vka_addr_run(a, NVN_INDEX_GATHER_BYTES, &b, &off);
        if (first) {
            // Only consult the pool registry at a boundary between placements.
            // Preserve the original binding if a complete tail cannot be proven.
            extern uint64_t vka_pool_remaining(uint64_t);
            if (first == NVN_INDEX_GATHER_BYTES || a >= UINT64_MAX - first ||
                !vka_addr(a + first, 1, NULL, NULL, NULL)) return;
            n = vka_pool_remaining(a);
            if (n <= first || n > NVN_INDEX_GATHER_BYTES) return;
            placed = 1;
        } else {
            if (!nvn_sparse_buffer_candidate(a)) return;
            tail = index_tail_lookup(a);
            if (!tail || !tail->split) return;
            n = tail->split;
        }
    }
    if (n < width || a > UINT64_MAX - n) return;
    VkBuffer src[NVN_INDEX_GATHER_RUNS];
    VkBufferCopy regions[NVN_INDEX_GATHER_RUNS];
    unsigned nr = 0;
    for (uint64_t pos = 0; pos < n;) {
        uint64_t p; VkDeviceSize off;
        uint64_t k = nr < NVN_INDEX_GATHER_RUNS ? vka_buffer_run(a + pos, n - pos, &src[nr], &off, &p) : 0;
        if (!k) {
            // A gap or too many runs applies to every index width. The thread-local entry expires
            // on remap, placement change, pool finalization or a new submission. Never cache data.
            if (tail) tail->split = 0;
            return;
        }
        if (k == n || off % width || k > UINT64_MAX - off) return;
        if (!pos && !indirect) {
            placed = p == a;
            if (placed ? !vka_pool_covers(a, n) : n > nvn_sparse_index_remaining(a)) return;
        }
        if ((p == a + pos) != placed) return;
        regions[nr++] = (VkBufferCopy){off, pos, k};
        pos += k;
    }
    vka_span s;
    // Keep the low address bits used for vertex attribute alignment.
    unsigned pad = vertex ? (a & 15) : 0;
    if (!vka_scratch_indices(n + pad, vertex ? 16 : 4, &s)) return;
    s.off += pad; s.ptr += pad;
    if (R.on) vka_rp_end();   // Also emits deferred writes to physical aliases.
    geometry_epoch now = {f, sg, mg, fin};
    if (!geometry_current(&now)) return;
    // All vertex copies read guest buffers and write disjoint scratch ranges.
    // Bracket them as one transfer. Index gathers are independent.
    if (!vertex || !batch->fence) {
        vka_barrier(g_draw_cb);
        *batch = now;
    }
    for (unsigned i = 0; i < nr; i++) {
        regions[i].dstOffset += s.off;
        vk.vkCmdCopyBuffer(g_draw_cb, src[i], s.buf, 1, &regions[i]);
    }
    if (!vertex) vka_barrier(g_draw_cb);
    *out = s;
}
void index_gather(const p_draw_idx *di, int indirect, geometry_epoch *epoch, vka_span *out) {
    if ((unsigned)di->itype > 2 || (!indirect && di->count <= 0)) return;
    unsigned width = 1u << di->itype;
    geometry_gather(di->ibuf, indirect ? 0 : (uint64_t)di->count * width, width, indirect, 0, epoch, out);
}
#endif
// Deferred writes are queued against placed memory. A virtual index range can read the same bytes.
static int index_pending(uint64_t addr, uint64_t n, int indirect) {
    if (vka_ub_overlaps(addr, n)) return 1;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (indirect) {
        const index_tail_hit *t = index_tail(addr);
        return t && index_tail_pending(t);
    }
#endif
    VkBuffer b; VkDeviceSize off; uint64_t p;
    return !indirect && vka_buffer_run(addr, n, &b, &off, &p) == n && p != addr && vka_ub_overlaps(p, n);
}
// When inline updates are deferred in UB: a draw with raw global memory access, or whose storage, vertex, index or indirect buffer overlaps UB, or whose overlapping UBO has an uncompleted opaque GPU write or bytes the CPU may still write before it answers a wait, ends the pass first
int ub_hazard(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int mesh, const p_draw *dw, const p_draw_idx *di) {
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.n[st] < 0) return 1;
        const vka_res *r = g_wk.r[st];
        // Raw global memory (loads or stores through guest addresses, no descriptor: the address table is bound) could read or write the range of a deferred update, which is only
        // in guest RAM at the pass end: its addresses are not known here, so such a draw ends the pass first
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_GMEM_MAP) {
            static int n_gm; if (n_gm++ < 8) VLOGQ(draw, "pass ended: a draw with raw global memory access while inline uniform updates are deferred (%d so far)", n_gm);
            return 1;
        }
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (r[i].what != VKA_R_BUF) continue;
            if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                if (vka_ub_overlaps(r[i].addr, r[i].size ? r[i].size : V.sb_range)) return 1;
            } else if (r[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
                uint64_t sz = !r[i].size || r[i].size > V.ub_range ? (r[i].size ? V.ub_range : (65536 < V.ub_range ? 65536 : V.ub_range)) : r[i].size;
                // (behind an unsignalled gate the shadow's other bytes are still the CPU's to write: the GPU reads them in place once the gate opens)
                if (vka_ub_overlaps(r[i].addr, sz) && (!vka_tex_gw_read(r[i].addr, sz, NULL) || (vka_rp_gate_pending() && !ub_shadow_owned(&UB, r[i].addr, sz)))) return 1;
            }
        }
    }
    if (!mesh) {
        for (int st = 0; st < 16; st++) if (d->vbuf[st].address && vka_ub_overlaps(d->vbuf[st].address, d->vbuf[st].size ? d->vbuf[st].size : 65536)) return 1;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        // A complete sparse binding must start at the first translated byte and
        // continue linearly. Check that entire possible alias without walking
        // every page for each draw with pending updates. vin_bind proves the run.
        for (int st = 0; st < 16; st++) {
            uint64_t a = d->vbuf[st].address, n = d->vbuf[st].size, p;
            VkBuffer b; VkDeviceSize off;
            if (a && n && a <= UINT64_MAX - n && vka_rp_prep_fence() &&
                vka_buffer_run(a, 1, &b, &off, &p) && p != a &&
                (p > UINT64_MAX - n || vka_ub_overlaps(p, n))) return 1;
        }
#endif
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        // A later page can alias any deferred physical write.
        if (di && di->ibuf && nvn_sparse_buffer_candidate(di->ibuf)) return 1;
        for (int i = 0; i < 16; ++i)
            if (d->vbuf[i].address && nvn_sparse_buffer_candidate(d->vbuf[i].address)) return 1;
#endif
        if (di && di->ibuf) {
            size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
            if (index_pending(di->ibuf, di->ind ? 65536 : isz * (uint64_t)(di->count > 0 ? di->count : 1), !!di->ind)) return 1;
        }
    }
    uint64_t ind = dw ? dw->ind : di ? di->ind : 0;
    return ind && vka_ub_overlaps(ind, 20);
}
#ifdef NX_FSR4_LITE
#endif
uint64_t vka_frame(void);
#endif
