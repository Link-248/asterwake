"""shader_program.fitting_pairs: programs of one stage whose files name no pairs get the pairs that can be drawn (the pixel shader reads only what the vertex shader writes)."""
import contextlib
import io
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import shader_program  # noqa: E402


def code(stage, attributes, header=True):
    """A shader's code area with only its attribute map set: a vertex shader's outputs (4 bits each) or a pixel shader's inputs (8 bits each)"""
    sph = bytearray(0x50)
    for i in attributes:
        if stage == 'vs': sph[0x36 + i // 2] |= 15 << (i % 2 * 4)
        else: sph[0x18 + i] = 0xaa
    return (shader_program.GFX_MAGIC + bytes(0x2c) if header else b'') + bytes(sph) + bytes(0x30)


def keys(*rows, source='/a#FOUND@0'):
    return {name: (source, st, b'', code(st, attrs, header), (0, None)) for name, st, attrs, header in rows}


class FittingPairs(unittest.TestCase):
    def test_reads_the_outputs_with_and_without_a_header(self):
        for header in (True, False): self.assertEqual(shader_program.vs_outputs(code('vs', {0, 3, 31}, header)), {0, 3, 31})

    def test_pairs_only_what_the_vertex_shader_writes(self):
        k = keys(('v1', 'vs', {0, 1}, True), ('v2', 'vs', {0}, False), ('p0', 'ps', set(), True), ('p1', 'ps', {0}, True), ('p2', 'ps', {0, 1}, False), ('p3', 'ps', {2}, True))
        self.assertEqual(shader_program.fitting_pairs(k), {('v1', 'p0'), ('v1', 'p1'), ('v1', 'p2'), ('v2', 'p0'), ('v2', 'p1')})

    def test_a_program_of_several_stages_is_left_to_its_own_pairs(self):
        k = keys(('v', 'vs', {0}, True), ('p', 'ps', {0}, True), source='/a#FOUND@0#var1')
        self.assertEqual(shader_program.fitting_pairs(k), set())

    def test_a_cut_off_shader_is_left_out(self):
        k = keys(('v', 'vs', {0}, True), ('p', 'ps', {0}, True)); k['v'] = (*k['v'][:3], k['v'][3][:0x40], k['v'][4])
        self.assertEqual(shader_program.fitting_pairs(k), set())

    def test_past_the_limit_every_shader_comes_first_and_the_rest_is_printed(self):
        k = keys(*((f'v{i}', 'vs', {0, 1}, True) for i in range(3)), *((f'p{i}', 'ps', {0, 1}, True) for i in range(5)), ('far', 'ps', {0}, True))
        for limit, unpaired in ((6, 0), (10, 0), (2, 5), (0, 9)):
            out = io.StringIO()
            with contextlib.redirect_stdout(out): got = shader_program.fitting_pairs(k, limit=limit)
            self.assertEqual(len(got), limit)
            self.assertEqual(len(k) - len({s for pair in got for s in pair}), unpaired)
            self.assertIn(f'18 pairs fit, {18 - limit} past the limit of {limit} ', out.getvalue())
        with contextlib.redirect_stdout(io.StringIO()) as out: self.assertEqual(len(shader_program.fitting_pairs(k, limit=18)), 18)
        self.assertEqual(out.getvalue(), '')


if __name__ == '__main__':
    unittest.main()
