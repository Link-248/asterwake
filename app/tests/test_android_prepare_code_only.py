"""Prepare without shaders (a game the shader layer covers, platform/android/SHADERS.md "Prepare without shaders"): prepare/pack/pack_android.py --optional-shaders packs a current
library when the cache has one and otherwise packs without, with no error and nothing built; the phone's pack step of a code-only job (Job.codeOnly) passes it; its shaders step
(a later job the player starts) lets the delta take entries of the library the run-time layer built (<pack>/shaders/layer/lib); a pack zip without a library imports."""
import argparse
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
import pack_android   # noqa: E402
import game           # noqa: E402

OD = launcher_src.APP / 'ondevice/java/dev/nxnative/android'
MAIN = launcher_src.APP / 'main/java/dev/nxnative/android'


class OptionalShaders(unittest.TestCase):
    def args(self, d, **kw):
        return argparse.Namespace(shader_cache=Path(d), shader_pkg=None, no_shaders=False, optional_shaders=True, in_process=True, **kw)

    def test_no_library_is_no_error(self):
        g = game.load('040074A01BF12000')
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            self.assertIsNone(pack_android.pack_shaders(self.args(d), g, d, d / 'out', d))
            self.assertFalse((d / 'out/shaders').exists(), 'nothing is made in the pack')

    def test_without_the_option_a_missing_library_still_stops_the_in_process_packer(self):
        g = game.load('040074A01BF12000')
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            a = self.args(d); a.optional_shaders = False
            with self.assertRaises(pack_android.Error): pack_android.pack_shaders(a, g, d, d / 'out', d)

    def test_a_finished_search_that_found_no_shader_packs_without_a_library(self):   # split_android.py publish: the shader layer builds what the game asks for
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); p = d / '0100ACED00001000'; p.mkdir()
            (p / 'game.tsv').write_text('title_id\t0100ACED00001000\nprovisional\t1\ngraphics\tnvn\n')
            (p / 'shader_map.tsv').write_text('package\tindex\tstage\tdm_ctl_sha16\tsource\n')
            g = game.Game(p); a = self.args(d)
            with self.assertRaises(pack_android.Error): pack_android.pack_shaders(a, g, d, d / 'out', d, generated=True)   # not searched yet
            (p / 'split.tsv').write_text('game\t0100ACED00001000\ncount\t0\nunreadable\t1\n')
            self.assertIsNone(pack_android.pack_shaders(a, g, d, d / 'out', d, generated=True))
            a.optional_shaders = False
            with self.assertRaises(pack_android.Error): pack_android.pack_shaders(a, g, d, d / 'out', d, generated=True)

    def test_pack_carries_programs_from_split_through_a_cached_repack(self):
        g = game.load('040074A01BF12000')
        with tempfile.TemporaryDirectory() as d, mock.patch.object(pack_android, 'library_current', return_value=True):
            d = Path(d)
            args = self.args(d)
            args.shader_pkg = d / 'pkg'
            args.shader_pkg.mkdir()
            source = args.shader_pkg / 'source-programs.tsv'
            source.write_text('0123456789abcdef\t123456789abcdef0\t2\n')
            lib = d / (pack_android.VK_PREFIX + pack_android.versions.SHADERS)
            lib.mkdir()
            (lib / pack_android.VK_LIB).write_bytes(b'fixture')
            (lib / pack_android.dmsh_chain.STAMP).write_text('stamp')
            output = pack_android.pack_shaders(args, g, d, d / 'out', d).parent / source.name
            self.assertEqual(output.read_bytes(), source.read_bytes())
            packed = output.with_name(pack_android.VK_LIB)
            original = packed.stat()
            rule = output.with_name('source-programs.rule')   # a pack from before the rule had a number: only the search is repeated, the library stays
            self.assertFalse(rule.exists())
            (args.shader_pkg / rule.name).write_text('3\n')
            stages = args.shader_pkg / 'stage-programs.tsv'
            stages.write_text('0123456789abcdef\t23456789abcdef01\t0\t0\t123456789abcdef0\t2\n')
            pack_android.pack_shaders(args, g, d, d / 'out', d)
            self.assertEqual(rule.read_text(), '3\n')
            self.assertEqual(output.with_name(stages.name).read_bytes(), stages.read_bytes())
            self.assertEqual((packed.stat().st_ino, packed.stat().st_mtime_ns), (original.st_ino, original.st_mtime_ns))
            self.assertEqual(packed.read_bytes(), b'fixture')
            stages.unlink()
            source.unlink()
            lost = output.with_name('failed.tsv')   # the shaders the library was made without go with it, and with it only
            (lib / lost.name).write_text('0123456789abcdef\tps\ttranslation failed\tbad code\n')
            pack_android.pack_shaders(args, g, d, d / 'out', d)
            self.assertEqual(lost.read_text(), (lib / lost.name).read_text())
            (lib / lost.name).unlink()
            pack_android.pack_shaders(args, g, d, d / 'out', d)
            self.assertFalse(lost.exists())
            self.assertTrue(output.is_file())
            self.assertTrue(output.with_name(stages.name).is_file())
            (lib / pack_android.VK_LIB).write_bytes(b'new library fixture')
            pack_android.pack_shaders(args, g, d, d / 'out', d)
            self.assertFalse(output.exists())
            self.assertFalse(output.with_name(stages.name).exists())

    def test_option_exists(self):
        text = (REPO / 'prepare/pack/pack_android.py').read_text(encoding='utf-8')
        self.assertIn("'--optional-shaders'", text)
        self.assertIn("'--no-shaders'", text)


