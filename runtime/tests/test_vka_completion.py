"""Android replay: a fence ends with its own commit, after that commit's effects, whatever other queues wait for."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from prepare.tests.vka_replay import HERE, run_replay
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.', 'third_party/vulkan-headers/include')]


VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


def completion(*args):
    run_replay("completion", *args, sources=(HERE / "waits.c", HERE / "retire.c"))


class CompletionOrder(unittest.TestCase):
    def test_hang_report_identifies_the_pending_work(self):
        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vulkan/vka_hangparts.h"
static struct { unsigned barriers; } vk;
#define vkCmdPipelineBarrier(...) barriers++
#define vka_hung() 0
#define vka_crumbs_level() 2
#define watch_copy(...) ((void)0)
#define fill_range(...) ((void)0)
#define VKA_ENV(k, d) (d)
#define VLOG(...) ((void)0)
#define vka_rp_zstats(...) ((void)0)
#define vka_gbar_settle(cb) ((void)0)
#define part_moves_take() 0
#define gate_take() 0
#define now_ns() 1
static struct { int n; } *g_drops;
static struct { uint64_t serial; } S;
static unsigned g_slot_i = 1, g_slot_parts[] = {1}, g_part_draws[1][2];
static uint64_t g_frame, g_stat_draws, g_chunk_d0;
static VkCommandBuffer g_cb = (VkCommandBuffer)1, next = (VkCommandBuffer)2;
enum { QPS = 4, NCHUNK = 1 };
"""
        code += take(VK / 'vka.h', 'VKA_NSLOT CR_PART_BEGIN')
        code += take(VK / 'vka_exec_parts.h', 'NSLOT NHREC hrec_state')
        code += take(VK / 'vka_gputime.c', 'g_hrec g_visibility g_last_visibility record_visibility')
        replay = VK / 'vka_exec.c'
        code += take(replay, 'part_arg g_cur_fence g_next_fence vka_rp_prep_fence g_job_frame g_job_frame_set vka_rp_frame')
        code += take(VK / 'vka_crumbs.c', 'CRUMB_N crumb_t g_crumb g_crumb_id g_crumb_fence g_crumb_lv vka_crumb')
        chunk = take(replay, 'chunk')
        commit = take(replay, 'sub_commit')
        report = take(VK / 'vka_gputime.c', 'vka_exec_hang_report')
        code += r"""
static char line[192];
static uint64_t g_slot_frame[] = {19}, g_slot_started[1];
static uint64_t g_cal_prev[1][4] = {{50, 60}};
static unsigned g_part_seen, g_slot_ts[NSLOT] = {1};
static struct { uint64_t fence; } g_slot[1];
#define VRED(...) snprintf(line, sizeof line, __VA_ARGS__)
#define g_ts_ok 1
#define vka_is_lost() 0
#define vka_device_lost(...) assert(0)
static VkResult get(VkDevice d, VkQueryPool p, unsigned i, unsigned n, size_t s, void *out, VkDeviceSize z, VkQueryResultFlags f) {
    uint64_t *r = out; r[0] = 50 + 10 * i; r[1] = 1; return VK_SUCCESS;
}
static struct { PFN_vkGetQueryPoolResults get; } qf = {get};
static VkQueryPool g_qp;
static struct { VkDevice dev; } V;
""" + take(VK / 'vka_gputime.c', 'vka_exec_hang_parts') + r"""
static void show_splits(void) {
""" + report[report.index('unsigned k ='):report.index('vka_qtrace_dump()')] + r"""
}
int main(void) {
    g_frame = 20; g_job_frame_set = 1; g_job_frame = 19;
    g_crumb_fence = 11;   // The last commit was on a different queue.
    g_prep_fence = 12; S.serial = 2;
    vka_crumb(g_cb, CR_PART_BEGIN, 0);
    assert(g_crumb[1].fence == 12 && g_crumb[1].part == 1);
    g_cur_fence = 12;
    unsigned k = 0;
""" + chunk[chunk.index('uint32_t part ='):chunk.index('vka_up_flush()')] + r"""
    vka_crumb(next, CR_PART_BEGIN, 0);
    assert(g_crumb[2].kind == CR_PART_END && g_crumb[2].part == 1 && g_crumb[3].part == 2);
    assert(vk.barriers == 6);
    uint64_t g_sub_draws0 = 0, g_stat_ops = 0, g_sub_ops0 = 0, g_stat_skipped = 0, g_sub_skip0 = 0, g_sub_t0 = 0;
    unsigned g_oq_head = 1, g_sub_queries0 = 0, g_rc_paths = 1;
    for (unsigned fence = 12; fence < 12 + NSLOT; ++fence) {
""" + commit[commit.index('g_hrec[fence %'):commit.index('if (g_rc_paths &')] + r"""
    }
    assert(g_hrec[12 % NHREC].fence == 12 && g_hrec[12 % NHREC].frame == g_crumb[1].frame);
    assert(g_visibility[12 % NHREC] >> 19 == 12);
    g_slot_started[0] = 1;  // Waiting to reuse the oldest slot. Its timestamps are still live.
    show_splits(); assert(!*line);
    g_slot_parts[0] = 1;
    vka_exec_hang_parts(); assert(strstr(line, "previous use"));
    g_cal_prev[0][0] = g_cal_prev[0][1] = 0;
    vka_exec_hang_parts(); assert(strstr(line, "1 of 1"));
    g_slot_parts[0] = 2;
    g_slot_started[0] = 0;  // The encoder need not have submitted the part yet.
    show_splits(); assert(strstr(line, "splits recorded 1") && !strstr(line, "handed"));
}
"""
        self.run_fixture(code)

    def test_lost_device_exit_request(self):
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>
#define __ANDROID__ 1
#define pthread_setname_np(...) ((void)0)
#define LOG(...) ((void)0)
#define now_ns() 0
static int lost, protected, watchdog, message, running;
// Once a hang is declared even an unsubmitted batch can report device loss.
static _Atomic int vka_hang_declared;
static int vka_is_lost(void) { return lost || vka_hang_declared; }
static pthread_mutex_t g_tlsmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_tlsfcv = PTHREAD_COND_INITIALIZER, g_tlscv = PTHREAD_COND_INITIALIZER;
#define VKA_ENV(k, d) (d)
#define VRED(...) ((void)0)
#define vka_exec_hang_report(...) ((void)0)
#define vka_gate_hang_report() ((void)0)
#define vka_exec_hang_parts() assert(!lost)
#define fault_report() assert(lost)
#define pthread_create(th, attr, fn, arg) (fn(arg), 0)
#define pthread_detach(th) ((void)0)
static void plat_after_ns(uint64_t ns, void (*f)(void *), void *p) { watchdog = ns == 1500000000; }
static int written;
static void hlecount_flush(void) {}
void dm_rec_finish(void) {}
void dm_cheats_exit(void) { assert(watchdog && !running && !message); written = 1; }   // on disk before the game may use up the watchdog
void dm_audio_suspend(int on) {
    assert(written && !running && message == (lost && protected ? 4 : 0));
}
void dm_gfx_suspend(int on) { assert(!running); }
void vka_pso_clean_exit(void) {}
void vka_sup_report(void) {}
void nxin_release(void) {}
enum { MSG_EXIT = 4, LC_EXIT_BEGIN = 11, LC_EXIT_END };
static void lifecycle_post(int ev) { running = ev == LC_EXIT_BEGIN; }
static void mq_push(uint32_t m);
"""
        code += take('runtime/services/hle_oe.c', 'g_exit_section dm_exit_section dm_exit_request')
        code += r"""
