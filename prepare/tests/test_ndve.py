"""The movie library's NDVE shader pack (ndve_shaders), without game data: programs laid out raw (control section, code area at +0x30 from it),
programs named only by the NDSR record table in the header, the pack let through the split's prefilter, and sections that are not programs left out."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from tools.parts import take

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import shader_blob, shader_key, shader_nintendo, shader_program, shader_split


def ctl(version, rel, n, group=(16, 2, 1), length=0xe0):
    c = bytearray(length)
    c[:4] = shader_key.CTL_MAGIC; c[4:8] = b'\xc9\0\0\0'
    struct.pack_into('<I', c, 8, version)
    struct.pack_into('<Q', c, 0x30, rel)
    struct.pack_into('<II', c, 0x40, n, n)
    c[0x56] = 5   # compute
    struct.pack_into('<3I', c, 0x58, *group)
    return c


def pack():
    """NDVE header with an NDSR table at +0x28 (one record among records of other sizes), a table-named program, two raw programs and a section without code"""
    d = bytearray(0x400)
    d[:4] = b'NDVE'; d[0x28:0x2c] = b'NDSR'
    t = 0x28
    code_t = bytes([0x19, 0x79]) + bytes(0x17e)   # 0x180 bytes, the table-named program's code area
    d[0x100:0x100 + len(code_t)] = code_t
    c_t = 0x300
    d[c_t:c_t + 0xe0] = ctl(0x11, 0, len(code_t))
    words = [0x0c000001, 0x104f00, c_t - t, 0xe0 << 4 | 6, 0x100 - t, len(code_t) // 16 << 8 | 7, 0x49]
    struct.pack_into(f'<{len(words)}I', d, 0x30, *words)
    for i in range(2):   # raw programs: section, then its code area 0x100 further on
        c = len(d); code = bytes([0x19, 0x79, i]) + bytes(0xfd)
        d += ctl(0x14, 0x100, len(code), group=(32, 1, 1)) + bytes(0x100 - 0xe0) + code
    d += ctl(0x11, 0, 0x40)   # no code area of its own
    return bytes(d)


class NdveTests(unittest.TestCase):
    def test_raw_and_table_programs(self):
        found = shader_nintendo.ndve_shaders(pack(), 'Movie/Ndve/x.dat')
        self.assertEqual(len(found), 3)
        self.assertEqual({st for _, st, _, _ in found}, {'cs'})
        self.assertEqual(sum('#NDVE#NDSR@' in w for w, _, _, _ in found), 1)
        for _, st, c, code in found:
            self.assertEqual(struct.unpack_from('<I', c, 0x44)[0], len(code))
            self.assertIsNone(shader_program.check('x', st, c, code))
        self.assertEqual(len({shader_program.skey(c, code) for _, _, c, code in found}), 3)

    def test_two_packs_and_networks(self):
        """Mario Kart 8 Deluxe's Switch 2 Edition: the Switch's pack, the Switch 2's, then the networks, whose sections have other versions"""
        def ndsr(tag):
            d = bytearray(0x600); d[:4] = b'NDSR'
            for i, (a, b) in enumerate(((0x600, 0xcb), (0x200, 0xe06), (0x300, 0x1007), (0x60c, 0x49), (0x400, 0xe06), (0x500, 0x1007))): struct.pack_into('<II', d, 0x14 + 8 * i, a, b)
            for i, c in enumerate((0x200, 0x400)): d[c:c + 0xe0] = ctl(0, 0xe0, 0x100); d[c + 0x100:c + 0x103] = bytes([0x19, tag, i])
            return bytes(d)
        nets = b''.join(bytes(ctl(0, n, 0x100, length=n)) + bytes([0x19, 0x79, n & 0xff]).ljust(0x100, b'\0') for n in (0x770, 0xf18))
        def movie(nx, sw2, version=0x0ff00005):
            return b'NDVE' + struct.pack('<5I', version, len(nx), len(sw2), len(nets), 2) + bytes(16) + nx + sw2 + nets
        d = movie(ndsr(1), ndsr(2)); found = []
        self.assertTrue(shader_blob.may_hold_shaders(d)); shader_blob.scan_blob(d, 'x', found)
        self.assertEqual(len({shader_program.skey(c, code) for _, _, c, code in found}), 6)
        self.assertTrue(all(st == 'cs' and not shader_program.check('x', st, c, code) for _, st, c, code in found))
        self.assertEqual({'#NDVE' in where for where, _, c, _ in found if len(c) == 0xe0}, {False})   # not left out on Android (film-networks.tsv)
        self.assertEqual(sum('#NDVE' in where for where, _, _, _ in found), 2)
        self.assertEqual([len(shader_nintendo.ndve_shaders(movie(ndsr(1), ndsr(2))[:-1], 'x')) < 6, len(shader_nintendo.ndve_shaders(movie(ndsr(1), b''), 'x')) < 4], [True, True])

    def test_rouleau_table_and_raw_programs(self):
        table = bytearray(0x40)
        table[:4] = b'NDSR'
        struct.pack_into('<4I', table, 0x10, 0x40, 0xe06, 0x120, 0x1007)
        table += ctl(0x11, 0, 0x100) + bytes([0x19, 0x79, 3]) + bytes(0xfd)
        def movie(length):
            return struct.pack('<4sHHI', b'ROUL', 1, 0, length) + table + pack()[0x400:]
        d = movie(len(table))
        self.assertTrue(shader_blob.may_hold_shaders(d))
        found = []
        shader_blob.scan_blob(d, 'Movie/x.dat', found)
        self.assertEqual(len({shader_program.skey(c, code) for _, _, c, code in found}), 3)
        self.assertTrue(all(st == 'cs' and not shader_program.check('x', st, c, code) for _, st, c, code in found))
        self.assertEqual(sum('#NDSR@' in w for w, _, _, _ in found), 1)
        for invalid in (d[:8], movie(0), movie(len(d)), d[:12] + b'xxxx' + d[16:]):
            found = []
            shader_blob.scan_blob(invalid, 'Movie/x.dat', found)
            self.assertEqual(found, [])

    def test_key_ignores_the_offset_word(self):
        """the host's key takes the first 0x48 bytes with +0x30 zeroed: a section's code offset does not change its key"""
        found = shader_nintendo.ndve_shaders(pack(), 'x')
        _, _, c, code = next(f for f in found if '#NDVE@' in f[0])
        moved = bytearray(c); struct.pack_into('<Q', moved, 0x30, 0x9999)
        self.assertEqual(shader_program.skey(c, code), shader_program.skey(bytes(moved), code))

    def test_not_a_pack(self):
        self.assertEqual(shader_nintendo.ndve_shaders(b'NDSR' + bytes(0x100), 'x'), [])

    def test_scan_blob_reads_it(self):
        found = []
        shader_blob.scan_blob(pack(), 'Movie/Ndve/x.dat', found)
        self.assertEqual(len(found), 3)

    def test_its_shaders_are_listed_for_the_replay(self):
        """film-networks.tsv, beside the library: the shaders of such a pack and no other's (vka_is_ndve_key leaves them out)"""
        found = []
        shader_blob.scan_blob(pack(), 'Movie/Ndve/x.dat', found)
        ctl_, code = ctl(0x14, 0x100, 0x100, group=(8, 8, 1)), bytes([0x19, 0x79, 9]) + bytes(0xfd)
        other = [('Shader/a.bnsh', 'cs', bytes(ctl_), code)]
        tables = shader_split.split_tables([(n, shader_program.last_entries(f), set(), {}) for n, f in (('film', found), ('scene', other))], [], [], [], 1, None, {}, None)
        with tempfile.TemporaryDirectory() as d:
            shader_split.write_outputs(tables, d, None, None, None, None)
            listed = (Path(d) / 'film-networks.tsv').read_text().split()
        self.assertEqual(sorted(listed), sorted(shader_program.skey(c, code) for _, _, c, code in found))

    def test_the_pixel_shaders_of_2d_layouts_are_listed(self):
        """layout-shaders.tsv, beside the library: the pixel shaders of layout archives and of the layout library's built-in set in main, no vertex shader and no other file's"""
        shaders = [('/UI/a.blarc.zs/bgsh/__ArchiveShader.bnsh#BNSH@0x0#var0', 'ps'), ('/UI/a.blarc.zs/bgsh/__ArchiveShader.bnsh#BNSH@0x0#var0', 'vs'), ('main#BNSH@0x3709000#var1', 'ps'),
                   ('/Layout/Shared.bfsha#BNSH@0x40#var2', 'ps'), ('/Model/hero.bfres#BNSH@0x40#var0', 'ps'), ('main+0x1200', 'ps')]
        found = [(where, st, bytes(ctl(0x14, 0x100, 0x100, group=(8, 8, 1))), bytes([0x19, 0x79, i]) + bytes(0xfd)) for i, (where, st) in enumerate(shaders)]
        tables = shader_split.split_tables([('files', shader_program.last_entries(found), set(), {})], [], [], [], 1, None, {}, None)
        with tempfile.TemporaryDirectory() as d:
            shader_split.write_outputs(tables, d, None, None, None, None)
            listed = (Path(d) / 'layout-shaders.tsv').read_text().split()
        self.assertEqual(sorted(listed), sorted(shader_program.skey(found[i][2], found[i][3]) for i in (0, 2, 3)))

    def test_a_library_without_the_list_leaves_the_known_shaders_out(self):
        """vka_is_ndve_key: the built-in keys only where film-networks.tsv is missing (a library of an older version), not where it is there and empty"""
        part = take('runtime/vulkan/vka_draw.c', 'g_ndve g_ndve_n NDVE_BEFORE_LIST ndve_load vka_is_ndve_key')
        code = """#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VLOGQ(level, ...) (fprintf(stderr, __VA_ARGS__), fputc('\\n', stderr))
static const char *g_lib;
static const char *vka_shader_lib_path(void) { return g_lib; }
""" + part + """
int main(int n, char **a) { g_lib = a[1]; for (int i = 2; i < n; i++) printf("%d", vka_is_ndve_key(strtoull(a[i], NULL, 16))); return 0; }
"""
        known, listed, scene = 'c2fc2ddd604c25e7', '1111111111111111', '2222222222222222'
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / 't.c').write_text(code)
            subprocess.run(['cc', '-Wall', '-Werror', '-o', d / 't', d / 't.c', '-lpthread'], check=True)
            for text, want in ((None, '100'), (listed + '\n', '010'), ('', '000')):
                if text is not None: (d / 'film-networks.tsv').write_text(text)
                r = subprocess.run([d / 't', d / 'dmsh_vk.lib', known, listed, scene], capture_output=True, text=True, check=True)
                self.assertEqual(r.stdout, want, (text, r.stderr))


if __name__ == '__main__':
    unittest.main()
