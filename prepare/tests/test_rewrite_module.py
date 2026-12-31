"""Module lifetime, layout and patch callbacks with synthetic code."""
from contextlib import redirect_stdout
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import nso
import patch_nso
from nso_asm import B, NOP
from rewrite_image import Rewrite
from rewrite_output import write_files
from rewrite_stubs import install_stubs


def layout(text_end, bss, out=None):
    # Only the first page is touched. Use the segment end to exercise branch
    # reach without allocating a full 128 MB text for each boundary.
    rw = Rewrite('main', out)
    rw.load(nso.Module(bytearray(0x1000), ((0, text_end), (text_end, 0), (text_end, 0)), bss, bytes(range(32))))
    return rw


class Layout(unittest.TestCase):
    def test_front_and_back_selection(self):
        with patch.dict(os.environ, DM_PATCH_FRONT='0x20000'):
            near = layout(0x1000, 0)
            far = layout(0x1000, 0x9000000)
            big = layout(0x7100000, 0x9000000)
            two = layout(0x8100000, 0x9000000)
        self.assertEqual([r.patch_off for r in (near, far, big, two)], [0x10000, -0x2000000, -0x20000, -0x20000])
        self.assertFalse(big.two)
        self.assertTrue(two.two)
        two.use_area(two.split)
        self.assertEqual(two.here(), two.back_off)
        two.emit(NOP)
        two.use_area(two.split - 4)
        self.assertEqual(two.here(), two.patch_off)
        self.assertEqual((len(two.patch_front), len(two.patch_back)), (0, 4))
        self.assertEqual((len(far.patch_front), len(far.patch_back)), (0, 0))

    def test_embedded_retry_returns_the_full_size(self):
        with tempfile.TemporaryDirectory() as out, patch.dict(os.environ, DM_REWRITE_EMBEDDED='1'):
            os.environ.pop('DM_PATCH_FRONT', None)
            rw = layout(0x7ff0000, 0x9000000, out)
            rw.emit(NOP)
            with redirect_stdout(io.StringIO()) as log, self.assertRaises(SystemExit) as error:
                write_files(rw)
            self.assertEqual(error.exception.code, -0x10000)
            self.assertIn('rewriting again with 0x10000', log.getvalue())
            self.assertEqual(list(Path(out).iterdir()), [])

    def test_hops_use_padding_once_and_stay_with_the_image(self):
        rw = layout(0x1000, 0)
        rw.starts, rw.data_blocks = [0x20], []
        struct.pack_into('<II', rw.img, 0x18, 0xd65f03c0, NOP)
        rw.orig_text = bytes(rw.img[:rw.text_end])
        target = 0x8000004
        self.assertEqual(rw.bx(0, target), B(0, 0x1c))
        self.assertEqual(rw.bx(4, target), B(4, 0x1c))
        self.assertEqual(struct.unpack_from('<I', rw.img, 0x1c)[0], B(0x1c, target))
        self.assertEqual(rw.stats, {'hop': 1})
        self.assertEqual(layout(0x1000, 0).stats, {})

    def test_two_hops_where_no_padding_reaches_both_ends(self):   # Minecraft: 251 MB between the site and its stub, and 16 MB of code without padding in the middle
        rw = layout(0x1000, 0)
        rw.starts, rw.data_blocks = [], []
        end = 0xf800000   # 248 MB: a single hop would have to lie between 0x7800000 and 0x8000000
        rw.orig_text = bytes(end + 0x1000)
        for frm, to in ((end, 0), (0, end)):
            with self.subTest(frm=frm):
                rw.img, rw._holes, rw._hops = bytearray(rw.orig_text), [0x7000000, 0x9000000], {}
                first = rw.reach_via(frm, to); word = lambda at: struct.unpack_from('<I', rw.img, at)[0]
                second = 0x7000000 if first == 0x9000000 else 0x9000000
                self.assertEqual(first, 0x9000000 if frm else 0x7000000)
                self.assertEqual((word(first), word(second)), (B(first, second), B(second, to)))
        rw._holes, rw._hops = [0x7000000], {}
        with self.assertRaisesRegex(AssertionError, 'no padding word'): rw.reach_via(end, 0)

    def test_frame_and_ordinary_stub_contexts(self):
        rw = layout(0x1000, 0)
        rw.kinds, rw.windows, rw.cuts = {}, [], []
        rw.native_fps_blocked = True

        def frame(ctx):
            self.assertEqual(ctx.build_id, bytes(range(32)).hex())
            self.assertEqual(ctx.state, rw.key_page_off + 0x4000)
            self.assertEqual((ctx.base, ctx.others, ctx.found), (0, {}, None))
            ctx.site(0x80, '00000000')
            ctx.put(0x80, [B(0x80, ctx.here())], 'step')
            ctx.emit(NOP)
            ctx.counter(3, 0x80)
            ctx.capabilities.add('TEST')
            ctx.step_max, ctx.render_scale, ctx.oot_patches = 2, 3, 1

        def stub(ctx):
            self.assertEqual((ctx.base, ctx.others, ctx.found), (0x100, {'other': 0x108}, [1]))
            self.assertFalse(ctx.fps_ready)
            ctx.site(ctx.base, '00000000')
            ctx.put(ctx.base, [NOP], 'fix')
            ctx.fps_ready = True

        rw.patches = {'STUBS': {}}
        rw.state_stubs, rw.fs_match = frame, None
        rw.stub_match = ({'stub': stub}, 0x100, {'other': 0x108}, [1])
        install_stubs(rw)
        self.assertEqual([c[-1] for c in rw.cuts], ['step', 'fix [function match]'])
        self.assertEqual((rw.step_max, rw.render_scale, rw.oot_patches, rw.fs_capabilities), (2, 3, 1, {'TEST'}))
        self.assertEqual(rw.gates[0][1:], ('cntpct', 3, 0x80))
        self.assertFalse(rw.native_fps_blocked)


