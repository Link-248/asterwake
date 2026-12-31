"""Value checks shared by small Maxwell and Ampere programs. Only the tests import this."""
from dataclasses import dataclass
from functools import wraps
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_maxwell_run as run
import test_dmsh_ampere_rules as amp
from test_dmsh_ampere_image_rules import shared_store

fixture = run.fixture
tools = unittest.skipUnless(fixture.XLATE and fixture.DIS and fixture.VAL,
                            'requires DMSH_TEST_XLATE and SPIR-V Tools')
MASK = (1 << 32) - 1
NAN32 = object()


def bits(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


def fp(x):
    return struct.unpack('<f', struct.pack('<I', x))[0]


def halves(a, b):
    return int.from_bytes(struct.pack('<ee', a, b), 'little')


# The three-operand SM86 layouts. Put unrelated data in the GPRs at the uniform
# source numbers so a read from the wrong file cannot pass by accident.
def uniform_inputs():
    return [amp.inst(0xab9, 10 + i, 0, [*amp.cbuf(i + 1), (73, 3, 4)]) for i in range(2)] + [
        amp.inst(0x802, r, 0, [(32, 32, 0xdead0000 + r), (72, 4, 15)]) for r in (10, 11)]


def slots(form, literal, third=True):
    b, c = 5, 6 if third else 0
    return {1: [(32, 8, b), (64, 8, c)],
            2: [(32, 32, literal), (64, 8, b if third else 0)],
            3: [*amp.cbuf(2 if third else 1), (64, 8, b if third else 0)],
            4: [(32, 32, literal), (64, 8, c)],
            5: [*amp.cbuf(1), (64, 8, c)],
            6: [(32, 6, 10), (64, 8, c), (91, 1, 1)],
            7: [(32, 6, 11 if third else 10), (64, 8, b if third else 0), (91, 1, 1)]}[form]


def program(sm86, code):
    if sm86:
        return b''.join([*code, amp.EXIT])
    return fixture.maxwell_pack([*code, run.EXIT])


@dataclass
class Case:
    """Code reads R4 onwards from c3, writes consecutive results starting at R0."""
    name: str
    code: list
    expected: list


def batches(sm86, rows, cases):
    """Save every result, including secondary results, before reusing the registers.
    Use independent stores so one error cannot cancel another in a checksum.
    """
    load = amp.load if sm86 else run.load_c3
    store = shared_store if sm86 else run.sts
    start = load(len(rows[0]))
    code, checks = [], []
    for case in cases:
        values = [v if isinstance(v, tuple) else (v,) for v in case.expected]
        n = len(values[0])
        if not case.code or not 1 <= n <= 4 or len(values) != len(rows) or any(len(v) != n for v in values):
            raise ValueError(case.name)
        if len(checks) + n > 32:
            yield program(sm86, start + code), checks
            code, checks = [], []
        code.extend(case.code)
        for i in range(n):
            code.append(store(i, len(checks)))
            checks.append((case.name, i, [NAN32 if v[i] is NAN32 else v[i] & MASK for v in values]))
    if checks:
        yield program(sm86, start + code), checks


class Program:
    """Input to one translation job, plus the arguments for its value check."""
    def __init__(self, sm86, code, *args, stage='cs', **options):
        self.sm86 = sm86
        self.code = code
        self.args = args
        self.stage = stage
        self.options = dict(options, reduced=True)
        if sm86:
            self.options['arch'] = 'sm86'


@tools
class Translated(unittest.TestCase):
    """Run the translator once per test class, including mixed architectures."""
    rewrite = None
    target = 'vulkan1.1'

    @classmethod
    def programs(cls):
        for name in unittest.defaultTestLoader.getTestCaseNames(cls):
            for probe in getattr(cls, name).programs():
                yield name, probe

    @classmethod
    def setUpClass(cls):
        cls.compiled = {}
        programs = list(cls.programs())
        jobs = [(p.code, p.stage, p.options) for _, p in programs]
        modules, log = run.translate_jobs(jobs, cls.rewrite, cls.target)
        if len(modules) != len(jobs):
            raise AssertionError(log)
        for (name, probe), (mod, _) in zip(programs, modules):
            cls.compiled.setdefault(name, []).append((probe, mod))


def shader(programs):
    """Attach an iterable of inputs to an ordinary unittest assertion method."""
    def decorate(method):
        @wraps(method)
        def check(self):
            for probe, mod in self.compiled[method.__name__]:
                method(self, mod, probe.sm86, *probe.args)

        check.programs = programs
        return check
    return decorate


def vectors(make):
    def programs():
        for sm86, rows, cases in make():
            for code, checks in batches(sm86, rows, cases):
                yield Program(sm86, code, rows, checks)

    @shader(programs)
    @wraps(make)
    def compare(self, mod, sm86, rows, checks):
        for i, row in enumerate(rows):
            shared, _, _ = run.execute(mod, run.c3(row))
            for slot, (name, reg, expected) in enumerate(checks):
                with self.subTest(sm86=sm86, op=name, inputs=list(map(hex, row)), register=reg):
                    if expected[i] is NAN32:
                        self.assertGreater(shared[slot] & 0x7fffffff, 0x7f800000, hex(shared[slot]))
                    else:
                        self.assertEqual(hex(shared[slot]), hex(expected[i]))

    return compare


def output(env, location=0, prefix=()):
    """Last stores at one location. A missing store stays missing."""
    variable = env.mod.outputs()[0][location]
    values = {}
    for key, path, value in env.out:
        if key != variable or path[:len(prefix)] != prefix:
            continue
        tail = path[len(prefix):]
        if tail:
            index, = tail
            values[index] = value
        elif isinstance(value, tuple):
            values.update(enumerate(value))
        else:
            values[0] = value
    return values


def pixel(sm86, code, channels=15):
    header = bytearray(0x80 if sm86 else 0x50)
    struct.pack_into('<I', header, 0, 2 | ((4 if sm86 else 3) << 5) | (5 << 10))
    header[0x18:0x1b] = bytes([0xaa] * 3)
    header[0x48] = channels
    return bytes(header) + program(sm86, code)


class Fragment(run.Lane):
    """An input location holds one four-component value per pixel."""
    def __init__(self, mod, inputs, constants=(), lane=0):
        super().__init__(run.Env(mod, dict(constants)), lane)
        self.inputs = inputs

    def load(self, p, tid):
        if p.mem == 'in':
            if p.key in self.mod.location:
                loc = self.mod.location[p.key]
                pointee = self.mod.types[self.mod.gvars[p.key][0]][1][1]
                if self.mod.types[pointee][0] == 'OpTypeArray':
                    index, *rest = p.path
                    return run.spirv.getpath(self.inputs[loc + index], rest)
                value = self.inputs[loc]
                if not p.path and self.mod.types[tid][0] != 'OpTypeVector' and isinstance(value, tuple):
                    return value[0]
                return run.spirv.getpath(value, p.path)
            if self.mod.builtin.get(p.key) == 'FragCoord':
                xy = (bits(0.5 + self.lane % 2), bits(0.5 + self.lane // 2))
                return run.spirv.getpath((*xy, 0, bits(1)), p.path)
        return super().load(p, tid)

    def result(self, n=4):
        for event in self.run():
            raise AssertionError(event)
        values = output(self.env)
        return tuple(values[i] for i in range(n))
