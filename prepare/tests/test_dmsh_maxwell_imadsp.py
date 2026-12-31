"""Maxwell IMADSP selectors through actual translation and a fragment output."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture


FORMS = ('R', 'Ipos', 'Ineg', 'C', 'Rc')
IMMS = {'Ipos': 0x78123, 'Ineg': -0x67fdb}
INPUTS = [(0x807f8021, 0x6ac5abed, 0x4687d561), (0x7fee4567, 0x4f273105, 0xaa440127),
          (0xffffffff, 0xffffffff, 0xffffffff), (0x12340000, 0xba987654, 0x80000000)]


def pixel(form, selectors, cc=False):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    imm = IMMS.get(form, 0) & 0xfffff
    if form in IMMS:
        opcode = 0x3480 << 48 | (imm >> 19) << 56 | (imm & 0x7ffff) << 20 | 6 << 39
    else:
        opcode = {
            'R': 0x5a80 << 48 | 5 << 20 | 6 << 39,
            'C': 0x4a80 << 48 | 3 << 34 | 1 << 20 | 6 << 39,
            'Rc': 0x5280 << 48 | 3 << 34 | 2 << 20 | 5 << 39,
        }[form]
    mov = fixture.maxwell_mov_c
    return bytes(header) + fixture.maxwell_pack([
        mov(4, 3, 0), mov(5, 3, 1), mov(6, 3, 2),
        opcode | selectors << 48 | cc << 47 | 7 << 16 | 4 << 8, 0xe30000000007000f])


def expected(form, selectors, words):
    def extract(word, width, signed, high=False):
        data = (word & 0xffffffff).to_bytes(4, 'little')
        return int.from_bytes(data[2:] if high else data[:width // 8], 'little', signed=signed)

    a, b, c = words
    signed_ac = bool(selectors & 1)
    a_mode = (selectors >> 1) & 3
    a = extract(a, (32, 24, 16, 16)[a_mode], signed_ac, a_mode == 3)
    b = extract(IMMS.get(form, b), 16 if selectors & 64 else 24, bool(selectors & 32))
    c = extract(c, (32, 24, 16)[(selectors >> 3) & 3], signed_ac)
    return (a * b + c) & 0xffffffff


def red_bits(asm, words):
    """Evaluate the straight-line SPIR-V, independent of the selector decoder."""
    values = {}
    out = None
    for line in asm.splitlines():
        fields = line.split()
        if fields[:1] == ['OpStore']:
            values[fields[1]] = values[fields[2]]
        if fields[1:2] != ['=']:
            continue
        dest, _, op, *args = fields
        if op == 'OpConstant':
            values[dest] = int(args[1]) & 0xffffffff
        elif op == 'OpAccessChain':
            if args[0] == '%_ptr_Output_float':
                out = dest
            else:
                assert args[1] == '%fp_c3' and all(values[x] == 0 for x in args[2:-1])
                values[dest] = words[values[args[-1]]]
        elif op in ('OpLoad', 'OpBitcast'):
            values[dest] = values[args[1]]
        elif op in ('OpBitFieldSExtract', 'OpBitFieldUExtract'):
            src, start, count = (values[x] for x in args[1:])
            assert 0 < count <= 32 - start
            v = (src >> start) & ((1 << count) - 1)
            if op == 'OpBitFieldSExtract' and v & (1 << (count - 1)):
                v -= 1 << count
            values[dest] = v & 0xffffffff
        elif op in ('OpIAdd', 'OpIMul'):
            x, y = (values[x] for x in args[1:])
            values[dest] = (x + y if op == 'OpIAdd' else x * y) & 0xffffffff
    return values[out]


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Imadsp(unittest.TestCase):
    def batch(self, form, start, cc):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            jobs = []
            for sel in range(start, start + 32):
                name = f'k{sel}'
                path = p/f'{name}.bin'
                path.write_bytes(pixel(form, sel, cc))
                jobs.append(dict(key=name, stage='ps', code=str(path), tex={}, img={}, attr={},
                                 fout={}, debug=False, ssbo_align=64))
            (p/'jobs.json').write_text(json.dumps(jobs))
            run = subprocess.run([fixture.XLATE, str(p/'jobs.json'), directory], capture_output=True, text=True)
            for sel in range(start, start + 32):
                with self.subTest(form=form, selectors=sel, cc=cc):
                    path = p/f'k{sel}.spv'
                    if cc or (sel & 24) == 24:
                        reason = 'condition codes' if cc else 'reserved addend selector'
                        self.assertFalse(path.exists())
                        self.assertIn(f'[RED] k{sel}: NotSupportedException: IMADSP {reason}', run.stderr)
                        continue
                    self.assertTrue(path.exists(), run.stdout)
                    subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', str(path)], check=True)
                    asm = subprocess.check_output([fixture.DIS, str(path)], text=True)
                    for words in INPUTS:
                        self.assertEqual(red_bits(asm, words), expected(form, sel, words), words)

    def test_selector_matrix(self):
        for form in FORMS:
            for cc in (False, True):
                for start in range(0, 128, 32):
                    self.batch(form, start, cc)


if __name__ == '__main__':
    unittest.main()
