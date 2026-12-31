"""Settings › Users (app Users.java with app/src/jvmtest's UsersJvmTest): the stored list, the first user always the host's fixed one, at most 8 users, the host's
DM_USERS / DM_USER lines (runtime/services/hle_account.c reads them) with the names percent-encoded, nothing for the one default user, names cut to 32 bytes, each user's save folder.
javac compiles Users.java with stand-ins for Android's Context and SharedPreferences and for Prefs. Skipped without a JDK."""
import re
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
SRC = launcher_src.APP / 'main/java/dev/nxnative/android/Users.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/UsersJvmTest.java'
STUBS = {
    'android/content/Context.java': 'package android.content;\npublic class Context {}\n',
    'android/content/SharedPreferences.java': 'package android.content;\npublic interface SharedPreferences {\n  String getString(String k, String d);\n  int getInt(String k, int d);\n'
                                              '  Editor edit();\n  interface Editor { Editor putString(String k, String v); Editor putInt(String k, int v); void apply(); }\n}\n',
    'dev/nxnative/android/Prefs.java': 'package dev.nxnative.android;\nfinal class Prefs {\n  static final java.util.Map<String, String> M = new java.util.HashMap<>();\n'
                                      '  static android.content.SharedPreferences of(android.content.Context c) { return new android.content.SharedPreferences() {\n'
                                      '    public String getString(String k, String d) { return M.getOrDefault(k, d); }\n    public int getInt(String k, int d) { return d; }\n'
                                      '    public Editor edit() { return new Editor() {\n      public Editor putString(String k, String v) { M.put(k, v); return this; }\n'
                                      '      public Editor putInt(String k, int v) { return this; }\n      public void apply() {}\n    }; } }; }\n}\n',
}


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class UsersJvm(unittest.TestCase):
    def test_users(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            for rel, text in STUBS.items():
                p = t / 'stub' / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(t / 'classes'), str(SRC), str(TEST), *map(str, (t / 'stub').rglob('*.java'))],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', str(t / 'classes'), 'dev.nxnative.android.UsersJvmTest'], capture_output=True, text=True, encoding='utf-8')
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


    def test_mii_database(self):
        with tempfile.TemporaryDirectory() as tmp:
            classes = Path(tmp) / 'classes'
            files = [SRC.parent / name for name in ('MiiStore.java', 'MiiImport.java', 'Streams.java')]
            files.append(TEST.parent / 'MiiJvmTest.java')
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(classes), *map(str, files)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', str(classes), 'dev.nxnative.android.MiiJvmTest', tmp], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


class UsersScreen(unittest.TestCase):
    def test_mii_editor_fields(self):
        # Opening a new or existing Mii builds every slider, including those below the fold.
        ui = (SRC.parent / 'MiiActivity.java').read_text(encoding='utf-8')
        rows = re.search(r'LABELS = \{(.*?)\};', ui, re.S).group(1)
        fields = [tuple(map(int, row)) for row in re.findall(r'\{(\d+), (\d+), (-?\d+)\}', rows)]
        res = REPO / 'app/src/main/res'
        for path in res.glob('values*/strings.xml'):
            with self.subTest(language=path.parent.name):
                xml = ET.parse(path)
                parts = xml.findall('string-array[@name="mii_parts"]/item')
                props = xml.findall('string-array[@name="mii_properties"]/item')
                labels = [(parts[p].text, props[k].text if k >= 0 else None) for _, p, k in fields]
                self.assertEqual(len(set(labels)), 46)
                if path.parent.name == 'values':
                    # CharInfo skips the font region, type and region fields in the editor.
                    sliders = {38 + row[0]: label for row, label in zip(fields, labels)}
                    self.assertEqual(set(sliders), set(range(39, 87)) - {43, 44})
                    self.assertEqual([sliders[i][0] for i in range(39, 43)], ['Favourite colour', 'Gender', 'Height', 'Build'])
                    self.assertEqual(sliders[79], ('Glasses', 'Style'))
                    self.assertEqual(sliders[85], ('Mole', 'Horizontal position'))

    def test_profile_pictures(self):   # the picker offers as many round pictures as Users counts, each an emoji on a colour
        ui = (SRC.parent / 'UsersUi.java').read_text(encoding='utf-8')
        n = int(re.search(r'AVATARS = (\d+)', SRC.read_text(encoding='utf-8')).group(1))
        emoji = re.search(r'EMOJI = \{(.*?)\};', ui, re.S).group(1).count('"') // 2
        color = re.search(r'COLOR = \{(.*?)\};', ui, re.S).group(1).count('0xFF')
        self.assertEqual((emoji, color), (n, n))


if __name__ == '__main__':
    unittest.main()
