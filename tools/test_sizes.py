"""python3 tools/test_sizes.py: the size check counts whole functions, in each of the three languages, and its list only gets smaller without a reason"""
import unittest
import ratchet, sizes


class Sizes(unittest.TestCase):
    def test_functions(self):
        body = '    x();\n' * 70
        self.assertEqual([('draw', 72)], sizes.functions('a.c', f'static int t[] = {{\n1\n}};\nint draw(int a) {{\n{body}}}\n'))
        self.assertEqual([('draw', 72)], sizes.functions('A.java', 'class A {\n    void draw() {\n' + body.replace('x', '    x') + '    }\n}\n'))
        self.assertEqual([('draw', 71)], sizes.functions('a.py', 'def draw():\n' + body))

    def test_growth_needs_a_new_reason(self):
        old = ratchet.load('a.c 900\nb.c 900  # table\nc.c 900\n')
        now = ratchet.load('a.c 899\nb.c 901  # table\nc.c 905  # one format more\nd.c draw 70\n')
        self.assertEqual([('b.c', 900, 901, ''), ('c.c', 900, 905, 'one format more'), ('d.c draw', None, 70, '')], ratchet.grown(now, old))
        self.assertEqual(now, ratchet.load(ratchet.dump(now)))


if __name__ == '__main__': unittest.main()
