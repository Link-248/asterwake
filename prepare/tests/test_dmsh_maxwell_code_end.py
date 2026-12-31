#!/usr/bin/env python3
"""Maxwell control flow that leads past the shader's code: the program ends there, and the rest of it translates. The decoder read a word past the code instead, and the whole
shader failed with an IndexOutOfRangeException (docs/reference/shaders.md, Control flow past the end of the code).
Needs DMSH_TEST_XLATE (the translator) like the other translator tests; spirv-val is used where it is installed."""
import json, os, shutil, struct, subprocess, tempfile, unittest
from pathlib import Path

SCHED = 0x001f8000fc0007e0            # the scheduling word before every three instructions
NOP, EXIT = 0x50b0000000070f00, 0xe30000000007000f
MOV = 0x5c98078000070000 | 1 << 20    # MOV R0, R1: a pixel shader's first colour
UNKNOWN = 0x0000000000000001          # in no instruction's encoding
PT, P0 = 7, 0
PIXEL_HEADER = struct.pack('<20I', 2 | 3 << 5 | 5 << 10, *[0] * 17, 0xf, 0)   # shader type 2, version 3, stage 5, colour target 0


def guarded(word, pred):
    return word & ~(7 << 16) | pred << 16


def bra(at, to, pred=PT):   # instruction numbers
    address = lambda i: i // 3 * 32 + 8 + i % 3 * 8
    return 0xe24000000000000f | (address(to) - address(at) - 8 & 0xffffff) << 20 | pred << 16


def assemble(words):
    return b''.join((struct.pack('<Q', SCHED) if i % 3 == 0 else b'') + struct.pack('<Q', w) for i, w in enumerate(words))


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class CodeEnd(unittest.TestCase):
    def translate(self, words, stage='cs'):
        with tempfile.TemporaryDirectory(prefix='code_end_') as d:
            work = Path(d); (work / 'k.bin').write_bytes((PIXEL_HEADER if stage == 'ps' else b'') + assemble(words))
            (work / 'jobs.json').write_text(json.dumps([dict(key='k', stage=stage, code=str(work / 'k.bin'), tex={}, img={}, attr={}, fout={}, local=[1, 1, 1], ssbo_align=64)]))
            r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
            if r.returncode: return None, r.stderr
            if shutil.which('spirv-val'):
                v = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(work / 'k.spv')], capture_output=True, text=True)
                self.assertEqual(v.returncode, 0, v.stderr)
            return (work / 'k.spv').read_bytes(), ''

    def test_the_program_ends_where_its_code_ends(self):
        for stage in ('cs', 'ps'):
            whole, error = self.translate([MOV, NOP, EXIT], stage)
            self.assertIsNotNone(whole, error)
            for name, words in {'no exit': [MOV, NOP], 'a full group': [MOV, NOP, NOP], 'a guarded exit last': [MOV, guarded(EXIT, P0)], 'a jump past the code': [MOV, bra(1, 9), EXIT],
                                'a guarded jump past the code': [MOV, bra(1, 9, P0), EXIT], 'two ends': [bra(0, 9, P0), MOV, bra(2, 12, P0), NOP]}.items():
                with self.subTest(stage=stage, name=name):
                    spv, error = self.translate(words, stage)
                    self.assertIsNotNone(spv, error)

    def test_an_exit_at_the_end_is_what_the_missing_one_does(self):
        strip = lambda words: self.translate(words, 'ps')[0]
        self.assertEqual(strip([MOV, NOP]), strip([MOV, NOP, EXIT]))

    def test_bytes_that_are_no_code_are_still_refused(self):
        # a program read from the wrong start, or cut: words of no instruction and no end. Drawing with what is left of it could hang the GPU
        spv, error = self.translate([MOV, UNKNOWN, NOP])
        self.assertIsNone(spv)
        self.assertRegex(error, r'NotSupportedException: .*0x10.*past the end of the code')
        self.assertIsNotNone(self.translate([MOV, UNKNOWN, EXIT])[0])   # with an end of its own: as before


if __name__ == '__main__': unittest.main()
