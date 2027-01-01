#include <limits.h>
#include "vka_draw_clip.h"
#include <sys/mman.h>
#include <unistd.h>

static void scissor(void) {
    p_exclusive box = {0, (9u<<16)|3, (13u<<16)|7};
    VkRect2D half = exclusive_rect(&box, 1);
    assert(half.offset.x == 1 && half.offset.y == 3 && half.extent.width == 4 && half.extent.height == 4);
    VkRect2D sc = {{2,1},{6,5}}, parts[4];
    for (int x=0;x<10;x++) for (int y=0;y<8;y++) for (int w=0;w<10;w++) for (int h=0;h<8;h++) {
        unsigned count = exclusive_parts(sc, (VkRect2D){{x,y},{w,h}}, parts);
        assert(count && count<=4);
        for (int a=0;a<10;a++) for (int b=0;b<8;b++) {
            int hits=0;
            for (unsigned i=0;i<count;i++) {
                VkRect2D p=parts[i];
                hits += (unsigned)(a-p.offset.x)<p.extent.width && (unsigned)(b-p.offset.y)<p.extent.height;
            }
            assert(hits == (a>=2 && a<8 && b>=1 && b<6 && !(a>=x && a<x+w && b>=y && b<y+h)));
        }
    }
    dmsh_vk_entry entry={.bind_count=2};
    dmsh_vk_bind bindings[2]={{.kind=DMSH_VK_KIND_CBUF},{.kind=DMSH_VK_KIND_TEX}};
    vka_shader shader={.e=&entry, .b=bindings};
    assert(exclusive_read_only(&shader));
    shader.own_mod=1; assert(!exclusive_read_only(&shader)); shader.own_mod=0;
    int unsafe[]={DMSH_VK_KIND_IMG,DMSH_VK_KIND_SBUF,DMSH_VK_KIND_GMEM_MAP,DMSH_VK_KIND_UNKNOWN};
    for (unsigned i=0;i<4;i++) {
        bindings[1].kind=unsafe[i];
        assert(!exclusive_read_only(&shader));
    }
}

static _Alignas(8) uint8_t bytes[4096];
static uint8_t *next;
static void begin(NVNcommandBuffer *c) {
    h_nvnCommandBufferInitialize(c, NULL);
    cmd_new_segment(CB(c), bytes, sizeof bytes);
    h_nvnCommandBufferBeginRecording(c);
    next = bytes;
}
static op_hdr *pop_record(NVNcommandBuffer *c) {
    op_hdr *h = (op_hdr *)next;
    assert(next < CB(c)->cur && h->size >= sizeof *h);
    next += h->size;
    assert(next <= CB(c)->cur);
    return h;
}
static const void *records[8];
static unsigned count;
static void collect(NVNcommandBuffer *c) {
    while (next < CB(c)->cur) {
        op_hdr *h = pop_record(c);
        if (h->op == OP_CALL) continue;
        assert(h->op == OP_BIND_STATE && count < 8);
        records[count++] = h + 1;
    }
}
static void width(vka_dstate *d, unsigned i, float expected) {
    unsigned gen = d->bind_gen;
    vka_state_op(d, OP_BIND_STATE, records[i]);
    assert(d->line_width == expected && d->bind_gen == gen+1);
}

