"""Host checks for the Android frame generation shaders, graph ABI and replay hooks."""
from pathlib import Path
import math
import re
import shutil
import subprocess
import tempfile
import unittest
from tools.parts import whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
FG = (VK / 'vka_fsr4_fg.c').read_text()
QNN = (VK / 'vka_fsr4_qnn.c').read_text()


def modules():
    for header in ('vka_fsr4_fg_spv.h', 'vka_fsr4_fg_hud.h'):
        text = (VK / header).read_text()
        pattern = r'uint32_t vka_fsr4_fg_(\w+)_spv\[(\d*)\] = \{(.*?)\};'
        for name, size, data in re.findall(pattern, text, re.S):
            data = re.sub(r'//[^\n]*', '', data)
            data = re.sub(r'FG_OP\((\d+), (\d+)\)',
                          lambda m: str(int(m[1]) << 16 | int(m[2])), data)
            words = [int(w, 0) for w in data.split(',') if w.strip()]
            if size and int(size) != len(words):
                raise ValueError(name)
            yield name, words


def instructions(words):
    i = 5
    while i < len(words):
        count = words[i] >> 16
        if not count or i + count > len(words):
            raise ValueError(f'invalid instruction at word {i}')
        yield words[i] & 0xffff, words[i + 1:i + count]
        i += count


