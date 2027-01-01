"""Compile the launcher once with the SDK, then run each subject in a fresh JVM."""
import json
import os
import re
from pathlib import Path
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

HERE = Path(__file__).resolve().parent
SRC = HERE.parent / 'src'
JAVA = HERE / 'java'
RES = SRC / 'main/res'
SDK = Path(os.environ.get('ANDROID_HOME') or os.environ.get('ANDROID_SDK_ROOT', '')) / 'platforms/android-36/android.jar'


def strings(path):
    return {s.get('name'): s.text.replace("\\'", "'") for s in ET.parse(path).findall('string') if s.text}


def resources(out):
    """Assign distinct IDs from the default resources without running Gradle."""
    strings = {}
    arrays = {}
    groups = {'string': ['app_name']}   # supplied by Gradle
    for file in sorted((RES / 'values').glob('*.xml')):
        for row in ET.parse(file).getroot():
            kind = 'array' if row.tag == 'string-array' else row.tag
            if row.tag == 'string-array':
                arrays[row.attrib['name']] = [(item.text or '').replace("\\'", "'") for item in row]
            if kind == 'plurals':
                for item in row:
                    if item.get('quantity') == 'other':
                        strings['plurals.' + row.attrib['name']] = item.text or ''
            if kind == 'string':
                strings['string.' + row.attrib['name']] = (row.text or '').replace("\\'", "'").replace('\\n', '\n')
            groups.setdefault(kind, []).append(row.attrib['name'].replace('.', '_'))
    for folder in sorted(RES.glob('drawable*')) + [RES / 'font']:
        groups.setdefault(folder.name.split('-')[0], []).extend(sorted(f.stem for f in folder.glob('*.*')))
    with (out / 'R.java').open('w', encoding='utf-8') as f:
        print('package dev.nxnative.android; public final class R {', file=f)
        index = 0
        for kind, names in groups.items():
            print('public static final class', kind, '{', file=f)
            for name in sorted(set(names)):
                index += 1
                print(f'public static final int {name} = {index};', file=f)
            print('}', file=f)
        print('public static String text(int id) { switch (id) {', file=f)
        for name, value in strings.items():
            print(f'case {name}: return {json.dumps(value)};', file=f)
        print('default: throw new AssertionError(id); } }', file=f)
        print('public static String[] array(int id) { switch (id) {', file=f)
        for name, values in arrays.items():
            items = ', '.join(map(json.dumps, values))
            print(f'case array.{name}: return new String[] {{{items}}};', file=f)
        print('default: throw new AssertionError(id); } } }', file=f)


def compile_launcher(out):
    resources(out)
    sources = [p for tree in ('main', 'ondevice') for p in (SRC / tree / 'java').rglob('*.java')]
    product, desktop = out / 'product', out / 'desktop'
    javac = ['javac', '-J-XX:ActiveProcessorCount=2', '-encoding', 'UTF-8']
    subprocess.run([*javac, '-d', product, '-cp', SDK, out / 'R.java', JAVA / 'BuildConfig.java', *sources], check=True)
    # Keep the real JNI and Activity classes in the product output. Doubles take precedence only on the desktop.
    classpath = os.pathsep.join(map(str, (product, SDK)))
    tests = sorted(JAVA.rglob('*Test.java'))
    subprocess.run([*javac, '-d', desktop, '-cp', classpath, *(p for p in JAVA.rglob('*.java') if p.name != 'BuildConfig.java')], check=True)
    return str(desktop) + os.pathsep + classpath, tests


