// Texture probes before opening a pass and diagnostics of the draw as bound.
#if defined(__ANDROID__)
#include "vka_draw_ctx.h"
static vka_res g_res[512];   // the NaN scan's own walk (DM_VK_NANSCAN_FS)
void grid_draw_note(const vka_dstate *d, vka_shader *const *sh, const vka_gkey *k,
                           const p_draw *dw, const p_draw_idx *di, int emitted, const char *op) {
    for (unsigned slots = R.grid_slots; slots; slots &= slots - 1) {
        unsigned i = (unsigned)__builtin_ctz(slots);
        char ctx[160];
        if (!vka_grid_paint_context(ctx, sizeof ctx, !emitted)) return;
        const vka_img *im = R.target[i];
        const vka_img *root = im->par ? im->par : im;
        VLOG("%s op=%s pass=%llu c=%u id=%llu prog=%p shader=%016llx channels=%x out=%x mask=%x blend=%d prepass=%d "
             "count=%d instances=%d indirect=%d discard=%d depth=%d stencil=%d sc=%d,%d+%ux%u",
             ctx, op, (unsigned long long)vka_n_rp, i, (unsigned long long)root->serial, (void *)d->bst[1],
             (unsigned long long)(sh[1] ? sh[1]->key : 0), (unsigned)(d->chmask.mask >> (4 * i)) & 15u,
             (unsigned)(sh[1] ? sh[1]->fcomp[i] : 0), (unsigned)k->att[i].mask, (int)k->att[i].en, !!g_fs_sub,
             dw ? dw->count : di->count, dw ? dw->instances : di->instances, !!(dw ? dw->ind : di->ind),
             emitted ? (int)DY.rd : -1, emitted ? (int)DY.dt : -1, emitted ? (int)DY.stt : -1,
             emitted ? DY.sc.offset.x : 0, emitted ? DY.sc.offset.y : 0,
             emitted ? DY.sc.extent.width : 0u, emitted ? DY.sc.extent.height : 0u);
    }
}


void draw_probe(draw_ctx *x, uint64_t tstats) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    vka_rp_end();   // the probe can be the first use of a texture whose blocks were just rendered
    char why[8]; int n = draw_walk(d, 1, sh[1]->e, sh[1]->b, sh[1]->lib->h->ssbo_align, 0, rd_cb, NULL, g_res, 512, NULL, why, sizeof why), m = 0;
    static vka_img *ims[64]; static int bs[64], ts[64];
    for (int i = 0; i < n && m < 64; i++) if (g_res[i].what == VKA_R_TEX && g_res[i].tid) {
        if (g_res[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) {
            if (tstats && vka_texstats_desc_new(tstats, g_res[i].binding, g_res[i].tid)) {
                uint64_t addr = 0; uint32_t elems = 0; int fmt = 0;
                vka_tex_id_buffer(g_res[i].tid, &addr, &elems, &fmt);
                uint32_t limit = V.props.limits.maxTexelBufferElements;
                uint32_t visible = vka_tbuf_view(g_res[i].tid, 0, g_res[i].dim) ? (elems < limit ? elems : limit) : 0;
                VLOG("tex stats: fragment %016llx input binding %u texture ID %d: uniform texel buffer at %#llx format %#x, %u/%u elements visible",
                     (unsigned long long)tstats, g_res[i].binding, g_res[i].tid, (unsigned long long)addr, fmt, visible, elems);
            }
            continue;
        }
        ims[m] = vka_tex_id_img(g_res[i].tid, g_draw_cb); bs[m] = g_res[i].binding; ts[m++] = g_res[i].tid;
        static _Atomic int nd; if (tstats ? vka_texstats_desc_new(tstats, (int)g_res[i].binding, g_res[i].tid) : atomic_fetch_add(&nd, 1) < 32) { char why[320]; vka_tex_id_desc(g_res[i].tid, why, sizeof why); vka_img *im = ims[m - 1];
            if (getenv("DM_VK_NANSCAN_DUMP") && im && im->d.format >= 0x79 && im->d.format <= 0x94) vka_tex_id_dump(g_res[i].tid);
            vka_tex_id_check(g_res[i].tid);
            VLOG("%s: fragment %016llx input binding %u dim %#x texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", tstats ? "tex stats" : "NaN scan", (unsigned long long)sh[1]->key, g_res[i].binding, g_res[i].dim, g_res[i].tid, g_res[i].sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); } }
    if (tstats) m = texstats_table(&d->b, sh[1]->key, g_res, n, ims, bs, ts, m, 64);   // DM_VK_TEX_STATS_TABLE: the record table's bindless textures too
    if (tstats) m = texstats_handles(sh[1]->key, g_res, n, ims, bs, ts, m, 64);   // DM_VK_TEX_STATS_HANDLES: a plain handle array's textures too
    vka_nan_inputs(g_draw_cb, ims, bs, ts, m, tstats);
}