static void mq_push(uint32_t m) {
    assert(watchdog && running && !message);
    message = m;
    assert(!dm_exit_request(0));  // Stop overlaps after the game took the message.
    g_exit_section = 0;   // The game finished its save.
}
"""
        code += take('runtime/shell/launcher.c', 'nxhost_lifecycle')
        code += take('runtime/shell/hle_lifecycle.c', 'shutdown_late dm_host_shutdown')
        code += take(VK / 'vka_dev.c', 'hang_exit_main hang_declare')
        code += r"""
void vka_atlas_report(void) {}
int main(void) {
    for (lost = 0; lost < 2; ++lost) for (protected = 0; protected < 2; ++protected) {
        pid_t p = fork(); assert(p >= 0);
        if (!p) { g_exit_section = protected; hang_declare(2, 1, 0, lost ? "submit returned -4" : "no progress"); _exit(1); }
        int s; assert(waitpid(p, &s, 0) == p && WIFEXITED(s) && WEXITSTATUS(s) == 0);
    }
}
"""
        self.run_fixture(code)

    def test_replayed_sync_and_loss_after_submit(self):
        exe = whole(VK / "vka_exec.c")
        a = exe.index("case OP_FENCE_SYNC:   // inline"); sync = exe[a:exe.index("case OP_RENDER_COND:", a)]
        a = exe.index("cpu_effects:"); lost = exe[a:exe.index("\n}", a)]
        self.run_fixture(r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef struct { uint32_t magic, fenced; uint64_t fence; } sync_t;
enum { OP_FENCE_SYNC = 1 };
static uint64_t g_cur_fence, g_last_tick, posted; static int g_cb, cpu;
static uint64_t vka_fence_last(void) { return 20; }
static void abandon_recording(void) {}
static void post_run(void *p, int n) {}
static void vka_tick_post(uint64_t t, uint64_t f, void *p, int n, void (*fn)(void *, int)) { assert(f == 11 && fn == post_run); posted = t; }
static void vka_fence_cpu(uint64_t f, void *p, int n, void (*fn)(void *, int)) { cpu++; }
static void replay(sync_t *s) { const void *a = &s; switch (OP_FENCE_SYNC) { """ + sync + r""" } }
static uint64_t loss(void) { uint64_t fence = 11, ends = 11; void *ops = 0; int n = 0; goto cpu_effects;
""" + lost + r"""
}
int main(void) {
    sync_t s = {0, 1, 11}; g_cur_fence = 10; replay(&s); assert(s.fence == 11);    // submission 11 fenced it while 10 was still to be replayed
    s.fenced = 0; replay(&s); assert(!s.fenced);                                   // made anew by the game meanwhile
    g_cur_fence = 0; replay(&s); assert(s.fenced && s.fence == 21);                // inline: the fence to come
    g_last_tick = 7; assert(loss() == 11 && posted == 7 && !cpu);                  // submitted, then the device was lost: tick 7 is posted
    g_last_tick = 0; assert(loss() == 11 && cpu == 1);
}
""")

    def test_failed_replay_stops_before_later_parts(self):
        exe = whole(VK / "vka_exec.c")
        present = (VK / "vka_present.c").read_text()

        def part(first, end):
            start = exe.index(first)
            return exe[start:exe.index(end, start)]

        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int VkResult, VkCommandBuffer, VkSemaphore, VkPipelineStageFlags;
