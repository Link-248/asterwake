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


if __name__ == '__main__': unittest.main()
