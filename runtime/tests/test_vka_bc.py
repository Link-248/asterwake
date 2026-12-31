"""The shader that decodes BC textures (vka_bc_block.h, which is C too) gives the same texels as third_party/bc_decoder, for random blocks of every format."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CODE = r"""
#include <cstddef>
#include "third_party/bc_decoder/bc_decoder.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
typedef unsigned int uint;
#pragma clang diagnostic ignored "-Wshift-op-parentheses"
#include "runtime/vulkan/vka_bc_block.h"
int main() {
    static const char *name[] = {"", "BC1", "BC1A", "BC2", "BC3", "BC4", "BC4S", "BC5", "BC5S", "BC6H", "BC6HS", "BC7"}; int bad = 0; srandom(7);
    for (uint kind = 2; kind < 12; kind++) for (int n = 0; n < 100000 && !bad; n++) {
        for (uint &w : B) w = (uint)random() << 16 ^ (uint)random();
        if (kind == 11 && n & 1) B[0] = B[0] & ~255u << (n >> 1 & 7) | 1u << (n >> 1 & 7), B[0] &= ~((1u << (n >> 1 & 7)) - 1u);   // every mode as often
        uint8_t want[128]; const uint8_t *src = (const uint8_t *)B; size_t size = kind < 5 || kind == 11 ? 64 : kind < 7 ? 16 : kind < 9 ? 32 : 128;
        memset(T, 0, sizeof T);
        switch (kind) {
        case 2: bcn::DecodeBc1(src, want, 0, 0, 4, 4); break; case 3: bcn::DecodeBc2(src, want, 0, 0, 4, 4); break; case 4: bcn::DecodeBc3(src, want, 0, 0, 4, 4); break;
        case 5: case 6: bcn::DecodeBc4(src, want, 0, 0, 4, 4, kind == 6); break; case 7: case 8: bcn::DecodeBc5(src, want, 0, 0, 4, 4, kind == 8); break;
        case 9: case 10: bcn::DecodeBc6(src, want, 0, 0, 4, 4, kind == 10); break; case 11: bcn::DecodeBc7(src, want, 0, 0, 4, 4);
        }
        decode(kind);
        if (memcmp(want, T, size)) { bad = 1; printf("%s differs: block %08x %08x %08x %08x\n", name[kind], B[0], B[1], B[2], B[3]); for (uint i = 0; i < size / 4; i++) printf("%08x %08x\n", T[i], ((uint *)want)[i]); }
    }
    B[0] = 0xffff0000u; B[1] = ~0u; decode(1); bad |= T[5] != 0xff000000u;   // without alpha the fourth colour is black
    return bad; }
"""


class BlockDecoder(unittest.TestCase):
    def test_same_texels_as_the_reference(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 't.cpp', Path(tmp) / 't'
            src.write_text(CODE)
            subprocess.run(['clang++', '-std=c++17', '-O1', '-fsanitize=undefined', '-fno-sanitize-recover=undefined', '-include', 'cstddef', f'-I{ROOT}',
                            '-o', str(exe), str(src), str(ROOT / 'third_party/bc_decoder/bc_decoder.cpp')], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
