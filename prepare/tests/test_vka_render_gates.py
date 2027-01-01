"""Exercise reflected sampler words and descriptor selection on the host."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from tools.parts import take, whole

GFX = Path(__file__).resolve().parents[2] / 'runtime'
VK = GFX / 'vulkan'
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import dmsh_abi as abi
from vk_layout import classify
from spv_module import VK_COMBINED, VK_SAMPLED_IMAGE, VK_SAMPLER, VK_UNIFORM_TEXEL
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


def compile_fixture(directory, body, *sources):
    source = Path(directory) / 'fixture.c'
    exe = source.with_suffix('')
    source.write_text(body)
    subprocess.run(['cc', '-std=gnu11', '-Werror', '-fsanitize=address,undefined', *INCLUDES, '-I', VK,
                    '-I', GFX / 'nvn', '-I', GFX / 'gpu',
                    source, *sources, '-o', exe], check=True)
    return exe


def draw_source():
    """vka_draw.c without conservative_state, which needs the device's limits: no test here binds it"""
    draw = whole(VK / 'vka_draw.c')
    a = draw.index('static void conservative_state('); b = draw.index('\n}\n', a) + 3
    return draw[:a] + draw[b:]


class RenderGates(unittest.TestCase):
    def test_capture_separates_skipped_draws_and_dispatches(self):
        header = (VK / 'vka.h').read_text()
        draw = draw_source()
        ctl = (VK / 'vka_ctl.c').read_text()
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include "vulkan/vka_skipwarn.h"
#define VLOG(...) do { printf(__VA_ARGS__); putchar(10); } while (0)
#define VKA_BAD_MISSING 256u
#define VKA_BAD_STAYS (VKA_BAD_MISSING << 1)
#define COUNT_SKIP_AS(why, c) COUNT_SKIP_BASE(why)
"""
        code += header[header.index('enum { VKS_UNBOUND'):header.index('void vka_draw_stats(')]
        code += take('runtime/vulkan/vka_draw.c', 'g_draws vka_scene_px g_skip_kind vka_draw_skip_counts COUNT_SKIP COUNT_SKIP_BASE g_skip_dev SKIP_COUNT')
        code += 'int vka_layer_on(void) { return 1; }\n'
        code += r"""
#include "vulkan/vka_draw_skip.h"
#define rtl_update() ((void)0)
#define g_rtl_skips 0
#define rtl_counted_skip(...) ((void)0)
void graphics(int p, int wait, unsigned bad) {
    enum { skip_dispatch = 0 };
    if (bad) { DRAW_BAD(1, bad); return; }
    if (!p) DRAW_NO_PIPELINE(2, wait);
}
"""
        for name, start in [('compute', 'void vka_dispatch(')]:
            body = draw[draw.rindex(start):]
            code += f'void {name}(int p, int vka_pso_wait, unsigned bad) {{\n'
            for key in ('enum { skip_dispatch =', 'if (bad) { COUNT_SKIP(', 'if (!p) { COUNT_SKIP('):
                code += next(line for line in body.splitlines() if key in line) + '\n'
            code += '}\n'
        code += 'enum { NREC = 2 }; static vka_skip_counts g_reasons[NREC];\n'
        code += ctl[ctl.index('static void cap_skips('):ctl.index('static void cap_line(')]
        code += r"""
int main(void) {
    graphics(0, 0, 0);  // Outside the capture.
    assert(vka_draw_skip_counts(&g_reasons[1]) == 1);
    graphics(0, 1, 0);
    graphics(0, 1, 0);
    graphics(1, 0, 1);
    compute(1, 0, VKA_BAD_MISSING);
    compute(0, 0, 0);
    compute(1, 0, 0);
    assert(g_skipped == 6 && vka_draw_skip_counts(&g_reasons[0]) == 6);
    assert(g_skip_dev[VKS_PIPELINE] == 2 && g_skip_dev[VKS_SHADER] == 1 && g_skip_dev[VKS_MISSING] == 0);
    cap_skips(127);
    assert(vka_draw_skip_counts(&g_reasons[1]) == 6);
    cap_skips(128);  // No new skips after wrapping the history ring.
}
"""
        with tempfile.TemporaryDirectory() as t:
            lines = subprocess.check_output([compile_fixture(t, code)], text=True).splitlines()
        self.assertEqual(lines, ['ctl: skips frame 127 draw refused-shader=1 compiling=2',
                                 'ctl: skips frame 127 dispatch missing-shader=1 no-pipeline=1'])

    @staticmethod
    def state_fixture():
        draw = draw_source()
        header = (VK / 'vka.h').read_text()
        code = r"""
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <stdatomic.h>
#include "gpu/nvn_obj.h"
#include "vulkan/vka_bind.h"
#define VRED_ONCE(...) assert(0)
#define VKA_ENV(key, def) (def)
typedef struct { float x, y, width, height, minDepth, maxDepth; } VkViewport;
static int lower;
static int vka_origin_ll(void) { return lower; }
"""
        code += next(l for l in header.splitlines() if l.endswith('} vka_raster_state;')) + '\n'
        code += header[header.index('typedef struct {\n    vka_bstate b;'):header.index('void vka_dstate_reset(')]
        code += 'static void conservative_state(vka_raster_state *s, int kind, const uint8_t *bytes) { assert(0); }\n'
        code += take('runtime/vulkan/vka_draw.c', 'vka_dstate_reset LH_GATHER g_stamp vka_stamp')
        return code, draw

    def test_exclusive_scissor_coverage(self):
        code = r"""