static void widths(void) {
    V.wide_lines = V.provoking_last = 1;
    V.props.limits.lineWidthRange[0] = 1;
    V.props.limits.lineWidthRange[1] = 7;
    NVNcommandBuffer c;
    NVNcommandHandle handle = 0;
    begin(&c);
    h_nvnCommandBufferSetLineWidth(&c, 1);
    h_nvnCommandBufferSetLineWidth(&c, 3);
    h_nvnCommandBufferSetLineWidth(&c, 3);
    h_nvnCommandBufferSetLineWidth(&c, NAN);
    h_nvnCommandBufferSetLineWidth(&c, -1);
    collect(&c); assert(count == 2);
    h_nvnCommandBufferCopyCommands(&c, 1, &handle);
    h_nvnCommandBufferSetLineWidth(&c, 3);
    collect(&c); assert(count == 3);
    CB(&c)->recording = 0;
    CB(&c)->ctl_link = 1;
    h_nvnCommandBufferBeginRecording(&c);
    assert(!CB(&c)->ctl_link);
    h_nvnCommandBufferSetLineWidth(&c, 3);
    h_nvnCommandBufferSetLineWidth(&c, 20);
    h_nvnCommandBufferSetLineWidth(&c, 0.5f);
    collect(&c); assert(count == 6);
    static vka_dstate a, b;
    vka_dstate_reset(&a); vka_dstate_reset(&b);
    assert(a.line_width == 1);
    width(&a, 1, 3); width(&b, 4, 7);
    assert(a.line_width == 3);
    width(&a, 0, 1); width(&a, 2, 3);
    width(&b, 5, 1); width(&b, 3, 3);
    V.wide_lines = 0;
    width(&a, 4, 1); width(&b, 1, 1);
    p_bind_state last = {.kind = 7, .bytes = {1}}, first = {.kind = 7};
    assert(!(a.raster.flags & 2) && !(b.raster.flags & 2));
    vka_state_op(&a, OP_BIND_STATE, &last);
    assert((a.raster.flags & 2) && !(b.raster.flags & 2));
    vka_state_op(&a, OP_BIND_STATE, &first);
    assert(!(a.raster.flags & 2));
}
static vka_dstate d;
static void apply_rates(NVNcommandBuffer *c) {
    while (next < CB(c)->cur) {
        op_hdr *h = pop_record(c);
        assert(h->op == OP_BIND_STATE);
        vka_state_op(&d, h->op, h+1);
    }
}
static void rates(void) {
    NVNcommandBuffer *c = &command;
    NVNtexture *image = (NVNtexture *)&d;
    begin(c);
    static const uint8_t want[16] = {[6] = 0x01, [7] = 0x10, [8] = 0x11, [9] = 0x12, [10] = 0x21, [11] = 0x22};   // log2 width | log2 height << 4
    vka_dstate_reset(&d); assert(!nvn_coarse_rate(&d.shading));
    for (uint32_t r = 0; r < 16; r++) { h_nvnCommandBufferShadingRateImagePalette(c, 0, 1, &r); apply_rates(c); assert(nvn_coarse_rate(&d.shading) == want[r]); }
    uint32_t p[16] = {11, 6, 7, 8, 9, 10, 11, 5, 4, 3}, one = 8;
    h_nvnCommandBufferShadingRateImagePalette(c, 0, 10, p); apply_rates(c);
    assert(d.shading.pal.rate[0] == 0x5ba9876b && d.shading.pal.rate[1] == 0x55555534 && nvn_coarse_rate(&d.shading) == 0x22);
    h_nvnCommandBufferShadingRateImagePalette(c, 3, 1, &one); apply_rates(c); assert(nvn_coarse_rate(&d.shading) == 0x22);   // another viewport's
    h_nvnCommandBufferBindShadingRateImage(c, image, NULL); apply_rates(c); assert(!nvn_coarse_rate(&d.shading));
    h_nvnCommandBufferBindShadingRateImage(c, NULL, NULL); apply_rates(c); assert(nvn_coarse_rate(&d.shading) == 0x22);
    h_nvnCommandBufferSetShadingRatePaletteMode(c, 2); apply_rates(c); assert(!nvn_coarse_rate(&d.shading));
    h_nvnCommandBufferSetShadingRatePaletteMode(c, 1); apply_rates(c); assert(nvn_coarse_rate(&d.shading) == 0x22);
    h_nvnCommandBufferShadingRateImagePalette(c, 0, 0, p); apply_rates(c); assert(!nvn_coarse_rate(&d.shading));   // entries left out: one run per pixel
    h_nvnCommandBufferShadingRateImagePalette(c, 0, 1, p); apply_rates(c); h_nvnCommandBufferShadingRateImagePalette(c, 0, 0, NULL); apply_rates(c); assert(!nvn_coarse_rate(&d.shading));
    h_nvnCommandBufferShadingRateImagePalette(c, 16, 1, p); apply_rates(c); h_nvnCommandBufferShadingRateImagePalette(c, 0, 17, p); apply_rates(c); h_nvnCommandBufferShadingRateImagePalette(c, 0, -1, p); apply_rates(c);
    assert(refused == 3 && !d.shading.pal.on);
}

