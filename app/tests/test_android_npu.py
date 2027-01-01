"""Host-side contracts for Android accelerator jobs, selection and packaged inputs."""
import hashlib
import importlib.util
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('stage_npu', ROOT / 'platform/android/tools/stage_npu.py')
stage_npu = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stage_npu)


class Accelerator(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'needs C compiler')
    def test_fsr4_render_sizes_and_completed_outputs(self):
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
#include "vulkan/vka_f4_status.h"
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
#include "vulkan/vka_f4_tier.h"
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
            subprocess.run(['cc', '-std=c11', *INCLUDES, main, '-o', exe], check=True)
            subprocess.run([exe], check=True)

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

    def test_fastrpc_manifest_entry_is_optional(self):
        import xml.etree.ElementTree as xml
        android = '{http://schemas.android.com/apk/res/android}'
        manifest = xml.parse(ROOT / 'app/src/main/AndroidManifest.xml')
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
