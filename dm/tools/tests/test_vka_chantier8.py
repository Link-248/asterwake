"""Unit tests and microbenchmarks for Chantier 8:
- Push descriptor update templates (vka_desctpl.inc)
- Lock-free recording-thread L2 PSO & layout caches (vka_pso_cache.inc)
- Fused binding core, UBO-only walk patching, batched gw_opaque, on-demand vka_bind.c (vka_bind_fast.inc)
- Zero-copy pointer-based qstate queue switching (vka_exec.c)
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
GFX = ROOT / 'dm/gfx'
VK = GFX / 'vk_android'
VKH = ROOT / 'dm/third_party/vulkan-headers/include'


def build_and_run(code, *extra_sources, opt='-O1', sanitize=True, extra_flags=()):
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'test.c'
        exe = Path(tmp) / 'test'
        src.write_text(code, encoding='utf-8')
        cmd = ['cc', '-std=gnu11', '-pthread', opt, '-Wall', '-Wextra', '-Werror',
               '-Wno-unused-function', '-Wno-unused-parameter', '-DVK_NO_PROTOTYPES',
               '-I', str(VK), '-I', str(VKH), '-I', str(GFX / 'nvn'), '-I', str(GFX / 'nvn/include')]
        if sanitize:
            cmd.append('-fsanitize=address,undefined')
        cmd.extend(extra_flags)
        cmd.extend([str(src), *[str(s) for s in extra_sources], '-o', str(exe)])
        subprocess.run(cmd, check=True)
        res = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
        return res.stdout


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class Chantier8Tests(unittest.TestCase):
    def test_desctpl_equivalence_and_dedup(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vka_desctpl.inc"
#include "vka_bind.h"
#define VKA_BIND_FAST_STANDALONE
#include "vka_bind_fast.inc"

static VkDescriptorUpdateTemplateCreateInfo g_last_ci;
static VkDescriptorUpdateTemplateEntry g_saved_entries[VKA_TPL_MAX_DESC];
static VkResult g_create_rc = VK_SUCCESS;
static uint64_t g_next_handle = 0x100;
static int g_destroyed;

static VkResult VKAPI_CALL mock_create_tpl(VkDevice dev, const VkDescriptorUpdateTemplateCreateInfo *ci,
                                           const VkAllocationCallbacks *alloc, VkDescriptorUpdateTemplate *out) {
    (void)dev; (void)alloc;
    if (g_create_rc != VK_SUCCESS) return g_create_rc;
    g_last_ci = *ci;
    assert(ci->descriptorUpdateEntryCount <= VKA_TPL_MAX_DESC);
    memcpy(g_saved_entries, ci->pDescriptorUpdateEntries, ci->descriptorUpdateEntryCount * sizeof *g_saved_entries);
    *out = (VkDescriptorUpdateTemplate)(uintptr_t)(g_next_handle++);
    return VK_SUCCESS;
}

static void VKAPI_CALL mock_destroy_tpl(VkDevice dev, VkDescriptorUpdateTemplate tpl, const VkAllocationCallbacks *alloc) {
    (void)dev; (void)tpl; (void)alloc;
    g_destroyed++;
}

int main(void) {
    // 1. Mixed layout including UBO, SSBO, combined image sampler array[2], sampled image, sampler,
    //    storage image, uniform texel buffer, storage texel buffer, AND VKA_PAD_BINDING (255).
    const vka_tpl_bind binds[] = {
        {0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},
        {4, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER},
        {10, 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER},
        {14, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE},
        {15, 1, VK_DESCRIPTOR_TYPE_SAMPLER},
        {20, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
        {30, 1, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER},
        {31, 1, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER},
        {255, 8, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},  // VKA_PAD_BINDING: must be skipped when skip_binding == 255
        {256, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},
    };
    VkResult rc = VK_SUCCESS;
    vka_desctpl *tpl = vka_desctpl_create((VkDevice)1, mock_create_tpl, (VkPipelineLayout)0x42,
                                          binds, (uint32_t)(sizeof binds / sizeof *binds), 255, 0, &rc);
    assert(tpl != NULL && rc == VK_SUCCESS);
    assert(g_last_ci.templateType == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR);
    assert(g_last_ci.pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS);
    assert(g_last_ci.pipelineLayout == (VkPipelineLayout)0x42);
    assert(g_last_ci.set == 0);
    assert(tpl->nentry == 9 && tpl->ndesc == 10);
    // 3 buffers (72 B) + 5 images (120 B) + 2 texel views (16 B) = 208 B (8-byte aligned)
    assert(tpl->data_size == 208);

    // Verify binding 255 was skipped, while binding 255 is KEPT when skip_binding == -1 (VKA_GS_CLAIM_BINDING)
    uint32_t off = 0;
    assert(!vka_desctpl_offset(tpl, 255, 0, VKA_TPL_BUF, &off));
    vka_desctpl *tpl_gs = vka_desctpl_create((VkDevice)1, mock_create_tpl, (VkPipelineLayout)0x43,
                                             binds, (uint32_t)(sizeof binds / sizeof *binds), -1, 0, &rc);
    assert(tpl_gs != NULL && tpl_gs->nentry == 10 && tpl_gs->ndesc == 18);
    assert(vka_desctpl_offset(tpl_gs, 255, 7, VKA_TPL_BUF, &off));
    vka_desctpl_destroy((VkDevice)1, mock_destroy_tpl, tpl_gs);
    assert(g_destroyed == 1);

    // Re-create graphics tpl so g_saved_entries matches tpl
    vka_desctpl_destroy((VkDevice)1, mock_destroy_tpl, tpl);
    tpl = vka_desctpl_create((VkDevice)1, mock_create_tpl, (VkPipelineLayout)0x42,
                             binds, (uint32_t)(sizeof binds / sizeof *binds), 255, 0, &rc);
    assert(tpl != NULL);

    // 2. Pack flat blob over poisoned memory (0xCC) and verify byte-for-byte equivalence against VkWriteDescriptorSet[]
    uint8_t blob[VKA_TPL_MAX_BYTES];
    uint8_t blob2[VKA_TPL_MAX_BYTES];
    memset(blob, 0xCC, sizeof blob);
    memset(blob2, 0x5A, sizeof blob2);
    memset(blob + tpl->data_size - 8, 0, 8);
    memset(blob2 + tpl->data_size - 8, 0, 8);

    VkDescriptorBufferInfo ref_bi[3] = {
        {(VkBuffer)0x1001, 256, 4096},
        {(VkBuffer)0x1002, 512, 8192},
        {(VkBuffer)0x1003, 0, 1024},
    };
    VkDescriptorImageInfo ref_ii[5] = {
        {(VkSampler)0x2001, (VkImageView)0x3001, VK_IMAGE_LAYOUT_GENERAL},
        {(VkSampler)0x2002, (VkImageView)0x3002, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE,    (VkImageView)0x3003, VK_IMAGE_LAYOUT_GENERAL},
        {(VkSampler)0x2004, VK_NULL_HANDLE,      VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE,    (VkImageView)0x3005, VK_IMAGE_LAYOUT_GENERAL},
    };
    VkBufferView ref_bv[2] = {(VkBufferView)0x4001, (VkBufferView)0x4002};

    VkWriteDescriptorSet ref_w[10];
    memset(ref_w, 0, sizeof ref_w);
    const struct { uint32_t b, e; VkDescriptorType t; int idx; } spec[10] = {
        {0, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 0},
        {4, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
        {10, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 0},
        {10, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
        {14, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2},
        {15, 0, VK_DESCRIPTOR_TYPE_SAMPLER, 3},
        {20, 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4},
        {30, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 0},
        {31, 0, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1},
        {256, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
    };
    for (int i = 0; i < 10; i++) {
        ref_w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        ref_w[i].dstBinding = spec[i].b;
        ref_w[i].dstArrayElement = spec[i].e;
        ref_w[i].descriptorCount = 1;
        ref_w[i].descriptorType = spec[i].t;
        if (spec[i].t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || spec[i].t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            ref_w[i].pBufferInfo = &ref_bi[spec[i].idx];
            assert(vka_desctpl_offset(tpl, spec[i].b, spec[i].e, VKA_TPL_BUF, &off));
            vka_desctpl_write_buf(blob, off, ref_bi[spec[i].idx].buffer, ref_bi[spec[i].idx].offset, ref_bi[spec[i].idx].range);
            vka_desctpl_write_buf(blob2, off, ref_bi[spec[i].idx].buffer, ref_bi[spec[i].idx].offset, ref_bi[spec[i].idx].range);
        } else if (spec[i].t == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || spec[i].t == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
            ref_w[i].pTexelBufferView = &ref_bv[spec[i].idx];
            assert(vka_desctpl_offset(tpl, spec[i].b, spec[i].e, VKA_TPL_TEXEL, &off));
            vka_desctpl_write_texel(blob, off, ref_bv[spec[i].idx]);
            vka_desctpl_write_texel(blob2, off, ref_bv[spec[i].idx]);
        } else {
            ref_w[i].pImageInfo = &ref_ii[spec[i].idx];
            assert(vka_desctpl_offset(tpl, spec[i].b, spec[i].e, VKA_TPL_IMG, &off));
            vka_desctpl_write_img(blob, off, ref_ii[spec[i].idx].sampler, ref_ii[spec[i].idx].imageView, ref_ii[spec[i].idx].imageLayout);
            vka_desctpl_write_img(blob2, off, ref_ii[spec[i].idx].sampler, ref_ii[spec[i].idx].imageView, ref_ii[spec[i].idx].imageLayout);
        }
    }
    // Tail padding inside VkDescriptorImageInfo must be identically zero regardless of initial poison bytes!
    assert(memcmp(blob, blob2, tpl->data_size) == 0);

    // Expand VkDescriptorUpdateTemplateEntry[] from blob and verify exact match with ref_w[]!
    int matched = 0;
    for (uint32_t e = 0; e < tpl->nentry; e++) {
        const VkDescriptorUpdateTemplateEntry *te = &g_saved_entries[e];
        for (uint32_t elem = 0; elem < te->descriptorCount; elem++) {
            const uint8_t *p = blob + te->offset + elem * te->stride;
            int found = 0;
            for (int w = 0; w < 10; w++) {
                if (ref_w[w].dstBinding == te->dstBinding && ref_w[w].dstArrayElement == te->dstArrayElement + elem) {
                    assert(ref_w[w].descriptorType == te->descriptorType);
                    if (ref_w[w].pBufferInfo) {
                        VkDescriptorBufferInfo got; memcpy(&got, p, sizeof got);
                        assert(got.buffer == ref_w[w].pBufferInfo->buffer && got.offset == ref_w[w].pBufferInfo->offset && got.range == ref_w[w].pBufferInfo->range);
                    } else if (ref_w[w].pImageInfo) {
                        VkDescriptorImageInfo got; memcpy(&got, p, sizeof got);
                        assert(got.sampler == ref_w[w].pImageInfo->sampler && got.imageView == ref_w[w].pImageInfo->imageView && got.imageLayout == ref_w[w].pImageInfo->imageLayout);
                    } else {
                        VkBufferView got; memcpy(&got, p, sizeof got);
                        assert(got == *ref_w[w].pTexelBufferView);
                    }
                    found = 1; matched++; break;
                }
            }
            assert(found);
        }
    }
    assert(matched == 10);

    // 3. Test vka_pd_tpl_dedup sentinel coherence with external g_pd[c].n invalidation
    vka_pd_tpl_slot pd_tpl = {0};
    size_t pd_n = 0;
    assert(vka_pd_tpl_dedup(&pd_tpl, &pd_n, tpl, blob, tpl->data_size, 1) == 0);
    assert(pd_n == 1);
    assert(vka_pd_tpl_dedup(&pd_tpl, &pd_n, tpl, blob2, tpl->data_size, 1) == 1);   // dedup hit!
    assert(vka_pd_tpl_dedup(&pd_tpl, &pd_n, tpl, blob2, tpl->data_size, 0) == 0);   // DM_VK_PUSH_DEDUP=0 forces push
    pd_n = 0;   // simulate vka_memu_draw.inc / vka_join.inc / vka_dyn_invalidate clearing g_pd[c].n = 0
    assert(vka_pd_tpl_dedup(&pd_tpl, &pd_n, tpl, blob, tpl->data_size, 1) == 0);    // invalidated!
    assert(pd_n == 1);
    pd_n = 42;  // simulate standard push_same() writing g_pd[c].n >= 6
    assert(vka_pd_tpl_dedup(&pd_tpl, &pd_n, tpl, blob, tpl->data_size, 1) == 0);    // invalidated!
    assert(pd_n == 1);
    // Mutate one byte in blob -> must miss dedup
    blob2[16] ^= 1;
    assert(vka_pd_tpl_dedup(&pd_tpl, &pd_n, tpl, blob2, tpl->data_size, 1) == 0);

    // 4. Error / fallback rejection cases
    const vka_tpl_bind dup[] = {{0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}, {0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}};
    assert(vka_desctpl_create((VkDevice)1, mock_create_tpl, (VkPipelineLayout)1, dup, 2, -1, 0, &rc) == NULL);
    const vka_tpl_bind oob[] = {{VKA_TPL_MAX_BINDING, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}};
    assert(vka_desctpl_create((VkDevice)1, mock_create_tpl, (VkPipelineLayout)1, oob, 1, -1, 0, &rc) == NULL);
    const vka_tpl_bind bad_type[] = {{0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC}};
    assert(vka_desctpl_create((VkDevice)1, mock_create_tpl, (VkPipelineLayout)1, bad_type, 1, -1, 0, &rc) == NULL);
    const vka_tpl_bind too_many[] = {{0, VKA_TPL_MAX_DESC + 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}};
    assert(vka_desctpl_create((VkDevice)1, mock_create_tpl, (VkPipelineLayout)1, too_many, 1, -1, 0, &rc) == NULL);
    g_create_rc = VK_ERROR_OUT_OF_HOST_MEMORY;
    assert(vka_desctpl_create((VkDevice)1, mock_create_tpl, (VkPipelineLayout)1, binds, 2, -1, 1, &rc) == NULL);
    assert(rc == VK_ERROR_OUT_OF_HOST_MEMORY);

    vka_desctpl_destroy((VkDevice)1, mock_destroy_tpl, tpl);
    printf("desctpl OK\n");
    return 0;
}
'''
        out = build_and_run(code)
        self.assertIn('desctpl OK', out)

    def test_pso_l2_cache_invalidation_and_concurrency(self):
        code = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vka_gkey.h"

typedef struct { VkPipelineLayout layout; VkDescriptorSetLayout set0; int push; uint32_t ndesc; uint64_t id; const void *tpl; } vka_layout;
#include "vka_pso_cache.inc"

typedef struct {
    VkPipeline p;
    uint8_t linked, busy;
} mock_gval;

typedef struct {
    void *sh[8];
    VkPipelineLayout layout;
    vka_gkey k;
} gkey_full;

_Static_assert(offsetof(gkey_full, k.va) <= VKA_L2_GFX_SHORT_MAX, "short key fits L2");

static mock_gval g_shared[128];
static _Atomic int g_stop;
static _Atomic uint64_t g_bg_checks;

static void *bg_optimizer(void *arg) {
    int tid = (int)(intptr_t)arg;
    // Background threads MUST NOT see vka_pso_is_rec() == 1!
    for (int iter = 0; !atomic_load_explicit(&g_stop, memory_order_relaxed); iter++) {
        assert(!vka_pso_is_rec());
        int idx = (iter + tid * 17) & 127;
        // Simulate vk-psopt swapping in an optimized monolithic pipeline with release ordering
        VkPipeline p_new = (VkPipeline)(uintptr_t)(0x100000ull + (uint64_t)(idx + 1) * 0x100ull + (uint64_t)(iter & 0x3f));
        __atomic_store_n(&g_shared[idx].p, p_new, __ATOMIC_RELEASE);
        __atomic_store_n(&g_shared[idx].linked, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_shared[idx].busy, 0, __ATOMIC_RELEASE);
        vka_pso_gen_bump();
        atomic_fetch_add_explicit(&g_bg_checks, 1, memory_order_relaxed);
    }
    return NULL;
}

static void *other_rec_thread(void *arg) {
    (void)arg;
    assert(!vka_pso_is_rec());
    vka_pso_rec_thread();
    assert(vka_pso_is_rec());
    // Cache must have been reset on recording-thread ownership transfer
    uint8_t k32[32] = {1};
    uint64_t h = 0;
    assert(vka_l2_cs_lookup(k32, &h) == NULL);
    return NULL;
}

int main(void) {
    vka_pso_rec_thread();
    assert(vka_pso_is_rec());

    // 1. Graphics PSO L2: 284B short keys (vin_dyn) + eviction stress (4,096 keys > 1,024 capacity)
    const size_t short_len = offsetof(gkey_full, k.va);
    assert(short_len == 284);
    mock_gval gvals[4096];
    memset(gvals, 0, sizeof gvals);
    for (int i = 0; i < 4096; i++) {
        gkey_full fk; memset(&fk, 0, sizeof fk);
        fk.sh[0] = (void *)(uintptr_t)(0x1000 + i * 8);
        fk.sh[1] = (void *)(uintptr_t)(0x9000 + (i % 97) * 8);
        fk.layout = (VkPipelineLayout)(uintptr_t)(0x500 + (i % 13));
        fk.k.ncolor = (uint8_t)(i % 4 + 1);
        fk.k.cfmt[0] = (uint32_t)(37 + (i % 7));
        fk.k.topo = (uint8_t)(i % 6);
        gvals[i].p = (VkPipeline)(uintptr_t)(0xA0000 + i);
        uint64_t h = 0;
        assert(vka_l2_gfx_lookup(&fk, short_len, &h) == NULL);
        vka_l2_gfx_insert(&fk, short_len, h, &gvals[i], gvals[i].p, vka_pso_gen_load(), 1);
        vka_l2_gfx_ent *hit = vka_l2_gfx_lookup(&fk, short_len, &h);
        assert(hit && hit->g == &gvals[i] && hit->p == gvals[i].p && hit->finalized == 1);
    }
    // Hot working set of 512 keys must have near-100% hit rate and 100% exact values
    int hits = 0;
    for (int i = 0; i < 512; i++) {
        gkey_full fk; memset(&fk, 0, sizeof fk);
        fk.sh[0] = (void *)(uintptr_t)(0x1000 + (3584 + i) * 8);
        fk.sh[1] = (void *)(uintptr_t)(0x9000 + ((3584 + i) % 97) * 8);
        fk.layout = (VkPipelineLayout)(uintptr_t)(0x500 + ((3584 + i) % 13));
        fk.k.ncolor = (uint8_t)((3584 + i) % 4 + 1);
        fk.k.cfmt[0] = (uint32_t)(37 + ((3584 + i) % 7));
        fk.k.topo = (uint8_t)((3584 + i) % 6);
        uint64_t h = 0;
        vka_l2_gfx_ent *e = vka_l2_gfx_lookup(&fk, short_len, &h);
        if (e) { assert(e->p == (VkPipeline)(uintptr_t)(0xA0000 + 3584 + i)); hits++; }
    }
    assert(hits >= 490);

    // 2. vk-psopt generation invalidation test (linked -> monolithic swap lock-free!)
    gkey_full opt_k; memset(&opt_k, 0, sizeof opt_k);
    opt_k.sh[0] = (void *)0xdeadbeef00ull;
    opt_k.layout = (VkPipelineLayout)0x777;
    mock_gval opt_g = {.p = (VkPipeline)0x1111, .linked = 1, .busy = 0};
    uint64_t oh = 0;
    uint32_t g0 = vka_pso_gen_load();
    assert(vka_l2_gfx_lookup(&opt_k, short_len, &oh) == NULL);
    vka_l2_gfx_insert(&opt_k, short_len, oh, &opt_g, opt_g.p, g0, 0);
    vka_l2_gfx_ent *oe = vka_l2_gfx_lookup(&opt_k, short_len, &oh);
    assert(oe && !oe->finalized && oe->p == (VkPipeline)0x1111);
    // Background vk-psopt finishes and swaps monolithic pipeline in place
    __atomic_store_n(&opt_g.p, (VkPipeline)0x2222, __ATOMIC_RELEASE);
    __atomic_store_n(&opt_g.linked, 0, __ATOMIC_RELEASE);
    vka_pso_gen_bump();
    uint32_t g1 = vka_pso_gen_load();
    assert(g1 != g0);
    oe = vka_l2_gfx_lookup(&opt_k, short_len, &oh);
    assert(oe && oe->gen != g1);
    // Lock-free refresh (same sequence as vka_gfx_pipeline)
    assert(!__atomic_load_n(&opt_g.busy, __ATOMIC_ACQUIRE));
    uint8_t linked = __atomic_load_n(&opt_g.linked, __ATOMIC_ACQUIRE);
    VkPipeline p_ref = __atomic_load_n(&opt_g.p, __ATOMIC_ACQUIRE);
    assert(!linked && p_ref == (VkPipeline)0x2222);
    oe->p = p_ref; oe->gen = g1; oe->finalized = 1;
    // Next lookup hits finalized fast path directly!
    oe = vka_l2_gfx_lookup(&opt_k, short_len, &oh);
    assert(oe && oe->finalized && oe->gen == vka_pso_gen_load() && oe->p == (VkPipeline)0x2222);

    // 3. Full 1,064 B static-vertex-input key test (lazy full_keys allocation)
    gkey_full full_k; memset(&full_k, 0, sizeof full_k);
    full_k.sh[0] = (void *)0x555500ull;
    full_k.k.vin_static = 1;
    full_k.k.va[31].fmt = 100;
    full_k.k.vb[32].stride = 64;
    uint64_t fh = 0;
    vka_l2_gfx_insert(&full_k, sizeof full_k, vka_wyhash(&full_k, sizeof full_k), &opt_g, (VkPipeline)0x3333, g1, 1);
    vka_l2_gfx_ent *fe = vka_l2_gfx_lookup(&full_k, sizeof full_k, &fh);
    assert(fe && fe->p == (VkPipeline)0x3333);
    // Flip a single byte at the very end of vb[32] -> must miss!
    full_k.k.vb[32].stride = 68;
    assert(vka_l2_gfx_lookup(&full_k, sizeof full_k, &fh) == NULL);

    // 4. Layout L2 (256 entries, 72 B) & Compute PSO L2 (256 entries, 32 B)
    for (int i = 0; i < 600; i++) {
        uint8_t sk[72] = {0};
        uint64_t v0 = (uint64_t)(i + 1) * 0x10001ull;
        memcpy(sk, &v0, 8);
        sk[64] = (uint8_t)(i & 1);
        vka_layout lv = {.layout = (VkPipelineLayout)(uintptr_t)(0x8000 + i), .push = 1, .ndesc = (uint32_t)(i % 32 + 1), .id = v0};
        uint64_t lh = 0; vka_layout got = {0};
        assert(!vka_l2_lay_lookup(sk, &lh, &got));
        vka_l2_lay_insert(sk, lh, &lv);
        assert(vka_l2_lay_lookup(sk, &lh, &got) && got.layout == lv.layout && got.ndesc == lv.ndesc);

        uint8_t ck[32] = {0};
        memcpy(ck, &v0, 8);
        uint64_t ch = 0;
        assert(vka_l2_cs_lookup(ck, &ch) == NULL);
        vka_l2_cs_insert(ck, ch, &gvals[i], (VkPipeline)(uintptr_t)(0xC000 + i), g1);
        vka_l2_cs_ent *ce = vka_l2_cs_lookup(ck, &ch);
        assert(ce && ce->p == (VkPipeline)(uintptr_t)(0xC000 + i));
    }

    // 5. Multi-threaded concurrent stress test: 4 bg optimizer threads + recording thread
    vka_pso_l2_reset();
    for (int i = 0; i < 128; i++) {
        g_shared[i] = (mock_gval){.p = (VkPipeline)(uintptr_t)(0x1000 + i), .linked = 1, .busy = 0};
        gkey_full fk; memset(&fk, 0, sizeof fk);
        fk.sh[0] = (void *)(uintptr_t)(0x80000 + i * 16);
        uint64_t h = vka_wyhash(&fk, short_len);
        vka_l2_gfx_insert(&fk, short_len, h, &g_shared[i], g_shared[i].p, vka_pso_gen_load(), 0);
    }
    pthread_t th[4];
    for (int t = 0; t < 4; t++) assert(!pthread_create(&th[t], NULL, bg_optimizer, (void *)(intptr_t)t));
    for (int iter = 0; iter < 200000; iter++) {
        int i = iter & 127;
        gkey_full fk; memset(&fk, 0, sizeof fk);
        fk.sh[0] = (void *)(uintptr_t)(0x80000 + i * 16);
        uint64_t h = 0;
        vka_l2_gfx_ent *e = vka_l2_gfx_lookup(&fk, short_len, &h);
        assert(e != NULL && e->g == &g_shared[i]);
        uint32_t cur = vka_pso_gen_load();
        if (!e->finalized || e->gen != cur) {
            mock_gval *mg = (mock_gval *)e->g;
            if (!__atomic_load_n(&mg->busy, __ATOMIC_ACQUIRE)) {
                uint8_t lnk = __atomic_load_n(&mg->linked, __ATOMIC_ACQUIRE);
                VkPipeline p = __atomic_load_n(&mg->p, __ATOMIC_ACQUIRE);
                assert(p != VK_NULL_HANDLE);
                e->p = p; e->gen = cur; e->finalized = !lnk;
            }
        }
    }
    atomic_store_explicit(&g_stop, 1, memory_order_release);
    for (int t = 0; t < 4; t++) pthread_join(th[t], NULL);
    assert(atomic_load(&g_bg_checks) > 0);

    // 6. Recording thread switch resets L2 cleanly
    pthread_t rth;
    assert(!pthread_create(&rth, NULL, other_rec_thread, NULL));
    pthread_join(rth, NULL);
    assert(!vka_pso_is_rec());
    free(g_l2_gfx.full_keys);
    printf("pso_l2 OK (bg_ops=%llu)\n", (unsigned long long)atomic_load(&g_bg_checks));
    return 0;
}
'''
        out = build_and_run(code)
        self.assertIn('pso_l2 OK', out)

    def test_bind_fast_walk_patch_and_gw_batch(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vka_desctpl.inc"
#include "vka_bind.h"
#define VKA_BIND_FAST_STANDALONE
#include "vka_bind_fast.inc"

int vka_walk_stage(const vka_bstate *, int, const dmsh_vk_entry *, const dmsh_vk_bind *, uint32_t, uint64_t,
                   vka_read_fn, void *, vka_res *, int, int *, char *, size_t, uint64_t, int);

static int g_flushes;
static uint32_t g_flushed_total;
static vka_range g_flushed[128];

static void mock_gw_flush(const vka_range *r, uint32_t n) {
    g_flushes++;
    for (uint32_t i = 0; i < n; i++) {
        assert(g_flushed_total < 128);
        g_flushed[g_flushed_total++] = r[i];
    }
}

int main(void) {
    // 1. Batched gw_opaque deduplication + overflow + zero-size skip
    vka_gw_batch b = {.n = 0};
    vka_gw_batch_add(&b, 0x1000, 0, mock_gw_flush);      // zero size skipped
    vka_gw_batch_add(&b, 0x1000, 256, mock_gw_flush);
    vka_gw_batch_add(&b, 0x2000, 512, mock_gw_flush);
    vka_gw_batch_add(&b, 0x1000, 256, mock_gw_flush);    // duplicate skipped
    vka_gw_batch_add(&b, 0x1000, 512, mock_gw_flush);    // different size kept
    assert(b.n == 3 && g_flushes == 0);
    vka_gw_batch_flush(&b, mock_gw_flush);
    assert(b.n == 0 && g_flushes == 1 && g_flushed_total == 3);
    assert(g_flushed[0].addr == 0x1000 && g_flushed[0].size == 256);
    assert(g_flushed[1].addr == 0x2000 && g_flushed[1].size == 512);
    assert(g_flushed[2].addr == 0x1000 && g_flushed[2].size == 512);
    vka_gw_batch_flush(&b, mock_gw_flush);               // empty flush -> 0 calls!
    assert(g_flushes == 1);

    // Overflow (> 64 unique ranges) triggers automatic mid-batch flush
    g_flushes = 0; g_flushed_total = 0;
    for (uint32_t i = 0; i < 70; i++) vka_gw_batch_add(&b, 0x10000ull + i * 64ull, 64, mock_gw_flush);
    assert(g_flushes == 1 && g_flushed_total == 64 && b.n == 6);
    vka_gw_batch_flush(&b, mock_gw_flush);
    assert(g_flushes == 2 && g_flushed_total == 70);

    // 2. Shader bmeta + UBO-only in-place patching equivalence vs full vka_walk_stage
    dmsh_vk_bind binds[] = {
        {.binding = 0, .kind = DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .reg = 0, .count = 1},
        {.binding = 1, .kind = DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .reg = 2, .count = 2},
        {.binding = 2, .kind = DMSH_VK_KIND_SBUF, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .reg = 1, .count = 1, .flags = DMSH_VK_BF_RW},
        {.binding = 3, .kind = DMSH_VK_KIND_TEX,  .desc = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .reg = 0, .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 0, .count = 1, .dim = 1},
        {.binding = 4, .kind = DMSH_VK_KIND_IMG,  .desc = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .reg = 0, .count = 1, .dim = 1},
        {.binding = 5, .kind = DMSH_VK_KIND_C1,   .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .count = 1},
        {.binding = 6, .kind = DMSH_VK_KIND_TEX_POOL, .set = DMSH_VK_SET_POOL, .count = 1},
        {.binding = 7, .kind = DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .reg = 5, .count = 1},
    };
    dmsh_vk_entry ent = {.bind_count = (uint32_t)(sizeof binds / sizeof *binds)};
    vka_sh_bmeta meta;
    vka_sh_bmeta_build(&ent, binds, &meta);
    assert(meta.cacheable == 1 && meta.has_tex == 1 && meta.has_ssbo == 1 && meta.ncbuf == 4);

    // Build initial state with rotated pool bases
    vka_bstate s = {0};
    s.tex_base = 100; s.samp_base = 50;
    s.ubo[1][0] = (vka_range){0x100000, 1024};
    s.ubo[1][2] = (vka_range){0x200000, 2048};
    s.ubo[1][5] = (vka_range){0, 0};   // unbound initially
    s.ssbo[1][1] = (vka_range){0x300010, 4096};
    s.tex[1][0] = vka_direct_handle((3u << 20) | 7u, (3u << 20) | 7u);
    s.img[1][0] = vka_direct_handle(9u, 9u);

    vka_res cached[16], ref[16];
    int pool1 = 0, pool2 = 0;
    int n1 = vka_walk_stage(&s, 1, &ent, binds, 16, 16, NULL, NULL, cached, 16, &pool1, NULL, 0, 1, 0);
    assert(n1 == 8 && pool1 == 1);
    assert(cached[4].tid == 107 && cached[4].sid == 53);   // rotated pool resolved on demand!
    assert(cached[5].tid == 109);

    // Now mutate UBOs only (typical per-object draw!), patch in-place, and compare byte-for-byte vs full walk!
    s.ubo[1][0] = (vka_range){0x400000, 512};
    s.ubo[1][2] = (vka_range){0, 0};         // unbound now
    s.ubo[1][5] = (vka_range){0x500000, 64}; // newly bound
    vka_walk_patch_cbufs(&meta, &s, 1, cached);
    int n2 = vka_walk_stage(&s, 1, &ent, binds, 16, 16, NULL, NULL, ref, 16, &pool2, NULL, 0, 1, 0);
    assert(n2 == n1 && pool2 == pool1);
    assert(memcmp(cached, ref, (size_t)n1 * sizeof *ref) == 0);

    // Verify UBO-indirect and UBO_PTR shaders are marked non-cacheable
    const uint8_t non_cache_kinds[] = {
        DMSH_VK_KIND_TEX_UBO, DMSH_VK_KIND_SAMP_UBO, DMSH_VK_KIND_IMG_UBO,
        DMSH_VK_KIND_SBUF_UBO, DMSH_VK_KIND_UBO_PTR, DMSH_VK_KIND_UNKNOWN
    };
    for (size_t i = 0; i < sizeof non_cache_kinds; i++) {
        dmsh_vk_bind nb = {.binding = 0, .kind = non_cache_kinds[i], .count = 1};
        dmsh_vk_entry ne = {.bind_count = 1};
        vka_sh_bmeta nm;
        vka_sh_bmeta_build(&ne, &nb, &nm);
        assert(nm.cacheable == 0);
    }

    printf("bind_fast OK\n");
    return 0;
}
'''
        out = build_and_run(code, VK / 'vka_bind.c')
        self.assertIn('bind_fast OK', out)

    def test_qstate_pointer_switch_zero_copy(self):
        exe_src = (VK / 'vka_exec.c').read_text(encoding='utf-8')
        q_start = exe_src.index('void vka_rp_queue_activate(')
        q_end = exe_src.index('static void post(', q_start)
        q_funcs = exe_src[q_start:q_end]

        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define VKA_NSTAGE 8
#define VLOGQ(...) ((void)0)
typedef struct { int id; } prog_t;
typedef struct {
    const prog_t *cprog;
    const prog_t *bst[VKA_NSTAGE];
    uint32_t bind_gen;
    uint8_t payload[38000];
} vka_dstate;
typedef struct { uint64_t serial; uint32_t tag; vka_dstate d; } qstate;
enum { NQS = 8 };
static qstate g_qs[NQS], g_qs_scratch;
static qstate *g_qs_cur = &g_qs_scratch;
#define S (*g_qs_cur)
''' + q_funcs + r'''
int main(void) {
    prog_t p1 = {1}, p2 = {2};
    // Activate 8 queues and populate unique state in each
    for (uint64_t q = 1; q <= 8; q++) {
        vka_rp_queue_activate(q);
        assert(S.serial == q && g_qs_cur == &g_qs[q - 1]);
        S.tag = (uint32_t)(q * 111);
        S.d.cprog = (q & 1) ? &p1 : &p2;
        S.d.bst[0] = &p1;
        S.d.payload[0] = (uint8_t)q;
        S.d.payload[37999] = (uint8_t)(q ^ 0x5A);
    }
    // Switching between active queues changes ONLY g_qs_cur pointer and preserves every byte
    for (int r = 0; r < 100; r++) {
        uint64_t q = (uint64_t)((r * 3) % 8 + 1);
        vka_rp_queue_activate(q);
        assert(g_qs_cur == &g_qs[q - 1]);
        assert(S.serial == q && S.tag == (uint32_t)(q * 111));
        assert(S.d.payload[0] == (uint8_t)q && S.d.payload[37999] == (uint8_t)(q ^ 0x5A));
    }
    // Program finalize drops p1 from active AND all inactive queues
    vka_rp_queue_activate(1);
    vka_rp_prog_forget(&p1);
    assert(S.d.cprog == NULL && S.d.bst[0] == NULL && S.d.bind_gen == 1);
    for (uint64_t q = 2; q <= 8; q++) {
        vka_rp_queue_activate(q);
        assert(S.d.bst[0] == NULL && S.d.bind_gen == 1);
        assert(S.d.cprog == ((q & 1) ? NULL : &p2));
    }
    // Overflow (> NQS) uses g_qs_scratch without corrupting g_qs[0..7]
    vka_rp_queue_activate(99);
    assert(g_qs_cur == &g_qs_scratch && S.serial == 99);
    S.tag = 9999;
    vka_rp_queue_activate(3);
    assert(g_qs_cur == &g_qs[2] && S.tag == 333);
    // Forget active queue and inactive queue; freed slot gets reused
    vka_rp_queue_forget(3);
    assert(g_qs_cur == &g_qs_scratch && S.serial == 0);
    vka_rp_queue_forget(5);
    assert(g_qs[4].serial == 0);
    vka_rp_queue_activate(77);
    assert(g_qs_cur == &g_qs[2] && S.serial == 77);
    vka_rp_queue_activate(88);
    assert(g_qs_cur == &g_qs[4] && S.serial == 88);
    // Serial 0 switches to zeroed scratch without disturbing persisted slots
    vka_rp_queue_activate(0);
    assert(g_qs_cur == &g_qs_scratch && S.serial == 0 && S.tag == 0);
    vka_rp_queue_activate(77);
    assert(g_qs_cur == &g_qs[2] && S.serial == 77);
    printf("qstate OK\n");
    return 0;
}
'''
        out = build_and_run(code)
        self.assertIn('qstate OK', out)

    def test_microbenchmarks(self):
        code = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan_core.h>
#include "vka_gkey.h"
#include "vka_pwlist.h"
#include "vka_desctpl.inc"
#include "vka_bind.h"
#define VKA_BIND_FAST_STANDALONE
#include "vka_bind_fast.inc"

typedef struct { VkPipelineLayout layout; VkDescriptorSetLayout set0; int push; uint32_t ndesc; uint64_t id; const void *tpl; } vka_layout;
#include "vka_pso_cache.inc"

int vka_walk_stage(const vka_bstate *, int, const dmsh_vk_entry *, const dmsh_vk_bind *, uint32_t, uint64_t,
                   vka_read_fn, void *, vka_res *, int, int *, char *, size_t, uint64_t, int);

static inline uint64_t ns_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

typedef struct { void *sh[8]; VkPipelineLayout layout; vka_gkey k; } gkey_full;
typedef struct { uint64_t h; void *key; void *val; } ment;
typedef struct { ment *e; size_t cap, n, klen; } kmap;
static void *km_get(kmap *m, const void *key, uint64_t h) {
    for (size_t i = h & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
        if (!m->e[i].key) return NULL;
        if (m->e[i].h == h && !memcmp(m->e[i].key, key, m->klen)) return m->e[i].val;
    }
}
static void km_put(kmap *m, const void *key, uint64_t h, void *val) {
    if (2 * (m->n + 1) > m->cap) {
        size_t nc = m->cap ? 2 * m->cap : 256;
        ment *n = calloc(nc, sizeof *n);
        for (size_t i = 0; i < m->cap; i++) if (m->e[i].key) {
            size_t j = m->e[i].h & (nc - 1);
            while (n[j].key) j = (j + 1) & (nc - 1);
            n[j] = m->e[i];
        }
        free(m->e); m->e = n; m->cap = nc;
    }
    size_t j = h & (m->cap - 1);
    while (m->e[j].key) j = (j + 1) & (m->cap - 1);
    void *k = malloc(m->klen); memcpy(k, key, m->klen);
    m->e[j] = (ment){h, k, val}; m->n++;
}

static VkResult VKAPI_CALL noop_create_tpl(VkDevice d, const VkDescriptorUpdateTemplateCreateInfo *ci,
                                           const VkAllocationCallbacks *a, VkDescriptorUpdateTemplate *o) {
    (void)d; (void)ci; (void)a; *o = (VkDescriptorUpdateTemplate)0x1; return VK_SUCCESS;
}

static pthread_mutex_t g_bm_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile uint64_t g_sink;

// Faithfully model vka_enc.c's deep-copy + pointer fixups for vkCmdPushDescriptorSetKHR vs
// vka_enc_push_desc_tpl's single flat memcpy (noinline prevents dead-store elimination).
static uint8_t g_enc_buf[8192];
static __attribute__((noinline)) size_t sim_enc_push_writes(uint32_t n, const VkWriteDescriptorSet *w) {
    size_t off = (n * sizeof *w + 7u) & ~7u;
    VkWriteDescriptorSet *ww = (VkWriteDescriptorSet *)g_enc_buf;
    memcpy(ww, w, n * sizeof *w);
    for (uint32_t k = 0; k < n; k++) {
        if (w[k].pBufferInfo) {
            memcpy(g_enc_buf + off, w[k].pBufferInfo, sizeof(VkDescriptorBufferInfo));
            ww[k].pBufferInfo = (const VkDescriptorBufferInfo *)(g_enc_buf + off);
            ww[k].pImageInfo = NULL; ww[k].pTexelBufferView = NULL;
            off += sizeof(VkDescriptorBufferInfo);
        } else if (w[k].pImageInfo) {
            memcpy(g_enc_buf + off, w[k].pImageInfo, sizeof(VkDescriptorImageInfo));
            ww[k].pImageInfo = (const VkDescriptorImageInfo *)(g_enc_buf + off);
            ww[k].pBufferInfo = NULL; ww[k].pTexelBufferView = NULL;
            off += sizeof(VkDescriptorImageInfo);
        }
    }
    return off;
}
static __attribute__((noinline)) size_t sim_enc_push_tpl(const void *blob, uint32_t size) {
    memcpy(g_enc_buf, blob, size);
    return size;
}
static inline void push_words_ref(const VkWriteDescriptorSet *w, uint64_t out[4]) {
    out[0] = (uint64_t)w->dstBinding | ((uint64_t)w->dstArrayElement << 16) | ((uint64_t)w->descriptorType << 32) | ((uint64_t)w->descriptorCount << 48);
    if (w->pBufferInfo) { out[1] = (uint64_t)w->pBufferInfo->buffer; out[2] = w->pBufferInfo->offset; out[3] = w->pBufferInfo->range; }
    else if (w->pImageInfo) { out[1] = (uint64_t)w->pImageInfo->sampler; out[2] = (uint64_t)w->pImageInfo->imageView; out[3] = w->pImageInfo->imageLayout; }
    else { out[1] = 1; out[2] = 1; out[3] = 1; }
}

typedef struct { uint64_t serial; uint8_t pad[38904]; } big_qstate;
static big_qstate g_bq[8], g_bval;
static big_qstate *g_bcur = &g_bq[0];

int main(void) {
    vka_pso_rec_thread();

    // --- Benchmark 1: Lock-Free L2 PSO Cache vs g_mu + vka_pw_fnv + km_get (256-PSO working set) ---
    enum { NPSO = 256, ITERS = 400000 };
    const size_t klen = offsetof(gkey_full, k.va);
    gkey_full *keys = calloc(NPSO, sizeof *keys);
    kmap old_map = {.klen = klen};
    for (int i = 0; i < NPSO; i++) {
        keys[i].sh[0] = (void *)(uintptr_t)(0x10000 + i * 32);
        keys[i].sh[1] = (void *)(uintptr_t)(0x20000 + (i % 41) * 32);
        keys[i].layout = (VkPipelineLayout)(uintptr_t)(0x500 + (i % 16));
        keys[i].k.ncolor = 2; keys[i].k.cfmt[0] = 37; keys[i].k.topo = (uint8_t)(i & 3);
        VkPipeline p = (VkPipeline)(uintptr_t)(0xF0000 + i);
        km_put(&old_map, &keys[i], vka_pw_fnv(&keys[i], klen, 1469598103934665603ull), (void *)p);
        uint64_t lh = vka_wyhash(&keys[i], klen);
        vka_l2_gfx_insert(&keys[i], klen, lh, (void *)p, p, vka_pso_gen_load(), 1);
    }
    uint64_t t0 = ns_now(), acc = 0;
    for (int it = 0; it < ITERS; it++) {
        const gkey_full *fk = &keys[(it * 13) & (NPSO - 1)];
        uint64_t h = vka_pw_fnv(fk, klen, 1469598103934665603ull);
        pthread_mutex_lock(&g_bm_mu);
        void *v = km_get(&old_map, fk, h);
        pthread_mutex_unlock(&g_bm_mu);
        acc += (uintptr_t)v;
    }
    double old_pso_ns = (double)(ns_now() - t0) / ITERS;

    t0 = ns_now();
    for (int it = 0; it < ITERS; it++) {
        const gkey_full *fk = &keys[(it * 13) & (NPSO - 1)];
        uint64_t lh = 0;
        vka_l2_gfx_ent *e = vka_l2_gfx_lookup(fk, klen, &lh);
        uint32_t gen = vka_pso_gen_load();
        acc += (uintptr_t)(e && e->finalized && e->gen == gen ? e->p : VK_NULL_HANDLE);
    }
    double new_pso_ns = (double)(ns_now() - t0) / ITERS;

    // --- Benchmark 2: Flat Descriptor Template Pack + Dedup + Enc vs VkWriteDescriptorSet + push_words + Enc (24 desc) ---
    enum { NDESC = 24, DITERS = 300000 };
    vka_tpl_bind tb[NDESC];
    for (int i = 0; i < NDESC; i++) {
        tb[i] = (vka_tpl_bind){(uint16_t)i, 1, (uint8_t)(i < 8 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)};
    }
    vka_desctpl *tpl = vka_desctpl_create((VkDevice)1, noop_create_tpl, (VkPipelineLayout)1, tb, NDESC, -1, 0, NULL);
    assert(tpl && tpl->data_size == NDESC * 24);
    VkWriteDescriptorSet ww[NDESC];
    VkDescriptorBufferInfo bi[NDESC];
    VkDescriptorImageInfo ii[NDESC];
    uint64_t pd_old[2 + 4 * NDESC];
    uint64_t pd_tmp[2 + 4 * NDESC];
    memset(pd_old, 0, sizeof pd_old);
    t0 = ns_now();
    for (int it = 0; it < DITERS; it++) {
        pd_tmp[0] = 1; pd_tmp[1] = NDESC;
        for (int i = 0; i < NDESC; i++) {
            ww[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = (uint32_t)i, .descriptorCount = 1, .descriptorType = (VkDescriptorType)tb[i].desc};
            if (i < 8) {
                bi[i] = (VkDescriptorBufferInfo){(VkBuffer)0x100, (VkDeviceSize)((it >> 1) & 1 ? 256 : 512) * (uint32_t)(i + 1), 256};
                ww[i].pBufferInfo = &bi[i];
            } else {
                ii[i] = (VkDescriptorImageInfo){(VkSampler)0x200, (VkImageView)(uintptr_t)(0x300 + i), VK_IMAGE_LAYOUT_GENERAL};
                ww[i].pImageInfo = &ii[i];
            }
            push_words_ref(&ww[i], &pd_tmp[2 + 4 * i]);
        }
        if (memcmp(pd_old, pd_tmp, sizeof pd_tmp) != 0) {
            memcpy(pd_old, pd_tmp, sizeof pd_tmp);
            acc += sim_enc_push_writes(NDESC, ww);
        }
    }
    double old_desc_ns = (double)(ns_now() - t0) / DITERS;

    vka_pd_tpl_slot pd_tpl = {0};
    size_t pd_n = 0;
    _Alignas(16) uint8_t blob[VKA_TPL_MAX_BYTES];
    t0 = ns_now();
    for (int it = 0; it < DITERS; it++) {
        for (int i = 0; i < NDESC; i++) {
            uint32_t off = 0;
            if (i < 8) {
                vka_desctpl_offset(tpl, (uint32_t)i, 0, VKA_TPL_BUF, &off);
                vka_desctpl_write_buf(blob, off, (VkBuffer)0x100, (VkDeviceSize)((it >> 1) & 1 ? 256 : 512) * (uint32_t)(i + 1), 256);
            } else {
                vka_desctpl_offset(tpl, (uint32_t)i, 0, VKA_TPL_IMG, &off);
                vka_desctpl_write_img(blob, off, (VkSampler)0x200, (VkImageView)(uintptr_t)(0x300 + i), VK_IMAGE_LAYOUT_GENERAL);
            }
        }
        if (!vka_pd_tpl_dedup(&pd_tpl, &pd_n, tpl, blob, tpl->data_size, 1)) {
            acc += sim_enc_push_tpl(blob, tpl->data_size);
        }
    }
    double new_desc_ns = (double)(ns_now() - t0) / DITERS;

    // --- Benchmark 3: Cached Stage Walk + UBO Patch vs Full Walk (16 bindings) ---
    dmsh_vk_bind wb[16];
    for (int i = 0; i < 16; i++) {
        wb[i] = (dmsh_vk_bind){
            .binding = (uint16_t)i,
            .kind = (uint8_t)(i < 4 ? DMSH_VK_KIND_CBUF : DMSH_VK_KIND_TEX),
            .desc = (uint8_t)(i < 4 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER),
            .reg = (int8_t)(i < 4 ? i : i - 4),
            .skind = (uint8_t)(i < 4 ? 0 : DMSH_VK_KIND_SAMP_TEX),
            .sreg = (int8_t)(i < 4 ? 0 : i - 4),
            .count = 1, .dim = 1
        };
    }
    dmsh_vk_entry we = {.bind_count = 16};
    vka_sh_bmeta bm; vka_sh_bmeta_build(&we, wb, &bm);
    vka_bstate bs = {.tex_base = 100, .samp_base = 20};
    for (int i = 0; i < 12; i++) bs.tex[1][i] = vka_direct_handle((1u << 20) | (uint32_t)(i + 1), (1u << 20) | (uint32_t)(i + 1));
    vka_res wr[16];
    vka_walk_stage(&bs, 1, &we, wb, 16, 16, NULL, NULL, wr, 16, NULL, NULL, 0, 1, 0);
    t0 = ns_now();
    for (int it = 0; it < DITERS; it++) {
        bs.ubo[1][0] = (vka_range){0x10000ull + (uint64_t)it * 64ull, 256};
        int n = vka_walk_stage(&bs, 1, &we, wb, 16, 16, NULL, NULL, wr, 16, NULL, NULL, 0, 1, 0);
        acc += wr[0].addr + (uint64_t)n;
    }
    double old_walk_ns = (double)(ns_now() - t0) / DITERS;
    t0 = ns_now();
    for (int it = 0; it < DITERS; it++) {
        bs.ubo[1][0] = (vka_range){0x10000ull + (uint64_t)it * 64ull, 256};
        vka_walk_patch_cbufs(&bm, &bs, 1, wr);
        acc += wr[0].addr;
    }
    double new_walk_ns = (double)(ns_now() - t0) / DITERS;

    // --- Benchmark 4: Zero-Copy Pointer qstate Switch vs 76 KiB Struct Copy ---
    enum { QITERS = 200000 };
    for (int i = 0; i < 8; i++) g_bq[i].serial = (uint64_t)(i + 1);
    g_bval = g_bq[0];
    t0 = ns_now();
    for (int it = 0; it < QITERS; it++) {
        int dst = it & 7, src = (int)(g_bval.serial - 1);
        if (src != dst) { g_bq[src] = g_bval; g_bval = g_bq[dst]; }
        acc += g_bval.serial;
    }
    double old_q_ns = (double)(ns_now() - t0) / QITERS;
    t0 = ns_now();
    for (int it = 0; it < QITERS; it++) {
        int dst = it & 7;
        g_bcur = &g_bq[dst];
        acc += g_bcur->serial;
    }
    double new_q_ns = (double)(ns_now() - t0) / QITERS;

    // --- Benchmark 5: Lock-Free L2 Layout Cache (72 B) vs g_mu + FNV + km_get ---
    enum { NLAY = 128 };
    uint8_t lkeys[NLAY][72];
    kmap old_lmap = {.klen = 72};
    for (int i = 0; i < NLAY; i++) {
        memset(lkeys[i], 0, 72);
        uint64_t a = 0x10000ull + (uint64_t)i * 64, b = 0x20000ull + (uint64_t)(i % 31) * 64;
        memcpy(lkeys[i], &a, 8); memcpy(lkeys[i] + 8, &b, 8);
        vka_layout *lv = calloc(1, sizeof *lv);
        lv->layout = (VkPipelineLayout)(uintptr_t)(0x5000 + i); lv->push = 1; lv->ndesc = 16;
        km_put(&old_lmap, lkeys[i], vka_pw_fnv(lkeys[i], 72, 1469598103934665603ull), lv);
        vka_l2_lay_insert(lkeys[i], vka_wyhash72(lkeys[i]), lv);
    }
    t0 = ns_now();
    for (int it = 0; it < ITERS; it++) {
        const uint8_t *lk = lkeys[(it * 7) & (NLAY - 1)];
        uint64_t h = vka_pw_fnv(lk, 72, 1469598103934665603ull);
        pthread_mutex_lock(&g_bm_mu);
        vka_layout *v = km_get(&old_lmap, lk, h);
        pthread_mutex_unlock(&g_bm_mu);
        acc += (uintptr_t)v->layout;
    }
    double old_lay_ns = (double)(ns_now() - t0) / ITERS;
    t0 = ns_now();
    for (int it = 0; it < ITERS; it++) {
        const uint8_t *lk = lkeys[(it * 7) & (NLAY - 1)];
        uint64_t lh = 0; vka_layout out;
        int ok = vka_l2_lay_lookup(lk, &lh, &out);
        acc += ok ? (uintptr_t)out.layout : 0;
    }
    double new_lay_ns = (double)(ns_now() - t0) / ITERS;

    // --- Benchmark 6: Batched Writable SSBO gw_opaque (8 SSBOs -> 1 mutex pair vs 8 mutex pairs) ---
    static pthread_mutex_t g_bm_tmu = PTHREAD_MUTEX_INITIALIZER;
    enum { GW_ITERS = 200000 };
    t0 = ns_now();
    for (int it = 0; it < GW_ITERS; it++) {
        for (int s = 0; s < 8; s++) {
            pthread_mutex_lock(&g_bm_mu); acc += (uint64_t)s; pthread_mutex_unlock(&g_bm_mu);
            pthread_mutex_lock(&g_bm_tmu); acc += (uint64_t)it; pthread_mutex_unlock(&g_bm_tmu);
        }
    }
    double old_gw_ns = (double)(ns_now() - t0) / GW_ITERS;
    t0 = ns_now();
    for (int it = 0; it < GW_ITERS; it++) {
        vka_gw_batch b = {.n = 0};
        for (int s = 0; s < 8; s++) vka_gw_batch_add(&b, 0x100000ull + (uint64_t)s * 4096ull, 4096, NULL);
        pthread_mutex_lock(&g_bm_mu);
        for (uint32_t s = 0; s < b.n; s++) acc += b.r[s].addr;
        pthread_mutex_unlock(&g_bm_mu);
        pthread_mutex_lock(&g_bm_tmu);
        for (uint32_t s = 0; s < b.n; s++) acc += b.r[s].size;
        pthread_mutex_unlock(&g_bm_tmu);
    }
    double new_gw_ns = (double)(ns_now() - t0) / GW_ITERS;

    g_sink = acc;
    printf("BENCH pso_lookup: old=%.1f ns new=%.1f ns speedup=%.2fx\n", old_pso_ns, new_pso_ns, old_pso_ns / (new_pso_ns > 0.01 ? new_pso_ns : 0.01));
    printf("BENCH lay_lookup: old=%.1f ns new=%.1f ns speedup=%.2fx\n", old_lay_ns, new_lay_ns, old_lay_ns / (new_lay_ns > 0.01 ? new_lay_ns : 0.01));
    printf("BENCH desc_pack:  old=%.1f ns new=%.1f ns speedup=%.2fx\n", old_desc_ns, new_desc_ns, old_desc_ns / (new_desc_ns > 0.01 ? new_desc_ns : 0.01));
    printf("BENCH stage_walk: old=%.1f ns new=%.1f ns speedup=%.2fx\n", old_walk_ns, new_walk_ns, old_walk_ns / (new_walk_ns > 0.01 ? new_walk_ns : 0.01));
    printf("BENCH gw_batch8:  old=%.1f ns new=%.1f ns speedup=%.2fx\n", old_gw_ns, new_gw_ns, old_gw_ns / (new_gw_ns > 0.01 ? new_gw_ns : 0.01));
    printf("BENCH qstate_sw:  old=%.1f ns new=%.1f ns speedup=%.2fx\n", old_q_ns, new_q_ns, old_q_ns / (new_q_ns > 0.01 ? new_q_ns : 0.01));
    fflush(stdout);

    // Sanity assertions: every optimization must be strictly faster than baseline
    assert(new_pso_ns < old_pso_ns);
    assert(new_lay_ns < old_lay_ns);
    assert(new_desc_ns < old_desc_ns);
    assert(new_walk_ns < old_walk_ns);
    assert(new_gw_ns < old_gw_ns);
    assert(new_q_ns < old_q_ns);
    free(tpl);
    for (size_t i = 0; i < old_map.cap; i++) free(old_map.e[i].key);
    free(old_map.e);
    for (size_t i = 0; i < old_lmap.cap; i++) { free(old_lmap.e[i].key); free(old_lmap.e[i].val); }
    free(old_lmap.e);
    free(keys);
    return 0;
}
'''
        out = build_and_run(code, VK / 'vka_bind.c', opt='-O3', sanitize=False)
        print('\n' + out.strip())
        self.assertIn('BENCH pso_lookup:', out)
        self.assertIn('BENCH desc_pack:', out)
        self.assertIn('BENCH stage_walk:', out)
        self.assertIn('BENCH qstate_sw:', out)


if __name__ == '__main__':
    unittest.main()
