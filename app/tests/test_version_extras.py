"""The optional extras of exact game versions (prepare/survey/version_extras.py): both made files are what the profiles give, the rewriter places the gates of a build it knows and leaves
all of them out where one has no room, and the launcher offers a choice for the exact build only. No game files."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
TOOLS = REPO / 'prepare'
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests'), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
NOP, RET, ADRP = 0xd503201f, 0xd65f03c0, 0x90000009
STUB = 'package dev.nxnative.android; public final class BuildConfig { public static final String NX_PROFILES = "", NX_FPS_PLANS = ""; }'


class VersionExtras(unittest.TestCase):
    def test_made_files_are_current(self):
        r = subprocess.run([sys.executable, str(REPO / 'prepare/survey/version_extras.py'), '--check'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_packed(self):
        from unittest.mock import patch
        import pack_android as P
        gradle = (REPO / 'app/build.gradle').read_text(encoding='utf-8')
        tools = gradle[gradle.index('def toolsZip ='):gradle.index("archiveFileName = 'tools.zip'")]
        self.assertIn("'prepare/**/*.py'", tools)
        for name in ('rewrite/sead_view.py', 'rewrite/version_gates.py'):
            self.assertTrue((TOOLS / name).is_file(), name)
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'main'
            src.write_bytes(b'module')
            (Path(d) / 'game.tsv').write_text('provisional\t1\n')
            game = P.game.Game(d)
            key = P.rewrite_key(src, game)
            with patch.object(P.versions, 'CODE', '000000000000'):
                self.assertNotEqual(P.rewrite_key(src, game), key)

    def test_shared_host_has_the_handlers(self):   # a gate without its handler does nothing, and the launcher offered shapes that changed nothing
        import re
        import version_gates
        number = {int(n): name for name, n in re.findall(r'\b(OBS_\w+) = (\d+)', (REPO / 'runtime/base/dm.h').read_text(encoding='utf-8'))}
        for gate in sorted({g[1] & 0xff for rows in version_gates.GATES.values() for g in rows} | {n for n, name in number.items() if name == 'OBS_SEAD_WIDE'}):
            files = [f.name for f in (REPO / 'runtime').glob('*/*.c') if re.search(rf'gate_obs_set\({number[gate]}\b', f.read_text(encoding='utf-8'))]
            with self.subTest(gate=number[gate]):
                self.assertEqual(len(files), 1)

    def rewrite(self, words, gates, shared='1'):
        from test_nso_match import image as module
        raw = module({0x100: words})
        raw[0x1100:0x111c] = raw[0x20:0x3c]
        struct.pack_into('<I', raw, 4, 0x1100)
        struct.pack_into('<ii', raw, 0x1110, 0x3000 - 0x1100, 0x300c + 8 - 0x1100)
        raw[0x10:0x14] = b'NRO0'
        struct.pack_into('<I', raw, 0x18, len(raw)); struct.pack_into('<6I', raw, 0x20, 0, 0x1000, 0x1000, 0x2000, 0x3000, 0x1000); struct.pack_into('<I', raw, 0x38, 0)
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / 'in').write_bytes(raw)
            run = f'import sys, runpy; sys.path.insert(0, {str(REPO)!r}); import prepare, version_gates\nclass Any(dict):\n    def get(self, k, d=None): return {gates!r}\n' \
                  f'version_gates.GATES = Any(); sys.argv = ["patch_nso.py", "{tmp}/in", "{tmp}", "main", "--target", "android"]; runpy.run_path({str(TOOLS / 'rewrite/patch_nso.py')!r}, run_name="__main__")'
            r = subprocess.run([sys.executable, '-c', run], env=os.environ | {'DM_GAME': '', 'DM_REWRITE_J': '1', 'DM_SHARED_PATCHES_ONLY': shared}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            return r.stdout, (Path(tmp) / 'main.fixups.tsv').read_text(), (Path(tmp) / 'main.gates.tsv').read_text()

    def test_fps60_builds_are_the_profiles(self):   # each named build is its game's own, and its patches are there
        import game
        import version_extras as V
        games = {g.id: g for g in game.all_games()}
        for build, title in V.FPS60.items():
            self.assertIn(build, [b.get('main') for b in games[title].builds().values()], title)
            p = V.patches(games[title])
            self.assertTrue(any(build in p.get(k, {}) for k in ('CUTS', 'FRAME_STEP')) or p.get('MATCH_FRAME_STEP'), title)
            self.assertIn('DM_FPS_TARGET=60', V.fps60(games[title], build))

    def test_fps60_main(self):   # made beside the game's own main, kept, dropped with another version, and never a reason for a preparation to fail
        from test_nso_match import image as module
        import pack_android as P
        title, build = '010055D009F78000', '89048449ba238c8cf565518b83bf02d3'
        raw = module({0x100: [NOP, NOP, ADRP, NOP, RET]})
        raw[0x1100:0x111c] = raw[0x20:0x3c]
        struct.pack_into('<I', raw, 4, 0x1100); struct.pack_into('<ii', raw, 0x1110, 0x3000 - 0x1100, 0x300c + 8 - 0x1100)
        raw[0x10:0x14] = b'NRO0'
        struct.pack_into('<I', raw, 0x18, len(raw)); struct.pack_into('<6I', raw, 0x20, 0, 0x1000, 0x1000, 0x2000, 0x3000, 0x1000); struct.pack_into('<I', raw, 0x38, 0)
        with tempfile.TemporaryDirectory() as tmp:
            src, out, gd = Path(tmp) / 'main', Path(tmp) / 'pack', Path(tmp) / title
            src.write_bytes(raw); out.mkdir(); gd.mkdir(); (gd / 'game.tsv').write_text(f'title_id\t{title}\nprovisional\t1\n')

            class G:
                id, dir = title, gd
                def get(self, k, d=None): return '1' if k == 'provisional' else d
            make = lambda b=build, s=src: P.rewrite_fps60(sys.executable, s, b, out, G())
            parts = make()
            log = (out / 'fps60/rewrite_main.log')
            self.assertEqual([(d.name, m) for d, m, _ in parts], [('fps60', 'main')], log.read_text() if log.is_file() else '')
            self.assertTrue(parts[0][2].startswith(P.rewrite_key(src, G()) + ' variant=fps60 '))
            P.swap_in(out, parts)
            self.assertTrue((out / 'fps60/main.patched.bin').is_file()); self.assertEqual(make(), [])
            bad = Path(tmp) / 'bad' / 'main'; bad.parent.mkdir(); bad.write_bytes(b'no module')
            self.assertEqual(make(s=bad), []); self.assertTrue((out / 'fps60/main.patched.bin').is_file())
            self.assertEqual(make('00' * 16), []); self.assertFalse((out / 'fps60').exists())

    def test_rewriter(self):
        code = [NOP, 0x1e2c1001, NOP, ADRP, NOP, RET]
        good = [(0x104, 38 | (1 << 5) << 8, '1e2c1001', 'a place')]
        log, fixups, gates = self.rewrite(code, good)
        self.assertIn('# VERSION_GATES\t1\n', fixups); self.assertIn(str(38 | (1 << 5) << 8), gates)
        for why, rows in (('another word', good + [(0x108, 38, '1e2c1001', 'x')]), ('outside the text', good + [(0x7ffff0, 38, '1e2c1001', 'x')])):
            log, fixups, gates = self.rewrite(code, rows)
            self.assertIn('left out', log, why); self.assertNotIn('VERSION_GATES', fixups, why); self.assertNotIn(str(38 | (1 << 5) << 8), gates, why)
        _, fixups, _ = self.rewrite(code, good, '0'); self.assertNotIn('VERSION_GATES', fixups)   # with the games' own patches those place them
        _, fixups, _ = self.rewrite(code, None); self.assertNotIn('VERSION_GATES', fixups)   # any other build

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_launcher(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'BuildConfig.java').write_text(STUB, encoding='utf-8')
            files = [SRC / f'{n}.java' for n in ('Words', 'Frontend', 'Profile', 'Streams', 'VersionExtras')] + [launcher_src.APP / 'jvmtest/java/dev/nxnative/android/VersionExtrasJvmTest.java', Path(d) / 'BuildConfig.java']
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, *map(str, files)], capture_output=True, text=True); self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.VersionExtrasJvmTest', d], capture_output=True, text=True); self.assertEqual((r.returncode, r.stdout.strip()), (0, 'ok'), r.stderr)


if __name__ == '__main__': unittest.main()
