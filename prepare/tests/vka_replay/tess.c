#include "vka_tess_default.h"
#include "vka_output_key.h"
#include "vka_draw_parts.h"
#include "gpu/nvn_capture.h"
#include "vka_libsahead.h"
#include "vka_partid.h"
#include <assert.h>
void sample_mask(NVNcommandBuffer *out, int value);
void patch_size(NVNcommandBuffer *out, int value);
int patch_ok(const vka_dstate *d, vka_shader *const sh[], int indexed);
int warning_count(void);
void set_nvn2(void);
#define vka_shader_module(s, variant) ((VkShaderModule)(s))
#define vka_shader_module_id(m) ((uint64_t)(uintptr_t)(m))
#define vka_shader_same(k, h) ((void)0)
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
static VkResult module(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *out) {
    *out = (VkShaderModule)&controls[*ci->pCode]; return VK_SUCCESS;
}
static uint32_t *control(unsigned cp, size_t *n) {
    uint32_t *out = malloc(4); *out = cp; *n = 1; return out;
}
#define vka_default_control(a,na,b,nb,cp,per,total,n) control(cp,n)
#define vka_shlib_module(...) NULL
#define vka_shlib_spirv(...) NULL
#define vka_classic_rp() 0
#define vka_rp_compat(...) VK_NULL_HANDLE
#define gettid() 1
static int store = 1;
static uint64_t prepared;
static int load_part(pstate *p, const vka_gkey *k, gpl_parts *g, int frame) {
    assert(!frame && p->generated == (VkShaderModule)&controls[k->patch_cp] && g->npre == 4);
    return store && pt_name(p, k, g, 0) == prepared;
}
#define gpl_on() 1
#define gpl_ready(g) 0
#define parts_on() store
#define parts_load load_part
#include "vka_pso.c"
#include "vulkan/vka_draw_samples.h"
static uint32_t multisample(vka_gkey *k, const vka_dstate *d) {
    return draw_sample_key(k, d, V.discard_rect, V.depth_clamp, V.sample_shading, V.sample_mask_dyn);
}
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
            sample_mask(&c, (int)(0xffff0000u|m));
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
    sample_mask(&outer, 5);
    sample_mask(&inner, 10);
    sample_mask(&restore, -1);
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
        output_key(&outputs[i], &p, &keys[i]);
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
static void destroy(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {}
#include "part_layout.inc"
void layouts_init(void);
int main(int argc, char **argv) {
    if (argc > 1) { layouts_init(); part_layouts(); return 0; }
    dmsh_vk_header hdr = {0};
    memcpy(hdr.abi, "0123456789ab", sizeof hdr.abi);
    vka_shlib lib = {.h = &hdr};
    dmsh_vk_entry entries[5] = {0};
    vka_shader stages[5], *sh[VKA_NSTAGE] = {0};
    for (int i = 0; i < 5; i++) {
        entries[i].stage = vka_vk_stage(i);
        stages[i] = (vka_shader){.key=i + 1, .e=&entries[i], .lib=&lib, .chash = 100 + i};
        sh[i] = &stages[i];
    }
    vka_dstate d = {0};
    vka_layout layout = {0};
    pwrec record = {.kind = VKA_PW_GFX, .klen = offsetof(vka_gkey, va), .key = {1, 2, 3, 4, 5}};
    vk.vkCreateShaderModule = module;
    vk.vkDestroyShaderModule = destroy;
    V.props.limits.maxTessellationControlPerPatchOutputComponents = 6;
    V.props.limits.maxPushConstantsSize = 24;
    V.tess = 1;
    V.props.limits.maxTessellationPatchSize = 32;
    assert(!patch_ok(&d, sh, 0));  // no recorded size
    prekey saved[3]; uint64_t names[3];
    const int counts[] = {1, 3, 4};
    int expand;
    for (int i = 0; i < 3; i++) {
        NVNcommandBuffer cmd;
        patch_size(&cmd, counts[i]);
        op_hdr hdr;
        memcpy(&hdr, &cmd, sizeof hdr);
        uint8_t *payload = (uint8_t *)&cmd + sizeof hdr;
        assert(hdr.op == OP_PATCH_SIZE && hdr.size == 16);
        assert(cap_rec_fields(hdr.op, payload, hdr.size, NULL, NULL));
        assert(!cap_rec_fields(hdr.op, payload, sizeof hdr, NULL, NULL));
        vka_state_op(&d, hdr.op, payload);
        assert(patch_ok(&d, sh, 0) && patch_ok(&d, sh, 1));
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
        assert(pt_name(&p, &k, &g, 0) == names[i]);
        for (int j = 0; j < 4; j++) {
            g.key.pre.mod_id[j]++; assert(pt_name(&p, &k, &g, 0) != names[i]); g.key.pre.mod_id[j]--;
            g.key.pre.pin[j] = 32; assert(pt_name(&p, &k, &g, 0) != names[i]); g.key.pre.pin[j] = 0;
            g.key.pre.stage[j] ^= 32; assert(pt_name(&p, &k, &g, 0) != names[i]); g.key.pre.stage[j] ^= 32;
        }
        g.key.pre.gl[3] ^= 1; assert(pt_name(&p, &k, &g, 0) != names[i]); g.key.pre.gl[3] ^= 1;
        p.pre_lay.id++; assert(pt_name(&p, &k, &g, 0) != names[i]);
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
    setenv("DM_VK_TESS", "0", 1); vka_env_gen++; assert(!patch_ok(&d, sh, 0));
    setenv("DM_VK_TESS", "1", 1); vka_env_gen++; V.tess = 0;
    int before = warning_count();
    assert(!patch_ok(&d, sh, 0) && !patch_ok(&d, sh, 0) && warning_count() == before + 1);
    before = warning_count();
    V.tess = 1; sh[3] = NULL; assert(!patch_ok(&d, sh, 0));
    d.patch_set = 3; assert(patch_ok(&d, sh, 0));   // both default level records stand in for the control shader
    d.patch_set = 0; sh[3] = &stages[3];
    sh[4] = NULL; assert(!patch_ok(&d, sh, 0)); sh[4] = &stages[4];
    assert(warning_count() == before + 1);
    d.patch_size = 33; assert(!patch_ok(&d, sh, 0));
    d.patch_size = -1; assert(!patch_ok(&d, sh, 0));
    d.patch_size = 4; d.restart.on = 1; assert(!patch_ok(&d, sh, 1) && patch_ok(&d, sh, 0));
    lib.by_abi = 1; assert(!patch_ok(&d, sh, 0));
    lib.by_abi = 0; hdr.abi[0] = 0; assert(!patch_ok(&d, sh, 0));  // a library made before the ABI field
    set_nvn2(); assert(patch_ok(&d, sh, 0));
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
uint32_t vka_vs_base;
int vka_free_parts;
VkDescriptorSetLayout vka_bindless_layout(void) { return VK_NULL_HANDLE; }
VkDescriptorSetLayout vka_pfb_layout(void) { return VK_NULL_HANDLE; }
void vka_shader_unpin(vka_shader *const *sh, int n) {}
uint64_t crash_id(uint64_t h, const vka_shader *s) { return h; }
