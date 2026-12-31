#!/usr/bin/env python3
"""dlss_use.py on a made-up module: a loader that fetches a DLSS function by name, and code that loads the pointer, or does not"""
import struct, sys, unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from dlss_use import uses_dlss

NAME, GOT, SLOT = 0x9123, 0xa1e8, 0xb040


def adrp(rd, pc, at): imm = (at >> 12) - (pc >> 12); return 0x90000000 | (imm & 3) << 29 | (imm >> 2 & 0x7ffff) << 5 | rd
def add(rd, rn, at): return 0x91000000 | (at & 0xfff) << 10 | rn << 5 | rd
def ldr(rt, rn, off): return 0xf9400000 | (off & 0xfff) // 8 << 10 | rn << 5 | rt


def module(use, got=True, name=b'nvnDlssParametersSetInputColor', at=0x6000):
    img = bytearray(0xc000)
    def put(pc, *ws): struct.pack_into(f'<{len(ws)}I', img, pc, *ws)
    img[NAME:NAME + len(name)] = name
    put(0x100, adrp(1, 0x100, NAME), add(1, 1, NAME), 0xd63f0260)   # adrp x1; add x1; blr x19
    if got: put(0x10c, adrp(8, 0x10c, GOT), ldr(8, 8, GOT), 0xf9000100, 0xd65f03c0)   # str x0, [x8]; ret
    else: put(0x10c, adrp(8, 0x10c, SLOT), 0xf9000000 | (SLOT & 0xfff) // 8 << 10 | 8 << 5, 0xd65f03c0)
    a = GOT if got else SLOT
    if use == 'load': put(at, adrp(9, at, a), 0xaa0003f3, ldr(9, 9, a))
    if use == 'other page': put(at, adrp(9, at, a + 0x1000), ldr(9, 9, a))
    if use == 'after a return': put(at, adrp(9, at, a), 0xd65f03c0, ldr(9, 9, a))
    return bytes(img)


class DlssUse(unittest.TestCase):
    def test_used(self):
        for got in (True, False): self.assertTrue(uses_dlss(module('load', got)))
        self.assertTrue(uses_dlss(module('load', name=b'nvnDlssParametersSetJitterOffset')))

    def test_names_alone_say_nothing(self):   # every NVN loader has them
        for got in (True, False): self.assertFalse(uses_dlss(module(None, got)))
        self.assertFalse(uses_dlss(module('load', name=b'nvnCommandBufferDrawArrays')))

    def test_other_loads(self):
        self.assertFalse(uses_dlss(module('other page')))
        self.assertFalse(uses_dlss(module('after a return')))
        self.assertFalse(uses_dlss(module('load', at=0x180)))   # beside the loader: its own

    def test_empty(self): self.assertFalse(uses_dlss(b''))


if __name__ == '__main__': unittest.main()
