"""Host checks for the Android frame generation shaders, graph ABI and replay hooks."""
from pathlib import Path
import math
import re
import shutil
import subprocess
import tempfile
import unittest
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

if __name__ == '__main__':
    unittest.main()