static void ranges(void) {
    static vka_dstate d;
    vka_dstate_reset(&d);
    NVNbufferRange live[2] = {{128, 16}, {256, (1ull << 32) + 32}};
    struct { op_hdr h; p_deferred_ranges r; } packet = {
        {OP_BIND_RANGES, .size = 56}, {.stage=7, .first=14, .n=2, .src=(uintptr_t)live}};
    p_deferred_ranges *r = &packet.r;
    d.ubo_dirty[7] = 1;
    d.bind_gen = UINT32_MAX;
    assert(vka_state_op(&d, OP_BIND_RANGES, r));
    assert(d.b.ubo[7][14].addr == 128 && d.b.ubo[7][15].size == 32);
    assert(d.ubo_dirty[7] == 0xc001 && d.bind_gen == UINT32_MAX);
    live[0].address = 512;
    uint64_t stamp = d.s_ssbo[7];
    r->storage = 1;
    assert(vka_state_op(&d, OP_BIND_RANGES, r));
    assert(d.b.ssbo[7][14].addr == 512 && d.b.ubo[7][14].addr == 128);
    assert(d.s_ssbo[7] != stamp && d.bind_gen == 0 && loads == 2);
    stamp = d.s_ssbo[7];
    failed = 1;
    live[0].address = 1024;
    assert(vka_state_op(&d, OP_BIND_RANGES, r));
    assert(errors == 1 && loads == 3 && d.b.ssbo[7][14].addr == 512);
    assert(d.s_ssbo[7] == stamp && d.bind_gen == 0);
    r->first = 15;
    assert(vka_state_op(&d, OP_BIND_RANGES, r));
    assert(errors == 2 && loads == 3 && d.bind_gen == 0);
    r->first = 14;
    r->src = 0;
    memcpy(r->range, live, sizeof live);
    assert(vka_state_op(&d, OP_BIND_RANGES, r));
    assert(d.b.ssbo[7][14].addr == 1024 && loads == 3 && d.bind_gen == 1);
}
static void handles(void) {
    use_pipe = 1;
    static vka_bstate s;
    const uint64_t values[] = {0xbad1000000000003ull, 0xbad2000000100007ull, 0xbad3000000000009ull};
    size_t page = getpagesize();
    uint8_t *mem = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(mem != MAP_FAILED && !pipe(fds));
    p_bind_handles b = {.n=3, .src=(uintptr_t)(mem + page - 12)};
    b.h[2] = 0xabc00000011ull;
    memcpy((void *)(uintptr_t)b.src, values, sizeof values);   // second handle straddles the page boundary
    for (int partial = 0; partial <= 1; partial++) {
        if (partial) assert(!mprotect(mem + page, page, PROT_NONE));
        uint64_t h[] = {0, 0, 19};
        s.tex_base = s.samp_base = 0;
        loads = 0; deferred_handles(&b, h, b.n, &s, OP_BIND_TEX);
        assert(h[0] == vka_direct_handle(3, 3) && h[1] == vka_direct_handle(0x100007, 0x100007));
        assert(h[2] == (partial ? 17 : vka_direct_handle(9, 9)) && loads == (partial ? 4 : 1));
        s.tex_base = 512;
        s.samp_base = 256;
        deferred_handles(&b, h, b.n, &s, OP_BIND_TEX);
        assert(h[0] == vka_direct_handle(3, 515) && h[1] == vka_direct_handle(0x100007, 0x10100207));
        assert(h[2] == (partial ? 17 : vka_direct_handle(9, 521)));
        deferred_handles(&b, h, b.n, &s, OP_BIND_IMG);
        assert(h[0] == vka_direct_handle(3, 515) && h[1] == vka_direct_handle(7, 519));
        b.first = NVN_SEPTEX_SLOT0;
        deferred_handles(&b, h, b.n, &s, OP_BIND_TEX);
        assert(h[1] == vka_direct_handle(7, 519));
        b.first = 0;
        assert(h[2] == (partial ? 17 : vka_direct_handle(9, 521)));
        b.stage = VKA_LOCAL_STAGE;
        deferred_handles(&b, h, b.n, &s, OP_BIND_IMG);
        assert(h[2] == (partial ? b.h[2] : vka_direct_handle(9, 521)));
        b.stage = 0;
    }
    uint64_t samplers[] = {1, (3ull << 20) | 13}, out[] = {1, 1};
    b.src = (uintptr_t)samplers;
    deferred_handles(&b, out, 2, &s, OP_BIND_SAMP);
    assert(!out[0] && out[1] == vka_direct_handle(3u << 20, 259u << 20));
    assert(!munmap(mem, 2 * page)); close(fds[0]); close(fds[1]);
}

