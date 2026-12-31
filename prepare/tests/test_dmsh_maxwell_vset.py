"""Check Maxwell video comparisons through register and predicate consumers."""
import itertools
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_maxwell_video as video

fixture = video.fixture
WORDS = video.INPUTS + [(0xffffffff, 0xffffffff, 0xaaaa), (0, 0, 0x88888888),
                        (0xffffffff, 0, 0xbbbbbbbb), (0, 0xffffffff, 0x12341234),
                        (0x80000001, 0x7fffffff, 0x55), (0x8001, 0x8001, 0x99)]


def pixel(a, b, cmp, mode, imm=None, dest=None, inv=False, cc=False):
    operand = (1 << 50 | (b & 7) << 28 | 5 << 20) if imm is None else imm << 20
    common = ((b >> 3) << 49 | (a >> 3) << 48 | (a & 7) << 36 | operand | 7 << 16 | 4 << 8)
    mov = fixture.maxwell_mov_c
    words = [mov(4, 3, 0), mov(5, 3, 1), mov(6, 3, 2)]
    if dest is None:
        words.append(0x40 << 56 | cmp << 54 | mode << 51 | cc << 47 | 6 << 39 | common)
    else:
        # P0 and P1 are the two comparison destinations. Read the requested one with SEL.
        words.append(0x50f0 << 48 | (cmp >> 2) << 47 | mode << 45 | (cmp & 3) << 43 |
                     inv << 42 | 7 << 39 | common | 1)
        words.append(0x5ca0 << 48 | dest << 39 | 255 << 20 | 7 << 16 | 6 << 8)
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    return bytes(header) + fixture.maxwell_pack(words + [0xe30000000007000f])


def expected(words, a, b, cmp, mode, imm=None, dest=None, inv=False):
    def lane(word, n):
        raw = word.to_bytes(4, 'little')
        i = n % 8
        part = raw[i:i+1] if i < 4 else raw[(i-4)*2:(i-3)*2] if i < 6 else raw
        return int.from_bytes(part, 'little', signed=n >= 8)

    x, y, c = words
    x = lane(x, a)
    y = lane(y, b) if imm is None else int.from_bytes(imm.to_bytes(2, 'little'), 'little', signed=b >= 8)
    outcome = (False, x < y, x == y, x <= y, x > y, x != y, x >= y, True)[cmp]
    if dest is not None:
        flag = outcome if dest == 0 else not outcome
        pred = not inv
        return c if (flag and pred, flag or pred, flag != pred)[mode] else 0
    value = int(outcome)
    if mode < 4:
        buf = bytearray(c.to_bytes(4, 'little'))
        start = (2, 0, 0, 2)[mode]
        width = 2 if mode < 2 else 1
        buf[start:start+width] = value.to_bytes(width, 'little')
        return int.from_bytes(buf, 'little')
    return (value + c, min(value, c), max(value, c), value)[mode-4] & video.MASK


def cases(full=False):
    pairs = itertools.product(video.LANES, (*video.LANES, None, -1)) if full else [
        (14, 6), (6, 14), (8, 6), (6, 8), (14, None), (6, -1),
        (14, 14), (6, 6), (8, 4), (3, 13), (0, 10), (13, 5)]
    for a, b in pairs:
        imm = None
        if b in (None, -1):
            b, imm = (0 if b is None else 8), 0x8001
        for cmp, mode in itertools.product(range(1, 7), range(8)):
            yield a, b, cmp, mode, imm
        for cmp, dest in itertools.product(range(8), range(2)):
            yield a, b, cmp, 0, imm, dest, False
    for a, b, cmp, mode, dest, inv in itertools.product((6, 14), (6, 14), range(8), range(3), range(2), (False, True)):
        if mode or inv:
            yield a, b, cmp, mode, None, dest, inv


def negative():
    yield (6, 6, 1, 4, None, None, False, True), 'condition codes'
    for cmp in (0, 7):
        yield (6, 6, cmp, 7), 'comparison'
    for dest in (None, 0):
        for bad in (7, 15):
            yield (bad, 6, 1, 0, None, dest), 'lane selector'
            yield (6, bad, 1, 0, None, dest), 'lane selector'
            yield (bad, 0, 1, 0, 0xffff, dest), 'lane selector'
    yield (6, 6, 1, 3, None, 0), 'predicate operator'


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class VideoCompare(unittest.TestCase):
    def batch(self, items):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            jobs = []
            for i, (case, _) in enumerate(items):
                name = f'k{i}'
                path = p/f'{name}.bin'
                path.write_bytes(pixel(*case))
                jobs.append(dict(key=name, stage='ps', code=str(path), tex={}, img={}, attr={},
                                 fout={}, debug=False, ssbo_align=64))
            (p/'jobs.json').write_text(json.dumps(jobs))
            run = subprocess.run([fixture.XLATE, str(p/'jobs.json'), directory], capture_output=True, text=True)
            for i, (case, reason) in enumerate(items):
                with self.subTest(inputs=case):
                    path = p/f'k{i}.spv'
                    if reason:
                        self.assertFalse(path.exists())
                        self.assertIn(f'[RED] k{i}: NotSupportedException: Video {reason}', run.stderr)
                        continue
                    self.assertTrue(path.exists(), run.stderr)
                    subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', str(path)], check=True)
                    asm = subprocess.check_output([fixture.DIS, str(path)], text=True)
                    self.assertNotIn('OpCapability Int64', asm)
                    for words in WORDS:
                        self.assertEqual(video.red_bits(asm, words), expected(words, *case), words)

    def test_compare(self):
        items = [(case, None) for case in cases()] + list(negative())
        for i in range(0, len(items), 96):
            self.batch(items[i:i+96])


if __name__ == '__main__':
    unittest.main()