class Wiring(unittest.TestCase):

    def test_delta_takes_the_layer_library_too(self):
        s = (OD / 'PackService.java').read_text(encoding='utf-8')
        line = next(l for l in s.splitlines() if 'DMSH_VK_DELTA_FROM' in l and 'setenv' in l)
        self.assertIn('File.pathSeparator', line)
        self.assertIn('shaders/layer/lib', line)

    def test_a_file_with_both_versions_prepares_the_switch_2_one_first(self):
        o = (OD / 'Ondevice.java').read_text(encoding='utf-8')
        self.assertIn('packOverride == null ? Edition.preparesFirst(a, dump) : card && Edition.isPack(dump, packOverride)', o)
        self.assertIn('f.r = DumpCheck.check(dump, f.existing == null, any, program);', o)
        edition = (MAIN / 'Edition.java').read_text(encoding='utf-8')
        body = lambda name: edition.split(f'static boolean {name}(', 1)[1].split('\n    }', 1)[0]
        self.assertIn('if (!chosen(c, app)) set(c, app, true)', body('preparesFirst'), "the player's own choice stands")
        self.assertIn('return !chosen(c, app) || on(c, app)', body('wouldPrepareFirst'))
        self.assertNotIn(' set(', body('wouldPrepareFirst'), 'a look at Home makes no choice')
        for name in ('MainActivity', 'GameChecks', 'StartGame', 'GameGrid', 'AddGames', 'SettingsPage', 'GameFilesPage', 'HomeDock', 'NxConvertUi'):
            self.assertNotIn('preparesFirst(', (MAIN / f'{name}.java').read_text(encoding='utf-8'))
        self.assertIn('Folders.repack(a, Edition.shown(a, card))', (MAIN / 'GameChecks.java').read_text(encoding='utf-8'))   # the card's state is of what Play starts

    def test_a_preparation_stopped_in_the_drivers_pass_leaves_no_working_files(self):
        s = (OD / 'PackService.java').read_text(encoding='utf-8')
        again = s.split('if (j.needsPublishedGpuPass(this)) {\n                // A completed import', 1)[1].split('return;', 1)[0]
        self.assertLess(again.index('if (finishGpu(j)) {'), again.index('dropWork(j);'))
        alone = s.split('private void runGpuRecheck(Job j)', 1)[1].split('\n    }', 1)[0]
        self.assertLess(alone.index('if (!finishGpu(j)) { save(j, true); return; }'), alone.index('dropWork(j);'), 'taken up from Home: only once it is complete')
        self.assertEqual(s.count('dropWork(j);'), 4, 'every end of a preparation, and before the driver\'s pass')
        run = s.split('private boolean finishGpu(Job j)', 1)[1].split('\n    }', 1)[0]
        self.assertLess(run.index('if (j.publishedPack()) dropWork(j);'), run.index('GpuPrepareService.run('), 'the pass has the room they took')

    def test_pack_zip_does_not_need_a_library(self):
        s = (MAIN / 'PackZip.java').read_text(encoding='utf-8')
        self.assertNotIn('has no shader library', s)


if __name__ == '__main__':
    unittest.main()
