// Keep the encoder's two queued parts until the test chooses to submit them.
#define NX_FSR4_NPU 1
#include "fixture.h"
#include "vka_exec_parts.h"
#include <stdarg.h>
static char line[1024];
static void log_line(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
}
#undef VRED
#define VRED log_line
#define now_ns() 1ULL
#define hung vka_hang_declared
_Atomic int vka_hang_declared;
static int lost, ended, submitted, cpu, posted, recovered, retired, post_loss;
static VkResult end_error, submit_error;
static VkResult end(VkCommandBuffer cb) { assert(cb && !hung); ended++; return end_error; }
void vka_replay_failed(const char *what, VkResult r) {
    assert(!hung);
    hung = 1;
    lost = r == VK_ERROR_DEVICE_LOST;
}
static VkResult submit(VkCommandBuffer cb, uint64_t *tick, uint64_t gate) {
    assert(cb && !hung && gate == 9);
    submitted++;
    if (!submit_error && tick) *tick = 12;
    if (post_loss) hung = 1;
    return submit_error;
}
#define vka_submit(cb, tick, n, sem, val, stage, bin) submit(cb, tick, *(val))
#define vka_submit_gate submit
#define vka_gate_sem() ((VkSemaphore)1)
static int grid, mlfg;
static uint64_t expected;
#define vka_mlfg_commit(t) (assert(mlfg == -1), mlfg = (t))
#define vka_grid_enabled 1
#define vka_grid_commit(f) (grid = (f))
#define vka_nan_on() 0
#define vka_texstats_on() 0
#define vka_nan_commit(f) ((void)0)
#define vka_scratch_retire(f) (retired++)
#define vka_memu_retire(f) ((void)0)
static int pipelines;
#define vka_pso_retire() (assert(retired == 1 && !posted && !recovered), pipelines++)
#define vka_fence_recover(f, g, ...) (assert(!hung && (f) == expected && (g) == 9), recovered++, 13)
#define vka_tick_post(t,f,...) (assert((t) == 12 && (f) == expected), posted++)
#define vka_fence_cpu(f,...) (assert(hung && (f) == expected), cpu++)

static unsigned char recorded[128];
static int record(const void *arg, size_t n) {
    assert(n <= sizeof recorded);
    memcpy(recorded, arg, n);
    return 1;
}
#define vka_enc_call(fn,a,n) ((fn) == part_submit ? record(a,n) : 1)
uint64_t g_oq_head, vka_n_jobs;
int g_oq_count, g_oq_open, g_rcg_on;
unsigned g_rc_paths;
_Atomic uint64_t g_rcg_fence;
int vka_floor_tail_add(void) { abort(); }
int vka_is_lost(void) { return lost; }
void vka_device_lost(const char *why) { abort(); }
#define vka_ok() 1
#define vka_cap_dry() 0
#define vka_fence_next() (abort(), 0)
#define replay_query(...) VK_NOT_READY
#define vka_static(...) (abort(), 0)
#define rcg_flush(...) ((void)0)
#define vka_disp_settle(...) ((void)0)
#define vka_draw_cb_switch(...) ((void)0)
#define vka_draw_peek_commit(...) ((void)0)
#define vka_enc_stop(...) ((void)0)
#define vka_enc_switch(...) ((void)0)
#define vka_enc_sync(...) ((void)0)
#define vka_floor_commit(...) ((void)0)
#define vka_gbar_cb(...) ((void)0)
#define vka_gbar_settle(...) ((void)0)
#define vka_gp_commit(...) ((void)0)
#define vka_gp_part(...) ((void)0)
#define vka_grid_flush(...) ((void)0)
#define vka_ind_check(...) ((void)0)
#define vka_late_commit(...) ((void)0)
#define vka_qtrace(...) ((void)0)
#define vka_rp_end(...) ((void)0)
#define vka_rp_zstats(...) ((void)0)
#define vka_rw_commit(...) ((void)0)
#define vka_rw_point(...) ((void)0)
#define vka_tex_gw_commit(...) ((void)0)
#define vka_tex_pfb_commit(...) ((void)0)
#define vka_tex_writeback(...) ((void)0)
#define vka_up_flush(...) ((void)0)
#define vka_up_throttle(...) ((void)0)
#include "vka_crumbs.c"
#define vka_crumbs_dump omit_dump
void omit_dump(void) {}
#include "vka_gputime.c"
#define gettid() 1
#include "vka_exec.c"
static uint64_t commit(uint64_t ends) {
    expected = ends;
    g_gate_next = 9; g_cb = (VkCommandBuffer)1; g_mlfg_recorded = 1; mlfg = -1;
    return sub_commit(7, !!ends);
}
static part_arg split_part(void) {
    g_cb = (VkCommandBuffer)1; g_gate_next = 9;
    chunk();
    part_arg pa;
    memcpy(&pa, recorded, sizeof pa);
    return pa;
}
static void errors(void) {
    const int errors[] = {0, -1, -2, VK_ERROR_DEVICE_LOST};
    for (int move = 0; move <= 1; move++) for (int final = 0; final <= 1; final++)
    for (int split = 1; split >= 0; split--) for (int submit = 0; submit <= 1; submit++)
    for (unsigned i = 0; i < sizeof errors / sizeof *errors; i++) {
        int error = errors[i], stop = error && (move || error == VK_ERROR_DEVICE_LOST);
        hung = lost = ended = submitted = cpu = posted = recovered = retired = pipelines = 0;
        g_slot_parts[0] = 1; g_nx = 0; grid = -1; g_slot_ts[0] = g_sub_t0 = 1;
        g_slot_started[0] = g_hrec[7].sub_ns = g_slot[0].sent = 0;
        end_error = submit ? 0 : error;
        submit_error = submit ? error : 0;
        if (move) { vka_rp_image_move(); vka_rp_image_move(); }
        part_arg later = {0};
        if (split) {
            part_arg pa = split_part();
            later = split_part();   // already recorded before the encoder sees pa
            assert(pa.moves == move && !later.moves);
            part_submit(&pa);
        } else assert(commit(final ? 7 : 0) == 7);
        assert(!g_part_moves && ended == 1 && submitted == !end_error);
        assert(hung == stop && lost == (error == VK_ERROR_DEVICE_LOST));
        assert(cpu == (!split && stop) && posted == (!split && !error));
        assert(recovered == (!split && error && !stop) && retired == posted + recovered && pipelines == retired);
        assert(g_slot_started[0] == posted && g_hrec[7].sub_ns == posted);
        assert(g_slot[0].sent == retired && grid == (retired ? (error ? 0 : 7) : -1));
        if (retired) assert(g_slot[0].tick == (error ? 13 : 12));
        if (!split) assert(!g_mlfg_recorded && mlfg == (error ? 0 : 12));

        if (stop) {
            part_submit(&later);
            if (split) assert(commit(7) == 7 && cpu == 1 && !posted && !retired);
            assert(ended == 1 && submitted == !end_error);
        } else if (split) {
            end_error = submit ? 0 : -1; submit_error = -1;
            part_submit(&later);
            assert(ended == 2 && !hung);
            assert(commit(7) == 7 && !hung && recovered == 1 && !posted && retired == 1);
        }
    }
}