#include <assert.h>
#include <stdint.h>
#include "gpu/nvn_obj.h"
#include "gpu/dmsh_abi_vk.h"
typedef struct { struct { int x,y; } offset; struct { unsigned width,height; } extent; } VkRect2D;
typedef struct { const dmsh_vk_entry *e; const dmsh_vk_bind *b; int own_mod, memu, multi_vp; } vka_shader;
#include "vulkan/vka_draw_clip.h"
int main(void) {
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
    vka_shader shader={&entry,bindings,0,0};
    assert(exclusive_read_only(&shader));
    shader.own_mod=1; assert(!exclusive_read_only(&shader)); shader.own_mod=0;
    int unsafe[]={DMSH_VK_KIND_IMG,DMSH_VK_KIND_SBUF,DMSH_VK_KIND_GMEM_MAP,DMSH_VK_KIND_UNKNOWN};
    for (unsigned i=0;i<4;i++) {
        bindings[1].kind=unsafe[i];
        assert(!exclusive_read_only(&shader));
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_line_width_recording_and_queue_state(self):
        code, draw = self.state_fixture()
        hle = whole(GFX / 'nvn/hle_nvn.c')
        # Exercise the Android branches with only the command allocator stubbed out.
        code += r"""
static struct {
    int wide_lines, provoking_last, representative;
    struct { struct { float lineWidthRange[2]; } limits; } props;
} V = {1, 1, 0, {{{1, 7}}}};
"""
        code += draw[draw.index('int vka_state_op('):draw.index('    case OP_SET_TEX_POOL:')]
        code += draw[draw.index('    case OP_BIND_STATE:'):draw.index('    case OP_BIND_VATTR:')]
        code += '    }\n    return 1;\n}\n'
        code += r"""
#define __ANDROID__ 1
#define NVN(name, ret, ...) static ret name(__VA_ARGS__)
#define LOG(...) assert(0)
typedef struct { int recording; float line_width; uint8_t ctl_link; } fixture_cmd;
static fixture_cmd recorder;
#define cmd_t fixture_cmd
#define CB(c) (&recorder)
static p_bind_state records[8];
static unsigned count;
static uint8_t *new_bind_state(NVNcommandBuffer *c, int kind, size_t size) {
    assert(size == sizeof(float) && count < 8);
    records[count].kind = kind;
    return records[count++].bytes;
}
static uint8_t call[16];
#define cmd_alloc(o, n) (call)
#define put_hdr(p, op, n) assert((op) == OP_CALL && (n) == 16)
"""
        for name in ['BeginRecording', 'CopyCommands', 'SetLineWidth']:
            a = hle.index('NVN(nvnCommandBuffer' + name + ',')
            code += hle[a:hle.index('\n}', a) + 2] + '\n'
        code += r"""
static void replay(vka_dstate *d, unsigned i, float expected) {
    unsigned gen = d->bind_gen;
    vka_state_op(d, OP_BIND_STATE, records+i);
    assert(d->line_width == expected && d->bind_gen == gen+1);
}
int main(void) {
    NVNcommandBuffer c;
    NVNcommandHandle handle = 0;
    nvnCommandBufferBeginRecording(&c);
    nvnCommandBufferSetLineWidth(&c, 1);
    nvnCommandBufferSetLineWidth(&c, 3);
    nvnCommandBufferSetLineWidth(&c, 3);
    nvnCommandBufferSetLineWidth(&c, NAN);
    nvnCommandBufferSetLineWidth(&c, -1);
    assert(count == 2);
    nvnCommandBufferCopyCommands(&c, 1, &handle);
    nvnCommandBufferSetLineWidth(&c, 3);
    assert(count == 3);
    recorder.recording = 0;
    recorder.ctl_link = 1;
    nvnCommandBufferBeginRecording(&c);
    assert(!recorder.ctl_link);
    nvnCommandBufferSetLineWidth(&c, 3);
    nvnCommandBufferSetLineWidth(&c, 20);
    nvnCommandBufferSetLineWidth(&c, 0.5f);
    assert(count == 6);
    static vka_dstate a, b;
    vka_dstate_reset(&a); vka_dstate_reset(&b);
    assert(a.line_width == 1);
    replay(&a, 1, 3); replay(&b, 4, 7);
    assert(a.line_width == 3);
    replay(&a, 0, 1); replay(&a, 2, 3);
    replay(&b, 5, 1); replay(&b, 3, 3);
    V.wide_lines = 0;
    replay(&a, 4, 1); replay(&b, 1, 1);
    p_bind_state last = {.kind = 7, .bytes = {1}}, first = {.kind = 7};
    assert(!(a.raster.flags & 2) && !(b.raster.flags & 2));
    vka_state_op(&a, OP_BIND_STATE, &last);
    assert((a.raster.flags & 2) && !(b.raster.flags & 2));
    vka_state_op(&a, OP_BIND_STATE, &first);
    assert(!(a.raster.flags & 2));
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_coarse_shading_rate(self):
        code, draw = self.state_fixture()
        hle = whole(GFX / 'nvn/hle_nvn.c')
        code += """
static struct { int wide_lines, provoking_last, representative; struct { struct { float lineWidthRange[2]; } limits; } props; } V;
"""
        code += draw[draw.index('int vka_state_op('):draw.index('    case OP_SET_TEX_POOL:')]
        code += draw[draw.index('    case OP_BIND_STATE:'):draw.index('    case OP_BIND_VATTR:')]
        code += """    }
    return 1;
}
#define NVN_NOPROTO(name, ret, ...) static ret name(__VA_ARGS__)
static int refused; static vka_dstate d;
#define ONCE_LOG(...) (refused++)
static void bind_state(NVNcommandBuffer *c, int kind, const void *st, size_t n) {
    p_bind_state r = {.kind = kind}; memcpy(r.bytes, st, n); vka_state_op(&d, OP_BIND_STATE, &r);
}
"""
        a = hle.index('NVN_NOPROTO(nvnCommandBufferShadingRateImagePalette'); code += hle[a:hle.index('NVN_NOPROTO(nvnCommandBufferSetRepresentativeFragmentTest', a)]
        code += """