class Launcher(unittest.TestCase):
    def test_launcher(self):
        with tempfile.TemporaryDirectory() as folder:
            classpath, tests = compile_launcher(Path(folder))
            for test in tests:
                name = '.'.join(test.relative_to(JAVA).with_suffix('').parts)
                with self.subTest(name=name), tempfile.TemporaryDirectory() as work:
                    subprocess.run(['java', '-ea', f'-Djava.io.tmpdir={work}', '-Duser.language=en', '-Duser.country=US', f'-Dlauncher.res={RES}', '-cp', classpath,
                                    'dev.nxnative.android.' + name], cwd=work, check=True, timeout=30)


    def test_tap_names_the_action(self):
        for path in RES.glob('values*/strings.xml'):
            w = strings(path)
            self.assertNotEqual(w['state_offer'], w['game_update_shaders'], path)
            self.assertIn('%1$s', w['state_game_update_version'], path)

    def test_preparation_messages_name_their_actions(self):
        actions = {
            'prepare_the_pack_s_game_code': 'common_prepare_again',
            'prepare_preparing_was_not_finished_tap': 'home_continue_preparing',
            'prepare_stopped_because_of_an_error': 'prepare_retry',
            'job_storage_help': 'prepare_resume',
        }
        for path in RES.glob('values*/strings.xml'):
            labels = strings(path)
            for message, button in actions.items():
                with self.subTest(locale=path.parent.name, message=message):
                    self.assertIn(labels[button].casefold(), labels[message].casefold())

    def test_final_step_names_graphics_before_and_after_the_count(self):
        labels = strings(RES / 'values/strings.xml')
        for key in ('compute_tile', 'compute_checkpoint'):
            with self.subTest(key=key):
                self.assertEqual(labels[key].split(' · ')[0], 'Building graphics for play')

    def test_picture_stages(self):
        w = strings(RES / 'values/strings.xml')
        self.assertEqual(w['common_upscaler'], 'Game image')
        self.assertEqual(w['common_screen_scaling'], 'Final screen scaling')
        self.assertEqual(w['game_same_as_game'], 'Same as game')
        for path in RES.glob('values*/strings.xml'):
            w = strings(path)
            for key in ('common_upscaler', 'common_screen_scaling', 'game_same_as_game'):
                self.assertTrue(w[key], path)

    def test_hold_translations(self):
        for file in RES.glob('values*/strings.xml'):
            names = {row.get('name') for row in ET.parse(file).getroot()}
            if 'boot_hold_title' in names:
                for key in ('step_recorded', 'step_compute', 'finishing', 'start_now'):
                    self.assertIn('boot_hold_' + key, names, file)

    def test_option_descriptions_for_players(self):   # game.tsv option rows: plain sentences for the player, no developer wording
        rows = [l.split('\t') for p in sorted((HERE.parents[1] / 'titles').glob('*/game.tsv')) for l in p.read_text(encoding='utf-8').splitlines() if l.startswith('option\t')]
        self.assertGreater(len(rows), 2)
        for r in rows:
            d = r[3]
            self.assertGreater(len(d), 40, r[2]); self.assertLess(len(d), 260, r[2])
            for word in ('guest memory', 'allocation', 'update step', 'capped at', ';', '|'): self.assertNotIn(word, d, f'{r[2]}: {word}')

    def test_texture_default(self):
        for game in (HERE.parents[1] / 'titles').glob('*/game.tsv'):
            self.assertNotRegex(game.read_text(encoding='utf-8'), r'(?m)^tex_soft\s+on', game)

    def test_panel_hints(self):
        for folder, edge in [('values', 'right edge'), ('values-ar', 'اليسرى')]:
            w = strings(RES / folder / 'strings.xml')
            for k in ('game_menu_hint', 'game_by_touch_swipe_or_back'):
                with self.subTest(folder=folder, key=k):
                    self.assertIn(edge, w[k])

    def test_detail_values_in_every_language(self):
        # Include precision specifiers, which the general string check skips.
        keys = {'ready_ram_now': ['%1$.1f', '%2$.1f'], 'ready_space_left': ['%1$.1f'],
                'ready_stopped_for_memory_in_the': ['%1$d', '%2$s'], 'ready_exit_reason': ['%1$d'],
                'ready_driver_info': ['%%%d$s' % n for n in range(1, 7)]}
        for path in RES.glob('values*/strings.xml'):
            text = strings(path)
            for key, values in keys.items():
                self.assertIn(key, text, path)
                self.assertEqual(sorted(re.findall(r'%[0-9]+\$(?:\.\d+)?[sdf]', text[key])), values, (key, path))