static unsigned barriers;
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                    VkDependencyFlags dep, uint32_t n, const VkMemoryBarrier *b,
                    uint32_t nb, const VkBufferMemoryBarrier *bb, uint32_t ni, const VkImageMemoryBarrier *bi) {
    barriers++;
}
static void fill(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t d) {}
static void stamp(VkCommandBuffer c, VkPipelineStageFlagBits b, VkQueryPool p, uint32_t q) {}
static VkResult alloc(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *p) {
    *p = (VkCommandBuffer)2;
    return VK_SUCCESS;
}
static VkResult get(VkDevice d, VkQueryPool p, unsigned i, unsigned n, size_t s, void *out, VkDeviceSize z, VkQueryResultFlags f) {
    uint64_t *r = out; r[0] = 50 + 10 * i; r[1] = 1; return VK_SUCCESS;
}
static void report(void) {
    g_crumb_lv = 2;
    g_frame = 20; g_job_frame_set = 1; g_job_frame = 19;
    g_crumb_fence = 11;
    g_prep_fence = 12; S.serial = 2;
    g_cb = (VkCommandBuffer)1;
    vka_crumb(g_cb, CR_PART_BEGIN, 0);
    assert(g_crumb[1].fence == 12 && g_crumb[1].part == 1);
    g_cur_fence = 12;
    chunk();
    assert(g_crumb[2].kind == CR_PART_END && g_crumb[2].part == 1 && g_crumb[3].part == 2);
    assert(barriers == 6);
    g_oq_head = g_rc_paths = 1;
    for (unsigned fence = 12; fence < 12 + NSLOT; ++fence) {
        g_gate_next = 9;
        g_cb = (VkCommandBuffer)1;
        retired = posted = 0;
        expected = fence;
        assert(sub_commit(fence, 1) == fence);
    }
    assert(g_hrec[12 % NHREC].fence == 12 && g_hrec[12 % NHREC].frame == g_crumb[1].frame);
    assert(g_visibility[12 % NHREC] >> 19 == 12);
    g_slot_started[0] = 1;
    vka_exec_hang_report(12);
    assert(!strstr(line, "splits recorded"));
    g_ts_ok = 1;
    g_cal_prev[0][0] = 50; g_cal_prev[0][1] = 60;
    g_slot_parts[0] = 1;
    vka_exec_hang_parts(); assert(strstr(line, "previous use"));
    g_cal_prev[0][0] = g_cal_prev[0][1] = 0;
    vka_exec_hang_parts(); assert(strstr(line, "1 of 1"));
    g_slot_parts[0] = 2;
    g_slot_started[0] = 0;
    vka_exec_hang_report(12); assert(strstr(line, "splits recorded 1") && !strstr(line, "handed"));
}
int main(int argc, char **argv) {
    g_slot_i = g_slot_parts[0] = g_slot_ts[0] = 1;
    vk.vkEndCommandBuffer = end;
    vk.vkAllocateCommandBuffers = alloc;
    vk.vkCmdPipelineBarrier = barrier;
    vk.vkCmdFillBuffer = fill;
    qf.write = stamp;
    qf.get = get;
    if (!strcmp(argv[1], "report")) report();
    else if (!strcmp(argv[1], "loss")) {
        post_loss = 1;
        assert(commit(7) == 7 && posted && !cpu);
        assert(commit(7) == 7 && cpu == 1);
    } else errors();
}
void crash_report(void) {}
void vka_compute_report_log(void) {}
uint64_t vka_done(void) { return 6; }
uint64_t vka_fence_queued(void) { return 7; }
void vka_qtrace_dump(void) {}