int main(void) {
    NVNcommandBuffer *c = NULL; NVNtexture *image = (NVNtexture *)&d;
    static const uint8_t want[16] = {[6] = 0x01, [7] = 0x10, [8] = 0x11, [9] = 0x12, [10] = 0x21, [11] = 0x22};   // log2 width | log2 height << 4
    vka_dstate_reset(&d); assert(!nvn_coarse_rate(&d.shading));
    for (uint32_t r = 0; r < 16; r++) { nvnCommandBufferShadingRateImagePalette(c, 0, 1, &r); assert(nvn_coarse_rate(&d.shading) == want[r]); }
    uint32_t p[16] = {11, 6, 7, 8, 9, 10, 11, 5, 4, 3}, one = 8;
    nvnCommandBufferShadingRateImagePalette(c, 0, 10, p);
    assert(d.shading.pal.rate[0] == 0x5ba9876b && d.shading.pal.rate[1] == 0x55555534 && nvn_coarse_rate(&d.shading) == 0x22);
    nvnCommandBufferShadingRateImagePalette(c, 3, 1, &one); assert(nvn_coarse_rate(&d.shading) == 0x22);   // another viewport's
    nvnCommandBufferBindShadingRateImage(c, image, NULL); assert(!nvn_coarse_rate(&d.shading));
    nvnCommandBufferBindShadingRateImage(c, NULL, NULL); assert(nvn_coarse_rate(&d.shading) == 0x22);
    nvnCommandBufferSetShadingRatePaletteMode(c, 2); assert(!nvn_coarse_rate(&d.shading));
    nvnCommandBufferSetShadingRatePaletteMode(c, 1); assert(nvn_coarse_rate(&d.shading) == 0x22);
    nvnCommandBufferShadingRateImagePalette(c, 0, 0, p); assert(!nvn_coarse_rate(&d.shading));   // entries left out: one run per pixel
    nvnCommandBufferShadingRateImagePalette(c, 0, 1, p); nvnCommandBufferShadingRateImagePalette(c, 0, 0, NULL); assert(!nvn_coarse_rate(&d.shading));
    nvnCommandBufferShadingRateImagePalette(c, 16, 1, p); nvnCommandBufferShadingRateImagePalette(c, 0, 17, p); nvnCommandBufferShadingRateImagePalette(c, 0, -1, p);
    assert(refused == 3 && !d.shading.pal.on);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_viewport_zero_survives_unrelated_ranges(self):
        code, draw = self.state_fixture()
        # Keep the state reset and the production viewport case. Other bindings need the GPU.
        code += draw[draw.index('int vka_state_op('):draw.index('    case OP_SET_TEX_POOL:')]
        code += draw[draw.index('    case OP_VIEWPORTS:'):draw.index('    case OP_DEPTH_RANGE:')]
        code += '    }\n    return 1;\n}\n'
        start = draw.index('static uint32_t vp_swizzle(')
        code += draw[start:draw.index('\n', draw.index('VkViewport draw_viewport(', start)) + 1]
        code += r"""
// The attachmentless branch in rp_begin still needs an area for shader side effects.
#define VLOG(...) (void)0
#define VKA_NSTAGE 8
#undef VKA_ENV
#define VKA_ENV(name, value) idle_skip
typedef struct { int gs_fx; } vka_shader;
static int idle_skip, counting;
static int vka_oq_counting(void) { return counting; }
static struct { int n[VKA_NSTAGE], pool[VKA_NSTAGE]; vka_res r[VKA_NSTAGE][2]; } g_wk;
""" + take('runtime/vulkan/vka_draw.c', 'draw_writes draw_idle') + r"""
static vka_shader *const *sh;
static int no_targets(const vka_dstate *d, unsigned width, unsigned height) {
    uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = UINT32_MAX;
    if (0) {}
""" + draw[draw.index('    else if (w == UINT32_MAX) {   // no attachment'):draw.index('    R.full_w = w; R.full_h = h;')] + r"""
    return w == width && h == height && layers == 1;
}
static int failures;
static void check(const vka_dstate *d, const char *label, int explicit_zero) {
    VkViewport v = draw_viewport(d, 640, 480);
    int x = explicit_zero ? 12 : 0, w = explicit_zero ? 80 : 640;
    int y = explicit_zero ? 16 : 0, h = explicit_zero ? 40 : 480;
    int ll = explicit_zero ? !lower : lower;   // slot zero recorded with the opposite origin
    if ((int)(d->vp_mask & 1u) != explicit_zero || v.x != x || v.y != (ll ? y : y+h) ||
        v.width != w || v.height != (ll ? h : -h) || v.minDepth != 0 || v.maxDepth != 1) {
        fprintf(stderr, "%s lower=%d mask=%u xywh=%g,%g,%g,%g\n",
                label, lower, d->vp_mask, v.x, v.y, v.width, v.height);
        failures++;
    }
}
// A draw without a target is left out only when nothing at all can observe it
static void idle_draws(void) {
    static vka_shader vs, fs; vka_shader *const both[VKA_NSTAGE] = {&vs, &fs}; sh = both;
    vka_dstate d; vka_dstate_reset(&d); d.vp_mask = 1; d.vp[0][2] = d.vp[0][3] = 6144;
    g_wk.n[1] = 1; g_wk.r[1][0].what = VKA_R_TEX;
    assert(no_targets(&d, 6144, 6144) == 1);                     // the switch is off
    idle_skip = 1; assert(no_targets(&d, 0, 0) == -1);
    counting = 1; assert(no_targets(&d, 6144, 6144) == 1); counting = 0;
    d.tf_on = 1; assert(no_targets(&d, 6144, 6144) == 1); d.tf_on = 0;
    g_wk.pool[0] = 1; assert(no_targets(&d, 6144, 6144) == 1); g_wk.pool[0] = 0;
    g_wk.n[0] = -1; assert(no_targets(&d, 6144, 6144) == 1); g_wk.n[0] = 0;
    g_wk.r[1][0].what = VKA_R_IMG; assert(no_targets(&d, 6144, 6144) == 1); g_wk.r[1][0].what = VKA_R_TEX;
    g_wk.r[1][0].flags = DMSH_VK_BF_RW; assert(no_targets(&d, 6144, 6144) == 1); g_wk.r[1][0].flags = 0;
    assert(no_targets(&d, 0, 0) == -1);
    idle_skip = 0;
}
int main(void) {
    idle_draws();
    for (lower = 0; lower <= 1; lower++) {
        vka_dstate d;
        p_viewports other = {.first=1, .n=1, .v={{2,3,4,5}}}, zero = {.n=1, .v={{12,16,80,40}}};
        other.origin = 1 + (lower ? NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT : NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT);
        zero.origin = 1 + (lower ? NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT : NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT);
        vka_dstate_reset(&d);
        check(&d, "reset", 0);
        vka_state_op(&d, OP_VIEWPORTS, &other);
        check(&d, "slot one only", 0);
        d.rast_discard = 1;
        assert(no_targets(&d, 1, 1));
        d.rast_discard = 0;
        assert(d.vp_origin[1] == other.origin && !memcmp(d.vp[1], other.v[0], sizeof d.vp[1]));
        vka_state_op(&d, OP_VIEWPORTS, &zero);
        check(&d, "explicit zero", 1);
        vka_state_op(&d, OP_VIEWPORTS, &other);
        check(&d, "explicit zero then one", 1);
        assert(no_targets(&d, 80, 40));
        vka_dstate_reset(&d);
        zero.n = 0;   // accepted by the command recorder
        vka_state_op(&d, OP_VIEWPORTS, &zero);
        check(&d, "empty range", 0);
        assert(!d.vp_mask);
        other.first = 15;
        vka_state_op(&d, OP_VIEWPORTS, &other);
        assert(d.vp_origin[15] == other.origin && !memcmp(d.vp[15], other.v[0], sizeof d.vp[15]));
        check(&d, "last slot", 0);
        assert(d.vp_mask == 0x8000);
        zero.n = 2;
        memcpy(zero.v[1], other.v[0], sizeof d.vp[1]);
        vka_state_op(&d, OP_VIEWPORTS, &zero);
        assert(d.vp_origin[1] == zero.origin && !memcmp(d.vp[1], other.v[0], sizeof d.vp[1]));
        check(&d, "two slots", 1);
        assert(d.vp_mask == 0x8003);
    }
    return failures != 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_query_draw_paths_and_failure_reports(self):
        c = (GFX / 'guest/crash.c').read_text()

        def block(text, start, end):
            pos = text.index(start)
            return text[pos:text.index(end, pos)]

        code = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <unistd.h>
#include <stdio.h>
#include <signal.h>
#include "vulkan/vka_rcgpu.h"
typedef struct {unsigned buf; uint64_t off;} vka_span;
typedef struct {uint32_t arg[5];} VkDrawIndexedIndirectCommand;
enum {NHREC=16};
static struct {unsigned rc_gpu,rc_slot,rc_inv;} S={1,12,0};
static struct {int query_draw_count;} V={1};
static struct {unsigned buf;} G={123};
static int g_cb=1,g_rcg_on,allow=1,opened,closed,scratch;
static int vka_rp_is_open(void){return 1;}
static void rcg_rec(int on){if(on) opened++;else closed++;}
static int vka_scratch(int n,int a,vka_span *args){assert(n==20&&a==4);scratch++;args->buf=99;return allow;}
static uint64_t vka_done(void){return 8176;}
static uint64_t vka_fence_queued(void){return 8180;}
void vka_rcg_pass_end(void);
'''
        code += take('runtime/vulkan/vka_exec.c', 'RC_DIRECT g_rc_paths')
        code += take('runtime/vulkan/vka_exec.c', 'vka_rcg_draw vka_rcg_pass_end')
        code += block(c, 'static void (*_Atomic g_gpu_dump)', 'static uint64_t watch_now_ns')
        code += take('runtime/vulkan/vka_exec.c', 'g_wait_mode g_last_visibility g_visibility record_visibility gpu_field visibility_dump vka_visibility_setup')
        code += r'''
static int mesh[] = {0, 1, 0};
static void handler(int sig){ (void)sig; crash_gpu_dump(); }
int main(void){
 crash_gpu_dump();vka_visibility_setup(2);
 vka_span args={0};
 for(unsigned i=0;i<sizeof(mesh)/sizeof(*mesh);i++){
    S.rc_slot=i;
    vka_span a=vka_rcg_draw(1,mesh[i]?NULL:&args);
    assert(a.buf==G.buf&&a.off==4*i&&!g_rcg_on);
 }
 assert(g_rc_paths==3&&opened==0&&closed==0&&scratch==2);
 S.rc_inv=1;assert(!vka_rcg_draw(1,NULL).buf&&g_rcg_on);
 S.rc_inv=0;assert(!vka_rcg_draw(0,NULL).buf&&g_rcg_on);
 assert(vka_rcg_draw(1,NULL).buf&&!g_rcg_on&&closed==1&&opened==1);
 allow=0;assert(!vka_rcg_draw(1,&args).buf&&g_rcg_on);
 V.query_draw_count=0;assert(!vka_rcg_draw(1,NULL).buf&&g_rcg_on);
 vka_rcg_pass_end();assert(opened==closed&&g_rc_paths==7);
 S.rc_gpu=0;assert(!vka_rcg_draw(1,&args).buf&&!g_rcg_on);
 for (uint64_t i=1; i<=2000000; i++) record_visibility(i, 1, RC_DIRECT);
 record_visibility(8161,999,7);record_visibility(8177,289,RC_DIRECT);
 assert(atomic_load(&g_visibility[8177%NHREC])==((8177ULL<<19)|(289<<3)|RC_DIRECT));
 record_visibility(8177,1,RC_MESH|RC_PRED);
 assert(atomic_load(&g_visibility[8177%NHREC])==((8177ULL<<19)|(290<<3)|7));
 record_visibility(8177,65535,0);
 assert(atomic_load(&g_visibility[8177%NHREC])==((8177ULL<<19)|(65535<<3)|7));
 signal(SIGUSR1,handler);raise(SIGUSR1);
 atomic_store(&g_last_visibility,0);
 crash_gpu_dump();
 return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            result = subprocess.run([compile_fixture(tmp, code)], capture_output=True, text=True, check=True)
        self.assertEqual(result.stdout, '')
        prefix = '[dm] [vk] GPU state TU_OQ_WFI=2 done=8176 queued=8180 last_recorded='
        self.assertEqual(result.stderr.splitlines(), [
            prefix + '8177 count_direct=1 count_mesh=1 predicate=1',
            prefix + '0 count_direct=0 count_mesh=0 predicate=0',
        ])

    def test_mesh_producer_before_indirect_copy(self):
        draw = whole(VK / 'vka_draw.c')
        checks = take('runtime/vulkan/vka_draw.c', 'memu_hoistable memu_writeless')
        decide = draw[draw.index('        if (bars > 0 &&'):draw.index('        if (!MB.live)')]
        prepared = draw[draw.index('        MB.writes |='):draw.index('        E->indexed =', draw.index('        MB.writes |='))]
        code = r"""
#include <assert.h>
#include "gpu/dmsh_abi_vk.h"
typedef struct { dmsh_vk_entry *e; dmsh_vk_bind *b; } vka_shader;
static struct { int writes; } MB;
""" + checks + r"""
static int add(vka_shader *ts, vka_shader *ms, int bars, int cond, int ok) {
    int res = ms != 0;
""" + decide + r"""
    if (!ok) return 1;
""" + prepared + r"""
    return 1;
}
int main(void) {
    dmsh_vk_entry e = {.bind_count = 1};
    dmsh_vk_bind src = {.kind = DMSH_VK_KIND_SBUF, .flags = DMSH_VK_BF_RW}, dst = {.kind = DMSH_VK_KIND_SBUF};
    vka_shader wr = {&e, &src}, rd = {&e, &dst};
    for (int i = 0; i < 3; i++) {
        MB.writes = 0;
        assert(add(i == 1 ? &wr : 0, i == 0 ? &wr : &rd, 0, 0, 1) == 1);
        assert(add(0, &rd, 0, 0, 1) == 1);
        int count = 0, early = add(0, &rd, 1, 0, 1);
        int copied = early ? count : -1;   // A single batch copies every indirect argument before its compute work.
        if (i < 2) count = 3;               // The first task or mesh shader writes the count.
        if (!early) copied = count;         // A new batch sees that write.
        assert(copied == count && early == (i == 2));
    }
    src.kind = DMSH_VK_KIND_IMG_UBO;
    assert(add(0, &wr, 1, 0, 1) == 0);
    assert(add(0, &wr, 0, 1, 1) == -1 && !MB.writes);
    assert(add(&wr, &rd, 0, 0, 0) == 1 && !MB.writes);
    assert(add(0, &rd, 1, 1, 1) == 1);
    assert(add(&wr, &rd, 0, 0, 1) == 1 && MB.writes);
    assert(add(0, &wr, 0, 1, 1) == -1);
    assert(add(0, &rd, 1, 0, 1) == 0);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_graphics_writer_before_mesh_across_pass_split(self):
        src = whole(VK / 'vka_draw.c')
        barrier = take('runtime/vulkan/vka_draw.c', 'vka_rp_game_barrier')
        mesh = take('runtime/vulkan/vka_draw.c', 'memu_drop_after_barrier vka_memu_bar_met')
        writer = src[src.index('    if (!R.swrite && draw_writes'):src.index('    d->b.samples = R.samples;')]
        code = r"""
#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_memu_order.h"
static struct { int on, swrite, block_mask, bar_pending, df; } R;
static struct { int memu; } V = {1};
static struct { vka_memu_order o; uint16_t bar[3]; int bars; } MB;
static int g_bar_in, g_bar_kept;
static uint64_t vka_memu_n_dropped;
static struct { int nbk; } g_zs;
#define VKA_ENV(name, value) (value)
#define g_zlog_pass 0
#define zlog_room() 0
#define VLOG(...) ((void)0)
#define draw_writes(sh, d) writes
#define vka_ind_writer() ((void)0)
""" + barrier + mesh + r"""
static void draw(int writes) {
""" + writer + r"""
}
int main(void) {
    int records[3];
    for (int split = 0; split <= 1; ++split) for (int writes = 0; writes <= 1; ++writes) {
        // The scan already crossed one kept barrier. Two calls share a record.
        MB = (typeof(MB)){.bar = {0, 1, 2}};
        vka_memu_order_add(&MB.o, records);
        vka_memu_order_add(&MB.o, records + 1);
        vka_memu_order_add(&MB.o, records + 1);
        int count = 0, early = count;
        R = (typeof(R)){.on = 1};
        assert(vka_memu_order_take(&MB.o, records) == 0);
        vka_memu_bar_met(vka_rp_game_barrier(0), R.on, 0);
        R = (typeof(R)){.on = 1};
        draw(writes);
        if (writes) count = 3;
        if (split) R = (typeof(R)){.on = 1};  // a first texture upload ends the pass
        draw(0);
        assert(vka_memu_order_take(&MB.o, records + 1) == 1);
        vka_memu_bar_met(vka_rp_game_barrier(0), R.on, 0);
        int hit = vka_memu_order_take(&MB.o, records + 1) >= 0;
        int seen = hit ? early : count;
        fprintf(stderr, "split=%d writes=%d prepared=%d read=%d expected=%d\n", split, writes, hit, seen, count);
        if (seen != count || hit == writes) return 1;
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)


    def test_mesh_look_ahead_stops_at_a_barrier_after_a_writer(self):
        stops = take('runtime/vulkan/vka_exec.c', 'MEMU_STOP_BARRIER')
        walk = take('runtime/vulkan/vka_exec.c', 'memu_walk')
        writer = take('runtime/vulkan/vka_draw.c', 'memu_stores vka_memu_writer')
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "vulkan/vka_memu_order.h"
enum { VKA_NSTAGE = 8, NVN_PRIM_MESH = 99, DMSH_VK_BF_RW = 1 };
enum { DMSH_VK_KIND_SBUF, DMSH_VK_KIND_SBUF_UBO, DMSH_VK_KIND_IMG, DMSH_VK_KIND_IMG_UBO, DMSH_VK_KIND_GMEM_LOG, DMSH_VK_KIND_TEX };
enum { OP_END, OP_JUMP, OP_CALL, OP_BARRIER, OP_RENDER_COND, OP_SET_RT, OP_CLEAR_DS, OP_DRAW, OP_DRAW_IDX, OP_TESS_INNER, OP_TESS_OUTER, OP_BIND_PROGRAM };
enum { MEMU_BEGIN, MEMU_ADD, MEMU_SETUP, MEMU_TASK, MEMU_DIST, MEMU_MESH, MEMU_END };
typedef struct { uint32_t op, size; } op_hdr;
typedef struct { int prim, pad; } p_draw;
typedef struct { int mode, pad; } p_render_cond;
typedef struct { int n, pad; } p_set_rt;
typedef struct { int kind, flags; } bind;
typedef struct { unsigned bind_count; } ent;
typedef struct { const ent *e; const bind *b; int8_t stores; int gs_fx; } vka_shader;
typedef struct { vka_shader *sh[VKA_NSTAGE]; } prog_t;
typedef struct { const prog_t *bst[VKA_NSTAGE]; int rast_discard, b; } vka_dstate;
#define vka_draw_words(b, dw, di) ((void)(b))
static struct { vka_dstate d; } S;
static vka_dstate g_memu_st;
static int g_nxret, g_memu_take, g_memu_short, added;
static const uint8_t *g_xret[17];
static uint64_t g_memu_stop[32];
static int memu_cross(void) { return 1; }
static int memu_ccross(void) { return 1; }
static int memu_same_rt(const void *a) { (void)a; return 0; }
static int memu_allowed(uint32_t op) { return op != OP_SET_RT; }
static int memu_stop_kind(uint32_t op) { (void)op; return 0; }
static void vka_memu_occ_clear(const void *a, uint32_t n) { (void)a; (void)n; }
static int vka_memu_batch_cap(void) { return 128; }
static int vka_memu_batch(int ph, const vka_dstate *d, const p_draw *w, const uint8_t *p, int i, int bars, int cond) { (void)d; (void)w; (void)p; (void)i; (void)bars; (void)cond; if (ph == MEMU_ADD) added++; return 1; }
static const p_draw *draw_rec(const void *a, uint32_t n, p_draw *t) { (void)n; memcpy(t, a, sizeof *t); return t; }
static void vka_state_op(vka_dstate *d, uint32_t op, const void *a) { if (op == OP_BIND_PROGRAM) memcpy(&d->bst[1], a, 8); }
static int resolve(const prog_t *p, int st, vka_shader **out, unsigned *bad) { (void)bad; *out = p ? p->sh[st] : 0; return 1; }
""" + writer + stops + walk + r"""
typedef struct { op_hdr h; uint64_t a; } rec;
#define PROG(p) {{OP_BIND_PROGRAM, .size = 16}, (uint64_t)(uintptr_t)(p)}
#define DRAW(prim) {{OP_DRAW, .size = 16}, (prim)}
#define BAR {{OP_BARRIER, .size = 16}, 0}
#define COND(m) {{OP_RENDER_COND, .size = 16}, (m)}
#define STOP {{OP_SET_RT, .size = 16}, 0}
static int scan(const rec *r) { added = 0; return g_memu_take = memu_walk((const uint8_t *)r, MEMU_ADD); }
int main(void) {
    static const ent one = {1};
    static const bind rw = {DMSH_VK_KIND_SBUF, DMSH_VK_BF_RW}, ro = {DMSH_VK_KIND_SBUF, 0};
    static vka_shader ws = {&one, &rw}, rs = {&one, &ro}, ms = {&one, &ro};
    static prog_t w = {{[1] = &ws, [7] = &ms}}, r = {{[1] = &rs, [7] = &ms}};
    rec mesh_writes[] = {PROG(&w), DRAW(99), DRAW(99), BAR, PROG(&r), DRAW(99), STOP};
    assert(scan(mesh_writes) == 2 && g_memu_stop[MEMU_STOP_WBAR] == 1 && !g_memu_short);   // the third would be dropped
    assert(memu_walk((const uint8_t *)mesh_writes, MEMU_MESH) == 2);                       // the later walks take the same draws
    rec plain_writes[] = {PROG(&r), DRAW(99), PROG(&w), DRAW(0), BAR, PROG(&r), DRAW(99), STOP};
    assert(scan(plain_writes) == 1);
    rec reads[] = {PROG(&r), DRAW(99), DRAW(0), BAR, DRAW(99), BAR, PROG(&w), DRAW(99), STOP};
    assert(scan(reads) == 3);                                                              // a writer behind the barriers stops nothing
    rec skipped[] = {PROG(&w), COND(3), DRAW(0), COND(2), PROG(&r), DRAW(99), BAR, DRAW(99), STOP};
    assert(scan(skipped) == 2);                                                            // a draw known to be skipped writes nothing
    S.d.rast_discard = 1;
    assert(scan(mesh_writes) == 3);                                                        // no pixel shader runs
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_deferred_ranges(self):
        code, draw = self.state_fixture()
        code += r"""
#include <pthread.h>
#undef VRED_ONCE
#define VRED_ONCE(...) (errors++)
static int errors, failed, reads;
static void load_hook(void) {}
#define late_host(...) ((void)0)   // DM_VK_LATE_WRITE
static int plat_load64(uint64_t *dst, const uint64_t *src, uint64_t n) {
    reads++;
    memcpy(dst, src, failed ? 8 : 8 * n);
    return failed;
}
static int plat_mem_read(uint64_t addr, void *dst, size_t n) { return -1; }
"""
        code += take('runtime/vulkan/vka_draw.c', 'load_once vka_read_accel vka_read_ranges bind_deferred_ranges')
        code += draw[draw.index('int vka_state_op('):draw.index('    case OP_SET_TEX_POOL:')]
        code += draw[draw.index('    case OP_BIND_RANGES:'):draw.index('    case OP_PATCH_SIZE:')]
        code += r"""
    }
    return 1;
}
int main(void) {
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
    assert(d.s_ssbo[7] != stamp && d.bind_gen == 0 && reads == 2);
    stamp = d.s_ssbo[7];
    failed = 1;
    live[0].address = 1024;
    assert(vka_state_op(&d, OP_BIND_RANGES, r));
    assert(errors == 1 && reads == 3 && d.b.ssbo[7][14].addr == 512);
    assert(d.s_ssbo[7] == stamp && d.bind_gen == 0);
    r->first = 15;
    assert(vka_state_op(&d, OP_BIND_RANGES, r));
    assert(errors == 2 && reads == 3 && d.bind_gen == 0);
    r->first = 14;
    r->src = 0;
    memcpy(r->range, live, sizeof live);
    assert(vka_state_op(&d, OP_BIND_RANGES, r));
    assert(d.b.ssbo[7][14].addr == 1024 && reads == 3 && d.bind_gen == 1);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_deferred_handles(self):
        fn = take('runtime/vulkan/vka_draw.c', 'deferred_word deferred_handles')
        code = r"""
#include <assert.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "gpu/nvn_obj.h"
#include "vulkan/vka_bind.h"
static int fds[2], reads;
#include <pthread.h>
#define late_host(...) ((void)0)   // DM_VK_LATE_WRITE
static int plat_load64(uint64_t *out, const uint64_t *src, uint64_t n) { (void)out, (void)src, (void)n; return -1; }   // (t_memload.c tests it)
static void load_hook(void) {}
static pthread_once_t load_once = PTHREAD_ONCE_INIT;
static int plat_mem_read(uint64_t addr, void *dst, size_t n) {
    reads++;
    ssize_t got = write(fds[1], (const void *)(uintptr_t)addr, n);
    if (got > 0) assert(read(fds[0], dst, got) == got);
    return got == (ssize_t)n ? 0 : -1;
}
""" + fn + r"""
int main(void) {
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
        reads = 0; deferred_handles(&b, h, b.n, &s, OP_BIND_TEX);
        assert(h[0] == vka_direct_handle(3, 3) && h[1] == vka_direct_handle(0x100007, 0x100007));
        assert(h[2] == (partial ? 17 : vka_direct_handle(9, 9)) && reads == (partial ? 4 : 1));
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
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_inline_sampler_extent(self):
        draw = draw_source()
        cases = draw[draw.index('    case OP_BIND_SAMP: case OP_BIND_IMG:'):draw.index('    case OP_STENCIL:')]
        code = r"""
#include <assert.h>
#include <limits.h>
#include <string.h>
#include "gpu/nvn_obj.h"
#include "vulkan/vka_bind.h"
static struct { vka_bstate b; } state;
static int changes;
#define handles_changed(...) (++changes)
#define deferred_handles(...) assert(0)
static void apply(int op, const void *a) {
    typeof(state) *d = &state;
    switch (op) {
""" + cases + r"""
    }
}
int main(void) {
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
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code)], check=True)

    def test_saved_fragment_pools(self):
        draw = draw_source()
        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include "gpu/nvn_obj.h"
