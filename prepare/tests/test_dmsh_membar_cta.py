"""SM50 Vulkan MEMBAR.CTA memory scopes across execution models."""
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

# Mesa NAK 3330365c239819d7be054920f5d0485bed909b89
# sm50.rs OpMemBar and from_nir.rs nir_intrinsic_barrier.
STAGES = {'vs': 1, 'tcs': 2, 'tes': 3, 'gs': 4, 'fs': 5, 'cs': 0}


def shader(stage, scope, predicated=False):
    if scope not in (0, 1, 2):
        raise ValueError('unsupported memory scope')
    header = bytearray(80 if STAGES[stage] else 0)
    if header:
        struct.pack_into('<III', header, 0, 1 | 3 << 5 | STAGES[stage] << 10, 0, 4 << 24)
        if stage == 'gs':
            struct.pack_into('<II', header, 12, 1 << 24, 1)

    fence = 0xef98000000070000 | scope << 8
    code = []
    if predicated:
        # Only lanes with one parity execute the memory fence.
        code += [0xf0c8000000070004, 0x38f0000000170400]
        fence &= ~(7 << 16)
    return bytes(header) + fixture.maxwell_pack(code + [fence, 0xe30000000007000f])


def job(root, stage, scope, predicated=False):
    key = f'{stage}_{scope}_{int(predicated)}'
    code = root / (key + '.bin')
    code.write_bytes(shader(stage, scope, predicated))
    return dict(key=key, stage=stage, arch='sm50', code=str(code), tex={}, img={}, attr={},
                fout={}, ssbo_align=16, local=[32, 1, 1], debug=False)


def memory_barriers(asm):
    values = {k: int(v) for k, v in re.findall(r'(%\w+) = OpConstant %\w+ (\d+)', asm)}
    return [(values[scope], values[mask]) for scope, mask in re.findall(r'OpMemoryBarrier (%\w+) (%\w+)', asm)]


@unittest.skipUnless(fixture.XLATE and fixture.DIS and fixture.VAL, 'requires translator and SPIR-V Tools')
class MemoryFence(unittest.TestCase):
    def test_scope_and_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cases = [(stage, scope, predicated) for stage in STAGES
                     for scope in (0, 1, 2) for predicated in (False, True)]
            jobs = [job(root, *case) for case in cases]
            batch = root / 'jobs.json'
            batch.write_text(json.dumps(jobs))
            result = subprocess.run([fixture.XLATE, batch, root], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            for (stage, scope, predicated), entry in zip(cases, jobs):
                with self.subTest(key=entry['key']):
                    path = root / (entry['key'] + '.spv')
                    valid = subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', path],
                                           capture_output=True, text=True)
                    self.assertEqual(valid.returncode, 0, valid.stderr)
                    asm = subprocess.check_output([fixture.DIS, path], text=True)
                    expected_scope = 2 if stage == 'cs' and scope == 0 else 1
                    self.assertEqual(memory_barriers(asm), [(expected_scope, 0xd48)])
                    self.assertNotIn('OpControlBarrier', asm)
                    if predicated:
                        self.assertRegex(asm, r'OpBranchConditional [^\n]+\n\s*%\w+ = OpLabel\s+OpMemoryBarrier ')


if __name__ == '__main__':
    unittest.main()
