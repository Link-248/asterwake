"""python3 tools/test_map.py: the code map finds repeated code, and nothing else, as repeated"""
import sys, unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent / 'map'))
import health  # noqa: E402


class Repeated(unittest.TestCase):
    def test_blocks(self):
        block = [f'step({i});' for i in range(9)]; a = '\n'.join(block); b = '// its own comment\n\n    ' + '\n    }\n'.join(block)
        self.assertEqual((18, [['a.c', 'b.c', 9]]), health.repeated([('a.c', a), ('b.c', b)]))   # indentation, comments and lone brackets don't hide it
        self.assertEqual((0, []), health.repeated([('a.c', a), ('b.c', '\n'.join(block[:7]))]))   # shorter than a block
        self.assertEqual((0, []), health.repeated([(f, '\n'.join(f'import pack.Part{i};' for i in range(20))) for f in ('A.java', 'B.java')]))


if __name__ == '__main__': unittest.main()