static int changes;
static vka_dstate state;
static void apply(int op, const void *a) {
    uint64_t before = state.s_tex[0];
    vka_state_op(&state, op, a);
    changes += before != state.s_tex[0];
}
static void sampler(void) {
    vka_dstate_reset(&state);
    struct { op_hdr header; p_bind_handles b; } rec = {{OP_BIND_SAMP, .size = sizeof rec}, {.n=32, .first=96}};
    rec.b.h[31] = 17;
    apply(OP_BIND_SAMP, &rec.b);
    assert(changes == 1 && state.b.samp[0][127] == 17);
    rec.b.first = 0; rec.b.n = 33;
    apply(OP_BIND_SAMP, &rec.b); assert(changes == 1);
    rec.b.n = 2; rec.header.size = sizeof(op_hdr) + offsetof(p_bind_handles, h) + 8;
    apply(OP_BIND_SAMP, &rec.b); apply(OP_BIND_IMG, &rec.b); assert(changes == 1);
    rec.b.n = 1; rec.b.h[0] = 19;
    apply(OP_BIND_SAMP, &rec.b); assert(changes == 2 && state.b.samp[0][0] == 19);
    rec.b.first = INT_MAX; apply(OP_BIND_SAMP, &rec.b); assert(changes == 2);
    op_hdr empty = {OP_BIND_SAMP, .size = sizeof empty};
    apply(OP_BIND_SAMP, &empty + 1); assert(changes == 2);
}

static uint32_t words[16];
static int read_word(void *ctx, uint64_t a, void *out, size_t n) {
    assert(a >= 1024 && a + n <= 1024 + sizeof words && n == 4);
    memcpy(out, (char *)words + a - 1024, n);
    loads++;
    return 1;
}

static void uniform(void) {
    dmsh_vk_entry e = {.bind_count=1};
    dmsh_vk_bind b = {.kind=DMSH_VK_KIND_TEX_C2A, .reg=128, .off=0x168, .count=2, .flags=DMSH_VK_BF_SAMP_RAW,
                      .skind=DMSH_VK_KIND_SAMP_UBO, .sreg=7, .soff=32};
    vka_bstate s = {.samp_base=1024};
    s.ubo[1][7] = (vka_range){1024, sizeof words};
    s.tex[1][128] = vka_direct_handle(1u << 20 | 3, 3);
    s.tex[1][129] = vka_direct_handle(4u << 20 | 7, 7);
    vka_res out[2];
    words[8] = 5u << 20 | 2;
    words[10] = 7u << 20 | 42;
#define WALK assert(vka_walk(&s, 1, &e, &b, 0, 0, read_word, NULL, out, 2, NULL, NULL, 0) == 2)
    WALK;
    assert(out[0].tid == 3 && out[0].sid == 1027 && out[1].tid == 7 && out[1].sid == 1030 && loads == 1);
    vka_samp_raw = 0;
    WALK; assert(out[0].tid == 3 && !out[0].sid && !out[1].sid && loads == 1);
    b.flags = 0;
    WALK; assert(out[0].sid == 1029 && out[1].sid == 1031 && loads == 3);
    vka_samp_raw = 1; b.flags = DMSH_VK_BF_SAMP_RAW; b.kind = DMSH_VK_KIND_SAMP_UBO;
    b.reg = 7; b.off = 32; b.soff = 0x168;
    WALK; assert(out[0].sid == 1027 && out[1].sid == 1030 && loads == 4);
    b.soff = 0xffff; words[8] = 5u << 20;
    WALK; assert(!out[0].sid && !out[1].sid);
    words[8] |= 4095; WALK; assert(out[0].sid == 5119 && out[1].sid == 5119);
}

#undef WALK
