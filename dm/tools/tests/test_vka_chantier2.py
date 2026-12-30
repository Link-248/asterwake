"""Chantier 2 verification: lock-free SPSC encoder ring, compact records, scratch sub-allocator, and draw/compute fast helpers."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
VKA_DIR = ROOT / "dm/gfx/vk_android"
VK_INC = ROOT / "dm/third_party/vulkan-headers/include"


def _compiler_supports_tsan() -> bool:
    if not shutil.which("cc"):
        return False
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.c"
        exe = Path(tmp) / "t"
        src.write_text("int main(void) { return 0; }\n")
        r = subprocess.run(["cc", "-fsanitize=thread", str(src), "-o", str(exe)],
                           capture_output=True)
        return r.returncode == 0


class Chantier2EncoderAndFastPath(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "C compiler required")
    def test_vka_enc_full_compile_compact_records_and_pace_bucketing(self):
        """Compile the full production vka_enc.c and verify record round-trips, compact push savings, and pace bucketing."""
        mock_vka_h = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include <pthread.h>
#include <vulkan/vulkan_core.h>

#if defined(__APPLE__)
static inline int mock_gettid(void) { uint64_t tid = 0; pthread_threadid_np(NULL, &tid); return (int)(tid & 0x7fffffff); }
#define gettid() mock_gettid()
#define pthread_setname_np(th, nm) pthread_setname_np(nm)
#endif

typedef struct {
    PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier;
    PFN_vkCmdCopyBuffer vkCmdCopyBuffer;
    PFN_vkCmdUpdateBuffer vkCmdUpdateBuffer;
    PFN_vkCmdFillBuffer vkCmdFillBuffer;
    PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage;
    PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer;
    PFN_vkCmdCopyImage vkCmdCopyImage;
    PFN_vkCmdBlitImage vkCmdBlitImage;
    PFN_vkCmdResolveImage vkCmdResolveImage;
    PFN_vkCmdClearColorImage vkCmdClearColorImage;
    PFN_vkCmdClearDepthStencilImage vkCmdClearDepthStencilImage;
    PFN_vkCmdClearAttachments vkCmdClearAttachments;
    PFN_vkCmdBeginRendering vkCmdBeginRendering;
    PFN_vkCmdEndRendering vkCmdEndRendering;
    PFN_vkCmdBeginRenderPass vkCmdBeginRenderPass;
    PFN_vkCmdEndRenderPass vkCmdEndRenderPass;
    PFN_vkCmdBindPipeline vkCmdBindPipeline;
    PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets;
    PFN_vkCmdBindVertexBuffers2 vkCmdBindVertexBuffers2;
    PFN_vkCmdBindIndexBuffer vkCmdBindIndexBuffer;
    PFN_vkCmdDraw vkCmdDraw;
    PFN_vkCmdDrawIndexed vkCmdDrawIndexed;
    PFN_vkCmdDrawIndirect vkCmdDrawIndirect;
    PFN_vkCmdDrawIndexedIndirect vkCmdDrawIndexedIndirect;
    PFN_vkCmdDispatch vkCmdDispatch;
    PFN_vkCmdDispatchIndirect vkCmdDispatchIndirect;
    PFN_vkCmdDispatchBase vkCmdDispatchBase;
    PFN_vkCmdSetViewport vkCmdSetViewport;
    PFN_vkCmdSetScissor vkCmdSetScissor;
    PFN_vkCmdSetDiscardRectangleEXT vkCmdSetDiscardRectangleEXT;
    PFN_vkCmdSetSampleLocationsEXT vkCmdSetSampleLocationsEXT;
    PFN_vkCmdSetCullMode vkCmdSetCullMode;
    PFN_vkCmdSetFrontFace vkCmdSetFrontFace;
    PFN_vkCmdSetPrimitiveTopology vkCmdSetPrimitiveTopology;
    PFN_vkCmdSetDepthTestEnable vkCmdSetDepthTestEnable;
    PFN_vkCmdSetDepthWriteEnable vkCmdSetDepthWriteEnable;
    PFN_vkCmdSetDepthCompareOp vkCmdSetDepthCompareOp;
    PFN_vkCmdSetDepthBoundsTestEnable vkCmdSetDepthBoundsTestEnable;
    PFN_vkCmdSetDepthBounds vkCmdSetDepthBounds;
    PFN_vkCmdSetStencilTestEnable vkCmdSetStencilTestEnable;
    PFN_vkCmdSetStencilOp vkCmdSetStencilOp;
    PFN_vkCmdSetStencilCompareMask vkCmdSetStencilCompareMask;
    PFN_vkCmdSetStencilWriteMask vkCmdSetStencilWriteMask;
    PFN_vkCmdSetStencilReference vkCmdSetStencilReference;
    PFN_vkCmdSetDepthBias vkCmdSetDepthBias;
    PFN_vkCmdSetDepthBiasEnable vkCmdSetDepthBiasEnable;
    PFN_vkCmdSetRasterizerDiscardEnable vkCmdSetRasterizerDiscardEnable;
    PFN_vkCmdSetPrimitiveRestartEnable vkCmdSetPrimitiveRestartEnable;
    PFN_vkCmdSetBlendConstants vkCmdSetBlendConstants;
    PFN_vkCmdSetLineWidth vkCmdSetLineWidth;
    PFN_vkCmdSetSampleMaskEXT vkCmdSetSampleMaskEXT;
    PFN_vkCmdSetFragmentShadingRateKHR vkCmdSetFragmentShadingRateKHR;
    PFN_vkCmdPushDescriptorSetKHR vkCmdPushDescriptorSetKHR;
    PFN_vkCmdSetVertexInputEXT vkCmdSetVertexInputEXT;
    PFN_vkCmdPushConstants vkCmdPushConstants;
    PFN_vkCmdDrawMeshTasksEXT vkCmdDrawMeshTasksEXT;
    PFN_vkCmdDrawMeshTasksIndirectEXT vkCmdDrawMeshTasksIndirectEXT;
    PFN_vkCmdDrawIndirectCount vkCmdDrawIndirectCount;
    PFN_vkCmdDrawIndexedIndirectCount vkCmdDrawIndexedIndirectCount;
    PFN_vkCmdBeginQuery vkCmdBeginQuery;
    PFN_vkCmdEndQuery vkCmdEndQuery;
} vk_tbl_t;

extern vk_tbl_t vk;
extern int vka_gp_active;
int vka_hung(void);
int vka_nan_on(void);
int vka_texstats_on(void);
void vka_fp_host(const char *name);
void vka_rp_crash_note(uint64_t rp);
void dm_fault_explain_register(void (*fn)(void *));
void vka_enc_install(void);
void vka_enc_start(VkCommandBuffer cb);
void vka_enc_stop(void);
void vka_enc_sync(void);
void vka_enc_pace(char *b, size_t n, double frames);
void vka_enc_stats(char *b, size_t n, double frames);

#define VKA_ENV(k, d) (d)
#define VRED(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); abort(); } while (0)
#define VLOGQ(cat, ...) ((void)0)
'''
        driver = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vka_enc.h"
#define __ANDROID__ 1
#include "vka_enc.c"

vk_tbl_t vk;
int vka_gp_active = 0;
int vka_hung(void) { return 0; }
int vka_nan_on(void) { return 0; }
int vka_texstats_on(void) { return 0; }
void vka_fp_host(const char *name) { (void)name; }
void vka_rp_crash_note(uint64_t rp) { (void)rp; }
void dm_fault_explain_register(void (*fn)(void *)) { (void)fn; }
void vka_perf_thread(int nice) { (void)nice; }

static _Atomic int g_push_calls, g_vb_calls, g_mesh_ind_calls, g_rend_calls, g_misc_calls;
static VkCommandBuffer g_expect_cb = (VkCommandBuffer)(uintptr_t)0x12340000ull;

static void VKAPI_CALL d_push(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t set, uint32_t n, const VkWriteDescriptorSet *w) {
    assert(cb == g_expect_cb && l == (VkPipelineLayout)(uintptr_t)0xabc0ull);
    int call = atomic_fetch_add(&g_push_calls, 1);
    if (call == 0) {
        // Compact fast path: 4 heterogeneous single-descriptor writes.
        assert(bp == VK_PIPELINE_BIND_POINT_GRAPHICS && set == 0 && n == 4);
        assert(w[0].dstBinding == 2 && w[0].dstArrayElement == 0 && w[0].descriptorCount == 1 && w[0].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
        assert(w[0].pBufferInfo->buffer == (VkBuffer)(uintptr_t)0x101 && w[0].pBufferInfo->offset == 64 && w[0].pBufferInfo->range == 512);
        assert(w[1].dstBinding == 5 && w[1].dstArrayElement == 3 && w[1].descriptorCount == 1 && w[1].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        assert(w[1].pImageInfo->sampler == (VkSampler)(uintptr_t)0x202 && w[1].pImageInfo->imageView == (VkImageView)(uintptr_t)0x303 && w[1].pImageInfo->imageLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        assert(w[2].dstBinding == 9 && w[2].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && *w[2].pTexelBufferView == (VkBufferView)(uintptr_t)0x404);
        assert(w[3].dstBinding == 12 && w[3].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && w[3].pBufferInfo->buffer == (VkBuffer)(uintptr_t)0x505 && w[3].pBufferInfo->offset == 128 && w[3].pBufferInfo->range == 2048);
    } else if (call == 1) {
        // General slow path: descriptorCount == 2.
        assert(bp == VK_PIPELINE_BIND_POINT_COMPUTE && set == 0 && n == 1 && w[0].descriptorCount == 2);
        assert(w[0].pBufferInfo[0].buffer == (VkBuffer)(uintptr_t)0x601 && w[0].pBufferInfo[1].buffer == (VkBuffer)(uintptr_t)0x602);
        assert(w[0].pBufferInfo[1].offset == 256 && w[0].pBufferInfo[1].range == 1024);
    } else if (call == 2) {
        // Fallback path: non-NULL pNext -> synced and called directly.
        assert(w[0].pNext != NULL && n == 1);
    }
}

static void VKAPI_CALL d_vb(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o, const VkDeviceSize *sz, const VkDeviceSize *st) {
    assert(cb == g_expect_cb && first == 1 && n == 2);
    assert(b[0] == (VkBuffer)(uintptr_t)0x701 && b[1] == (VkBuffer)(uintptr_t)0x702);
    assert(o[0] == 16 && o[1] == 32);
    int call = atomic_fetch_add(&g_vb_calls, 1);
    if (call == 0) { assert(sz == NULL && st == NULL); }
    else if (call == 1) { assert(sz != NULL && sz[0] == 100 && sz[1] == 200 && st == NULL); }
    else if (call == 2) { assert(sz != NULL && st != NULL && st[0] == 24 && st[1] == 48); }
}

static void VKAPI_CALL d_mesh_ind(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t st) {
    assert(cb == g_expect_cb && b == (VkBuffer)(uintptr_t)0x909 && o == 4096 && n == 7 && st == 16);
    atomic_fetch_add(&g_mesh_ind_calls, 1);
}

static void VKAPI_CALL d_rend(VkCommandBuffer cb, const VkRenderingInfo *ri) {
    assert(cb == g_expect_cb && ri->colorAttachmentCount == 1);
    assert(ri->pColorAttachments[0].imageView == (VkImageView)(uintptr_t)0x801);
    int call = atomic_fetch_add(&g_rend_calls, 1);
    if (call == 0) { assert(ri->pDepthAttachment == NULL && ri->pStencilAttachment == NULL); }
    else { assert(ri->pDepthAttachment != NULL && ri->pDepthAttachment->imageView == (VkImageView)(uintptr_t)0x802 && ri->pStencilAttachment == NULL); }
}

static void VKAPI_CALL d_depth_bounds(VkCommandBuffer cb, float lo, float hi) {
    assert(cb == g_expect_cb && fabsf(lo - 0.25f) < 1e-6f && fabsf(hi - 0.75f) < 1e-6f);
    atomic_fetch_add(&g_misc_calls, 1);
}
static void VKAPI_CALL d_fsr(VkCommandBuffer cb, const VkExtent2D *e, const VkFragmentShadingRateCombinerOpKHR op[2]) {
    assert(cb == g_expect_cb && e->width == 2 && e->height == 4 && op[0] == VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR && op[1] == VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MAX_KHR);
    atomic_fetch_add(&g_misc_calls, 1);
}
static void VKAPI_CALL d_smask(VkCommandBuffer cb, VkSampleCountFlagBits s, const VkSampleMask *m) {
    assert(cb == g_expect_cb && s == VK_SAMPLE_COUNT_64_BIT && m[0] == 0x12345678u && m[1] == 0x9abcdef0u);
    atomic_fetch_add(&g_misc_calls, 1);
}
static void VKAPI_CALL d_disp_base(VkCommandBuffer cb, uint32_t bx, uint32_t by, uint32_t bz, uint32_t x, uint32_t y, uint32_t z) {
    assert(cb == g_expect_cb && bx == 1 && by == 2 && bz == 3 && x == 4 && y == 5 && z == 6);
    atomic_fetch_add(&g_misc_calls, 1);
}

int main(void) {
    vk.vkCmdPushDescriptorSetKHR = d_push;
    vk.vkCmdBindVertexBuffers2 = d_vb;
    vk.vkCmdDrawMeshTasksIndirectEXT = d_mesh_ind;
    vk.vkCmdBeginRendering = d_rend;
    vk.vkCmdSetDepthBounds = d_depth_bounds;
    vk.vkCmdSetFragmentShadingRateKHR = d_fsr;
    vk.vkCmdSetSampleMaskEXT = d_smask;
    vk.vkCmdDispatchBase = d_disp_base;

    vka_enc_install();
    vka_enc_start(g_expect_cb);

    // 1) Compact push descriptor fast path (4 writes -> sizeof(r_push) + 4*32 = 168 B vs legacy 40 + 4*64 + 4*24 = 392 B!)
    uint64_t ph0 = g_enc.ph;
    VkDescriptorBufferInfo bi0 = {(VkBuffer)(uintptr_t)0x101, 64, 512};
    VkDescriptorImageInfo  ii1 = {(VkSampler)(uintptr_t)0x202, (VkImageView)(uintptr_t)0x303, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkBufferView           bv2 = (VkBufferView)(uintptr_t)0x404;
    VkDescriptorBufferInfo bi3 = {(VkBuffer)(uintptr_t)0x505, 128, 2048};
    VkWriteDescriptorSet ws[4] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, NULL, &bi0, NULL},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 5, 3, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii1, NULL, NULL},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 9, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, NULL, NULL, &bv2},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 12, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi3, NULL},
    };
    vk.vkCmdPushDescriptorSetKHR(g_expect_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipelineLayout)(uintptr_t)0xabc0ull, 0, 4, ws);
    uint64_t compact_bytes = g_enc.ph - ph0;
    assert(compact_bytes == A8(sizeof(r_push)) + 4 * sizeof(vka_enc_push1));
    assert(compact_bytes * 2 < 4 * (sizeof(VkWriteDescriptorSet) + sizeof(VkDescriptorBufferInfo)));

    // 2) Slow path (descriptorCount == 2)
    VkDescriptorBufferInfo bi2[2] = {
        {(VkBuffer)(uintptr_t)0x601, 0, 512},
        {(VkBuffer)(uintptr_t)0x602, 256, 1024},
    };
    VkWriteDescriptorSet ws_slow = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 0, 0, 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, bi2, NULL};
    vk.vkCmdPushDescriptorSetKHR(g_expect_cb, VK_PIPELINE_BIND_POINT_COMPUTE, (VkPipelineLayout)(uintptr_t)0xabc0ull, 0, 1, &ws_slow);

    // 3) Fallback path (pNext != NULL)
    int dummy_next = 1;
    VkWriteDescriptorSet ws_fb = ws[0];
    ws_fb.pNext = &dummy_next;
    vk.vkCmdPushDescriptorSetKHR(g_expect_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipelineLayout)(uintptr_t)0xabc0ull, 0, 1, &ws_fb);

    // 4) Compact BindVertexBuffers2 (NULL sz/st omitted)
    VkBuffer vbs[2] = {(VkBuffer)(uintptr_t)0x701, (VkBuffer)(uintptr_t)0x702};
    VkDeviceSize vbo[2] = {16, 32}, vbsz[2] = {100, 200}, vbst[2] = {24, 48};
    uint64_t vb_p0 = g_enc.ph;
    vk.vkCmdBindVertexBuffers2(g_expect_cb, 1, 2, vbs, vbo, NULL, NULL);
    uint64_t vb_null_bytes = g_enc.ph - vb_p0;
    uint64_t vb_p1 = g_enc.ph;
    vk.vkCmdBindVertexBuffers2(g_expect_cb, 1, 2, vbs, vbo, vbsz, NULL);
    uint64_t vb_sz_bytes = g_enc.ph - vb_p1;
    vk.vkCmdBindVertexBuffers2(g_expect_cb, 1, 2, vbs, vbo, vbsz, vbst);
    assert(vb_null_bytes + 2 * sizeof(VkDeviceSize) == vb_sz_bytes);

    // 5) Compact BeginRendering (NULL depth/stencil omitted)
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = (VkImageView)(uintptr_t)0x801};
    VkRenderingAttachmentInfo da = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = (VkImageView)(uintptr_t)0x802};
    VkRenderingInfo ri0 = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    VkRenderingInfo ri1 = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da};
    vk.vkCmdBeginRendering(g_expect_cb, &ri0);
    vk.vkCmdBeginRendering(g_expect_cb, &ri1);

    // 6) Compact dynamic states + DispatchBase + DrawMeshTasksIndirectEXT
    vk.vkCmdSetDepthBounds(g_expect_cb, 0.25f, 0.75f);
    VkExtent2D fsr_e = {2, 4};
    VkFragmentShadingRateCombinerOpKHR fsr_op[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MAX_KHR};
    vk.vkCmdSetFragmentShadingRateKHR(g_expect_cb, &fsr_e, fsr_op);
    VkSampleMask sm[2] = {0x12345678u, 0x9abcdef0u};
    vk.vkCmdSetSampleMaskEXT(g_expect_cb, VK_SAMPLE_COUNT_64_BIT, sm);
    vk.vkCmdDispatchBase(g_expect_cb, 1, 2, 3, 4, 5, 6);

    // Reset pace counters before firing DrawMeshTasksIndirectEXT so pace string isolates it cleanly.
    vka_enc_sync();
    char pace[512];
    vka_enc_pace(pace, sizeof pace, 1.0);
    for (int i = 0; i < 32; i++)
        vk.vkCmdDrawMeshTasksIndirectEXT(g_expect_cb, (VkBuffer)(uintptr_t)0x909, 4096, 7, 16);

    vka_enc_stop();

    assert(atomic_load(&g_push_calls) == 3);
    assert(atomic_load(&g_vb_calls) == 3);
    assert(atomic_load(&g_rend_calls) == 2);
    assert(atomic_load(&g_misc_calls) == 4);
    assert(atomic_load(&g_mesh_ind_calls) == 32);

    vka_enc_pace(pace, sizeof pace, 1.0);
    assert(strstr(pace, "draws ") != NULL);
    assert(strstr(pace, "(32)") != NULL);
    assert(strstr(pace, "dynamic state") == NULL);
    printf("vka_enc full compile + compact push (%llu B) + pace bucketing ('%s') OK\n",
           (unsigned long long)compact_bytes, pace);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            (t / "vka.h").write_text(mock_vka_h)
            (t / "vka_enc.c").write_text((VKA_DIR / "vka_enc.c").read_text())
            src = t / "test_enc_full.c"
            exe = t / "test_enc_full"
            src.write_text(driver)
            subprocess.run([
                "cc", "-O2", "-g", "-std=gnu11", "-Wall", "-Wextra",
                "-Wno-unused-function", "-Wno-unused-parameter", "-Werror",
                "-I", str(t), "-I", str(VKA_DIR), "-I", str(VK_INC),
                "-pthread", "-fsanitize=address,undefined",
                str(src), "-o", str(exe)
            ], check=True)
            subprocess.run([str(exe)], timeout=20, check=True)

    @unittest.skipUnless(shutil.which("cc"), "C compiler required")
    def test_spsc_ring_stress_tsan_asan_and_no_seq_cst(self):
        """Stress SPSC ring across millions of records, wraps, and sleep/wake cycles under ASan+UBSan and TSan."""
        # Source hygiene check: zero memory_order_seq_cst in non-comment code of vka_enc.h or vka_enc.c.
        def strip_line_comments(text: str) -> str:
            return "\n".join(line.split("//", 1)[0] for line in text.splitlines())
        enc_h = strip_line_comments((VKA_DIR / "vka_enc.h").read_text())
        enc_c = strip_line_comments((VKA_DIR / "vka_enc.c").read_text())
        self.assertNotIn("memory_order_seq_cst", enc_h)
        self.assertNotIn("memory_order_seq_cst", enc_c)
        self.assertNotIn("clock_gettime", enc_c)

        stress_c = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "vka_enc.h"

enum { TEST_RING = 64u << 10 }; // small 64 KiB ring -> thousands of wraps & producer stalls

static vka_enc_ring g_r;
static _Atomic int g_stop;
static _Atomic uint64_t g_consumed;
static _Atomic uint64_t g_sleep_wakes;

static void on_stall(void *ctx, uint64_t want, uint64_t el_ns) {
    (void)ctx;
    if (el_ns > 2000000000ull) {
        fprintf(stderr, "LOST WAKEUP in producer wait_tail: want=%llu tail=%llu head=%llu el_ms=%.1f\n",
                (unsigned long long)want, (unsigned long long)vka_enc_tail_pos(&g_r),
                (unsigned long long)vka_enc_head_pos(&g_r), el_ns / 1e6);
        abort();
    }
}

static void on_timeout(void *ctx, uint64_t h, uint64_t t) {
    (void)ctx;
    fprintf(stderr, "LOST WAKEUP in consumer wait_head: head=%llu tail=%llu\n",
            (unsigned long long)h, (unsigned long long)t);
    abort();
}

static uint64_t mix64(uint64_t x) {
    x ^= x >> 30; x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27; x *= UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static void *consumer(void *arg) {
    (void)arg;
    uint64_t t = 0, tpub = 0, seq = 0;
    uint8_t *ring = g_r.ring;
    size_t mask = g_r.mask;
    for (;;) {
        uint64_t h = vka_enc_wait_head(&g_r, t, &g_stop, on_timeout, NULL);
        if (h == t) break;
        while (t != h) {
            const vka_enc_hdr *r = (const vka_enc_hdr *)(ring + (t & mask));
            assert(r->size >= sizeof(vka_enc_hdr) && (r->size & 7u) == 0);
            if (r->id != VKA_ENC_WRAP) {
                assert(r->id == VKA_ENC_CALL);
                size_t words = (r->size - sizeof *r) / sizeof(uint64_t);
                const uint64_t *p = (const uint64_t *)(r + 1);
                assert(words >= 1 && p[0] == seq);
                uint64_t base = mix64(seq);
                for (size_t i = 1; i < words; i++) {
                    if (p[i] != (base ^ (UINT64_C(0x9e3779b97f4a7c15) * i))) {
                        fprintf(stderr, "TORN READ seq=%llu word=%zu\n", (unsigned long long)seq, i);
                        abort();
                    }
                }
                seq++;
                // Periodically slow down briefly to force producer wait_tail futex sleep/wakes.
                if ((seq & 4095u) == 13u) {
                    struct timespec ts = {0, 25000}; // 25 us
                    nanosleep(&ts, NULL);
                }
            }
            t += r->size;
            uint32_t every = atomic_load_explicit(&g_r.tail_every, memory_order_relaxed);
            if (t == h || t - tpub >= every || (t - tpub >= 1024 && atomic_load_explicit(&g_r.pwait, memory_order_relaxed))) {
                atomic_store_explicit(&g_consumed, seq, memory_order_release);
                tpub = t;
                vka_enc_publish_tail(&g_r, t);
                if (t == h) h = vka_enc_head_pos(&g_r);
            }
        }
        atomic_store_explicit(&g_consumed, seq, memory_order_release);
    }
    return NULL;
}

static void produce(uint64_t seq) {
    // Variable record sizes from 16 B to 1032 B (all 8-byte aligned).
    size_t words = 1 + (size_t)(mix64(seq) & 127u);
    size_t sz = sizeof(vka_enc_hdr) + words * sizeof(uint64_t);
    vka_enc_hdr *h = vka_enc_alloc(&g_r, VKA_ENC_CALL, sz, on_stall, NULL);
    uint64_t *p = (uint64_t *)(h + 1);
    p[0] = seq;
    uint64_t base = mix64(seq);
    for (size_t i = 1; i < words; i++)
        p[i] = base ^ (UINT64_C(0x9e3779b97f4a7c15) * i);
    vka_enc_commit(&g_r, sz);
}

int main(void) {
    uint8_t *buf = malloc(TEST_RING); assert(buf);
    vka_enc_ring_init(&g_r, buf, TEST_RING);
    atomic_store_explicit(&g_r.tail_every, 4096u, memory_order_relaxed);
    pthread_t th; assert(!pthread_create(&th, NULL, consumer, NULL));

    uint64_t seq = 0;

    // Phase A: Heavy bursty sleep/wake transitions with zero spin (immediate futex handoffs).
    atomic_store_explicit(&g_r.spin_ticks, 0, memory_order_relaxed);
    atomic_store_explicit(&g_r.idle_ticks, 0, memory_order_relaxed);
    g_r.batch = 0;
    for (int burst = 0; burst < 600; burst++) {
        int n = 1 + (burst % 17);
        for (int k = 0; k < n; k++) produce(seq++);
        vka_enc_wait_tail(&g_r, g_r.ph, on_stall, NULL);
        if ((burst & 3) == 0) {
            // Wait until consumer actually enters futex park to stress the sleep->wake transition.
            uint64_t w0 = vka_enc_cnt();
            while (!atomic_load_explicit(&g_r.csleep, memory_order_acquire) &&
                   vka_enc_ticks_to_ns(vka_enc_cnt() - w0) < 50000000ull)
                sched_yield();
            if (atomic_load_explicit(&g_r.csleep, memory_order_acquire))
                atomic_fetch_add(&g_sleep_wakes, 1);
        }
    }

    // Phase B: High-throughput streaming with adaptive spin (12 us / 8 us) and ring saturation.
    atomic_store_explicit(&g_r.spin_ticks, vka_enc_ns_to_ticks(12000), memory_order_relaxed);
    atomic_store_explicit(&g_r.idle_ticks, vka_enc_ns_to_ticks(8000), memory_order_relaxed);
    g_r.batch = 4096;
    const uint64_t N_STREAM =
#if defined(VKA_ENC_TSAN)
        120000;
#else
        400000;
#endif
    for (uint64_t i = 0; i < N_STREAM; i++) {
        produce(seq++);
        if ((i & 8191u) == 0) {
            g_r.batch = (i & 16384u) ? (TEST_RING * 2) : 2048;
            vka_enc_wait_tail(&g_r, g_r.ph, on_stall, NULL);
        }
    }
    vka_enc_wait_tail(&g_r, g_r.ph, on_stall, NULL);

    assert(atomic_load_explicit(&g_consumed, memory_order_acquire) == seq);
    assert(vka_enc_tail_pos(&g_r) == g_r.ph);
    assert(g_r.ph > (uint64_t)TEST_RING * 500);

    // Clean shutdown
    atomic_store_explicit(&g_stop, 1, memory_order_release);
    vka_enc_wake_consumer(&g_r);
    pthread_join(th, NULL);
    free(buf);
    printf("SPSC stress OK: seq=%llu wraps>=%llu sleep_wakes=%llu producer_waits=%llu\n",
           (unsigned long long)seq, (unsigned long long)(g_r.ph / TEST_RING),
           (unsigned long long)atomic_load(&g_sleep_wakes), (unsigned long long)g_r.n_waits);
    return 0;
}
'''
        configs = [("asan+ubsan", ["-fsanitize=address,undefined"])]
        if _compiler_supports_tsan():
            configs.append(("tsan", ["-fsanitize=thread"]))

        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "spsc_stress.c"
            src.write_text(stress_c)
            for name, san in configs:
                with self.subTest(sanitizer=name):
                    exe = Path(tmp) / f"spsc_{name}"
                    subprocess.run([
                        "cc", "-O2", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", str(VKA_DIR), "-pthread", *san, str(src), "-o", str(exe)
                    ], check=True)
                    r = subprocess.run([str(exe)], timeout=60, capture_output=True, text=True, check=True)
                    self.assertIn("SPSC stress OK:", r.stdout)

    @unittest.skipUnless(shutil.which("cc"), "C compiler required")
    def test_scratch_suballocator_stress_tsan_and_asan(self):
        """Stress production vka_dev.c lock-free replay-thread scratch sub-allocator under ASan+UBSan and TSan."""
        dev = (VKA_DIR / "vka_dev.c").read_text()

        def part(first: str, end: str) -> str:
            s = dev.index(first)
            return dev[s:dev.index(end, s)]

        harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vka_hwm.h"

typedef uint64_t VkDeviceSize, VkDeviceMemory, VkSemaphore;
typedef void *VkBuffer;
typedef struct { VkBuffer buf; void *ptr; VkDeviceSize off; } vka_span;
enum { VK_SUCCESS = 0, VK_ERROR_DEVICE_LOST = -4 };
typedef int VkResult;

static _Atomic uint64_t g_lock_count;
static int tracked_mutex_lock(pthread_mutex_t *m) {
    atomic_fetch_add_explicit(&g_lock_count, 1, memory_order_relaxed);
    return pthread_mutex_lock(m);
}
#define pthread_mutex_lock(m) tracked_mutex_lock(m)

#define VKA_ENV(k, d) (d)
#define VKA_ENVF(k, d) (d)
#define VLOGQ(...) ((void)0)
#define VRED(...) do { fprintf(stderr, __VA_ARGS__); abort(); } while (0)
static uint64_t now_ns(void) { return 10000000000ull; }
static _Atomic uint64_t g_mock_done = 0, g_mock_udone = 0;
static uint64_t vka_done(void) { return atomic_load_explicit(&g_mock_done, memory_order_acquire); }
static int vka_hung(void) { return 0; }
static void vka_device_lost(const char *w) { (void)w; abort(); }
static int mock_counter(int dev, VkSemaphore sem, uint64_t *v) { (void)dev; (void)sem; *v = atomic_load_explicit(&g_mock_udone, memory_order_acquire); return VK_SUCCESS; }
static struct { int dev; } V;
static struct { typeof(&mock_counter) vkGetSemaphoreCounterValue; } vk = { mock_counter };
static _Atomic uintptr_t g_next_buf = 1;
static _Atomic uint64_t g_scr_made, g_scr_made_ns;
static int g_rstate = 0;
'''
        harness += part("typedef struct sblk {", "static sblk *sblk_new(")
        harness += r'''
static sblk *sblk_new(VkDeviceSize n, int indices) {
    sblk *b = calloc(1, sizeof *b); assert(b);
    b->size = n; b->indices = indices;
    b->ptr = calloc(1, (size_t)n); assert(b->ptr);
    b->buf = (VkBuffer)(uintptr_t)(atomic_fetch_add(&g_next_buf, 1) << 12);
    atomic_fetch_add(&g_scratch_bytes, n);
    atomic_fetch_add(&g_scratch_n, 1);
    return b;
}
static vkhw g_hwm;
static double keep_ms(void) { return 2000.0; }
static void sblk_free(sblk *b) {
    atomic_fetch_sub(&g_scratch_bytes, b->size);
    atomic_fetch_sub(&g_scratch_n, 1);
    free(b->ptr); free(b);
}
static sblk *g_ready; static VkDeviceSize g_ready_bytes;
static _Atomic uint64_t g_scr_quiet;
static int sblk_cap(void) { return -1; }
static VkDeviceSize sblk_trim(uint64_t d, uint64_t u, int cap) { (void)d; (void)u; (void)cap; return 0; }
static sblk *ready_take(void) { return NULL; }
'''
        harness += part("static _Atomic(void *) g_scr_rec_tp;", "// ---------- Upload batches")
        harness += r'''
static _Atomic int g_bg_stop;
static _Atomic uint64_t g_bg_allocs;
static pthread_mutex_t g_phase_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_phase_cv = PTHREAD_COND_INITIALIZER;
static int g_retiring = 0, g_bg_active = 0;

static void *bg_worker(void *arg) {
    uint8_t tag = (uint8_t)(uintptr_t)arg;
    for (int iter = 0; !atomic_load_explicit(&g_bg_stop, memory_order_acquire); iter++) {
        // Coordinate around submission retire barrier just like vka_tex_uploads_wait() does in production.
        pthread_mutex_lock(&g_phase_mu);
        while (g_retiring && !atomic_load_explicit(&g_bg_stop, memory_order_acquire))
            pthread_cond_wait(&g_phase_cv, &g_phase_mu);
        if (atomic_load_explicit(&g_bg_stop, memory_order_acquire)) {
            pthread_mutex_unlock(&g_phase_mu);
            break;
        }
        g_bg_active++;
        pthread_mutex_unlock(&g_phase_mu);

        vka_span s;
        VkDeviceSize sz = 32 + (VkDeviceSize)((iter * 37) % 1024);
        VkDeviceSize al = (iter & 1) ? 64 : 16;
        assert(vka_scratch(sz, al, &s));
        assert((s.off % al) == 0);
        // Write unique byte pattern and verify nobody else overlaps it while the submission is live.
        uint8_t pat = (uint8_t)(0x80u | ((tag << 4) ^ (iter & 0xf)));
        memset(s.ptr, pat, (size_t)sz);
        for (VkDeviceSize k = 0; k < sz; k++) assert(((uint8_t *)s.ptr)[k] == pat);
        atomic_fetch_add_explicit(&g_bg_allocs, 1, memory_order_relaxed);

        pthread_mutex_lock(&g_phase_mu);
        g_bg_active--;
        if (g_retiring && g_bg_active == 0) pthread_cond_broadcast(&g_phase_cv);
        pthread_mutex_unlock(&g_phase_mu);
    }
    return NULL;
}

static void *second_replay_thread(void *arg) {
    (void)arg;
    scr_rec_thread_enter();
    vka_span s;
    assert(vka_scratch(128, 16, &s));
    memset(s.ptr, 0x5a, 128);
    assert(vka_scratch(256, 64, &s));
    assert((s.off & 63u) == 0);
    retire(0, 999);
    return NULL;
}

int main(void) {
    scr_rec_thread_enter();

    // 1) Verify power-of-2 AND non-power-of-2 alignment + zero overlap + >98% mutex elimination.
    atomic_store(&g_lock_count, 0);
    enum { N_HOT = 4000 };
    typedef struct { uint8_t *p; VkDeviceSize sz; uint8_t pat; } rec_t;
    rec_t recs[N_HOT];
    VkDeviceSize aligns[] = {4, 16, 64, 256, 3, 6, 12, 16};
    for (int i = 0; i < N_HOT; i++) {
        vka_span s;
        VkDeviceSize sz = 16 + (VkDeviceSize)((i * 29) % 300);
        VkDeviceSize al = aligns[i & 7];
        assert(vka_scratch(sz, al, &s));
        assert((s.off % al) == 0);
        uint8_t pat = (uint8_t)(1 + (i % 250));
        // Must still be zero-initialized (no overlap with prior allocations in this submission).
        for (VkDeviceSize k = 0; k < sz; k++) assert(((uint8_t *)s.ptr)[k] == 0);
        memset(s.ptr, pat, (size_t)sz);
        recs[i] = (rec_t){s.ptr, sz, pat};
    }
    uint64_t locks_for_hot = atomic_load(&g_lock_count);
    for (int i = 0; i < N_HOT; i++)
        for (VkDeviceSize k = 0; k < recs[i].sz; k++)
            assert(recs[i].p[k] == recs[i].pat);
    // 4000 allocations (~660 KiB) should carve at most ~6 chunks (< 20 locks total, vs 4000 before!).
    assert(locks_for_hot < 20);

    // 2) Large allocation (>64 KiB) must NOT clobber a warm TLS chunk.
    VkDeviceSize rem_before = g_scr_tls[0].end - g_scr_tls[0].cur;
    assert(rem_before > 0);
    vka_span big;
    assert(vka_scratch(100u << 10, 256, &big));
    assert((big.off & 255u) == 0);
    assert(g_scr_tls[0].end - g_scr_tls[0].cur == rem_before);

    // 3) Class 1 (upload batch) isolation + g_ubytes accounting.
    vka_scr_up = 1; g_scr_up_rec = 1;
    vka_span up1, up2;
    assert(vka_scratch(512, 16, &up1));
    assert(g_ubytes >= 512);
    uint64_t up_locks0 = atomic_load(&g_lock_count);
    for (int i = 0; i < 200; i++) assert(vka_scratch(256, 16, &up2));
    assert(atomic_load(&g_lock_count) == up_locks0); // 100% lock-free!
    vka_scr_up = 0; g_scr_up_rec = 0;
    retire(1, 1);
    assert(g_scr_tls[1].cur == 0 && g_scr_tls[1].end == 0 && g_ubytes == 0);
    assert(g_scr_tls[0].end - g_scr_tls[0].cur == rem_before); // class 0 untouched!

    // 4) Index scratch class stays on indexed blocks and never aliases non-indexed TLS chunk.
    vka_span idx;
    assert(vka_scratch_indices(1024, 4, &idx));
    assert(g_open[0]->indices == 1);

    // Reset memory before concurrent stress.
    retire(0, 1);
    atomic_store(&g_mock_done, 1);
    atomic_store(&g_mock_udone, 1);

    // 5) Multi-threaded stress: replay thread + 3 concurrent background threads across 60 submission retires.
    pthread_t bg[3];
    for (int i = 0; i < 3; i++) assert(!pthread_create(&bg[i], NULL, bg_worker, (void *)(uintptr_t)(i + 1)));

    uint64_t fence = 2;
    for (int sub = 0; sub < 60; sub++) {
        for (int k = 0; k < 250; k++) {
            vka_span s;
            VkDeviceSize sz = (k % 23 == 0) ? (80u << 10) : (VkDeviceSize)(32 + (k * 17) % 512);
            assert(vka_scratch(sz, 16, &s));
            assert((s.off & 15u) == 0);
            uint8_t pat = (uint8_t)(0x10u + (k & 0x3fu));
            memset(s.ptr, pat, (size_t)sz);
            assert(((uint8_t *)s.ptr)[0] == pat && ((uint8_t *)s.ptr)[sz - 1] == pat);
        }
        // Quiesce background workers before retire (models vka_tex_uploads_wait before commit).
        pthread_mutex_lock(&g_phase_mu);
        g_retiring = 1;
        while (g_bg_active > 0) pthread_cond_wait(&g_phase_cv, &g_phase_mu);
        pthread_mutex_unlock(&g_phase_mu);

        retire(0, fence);
        atomic_store_explicit(&g_mock_done, fence, memory_order_release);
        fence++;

        pthread_mutex_lock(&g_phase_mu);
        g_retiring = 0;
        pthread_cond_broadcast(&g_phase_cv);
        pthread_mutex_unlock(&g_phase_mu);
    }

    atomic_store_explicit(&g_bg_stop, 1, memory_order_release);
    pthread_mutex_lock(&g_phase_mu);
    pthread_cond_broadcast(&g_phase_cv);
    pthread_mutex_unlock(&g_phase_mu);
    for (int i = 0; i < 3; i++) pthread_join(bg[i], NULL);

    // 6) Replay-thread handoff to a new thread.
    pthread_t rt2;
    assert(!pthread_create(&rt2, NULL, second_replay_thread, NULL));
    pthread_join(rt2, NULL);

    // Free all blocks cleanly so ASan/LSan reports zero leaks.
    while (g_busy) { sblk *b = g_busy; g_busy = b->next; sblk_free(b); }
    for (int c = 0; c < 2; c++) while (g_open[c]) { sblk *b = g_open[c]; g_open[c] = b->next; sblk_free(b); }

    printf("Scratch sub-alloc stress OK: 4000 hot allocs -> %llu locks (%.2f%% eliminated), bg_allocs=%llu\n",
           (unsigned long long)locks_for_hot, (1.0 - (double)locks_for_hot / N_HOT) * 100.0,
           (unsigned long long)atomic_load(&g_bg_allocs));
    return 0;
}
'''
        configs = [("asan+ubsan", ["-fsanitize=address,undefined"])]
        if _compiler_supports_tsan():
            configs.append(("tsan", ["-fsanitize=thread"]))

        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "scratch_stress.c"
            src.write_text(harness)
            for name, san in configs:
                with self.subTest(sanitizer=name):
                    exe = Path(tmp) / f"scratch_{name}"
                    subprocess.run([
                        "cc", "-O2", "-g", "-std=gnu11", "-Wall", "-Wextra",
                        "-Wno-unused-function", "-Wno-unused-variable", "-Werror",
                        "-I", str(VKA_DIR), "-pthread", *san, str(src), "-o", str(exe)
                    ], check=True)
                    r = subprocess.run([str(exe)], timeout=60, capture_output=True, text=True, check=True)
                    self.assertIn("Scratch sub-alloc stress OK:", r.stdout)

    @unittest.skipUnless(shutil.which("cc"), "C compiler required")
    def test_draw_fast_inc_helpers(self):
        """Unit-test vka_draw_fast.inc: VKA_ENV latching, vin_stale logic, pool bind cache, compute MRU caches, compute drv_seg key."""
        test_c = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>

// Minimal mock Vulkan + vka_draw types matching vka_draw_fast.inc
typedef void *VkCommandBuffer, *VkPipeline, *VkPipelineLayout, *VkDescriptorSet;
typedef uint32_t VkPipelineBindPoint, VkDescriptorType;
enum {
    VK_PIPELINE_BIND_POINT_GRAPHICS = 0,
    VK_PIPELINE_BIND_POINT_COMPUTE = 1,
    VK_DRIVER_ID_MESA_TURNIP = 18,
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER = 1,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE = 2,
    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE = 3,
    VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER = 4,
    VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER = 5,
    DMSH_VK_DIM_SINT = 0x10,
    DMSH_VK_DIM_UINT = 0x20,
    VKA_R_TEX = 1,
    VKA_R_IMG = 2,
    VKA_NSTAGE = 6,
};
#define VK_NULL_HANDLE ((void *)0)

typedef struct {
    int driver_id;
    int cs_join_can;
} mock_V;
static mock_V V = {.driver_id = VK_DRIVER_ID_MESA_TURNIP, .cs_join_can = 1};

static int g_env_retype = 1, g_env_draw = 1, g_env_polls = 0, g_dyn_filter = 1;
static _Atomic uint32_t vka_env_gen = 1;
static int mock_env(const char *k, int def) {
    g_env_polls++;
    if (!strcmp(k, "DM_VK_IMG_RETYPE")) return g_env_retype;
    if (!strcmp(k, "DM_VK_DRAW")) return g_env_draw;
    return def;
}
#define VKA_ENV(k, d) mock_env(k, d)

static int g_bind_pipe_calls = 0;
static VkPipeline g_last_pipe = NULL;
static void mock_bind_pipe(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    (void)cb; (void)bp;
    g_bind_pipe_calls++;
    g_last_pipe = p;
}
static struct {
    void (*vkCmdBindPipeline)(VkCommandBuffer, VkPipelineBindPoint, VkPipeline);
} vk = { mock_bind_pipe };
static VkCommandBuffer g_cb = (VkCommandBuffer)(uintptr_t)0x9000;

typedef struct { uint64_t id; int fail_pso; } vka_shader;
typedef struct { VkPipelineLayout layout; } vka_layout;
typedef struct {
    uint32_t what, desc, binding, dim, elem, tid;
} vka_res;
typedef struct {
    struct {
        uint32_t dispatch[3];
        int nvn2;
        uint32_t accel_bound[6];
        uint32_t message_bound;
        int32_t tex_base, samp_base;
    } b;
    uint64_t s_ssbo[6], s_tex[6], s_push;
    void *cprog;
} vka_dstate;

static int g_layout_misses = 0, g_pso_misses = 0;
static int vka_layout_of(vka_shader *const sh[VKA_NSTAGE], int comp, vka_layout *out) {
    (void)comp;
    g_layout_misses++;
    out->layout = (VkPipelineLayout)(uintptr_t)(0x10000 + sh[5]->id);
    return 1;
}
static int vka_tex_id_class_rec(uint32_t tid) { return (int)(tid & 3u); }
static int vka_tex_id_is_buffer(uint32_t tid) { return (tid & 0x100u) != 0; }
static int vka_shader_img_ok(const vka_shader *cs, uint64_t um, uint64_t sm) { (void)cs; (void)um; (void)sm; return 1; }
static VkPipeline vka_cs_pipeline_img(vka_shader *cs, const vka_layout *lay, uint64_t um, uint64_t sm) {
    (void)lay;
    g_pso_misses++;
    if (cs->fail_pso) return VK_NULL_HANDLE;
    return (VkPipeline)(uintptr_t)(0x30000 + cs->id + (um << 8) + (sm << 12));
}
static VkPipeline vka_cs_pipeline_frame(vka_shader *cs, const vka_layout *lay) {
    (void)lay;
    g_pso_misses++;
    if (cs->fail_pso) return VK_NULL_HANDLE;
    return (VkPipeline)(uintptr_t)(0x20000 + cs->id);
}

#include "vka_draw_fast.inc"

int main(void) {
    // 1) VKA_ENV submission latching keyed on vka_env_gen
    g_env_polls = 0;
    vka_sub_env_latch();
    int first_polls = g_env_polls;
    assert(first_polls >= 25 && g_se.draw_env == 1 && g_se.img_retype == 1 && g_se.push_delta == 1);
    // Calling latch again with same generation -> ZERO polls!
    vka_sub_env_latch();
    assert(g_env_polls == first_polls);
    // Bumping vka_env_gen refreshes latched flags!
    g_env_draw = 0; g_env_retype = 0;
    atomic_fetch_add(&vka_env_gen, 1);
    vka_sub_env_latch();
    assert(g_env_polls > first_polls && g_se.draw_env == 0 && g_se.img_retype == 0);
    g_env_draw = 1; g_env_retype = 1;
    atomic_fetch_add(&vka_env_gen, 1);
    vka_sub_env_latch();

    // 2) VB.vin_stale gating with VK_EXT_vertex_input_dynamic_state
    assert(vka_vin_pipeline_stale(1, 0, 0, 1) == 0); // dynamic vin graphics -> NOT stale!
    assert(vka_vin_pipeline_stale(0, 0, 0, 1) == 1); // no dynamic vin -> stale
    assert(vka_vin_pipeline_stale(1, 1, 0, 1) == 1); // static-vin PSO -> stale
    assert(vka_vin_pipeline_stale(1, 0, 1, 1) == 1); // mesh PSO -> stale
    assert(vka_vin_pipeline_stale(1, 0, 0, 0) == 1); // DM_VK_DYN_FILTER=0 -> stale

    // 3) Pool set 1 (+ optional feedback set 2) bind caching & Vulkan 14.2.2 layout invalidation
    vka_fast_dyn_invalidate();
    VkPipelineLayout L1 = (VkPipelineLayout)(uintptr_t)0xA1, L2 = (VkPipelineLayout)(uintptr_t)0xA2;
    VkDescriptorSet S1 = (VkDescriptorSet)(uintptr_t)0x5100, S2 = (VkDescriptorSet)(uintptr_t)0x5200, S2B = (VkDescriptorSet)(uintptr_t)0x5201;
    vka_fast_sets_pre(0, 1);
    vka_fast_sets_bound0(0, L1);
    assert(vka_fast_bind_pool(0, L1, S1, S2, 1) == 1);
    // Repeat with same layout/sets -> filtered (returns 0)!
    vka_fast_sets_pre(0, 1);
    vka_fast_sets_bound0(0, L1);
    assert(vka_fast_bind_pool(0, L1, S1, S2, 1) == 0);
    // Change feedback set 2 -> rebinds (returns 1)!
    assert(vka_fast_bind_pool(0, L1, S1, S2B, 1) == 1);
    assert(vka_fast_bind_pool(0, L1, S1, S2B, 1) == 0);
    // Change pipeline layout on set 0 -> disturbs set 1/2 per Vulkan 14.2.2 -> rebinds!
    vka_fast_sets_pre(0, 1);
    vka_fast_sets_bound0(0, L2);
    assert(vka_fast_bind_pool(0, L2, S1, S2B, 1) == 1);
    // External code clears g_pd[0].n = 0 -> invalidates cache -> rebinds!
    vka_fast_sets_pre(0, 0);
    assert(vka_fast_bind_pool(0, L2, S1, S2B, 1) == 1);
    // dyn_filter = 0 disables filtering!
    assert(vka_fast_bind_pool(0, L2, S1, S2B, 0) == 1);

    // Compute bind point independent from graphics; external memu call (!g_in_dispatch) invalidates compute pipe!
    g_in_dispatch = 1;
    vka_cs_bind_pipeline((VkPipeline)(uintptr_t)0xC1);
    vka_cs_bind_pipeline((VkPipeline)(uintptr_t)0xC1); // filtered!
    assert(g_bind_pipe_calls == 1);
    vka_fast_sets_pre(1, 1);
    vka_fast_sets_bound0(1, L1);
    assert(vka_fast_bind_pool(1, L1, S1, NULL, 1) == 1);
    assert(vka_fast_bind_pool(1, L1, S1, NULL, 1) == 0);
    // External memu_dispatch calls sets_push(COMPUTE) with g_in_dispatch == 0 -> clears g_cs_bound_pipe!
    g_in_dispatch = 0;
    vka_fast_sets_pre(1, 1);
    assert(g_cs_bound_pipe == VK_NULL_HANDLE);
    g_in_dispatch = 1;
    vka_cs_bind_pipeline((VkPipeline)(uintptr_t)0xC1); // must re-emit!
    assert(g_bind_pipe_calls == 2);
    // vka_fast_compute_invalidate clears compute only, leaving graphics pool intact!
    assert(vka_fast_bind_pool(0, L2, S1, S2B, 1) == 0);
    vka_fast_compute_invalidate();
    assert(g_cs_bound_pipe == VK_NULL_HANDLE);
    assert(vka_fast_bind_pool(1, L1, S1, NULL, 1) == 1);
    assert(vka_fast_bind_pool(0, L2, S1, S2B, 1) == 0);

    // 4) 4-entry MRU compute layout + PSO cache (A->B->C->D->A ping-pong, image retype, NULL never cached, env_gen flush)
    vka_shader sh[5] = {{.id = 1}, {.id = 2}, {.id = 3}, {.id = 4}, {.id = 5, .fail_pso = 1}};
    vka_res res_base = {.what = VKA_R_IMG, .desc = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .binding = 2, .dim = 0, .elem = 0, .tid = 0};
    for (int i = 0; i < 4; i++) {
        vka_shader *st[VKA_NSTAGE] = {0}; st[5] = &sh[i];
        vka_layout lay; assert(vka_cs_layout_cached(st, &lay));
        vka_res r = res_base; int typed = 0;
        VkPipeline p = vka_cs_pipe_cached(&sh[i], &lay, &r, 1, 0, &typed);
        assert(p == (VkPipeline)(uintptr_t)(0x20000 + sh[i].id) && typed == 0);
    }
    assert(g_layout_misses == 4 && g_pso_misses == 4);
    // All 4 shaders hit without a single miss across 10 ping-pong rounds!
    for (int round = 0; round < 10; round++) {
        for (int i = 0; i < 4; i++) {
            vka_shader *st[VKA_NSTAGE] = {0}; st[5] = &sh[i];
            vka_layout lay; assert(vka_cs_layout_cached(st, &lay));
            vka_res r = res_base; int typed = 0;
            VkPipeline p = vka_cs_pipe_cached(&sh[i], &lay, &r, 1, 0, &typed);
            assert(lay.layout == (VkPipelineLayout)(uintptr_t)(0x10000 + sh[i].id));
            assert(p == (VkPipeline)(uintptr_t)(0x20000 + sh[i].id));
        }
    }
    assert(g_layout_misses == 4 && g_pso_misses == 4);

    // Image retype (tid class 1 -> UINT at binding 2 -> um = 1<<2 = 4): miss once, mutates r.dim |= UINT, then hits!
    {
        vka_shader *st[VKA_NSTAGE] = {0}; st[5] = &sh[0];
        vka_layout lay; assert(vka_cs_layout_cached(st, &lay));
        vka_res r1 = res_base; r1.tid = 1; int typed = 0;
        VkPipeline p1 = vka_cs_pipe_cached(&sh[0], &lay, &r1, 1, 0, &typed);
        assert(g_pso_misses == 5 && typed == 1 && (r1.dim & DMSH_VK_DIM_UINT) != 0);
        // Second call with fresh r2 (dim == 0) must HIT cache AND still set r2.dim |= UINT & typed = 1!
        vka_res r2 = res_base; r2.tid = 1; typed = 0;
        VkPipeline p2 = vka_cs_pipe_cached(&sh[0], &lay, &r2, 1, 0, &typed);
        assert(p2 == p1 && g_pso_misses == 5 && typed == 1 && (r2.dim & DMSH_VK_DIM_UINT) != 0);
    }

    // VK_NULL_HANDLE is NEVER cached
    {
        vka_shader *st[VKA_NSTAGE] = {0}; st[5] = &sh[4];
        vka_layout lay; assert(vka_cs_layout_cached(st, &lay));
        vka_res r = res_base; int typed = 0;
        assert(vka_cs_pipe_cached(&sh[4], &lay, &r, 1, 0, &typed) == VK_NULL_HANDLE && g_pso_misses == 6);
        assert(vka_cs_pipe_cached(&sh[4], &lay, &r, 1, 0, &typed) == VK_NULL_HANDLE && g_pso_misses == 7);
    }

    // Live vka_env_gen change flushes PSO cache
    atomic_fetch_add(&vka_env_gen, 1);
    vka_sub_env_latch();
    {
        vka_shader *st[VKA_NSTAGE] = {0}; st[5] = &sh[1];
        vka_layout lay; assert(vka_cs_layout_cached(st, &lay));
        vka_res r = res_base; int typed = 0;
        assert(vka_cs_pipe_cached(&sh[1], &lay, &r, 1, 0, &typed) != VK_NULL_HANDLE && g_pso_misses == 8);
    }

    // 5) Compute drv_seg key sensitivity (c0: ssbo/dispatch/nvn2/accel; c2: tex/pool/message/cprog; push: s_push)
    vka_dstate d = {0};
    uint64_t k1[4], k2[4];
    vka_drv_key_compute(&d, 0, 1, k1);
    vka_drv_key_compute(&d, 0, 1, k2);
    assert(memcmp(k1, k2, sizeof k1) == 0);
    d.b.dispatch[0] = 64;
    vka_drv_key_compute(&d, 0, 1, k2);
    assert(memcmp(k1, k2, sizeof k1) != 0);
    memcpy(k1, k2, sizeof k1); d.s_ssbo[5]++;
    vka_drv_key_compute(&d, 0, 1, k2);
    assert(memcmp(k1, k2, sizeof k1) != 0);
    memcpy(k1, k2, sizeof k1); d.b.accel_bound[5] = 1;
    vka_drv_key_compute(&d, 0, 1, k2);
    assert(memcmp(k1, k2, sizeof k1) != 0);

    // c2 sensitivity (message_bound, cprog when has_tail, tex_base/samp_base, s_tex[5])
    vka_drv_key_compute(&d, 1, 1, k1);
    d.cprog = (void *)(uintptr_t)0xdeadbeef;
    vka_drv_key_compute(&d, 1, 1, k2);
    assert(memcmp(k1, k2, sizeof k1) != 0); // accel_bound[5] != 0 -> has_tail -> cprog is in key
    memcpy(k1, k2, sizeof k1); d.b.message_bound |= (1u << 5);
    vka_drv_key_compute(&d, 1, 1, k2);
    assert(memcmp(k1, k2, sizeof k1) != 0);
    memcpy(k1, k2, sizeof k1); d.s_tex[5]++;
    vka_drv_key_compute(&d, 1, 1, k2);
    assert(memcmp(k1, k2, sizeof k1) != 0);

    // push key
    vka_drv_key_compute(&d, 2, 1, k1);
    d.s_push++;
    vka_drv_key_compute(&d, 2, 1, k2);
    assert(memcmp(k1, k2, sizeof k1) != 0);

    puts("vka_draw_fast.inc unit tests OK");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test_fast.c"
            exe = Path(tmp) / "test_fast"
            src.write_text(test_c)
            subprocess.run([
                "cc", "-O2", "-g", "-std=gnu11", "-Wall", "-Wextra",
                "-Wno-unused-function", "-Werror",
                "-I", str(VKA_DIR), "-fsanitize=address,undefined",
                str(src), "-o", str(exe)
            ], check=True)
            r = subprocess.run([str(exe)], timeout=20, capture_output=True, text=True, check=True)
            self.assertIn("vka_draw_fast.inc unit tests OK", r.stdout)


if __name__ == "__main__":
    unittest.main()
