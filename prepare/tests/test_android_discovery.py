"""Unlisted AArch64 dumps use the same survey, pack and split publication from folders and NUP descriptors."""
import hashlib
from importlib.util import find_spec
import os
import re
import signal
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
import android_profile
import profile_guess
import dmsh_chain
import game
import pack_android
import gamedump
import split_android
from app.tests.test_nup import EDITION, SWITCH, VER, npdm, two_bases, write_nup

TITLE = 0x0400ACED00001000


def module(name, imports=(), exports=()):
    """An uncompressed NSO with a MOD0, an ELF dynamic table and the declared symbol names."""
    text, ro, data = bytearray(0x1000), bytearray(0x1000), bytes(0x1000)
    struct.pack_into('<II', text, 0, 0x14000010, 0x20)
    struct.pack_into('<4sI', text, 0x20, b'MOD0', 0x1000 - 0x20)
    struct.pack_into('<I', text, 0x40, 0xd65f03c0)  # ret
    for i, (tag, offset) in enumerate(((4, 0x1100), (5, 0x1400), (6, 0x1200), (0, 0))):
        struct.pack_into('<QQ', ro, 16*i, tag, offset)
    syms = [(s, 0) for s in imports] + [(s, 1) for s in exports]
    struct.pack_into('<II', ro, 0x100, 1, len(syms) + 1)
    strings = bytearray(b'\0')
    for i, (s, defined) in enumerate(syms, 1):
        struct.pack_into('<IBBHQQ', ro, 0x200 + i * 24, len(strings), 0x12, 0, defined, 0x40 if defined else 0, 4)
        strings.extend(s.encode() + b'\0')
    ro[0x400:0x400 + len(strings)] = strings
    h = bytearray(0x100); h[:4] = b'NSO0'
    h[0x40:0x60] = hashlib.sha256(name.encode() + ro).digest()
    for i in range(3):
        struct.pack_into('<III', h, 0x10 + 16*i, 0x100 + i * 0x1000, i * 0x1000, 0x1000)
        struct.pack_into('<I', h, 0x60 + 4*i, 0x1000)
    return h + text + ro + data


