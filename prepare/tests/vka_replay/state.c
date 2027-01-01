#include "fixture.h"
static int errors, refused;
#undef VRED_ONCE
#define VRED_ONCE(...) ((void)++errors)
#include "vulkan/vka_draw.c"
#include "hle_nvn_parts.h"
#undef ONCE_LOG
#define ONCE_LOG(...) ((void)++refused)
#include "hle_nvncmd.c"
#include "state_host.inc"

uint64_t dm_nvn_frame_count(void) { return 0; }
static NVNcommandBuffer command;
static struct { op_hdr header; p_bind_handles bind; } record;

static void record_handles(NVNtextureHandle *handles) {
    h_nvnCommandBufferInitialize(&command, NULL);
    cmd_new_segment(CB(&command), (void *)&record, sizeof record);
    h_nvnCommandBufferBeginRecording(&command);
    CB(&command)->tex_base = 16;
    CB(&command)->samp_base = 8;
    deferred_address = (uintptr_t)handles;
    h_nvnCommandBufferBindTexturesDeferred(&command, 1, 0, 2, handles);
}
static void replay(int base, int texture, int sampler) {
    static vka_dstate d;
    const int st = 1;
    dmsh_vk_entry entry = {.bind_count = 1};
    dmsh_vk_bind bind = {.kind = DMSH_VK_KIND_TEX, .skind = DMSH_VK_KIND_SAMP_TEX};
    vka_res out;
    d.inited = 1;
    d.b.tex_base = base;
    d.b.samp_base = base / 2;
    d.b.tex[st][2] = 91;
    vka_state_op(&d, record.header.op, &record.bind);
    assert(d.b.tex[st][1] == 0 && d.b.tex[st][2] == 91);
    assert(vka_walk(&d.b, st, &entry, &bind, 0, 0, NULL, NULL, &out, 1, NULL, NULL, 0) == 1);
    assert(out.what == VKA_R_TEX && out.tid == texture + base);
    assert(out.sid == (sampler ? sampler + base / 2 : 0));
}

#include "programs.inc"
#include "gates.inc"

int main(int argc, char **argv) {
    if (argc > 1) {
        if (!strcmp(argv[1], "vertex")) return vertex();
        if (!strcmp(argv[1], "programs")) programs();
        else if (!strcmp(argv[1], "invalid")) invalid_stage();
        else if (!strcmp(argv[1], "scissor")) scissor();
        else if (!strcmp(argv[1], "widths")) widths();
        else if (!strcmp(argv[1], "rates")) rates();
        else if (!strcmp(argv[1], "ranges")) ranges();
        else if (!strcmp(argv[1], "handles")) handles();
        else if (!strcmp(argv[1], "sampler")) sampler();
        else if (!strcmp(argv[1], "uniform")) uniform();
        else abort();
        return 0;
    }
    NVNtextureHandle handles[] = {1 | (2u << 20), 9};
    record_handles(handles);
    assert(record.header.op == OP_BIND_TEX);
    assert(record.header.size == sizeof(op_hdr) + offsetof(p_bind_handles, h) + sizeof handles);
    assert(record.bind.defer && record.bind.src == (uintptr_t)handles);
    assert(record.bind.n == 2 && record.bind.first == 0);
    uint64_t saved = record.bind.h[0];
    handles[0] = (7ull << 32) | (5u << 20) | 3;
    handles[1] = 0;
    replay(64, 3, 5);
    handles[0] = 17;
    replay(128, 17, 0);
    handles[0] = (9u << 20) | 11;
    replay(0, 11, 9);
    assert(record.bind.h[0] == saved);

    handles[0] = 0;
    record_handles(handles);
    assert(!record.bind.h[0]);
    handles[0] = (6u << 20) | 14;
    replay(32, 14, 6);
    return 0;
}