static void draw_log_inputs(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int mesh = x->mesh;
    vka_shader **sh = x->sh;
    // Every input location the vertex shader reads: its attribute (format, stream + offset / stride, divisor, the stream's buffer size) and the first vertex's raw words;
    // "absent" inputs read (0, 0, 0, 1.0)
    if (!mesh && sh[0] && sh[0]->e && rtl_room()) {
        char al[1400]; size_t an = 0; int64_t v0 = dw ? dw->first : -1;
        if (di) { uint32_t ix = 0; int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4; if (di->ibuf && cpu_read(di->ibuf, &ix, (size_t)isz)) v0 = (int64_t)di->base_vertex + ix; }
        for (uint32_t loc = 0; loc < 32 && an < sizeof al - 100; loc++) {
            if (!(sh[0]->e->vin_mask >> loc & 1)) continue;
            if ((int)loc >= d->nattr || !d->attr[loc].fmt) { an += (size_t)snprintf(al + an, sizeof al - an, " | %u absent", loc); continue; }
            va_st a = d->attr[loc]; uint32_t s = a.stream < 16 ? a.stream : 0, sd = d->stream[s].stride, w[4] = {0}; uint64_t base = d->vbuf[s].address;
            int ok = base && v0 >= 0 && cpu_read(base + (uint64_t)v0 * sd + a.offset, w, sizeof w);
            an += (size_t)snprintf(al + an, sizeof al - an, " | %u fmt %#x s%u+%u/%u div %u size %#llx %08x %08x %08x %08x%s", loc, a.fmt, a.stream, a.offset, sd, d->stream[s].divisor,
                                   (unsigned long long)d->vbuf[s].size, w[0], w[1], w[2], w[3], ok ? "" : " unread");
        }
        VLOG("rt log draw %u inputs (types %#llx, vertex %lld):%s", g_rtl_d - 1, (unsigned long long)sh[0]->e->vin_types, (long long)v0, al);
    }
}

