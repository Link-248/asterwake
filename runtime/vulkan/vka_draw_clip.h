// Scissors in render-area pixels and when pre-rasterization work must survive clipping.
#pragma once
static inline VkRect2D exclusive_rect(const p_exclusive *box, unsigned half) {
    unsigned x = (box->x & 65535) >> half, y = (box->y & 65535) >> half;
    unsigned right = ((box->x >> 16) + half) >> half, bottom = ((box->y >> 16) + half) >> half;
    return (VkRect2D){{x, y}, {right - x, bottom - y}};
}
// Store the visible part as disjoint top, bottom, left and right strips.
// A covered draw still reaches the vertex stage with an empty scissor.
static inline unsigned exclusive_parts(VkRect2D sc, VkRect2D cut, VkRect2D out[4]) {
    int x = sc.offset.x, y = sc.offset.y, w = sc.extent.width, h = sc.extent.height;
    int l = cut.offset.x, t = cut.offset.y, r = l + cut.extent.width, b = t + cut.extent.height;
    if (l < x) l = x;
    if (t < y) t = y;
    if (r > x+w) r = x+w;
    if (b > y+h) b = y+h;
    if (l >= r || t >= b) { out[0] = sc; return 1; }
    unsigned n = 0;
    if (y < t) out[n++] = (VkRect2D){{x, y}, {w, t-y}};
    if (b < y+h) out[n++] = (VkRect2D){{x, b}, {w, y+h-b}};
    if (x < l) out[n++] = (VkRect2D){{x, t}, {l-x, b-t}};
    if (r < x+w) out[n++] = (VkRect2D){{r, t}, {x+w-r, b-t}};
    if (!n) out[n++] = (VkRect2D){{x, y}, {0, 0}};
    return n;
}

// Only repeat plain draw commands with no shader storage, raw addresses or generated stages.
static inline int exclusive_read_only(const vka_shader *sh) {
    if (!sh || !sh->e || sh->own_mod || sh->memu) return 0;
    for (unsigned i = 0; i < sh->e->bind_count; ++i) {
        switch (sh->b[i].kind) {
        case DMSH_VK_KIND_CBUF: case DMSH_VK_KIND_C1: case DMSH_VK_KIND_DRVCB: case DMSH_VK_KIND_SUPPORT:
        case DMSH_VK_KIND_TEX: case DMSH_VK_KIND_TBUF: case DMSH_VK_KIND_SAMP: case DMSH_VK_KIND_SAMP_TEX:
        case DMSH_VK_KIND_SAMP_ID: case DMSH_VK_KIND_TEX_UBO: case DMSH_VK_KIND_SAMP_UBO:
        case DMSH_VK_KIND_TEX_C2A: case DMSH_VK_KIND_SAMP_C2A: case DMSH_VK_KIND_TEX_POOL: case DMSH_VK_KIND_SAMP_POOL:
            break;
        default: return 0;
        }
    }
    return 1;
}
// A scissor rectangle (none: the whole area) inside the render area, in the area's pixels; 0 when nothing of it is left
static inline int draw_scissor(const p_scissor *sc, VkRect2D area, int half, VkRect2D *out) {
    *out = area; if (!sc) return 1;
    int64_t x0 = sc->x < 0 ? 0 : sc->x, y0 = sc->y < 0 ? 0 : sc->y, x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
    if (half) {
        x0 /= 2; y0 /= 2;
        x1 = sc->w > 0 ? (x1 + 1) / 2 : x0;
        y1 = sc->h > 0 ? (y1 + 1) / 2 : y0;
    }
    if (x1 > area.extent.width) x1 = area.extent.width; if (y1 > area.extent.height) y1 = area.extent.height;
    if (x1 <= x0 || y1 <= y0) { *out = (VkRect2D){{0, 0}, {0, 0}}; return 0; }
    *out = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}}; return 1;
}

static inline const vka_shader *draw_last_stage(int mesh, vka_shader *const *sh) {
    return mesh ? sh[7] : sh[2] ? sh[2] : sh[4] ? sh[4] : sh[0];
}

// Face culling only removes triangles. Geometry, tessellation and mesh stages can change the primitive class.
static inline int draw_cull_faces(int cull, int discard, int mesh, int emulated, vka_shader *const *sh) {
    return cull == NVN_FACE_FRONT_AND_BACK && !discard && !mesh && !emulated && !sh[2] && !sh[3] && !sh[4];
}

static inline int draw_skip_culled(int feedback, int capture, const vka_shader *vs) {
    return !feedback && !capture && exclusive_read_only(vs);
}

static inline int draw_skip_clipped(int mesh, int emulated, int capture, int feedback, vka_shader *const *sh, const vka_shader *last) {
    return !mesh && !emulated && !capture && !feedback && !sh[2] && !sh[3] && !sh[4] && last->multi_vp != 1 && exclusive_read_only(sh[0]);
}

static inline int draw_discard(int discard, int experiment, int culled, const vka_shader *last, VkRect2D scr) {
    return discard || experiment || culled || (last->multi_vp != 1 && (!scr.extent.width || !scr.extent.height));
}