class Invocations(unittest.TestCase):
    def test_repeated_main_calls_keep_their_own_target_and_progress(self):
        from prepare.tests.test_nso import make_nso
        from prepare.tests.test_nso_match import image, RET
        raw = image({0x100: [0xd53bd052, 0xd4000521, RET]})
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, DM_GAME='', DM_REWRITE_J='1', DM_REWRITE_EMBEDDED='1'):
            src = Path(tmp, 'in')
            src.write_bytes(make_nso((raw[:0x1000], raw[0x1000:0x3000], raw[0x3000:]), (0, 0, 0)))
            def run(target):
                out = Path(tmp, target)
                with redirect_stdout(io.StringIO()) as log:
                    patch_nso.main([str(src), str(out), 'subsdk0', '--target', target])
                self.assertTrue(log.getvalue().startswith('progress 0 1000 load\n'))
                files = {p.name: p.read_bytes() for p in out.iterdir()}
                self.assertEqual(len(files), 7)
                self.assertEqual(b'# TARGET_ANDROID\t1\n' in files['subsdk0.fixups.tsv'], target == 'android')
                self.assertEqual(len(files['subsdk0.gates.tsv'].splitlines()), 1)
                return files
            apple = run('apple')
            self.assertNotEqual(apple['subsdk0.patched.bin'], run('android')['subsdk0.patched.bin'])
            self.assertEqual(apple, run('apple'))

    def test_spawn_reopens_scan_decoders(self):
        from rewrite_discovery import X18Scan
        from rewrite_spin import SpinSearch
        from rewrite_workers import in_parallel
        img = struct.pack('<5I', 0xaa0003f2, 0xb9400008, 0x35ffffe8, 0xb9400008, 0x35ffffe8)
        with patch.dict(os.environ, DM_REWRITE_EMBEDDED='0'):
            self.assertEqual(in_parallel(X18Scan(img), [(0, 4), (4, 20)], workers=2, method='spawn'), [{0}, set()])
            search = SpinSearch(img, [], set(), {4: [8], 12: [16]})
            self.assertEqual(in_parallel(search, [(0, 2), (1, 2)], workers=2, method='spawn'), [[4], [12]])


if __name__ == '__main__':
    unittest.main()
