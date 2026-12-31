"""Bounded SM50-family operand encodings and deterministic integer test vectors."""
# MIT License
#
# Copyright © 2022 Collabora, Ltd.
# Copyright © 2023 Collabora, Ltd.
#
# Permission is hereby granted, free of charge, to any person obtaining a
# copy of this software and associated documentation files (the "Software"),
# to deal in the Software without restriction, including without limitation
# the rights to use, copy, modify, merge, publish, distribute, sublicense,
# and/or sell copies of the Software, and to permit persons to whom the
# Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
# FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.
from random import Random

MODELS = (50, 52, 53, 60, 61, 62)
RZ = 255
PT = 7


def field(value, start, width):
    if not 0 <= value < (1 << width):
        raise ValueError(f'{value} does not fit a {width}-bit operand')
    return value << start


def instruction(sm, opcode, d, a, c, predicate=PT, invert=False):
    """Pack a 64-bit instruction with GPR destination, A, C and a predicate."""
    if sm not in MODELS:
        raise ValueError('requires a supported 64-bit instruction model')
    return (field(opcode, 48, 16) | field(c, 39, 8) | field(invert, 19, 1) |
            field(predicate, 16, 3) | field(a, 8, 8) | field(d, 0, 8))


def operand_b(value):
    """A GPR index or a direct constant-buffer binding with a byte offset."""
    if isinstance(value, tuple):
        bank, offset = value
        if offset % 4:
            raise ValueError('unaligned direct constant operand')
        return field(bank, 34, 5) | field(offset // 4, 20, 14)
    return field(value, 20, 8)


def integer_vectors(components, *, seed, shift=None, shift_bits=0):
    """Give each independent input pair 100 deterministic trials."""
    rng = Random(seed)
    edges = (0, 1, 1 << 31, (1 << 31) - 1, 0xffffffff, 0xfffffffe)

    def sample(index):
        if index == shift:
            return rng.getrandbits(shift_bits)
        # Six of sixteen tags bias toward zero, signed limits and unsigned overflow.
        tag = rng.getrandbits(4)
        return edges[tag] if tag < len(edges) else rng.getrandbits(32)

    return [tuple(sample(i) for i in range(components)) for _ in range(100 * components ** 2)]
