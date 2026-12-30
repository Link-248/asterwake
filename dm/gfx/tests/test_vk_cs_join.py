"""Unit tests for vka_join.inc compute dispatch batching & SSBO/image/BDA address-overlap hazard detection (DM_VK_CS_JOIN).
Compiles the real hazard & batching routines sliced directly from dm/gfx/vk_android/vka_join.inc with ASAN/UBSAN."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

VK = Path(__file__).resolve().parents[1] / 'vk_android'

PREFIX = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_NULL_HANDLE 0
#define VKA_MEMU_MANY_MAX 32
#define DMSH_VK_BF_RW 1
#define DMSH_VK_BF_ATOMIC 2

enum { VKA_R_NONE, VKA_R_BUF, VKA_R_TEX, VKA_R_IMG, VKA_R_GMEM_MAP, VKA_R_GMEM_LOG };
enum { JOIN_BINDS = 24, JOIN_ROWS = 64, JOIN_RANGES = 1024 };

typedef uint64_t VkPipeline, VkCommandBuffer, VkBuffer, VkImageView, VkSampler, VkBufferView;
typedef struct { uint64_t layout; int push; } vka_layout;
typedef struct { uint64_t key; } vka_shader;
typedef struct { const vka_shader *of; } join_prog;
typedef struct { VkBuffer buffer; uint64_t offset, range; } VkDescriptorBufferInfo;
typedef struct { VkSampler sampler; VkImageView imageView; int imageLayout; } VkDescriptorImageInfo;
typedef struct {
    uint32_t dstBinding, dstArrayElement, descriptorCount;
    int descriptorType;
    const VkDescriptorImageInfo *pImageInfo;
    const VkDescriptorBufferInfo *pBufferInfo;
    const VkBufferView *pTexelBufferView;
} VkWriteDescriptorSet;

typedef struct {
    vka_shader *sh; join_prog *g; vka_layout lay; VkPipeline p; uint32_t x, y, nw; int n;
    VkWriteDescriptorSet w[JOIN_BINDS]; VkDescriptorImageInfo ii[JOIN_BINDS]; VkBufferView bv[JOIN_BINDS]; VkDescriptorBufferInfo bi[JOIN_BINDS][VKA_MEMU_MANY_MAX];
} join_row;

typedef struct { int what, tid; uint64_t addr, size; uint32_t flags; } vka_res;
typedef struct { uint64_t lo[JOIN_RANGES], hi[JOIN_RANGES]; int n; } join_mem;

static join_row g_jr[JOIN_ROWS];
static int g_jr_n;
static VkCommandBuffer g_join_cb, g_cb = 1;
int vka_join_n;
static uint64_t vka_n_jobs;
static join_mem g_jrd, g_jwr;
static struct { vka_res r[6][64]; int n[6]; } g_wk;
static struct { VkWriteDescriptorSet w[JOIN_BINDS]; uint32_t n; } g_w;

// Mock buffer-backed texture/image table keyed by tid
static struct { int is_buf; uint64_t addr; uint32_t el; } g_tbuf[16];
static int vka_tex_id_is_buffer(int tid) { return tid > 0 && tid < 16 && g_tbuf[tid].is_buf; }
static int vka_tex_id_buffer(int tid, uint64_t *a, uint32_t *el, int *fm) {
    if (!vka_tex_id_is_buffer(tid)) return 0;
    *a = g_tbuf[tid].addr; *el = g_tbuf[tid].el; *fm = 0; return 1;
}

static int g_flushes, g_last_flush_rows, g_last_flush_jobs[JOIN_ROWS], g_total_recorded_dispatches, g_total_recorded_jobs;
static int vka_hung(void) { return 0; }
static void join_record(join_row *J) {
    if (g_last_flush_rows < JOIN_ROWS) g_last_flush_jobs[g_last_flush_rows] = J->n;
    g_last_flush_rows++;
    g_total_recorded_dispatches++;
    g_total_recorded_jobs += J->n;
}
'''

TESTS = r'''
static vka_shader g_sh1 = { .key = 0x1111 }, g_sh2 = { .key = 0x2222 };
static join_prog g_jp1 = { .of = &g_sh1 }, g_jp2 = { .of = &g_sh2 };
static vka_layout g_lay = { .layout = 1, .push = 1 };
static VkDescriptorBufferInfo g_bi[8];
static VkDescriptorImageInfo g_ii[4];

static void reset_state(void) {
    vka_join_n = g_jr_n = g_jrd.n = g_jwr.n = 0;
    g_flushes = g_last_flush_rows = g_total_recorded_dispatches = g_total_recorded_jobs = 0;
    g_join_free = 0;
    memset(g_tbuf, 0, sizeof g_tbuf);
}

static void setup_buf_writes(int n, const uint64_t *offs) {
    g_w.n = (uint32_t)n;
    for (int i = 0; i < n; i++) {
        g_bi[i] = (VkDescriptorBufferInfo){ .buffer = 100 + (uint64_t)i, .offset = offs[i], .range = 4096 };
        g_w.w[i] = (VkWriteDescriptorSet){ .dstBinding = (uint32_t)i, .descriptorCount = 1, .descriptorType = 7, .pBufferInfo = &g_bi[i] };
    }
}

static void setup_img_write(uint32_t binding, VkImageView view) {
    g_ii[0] = (VkDescriptorImageInfo){ .sampler = 0, .imageView = view, .imageLayout = 1 };
    g_w.w[g_w.n++] = (VkWriteDescriptorSet){ .dstBinding = binding, .descriptorCount = 1, .descriptorType = 3, .pImageInfo = &g_ii[0] };
}

static int fails;
#define EXPECT(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL line %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

int main(void) {
    // 1. Independent dispatches sharing a RO input and writing disjoint SSBOs join into 1 dispatch
    reset_state();
    for (int k = 0; k < 4; k++) {
        uint64_t offs[2] = { 0, (uint64_t)k * 4096 };
        setup_buf_writes(2, offs);
        g_wk.n[5] = 2;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x100000, .size = 4096, .flags = 0 };
        g_wk.r[5][1] = (vka_res){ .what = VKA_R_BUF, .addr = 0x200000 + (uint64_t)k * 4096, .size = 4096, .flags = DMSH_VK_BF_RW };
        EXPECT(join_add(&g_jp1, &g_sh1, &g_lay, 1, 8, 1) == 1, "independent job %d added", k);
    }
    EXPECT(g_total_recorded_dispatches == 0 && vka_join_n == 4 && g_jr_n == 1, "independent jobs stay held together (disp=%d held=%d rows=%d)", g_total_recorded_dispatches, vka_join_n, g_jr_n);
    vka_join_flush();
    EXPECT(g_total_recorded_dispatches == 1 && g_total_recorded_jobs == 4, "independent jobs flush as 1 dispatch of 4 jobs");

    // 2. SSBO RAW hazard (job 2 reads sub-range written by job 1) flushes before job 2
    reset_state();
    {
        uint64_t o1[1] = {0}, o2[1] = {0x800};
        setup_buf_writes(1, o1);
        g_wk.n[5] = 1;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x300000, .size = 0x1000, .flags = DMSH_VK_BF_RW };
        EXPECT(join_add(&g_jp1, &g_sh1, &g_lay, 1, 4, 1) == 1, "raw job 1");
        setup_buf_writes(1, o2);
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x300800, .size = 0x1000, .flags = 0 };
        EXPECT(join_add(&g_jp1, &g_sh1, &g_lay, 1, 4, 1) == 1, "raw job 2");
        EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 1, "RAW flushed job 1 before holding job 2");
        vka_join_flush();
        EXPECT(g_total_recorded_dispatches == 2 && g_total_recorded_jobs == 2, "RAW produced 2 separate dispatches");
    }

    // 3. SSBO WAR hazard (job 2 writes sub-range read by job 1) flushes before job 2
    reset_state();
    {
        uint64_t o1[1] = {0};
        setup_buf_writes(1, o1);
        g_wk.n[5] = 1;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x400000, .size = 0x1000, .flags = 0 };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 4, 1);
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x400010, .size = 0x20, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 4, 1);
        EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 1, "WAR flushed job 1");
        vka_join_flush();
        EXPECT(g_total_recorded_dispatches == 2, "WAR produced 2 dispatches");
    }

    // 4. Kirby Air Riders WAW hazard: two jobs writing the same 1.25 MiB particle buffer flush in default mode 1, join only in mode 4
    reset_state();
    for (int mode4 = 0; mode4 < 2; mode4++) {
        reset_state();
        g_join_free = mode4;
        uint64_t o1[1] = {0};
        setup_buf_writes(1, o1);
        g_wk.n[5] = 1;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x80000000ull, .size = 0x140000ull, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 1, 1);
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 1, 1);
        if (!mode4) {
            EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 1, "Kirby 1.25 MiB WAW flushed in default mode 1");
        } else {
            EXPECT(g_total_recorded_dispatches == 0 && vka_join_n == 2, "mode 4 allowed exact-same-buffer WAW");
        }
        // Partial overlap STILL flushes even in mode 4!
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x80100000ull, .size = 0x100000ull, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 1, 1);
        EXPECT(vka_join_n == 1, "partial WAW overlap always flushes (mode4=%d)", mode4);
    }

    // 5. 64-bit address overflow saturation (addr + size wraps past UINT64_MAX)
    reset_state();
    {
        uint64_t o1[1] = {0};
        setup_buf_writes(1, o1);
        g_wk.n[5] = 1;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0xfffffffffffff000ull, .size = 0x2000, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 1, 1);
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0xfffffffffffff800ull, .size = 0x100, .flags = 0 };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 1, 1);
        EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 1, "saturated 64-bit upper bound caught RAW hazard");
    }

    // 6. BDA raw memory (VKA_R_GMEM_MAP / VKA_R_GMEM_LOG) hazards
    reset_state();
    {
        uint64_t o1[2] = {0, 0};
        // Two BDA read-only dispatches (no writes) join cleanly
        setup_buf_writes(2, o1);
        g_wk.n[5] = 2;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_GMEM_MAP, .flags = 0 };
        g_wk.r[5][1] = (vka_res){ .what = VKA_R_BUF, .addr = 0x500000, .size = 0x1000, .flags = 0 };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 0 && vka_join_n == 2, "two read-only BDA jobs joined");
        // Subsequent SSBO write clashes with held BDA read (WAR!) -> flushes!
        g_wk.n[5] = 1;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x600000, .size = 0x1000, .flags = DMSH_VK_BF_RW };
        setup_buf_writes(1, o1);
        join_add(&g_jp2, &g_sh2, &g_lay, 2, 2, 1);
        EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 1, "SSBO write after BDA read flushed (WAR)");
        // Subsequent BDA read clashes with held SSBO write (RAW!) -> flushes!
        g_wk.n[5] = 1;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_GMEM_MAP, .flags = 0 };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 2 && vka_join_n == 1, "BDA read after SSBO write flushed (RAW)");
        // Subsequent BDA write (GMEM_MAP with RW, or GMEM_LOG) clashes with held BDA read -> flushes!
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_GMEM_MAP, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 3 && vka_join_n == 1, "BDA RW after BDA read flushed");
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_GMEM_LOG, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 4 && vka_join_n == 1, "GMEM_LOG flushed");
    }

    // 7. Images & buffer-backed images / textures
    reset_state();
    {
        g_tbuf[1] = (typeof(g_tbuf[1])){ .is_buf = 1, .addr = 0x700000, .el = 256 };   // [0x700000, 0x701000)
        uint64_t o1[1] = {0}, o2[1] = {4096};
        // Read-only 2D storage images with disjoint SSBO outputs join cleanly
        setup_buf_writes(1, o1); setup_img_write(1, 55);
        g_wk.n[5] = 2;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x710000, .size = 0x1000, .flags = DMSH_VK_BF_RW };
        g_wk.r[5][1] = (vka_res){ .what = VKA_R_IMG, .tid = 2, .flags = 0 };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        setup_buf_writes(1, o2); setup_img_write(1, 55);
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x720000, .size = 0x1000, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 0 && vka_join_n == 2, "RO 2D storage image + disjoint SSBO writes joined");

        // Writable 2D storage image flushes held batch
        g_wk.r[5][1] = (vka_res){ .what = VKA_R_IMG, .tid = 2, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 1, "writable 2D storage image flushed held batch");

        // Buffer-backed storage image overlapping SSBO flushes; disjoint joins
        reset_state();
        g_tbuf[1] = (typeof(g_tbuf[1])){ .is_buf = 1, .addr = 0x700000, .el = 256 };   // [0x700000, 0x701000)
        setup_buf_writes(1, o1); setup_img_write(1, 77);
        g_wk.n[5] = 2;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x700200, .size = 0x100, .flags = DMSH_VK_BF_RW };
        g_wk.r[5][1] = (vka_res){ .what = VKA_R_IMG, .tid = 1, .flags = 0 };   // buffer-backed [0x700000..0x701000)
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        setup_buf_writes(1, o2); setup_img_write(1, 77);
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x700400, .size = 0x100, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 1, "buffer-backed image overlapping SSBO write flushed");

        // Buffer-backed storage image disjoint from SSBO joins cleanly
        reset_state();
        g_tbuf[1] = (typeof(g_tbuf[1])){ .is_buf = 1, .addr = 0x700000, .el = 256 };   // [0x700000, 0x701000)
        setup_buf_writes(1, o1); setup_img_write(1, 77);
        g_wk.n[5] = 2;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x750000, .size = 0x100, .flags = DMSH_VK_BF_RW };
        g_wk.r[5][1] = (vka_res){ .what = VKA_R_IMG, .tid = 1, .flags = 0 };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        setup_buf_writes(1, o2); setup_img_write(1, 77);
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x760000, .size = 0x100, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 0 && vka_join_n == 2, "buffer-backed RO image disjoint from SSBO writes joined");

        // Buffer-backed texture overlapping previously written SSBO flushes (RAW)
        reset_state();
        g_tbuf[1] = (typeof(g_tbuf[1])){ .is_buf = 1, .addr = 0x700000, .el = 256 };   // [0x700000, 0x701000)
        setup_buf_writes(1, o1);
        g_wk.n[5] = 1;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x700100, .size = 0x100, .flags = DMSH_VK_BF_RW };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_TEX, .tid = 1, .flags = 0 };
        join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1);
        EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 1, "buffer-backed texture overlapping SSBO write flushed");
    }

    // 8. Unjoinable job (!ok) flushes previously held jobs cleanly before returning 0
    reset_state();
    {
        uint64_t o1[1] = {0};
        setup_buf_writes(1, o1);
        g_wk.n[5] = 1;
        g_wk.r[5][0] = (vka_res){ .what = VKA_R_BUF, .addr = 0x900000, .size = 0x1000, .flags = DMSH_VK_BF_RW };
        EXPECT(join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1) == 1, "first job held");
        g_w.w[0].descriptorCount = 2;   // rejected by join_add
        EXPECT(join_add(&g_jp1, &g_sh1, &g_lay, 1, 2, 1) == 0, "array descriptor rejected");
        EXPECT(g_total_recorded_dispatches == 1 && vka_join_n == 0, "rejected job flushed held batch");
    }

    if (fails) return 1;
    puts("test_vk_cs_join: ok");
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class ComputeJoinHazardTest(unittest.TestCase):
    def test_vka_join_hazard_detection(self):
        text = (VK / 'vka_join.inc').read_text()
        code = text[text.index('void vka_join_flush('):]
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 't.c'
            exe = Path(d) / 't'
            src.write_text(PREFIX + code + TESTS)
            subprocess.run(
                ['cc', '-O1', '-g', '-Wall', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined', str(src), '-o', str(exe)],
                check=True,
            )
            res = subprocess.run([str(exe)], text=True, capture_output=True)
            self.assertEqual(res.returncode, 0, res.stderr + res.stdout)
            self.assertIn('test_vk_cs_join: ok', res.stdout)


if __name__ == '__main__':
    unittest.main()