enum { VK_NULL_HANDLE, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ERROR_DEVICE_LOST = -4 };
static int hung, end_error, submit_error, ended, submitted, cpu, posted, recovered, retired, g_cb;
static _Atomic int g_device_lost;
static uint64_t g_last_tick;
#define vka_hung() hung
#define vka_done() 6
#define VRED(...) ((void)0)
#define vka_qtrace(...) ((void)0)
static void hang_declare(uint64_t want, uint64_t at, double s, const char *why) {
    assert(at == 6 && want == 7 && !hung);
    hung = 1;
}
static VkResult end(int cb) { assert(cb && !hung); ended++; return end_error; }
static struct { VkResult (*vkEndCommandBuffer)(int); } vk = {end};
static struct { void (*write)(int, int, int, uint32_t); } qf;
enum { VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qp };
#define cal_submit(...) ((void)0)
#define vka_gate_sem() 1
static VkResult submit(int cb, uint64_t *tick, uint64_t gate) {
    assert(cb && !hung && gate == 9);
    submitted++;
    if (!submit_error && tick) *tick = 12;
    return submit_error;
}
#define vka_submit(cb, tick, n, sem, val, stage, bin) submit(cb, tick, *(val))
#define vka_submit_gate submit
#define vka_gate_unsignalled(g) 0
"""
        code += take(VK / 'vka_dev.c', 'vka_device_lost vka_replay_failed')
        code += take('runtime/vulkan/vka_exec.c', 'g_part_moves vka_rp_image_move part_moves_take')
        code += take('runtime/vulkan/vka_exec.c', 'part_arg g_gate_next gate_take vka_rp_gate_pending vka_rp_gate_last part_submit')
        # Stop at the first access to the swapchain.
        start = present.index("static int present_one(")
        code += "typedef int pq_item; static int g_surf = 1;\n"
        code += present[start:present.index("    { static int rw =", start)] + "    return 1;\n}\n"
        code += r"""
