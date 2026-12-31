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
"""PIXLD.COVMASK reads a 32-bit sample mask in fragment shaders."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture


# Mesa NAK 3330365c239819d7be054920f5d0485bed909b89, from_nir.rs
# load_sample_mask_in, sm50.rs and sm70_encode.rs OpPixLd.
def pixel(arch, stage='ps', mode=1, ra=None, offset=0, pd=7):
    if arch not in ('sm50', 'sm86') or stage not in ('ps', 'cs'):
        raise ValueError((arch, stage))
    maxwell = arch == 'sm50'
    if ra is None:
        ra = 255 if maxwell else 0
    if mode not in range(8) or ra not in range(256) or offset not in range(256) or pd not in range(8):
        raise ValueError((mode, ra, offset, pd))
    header = bytearray()
    if stage == 'ps':
        header = bytearray(0x50 if maxwell else 0x80)
        struct.pack_into('<I', header, 0, 2 | ((3 if maxwell else 4) << 5) | (5 << 10))
        header[0x48] = 1
    if maxwell:
        return bytes(header) + fixture.maxwell_pack([
            0xefe8000000070000 | (pd << 45) | (mode << 31) | (offset << 20) | (ra << 8),
            0xe30000000007000f])
    inst = fixture.ampere_inst
    return bytes(header) + inst(0x925, 0, ra, [(32, 8, offset), (78, 3, mode), (81, 3, pd)]) + \
        inst(0x94d, 0, 0, [(87, 3, 7)])


def job(root, arch, out='uint', **kw):
    key = arch + '_' + out + ''.join('_' + k + str(v) for k, v in kw.items())
    binary = root / (key + '.bin')
    binary.write_bytes(pixel(arch, **kw))
    return dict(key=key, stage=kw.get('stage', 'ps'), arch=arch, code=str(binary),
                tex={}, img={}, attr={}, fout={'0': out}, local=[1, 1, 1], ssbo_align=64, debug=False)


def translate(root, jobs):
    batch = root / 'jobs.json'
    batch.write_text(json.dumps(jobs))
    return subprocess.run([fixture.XLATE, batch, root], capture_output=True, text=True)


def inspect(root, entry):
    path = root / (entry['key'] + '.spv')
    subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', path], check=True)
    return subprocess.check_output([fixture.DIS, path], text=True)


@unittest.skipUnless(fixture.XLATE and fixture.DIS and fixture.VAL, 'requires translator and SPIR-V Tools')
class SampleMask(unittest.TestCase):
    def check_mask(self, arch):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            jobs = [job(root, arch, out) for out in ('uint', 'sint', 'float')]
            result = translate(root, jobs)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for entry in jobs:
                with self.subTest(key=entry['key']):
                    asm = inspect(root, entry)
                    self.assertIn('BuiltIn SampleMask', asm)
                    self.assertNotIn('SampleRateShading', asm)
                    self.assertNotIn('BuiltIn SampleId', asm)
                    self.assertRegex(asm, r'OpTypeArray %int %\w+_1\b')
                    self.assertRegex(asm, r'OpAccessChain %_ptr_Input_int %\w+ %int_0')
                    self.assertIn('OpLoad %int', asm)
                    out = entry['fout']['0']
                    if out != 'sint':
                        self.assertIn('OpBitcast %' + out, asm)
                    self.assertNotIn('OpConvert', asm)

    def test_maxwell_mask(self):
        self.check_mask('sm50')

    def test_controls(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            jobs = [job(root, 'sm50', mode=5), job(root, 'sm86', mode=3)]
            jobs.extend(job(root, 'sm50', **case) for case in [
                dict(mode=4), dict(ra=1), dict(offset=1), dict(pd=0), dict(stage='cs')])
            result = translate(root, jobs)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for i, entry in enumerate(jobs):
                with self.subTest(key=entry['key']):
                    asm = inspect(root, entry)
                    self.assertNotIn('BuiltIn SampleMask', asm)
                    if i < 2:
                        self.assertIn('BuiltIn SampleId', asm)
                        self.assertIn('SampleRateShading', asm)
                    else:
                        notes = json.loads((root / (entry['key'] + '.res.json')).read_text())['notes']
                        self.assertTrue(any('Pixld' in n and 'not implemented' in n for n in notes))


if __name__ == '__main__':
    unittest.main()
