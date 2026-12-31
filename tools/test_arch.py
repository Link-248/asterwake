"""python3 tools/test_arch.py: the dependency check finds a wrong link, and does not take comments, strings or nested classes for links"""
import tempfile, unittest
from pathlib import Path
import arch

RULES = {'base': {'uses': []}, 'home': {'uses': ['base'], 'files': ['MainActivity']}}


class Arch(unittest.TestCase):
    def test_wrong_link_in_java(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / 'app/src/main' / arch.JAVA_PACKAGE
            for name in RULES: (folder / name).mkdir(parents=True)
            (folder / 'base/Json.java').write_text('class Json { /* Page */ String s = "Page"; void f() { MainActivity.draw(); } }\n')
            (folder / 'MainActivity.java').write_text('class MainActivity { class Page {} Json j; Page p; }\n')
            (folder / 'home/Page.java').write_text('class Page { MainActivity m; }\n')
            _, _, links, wrong = arch.measure('launcher', Path(tmp), RULES)
        self.assertEqual({('base', 'home'): {'Json MainActivity'}}, wrong)
        self.assertEqual({('base', 'home'), ('home', 'base')}, set(links))

    def test_code_for_one_game(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name, text in {'runtime/nvn/a.c': 'int f(void) { return id == 0x0100ABCD00010000ull; }   // 0100ABCD00020000\n', 'runtime/extras/b.c': 'char *s = "0100ABCD00010000";\n',
                               'prepare/survey/c.py': '"""0100ABCD00020000"""\nFIX = {"0100abcd00030000": 1}   # 0100ABCD00020000\nSYSTEM = "0100000000000802"\n'}.items():
                (Path(tmp) / name).parent.mkdir(parents=True, exist_ok=True); (Path(tmp) / name).write_text(text)
            self.assertEqual({'game runtime/nvn/a.c 0100ABCD00010000', 'game prepare/survey/c.py 0100ABCD00030000'}, arch.single_games(Path(tmp)))

    def test_a_wider_rule_needs_a_reason(self):
        old = {'runtime': {'base': {'uses': []}, 'gpu': {'uses': ['base']}, 'nvn': {'uses': ['base']}}}
        now = {'runtime': {'base': {'uses': []}, 'new': {'uses': ['base']}, 'gpu': {'uses': ['base', 'new']}, 'nvn': {'uses': ['base', 'gpu']}}}
        self.assertEqual([('runtime.nvn may use gpu', None, 1, '')], arch.wider(now, old))
        now['runtime']['nvn']['why'] = 'draws from its pools'
        self.assertEqual([('runtime.nvn may use gpu', None, 1, 'draws from its pools')], arch.wider(now, old))


if __name__ == '__main__': unittest.main()
