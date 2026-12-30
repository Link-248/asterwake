"""Build synthetic patch pipelines through the replay's state and pipeline builders."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

DM = Path(__file__).resolve().parents[2]
VK = DM / 'runtime/vulkan'


def section(text, first, end):
    start = text.index(first)
    return text[start:text.index(end, start)]


class PatchPipelines(unittest.TestCase):
    def test_patch_state(self):
        draw = whole(VK / 'vka_draw.c')
        pso = whole(VK / 'vka_pso.c')
        hle = whole(DM / 'runtime/nvn/hle_nvn.c')
        # The fixture supplies shader modules and device capabilities. The actual
        # builders choose stages, fill Vulkan create infos and key the libraries.
        source = r'''
#include <assert.h>
#include <vulkan/vulkan_core.h>
#include "gpu/nvn_capture.h"
#include "vulkan/vka_bind.h"
#include "vulkan/vka_shlib.h"
#include "vulkan/vka_pwlist.h"
#include "vulkan/vka_partid.h"
#include "vulkan/vka_libsahead.h"
#include <stdatomic.h>
#define ONCE_LOGQ(...) ((void)0)
uint32_t vka_vs_base; int vka_free_parts;
#define crash_ids(sh, id) ((void)(sh), (void)(id))
typedef struct { uint64_t key; dmsh_vk_entry *e; vka_shlib *lib; int own_mod, memu, memu_id; const dmsh_vk_bind *b; uint64_t chash; } vka_shader;
typedef struct { VkPipelineLayout layout; VkDescriptorSetLayout set0; uint64_t id; } vka_layout;
static struct { int shading_rate, wide_lines, tess, depth_bounds, depth_clamp, provoking_last, clip_ctl, discard_rect, sample_pos, sample_shading, sample_mask_dyn, conservative, cons_under, cons_lines, representative, patch_restart, driver_id, raw_pages, paired_fs; VkPhysicalDeviceProperties props; } V;
static int enabled = 1, nvn2, warnings;
#define VKA_ENV(name, def) ((!strcmp(name, "DM_VK_PRE_LAYOUT") || !strcmp(name, "DM_VK_PSO_JOIN")) ? (def) : (assert(!strcmp(name, "DM_VK_TESS") && (def) == 1), enabled))
enum { A_COMBINED = 8 };
static unsigned g_pre_adapt;
#define vka_layout_of(...) 0
#define layout_pad(...) 0
#define pad_units(...) 0
#define vs_units(...) 0
#define VRED_ONCE(...) do { static int seen; if (!seen++) warnings++; } while (0)
#define vka_nvn2() nvn2
#define vka_shader_module(s, variant) ((VkShaderModule)(s))
#define vka_shader_module_id(m) ((uint64_t)(uintptr_t)(m))
#define vka_shader_same(k, h) ((void)0)
#define pstate_free(p) free(p)
#define vka_shader_pin(...) ((void)0)
#define vka_tf_shader(...) 0
#define vka_tf_module(...) VK_NULL_HANDLE
#define vka_shader_vin_module(...) VK_NULL_HANDLE
#define vka_shader_gs_module(...) VK_NULL_HANDLE
#define vka_shader_gs_link_module(...) VK_NULL_HANDLE
#define vka_shader_multi_vp(...) 0
#define vka_shader_fout_module(...) VK_NULL_HANDLE
#define vka_shader_spec_module(...) VK_NULL_HANDLE
#define vka_shader_tex_range(...) (-1)
#define vka_shader_tex_module(...) VK_NULL_HANDLE
#define vka_shader_pfb_pick(m, ...) (m)
#define vka_shader_sg_pin(...) 0
#define vka_memu_fragment_slot(...) 0
#define vka_cons_quarters(q) 0
static int controls[33];
#define default_control(vs, tes, cp) ((VkShaderModule)&controls[cp])
#define vka_classic_rp() 0
#define vka_rp_compat(...) VK_NULL_HANDLE
#define VKA_FS_RETYPE VKA_PW_FS_VARIANT_MAX
#define NVN(name, ret, ...) static ret name(__VA_ARGS__)
#define CB(c) (c)
#define cs_op(op, size) ((void)0)
static uint8_t *cmd_alloc(NVNcommandBuffer *c, size_t size) {
    assert(size <= sizeof *c);
    return (uint8_t *)c;
}
'''
        source += section(hle, 'static void put_hdr(', '\n') + '\n'
        source += take('runtime/nvn/hle_nvn.c', 'rec REC')
        source += take('runtime/nvn/hle_nvn.c', 'new_bind_state bind_state')
        source += '#define __ANDROID__ 1\n'
        source += take('runtime/nvn/hle_nvn.c', 'nvnCommandBufferSetSampleMask')
        source += next(l for l in (VK / 'vka.h').read_text().splitlines() if l.endswith('} vka_raster_state;')) + '\n'
        source += section((VK / 'vka.h').read_text(), 'typedef struct {\n    vka_bstate b;', 'void vka_dstate_reset(')
        source += 'static void conservative_state(vka_raster_state *s, int kind, const uint8_t *bytes) { assert(0); }\n'
        source += take('runtime/vulkan/vka_draw.c', 'vka_dstate_reset LH_GATHER g_stamp vka_stamp')
        source += section(draw, 'int vka_state_op(', '    case OP_SET_TEX_POOL:')
        source += section(draw, '    case OP_BIND_STATE:', '    case OP_BIND_VATTR:')
        source += '    } return 1; }\n'
        source += 'static uint32_t multisample(vka_gkey *out, const vka_dstate *d) { vka_gkey k = *out;\n'
        source += section(draw, '    k.raster_flags = d->raster.flags |', '    if (d->color.logic_op !=')
        source += '    *out = k; return mask_state; }\n'
        source += section(hle, 'NVN(nvnCommandBufferSetPatchSize,', '\n') + '\n'
        source += 'static void replay(vka_dstate *d, const void *a, unsigned op) { switch (op) {\n'
        source += section(draw, 'case OP_PATCH_SIZE:', '\n') + '\ndefault: assert(0); } }\n'
        source += section((VK / 'vka.h').read_text(), 'typedef struct { uint16_t variant, id_slot;', 'int vka_shader_tex_ok')
        source += take('runtime/vulkan/vka_draw.c', 'topology topo_class key_topology')
        source += take('runtime/vulkan/vka_draw.c', 'patch_draw_ok')
        source += take('runtime/vulkan/vka_pso.c', 'stage_bit')
        source += take('runtime/vulkan/vka_pso.c', 'pstate')
        source += take('runtime/vulkan/vka_pso.c', 'vkf_int_class fout_masks representative_supported conservative_supported pre_layout_on part_layout_of t_known pstate_fill_parts pstate_fill')
        source += take('runtime/vulkan/vka_pso.c', 'L_VI vikey prekey fskey fokey prefskey')
        source += take('runtime/vulkan/vka_pso.c', 'dyn_part dyn_of')
        source += 'int pt_paired(vka_shader *const sh[VKA_NSTAGE]);\n' + take('runtime/vulkan/vka_pso.c', 'gpl_parts gpl_keys LATE_TIME g_late PT_STARTS')
        source += take('runtime/vulkan/vka_pso.c', 'pt_paired pt_module_id pt_id pt_pre_id pt_name pt_pick')
        source += r'''
typedef struct { int cs; vka_shader *sh[VKA_NSTAGE]; vka_gkey k; vka_layout lay; } as_job;
#define gpl_on() 1
#define gpl_ready(g) 0
static int store = 1;
#define parts_on() store
static uint64_t prepared;
static int parts_load(pstate *p, const vka_gkey *k, gpl_parts *g, int frame) {
    assert(!frame && p->generated == (VkShaderModule)&controls[k->patch_cp] && g->npre == 4);
    return store && pt_name(p, k, g, 0) == prepared;
}
'''
        source += take('runtime/vulkan/vka_pso.c', 'parts_ready')
        source += 'static fokey output_key(const pstate *P, const vka_gkey *k) {\n'
        source += section(pso, 'fokey key; memset(', '        VkGraphicsPipelineCreateInfo ci =')
        source += '    return key; }\n'
        source += r'''
static int apply(vka_dstate *d, NVNcommandBuffer *c) {
    op_hdr h;
    memcpy(&h, c, sizeof h);
    if (!h.size) return 0;
    uint8_t *payload = (uint8_t *)c + sizeof h;
    assert(h.op == OP_BIND_STATE && h.size == 16);
    assert(cap_rec_fields(h.op, payload, h.size, NULL, NULL));
    assert(!cap_rec_fields(h.op, payload, 8, NULL, NULL));
    uint32_t gen = d->bind_gen;
    vka_state_op(d, h.op, payload);
    assert(d->bind_gen == gen + 1);
    return 1;
}
static void masks(vka_shader **sh, vka_layout *layout) {
    vka_dstate a, b;
    vka_dstate_reset(&a);
    vka_dstate_reset(&b);
    vka_gkey full = {.samples=4};
    multisample(&full, &b);
    pstate p;
    assert(pstate_fill(&p, sh, layout, &full) && !p.ms.pSampleMask);
    unsigned lost=0, mismatches=0, cases=0;
    for (int n=2; n<=16; n*=2) {
        unsigned all=(1u<<n)-1;
        for (unsigned m=0; m<=all; m++) {
            NVNcommandBuffer c={0};
            nvnCommandBufferSetSampleMask(&c, (int)(0xffff0000u|m));
            lost += !apply(&a, &c);
            vka_gkey k = {.samples=n};
            multisample(&k, &a);
            assert(pstate_fill(&p, sh, layout, &k));
            const VkPipelineMultisampleStateCreateInfo *ms=p.ci.pMultisampleState;
            assert(ms && ms->rasterizationSamples == n);
            unsigned covered=ms->pSampleMask ? *ms->pSampleMask & all : all;
            mismatches += covered != m;
            cases++;
            if (m==all) assert(!ms->pSampleMask);
            V.sample_mask_dyn=1;
            vka_gkey dyn={.samples=n};
            uint32_t mask_state=multisample(&dyn,&a);
            assert(!dyn.disabled_samples && (mask_state>>16)==n && (~mask_state&all)==m);
            assert(pstate_fill(&p, sh, layout, &dyn) && !p.ms.pSampleMask);
            if (!m) {
                gpl_parts parts;
                gpl_keys(&p, &dyn, &parts);
                for (int j=0; j<NLIB; j++) {
                    unsigned count=0;
                    for (unsigned l=0; l<parts.dy[j].dynamicStateCount; l++)
                        count += parts.dy[j].pDynamicStates[l]==VK_DYNAMIC_STATE_SAMPLE_MASK_EXT;
                    assert(count==(j==L_FS || j==L_FO || j==L_PREFS));
                }
            }
            V.sample_mask_dyn=0;
        }
    }
    printf("mask cases %u, missing records %u, incorrect Vulkan masks %u\n", cases, lost, mismatches);
    fflush(stdout);
    assert(!lost && !mismatches);
    NVNcommandBuffer outer={0}, inner={0}, restore={0};
    nvnCommandBufferSetSampleMask(&outer, 5);
    nvnCommandBufferSetSampleMask(&inner, 10);
    nvnCommandBufferSetSampleMask(&restore, -1);
    NVNcommandBuffer *seq[]={&outer,&inner,&outer,&restore};
    vka_gkey keys[4];
    gpl_parts parts[4];
    fokey outputs[4];
    for (int i=0; i<4; i++) {
        apply(&a, seq[i]);
        keys[i]=(vka_gkey){.samples=4};
        multisample(&keys[i], &a);
        assert(pstate_fill(&p, sh, layout, &keys[i]));
        gpl_keys(&p, &keys[i], &parts[i]);
        outputs[i]=output_key(&p, &keys[i]);
        vkla_fs f;
        vkla_fs_of(&keys[i], &f);
        vka_gkey merged;
        vkla_merge(&(vkla_pre){0}, &f, 0, &merged);
        assert(!memcmp(&merged, &keys[i], sizeof merged));
        for (int j=0; j<i; j++) {
            int same=i==2 && j==0;
            assert(!memcmp(&parts[i].key.pre,&parts[j].key.pre,sizeof(prekey)));
            assert((!memcmp(&parts[i].key.fs,&parts[j].key.fs,sizeof(fskey))) == same);
            assert((!memcmp(&outputs[i],&outputs[j],sizeof(fokey))) == same);
            assert((!memcmp(&keys[i],&keys[j],sizeof(vka_gkey))) == same);
        }
    }
    assert(!memcmp(&keys[3], &full, sizeof full));
    apply(&a, &outer);
    vka_gkey single={.samples=1}, independent={.samples=4};
    multisample(&single, &a); multisample(&independent, &b);
    assert(!memcmp(&independent, &full, sizeof full));
    assert(pstate_fill(&p, sh, layout, &single) && !p.ms.pSampleMask);
    V.sample_mask_dyn=1;
    assert(!multisample(&single, &a) && pstate_fill(&p, sh, layout, &single));
    for (uint32_t i=0; i<p.dy.dynamicStateCount; i++) assert(p.dyn[i]!=VK_DYNAMIC_STATE_SAMPLE_MASK_EXT);
    V.sample_mask_dyn=0;
    p_bind_state ms={.kind=3};
    ms_st state={.samples=4, .a2c=1};
    memcpy(ms.bytes, &state, sizeof state);
    vka_state_op(&a, OP_BIND_STATE, &ms);
    vka_gkey k={.samples=4};
    multisample(&k, &a);
    assert(pstate_fill(&p, sh, layout, &k) && !p.ms.pSampleMask);
    state.enable=1;
    memcpy(ms.bytes, &state, sizeof state);
    vka_state_op(&a, OP_BIND_STATE, &ms);
    multisample(&k, &a);
    assert(pstate_fill(&p, sh, layout, &k) && p.ms.alphaToCoverageEnable && (*p.ms.pSampleMask & 15)==5);
    pwrec r={.kind=VKA_PW_GFX, .key={1,2,3,4,5}, .klen=offsetof(vka_gkey, va)};
    assert(vka_pw_rec_ok(&r, (uint8_t *)&k));
    k.topo=VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; k.patch_cp=32;
    assert(vka_pw_rec_ok(&r, (uint8_t *)&k));
    k.samples=2;
    assert(!vka_pw_rec_ok(&r, (uint8_t *)&k));
}
int main(void) {
    dmsh_vk_header hdr = {0};
    memcpy(hdr.abi, "0123456789ab", sizeof hdr.abi);
    vka_shlib lib = {.h = &hdr};
    dmsh_vk_entry entries[5] = {0};
    vka_shader stages[5], *sh[VKA_NSTAGE] = {0};
    for (int i = 0; i < 5; i++) {
        entries[i].stage = vka_vk_stage(i);
        stages[i] = (vka_shader){i + 1, &entries[i], &lib, .chash = 100 + i};
        sh[i] = &stages[i];
    }
    vka_dstate d = {0};
    vka_layout layout = {0};
    pwrec record = {.kind = VKA_PW_GFX, .klen = offsetof(vka_gkey, va), .key = {1, 2, 3, 4, 5}};
    V.tess = 1;
    V.props.limits.maxTessellationPatchSize = 32;
    assert(!patch_draw_ok(&d, sh, 0));  // no recorded size
    prekey saved[3]; uint64_t names[3];
    const int counts[] = {1, 3, 4};
    int expand;
    for (int i = 0; i < 3; i++) {
        NVNcommandBuffer cmd;
        nvnCommandBufferSetPatchSize(&cmd, counts[i]);
        op_hdr hdr;
        memcpy(&hdr, &cmd, sizeof hdr);
        uint8_t *payload = (uint8_t *)&cmd + sizeof hdr;
        assert(hdr.op == OP_PATCH_SIZE && hdr.size == 16);
        assert(cap_rec_fields(hdr.op, payload, hdr.size, NULL, NULL));
        assert(!cap_rec_fields(hdr.op, payload, sizeof hdr, NULL, NULL));
        replay(&d, payload, hdr.op);
        assert(patch_draw_ok(&d, sh, 0) && patch_draw_ok(&d, sh, 1));
        vka_gkey k = {.samples = 1};
        key_topology(&k, topology(NVN_DRAW_PRIMITIVE_PATCHES, &expand), &d);
        assert(!expand && k.patch_cp == counts[i] && vka_pw_rec_ok(&record, (uint8_t *)&k));
        pstate p;
        assert(pstate_fill(&p, sh, &layout, &k));
        assert(p.ci.pInputAssemblyState->topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST);
        assert(p.ci.stageCount == 5);
        for (int j = 0; j < 5; j++) {
            assert(p.ci.pStages[j].stage == (1u << j));
            assert(p.ci.pStages[j].module == (VkShaderModule)sh[vka_nvn_stage(j)]);
        }
        const VkPipelineTessellationStateCreateInfo *ts = p.ci.pTessellationState;
        assert(ts && ts->patchControlPoints == counts[i]);
        const VkPipelineTessellationDomainOriginStateCreateInfo *origin = ts->pNext;
        assert(origin && origin->sType == VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO);
        assert(origin->domainOrigin == VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT);
        gpl_parts g;
        gpl_keys(&p, &k, &g);
        assert(g.npre == 4 && g.fs->stage == VK_SHADER_STAGE_FRAGMENT_BIT);
        for (int j = 0; j < i; j++) assert(memcmp(&saved[j], &g.key.pre, sizeof g.key.pre));
        saved[i] = g.key.pre;
        uint8_t picked; uint64_t code;
        assert(pt_pick(sh, &layout, &k, 0, &picked, &code) == 1);
        names[i] = pt_name(&p, &k, &g, 0);
        assert(code && names[i] == code);
        assert(pt_name(&p, &k, &g, 1) == vkpt_id(sh[1]->key, sh[1]->chash, p.fs_lay.id, &k, 1, 0, 0, 0));
        V.raw_pages = 1;
        assert(pt_name(&p, &k, &g, 0) == names[i]);
        assert(pt_name(&p, &k, &g, 1) == vkpt_id(sh[1]->key, sh[1]->chash, p.fs_lay.id, &k, 1, 0, 0, VKPT_PAGES));
        V.raw_pages = 0;
        // Force module selection. This fixture returns the base pixel module even for a variant.
        vka_gkey variant = k; variant.fs_variant = DMSH_VK_MOD_UINT;
        assert(pt_pick(sh, &layout, &variant, 1, &picked, &code) == 1 && !picked && !code);
        for (int j = 0; j < i; j++) assert(names[j] != names[i]);
        // The same layout and code after a restart have different handles. A different module, specialization or layout needs its own name.
        g.key.pre.layout = (VkPipelineLayout)&layout; g.key.pre.rp = (VkRenderPass)&p;
        g.key.fs.mod_id++;
        assert(pt_pre_id(&p, &g) == names[i]);
        for (int j = 0; j < 4; j++) {
            g.key.pre.mod_id[j]++; assert(pt_pre_id(&p, &g) != names[i]); g.key.pre.mod_id[j]--;
            g.key.pre.pin[j] = 32; assert(pt_pre_id(&p, &g) != names[i]); g.key.pre.pin[j] = 0;
            g.key.pre.stage[j] ^= 32; assert(pt_pre_id(&p, &g) != names[i]); g.key.pre.stage[j] ^= 32;
        }
        g.key.pre.gl[3] ^= 1; assert(pt_pre_id(&p, &g) != names[i]); g.key.pre.gl[3] ^= 1;
        p.pre_lay.id++; assert(pt_pre_id(&p, &g) != names[i]);
        record.key[3] = 0; assert(vka_pw_rec_ok(&record, (uint8_t *)&k)); record.key[3] = 4;   // the default levels' generated control shader
        record.key[4] = 0; assert(!vka_pw_rec_ok(&record, (uint8_t *)&k)); record.key[4] = 5;
        k.patch_cp = 0; assert(!vka_pw_rec_ok(&record, (uint8_t *)&k));
    }
    // The real worker used to bypass the store for generated control shaders.
    as_job job = {.k = {.samples = 1, .topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST}, .lay = layout};
    memcpy(job.sh, sh, sizeof job.sh); job.sh[3] = NULL;
    uint64_t controls_seen[33] = {0};
    for (int cp = 1; cp <= 32; cp++) {
        pstate *worker; uint8_t pick;
        job.k.patch_cp = cp;
        assert(pt_pick(job.sh, &layout, &job.k, 0, &pick, &prepared) == 1 && prepared);
        for (int j = 1; j < cp; j++) assert(controls_seen[j] != prepared);
        controls_seen[cp] = prepared;
        for (int j = 0; j < 3; j++) assert(names[j] != prepared);
        assert(parts_ready(&job, &worker));
        assert(worker->ns == 5 && worker->ss[1].stage == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT);
        free(worker);
    }
    // Generated control with no pixel stage, including the original store-off path.
    job.sh[1] = NULL;
    pstate *depth; uint8_t pick;
    assert(pt_pick(job.sh, &layout, &job.k, 0, &pick, &prepared) == 1 && prepared);
    assert(parts_ready(&job, &depth) && depth->ns == 4); free(depth);
    store = 0; assert(!parts_ready(&job, &depth)); free(depth); store = 1;
    enabled = 0; assert(!patch_draw_ok(&d, sh, 0));
    enabled = 1; V.tess = 0;
    int before = warnings;
    assert(!patch_draw_ok(&d, sh, 0) && !patch_draw_ok(&d, sh, 0) && warnings == before + 1);
    before = warnings;
    V.tess = 1; sh[3] = NULL; assert(!patch_draw_ok(&d, sh, 0));
    d.patch_set = 3; assert(patch_draw_ok(&d, sh, 0));   // both default level records stand in for the control shader
    d.patch_set = 0; sh[3] = &stages[3];
    sh[4] = NULL; assert(!patch_draw_ok(&d, sh, 0)); sh[4] = &stages[4];
    assert(warnings == before + 1);
    d.patch_size = 33; assert(!patch_draw_ok(&d, sh, 0));
    d.patch_size = -1; assert(!patch_draw_ok(&d, sh, 0));
    d.patch_size = 4; d.restart.on = 1; assert(!patch_draw_ok(&d, sh, 1) && patch_draw_ok(&d, sh, 0));
    lib.by_abi = 1; assert(!patch_draw_ok(&d, sh, 0));
    lib.by_abi = 0; hdr.abi[0] = 0; assert(!patch_draw_ok(&d, sh, 0));  // a library made before the ABI field
    nvn2 = 1; assert(patch_draw_ok(&d, sh, 0));
    vka_gkey tri = {.samples = 1};
    key_topology(&tri, topology(NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, &expand), &d);
    assert(tri.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && !tri.patch_cp);
    sh[3] = sh[4] = NULL;
    // The draw substitutes the geometry shader for points. Planning uses the same modules
    // with a plain key. Only the pre-rasterization name changes.
    vka_shader point = stages[2], line = stages[2]; point.key += 1000; line.key += 2000; point.own_mod = line.own_mod = 1;
    uint64_t pre[3], pixel[3];
    for (int i = 0; i < 3; i++) {
        sh[2] = i == 2 ? &line : i ? &point : &stages[2];
        vka_gkey plan = {.samples = 1, .gl_depth = 1}, play = tri;
        if (i) key_topology(&play, topology(i == 2 ? NVN_DRAW_PRIMITIVE_LINES : NVN_DRAW_PRIMITIVE_POINTS, &expand), &d);
        pstate p; gpl_parts g; uint8_t picked;
        assert(pt_pick(sh, &layout, &plan, 0, &picked, &pre[i]) == 1);
        assert(pstate_fill(&p, sh, &layout, &play)); gpl_keys(&p, &play, &g);
        assert(g.npre == 2 && pre[i] == pt_name(&p, &play, &g, 0));
        pixel[i] = pt_name(&p, &play, &g, 1);
        assert(pixel[i] == pt_id(sh, p.fs_lay.id, &plan, 1, 0));
    }
    assert(pre[0] != pre[1] && pre[0] != pre[2] && pre[1] != pre[2]);
    assert(pixel[0] == pixel[1] && pixel[0] == pixel[2]);
    sh[2] = &stages[2];
    pstate p;
    assert(pstate_fill(&p, sh, &layout, &tri) && !p.ci.pTessellationState && !p.rs.pNext);
    masks(sh, &layout);
    tri.raster_flags |= 2;
    assert(pstate_fill(&p, sh, &layout, &tri) && !p.rs.pNext);
    V.provoking_last = 1;
    assert(pstate_fill(&p, sh, &layout, &tri) && p.rs.pNext == &p.provoking);
    assert(p.provoking.provokingVertexMode == VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT);
    tri.raster_flags |= 4;
    assert(pstate_fill(&p, sh, &layout, &tri) && p.ci.pNext != &p.discard);
    V.discard_rect = 1;
    assert(pstate_fill(&p, sh, &layout, &tri) && p.ci.pNext == &p.discard && p.rs.pNext == &p.provoking);
    assert(p.discard.pNext == &p.ri && p.discard.discardRectangleCount == 1);
    assert(p.discard.discardRectangleMode == VK_DISCARD_RECTANGLE_MODE_EXCLUSIVE_EXT);
    assert(p.dyn[p.dy.dynamicStateCount-1] == VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT);
    tri.raster_flags &= ~4;
    tri.raster_flags &= ~2;
    assert(pstate_fill(&p, sh, &layout, &tri) && !p.rs.pNext);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            fixture = Path(tmp) / 'patch.c'
            fixture.write_text(source)
            exe = fixture.with_suffix('')
            subprocess.run(['cc', '-std=gnu11', '-Werror', '-fsanitize=address,undefined',
                            *INCLUDES, '-I', VK, '-I', DM / 'third_party/vulkan-headers/include',
                            '-I', DM / 'runtime/nvn', '-I', DM / 'runtime/gpu',
                            fixture, DM / 'runtime/gpu/nvn_capture.c', '-o', exe], check=True)
            subprocess.run([exe], check=True)


if __name__ == '__main__':
    unittest.main()