class Discovery(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.dump = self.root / 'dump'; self.base = self.dump / 'base'
        self.exe = self.base / 'exefs'; self.exe.mkdir(parents=True)
        self.rom = self.base / 'romfs'; self.rom.mkdir(); (self.rom / 'scene').write_bytes(b'data')
        meta = bytearray(npdm(TITLE)); meta[0xc] = 7; struct.pack_into('<I', meta, 0x14, 0x4000000)
        (self.exe / 'main.npdm').write_bytes(meta)
        for name, imports, exports in [('main', ('nvnBootstrapLoader', 'scene_start'), ()), ('subsdk1', ('scene_io',), ('scene_start',)),
                                      ('subsdk4', (), ('scene_io',)), ('subsdk7', (), ('unused',)), ('rtld', (), ()), ('sdk', (), ())]:
            (self.exe / name).write_bytes(module(name, imports, exports))
        (self.base / 'control').mkdir()
        control = bytearray(0x4000); control[:8] = b'Test App'; control[0x3060:0x3065] = b'1.2.3'
        (self.base / 'control/control.nacp').write_bytes(control)
        self.profiles = self.root / 'profiles'
        self.enterContext(mock.patch.dict(os.environ, {'DM_GAME': f'{TITLE:016X}', 'DM_GAMES_DIR': str(self.profiles), 'DM_PACKER_COMMIT': 'test'}))

    def discover(self, root=None):
        return android_profile.discover(root or self.profiles, TITLE, 0, self.exe, self.rom, [self.base], {}, can_create=True)

    def test_metadata_and_dependencies(self):
        g = self.discover()
        self.assertEqual(g.get('name'), 'Test App')
        self.assertEqual(g.get('graphics'), 'nvn')
        self.assertEqual(g.get('modules'), 'main subsdk1 subsdk4 sdk')
        self.assertEqual(g.int('app_pool'), 9 << 30)
        self.assertEqual(g.int('sys_resource'), 0x4000000)
        self.assertEqual(g.int('mem_alias'), 64 << 30)
        self.assertEqual(g.builds()['v0']['display'], '1.2.3')
        self.assertEqual(len(g.values('source_build')), 6)
        (self.exe / 'subsdk7').write_bytes(module('changed unused subsdk'))
        with self.assertRaisesRegex(ValueError, 'different dump metadata'): self.discover()
        self.assertNotEqual(g.get('survey_key'), self.discover(self.root / 'other-build').get('survey_key'))

    def test_boot_exports_needed_only_by_the_host(self):
        # No import in main or sdk points at these. The host makes the startup calls itself.
        (self.exe / 'subsdk7').write_bytes(module('startup', ('init_locks',), ('_init_libc0', 'nnosInitialize')))
        (self.exe / 'subsdk2').write_bytes(module('locks', exports=('init_locks',)))
        self.assertEqual(self.discover().get('modules'), 'main subsdk1 subsdk2 subsdk4 subsdk7 sdk')
        # The calls already resolve in a module the game needs. Leave the extra copy out.
        (self.exe / 'subsdk4').write_bytes(module('io', exports=('scene_io', '_init_libc0', 'nnosInitialize')))
        self.assertEqual(self.discover(self.root / 'other').get('modules'), 'main subsdk1 subsdk4 sdk')

    def test_sdk_spec_in_the_module_that_starts_the_os(self):
        # A separate middleware build stamp is not the SDK this program calls.
        tag = b'NintendoSdk_nnSdk-Generic_20_5_19-Release spec: Ounce'
        def image(exports):
            img = module('program', exports=exports)
            img[0x1900:0x1900 + len(tag)] = tag
            return img
        (self.exe / 'sdk').unlink()
        (self.exe / 'main').write_bytes(image(('nnosInitialize',)))
        facts = profile_guess.facts_of(self.exe, self.rom, npdm_info=(0, 0))
        self.assertTrue(facts['ounce'])
        self.assertEqual(facts['sdk'], 20)
        self.assertEqual(profile_guess.guess(facts)['app_pool'][0], '0x240000000')
        (self.exe / 'main').write_bytes(module('program'))
        (self.exe / 'subsdk7').write_bytes(image(('plugin_entry',)))
        facts = profile_guess.facts_of(self.exe, self.rom, npdm_info=(0, 0))
        self.assertFalse(facts['ounce'])
        self.assertEqual(facts['sdk'], 0)
        old = module('old', exports=('nnosInitialize',))
        old[0x1800:0x1818] = b'NintendoSDK_nnSdk-0_12_1'
        (self.exe / 'sdk').write_bytes(old)
        facts = profile_guess.facts_of(self.exe, self.rom, npdm_info=(0, 0))
        self.assertEqual((facts['sdk'], facts['ounce']), (1, False))

    def test_control_beside_a_nested_program(self):
        # The console's layout keeps each content at program/0/, with the code in program/0/program/ when another content shares the index
        nested = self.base / 'program/0/program'; nested.mkdir(parents=True)
        for part in ('exefs', 'romfs'): (self.base / part).rename(nested / part)
        package = gamedump.base_dir(self.dump)
        self.assertEqual(package, nested)
        places = (self.base / 'control', self.base / 'program/0/control', nested / 'control')
        for i, place in enumerate(places):
            if i: places[i - 1].rename(place)
            g = android_profile.discover(self.root / f'p{i}', TITLE, 0, nested / 'exefs', nested / 'romfs', gamedump.control_roots(package), {}, can_create=True)
            self.assertEqual((g.get('name'), g.builds()['v0']['display']), ('Test App', '1.2.3'), place)
        self.assertEqual(gamedump.control_roots(self.base), [self.base])   # never the dump's own folder

    def test_switch_program(self):
        app = 0x0100ACED00001000
        meta = bytearray(npdm(app))
        path = self.exe / 'main.npdm'
        meta[0xc] = 1
        path.write_bytes(meta)
        g = android_profile.discover(self.profiles, app, 0, self.exe, self.rom, [self.base], {}, can_create=True)
        self.assertEqual((g.title_id, g.int('app_pool'), g.get('graphics')), (app, 0xCD500000, 'nvn'))
        with self.assertRaisesRegex(ValueError, 'automatic preparation'):
            android_profile.discover(self.profiles, 0x0200ACED00001000, 0, self.exe, self.rom, [self.base], {}, can_create=True)

    def test_retry_and_updated_survey_tools(self):
        g = self.discover()
        g.table('split.tsv').write_text('completed split')
        self.assertEqual(self.discover().get('survey_revision'), g.get('survey_revision'))
        self.assertEqual(g.table('split.tsv').read_text(), 'completed split')
        with mock.patch.object(android_profile, 'generator_revision', return_value='updated'):
            with self.assertRaisesRegex(ValueError, 'survey tools changed'):
                android_profile.discover(self.profiles, TITLE, 0, self.exe, self.rom, [self.base], {}, can_create=False)
            self.assertEqual(self.discover().get('survey_revision'), 'updated')

    def test_newer_tools_with_the_same_survey_keep_the_split(self):
        g = self.discover()
        tables = {n: f'published {n}' for n in ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv', 'split.tsv')}
        def publish():
            for n, text in tables.items(): g.table(n).write_text(text)
        publish()
        android_profile.replace_value(g, 'mem_used', '0x5000000')   # written after the survey (refine_memory)
        inputs = android_profile.game.Game(g.dir)
        with mock.patch.object(android_profile, 'generator_revision', return_value='updated'): new = self.discover()
        self.assertEqual({n: g.table(n).read_text() for n in tables}, tables)
        shader = lambda x: [r for r in x.rows if r[0].startswith(('nvn_', 'shader_'))]
        self.assertEqual((new.get('survey_revision'), shader(new)), ('updated', shader(inputs)))
        # the split found NVN shaders where the survey could not tell: that stays known
        with mock.patch.object(android_profile, 'renderer', return_value='unknown'), mock.patch.object(android_profile, 'generator_revision', return_value='unsure'):
            self.assertEqual(self.discover().get('graphics'), 'nvn')
        self.assertTrue(g.table('split.tsv').exists())
        # another answer for the shaders: they are split again
        android_profile.replace_value(g, 'shader_groups', '/=elsewhere')
        with mock.patch.object(android_profile, 'generator_revision', return_value='later'): self.discover()
        self.assertFalse(g.table('split.tsv').exists() or g.table('pso_pairs.tsv').exists())
        self.assertNotEqual(g.table('shader_map.tsv').read_text(), tables['shader_map.tsv'])

    def test_a_damaged_survey_is_made_again_and_a_whole_split_stays(self):
        # a sudden restart of the phone: a file has its length and holds only zeros, or nothing
        for old_keys, lose, stays in (False, 'game.tsv', True), (True, 'game.tsv', True), (False, 'shader_map.tsv', False), (False, 'split.tsv', False):
            for content in bytes, (lambda n: b''):
                with self.subTest(lose=lose, old_keys=old_keys, content=content(2)):
                    g = self.discover()
                    if old_keys: g.table('game.tsv').write_text(''.join(r for r in g.table('game.tsv').read_text().splitlines(True) if not r.startswith('shader_key_skip\t')))
                    for n in split_android.TABLES: g.table(n).write_text(f'published {n}')
                    g = game.Game(g.dir)
                    g.table('split.tsv').write_text(f'game\t{g.id}\ninputs\t{dmsh_chain.inputs(g)}\ncount\t3\n')
                    split = {p.name: p.read_bytes() for p in g.dir.iterdir() if p.name != 'game.tsv'}
                    tsv = g.table('game.tsv'); tsv.write_bytes(content(tsv.stat().st_size))
                    if lose != 'game.tsv': p = g.table(lose); p.write_bytes(content(p.stat().st_size))
                    self.assertTrue(android_profile.damaged(g.dir))
                    with self.assertRaises(android_profile.StaleSurvey): android_profile.discover(self.profiles, TITLE, 0, self.exe, self.rom, [self.base], {}, can_create=False)
                    new = self.discover()
                    self.assertFalse(android_profile.damaged(new.dir))
                    self.assertEqual(new.table('split.tsv').exists(), stays)
                    if stays:
                        self.assertEqual({p.name: p.read_bytes() for p in new.dir.iterdir() if p.name != 'game.tsv'}, split)
                        self.assertEqual(new.get('shader_key_skip', ''), '' if old_keys else '0x770+0x78')
                    shutil.rmtree(new.dir)

    def test_shader_key_range_only_for_new_packs(self):
        g = self.discover()
        self.assertEqual(g.get('shader_key_skip'), '0x770+0x78')
        with mock.patch.object(android_profile, 'generator_revision', return_value='updated'):
            self.assertEqual(self.discover().get('shader_key_skip'), '0x770+0x78')
        # A pack surveyed before the row: its prepared shaders have unmasked keys.
        old = g.table('game.tsv')
        old.write_text(''.join(r for r in old.read_text().splitlines(True) if not r.startswith('shader_key_skip\t')))
        with mock.patch.object(android_profile, 'generator_revision', return_value='later'):
            g = self.discover()
        self.assertEqual((g.get('survey_revision'), g.get('shader_key_skip', '')), ('later', ''))

    def test_independent_title_and_renderer(self):
        first = self.discover()
        other_id = TITLE + 0x200000
        p = self.exe / 'main.npdm'; b = bytearray(p.read_bytes())
        struct.pack_into('<Q', b, 0x90, other_id); p.write_bytes(b)
        (self.exe / 'main').write_bytes(module('other', ('vkCreateDevice', 'vkCmdDrawMeshTasksEXT')))
        (self.exe / 'subsdk7').write_bytes(module('loader', (), ('vkCreateDevice', 'vkCmdDrawMeshTasksEXT')))   # the console's Vulkan loader: would take every vk* call
        other = android_profile.discover(self.profiles, other_id, 32, self.exe, self.rom, [self.base], {}, can_create=True)
        self.assertEqual(other.get('modules'), 'main sdk')
        self.assertEqual(other.get('graphics'), 'vulkan')
        self.assertNotEqual(first.get('survey_key'), other.get('survey_key'))
        self.assertEqual(game.Game(first.dir).get('graphics'), 'nvn')
        args = [self.rom, self.exe / 'main', self.root / 'pkg', *[self.root / n for n in split_android.TABLES]]
        log = self.root / 'split.log'
        # A game that draws with Vulkan itself: nothing to scan, said in the marker, and a pack without a library
        with mock.patch('shader_split.main') as scan:
            self.assertEqual(pack_android.run_in_process(REPO / 'prepare/pack/split_android.py', args, {'DM_GAME': other.id}, log), 0, log.read_text())
        scan.assert_not_called()
        self.assertEqual(dict(r.split('\t') for r in other.table('split.tsv').read_text().splitlines()),
                         {'game': other.id, 'inputs': dmsh_chain.inputs(other), 'count': '0', 'none': '1'})
        self.assertTrue((self.root / 'pkg').is_dir() and all((self.root / n).is_file() for n in split_android.TABLES))
        self.assertIsNone(pack_android.pack_shaders(None, other, self.root, self.root / 'pack', None, generated=True))

    def test_game_with_nvn_and_vulkan(self):   # an engine built for both: the host answers both, and the files are searched for NVN shaders
        (self.exe / 'main').write_bytes(module('both', ('nvnBootstrapLoader', 'vkCreateInstance', 'vkCmdDraw', 'scene_start')))
        (self.exe / 'subsdk7').write_bytes(module('loader', (), ('vkCreateInstance', 'vkCmdDraw')))   # the console's Vulkan loader: would take every vk* call
        g = self.discover()
        self.assertEqual((g.get('graphics'), g.get('modules')), ('nvn', 'main subsdk1 subsdk4 sdk'))
        args = [self.rom, self.exe / 'main', self.root / 'pkg', *[self.root / n for n in split_android.TABLES]]; log = self.root / 'split.log'
        def split(rows):
            def scan(require_complete=True):
                (self.root / 'pkg').mkdir(exist_ok=True); (self.root / 'pkg/vs_a.bin').write_bytes(b'x')
                for n in split_android.TABLES: (self.root / n).write_text(split_android.MAP_HEADER + rows if n == split_android.TABLES[0] else '')
                return 0
            with mock.patch('shader_split.main', scan): code = pack_android.run_in_process(REPO / 'prepare/pack/split_android.py', args, {'DM_GAME': g.id}, log)
            self.assertEqual(code, 0, log.read_text())
            return dict(r.split('\t') for r in g.table('split.tsv').read_text().splitlines())
        stamp = split('')   # no NVN shader in the files: the game starts without a library, whichever interface it draws with
        self.assertEqual((stamp['count'], stamp.get('none')), ('0', None))
        self.assertEqual(split('vs_a.bin\t0\tvertex\t1111111111111111\tscene\n')['count'], '1')
        # A profile of the tools that refused such a game: the search asks for a new survey, which makes it again
        shutil.rmtree(g.dir)
        with mock.patch.object(profile_guess, 'VK_DRAWS', frozenset()), mock.patch.object(android_profile, 'renderer', return_value='ambiguous'): g = self.discover()
        self.assertEqual(g.get('modules'), 'main subsdk1 subsdk4 subsdk7 sdk')
        self.assertEqual(pack_android.run_in_process(REPO / 'prepare/pack/split_android.py', args, {'DM_GAME': g.id}, log), 4, log.read_text())
        with self.assertRaises(android_profile.StaleSurvey): android_profile.discover(self.profiles, TITLE, 0, self.exe, self.rom, [self.base], {}, can_create=False)
        g = self.discover(); self.assertEqual((g.get('graphics'), g.get('modules')), ('nvn', 'main subsdk1 subsdk4 sdk'))

    def test_32bit_game(self):   # its code is translated (prepare/rewrite/arm32_module.py), the survey is the same
        p = self.exe / 'main.npdm'; b = bytearray(p.read_bytes()); b[0xc] = 0; p.write_bytes(b)
        g = self.discover(); self.assertEqual((g.get('graphics'), g.get('modules')), ('nvn', 'main subsdk1 subsdk4 sdk'))

    def test_opengl_game(self):
        (self.exe / 'main').write_bytes(module('other', ('eglCreateWindowSurface', 'glShaderSource')))
        (self.exe / 'subsdk7').write_bytes(module('gpu', (), ('eglCreateWindowSurface', 'glShaderSource', 'SDK MW+Nintendo+NintendoSDK_OpenGL-18_3_0-Release')))   # NVIDIA's driver: never loaded
        g = self.discover()
        self.assertEqual((g.get('graphics'), g.get('modules')), ('gl', 'main sdk'))
        args = [self.rom, self.exe / 'main', self.root / 'pkg', *[self.root / n for n in split_android.TABLES]]; log = self.root / 'split.log'
        with mock.patch('shader_split.main') as scan:
            self.assertEqual(pack_android.run_in_process(REPO / 'prepare/pack/split_android.py', args, {'DM_GAME': g.id}, log), 0, log.read_text())
        scan.assert_not_called()
        self.assertIn('none\t1\napi\tgl\n', g.table('split.tsv').read_text())
        self.assertIsNone(pack_android.pack_shaders(None, g, self.root, self.root / 'pack', None, generated=True))

    def test_invalid_modules_and_architecture(self):
        (self.exe / 'unexpected').write_bytes(module('unexpected'))
        with self.assertRaisesRegex(ValueError, 'unsupported ExeFS module'): self.discover()
        self.assertFalse(self.profiles.exists())

    def test_fd_paired_program(self):
        if not find_spec('capstone') or not find_spec('lz4'):
            self.skipTest('android-pack dependency group required')
        nup = two_bases(self.root / 'pair', reverse=True, record=SWITCH, make_module=lambda tag: module(tag.decode(), ('nvnBootstrapLoader',)))
        stand = self.root / 'picked' / 'game.nup'; stand.parent.mkdir()
        out, log = self.root / 'pack', self.root / 'pack.log'
        with nup.open('rb') as backing, mock.patch.dict(os.environ, {'DM_NUP_FD': f'{backing.fileno()}:{stand}'}):
            for mode in ('--code-only', '--keep-code'):
                args = [stand, '--out', out, mode, '--in-process', '--no-shaders', '--program', '1', '--version', '0']
                rc = pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', args, {'DM_GAME': f'{EDITION:016X}'}, log)
                self.assertEqual(rc, 0, log.read_text()[-1500:])
            raw = (gamedump.program_dir(stand, 1)[1] / 'exefs/main').read_bytes()   # its code mods, from the same survey
            patch = self.root / (raw[0x40:0x60].hex() + '.ips'); patch.write_bytes(b'PATCH' + bytes.fromhex('002100 0001 ff') + b'EOF')
            args = [stand, '--out', self.root / 'modded', '--in-process', '--no-shaders', '--program', '1', '--version', '0', '--mod-patches', f'main={patch}']
            rc = pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', args, {'DM_GAME': f'{EDITION:016X}'}, log)
            self.assertEqual(rc, 0, log.read_text()[-1500:])
        rows = (out / 'pack.tsv').read_text().splitlines()
        self.assertEqual((self.root / 'modded/pack.tsv').read_text().splitlines(), rows)
        self.assertNotEqual((self.root / 'modded/main.patched.bin').read_bytes(), (out / 'main.patched.bin').read_bytes())
        for row in (f'application\t{SWITCH:016X}', 'program\t1', f'title_id\t{EDITION:016X}',
                    f'romfs_program\t0\tgame.nup:update/{VER}/romfs', 'romfs_program\t1\tgame.nup:program/1/romfs',
                    f'aoc\t1\tgame.nup:addon/{SWITCH + 0x1001:016x}/romfs'):
            self.assertIn(row, rows)

    @unittest.skipUnless(find_spec('capstone') and find_spec('lz4'), 'android-pack dependency group required')
    def test_code_mods_build_with_the_survey_of_the_normal_pack(self):
        log, other = self.root / 'pack.log', self.root / 'another-job'
        raw = (self.exe / 'main').read_bytes()
        patch = self.root / (raw[0x40:0x60].hex() + '.ips')
        patch.write_bytes(b'PATCH' + bytes.fromhex('002100 0001 ff') + b'EOF')

        def run(out, *args):
            env = {'DM_GAMES_DIR': str(self.profiles), 'DM_GAMES_FIRST': '1', 'NX_PACK_WORK': str(other)}
            code = pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', [self.dump, '--out', out, '--in-process', *args], env, log)
            self.assertEqual(code, 0, log.read_text())

        def files(*folders): return {p: p.read_bytes() for d in folders for p in d.rglob('*') if p.is_file()}

        normal, modded = self.root / 'normal', self.root / 'modded'
        for mode in ('--code-only', '--keep-code'): run(normal, mode, '--no-shaders')
        shutil.rmtree(other, ignore_errors=True)
        for fresh in (False, True):   # the second time without a survey to start from
            if fresh: shutil.rmtree(self.profiles); shutil.rmtree(modded)
            before = files(normal, self.profiles)
            run(modded, '--optional-shaders', '--shader-cache', normal / 'shaders', '--modules', 'main,subsdk1,subsdk4,sdk', '--mod-patches', f'main={patch}')
            self.assertEqual(files(normal, self.profiles), before)
            self.assertFalse(other.exists())
            rows = [[l for l in (d / 'pack.tsv').read_text().splitlines() if l.startswith(('title_id', 'version', 'modules', 'build', 'source_build'))] for d in (normal, modded)]
            self.assertEqual(*rows)
            self.assertNotEqual((normal / 'main.patched.bin').read_bytes(), (modded / 'main.patched.bin').read_bytes())
            self.assertEqual((normal / 'sdk.patched.bin').read_bytes(), (modded / 'sdk.patched.bin').read_bytes())
            self.assertEqual([p.name for p in modded.iterdir() if p.name.startswith('.mod-work')], [])

    def test_folder_and_fd_two_phase_pack(self):
        try: import capstone, lz4.block
        except ImportError: self.skipTest('android-pack dependency group required')
        nup = write_nup(self.dump, self.root / 'source.nup', '--raw')
        stand = self.root / 'picked' / 'game.nup'; stand.parent.mkdir()
        with nup.open('rb') as backing, mock.patch.dict(os.environ, {'DM_NUP_FD': f'{backing.fileno()}:{stand}'}):
            results = []
            for label, dump in [('folder', self.dump), ('fd', stand)]:
                out = self.root / label; profiles = self.root / f'{label}-profiles'
                log = self.root / 'pack.log'
                def run(mode, dump=dump, out=out, profiles=profiles, log=log):   # this pass's paths, bound now (ruff B023)
                    args = [dump, '--out', out, mode, '--in-process', '--no-shaders']
                    return pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', args, {'DM_GAMES_DIR': str(profiles)}, log)
                self.assertEqual(run('--code-only'), 0, log.read_text())
                if label == 'fd':
                    key = out / 'main.android.key'
                    current = key.read_bytes()
                    key.write_text('old target=android\n')
                    self.assertEqual(run('--keep-code'), 3, log.read_text())
                    self.assertIn('[RED] main: rewritten code differs', log.read_text())
                    self.assertEqual(run('--code-only'), 0, log.read_text())
                    self.assertEqual(key.read_bytes(), current)
                    g = game.Game(profiles / f'{TITLE:016X}')
                    android_profile.replace_value(g, 'survey_revision', 'obsolete')
                    g.table('split.tsv').write_text('completed split')
                    self.assertEqual(current.decode().strip(), pack_android.rewrite_key(self.exe / 'main', g))
                    self.assertEqual(run('--keep-code'), 4, log.read_text())
                    self.assertIn('survey tools changed', log.read_text())
                    self.assertEqual(run('--code-only'), 0, log.read_text())
                    self.assertEqual(g.table('split.tsv').read_text(), 'completed split')   # the same survey: its split stays
                    g.table('split.tsv').unlink()
                    # the launcher's code update after a survey that differs for the shaders: its pack step (with shaders) must ask for the split again (exit 4), not stop on the emptied map
                    cache = self.root / 'empty-cache'; cache.mkdir(exist_ok=True)
                    args = [dump, '--out', out, '--keep-code', '--in-process', '--shader-cache', cache]
                    self.assertEqual(pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', args, {'DM_GAMES_DIR': str(profiles)}, log), 4, log.read_text())
                    self.assertIn('surveyed again since its shader split', log.read_text())
                    # a sudden restart of the phone left the survey at its length with only zero bytes: the pack step asks for a new one, and the rewrite step makes it
                    tsv = g.table('game.tsv'); tsv.write_bytes(bytes(tsv.stat().st_size))
                    self.assertEqual(run('--keep-code'), 4, log.read_text())
                    self.assertEqual(run('--code-only'), 0, log.read_text())
                    self.assertFalse(android_profile.damaged(g.dir))
                self.assertEqual(run('--keep-code'), 0, log.read_text())
                profile = (out / 'game.tsv').read_bytes()
                self.assertIn(b'mem_used\t0x4000000', profile)
                self.assertIn(b'provisional\t1', profile)
                pack = (out / 'pack.tsv').read_text().splitlines()
                self.assertEqual(len([l for l in pack if l.startswith('source_build\t')]), 6)
                results.append(([l for l in pack if l.startswith(('modules\t', 'source_build\t', 'build\t'))], (out / 'main.patched.bin').read_bytes()))
            self.assertEqual(*results)
            self.assertFalse(stand.exists())

    @unittest.skipUnless(find_spec('capstone') and find_spec('lz4'), 'android-pack dependency group required')
    def test_pack_requests_rewrite_of_a_module_that_lost_its_layout(self):
        out, log = self.root / 'pack', self.root / 'pack.log'

        def run(mode):
            args = [self.dump, '--out', out, mode, '--in-process', '--no-shaders']
            return pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', args, {}, log)

        self.assertEqual(run('--code-only'), 0, log.read_text())
        layout = out / 'main.fixups.tsv'
        original = layout.read_bytes()
        layout.unlink()   # Job still sees the image and its key
        self.assertEqual(run('--keep-code'), 3, log.read_text())
        self.assertIn('main.fixups.tsv', log.read_text())
        self.assertFalse((out / 'pack.tsv').exists())
        self.assertEqual(run('--code-only'), 0, log.read_text())
        self.assertIn('sdk: unchanged, kept', log.read_text())
        self.assertEqual(layout.read_bytes(), original)
        self.assertEqual(run('--keep-code'), 0, log.read_text())

    def test_a_game_prepared_without_its_profile_gets_a_survey(self):
        """DM_GAMES_FIRST=1, as the app sets it for a game that starts without its profile: the tools' folder of that title must not stand in for the survey that is still to be made"""
        if not find_spec('capstone') or not find_spec('lz4') or not find_spec('lz4.block'):
            self.skipTest('android-pack dependency group required')
        tools = self.root / 'tools'; own = self.discover(tools).dir / 'game.tsv'
        own.write_text(own.read_text().replace('provisional\t1\n', '').replace('name\tTest App', 'name\tBy hand'))
        log = self.root / 'pack.log'
        def run(mode, first):
            env = {'DM_GAMES_DIR': str(self.profiles), 'DM_GAMES_FIRST': first}
            code = pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', [self.dump, '--out', self.root / f'out{first}', mode, '--in-process', '--no-shaders'], env, log)
            self.assertEqual(code, 0, log.read_text())
            return (self.profiles / f'{TITLE:016X}/game.tsv')
        with mock.patch.object(game, 'HERE', tools):
            self.assertFalse(run('--code-only', '').exists(), 'the profile is used without the switch')
            survey = run('--code-only', '1')
            self.assertIn('provisional\t1', survey.read_text())
            run('--keep-code', '1')
            self.assertIn('Test App', (self.root / 'out1/game.tsv').read_text())

    @unittest.skipUnless(hasattr(os, 'fork') and find_spec('capstone') and find_spec('lz4'), 'fork and the android-pack dependency group required')
    def test_a_preparation_ended_at_any_point_goes_on_to_the_same_pack(self):
        """Android ends the process without a word (memory, a restart of the phone). At each file the steps put in its place, in turn: the next run finishes the pack
        as if nothing had happened"""
        modes = '--code-only', '--keep-code'

        def run(root, mode):
            args = [self.dump, '--out', root / 'pack', mode, '--in-process', '--no-shaders']
            return pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', args, {'DM_GAMES_DIR': str(root / 'profiles')}, root / 'pack.log')

        def files(root):   # a few KB of a survey's own temporary files can stay behind: android_profile.py cannot sweep them, any change to it makes every game's survey again
            return {str(p.relative_to(root)): p.read_bytes() for d in ('pack', 'profiles') for p in sorted((root / d).rglob('*')) if p.is_file() and p.suffix != '.log' and not re.search(r'/(\.survey-|tmp)[^/]*(/|$)', str(p.relative_to(root)))}

        whole = self.root / 'whole'; whole.mkdir()
        for mode in modes: self.assertEqual(run(whole, mode), 0, (whole / 'pack.log').read_text())
        want = files(whole)
        cut = 0
        while True:
            root = self.root / f'cut-{cut}'; root.mkdir()
            pid = os.fork()
            if not pid:
                try:
                    left, real = [cut], {n: getattr(os, n) for n in ('replace', 'rename')}
                    def ends(name, left=left, real=real):
                        def move(*a, **k):
                            if left[0] == 0: os._exit(9)
                            left[0] -= 1
                            return real[name](*a, **k)
                        return move
                    for n in real: setattr(os, n, ends(n))
                    for mode in modes:
                        (root / 'mode').write_text(mode)
                        if run(root, mode): os._exit(1)
                    os._exit(0)
                finally:
                    os._exit(2)
            code = os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])
            if code == 0: break
            with self.subTest(cut=cut):
                self.assertEqual(code, 9, (root / 'pack.log').read_text()[-1500:])
                for mode in modes[modes.index((root / 'mode').read_text()):]:
                    rc = run(root, mode)
                    if rc in (3, 4): rc = run(root, modes[0]) or run(root, mode)   # as the launcher does when the pack step asks for the code step
                    self.assertEqual(rc, 0, (root / 'pack.log').read_text()[-1500:])
                have = files(root)
                self.assertEqual(sorted(have), sorted(want))
                self.assertEqual([n for n in want if have[n] != want[n]], [])
            cut += 1
        self.assertGreater(cut, 8)

    def test_selected_nup_display(self):
        if not find_spec('capstone') or not find_spec('lz4') or not find_spec('lz4.block'):
            self.skipTest('android-pack dependency group required')
        import contextlib, io, nup_meta, shutil
        for version in (65536, 131072):
            shutil.copytree(self.base, self.dump / 'updates' / str(version))
        path = write_nup(self.dump, self.root / 'source.nup', '--raw')
        with contextlib.redirect_stdout(io.StringIO()):
            for selector, label in (('base', '1.0.0'), ('update/65536', '1.2.3'), ('update/131072', '9.9.9')):
                nup_meta.set_meta(str(path), selector, None, None, label, None)
        stand = self.root / 'game.nup'
        out, log = self.root / 'pack', self.root / 'pack.log'
        with path.open('rb') as backing, mock.patch.dict(os.environ, {'DM_NUP_FD': f'{backing.fileno()}:{stand}'}):
            for mode in ('--code-only', '--keep-code', '--keep-code'):
                args = [stand, '--out', out, mode, '--version', '65536', '--in-process', '--no-shaders']
                self.assertEqual(pack_android.run_in_process(REPO / 'prepare/pack/pack_android.py', args, {}, log), 0, log.read_text())
                if mode == '--code-only':
                    key = (out / 'main.android.key').read_bytes()
                else:
                    self.assertEqual((out / 'main.android.key').read_bytes(), key)
                    self.assertIn(b'build\tv65536\t1.2.3\tmain=', (out / 'game.tsv').read_bytes())
                    self.assertIn(b'build\tv65536\t?\tmain=', (self.profiles / f'{TITLE:016X}' / 'game.tsv').read_bytes())

    def test_nup_display_records(self):
        import nup
        def record(tag, data): return struct.pack('<HHI', tag, 0, len(data)) + data
        shifted = record(0, b'') + record(3, b'1.2.0') + record(4, b'wrong title')
        self.assertEqual(nup._meta_version(shifted), '1.2.0')
        self.assertEqual(nup._meta_version(record(3, b'1.2.0') + record(4, b'wrong title'), True), '1.2.0')
        self.assertEqual(nup._meta_version(record(4, b' 1.2.3\x00')), '1.2.3')
        for data in (b'', b'1\tbad', b'a\nb', b'a\x00b', b'\xff', b'v'*16):
            self.assertIsNone(nup._meta_version(record(4, data)))
        self.assertIsNone(nup._meta_version(record(4, b'1.0')[:-1]))
        self.assertIsNone(nup._meta_version(record(4, b'1.0') + b'x'))

    def test_curated_variant_overrides_inherited_shared_only(self):
        gdir = self.profiles / f'{TITLE:016X}'
        gdir.mkdir(parents=True)
        (gdir / 'game.tsv').write_text('variant\twide\tmain\tWide\n')
        src = self.exe / 'main'
        bid = src.read_bytes()[0x40:0x50].hex()
        (gdir / 'patches.py').write_text(
            f"CUTS = {{'{bid}': [(0x44, '00000000', '1f2003d5', 'base cut')]}}\n"
            f"VARIANT_CUTS = {{'wide': {{'{bid}': [(0x40, 'c0035fd6', '1f2003d5', 'wide cut')]}}}}\n")
        g = game.Game(gdir)
        self.addCleanup(signal.signal, signal.SIGTERM, signal.getsignal(signal.SIGTERM))
        with mock.patch.dict(os.environ, DM_SHARED_PATCHES_ONLY='1', DM_REWRITE_J='1'):
            for embedded in (False, True):
                out = self.root / str(embedded)
                out.mkdir()
                pack_android.swap_in(out, pack_android.rewrite(sys.executable, {'main': src}, out, 1, g, in_process=embedded))
                self.assertIn('base cut', (out / 'main.cuts.tsv').read_text())
                self.assertEqual((out / 'main.patched.bin').read_bytes()[0x40:0x48],
                                 bytes.fromhex('c0035fd6 1f2003d5'))
                pack_android.swap_in(out, pack_android.rewrite_variants(sys.executable, {'main': src}, out, g, in_process=embedded))
                self.assertIn('wide cut', (out / 'wide/main.cuts.tsv').read_text())
                self.assertEqual((out / 'wide/main.patched.bin').read_bytes()[0x40:0x48], bytes.fromhex('1f2003d5 1f2003d5'))
                self.assertEqual((out / 'wide/main.android.key').read_text().strip(), pack_android.rewrite_key(src, g) + ' variant=wide')

    def test_embedded_rewriter_second_pass(self):
        # The first interpreter returns its measured size. Only the second pass sees it.
        test_script = self.root / 'prepare/rewrite/patch_nso.py'
        test_script.parent.mkdir(parents=True)
        test_script.write_text("import os, sys\nassert os.environ['DM_REWRITE_EMBEDDED'] == '1'\n"
                               "if 'DM_PATCH_FRONT' not in os.environ: sys.exit(-0x340000)\n"
                               "assert os.environ['DM_PATCH_FRONT'] == '0x340000'\n")
        with mock.patch.object(pack_android, 'REPO', self.root):
            self.assertEqual(pack_android.rewrite_module_in_process(self.exe / 'main', self.root, 'main', f'{TITLE:016X}', '1', (0, 1000)), 0)
        self.assertNotIn('DM_PATCH_FRONT', os.environ)

    def test_split_rejects_stale_survey_before_reading(self):
        g = self.discover()
        profile = g.table('game.tsv')
        split = self.root / 'split'; split.mkdir()
        args = [self.rom, self.exe / 'main', split / 'pkg', *[split / n for n in split_android.TABLES]]
        log = self.root / 'split.log'
        for stamp in ('old', None):
            with self.subTest(stamp=stamp):
                if stamp is None:
                    profile.write_text(''.join(r for r in profile.read_text().splitlines(True) if not r.startswith('survey_revision\t')))
                else:
                    android_profile.replace_value(g, 'survey_revision', stamp)
                g.table('split.tsv').write_text('previous split')
                with mock.patch('shader_split.main') as scan:
                    result = pack_android.run_in_process(REPO / 'prepare/pack/split_android.py', args, {'J': '1'}, log)
                self.assertEqual(result, 4, log.read_text())
                self.assertIn('survey tools changed', log.read_text())
                scan.assert_not_called()
                self.assertEqual(g.table('split.tsv').read_text(), 'previous split')   # the game plays on with it
                self.assertEqual(list(split.iterdir()), [])
                g = self.discover()
                self.assertEqual(g.get('survey_revision'), android_profile.generator_revision())

    def test_full_split(self):
        try: import lz4.block
        except ImportError: self.skipTest('android-pack dependency group required')
        g = self.discover()
        from prepare.tests.test_bnsh_nvn2 import bnsh
        (self.rom / 'boot.bnsh').write_bytes(bnsh({0: (0, 4), 4: (0, 5)}))
        split = self.root / 'split'; split.mkdir()
        args = [self.rom, self.exe / 'main', split / 'pkg', *[split / n for n in split_android.TABLES]]
        log = self.root / 'split.log'
        result = pack_android.run_in_process(REPO / 'prepare/pack/split_android.py', args, {'J': '1', 'DM_SPLIT_TARGETED': '1'}, log)
        self.assertEqual(result, 0, log.read_text())
        self.assertIn('count\t2\n', g.table('split.tsv').read_text())

    def test_shader_profile_publication(self):
        g = self.discover()
        split = self.root / 'split'; pkg = split / 'pkg'; pkg.mkdir(parents=True)
        key = 'cafeba5e00000001'; (pkg / 'cs_other.bin').write_bytes(b'record')
        tables = [split / n for n in split_android.TABLES]
        tables[0].write_text(f'package\tindex\tstage\tdm_ctl_sha16\tsource\ncs_other.bin\t0\tcompute\t{key}\t/source\n')
        tables[1].write_text(key + '\t{}\n'); tables[2].touch(); tables[3].touch()
        split_android.publish(g, pkg, tables)
        self.assertEqual(dict(r.split('\t') for r in g.table('split.tsv').read_text().splitlines()),
                         {'game': g.id, 'inputs': dmsh_chain.inputs(g), 'count': '1', 'search': split_android.versions.SEARCH})
        tables[2].write_text(f'{key}\tbad-key\n')
        with self.assertRaisesRegex(ValueError, 'invalid pair'): split_android.publish(g, pkg, tables)
        self.assertIn('count\t1\n', g.table('split.tsv').read_text())   # the earlier search stands