#define NSLOT 1
#define NHREC 1
static struct { uint64_t sub_ns; } g_hrec[1];
static struct { uint64_t fence, tick; int sent; } g_slot[1];
static int g_slot_i = 1, g_slot_ts[1], g_slot_started[1], g_cal_on[1], g_cal_sig[1], g_t_cm_sub, g_sub_t0;
#define now_ns() 1
static int grid, g_mlfg_recorded, mlfg;
#define VKA_MLFG 1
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
#define vka_fence_recover(f, g, ...) (assert(!hung && (f) == ends && (g) == 9), recovered++, 13)
#define abandon_recording() (g_cb = 0)
#define vka_tick_post(t,f,...) (assert((t) == 12 && (f) == ends), posted++)
#define vka_fence_cpu(f,...) (assert(hung && (f) == ends), cpu++)
static uint64_t commit(uint64_t ends) {
    uint64_t fence = 7, tc1 = 0; unsigned ks = 0;
    g_gate_next = 9; g_last_tick = 0; g_cb = 1; g_mlfg_recorded = 1; mlfg = -1;
""" + part("    if (vka_hung()) goto cpu_effects;", "    unsigned k = (g_slot_i") + part(
            "    int moves = part_moves_take();", "    g_rec_ns +=") + part(
            "    uint64_t gt = gate_take();", "    if (atomic_load_explicit(&g_synclog") + r"""
    return fence;
""" + part("cpu_effects:", "uint64_t mtl_last_fence(") + r"""
static part_arg split_part(void) {
    unsigned k = 0, part = 1, ts = 0, next = 2;
    enum { QPS = 8 };
    g_cb = 1; g_gate_next = 9;
""" + part("    part_arg pe =", "\n") + r"""
    assert(!pb.moves && !g_part_moves);
    return pe;
}
int main(void) {
    const int errors[] = {0, -1, -2, VK_ERROR_DEVICE_LOST};
    for (int move = 0; move <= 1; move++) for (int final = 0; final <= 1; final++)
    for (int split = 1; split >= 0; split--) for (int submit = 0; submit <= 1; submit++)
    for (unsigned i = 0; i < sizeof errors / sizeof *errors; i++) {
        int error = errors[i], stop = error && (move || error == VK_ERROR_DEVICE_LOST);
        hung = g_device_lost = ended = submitted = cpu = posted = recovered = retired = pipelines = 0;
        grid = -1; g_slot_ts[0] = g_sub_t0 = 1;
        g_slot_started[0] = g_hrec[0].sub_ns = g_slot[0].sent = 0;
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
        assert(hung == stop && g_device_lost == (error == VK_ERROR_DEVICE_LOST));
        assert(cpu == (!split && stop) && posted == (!split && !error));
        assert(recovered == (!split && error && !stop) && retired == posted + recovered && pipelines == retired);
        assert(g_slot_started[0] == posted && g_hrec[0].sub_ns == posted);
        assert(g_slot[0].sent == retired && grid == (retired ? (error ? 0 : 7) : -1));
        if (retired) assert(g_slot[0].tick == (error ? 13 : 12));
        if (!split) assert(!g_mlfg_recorded && mlfg == (error ? 0 : 12));
        assert(present_one(NULL, 0) == !stop);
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
"""
        self.run_fixture(code)

    def test_sparse_buffer_queue_loss(self):
        completion("sparse")

    def test_overlapping_fence_waits(self):
        completion("overlap")

    def test_each_commit(self):
        completion("commits")

    def test_objects_freed_after_their_fence(self):
        completion("objects")

    def test_recover(self):
        completion("recover")

    def test_placement(self):
        completion("affinity")

    def test_inline_retirement_waits_for_this_submission(self):
        for args in ((), ("hot",), ("hot", "worker")):
            with self.subTest(args=args):
                completion("retirement", *args)

    def test_staging(self):
        for event in ("event", "parked", "learned"):
            for mode in (("1",) if event == "parked" else ("1", "2")):
                with self.subTest(event=event, mode=mode):
                    completion("staging", event, mode)

    def run_fixture(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "completion"
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-pthread",
                            "-fsanitize=address,undefined", *INCLUDES, "-I", VK, "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