#include "vulkan/vka_bind.h"
typedef struct { uint64_t key; } vka_shader;
typedef struct { uint8_t flags, on, quarters, policy; } vka_raster_state;
typedef struct {
    vka_bstate b; uint64_t s_tex[8], s_ssbo[8]; ds_st ds; uint32_t st_vmask[2], st_wmask[2], st_ref[2];
    poly_st poly; p_poly_offset po; int depth_clamp; vka_raster_state raster; uint32_t exclusive_on; p_exclusive exclusive[16]; p_depth_bounds dbnd; color_st color;
    float alpha_ref, line_width; ms_st ms; chmask_st chmask; uint32_t sample_mask; shading_st shading;
} vka_dstate;
#define DM_GAME_MESH_PREPASS_CUT {{0, 0, 0, 1}}
#define VLOGQ(...) ((void)0)
uint64_t vka_frame(void) { return 4; }
static vka_shader *vka_shader_remap(vka_shader *s, uint64_t map) { return s; }
static void draw_body(vka_dstate *, const p_set_rt *, int, const p_scissor *, int, const p_draw *, const p_draw_idx *);
"""
        code += take('runtime/vulkan/vka_draw.c', 'prepass_colour stage_bindings')
        code += take('runtime/vulkan/vka_draw.c', 'prepass_snap g_pps g_pps_seq g_fs_sub g_sub_drawn g_pp_side prepass_note prepass_find')
        code += take('runtime/vulkan/vka_draw.c', 'prepass_draw')
        code += r"""
