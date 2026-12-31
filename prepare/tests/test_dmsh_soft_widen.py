"""Bit and reachability checks for the software binary64 widening helper."""
from pathlib import Path
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import dmsh_sm50 as sm50
import test_dmsh_ampere_dsetp as dp
import test_dmsh_maxwell_f2i as conv
import test_dmsh_maxwell_iadd as add
import test_dmsh_maxwell_video as video

fixture = dp.fixture
OPT = shutil.which('spirv-opt')
EDGES = (2, 0, 1, 3, 7, 8, 9, 0x3fffff, 0x400000, 0x400001, 0x7fffff, 0x800000,
         0x800001, 0x3f800000, 0x3f800001, 0x3f800007, 0x3f800008, 0x40000000,
         0x7f7fffff, 0x7f800000, 0x7f800001, 0x7fc00000, 0x7fffffff)
VALUES = tuple(x | s for x in EDGES for s in (0, 1 << 31))


def mx_cases():
    for high in (1, 0):
        for tag, word in (('alias', 0x5ca8000000670b06), ('reg', 0x5ca8000001470b08),
                          ('abs', 0x5caa000001670b0e), ('neg', 0x5ca8200001470b04),
                          ('cbuf', sm50.instruction(50, 0x4ca8, 4, 11, 0) | sm50.operand_b((3, 0))),
                          ('i2f', 0x5cb8000000472b06)):
            form, b = ('C', (3, 0)) if tag == 'cbuf' else ('R', word >> 20 & 255)
            code = conv.pixel(word, form, b, None, None, (word & 255) + high, False)
            yield tag + str(high), 'sm50', code


def consumers():
    mov = fixture.maxwell_mov_c

    def fragment(word, registers):
        code = [mov(r, 3, i) if i is not None else 0x5c9807800ff70000 | r for r, i in registers]
        return add.fragment(code + [word, 0x5c98078000070000 | (1 + (word & 255)) << 20])

    def pairs(*regs):
        return [(r + i, j if i else None) for j, r in enumerate(regs) for i in (0, 1)]

    for tag, word, regs in (
            ('dadd', 0x5c70000000e7120e, (18, 14)), ('dmul', 0x5c80000000670c14, (12, 6)),
            ('dfma', 0x5b70040001070c08, (12, 16, 8)),
            ('dmnmx', sm50.instruction(50, 0x5c50, 8, 4, 7) | sm50.operand_b(6), (4, 6))):
        yield tag, 'sm50', fragment(word, pairs(*regs))
    for tag, word in (('rcp', 0x5080000000670b09), ('rsq', 0x5080000000770d09)):
        yield tag + '50', 'sm50', add.fragment([mov(word >> 8 & 255, 3, 0), word,
                                               0x5c98078000070000 | (word & 255) << 20])
    inst = fixture.ampere_inst
    for tag, word in (('rcp', 0x00000000000018000000000b00097308),
                      ('rsq', 0x0000000000001c000000000f00037308)):
        code = (dp.fragment.pixel_header() +
                inst(0xa02, rd=word >> 32 & 255, fields=((54, 5, 3), (72, 4, 15))) +
                (word | fixture.AMPERE_CTL).to_bytes(16, 'little') +
                inst(0x202, rd=0, fields=((32, 8, word >> 16 & 255), (72, 4, 15))) +
                inst(0x94d, fields=((87, 3, 7),)))
        yield tag + '86', 'sm86', code


def expected(key, value):
    if key.startswith('i2f'):
        number = value - (1 << 32) if value >> 31 else value
        assert abs(number) <= 1 << 24
    else:
        if key.startswith('abs'):
            value &= 0x7fffffff
        if key.startswith('neg'):
            value ^= 1 << 31
        number = struct.unpack('<f', value.to_bytes(4, 'little'))[0] * 1.0
    return struct.unpack('<II', struct.pack('<d', number))[int(key[-1])]


def inputs(key):
    if key.startswith('i2f'):
        return [i & 0xffffffff for i in (0, 1, -1, 2, -2, 7, -7, (1 << 24) - 1, 1 << 24, -(1 << 24))]
    return VALUES


def jobs(root):
    result = []
    for key, arch, code in (*mx_cases(), *consumers()):
        file = root / (key + '.bin')
        file.write_bytes(code)
        result.append(dict(key=key, stage='ps', code=str(file.absolute()), tex={}, img={}, attr={},
                           fout={'0': 'uint'}, debug=False, ssbo_align=64, arch=arch))
    return result


def helper(asm):
    # Compare the entire widening function including its arguments and constants
    # while ignoring module-specific SPIR-V result numbers.
    functions = [block for block in re.split(r'(?m)^\s*%\d+ = OpFunction ', asm)
                 if ' FindUMsb ' in block]
    assert len(functions) == 1
    text = functions[0].split('OpFunctionEnd')[0]
    ids = {}
    return re.sub(r'%\d+', lambda m: str(ids.setdefault(m[0], len(ids))), ' '.join(text.split()))


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS and OPT, 'requires shader tools')
class SoftWiden(unittest.TestCase):
    def test_software_pair(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = root / 'jobs.json'
            path.write_text(json.dumps(jobs(root)))
            subprocess.run([fixture.XLATE, path, root], check=True, capture_output=True)
            bodies = set()
            for key, arch, _ in (*mx_cases(), *consumers()):
                with self.subTest(key=key, arch=arch):
                    mod = root / (key + '.spv')
                    subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', mod], check=True)
                    asm = subprocess.check_output([fixture.DIS, mod], text=True)
                    self.assertNotIn('OpTypeFloat 64', asm)
                    if key == 'dmnmx':
                        # Direct integer pair selection preserves the winning binary64 operand.
                        self.assertNotIn('OpFunctionCall', asm)
                        self.assertIn('OpSelect %int', asm)
                        for a, b, high in ((0x40000000, 0x3ff00000, 0x3ff00000),
                                           (0xbff00000, 0x3ff00000, 0xbff00000),
                                           (0x3ff00000, 0xfff00000, 0xfff00000)):
                            self.assertEqual(video.red_bits(asm, (a, b, 0)), high)
                        continue
                    if key in ('dadd', 'dmul', 'dfma'):
                        # Double precision in integer code, with no detour through single precision (test_dmsh_doubles.py has the values).
                        self.assertNotRegex(asm, 'OpFunctionCall|OpF(Add|Mul)')
                        continue
                    self.assertIn('OpFunctionCall %void', asm)
                    bodies.add(helper(asm))
                    # The straight-line evaluator covers direct bit inputs and
                    # signed integer conversion. Other paths share the exact body.
                    if not key.startswith(('alias', 'reg', 'cbuf', 'i2f')):
                        continue
                    opt = root / (key + '.opt.spv')
                    subprocess.run([OPT, '-O', mod, '-o', opt], check=True)
                    subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', opt], check=True)
                    asm = subprocess.check_output([fixture.DIS, opt], text=True)
                    self.assertNotIn('OpFunctionCall', asm)
                    for x in inputs(key):
                        self.assertEqual(video.red_bits(asm, (x, 0, 0)), expected(key, x), hex(x))
            self.assertEqual(len(bodies), 1)