void draw_log_targets(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    const vka_shader *fs = x->fs;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int prim = x->prim;
    uint64_t ind = x->ind;
    vka_gkey *k = &x->k;
    char cm[200] = ""; size_t cn = 0;
    for (uint32_t i = 0; i < R.ncolor && cn < sizeof cm; i++) if (R.cf[i]) cn += (size_t)snprintf(cm + cn, sizeof cm - cn, " c%u mask %x out %x blend %d(%d,%d,%d/%d,%d,%d)", i, k->att[i].mask,
                                                                                      fs ? fs->fcomp[i] : 0, k->att[i].en, k->att[i].src, k->att[i].dst, k->att[i].op, k->att[i].srca, k->att[i].dsta, k->att[i].opa);
    int32_t cnt = dw ? dw->count : di->count, ins = dw ? dw->instances : di->instances;
    VLOG("rt log draw %u: %s %016llx fragment %016llx prim %d count %d instances %d indirect %#llx; cull %u (NVN %d) front %u (NVN %d) depth test %u write %u op %u clamp %u stencil %u discard %u "
         "alpha func %u a2c %u samples %u; vp %g,%g %gx%g %g-%g sc %d,%d %ux%u;%s", g_rtl_d++, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
         (unsigned long long)(sh[1] ? sh[1]->key : 0), prim, cnt, ins, (unsigned long long)ind, DY.cull, d->poly.cull, DY.ff, d->poly.front, DY.dt, DY.dw, DY.dc, k->depth_clamp, DY.stt, DY.rd,
         k->alpha_func, (unsigned)k->a2c, (unsigned)k->samples, DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height, cm);
    // Attribute 0 (the position, as these volume boxes use it): format, stream, and for a direct draw of 16- or 32-bit floats the extent of the vertices of its first 256 vertices / indices
    if (!mesh && d->nattr > 0 && rtl_room()) {
        va_st a = d->attr[0]; uint32_t sd = a.stream < 16 ? d->stream[a.stream].stride : 0; uint64_t base = a.stream < 16 ? d->vbuf[a.stream].address : 0;
        int nc = a.fmt == NVN_FORMAT_R32F || a.fmt == NVN_FORMAT_R16F ? 1 : a.fmt == NVN_FORMAT_RG32F || a.fmt == NVN_FORMAT_RG16F ? 2 : a.fmt == NVN_FORMAT_RGB32F || a.fmt == NVN_FORMAT_RGB16F ? 3
               : a.fmt == NVN_FORMAT_RGBA32F || a.fmt == NVN_FORMAT_RGBA16F ? 4 : 0;
        int half = a.fmt == NVN_FORMAT_R16F || a.fmt == NVN_FORMAT_RG16F || a.fmt == NVN_FORMAT_RGB16F || a.fmt == NVN_FORMAT_RGBA16F;
        float mn[4] = {0}, mx[4] = {0}; int nv = 0; uint32_t raw[2][4] = {{0}};
        if (nc && !ind && base) for (int v = 0; v < cnt && v < 256; v++) {
            uint8_t b[16] = {0}; float f[4] = {0}; int64_t vi = dw ? (int64_t)dw->first + v : -1;
            if (di) {   // an indexed draw: the vertex its v-th index names (u8 / u16 / u32 indices)
                uint32_t ix = 0; int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
                if (!di->ibuf || !cpu_read(di->ibuf + (uint64_t)v * isz, &ix, (size_t)isz)) break;
                vi = (int64_t)di->base_vertex + ix;
            }
            if (vi < 0 || !cpu_read(base + (uint64_t)vi * sd + a.offset, b, (size_t)nc * (half ? 2 : 4))) break;
            if (v < 2) memcpy(raw[v], b, 16);
            for (int c = 0; c < nc; c++) {
                if (half) { uint16_t h; memcpy(&h, b + 2 * c, 2); uint32_t sg = (uint32_t)(h >> 15) << 31, e = h >> 10 & 31, m = h & 1023, u;
                            u = e == 0 ? (m ? 0 : sg) : e == 31 ? sg | 0x7f800000 | m << 13 : sg | (e + 112) << 23 | m << 13; memcpy(&f[c], &u, 4);
                            if (e == 0 && m) f[c] = (sg ? -1.f : 1.f) * (float)m / 16777216.f; }
                else memcpy(&f[c], b + 4 * c, 4);
                if (!nv || f[c] < mn[c]) mn[c] = f[c]; if (!nv || f[c] > mx[c]) mx[c] = f[c];
            }
            nv++;
        }
        VLOG("rt log draw %u vertices: attribute 0 format %#x offset %u stream %u stride %u buffer %#llx size %#llx first %d (-2 - base vertex when indexed); %d vertices read: min %g %g %g %g max %g %g %g %g; raw %08x %08x %08x %08x | %08x %08x %08x %08x",
             g_rtl_d - 1, a.fmt, a.offset, a.stream, sd, (unsigned long long)base, (unsigned long long)(a.stream < 16 ? d->vbuf[a.stream].size : 0), dw ? dw->first : di ? -2 - di->base_vertex : -1, nv,
             mn[0], mn[1], mn[2], mn[3], mx[0], mx[1], mx[2], mx[3], raw[0][0], raw[0][1], raw[0][2], raw[0][3], raw[1][0], raw[1][1], raw[1][2], raw[1][3]);
    }
    draw_log_inputs(x);
}
#endif
