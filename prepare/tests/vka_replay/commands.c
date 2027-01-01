#include "fixture.h"
#include "hle_nvn_parts.h"
#include "hle_nvnstate.c"
static int refuse;
#define malloc(n) (refuse ? NULL : malloc(n))
#include "hle_nvncmd.c"
#undef malloc

_Atomic int g_integer_clears, g_control_records;
uint64_t dm_nvn_frame_count(void) { return 0; }
static uint8_t *dirty;
static size_t prepared_bytes, src_row;
static int uploads, prepares;
void mtl_tex_cpu_written(const tex_t *t) { abort(); }
void mtl_tex_write_region(const tex_t *t, unsigned level, unsigned layer, const NVNcopyRegion *r,
                          const uint8_t *src, size_t row, size_t img) {
    src_row = row;
    uploads++;
}
static _Alignas(8) uint8_t guest[64], fresh[128], ctl[48], more[272];
static int prepared, commands, controls;
static size_t grant;
static void *writes[8];
static size_t sizes[8];
void dm_guest_write_prepare(void *p, size_t n) {
    if (!g_control_records) { dirty = p; prepared_bytes = n; prepares++; return; }
    assert(prepared < 8);
    for (size_t i = 0; i < n; ++i) assert(((uint8_t *)p)[i] == 0xee);
    writes[prepared] = p;
    sizes[prepared++] = n;
}
// Linear writes use the pool pitch independently of the caller's row pitch. Compare the entire
// backing store so writes into row padding, neighboring texels or either guard are visible.
static void linear(void) {
    const struct { int flags, stride, pitch; } cases[] = {
        {NVN_TEXTURE_FLAGS_LINEAR, 96, 96}, {NVN_TEXTURE_FLAGS_LINEAR, 0, 64},
        {NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET, 256, 256}, {NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET, 0, 128},
    };
    uint8_t mem[2048], want[sizeof mem], src[5 * 36];
    for (size_t i = 0; i < sizeof src; i++) src[i] = (uint8_t)(i + 1);
    const NVNcopyRegion full = {0, 0, 0, 9, 5, 1}, part = {2, 1, 0, 3, 3, 1};
    const NVNcopyRegion invalid[] = {{-1, 0, 0, 1, 1, 1}, {8, 0, 0, 2, 1, 1}, {0, 4, 0, 1, 2, 1}, {0, 0, 1, 1, 1, 1}};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pool_t pool = {.mem = mem, .size = sizeof mem, .flags = NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED};
        NVNtexture texture = {0};
        tex_t *t = (tex_t *)&texture;
        t->pool = &pool; t->off = 256; t->mem = mem + t->off;
        t->d = (nvn_texdesc){.target = NVN_TEXTURE_TARGET_2D, .format = NVN_FORMAT_RGBA8, .flags = cases[i].flags,
                             .width = 9, .height = 5, .depth = 1, .levels = 1, .stride = cases[i].stride};
        nvn_tex_layout(&t->d, &t->L);
        int pitch = cases[i].pitch;
        assert(5 * pitch == t->L.size);
        memset(mem, 0xcd, sizeof mem); memcpy(want, mem, sizeof mem);
        for (int y = 0; y < 5; y++) memcpy(want + t->off + y * pitch, src + y * 36, 36);
        h_nvnTextureWriteTexels(&texture, NULL, &full, src);
        assert(dirty == t->mem && prepared_bytes == 4*pitch+36 && uploads == 1 && src_row == 36);
        assert(0 == memcmp(mem, want, sizeof mem));

        memcpy(mem, want, sizeof mem);
        for (int y = 0; y < 3; y++) memcpy(want + t->off + (y + 1) * pitch + 8, src + y * 20, 12);
        h_nvnTextureWriteTexelsStrided(&texture, NULL, &part, src, 20, 0);
        assert(dirty == t->mem + pitch + 8 && prepared_bytes == 2*pitch+12 && uploads == 2 && src_row == 20);
        assert(0 == memcmp(mem, want, sizeof mem));

        memset(mem, 0xcd, sizeof mem); memcpy(want, mem, sizeof mem);
        for (unsigned k = 0; k < sizeof invalid / sizeof invalid[0]; k++)
            h_nvnTextureWriteTexels(&texture, NULL, &invalid[k], src);
        assert(0 == memcmp(mem, want, sizeof mem));
        h_nvnTextureWriteTexelsStrided(&texture, NULL, &part, src, 8, 0);
        h_nvnTextureWriteTexelsStrided(&texture, NULL, &part, src, -1, 0);
        pool.size = t->off + 4*pitch+35;
        h_nvnTextureWriteTexels(&texture, NULL, &full, src);
        pool.size = sizeof mem;
        // A virtual address may be inaccessible. Use an observable stand-in for the reserved range.
        pool.flags = NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
        h_nvnTextureWriteTexels(&texture, NULL, &full, src);
        assert(0 == memcmp(mem, want, sizeof mem));
        assert(uploads == 2 && prepares == 2);
        uploads = prepares = 0;
    }
}
static void mirror(void) {
    refuse = 1;
    uint8_t src[64], dst[64];
    tex_t t = {.mem=src, .d={.target=NVN_TEXTURE_TARGET_2D, .format=NVN_FORMAT_RGBA8, .width=4, .height=4, .levels=1}};
    tex_t d = t; d.mem = dst;
    NVNcopyRegion r = {.width=4, .height=4, .depth=1};
    assert(nvn_tex_mirror_t2t(&t, 0, 0, &r, &d, 0, 0, &r) == -1);
}
static void refill(NVNcommandBuffer *c, NVNcommandBufferMemoryEvent event, size_t n, void *data) {
    assert(data == &prepared);
    if (event == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY) {
        assert(n == 32);
        commands++;
        cmd_new_segment(CB(c), fresh, sizeof fresh);
    } else {
        assert(event == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_CONTROL_MEMORY && n == 256);
        controls++;
        if (grant) h_nvnCommandBufferAddControlMemory(c, more, grant);
    }
}
static void check_usage(NVNcommandBuffer *c, size_t used, size_t size) {
    assert(h_nvnCommandBufferGetControlMemorySize(c) == size);
    assert(h_nvnCommandBufferGetControlMemoryUsed(c) == used);
    assert(h_nvnCommandBufferGetControlMemoryFree(c) == size - used);
}
static int control(void) {
    NVNcommandBuffer obj, *c = &obj;
    uint32_t values[] = {0, 1, 0x100, 0x102, 255, UINT32_MAX};
    pool_t pool = {.mem = guest};
    assert(h_nvnCommandBufferInitialize(c, NULL));
    h_nvnCommandBufferSetMemoryCallback(c, refill);
    h_nvnCommandBufferSetMemoryCallbackData(c, &prepared);
    h_nvnCommandBufferBeginRecording(c);
    h_nvnCommandBufferSetShaderScratchMemory(c, NULL, 0, 8);
    h_nvnCommandBufferSetComputeWorkloadPriority(c, 1);
    check_usage(c, 0, 0);
    assert(!controls && !prepared);
    g_control_records = 1;
    g_cs.on = 1;
    cs_op(OP_CLEAR_COLOR_UI, 32);
    cs_op(OP_COUNT_, 64);
    assert(g_cs.op_b[OP_CLEAR_COLOR_UI] == 32 && g_cs.op_n[OP_CLEAR_COLOR_UI] == 1);
    grant = 256;
    for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) {
        int ce = !!(uint8_t)values[i], te = !!(uint8_t)values[j];
        memset(guest, 0xaa, sizeof guest);
        hostseg_release((uintptr_t)guest, (uintptr_t)(guest + sizeof guest));
        memset(fresh, 0xaa, sizeof fresh);
        memset(ctl, 0xee, sizeof ctl);
        memset(more, 0xee, sizeof more);
        prepared = commands = controls = 0;
        assert(h_nvnCommandBufferInitialize(c, NULL));
        h_nvnCommandBufferSetMemoryCallback(c, refill);
        h_nvnCommandBufferSetMemoryCallbackData(c, &prepared);
        h_nvnCommandBufferSetControlMemoryCallbackEnabled(c, !te);
        h_nvnCommandBufferSetCommandMemoryCallbackEnabled(c, !ce);
        h_nvnCommandBufferSetControlMemoryCallbackEnabled(c, values[j]);
        h_nvnCommandBufferSetCommandMemoryCallbackEnabled(c, values[i]);
        cmd_new_segment(CB(c), guest, 32);
        h_nvnCommandBufferAddControlMemory(c, ctl, 32);
        h_nvnCommandBufferBeginRecording(c);
        uint8_t *first = cmd_alloc(CB(c), 16);
        assert(first == guest && !prepared);
        put_hdr(first, OP_PATCH_SIZE, 16);
        h_nvnCommandBufferSetShaderScratchMemory(c, (NVNmemoryPool *)&pool, 41, 0x100000013ULL);
        assert(prepared == 1 && writes[0] == ctl && sizes[0] == 16);
        assert(ctl[0] == 17 && ctl[1] == 0xee && ctl[2] == 0xee && ctl[3] == 0xee);
        uint8_t *dest;
        uint32_t word;
        memcpy(&word, ctl + 4, 4);
        memcpy(&dest, ctl + 8, 8);
        assert(word == 19 && dest == guest + 41 && !controls);
        check_usage(c, 16, 32);
        assert(h_nvnCommandBufferGetCommandMemoryUsed(c) == 16);
        uint8_t *second = cmd_alloc(CB(c), 16);
        put_hdr(second, OP_PATCH_SIZE, 16);
        assert(commands == ce && !controls);
        assert(ce ? second == fresh : g_nhostseg && second == g_hostseg[g_nhostseg - 1].mem);
        memset(second + 16, 0xaa, 16);
        op_hdr jump;
        memcpy(&jump, guest + 16, 8);
        memcpy(&dest, guest + 24, 8);
        assert(jump.op == OP_JUMP && jump.size == 16 && dest == second && guest[32] == 0xaa);
        h_nvnCommandBufferSetComputeWorkloadPriority(c, 0xfedc0123);
        assert(controls == te && commands == ce && ctl[32] == 0xee);
        if (te) {
            assert(prepared == 3 && writes[1] == ctl + 16 && sizes[1] == 16);
            assert(ctl[16] == 4 && ctl[23] == 0xee);
            memcpy(&dest, ctl + 24, 8);
            assert(dest == more);
        } else assert(prepared == 2 && more[0] == 0xee);
        uint8_t *p = te ? more : ctl + 16;
        assert(writes[prepared - 1] == p && sizes[prepared - 1] == 8);
        memcpy(&word, p + 4, 4);
        assert(p[0] == 107 && p[1] == 0xee && p[3] == 0xee && word == 0xfedc0123);
        h_nvnCommandBufferSetComputeWorkloadPriority(c, 9);
        check_usage(c, te ? 16 : 32, te ? 256 : 32);
        if (!te) {
            h_nvnCommandBufferSetComputeWorkloadPriority(c, 4);
            assert(prepared == 3 && !controls && ctl[32] == 0xee);
        }
        assert(h_nvnCommandBufferEndRecording(c) == (NVNcommandHandle)guest);
        assert(second[16] == OP_END && second[24] == 0xaa);
        h_nvnCommandBufferBeginRecording(c);
        check_usage(c, te ? 16 : 32, te ? 256 : 32);
        h_nvnCommandBufferAddControlMemory(c, ctl, 32);
        assert(more[16] == 0xee);
        check_usage(c, 0, 32);
    }
    for (grant = 0; grant <= 32; grant++) {
        assert(h_nvnCommandBufferInitialize(c, NULL));
        prepared = controls = 0;
        memset(more, 0xee, sizeof more);
        h_nvnCommandBufferSetMemoryCallback(c, refill);
        h_nvnCommandBufferSetMemoryCallbackData(c, &prepared);
        h_nvnCommandBufferBeginRecording(c);
        h_nvnCommandBufferSetShaderScratchMemory(c, NULL, 123, 0);
        assert(controls == 1 && prepared == (grant == 32));
        check_usage(c, grant == 32 ? 16 : 0, grant);
        if (grant == 32) {
            assert(more[0] == 17);
            for (int k = 4; k < 16; k++) assert(!more[k]);
        }
        for (int k = prepared * 16; k < sizeof more; k++) assert(more[k] == 0xee);
    }
    return 0;
}
static void check(int enabled, int sign, const void *values) {
    g_integer_clears = enabled;
    NVNcommandBuffer c;
    _Alignas(8) uint8_t bytes[128];
    memset(bytes, 0xa5, sizeof bytes);
    h_nvnCommandBufferInitialize(&c, NULL);
    cmd_new_segment(CB(&c), bytes, sizeof bytes);
    h_nvnCommandBufferBeginRecording(&c);
    clear_integer(&c, 3, values, 5, sign);
    p_clear_color_exact cmd;
    op_hdr hdr;
    memcpy(&hdr, bytes, sizeof hdr);
    memcpy(&cmd, bytes + sizeof hdr, sizeof cmd);
    unsigned recorded = hdr.op, used = hdr.size;
    assert(cmd.base.index == 3 && cmd.base.mask == 5 && used == 32);
    assert(recorded == (enabled ? (sign ? OP_CLEAR_COLOR_I : OP_CLEAR_COLOR_UI) : OP_CLEAR_COLOR));
    if (enabled) assert(!memcmp(cmd.base.rgba, values, 16));
    for (int i = 0; i < 4; i++) {
        float f = sign ? (float)((const int *)values)[i] : (float)((const uint32_t *)values)[i];
        if (!enabled) assert(cmd.base.rgba[i] == f);
        assert(cmd.words[i] == 0xa5a5a5a5);
    }
}
static int integer(void) {
    const uint32_t exact[] = {0, 16777215, 16777218, 0xff000000};
    const int negative[] = {INT32_MIN, -16777216, -1, 0};
    for (int on = 0; on <= 1; on++) {
        check(on, 0, exact);
        check(on, 1, negative);
        for (int i = 0; i < 4; i++) {
            uint32_t u[4] = {0};
            int s[4] = {0};
            u[i] = i % 2 ? UINT32_MAX : 16777217;
            s[i] = i % 2 ? INT32_MAX : -16777217;
            check(on, 0, u);
            check(on, 1, s);
        }
    }
    return 0;
}

static void local_handles(void) {
    NVNcommandBuffer c;
    _Alignas(8) uint8_t bytes[256];
    h_nvnCommandBufferInitialize(&c, NULL);
    cmd_new_segment(CB(&c), bytes, sizeof bytes);
    h_nvnCommandBufferBeginRecording(&c);
    CB(&c)->tex_base = (1u << 20);
    CB(&c)->samp_base = (4u << 12);
    const uint32_t local = 7 | (2u << 20);
    uint64_t handle = (1ull << 32) | local;
    p_bind_handles *record = bind_handles(&c, OP_BIND_TEX, 1, 0, 1, &handle);
    assert(record->stage == (1 | VKA_LOCAL_STAGE) && record->h[0] == vka_direct_handle(local, local + (1u << 20)));
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "linear")) linear();
    else if (!strcmp(argv[1], "mirror")) mirror();
    else if (!strcmp(argv[1], "control")) return control();
    else if (!strcmp(argv[1], "clear")) return integer();
    else if (!strcmp(argv[1], "handles")) local_handles();
    else abort();
}