class FrameGeneration(unittest.TestCase):
    def test_spirv_matches_pipeline_layouts(self):
        # Reflect the binary actually submitted, including pointer and image types.
        layouts = dict(re.findall(r'VkDescriptorType (t_\w+)\[\]\s*=\s*\{([^}]+)\}', FG))
        pipes = re.findall(r'pipe_make\(&G.p\[P_\w+\],\s+vka_fsr4_fg_(\w+)_spv,'
                           r'\s+sizeof vka_fsr4_fg_\1_spv,\s+(t_\w+),\s+(\d+),\s+(\d+)\)', FG)
        binaries = dict(modules())
        sources = {p.stem for p in (VK / 'fsr4fg').glob('*.comp')}
        self.assertEqual(set(binaries), sources | {'hud'})
        self.assertEqual({name for name, *_ in pipes}, set(binaries) - {'depth_copy'})
        self.assertEqual(len(pipes), 9)
        for name, layout, count, pc in pipes:
            with self.subTest(shader=name):
                words = binaries[name]
                self.assertEqual(words[0], 0x07230203)
                ops = list(instructions(words))
                local = 8 if name == 'hud' else 16
                self.assertEqual([a[2:] for op, a in ops if op == 16 and a[1] == 17],
                                 [[local, local, 1]])
                # OpDecorate Binding, DescriptorSet. Follow OpVariable through OpTypePointer.
                bindings = {a[2]: a[0] for op, a in ops if op == 71 and a[1] == 33}
                sets = {a[0]: a[2] for op, a in ops if op == 71 and a[1] == 34}
                self.assertEqual(sorted(bindings), list(range(int(count))))
                self.assertEqual(sets, {var: 0 for var in bindings.values()})
                variables = {a[1]: a[0] for op, a in ops if op == 59}
                pointers = {a[0]: a[2] for op, a in ops if op == 32}
                types = {a[0]: op for op, a in ops if op in (25, 27, 30)}
                descriptors = {25: 'STORAGE_IMAGE', 27: 'COMBINED_IMAGE_SAMPLER', 30: 'STORAGE_BUFFER'}
                self.assertEqual([descriptors[types[pointers[variables[bindings[i]]]]]
                                  for i in range(int(count))],
                                 re.findall(r'VK_DESCRIPTOR_TYPE_(\w+)', layouts[layout]))
                # Each push constant block is a sequence of 32-bit scalar members.
                blocks = [pointers[a[0]] for op, a in ops if op == 59 and a[2] == 9]
                offsets = [a[3] for op, a in ops if op == 72 and a[0] in blocks and a[2] == 35]
                self.assertEqual(sorted(offsets), list(range(0, int(pc), 4)))

    def test_graph_slices_cover_static_fp16_tensors(self):
        header = (VK / 'vka_fsr4_qnn.h').read_text()
        constants = {k: int(v) for k, v in re.findall(r'VKA_FSR4_FG_(\w+)\s*=\s*(\d+)u', header)}
        end = 0
        for tensor, shape in [('S1_IN', (1, 144, 240, 6)), ('S1_OUT', (1, 144, 240, 4)),
                              ('S3_IN', (1, 272, 480, 24)), ('S3_OUT', (1, 272, 480, 5))]:
            self.assertIn('{' + ', '.join(map(str, shape)) + '}', QNN)
            offset = constants[tensor + '_OFF']
            self.assertEqual(offset, (end + 4095) & ~4095)
            self.assertEqual(constants[tensor + '_BYTES'], 2 * math.prod(shape))
            self.assertIn(f'VKA_FSR4_FG_{tensor}_OFF, VKA_FSR4_FG_{tensor}_BYTES', FG)
            end = offset + constants[tensor + '_BYTES']
        self.assertEqual(constants['AHB_BYTES'], (end + 4095) & ~4095)
        self.assertIn('dtype == QNN_DATATYPE_FLOAT_16', QNN)
        self.assertIn('ngraphs != 1', QNN)
        self.assertIn('nin != 1 || nout != 1', QNN)
        self.assertLess(QNN.index('!tensor_matches(gout'), QNN.index('->memRegister('))

    @unittest.skipUnless(shutil.which('cc'), 'needs C compiler')
    def test_device_graph_pairing(self):
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / 'arch.c'
            source.write_text(r'''
#include <assert.h>
#include "mlfg_arch.h"
int main(void) {
    assert(mlfg_arch(519, NULL) == 73);
    assert(mlfg_arch(557, NULL) == 73);
    assert(mlfg_arch(618, NULL) == 79);
    assert(mlfg_arch(660, NULL) == 81);
    assert(mlfg_arch(-1, "SM8550") == 73);
    assert(mlfg_arch(-1, "SM8650") == 73);
    assert(mlfg_arch(-1, "SM8750") == 79);
    assert(mlfg_arch(-1, "SM8850") == 81);
    assert(!mlfg_arch(999, "SM8550"));
    assert(!mlfg_arch(0, "SM8550x"));
    assert(!mlfg_arch(-1, NULL));
}
''')
            exe = Path(d) / 'arch'
            subprocess.run(['cc', '-std=c11', *INCLUDES, '-I', VK,
                            source, '-o', exe], check=True)
            subprocess.run([exe], check=True)

    def test_both_contexts_and_execution_required(self):
        for stage in ('s1', 's3'):
            self.assertIn(f'"mlfi_{stage}.bin"', QNN)
        self.assertIn('"%s/v%d", fsr4_dir, arch', QNN)
        self.assertLess(QNN.index('int arch = mlfg_device_arch()'), QNN.index('if (!qnn_ahb_alloc('))
        self.assertIn('access(path, R_OK)', QNN)
        self.assertIn('graphExecute(g->graph, &g->io[0], 1, &g->io[1], 1', QNN)
        self.assertIn('VK_QUEUE_FAMILY_FOREIGN_EXT', FG)
        steps = ['!splat(cur)', '!vka_fsr4_qnn_fg_exec(G.qnn, VKA_FSR4_FG_STAGE_FLOW',
                 'P_S1_UNPACK', 'P_S3_PRE', '!submit(cb, 1)',
                 '!vka_fsr4_qnn_fg_exec(G.qnn, VKA_FSR4_FG_STAGE_FUSE',
                 'P_S3_UNPACK', 'P_S3_BLEND', 'P_HUD', '!submit(cb, 0)']
        code = FG[FG.index('static int interpolate('):]
        for step in steps:
            code = code[code.index(step) + len(step):]

    def test_capture_only_after_temporal_success(self):
        replay = whole(VK / 'vka_exec.c')
        hook = 'vka_mlfg_capture(g_cb, o, s, d, z, m, mode,'
        self.assertEqual(replay.count(hook), 2)
        for branch in ('vka_dlss_fsr3(', 'vka_dlss_fsr4('):
            success = replay.split(branch, 1)[1].split('g_stat_ops++; return;', 1)[0]
            self.assertIn('#if VKA_MLFG', success)
            self.assertLess(success.index('vka_img_written(d,'), success.index(hook))
        gsr = replay.split('int used = mode >= 2 ? vka_dlss_run(', 1)[1].split('g_stat_ops++; return;', 1)[0]
        self.assertNotIn('vka_tex_get(', gsr)
        self.assertEqual(gsr.count('vka_tex_acquire('), 2)
        self.assertEqual(gsr.count('vka_tex_drop('), 2)
        self.assertLess(gsr.index('capture && used == 3'), gsr.index('vka_mlfg_capture(g_cb, o, s, d, z, m, used,'))
        self.assertIn('vka_mlfg_commit(r || vka_hung() ? 0 : g_last_tick)', replay)
        self.assertIn('vka_mlfg_commit(0)', replay)
        self.assertIn('op->reset', FG)
        for src in ('motion', 'depth', 'color'):
            self.assertIn(f'!fresh({src}, write_frame)', FG)

    def test_stale_and_cut_frames_pass_through(self):
        for guard in ('C.evals != 1', 'c->sequence != C.sequence', 'c->fence <= fence',
                      'c->filled_ns / 1e9 != game_t', 'c->window == window->img',
                      'older->state == PINNED', 'cur->window == window->img',
                      'c->serial == serial', 'b->sequence == a->sequence + 1',
                      'b->frame == a->frame + 1', 'b->fence > a->fence', 'b->net == a->net',
                      'zmin == zmax', 'overlays > pixels / 4', 'jumps > pixels / 3'):
            self.assertIn(guard, FG)
        code = FG[FG.index('int vka_mlfg_frame('):]
        for step in ['gen[0] = NULL', '*snapshot = NULL', 'strcmp(engine, "fsr4")',
                     'take(window, serial, fence, game_t)', 'inspect(pair)',
                     'verdict == INVALID_INPUT', 'verdict == SEED', '!interpolate(cur)',
                     'now_ns() / 1e9 - game_t', 'gen[0] = G.out', '*snapshot = vka_tex_ref(G.real)']:
            code = code[code.index(step) + len(step):]


if __name__ == '__main__':
    unittest.main()
