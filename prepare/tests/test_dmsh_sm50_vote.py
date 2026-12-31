"""SM50 VOTE ballot and predicate must read the same source across aliases."""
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
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture

OPT = shutil.which('spirv-opt')


# Mesa NAK 3330365c239819d7be054920f5d0485bed909b89
# sm50.rs OpVote, OpIAdd2 and OpShl. One pair of output words per local invocation.
def vote(mode, rd, pd, src, inv=False):
    return (0x50d8000000070000 | mode << 48 | pd << 45 | int(inv) << 42
            | src << 39 | rd)


def job(root, mode, pd, inv=False, *, src=0, rd=1, width=32):
    key = f'v{mode}_p{src}_d{pd}_i{int(inv)}_r{rd}_w{width}'
    path = root / (key + '.bin')
    words = [
        fixture.maxwell_mov_c(2, 0, 68), fixture.maxwell_mov_c(3, 0, 69),
        0xf0c8000002170004,  # S2R R4, TID.X
        0x3848000000370406,  # SHL R6, R4, 3
        0x5c10000000670202,  # IADD R2, R2, R6
        0x3848000000070404 | src << 20,  # Move TID.X bit 0 into predicate bit.
        0x38f0000000070400 | (1 << src) << 20,  # R2P
        vote(mode, rd, pd, src, inv),
    ]
    if rd != fixture.RZ:
        words.append(0xeedc200000070200 | rd)  # STG.E [R2], ballot
    if pd != fixture.PT:
        words += [vote(1, 5, fixture.PT, pd), 0xeedc200000470205]  # Store ballot of Pd too.
    path.write_bytes(fixture.maxwell_pack(words + [0xe30000000007000f]))
    return dict(key=key, stage='cs', arch='sm50', code=str(path), tex={}, img={}, attr={},
                fout={}, ssbo_align=16, local=[width, 1, 1], subgroup_size=width, debug=False)


@unittest.skipUnless(fixture.XLATE and fixture.DIS and fixture.VAL and OPT, 'requires translator and SPIR-V Tools')
class Vote(unittest.TestCase):
    def test_both_outputs_read_incoming_predicate(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            modes = ('All', 'Any', 'AllEqual')
            cases = [(mode, pd, inv) for mode in range(3) for pd in (0, 1) for inv in (False, True)]
            jobs = [job(root, *case) for case in cases]
            batch = root / 'jobs.json'
            batch.write_text(json.dumps(jobs))
            result = subprocess.run([fixture.XLATE, batch, root], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            for (mode, _, _), entry in zip(cases, jobs):
                with self.subTest(key=entry['key']):
                    path = root / (entry['key'] + '.spv')
                    subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', path], check=True)
                    # Remove function-local loads so the two input IDs can be compared.
                    ssa = path.with_suffix('.ssa.spv')
                    subprocess.run([OPT, '--ssa-rewrite', path, '-o', ssa], check=True)
                    asm = subprocess.check_output([fixture.DIS, ssa], text=True)
                    [(reduced, source)] = re.findall(
                        rf'(%\w+) = OpGroupNonUniform{modes[mode]} %\w+ %\w+ (%\w+)', asm)
                    ballots = re.findall(r'OpGroupNonUniformBallot %\w+ %\w+ (%\w+)', asm)
                    self.assertEqual(ballots, [source, reduced])


if __name__ == '__main__':
    unittest.main()
