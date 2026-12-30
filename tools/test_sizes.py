"""python3 tools/test_sizes.py: the size check counts whole functions, in each of the three languages"""
import unittest
import sizes


class Sizes(unittest.TestCase):
    def test_functions(self):
        body = '    x();\n' * 70
        self.assertEqual([('draw', 72)], sizes.functions('a.c', f'static int t[] = {{\n1\n}};\nint draw(int a) {{\n{body}}}\n'))
        self.assertEqual([('draw', 72)], sizes.functions('A.java', 'class A {\n    void draw() {\n' + body.replace('x', '    x') + '    }\n}\n'))
        self.assertEqual([('draw', 71)], sizes.functions('a.py', 'def draw():\n' + body))


if __name__ == '__main__': unittest.main()