static void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc,
                      const p_draw *dw, const p_draw_idx *di) {
    assert(d->line_width == 3.0f && d->raster.flags == 2 && d->sample_mask == 5 && d->shading.image == 7);
    assert(d->exclusive_on && d->exclusive[0].x == 0x70001 && d->exclusive[0].y == 0x50002);
    for (int st = 1; st <= 7; st += 6) {
        const vka_bstate *s = &stage_bindings(d, st)->b;
        dmsh_vk_entry e = {.bind_count=1};
        dmsh_vk_bind b = {.kind=DMSH_VK_KIND_TEX, .skind=DMSH_VK_KIND_SAMP_TEX};
        vka_res r;
        assert(vka_walk(s, st, &e, &b, 0, 0, NULL, NULL, &r, 1, NULL, NULL, 0) == 1);
        assert(r.tid == (st == 1 ? 257 : 1027) && r.sid == (st == 1 ? 514 : 2052));
    }
    g_sub_drawn = 1;
}
int main(void) {
    vka_dstate d = {0}; vka_shader fs = {1}; p_draw draw = {.ind=8};
    d.b.tex_base = 256; d.b.samp_base = 512;
    d.b.tex[1][0] = vka_direct_handle(1 | (2u << 20), 0);
    d.line_width = 3.0f; d.raster.flags = 2;
    d.exclusive_on = 1; d.exclusive[0] = (p_exclusive){0, 0x70001, 0x50002};
    d.sample_mask = 5; d.shading.image = 7;
    prepass_note(&d, 0, 8, &fs); d.shading.image = 0;
    d.sample_mask = 10;
    d.exclusive_on = 0; d.exclusive[0] = (p_exclusive){0};
    d.line_width = 1.0f; d.raster.flags = 0;
    d.b.tex_base = 1024; d.b.samp_base = 2048;
    d.b.tex[1][0] = d.b.tex[7][0] = vka_direct_handle(3 | (4u << 20), 0);
    assert(prepass_draw(&d, NULL, 0, NULL, 0, &draw, 0));
    assert(d.line_width == 1.0f && !d.raster.flags && !d.exclusive_on && !d.exclusive[0].x);
    assert(d.sample_mask == 10);
    assert(!prepass_colour && d.b.tex_base == 1024 && d.b.samp_base == 2048);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([compile_fixture(tmp, code, VK / 'vka_bind.c')], check=True)

    def test_uniform_sampler_word(self):
        def record(desc, bank, handle):
            r = dict(name=f'fp_t_cb{bank}_{handle:08X}', desc=desc, count=2, id=1, binding=0, dim=None)
            return classify('ps', r, {}, None)
        bank, handle = 2 | 11 << 16, 2 << 28 | 8 << 14 | 0x5a
        combined = record(VK_COMBINED, bank, handle)
        separate = record(VK_SAMPLER, bank, handle)
        self.assertEqual(record(VK_SAMPLER, 2 | (abi.PUSH_BANK + 1) << 16, handle)['reg'], abi.PUSH_BANK - 3)
        self.assertEqual((combined['kind'], combined['reg'], combined['off']), (abi.KIND_TEX_C2A, 128, 0x168))
        self.assertEqual(separate['soff'], 0x168)
        self.assertEqual((combined['skind'], combined['sreg'], combined['soff'], combined['flags']),
                         (abi.KIND_SAMP_UBO, 7, 32, 16))
        self.assertEqual((separate['kind'], separate['reg'], separate['off'], separate['flags']),
                         (abi.KIND_SAMP_UBO, 7, 32, 16))
        buffer = [classify('vs', dict(name=n, desc=VK_UNIFORM_TEXEL, count=1, id=1, binding=0, dim=None), {}, None) for n in ('vp_tb_cb7_2A', f'vp_tb_cb{3 << 16 | 4}_10570004', 'vp_tb_cb2_8')]
        self.assertEqual([(e['kind'], e['reg'], e['off']) for e in buffer[:2]], [(abi.KIND_TEX_UBO, 4, 0xa8), (abi.KIND_TEX_UBO, 1, 16)])   # buffer textures whose handle the game keeps
        self.assertEqual(buffer[2]['kind'], abi.KIND_TBUF)
        for desc, b, h in [(VK_SAMPLED_IMAGE, bank, handle), (VK_COMBINED, 2, handle),
                           (VK_COMBINED, 2 | 18 << 16, handle), (VK_COMBINED, bank, handle ^ 3 << 28)]:
            self.assertEqual(record(desc, b, h)['flags'], 0)
        with tempfile.TemporaryDirectory() as tmp:
            exe = compile_fixture(tmp, r"""
#include <assert.h>
#include <string.h>
#include "vulkan/vka_bind.h"
static uint32_t words[16];
static unsigned reads;
static int read_word(void *ctx, uint64_t a, void *out, size_t n) {
    assert(a >= 1024 && a + n <= 1024 + sizeof words && n == 4);
    memcpy(out, (char *)words + a - 1024, n);
    reads++;
    return 1;
}
int main(void) {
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
    assert(out[0].tid == 3 && out[0].sid == 1027 && out[1].tid == 7 && out[1].sid == 1030 && reads == 1);
    vka_samp_raw = 0;
    WALK; assert(out[0].tid == 3 && !out[0].sid && !out[1].sid && reads == 1);
    b.flags = 0;
    WALK; assert(out[0].sid == 1029 && out[1].sid == 1031 && reads == 3);
    vka_samp_raw = 1; b.flags = DMSH_VK_BF_SAMP_RAW; b.kind = DMSH_VK_KIND_SAMP_UBO;
    b.reg = 7; b.off = 32; b.soff = 0x168;
    WALK; assert(out[0].sid == 1027 && out[1].sid == 1030 && reads == 4);
    b.soff = 0xffff; words[8] = 5u << 20;
    WALK; assert(!out[0].sid && !out[1].sid);
    words[8] |= 4095; WALK; assert(out[0].sid == 5119 && out[1].sid == 5119);
}
""", VK / 'vka_bind.c')
            subprocess.run([exe], check=True)


if __name__ == '__main__':
    unittest.main()
