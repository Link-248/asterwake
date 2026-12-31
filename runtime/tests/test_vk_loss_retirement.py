"""Inject device loss while a replay part is beginning, then retire real event and query posts."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import take
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

ROOT = Path(__file__).resolve().parents[2]
VK = ROOT / 'runtime/vulkan'


class LossRetirement(unittest.TestCase):
    def test_lost_part_preserves_pending_guest_effects_without_driver_calls(self):
        device = (VK / 'vka_dev.c').read_text()
        # Use the actual fence ledger, CPU fallback, report writer and buffer begin path.
        # Only the driver, diagnostic output, and clocks are replaced.
        source = r'''
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan_core.h>
#define VLOG(...) ((void)0)
#define VLOGQ(g, ...) ((void)0)
#define LOGQ(g, ...) ((void)0)
#define LOG_ON(g) 0
#define VRED(...) ((void)0)
#define VKA_ENV(key, def) (def)
enum { HOLD_PCT = 10, HOLD_MS = 4, HOLD_LEAD_MS = 100 };
static int dm_auto_hold(void) { return 0; }
int vka_scene_plain(void) { return 0; }
#ifndef DM_GAME_RENDER_COND
#define DM_GAME_RENDER_COND 0
#endif
enum { SEGQ = 128, SHN = 4, OQ_N = 16, OQ_RB = 4, NVN_COUNTER_TYPE_TIMESTAMP = 1,
       NVN_COUNTER_TYPE_TIMESTAMP_TOP, NVN_COUNTER_TYPE_SAMPLES_PASSED, NVN_EVENT_SIGNAL_MODE_ADD, NVN_COUNTER_TYPE_ZCULL_STATS };
typedef struct { int kind; uint32_t mode, v, type; uint64_t addr, q0, q1; } pop;
static struct { VkDevice dev; int replay_hot; uint64_t tl_queued; pthread_mutex_t qmu; } V = {.qmu = PTHREAD_MUTEX_INITIALIZER};
static struct { PFN_vkResetCommandBuffer vkResetCommandBuffer; PFN_vkBeginCommandBuffer vkBeginCommandBuffer; } vk;
static struct { PFN_vkGetQueryPoolResults get; PFN_vkResetQueryPool hreset; VkQueryPool pool; } OQ;
static int lost, reset_calls, begin_calls;
static VkResult reset_result;
static VkResult reset(VkCommandBuffer cb, VkCommandBufferResetFlags f) { assert(!lost); reset_calls++; return reset_result; }
static VkResult begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo *i) { assert(!lost); begin_calls++; return VK_SUCCESS; }
static int vka_hung(void) { return lost; }
static VkCommandBufferResetFlags vka_cb_reset_flags(void) { return 0; }   // (vka.h: DM_VK_CB_RELEASE off)
static void vka_device_lost(const char *s) { lost = 1; }
static pthread_mutex_t g_oq_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_oq_acc, g_sh[1][SHN][SEGQ];
static _Atomic uint64_t g_fstart[64], g_fstart_f[64], g_rc_done, g_cal_post[8];
static _Atomic uint64_t g_oqs_unav, g_oqs_zero, g_oq_ready;
static _Atomic uint32_t g_sh_use[1][SHN], g_slot_use[1];
enum { NSLOT = 8 };
static _Atomic int g_synclog;
static VkQueryPool g_sqp = (VkQueryPool)1;
static PFN_vkGetQueryPoolResults g_sq_get;  // calling this after device loss fails the test
static double g_sq_ns = 1;
#define guest_ns() 600ull
#define nvn_timestamp_from_ns(x) (x)
#define nvn_timestamp_to_ns(x) (x)
#define now_ns() 700ull
#define ms_now() (0.0)
#define vka_qtrace(...) ((void)0)
#define vka_floor_done(...) ((void)0)
#define vka_floor_span(...) ((void)0)
#define tfc_done(...) ((void)0)
#define ps_done(...) ((void)0)
#define ps_read(...) 0ull
#define tfc_read(t) 0ull
#define unseen_done(o) ((void)0)
'''
        source += take('runtime/vulkan/vka_exec.c', 'rc_store_slot g_rc_slots g_rc_used g_rc_mu g_rc_live')
        source += take('runtime/vulkan/vka_gputime.c', 'report_ns')
        source += take('runtime/vulkan/vka_exec.c', 'rc_store replay_query replay_begin_buffer sh_get seg_time oq_done post_run')
        source += device[device.index('enum { POST_RING ='):device.index('void vka_recording(')]
        source += r'''
int main(int argc, char **argv) {
    V.replay_hot = argc > 1;
    assert(vka_fence_next() == 1 && vka_fence_last() == 1);
    vk.vkResetCommandBuffer = reset; vk.vkBeginCommandBuffer = begin;
    assert(replay_begin_buffer((VkCommandBuffer)1));
    assert(reset_calls == 1 && begin_calls == 1);
    uint32_t event = 0; uint64_t timestamp[2] = {0}, samples[2] = {0};
    pop *old = calloc(1, sizeof *old);
    old[0] = (pop){.kind = 1, .addr = (uintptr_t)&event, .v = 3};
    record_wait waiting = {.fence = 1, .since = 600, .active = 1};
    g_record_waits = &waiting;
    V.tl_queued = 1; vka_tick_post(1, 1, old, 1, post_run);
    assert(!waiting.active && waiting.extra == 100);
    g_record_waits = NULL;
    reset_result = VK_ERROR_DEVICE_LOST;
    assert(!replay_begin_buffer((VkCommandBuffer)1) && lost);
    assert(!replay_begin_buffer((VkCommandBuffer)1) && reset_calls == 2 && begin_calls == 1);
    pop *ops = calloc(4, sizeof *ops);
    ops[0] = (pop){.kind = 1, .mode = NVN_EVENT_SIGNAL_MODE_ADD, .addr = (uintptr_t)&event, .v = 2};
    ops[1] = (pop){.kind = 2, .type = NVN_COUNTER_TYPE_TIMESTAMP, .addr = (uintptr_t)timestamp, .v = 1, .q0 = 2};
    if (DM_GAME_RENDER_COND == 2) {
        static rc_store_slot slot;
        g_rc_slots = &slot; g_rc_live = 1;
        slot.addr = (uintptr_t)timestamp; slot.mask = 0x0f; ops[1].q1 = 1;
        timestamp[0] = 0xaaaaaaaafedcba98ull;   // a newer write covers the low word
    }
    atomic_store(&g_slot_use[0], 2);  // would require a live query
    ops[2] = (pop){.kind = 5, .mode = 1, .addr = (uintptr_t)samples, .q0 = 0, .q1 = 3};
    ops[3] = (pop){.kind = 6, .q0 = 3, .q1 = 4};  // abandoned queries cannot be host-reset
    vka_fence_cpu(2, ops, 4, post_run);
    assert(g_done == 0 && !event && g_submitted == 2);
    for (unsigned i = 1; i <= 2; i++) {
        post_rec *p = &g_post[i]; assert(p->tick == i && p->fence == i); p->run(p->ops, p->n);
    }
    assert(event == 5 && samples[0] == 3 && samples[1] == 600);
    if (DM_GAME_RENDER_COND == 2) {
        assert(timestamp[0] == 0xfedcba98 && !g_rc_live && g_rc_free == 1);
    } else assert(timestamp[0] == 600);
    assert(timestamp[1] == 600 && atomic_load(&g_oq_ready) == 0);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / 'retire.c'
            binary = c.with_suffix('')
            c.write_text(source)
            for mode in (0, 2):
                subprocess.run(['cc', f'-DDM_GAME_RENDER_COND={mode}', '-std=gnu11', '-fsanitize=address,undefined', '-pthread',
                                *INCLUDES, '-I', str(ROOT / 'third_party/vulkan-headers/include'), '-I', str(ROOT / 'runtime/vulkan'), str(c),
                                '-o', str(binary), '-lm'], check=True)
                subprocess.run([str(binary)], check=True)
                subprocess.run([str(binary), "hot"], check=True)


if __name__ == '__main__':
    unittest.main()
