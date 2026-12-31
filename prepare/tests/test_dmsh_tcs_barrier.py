"""SPIR-V GLSL450 control barriers between tessellation control output phases."""
# MIT License
#
# Copyright © 2022 Collabora, Ltd.
# Copyright © 2023 Collabora, Ltd.
#
# Permission is hereby granted, free of charge, to any person obtaining a
# copy of this software and associated documentation files (the "Software"),
# to deal in the Software without restriction, including without limitation
# the rights to use, copy, modify, merge, publish, distribute, sublicense,
# and/or sell copies of the Software, and to permit persons to whom the
# Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
# FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture
import dmsh_sm50 as sm50


# Pinned Mesa NAK 3330365c239819d7be054920f5d0485bed909b89
# sm50.rs and sm70_encode.rs, OpBar, OpS2R and OpASt.
def shader(sm, mode='sync', vertices=4):
    if sm not in (50, 86) or mode not in ('sync', 'twice', 'predicated', 'early_exit', 'none'):
        raise ValueError('unsupported barrier case')
    header = bytearray(128 if sm == 86 else 80)
    struct.pack_into('<III', header, 0, 1 | (4 if sm == 86 else 3) << 5 | 2 << 10, 0, vertices << 24)
    if sm == 86:
        amp = fixture.ampere_inst
        invocation = amp(0x919, 4, 0, [(72, 8, 17)])
        predicate = amp(0x804, 0, 4, [(32, 32, 1)])
        barrier = amp(0xb1d, 0, 0)
        end = amp(0x94d, 0, 0, [(87, 3, 7)])

        def guard(op):
            return (int.from_bytes(op, 'little') & ~(7 << 12)).to_bytes(16, 'little')

        def store(slot):
            return amp(0x322, 0, 255, [(32, 8, 4), (40, 10, 0x80 + 16 * slot), (64, 8, 255)])
    else:
        invocation = sm50.instruction(sm, 0xf0c8, 4, 0, 0) | 17 << 20
        predicate = sm50.instruction(sm, 0x38f0, 0, 4, 0) | 1 << 20
        barrier = sm50.instruction(sm, 0xf0a8, 0, 255, 7)
        end = 0xe30000000007000f

        def guard(op):
            return op & ~(7 << 16)

        def store(slot):
            return sm50.instruction(sm, 0xeff0, 4, 255, 255) | (0x80 + 16 * slot) << 20 | 1 << 32

    # Each invocation writes its own output. Divergence controls use bit 0 of InvocationId.
    code = [invocation, store(0)]
    if mode == 'predicated':
        code += [predicate, guard(barrier)]
    elif mode == 'early_exit':
        code += [predicate, guard(end), barrier]
    elif mode != 'none':
        code.append(barrier)
    code.append(store(1))
    if mode == 'twice':
        code += [barrier, store(2)]
    code.append(end)
    return bytes(header) + (b''.join(code) if sm == 86 else fixture.maxwell_pack(code))


def translate(root, tests):
    jobs = []
    for key, case in tests.items():
        path = root / (key + '.bin')
        path.write_bytes(shader(**case))
        jobs.append(dict(key=key, stage='tcs', arch='sm' + str(case['sm']), code=str(path),
                         tex={}, img={}, attr={}, fout={}, ssbo_align=16, debug=False))
    batch = root / 'jobs.json'
    batch.write_text(json.dumps(jobs))
    return subprocess.run([fixture.XLATE, batch, root], capture_output=True, text=True)


def barriers(asm):
    constants = dict(re.findall(r'(%\w+) = OpConstant %\w+ (\d+)', asm))
    return [tuple(int(constants[v]) for v in group) for group in
            re.findall(r'OpControlBarrier (%\w+) (%\w+) (%\w+)', asm)]


@unittest.skipUnless(fixture.XLATE and fixture.DIS and fixture.VAL, 'requires translator and SPIR-V Tools')
class TessellationBarrier(unittest.TestCase):
    def test_output_phases(self):
        tests = {f't{sm}_{mode}': dict(sm=sm, mode=mode) for sm in (50, 86)
                 for mode in ('sync', 'twice', 'none')}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result = translate(root, tests)
            self.assertEqual(result.returncode, 0, result.stderr)
            for key, case in tests.items():
                with self.subTest(key=key):
                    path = root / (key + '.spv')
                    valid = subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', path],
                                           capture_output=True, text=True)
                    self.assertEqual(valid.returncode, 0, valid.stderr)
                    asm = subprocess.check_output([fixture.DIS, path], text=True)
                    self.assertIn('OpMemoryModel Logical GLSL450', asm)
                    self.assertIn('OpEntryPoint TessellationControl', asm)
                    n = dict(none=0, sync=1, twice=2)[case['mode']]
                    self.assertEqual(barriers(asm), [(2, 4, 0)] * n)
                    if n:
                        outputs = set(re.findall(r'(%\w+) = OpAccessChain %_ptr_Output_float ', asm))
                        phases = [op for op, ptr in re.findall(r'(OpStore|OpControlBarrier) (%\w+)', asm)
                                  if op == 'OpControlBarrier' or ptr in outputs]
                        self.assertEqual(phases, ['OpStore'] + ['OpControlBarrier', 'OpStore'] * n)

    def test_reject_divergent_barriers(self):
        tests = {f't{sm}_{mode}': dict(sm=sm, mode=mode) for sm in (50, 86)
                 for mode in ('predicated', 'early_exit')}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result = translate(root, tests)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stderr.count('Potentially divergent tessellation control barrier'), len(tests))
            self.assertFalse(list(root.glob('*.spv')))


if __name__ == '__main__':
    unittest.main()
