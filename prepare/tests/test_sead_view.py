"""The engine library's places for the picture's shape and the step count (prepare/rewrite/sead_view.py) on synthetic code, no game files."""
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import sead_view

NOP, RET = 0xd503201f, 0xd65f03c0


def ldp_s(t, t2, n, off): return 0x2d400000 | (off // 4 & 0x7f) << 15 | t2 << 10 | n << 5 | t
def ldr_s(t, n, off): return 0xbd400000 | off // 4 << 10 | n << 5 | t
def ldr_w(t, n, off): return 0xb9400000 | off // 4 << 10 | n << 5 | t
def str_w(t, n, off): return 0xb9000000 | off // 4 << 10 | n << 5 | t
def fdiv(d, n, m): return 0x1e201800 | m << 16 | n << 5 | d
def bl(frm, to): return 0x94000000 | (to - frm) // 4 & 0x3ffffff


def image(*parts):
    img = bytearray(struct.pack('<I', NOP) * 0x400)
    for at, words in parts: struct.pack_into(f'<{len(words)}I', img, at, *words)
    return bytes(img)


LENS = [ldp_s(4, 5, 21, 0x98), ldp_s(0, 3, 21, 0xac), ldr_s(6, 21, 0xb4), NOP, fdiv(1, 1, 2)]
STEP = [ldr_w(8, 19, 0x210), 0x35000b28, ldr_s(0, 19, 0x214), 0x52a84e08, 0x5e21d800, str_w(8, 19, 0x214), NOP, str_w(9, 19, 0x214)]


class SeadView(unittest.TestCase):
    def test_lens(self):
        img = image((0x200, LENS))
        self.assertEqual(sead_view.lens_sites(img, len(img)), [(0x208, 21, 0, 3)])
        for why, words in (('no near and far', [NOP] + LENS[1:]), ('no offset', LENS[:2] + [NOP] + LENS[3:]), ('no division', LENS[:4]), ('another object', [ldp_s(4, 5, 20, 0x98)] + LENS[1:]),
                           ('a pair across a field', [ldp_s(1, 2, 21, 0xb0)] + LENS), ('another path', LENS[:2] + [RET] + LENS[2:]), ('the stack', [w | 31 << 5 for w in LENS])):
            img = image((0x200, words)); self.assertEqual(sead_view.lens_sites(img, len(img)), [], why)

    def test_ui(self):
        getter = (0x100, struct.unpack('<5I', sead_view.GETTER))
        draw, text, rows = (0x200, [sead_view.UI_DRAW, bl(0x204, 0x100)]), (0x300, [sead_view.UI_TEXT, bl(0x304, 0x100)]), (0x400, struct.unpack('<2I', sead_view.UI_ROWS))
        img = image(getter, draw, text, rows); self.assertEqual(sead_view.ui_sites(img, len(img)), [(0x200, 'draw'), (0x300, 'text'), (0x404, 'rows')])
        img = image(getter, (0x200, [sead_view.UI_DRAW, bl(0x204, 0x140)])); self.assertEqual(sead_view.ui_sites(img, len(img)), [])   # calls something else
        img = image(getter, draw, (0x500, [sead_view.UI_DRAW, bl(0x504, 0x100)])); self.assertEqual(sead_view.ui_sites(img, len(img)), [])   # twice
        img = image(draw, text, rows); self.assertEqual(sead_view.ui_sites(img, len(img)), [])

    def test_step(self):
        img = image((0x200, STEP)); self.assertEqual(sead_view.step_site(img, len(img)), (0x200, 19, 0x210))
        img = image((0x200, STEP), (0x600, STEP)); self.assertIsNone(sead_view.step_site(img, len(img)))   # two of them
        for i in range(len(STEP)):
            if i == 6: continue
            img = image((0x200, STEP[:i] + [NOP] + STEP[i + 1:])); self.assertIsNone(sead_view.step_site(img, len(img)), i)

    def rewrite(self, functions, target='android'):
        """(log, main.fixups.tsv, main.gates.tsv) of the whole rewriter on a small module"""
        from test_nso_match import image as module
        raw = module(functions)
        raw[0x1100:0x111c] = raw[0x20:0x3c]
        struct.pack_into('<I', raw, 4, 0x1100)
        struct.pack_into('<ii', raw, 0x1110, 0x3000 - 0x1100, 0x300c + 8 * len(functions) - 0x1100)
        raw[0x10:0x14] = b'NRO0'
        struct.pack_into('<I', raw, 0x18, len(raw))
        struct.pack_into('<6I', raw, 0x20, 0, 0x1000, 0x1000, 0x2000, 0x3000, 0x1000)
        struct.pack_into('<I', raw, 0x38, 0)
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / 'in').write_bytes(raw)
            run = subprocess.run([sys.executable, str(TOOLS / 'rewrite/patch_nso.py'), f'{tmp}/in', tmp, 'main', '--target', target], env=os.environ | {'DM_GAME': '', 'DM_REWRITE_J': '1'}, capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            return run.stdout, (Path(tmp) / 'main.fixups.tsv').read_text(), (Path(tmp) / 'main.gates.tsv').read_text()

    def test_rewriter(self):
        log, fixups, gates = self.rewrite({0x100: LENS + [RET], 0x400: STEP + [RET]})
        self.assertIn('# SEAD_LENS\t1\n', fixups); self.assertIn('# STEPS_FRAME\t1\n', fixups)
        self.assertIn(str(33 | (4 << 5 | 21 | 0 << 8 | 3 << 13) << 8), gates); self.assertIn(str(44 | (19 | 0x210 // 4 << 5) << 8), gates)
        _, fixups, _ = self.rewrite({0x100: LENS + [RET], 0x400: STEP + [RET]}, 'apple')
        self.assertNotIn('SEAD_LENS', fixups); self.assertNotIn('STEPS_FRAME', fixups)
        blocked = LENS[:2] + [0x90000000 | 9] + LENS[2:]   # an adrp where the gate would go: left out, the module still prepared
        log, fixups, _ = self.rewrite({0x100: blocked + [RET]}); self.assertIn('no gate possible', log); self.assertNotIn('SEAD_LENS', fixups)


if __name__ == '__main__': unittest.main()
