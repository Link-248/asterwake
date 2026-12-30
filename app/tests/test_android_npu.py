"""Host-side contracts for Android accelerator jobs, selection and packaged inputs."""
import hashlib
import importlib.util
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile
import launcher_src
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

ROOT = Path(__file__).resolve().parents[2]
JAVA = launcher_src.APP / 'main/java/dev/nxnative/android'
spec = importlib.util.spec_from_file_location('stage_npu', ROOT / 'platform/android/tools/stage_npu.py')
stage_npu = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stage_npu)


class Accelerator(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'needs C compiler')
    def test_fsr4_render_sizes_and_completed_outputs(self):
        vk = ROOT / 'runtime/vulkan'
        hook = whole(vk / 'vka_draw.c')
        pipeline = (vk / 'fsr4npu/fsr412_lite.c').read_text()
        self.assertIn('!f4_render_size(a->w, a->h)', hook)
        self.assertIn('!f4_render_size(iw, ih)', hook)
        self.assertIn('!f4_render_size(rw, rh)', pipeline)
        # Exercise the renderer's actual status code without a Vulkan or HTP device.
        report = take('runtime/vulkan/vka_draw.c', 'f4_mu F4_GPU f4_status f4_failure f4_msg f4_done nxhost_fsr4_status')
        with tempfile.TemporaryDirectory() as d:
            main = Path(d) / 'render.c'
            main.write_text(r'''
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "runtime/vulkan/fsr4npu/fsr4_size.h"
static uint64_t now = 1;
static uint64_t ss_now(void) { return now; }
#define VKA_ENV(name, def) 5
''' + report + r'''
int main(void) {
    assert(f4_small_target(960,540,1280,720) && f4_small_target(610,343,1280,720));
    assert(!f4_small_target(1281,720,1280,720) && !f4_small_target(1280,721,1280,720));
    assert(!f4_small_target(960,540,1920,1080) && !f4_small_target(960,540,1280,719));
    assert(!f4_small_target(0,540,1280,720));
    F4Layout full = f4_layout(0), small = f4_layout(1);
    assert(full.plane == 8342464 && full.output == 16687104 && full.stride == 25030656);
    assert(small.plane == 3718464 && small.output == 7438336 && small.stride == 11157504);
    uint32_t g0[][2] = {{0,0},{120,68},{94,1},{30,135},{94,1},{47,1},{8,270},{47,1},{8,270},{94,1},{60,34}};
    uint32_t g1[][2] = {{0,0},{80,45},{63,1},{20,90},{63,1},{32,1},{5,180},{32,1},{5,180},{63,1},{40,23}};
    assert(!memcmp(full.groups,g0,sizeof g0) && !memcmp(small.groups,g1,sizeof g1));
    for (int tier=0; tier<2; ++tier) {
        F4Layout p = f4_layout(tier);
        assert(p.output >= 2*p.plane && p.stride >= p.output+p.plane);
        assert(!(p.output%4096) && !(p.stride%4096));
        for (int i=0; i<9; ++i) {
            int factor = (i==3 || i==4) ? 4 : (i==0 || i==2 || i==5) ? 2 : 1;
            assert(p.tensor[i][0]*factor==p.w && p.tensor[i][1]*factor==p.h);
        }
    }
    assert(f4_render_size(1280, 720) && f4_render_size(900, 506));
    assert(f4_render_size(600, 338) && f4_render_size(640, 360));
    assert(f4_render_size(426, 240) && f4_render_size(1920, 1080));
    assert(!f4_render_size(425, 240) && !f4_render_size(426, 239));
    assert(!f4_render_size(1921, 1080) && !f4_render_size(1920, 1081));
    assert(!f4_render_size(-1, 360) && !f4_render_size(0, 0));
    char line[160];
    assert(nxhost_fsr4_status(line, sizeof line, 1, 1, 1) && strstr(line, "idle"));
    f4_msg("game network (NPU: compiling)");
    assert(nxhost_fsr4_status(line, sizeof line, 1, 1, 1) && strstr(line, "compiling"));
    f4_done(900, 506, 1920, 1080, 0, 0, "compiling");
    assert(nxhost_fsr4_status(line, sizeof line, 1, 1, 1) && strstr(line, "GPU 900x506 -> 1920x1080"));
    assert(!nxhost_fsr4_status(line, sizeof line, 0, 1, 0) && !line[0]);
    assert(nxhost_fsr4_status(line, sizeof line, 0, 0, 1) && !strcmp(line, "FSR4.1 Lite: 900x506 -> 1920x1080"));
    assert(nxhost_fsr4_status(line, sizeof line, 1, 0, 0) && !strcmp(line, "FSR4.1 Lite: GPU (NPU: compiling)"));
    f4_done(600, 338, 1920, 1080, 1, 3500, "ready");
    assert(nxhost_fsr4_status(line, sizeof line, 1, 1, 1) && strstr(line, "NPU 3.5 ms 600x338 -> 1920x1080"));
    assert(nxhost_fsr4_status(line, sizeof line, 0, 1, 0) && !strcmp(line, "FSR4.1 Lite: 3.5 ms"));
    assert(nxhost_fsr4_status(line, sizeof line, 1, 0, 0) && !strcmp(line, "FSR4.1 Lite: NPU"));
    assert(!nxhost_fsr4_status(line, sizeof line, 0, 0, 0));
    f4_msg("no FSR output");
    assert(!nxhost_fsr4_status(line, sizeof line, 0, 1, 1));
    assert(nxhost_fsr4_status(line, sizeof line, 1, 1, 1) && !strstr(line, "3.5 ms"));
    f4_done(1536, 864, 1920, 1080, F4_SGSR, 0, NULL);
    assert(nxhost_fsr4_status(line, sizeof line, 1, 1, 1) && strstr(line, "SGSR 1 (RGB10A2) 1536x864 -> 1920x1080"));
    assert(nxhost_fsr4_status(line, sizeof line, 1, 0, 0) && !strstr(line, "1536"));
    assert(!nxhost_fsr4_status(line, sizeof line, 0, 1, 0));
    f4_done(1536, 864, 1920, 1080, F4_GAME, 0, NULL);
    assert(nxhost_fsr4_status(line, sizeof line, 1, 0, 0) && strstr(line, "game network"));
    now += 3000000001ull;
    assert(nxhost_fsr4_status(line, sizeof line, 1, 1, 1) && strstr(line, "idle"));
    f4_failure("files missing");
    now += 3000000001ull;
    assert(nxhost_fsr4_status(line, sizeof line, 1, 1, 1) && strstr(line, "files missing"));
    assert(!nxhost_fsr4_status(line, sizeof line, 0, 1, 1));
}
''')
            exe = Path(d) / 'render'
            subprocess.run(['cc', '-std=c11', '-pthread', *INCLUDES, '-I', ROOT, main, '-o', exe], check=True)
            subprocess.run([exe], check=True)

    @unittest.skipUnless(shutil.which('cc'), 'needs C compiler')
    def test_lite_switches_graph_without_reusing_history(self):
        selector = take('runtime/vulkan/vka_draw.c', 'f4_ready')
        with tempfile.TemporaryDirectory() as d:
            main = Path(d) / 'tier.c'
            main.write_text(r'''
#include <assert.h>
#include <stdio.h>
typedef struct { int has_ext_ahb; } Device;
typedef struct { int created, reset; } Tier;
static Tier t[2];
static struct { Device d; int has_small; Tier *lite, *tier[2]; char dir[1]; } g_f4;
#define VKA_ENV(name, def) (def)
#define vka_env_str(...) 0
#define VLOG(...)
#define VRED(...)
#define f4_msg(...)
#define f4_init() 1
#define wl_fsr412_lite_reset(t) ((t)->reset++)
#define wl_fsr412_lite_is_gpu_ready(t) ((t)->created)
static Tier *wl_fsr412_lite_create(Device *d, char *path, char *power, int small, int overlap) {
    assert(overlap == (small && d->has_ext_ahb));
    assert(!t[small].created++);
    return &t[small];
}
''' + selector + r'''
int main(void) {
    g_f4.d.has_ext_ahb = 1;
    assert(f4_ready(1) && g_f4.lite == &t[0]); // no 720p assets
    g_f4.has_small = 1;
    assert(f4_ready(1) && g_f4.lite == &t[1]);
    assert(f4_ready(0) && g_f4.lite == &t[0]);
    assert(f4_ready(1) && g_f4.lite == &t[1]);
    assert(f4_ready(1) && t[1].reset == 1 && t[0].reset == 1);
}
''')
            exe = Path(d) / 'tier'
            subprocess.run(['cc', '-std=c11', main, '-o', exe], check=True)
            subprocess.run([exe], check=True)

    def test_npu_history_contract(self):
        vk = ROOT / 'runtime/vulkan'
        hook = whole(vk / 'vka_draw.c')
        pipeline = (vk / 'fsr4npu/fsr412_lite.c').read_text()
        first = hook.split('use[F4_N] = {', 1)[1].split(',', 1)[0]
        self.assertIn('VK_IMAGE_USAGE_TRANSFER_SRC_BIT', first)
        self.assertEqual(hook.count('WLFSR4_FLAG_COLOR_ONLY'), 1)
        self.assertIn('fd.flags = WLFSR4_FLAG_COLOR_ONLY;', hook)
        self.assertIn('frame != last_frame + 1', hook)
        self.assertIn('frame = vka_rp_frame()', hook)
        self.assertIn('transfer != last_transfer', hook)
        self.assertIn('vka_after(recording > last ? recording : last, f4_free, a)', hook)
        self.assertIn('k.reset = (do_reset || (frame->flags & WLFSR4_FLAG_COLOR_ONLY))', pipeline)
        self.assertNotIn('COLOR_ONLY', pipeline[pipeline.index('int paired = !c->need_reset'):pipeline.index('int disp_res_mv')])
        self.assertIn('gpu_previous = overlap && paired && state == F4_DISCARD', pipeline)
        self.assertIn('gpu_previous ? c->npu_color_copy[prev].view : vcol', pipeline)
        self.assertIn('gpu_previous ? &c->npu_prev_c[prev] : &k', pipeline)
        read = pipeline.split('c->npu_color_copy[prev].view, VK_IMAGE_LAYOUT_GENERAL', 1)[1].split('l4_run_pass', 1)[0]
        for flag in ('STAGE_HOST', 'STAGE_TRANSFER', 'ACCESS_TRANSFER_WRITE', 'ACCESS_SHADER_READ'):
            self.assertIn('VK_' + ('PIPELINE_' if flag.startswith('STAGE') else '') + flag + '_BIT', read)
        # Warmup and GPU-only frames use separate scratch from the HTP worker.
        self.assertIn('l4_write_sets(c, wslot, c->scratch.buf', pipeline)
        self.assertIn('l4_write_sets(c, slot, c->scratch.buf', pipeline)
        self.assertIn('return wrote_out ? 2', pipeline)

    @unittest.skipUnless(shutil.which('cc'), 'needs C compiler')
    def test_fsr4_frame_identity(self):
        with tempfile.TemporaryDirectory() as d:
            main = Path(d) / 'test.c'
            main.write_text(r'''
#include <assert.h>
#include "runtime/vulkan/fsr4npu/fsr4_slot.h"

int main(void) {
    F4Slot s = {.seq = 7};
    assert(!f4_valid(s, 7));                       // not done
    f4_finish(&s, 6, 1, 42);
    assert(!s.done);                              // last job completed late
    f4_finish(&s, 7, 0, 0);
    f4_finish(&s, 7, 1, 42);
    assert(!f4_valid(s, 7));                      // errors are terminal
    s = (F4Slot){.seq = 8};
    f4_finish(&s, 8, 1, 42);
    assert(f4_valid(s, 8) && s.us == 42 && !f4_valid(s, 9));
    int late = 0;
    assert(f4_collect(s, 8, &late) == F4_USE && !late);
    s = (F4Slot){.seq = 9};
    assert(f4_collect(s, 9, &late) == F4_BUSY && late);
    f4_finish(&s, 8, 1, 15);
    assert(f4_collect(s, 9, &late) == F4_BUSY && late);
    f4_finish(&s, 9, 1, 15);
    assert(f4_collect(s, 9, &late) == F4_DISCARD && !late);
    s = (F4Slot){.seq = 10};
    f4_finish(&s, 10, 1, 15);
    assert(f4_collect(s, 10, &late) == F4_USE && !late);
    assert(f4_collect(s, 11, &late) == F4_ERROR);
    s = (F4Slot){.seq = 11};
    assert(f4_collect(s, 11, &late) == F4_BUSY && late);
    f4_finish(&s, 11, 0, 0);
    assert(f4_collect(s, 11, &late) == F4_ERROR);

    for (int mask=0; mask<16; ++mask)
        assert(f4_can_overlap(mask&1, mask&2, mask&4, mask&8) == (mask==7));
    F4Slot prev = {.seq=2}, older = {.seq=1};
    assert(f4_overlap(prev, 2, older, 0) == F4_DISCARD);
    assert(f4_overlap(prev, 2, older, 1) == F4_BUSY);
    f4_finish(&older, 1, 1, 15);
    assert(f4_overlap(prev, 2, older, 1) == F4_DISCARD);
    f4_finish(&prev, 2, 1, 20);
    assert(f4_overlap(prev, 2, older, 1) == F4_USE);
    assert(f4_overlap(prev, 3, older, 1) == F4_ERROR);
    assert(f4_overlap(prev, 2, prev, 1) == F4_ERROR);
    older.ok = 0;
    assert(f4_overlap(prev, 2, older, 1) == F4_ERROR);
    prev.ok = 0;
    assert(f4_overlap(prev, 2, older, 0) == F4_ERROR);
    prev = (F4Slot){0,1,1,1};
    older = (F4Slot){UINT32_MAX,1,1,1};
    assert(f4_overlap(prev, 0, older, 1) == F4_USE);
    F4Pairs pairs = {0};
    assert(f4_reserve_pair(&pairs, 0, 0) == -1);
    for (int idx = 0; idx < F4_PAIRS; ++idx)
        assert(f4_reserve_pair(&pairs, 9 + idx/2, 8) == 2 * idx);
    assert(f4_reserve_pair(&pairs, 20, 8) == -1);
    assert(f4_reserve_pair(&pairs, 20, 9) == 0);
    assert(f4_reserve_pair(&pairs, 20, 9) == 2);
    assert(f4_reserve_pair(&pairs, 20, 9) == -1);
    assert(f4_reserve_pair(&pairs, 20, 10) == 4);
}
''')
            exe = Path(d) / 'test'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', *INCLUDES, '-I', ROOT, main, '-o', exe], check=True)
            subprocess.run([exe], check=True)

    @unittest.skipUnless(shutil.which('cc'), 'needs C compiler')
    def test_dedicated_driver_selection(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            (folder / 'android').mkdir()
            (folder / 'android/NeuralNetworks.h').write_text(r'''
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
enum { UNKNOWN, OTHER, CPU, GPU, ANEURALNETWORKS_DEVICE_ACCELERATOR };
typedef int ANeuralNetworksDevice;
typedef int ANeuralNetworksModel;
typedef int ANeuralNetworksCompilation;
static int selected, calls, devices[] = {CPU, GPU, OTHER, UNKNOWN, 4, 4};
static int ANeuralNetworks_getDevice(uint32_t i, int **d) {
    if (i >= 6) return 1;
    *d = &devices[i];
    return 0;
}
static int ANeuralNetworksDevice_getType(int *d, int32_t *t) { *t = *d; return 0; }
static int ANeuralNetworksModel_getSupportedOperationsForDevices(int *m, const int **ds, int n, bool *ok) {
    assert(n == 1 && *ds == &devices[5]);
    *ok = *m > 0;
    return *m < 0;
}
static int ANeuralNetworksCompilation_createForDevices(int *m, const int **ds, int n, int **result) {
    assert(n == 1 && *ds == &devices[5]);
    calls++;
    if (*m == 2) return 1;
    *result = &selected;
    return 0;
}
''')
            main = folder / 'main.c'
            main.write_text(r'''
#include <stddef.h>
#include "runtime/vulkan/npu_devices.h"
int main(void) {
    for (unsigned i = 0; i < 4; i++) assert(!dm_accelerator(i));
    assert(!dm_accelerator(6));
    assert(dm_accelerator(4) == &devices[4]);
    const int *dev = dm_accelerator(5);
    int *out = NULL;
    for (int m = -1; m <= 2; ++m) {
        out = NULL;
        assert(dm_compile_one(&m, dev, &out) == (m == 1));
        assert(out == (m == 1 ? &selected : NULL));
    }
    assert(calls == 2);
    uint8_t x[256], y[256], z[256];
    for (int i = 0; i < 256; ++i) {
        x[i] = 128 + i % 32;
        y[i] = 128 + i % 13;
        z[i] = 128 + i % 32 + i % 13;
    }
    assert(dm_npu_add_ok(x, y, z, 256));
    z[255] ^= 1;
    assert(!dm_npu_add_ok(x, y, z, 256));
}
''')
            exe = folder / 'test'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', *INCLUDES, '-I', folder, '-I', ROOT, main, '-o', exe], check=True)
            subprocess.run([exe], check=True)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'needs JDK')
    def test_helper_and_motion(self):
        with tempfile.TemporaryDirectory() as d:
            main = Path(d) / 'Test.java'
            main.write_text('''
package dev.nxnative.android;
class Test {
    public static void main(String[] args) {
        for (int code = -1; code < 6; ++code) {
            assert NpuPolicy.request(false, code, 4, 3) == (code == 2);
            assert NpuPolicy.request(true, code, 4, -1);
            assert !NpuPolicy.request(true, code, 4, 4);
            assert !NpuPolicy.request(false, code, 4, 4);
            assert !NpuPolicy.request(true, code, -1, 0);
        }
        for (int i = 0; i < 8; ++i) {
            boolean available = NpuPolicy.canUseMotion((i&1)!=0, (i&2)!=0, (i&4)!=0);
            assert available == (i == 3);
        }
    }
}''')
            subprocess.run(['javac', '-d', d, JAVA / 'NpuPolicy.java', main], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.Test'], check=True)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'needs JDK')
    def test_activation_device_identity_and_current_boot(self):
        with tempfile.TemporaryDirectory() as d:
            main = Path(d) / 'Test.java'
            main.write_text(r'''
package dev.nxnative.android;
import java.nio.file.*;
import static dev.nxnative.android.NpuPolicy.*;
class Test {
    public static void main(String[] args) throws Exception {
        String pkg = "io.github.daniel_h_0.thornpukit";
        String cert = "18c925478d058ae1bb082029a7948365362e7649d51d30006e318190f3784b23";
        assert verifiedKit(pkg, 30, cert);
        assert manual(Access.CONFIRM, 12, 12);
        assert !manual(Access.BLOCKED, 12, 12);
        assert !manual(Access.READY, 12, 12);
        assert !manual(Access.CONFIRM, 13, 12);
        assert !manual(Access.CONFIRM, -1, -1);
        assert step(Access.READY, true, false, true, true, true, false, 12, -1) == Step.READY;
        assert step(Access.BLOCKED, true, false, true, true, true, false, 12, -1) == Step.INSTALL;
        assert step(Access.CONFIRM, true, false, true, true, false, false, 12, -1) == Step.RELEASES;
        assert step(Access.CONFIRM, true, false, true, false, true, false, 12, -1) == Step.RELEASES;
        assert step(Access.CONFIRM, true, false, false, true, true, false, 12, -1) == Step.CHOOSE;
        assert step(Access.READY, false, false, false, false, true, false, 12, -1) == Step.CHOOSE;
        assert step(Access.READY, false, true, false, false, true, true, 12, 12) == Step.READY;
        assert step(Access.CONFIRM, true, true, false, false, true, false, 12, 12) == Step.OPEN;
        assert step(Access.CONFIRM, true, true, false, false, true, true, 13, 12) == Step.OPEN;
        assert step(Access.CONFIRM, true, true, false, false, true, true, -1, -1) == Step.OPEN;
        assert step(Access.BLOCKED, true, true, false, false, true, true, 12, 12) == Step.OPEN;
        assert step(Access.CONFIRM, true, true, false, false, true, true, 12, 12) == Step.CONFIRM;
        assert !verifiedKit(pkg + ".other", 30, cert);
        assert !verifiedKit(pkg, 29, cert);
        assert !verifiedKit(pkg, 30, null);
        assert !verifiedKit(pkg, 31, cert.substring(1));
        assert supportsKit("AYN", "AYN Thor") && supportsKit("AYN", "Odin2 Portal");
        for (String m : new String[]{"AYN Thor Lite", "Thor", "Odin2", "Odin3", null})
            assert !supportsKit("AYN", m);
        assert !supportsKit("other", "AYN Thor") && !guarded("Maynard");
        for (String maker : new String[]{"AYN", "ayn", " AYN Tech ", "AYN-EM", "ayn_oem"})
            assert guarded(maker);
        assert access(State.RUNNING, -1, -1) == Access.READY;
        assert access(State.UNKNOWN, 12, 12) == Access.READY;
        assert access(State.UNKNOWN, 13, 12) == Access.CONFIRM;
        assert access(State.UNKNOWN, -1, -1) == Access.CONFIRM;
        assert access(State.STOPPED, 12, 12) == Access.BLOCKED;

        java.io.File record = Path.of(args[0]).resolve("confirmed").toFile();
        confirm(record, -1);
        assert !record.exists();
        confirm(record, 12);
        assert check(State.UNKNOWN, 12, record) == Access.READY;
        assert check(State.UNKNOWN, 13, record) == Access.CONFIRM;
        assert check(State.STOPPED, 12, record) == Access.BLOCKED;
        assert check(State.UNKNOWN, 12, record) == Access.CONFIRM;
        Files.writeString(record.toPath(), "x");
        assert check(State.UNKNOWN, 12, record) == Access.CONFIRM;

        Path root = Path.of(args[0]).resolve("remoteproc");
        assert readState(root.toFile()) == State.UNKNOWN;
        Path adsp = Files.createDirectories(root.resolve("remoteproc0"));
        Files.writeString(adsp.resolve("name"), "adsp\n");
        Files.writeString(adsp.resolve("state"), "running\n");
        assert readState(root.toFile()) == State.UNKNOWN;
        Path cdsp = Files.createDirectories(root.resolve("remoteproc7"));
        Files.writeString(cdsp.resolve("name"), "32300000.remoteproc-cdsp\n");
        assert readState(root.toFile()) == State.UNKNOWN;
        for (String stopped : new String[]{"offline", "crashed", "suspended"}) {
            Files.writeString(cdsp.resolve("state"), stopped);
            assert readState(root.toFile()) == State.STOPPED;
        }
        Files.writeString(cdsp.resolve("state"), "running\n");
        assert readState(root.toFile()) == State.RUNNING;
        Files.delete(cdsp.resolve("name"));
        Files.writeString(cdsp.resolve("firmware"), "qcom/device/cdsp.mdt");
        assert readState(root.toFile()) == State.RUNNING;
        Files.writeString(cdsp.resolve("firmware"), "other_cdsp.mdt");
        assert readState(root.toFile()) == State.UNKNOWN;
    }
}''')
            subprocess.run(['javac', '-d', d, JAVA / 'NpuPolicy.java', main], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.Test', d], check=True)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'needs JDK')
    def test_per_game_accelerator_switch(self):
        with tempfile.TemporaryDirectory() as d:
            main = Path(d) / 'Test.java'
            main.write_text(r'''
package dev.nxnative.android;
import java.io.File;
import java.util.ArrayList;
class Test {
    public static void main(String[] args) {
        for (int bits = 0; bits < 512; bits++) for (int power = 0; power < 3; power++) {
            boolean enabled = (bits & 1) != 0, upscale = (bits & 2) != 0;
            boolean motion = (bits & 4) != 0;
            boolean dll = (bits & 8) != 0, allowed = (bits & 16) != 0, rpc = (bits & 32) != 0;
            File root = (bits & 64) != 0 ? new File("payload") : null;
            boolean mlfg = (bits & 128) != 0;
            var work = new NpuPolicy.Workloads(enabled, upscale, power, motion, mlfg);
            assert work.mlfg == (enabled && mlfg);
            assert work.upscale == upscale;
            assert work.motion == (enabled && motion && !mlfg);
            boolean support = (bits & 256) != 0;
            assert work.needsSupport() == (enabled && (mlfg || (upscale && power != 0)));
            assert work.graphics(dll, support) == ((support && work.needsSupport()) || (work.motion && dll));
            var env = new ArrayList<String>();
            work.env(root, dll, allowed, rpc, support, env);
            boolean gpuFiles = root != null;
            assert work.liteReady(root) == (upscale && gpuFiles);
            boolean graphics = enabled && allowed && gpuFiles && rpc;
            boolean fsr = graphics && support && upscale && power > 0 && !mlfg;
            boolean unavailable = enabled && upscale && power > 0 && !mlfg && !fsr;
            assert !mlfg || work.power == 0;
            assert env.contains("DM_FSR4_NPU_UNAVAILABLE=1") == unavailable;
            boolean flow = graphics && motion && dll && !mlfg;
            boolean ml = graphics && support && mlfg;
            assert env.remove("DM_FG_ENGINE=" + (ml ? "fsr4" : "unavailable")) == (enabled && mlfg);
            assert env.contains("DM_VK_FSR4_NPU=" + (fsr ? 1 : 0));
            assert env.contains("DM_LSFG_NPU=" + (flow ? 1 : 0));
            assert env.contains("DM_FSR4_DIR=payload") == gpuFiles;
            assert env.stream().anyMatch(s -> s.startsWith("ADSP_LIBRARY_PATH=")) == (fsr || flow || ml);
            assert env.stream().anyMatch(s -> s.startsWith("DSP_LIBRARY_PATH=")) == (fsr || flow || ml);
            assert env.contains("DM_VK_FSR4_POWER=burst") == (fsr && power == 2);
            assert env.contains("DM_VK_FSR4_POWER=balanced") == (fsr && power == 1);
            assert env.size() == 2 + (unavailable ? 1 : 0) + (gpuFiles ? 1 : 0) + (fsr || flow || ml ? 2 : 0) + (fsr ? 1 : 0);
        }
    }
}''')
            subprocess.run(['javac', '-d', d, JAVA / 'NpuPolicy.java', main], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.Test'], check=True)

    def test_fastrpc_manifest_entry_is_optional(self):
        import xml.etree.ElementTree as xml
        android = '{http://schemas.android.com/apk/res/android}'
        manifest = xml.parse(launcher_src.APP / 'main/AndroidManifest.xml')
        optional = {item.attrib[android + 'name'] for item in manifest.findall('application/uses-native-library')
                    if item.get(android + 'required') == 'false'}
        self.assertIn('libcdsprpc.so', optional)

    def test_stage_only_verified_matching_payloads(self):
        with tempfile.TemporaryDirectory() as d:
            apk, aar, out = [Path(d) / f for f in ('model.apk', 'runtime.aar', 'out')]
            with zipfile.ZipFile(apk, 'w') as z:
                for f in [*(f'{n:04}.spv' for n in (*range(11), 13)), 'weights.bin',
                          'fsr412_lite_zc_s8.wpack', 'fsr412_lite_zc_i8.wpack']:
                    z.writestr('assets/fsr4/fsr412_lite/' + f, 'test')
                z.writestr('lib/arm64-v8a/libQnnHtp.so', 'wrong')
            with zipfile.ZipFile(aar, 'w') as z:
                for k in ['Htp', 'HtpPrepare', 'System',
                          *(f'HtpV{n}{part}' for n in stage_npu.GENERATIONS for part in ('Stub', 'Skel'))]:
                    z.writestr(f'jni/arm64-v8a/libQnn{k}.so', 'correct')
                z.writestr('NOTICE.txt', 'notice')
                z.writestr('LICENSE.pdf', 'license')
            with self.assertRaises(ValueError):
                stage_npu.stage(apk, aar, out)
            self.assertFalse(out.exists())
            from unittest.mock import patch
            with patch.object(stage_npu, 'MODEL_SHA', hashlib.sha256(apk.read_bytes()).hexdigest()), \
                 patch.object(stage_npu, 'QNN_SHA', hashlib.sha256(aar.read_bytes()).hexdigest()), \
                 patch.object(shutil, 'which', return_value='spirv-val'), \
                 patch.object(subprocess, 'run') as generate:
                stage_npu.stage(apk, aar, out)
            generate.assert_called_once()
            self.assertEqual(generate.call_args.args[0][1].name, 'fsr4_lite_720.py')
            self.assertTrue(generate.call_args.kwargs['check'])
            self.assertEqual((out / 'jni/arm64-v8a/libQnnHtp.so').read_text(), 'correct')
            for n in (68, 69, 73, 75, 79, 81, 85):
                self.assertTrue((out / f'jni/arm64-v8a/libQnnHtpV{n}Stub.so').is_file())
                self.assertTrue((out / f'assets/fsr4/adsp/libQnnHtpV{n}Skel.so').is_file())
            with self.assertRaises(FileExistsError):
                stage_npu.stage(apk, aar, out)
