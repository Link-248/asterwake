"""A pack's shader libraries: shader_library.py's reading and entry hash, and which library the host and the launcher play (ShaderLibs.java on the JVM with
app/src/jvmtest's ShaderLibsJvmTest). The libraries here are small ones written with the header layout of dmsh_abi_vk.h. No game files; the JVM part is skipped
without a JDK."""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
sys.path[:0] = [str(REPO), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
import shader_library as delta   # noqa: E402
import versions   # noqa: E402
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

try: from compression import zstd
except ImportError:
    try: from backports import zstd   # pyright: ignore[reportMissingImports]
    except ImportError: zstd = None

SRC = launcher_src.APP / 'main/java/dev/nxnative/android/ShaderLibs.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/ShaderLibsJvmTest.java'
VK = delta.VK
GAME = '040074A01BF12000'


def spirv(n, seed):   # a SPIR-V-looking module of n words
    return struct.pack('<5I', 0x07230203, 0x00010300, 0, 8, 0) + bytes((seed * 7 + i) & 0xff for i in range(4 * n - 20))


def entry(key, stage=4, nmods=1, nb=1, c1=b'', m0=0, b0=0, c1_off=0):
    return delta.ENTRY.pack(int(key, 16), 0, stage, nmods, 0x40, m0, b0, nb, 0, 1, 1, 1, 1, 0, 0, c1_off, len(c1), 0)


def bind(n): return struct.pack('<BBHBBHhHBBhHHI', 1, 6, 4 * 64 + n, 0, 0, 1, n, 0, 0, 0, -1, 0xFFFF, 0, 0)


def write_lib(path, version, game=GAME, abi='', shaders=(), codec=1, inputs='5dd843bed8d1'):
    """A library with shaders [(key, [SPIR-V modules], c1)], as write_library lays it out (entries sorted, then bindings, modules, the blob 16-aligned)"""
    entries, binds, mods, blob = bytearray(), bytearray(), bytearray(), bytearray()
    nb = nm = 0
    def put(b):
        nonlocal blob
        blob += b'\0' * (-len(blob) % 16); o = len(blob); blob += b; return o
    for key, ms, c1 in sorted(shaders):
        c1o = put(c1) if c1 else 0; m0, b0 = nm, nb
        for v, s in enumerate(ms):
            st = zstd.compress(s) if codec == 1 else s
            mods += delta.MOD.pack(put(st), len(s), len(st), v, codec, 0); nm += 1
        binds += bind(0); nb += 1
        entries += entry(key, nmods=len(ms), c1=c1, m0=m0, b0=b0, c1_off=c1o)
    eo = 128; bo = eo + len(entries); mo = bo + len(binds); blo = (mo + len(mods) + 15) // 16 * 16
    pad = lambda s: s.encode().ljust(16, b'\0')
    head = delta.HEAD.pack(VK['LIB_MAGIC'], VK['LIB_VERSION'], bytes(16), pad(version), pad(game), pad(inputs), len(shaders), eo, nb, bo, nm, mo,
                           blo, len(blob), 64, 64, abi.encode().ljust(12, b'\0'))
    data = head + entries + binds + mods
    data += b'\0' * (blo - len(data)) + blob
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(data)


@unittest.skipIf(zstd is None, 'no zstd in this Python')
class EntryHash(unittest.TestCase):
    def setUp(self): self.tmp = Path(tempfile.mkdtemp(prefix='vkdelta_'))
    def tearDown(self): shutil.rmtree(self.tmp, ignore_errors=True)

    def test_hash_ignores_positions_codec_and_header(self):
        a, b = spirv(40, 1), spirv(60, 2)
        sh = [('00000000000000aa', [a], b'\x01' * 16), ('00000000000000bb', [b, spirv(60, 3)], b'')]
        write_lib(self.tmp / 'A.lib', '111111111111', shaders=sh)
        write_lib(self.tmp / 'B.lib', '222222222222', abi='0123456789ab', shaders=sh[::-1] + [('0000000000000001', [spirv(10, 9)], b'\x02' * 8)], codec=0)   # another order of the blob, raw
        _, ha = delta.library_hashes(str(self.tmp / 'A.lib'), zstd)
        L, hb = delta.library_hashes(str(self.tmp / 'B.lib'), zstd)
        self.assertEqual((L.version, L.game, L.abi), ('222222222222', GAME, '0123456789ab'))
        self.assertEqual(ha['00000000000000aa'], hb['00000000000000aa'])
        self.assertEqual(ha['00000000000000bb'], hb['00000000000000bb'])
        self.assertEqual(delta.Library(str(self.tmp / 'A.lib')).abi, '', 'a library made before the field has no ABI')

    def test_damaged_module_is_a_value_error(self):
        """A damaged module in an older library makes that entry one to translate, never a stop: a frame zstd refuses is a ValueError (ZstdError is none), and one it
        decodes anyway (the frames carry no checksum) gives other SPIR-V, so another hash"""
        write_lib(self.tmp / 'A.lib', '111111111111', shaders=[('00000000000000aa', [spirv(400, 1)], b'')])
        L = delta.Library(str(self.tmp / 'A.lib')); good = L.hash_of(0, zstd)[1]
        off, size, stored, *_ = delta.MOD.unpack_from(L.m, L.mo); L.close()
        outcomes = set()
        for at in range(stored):
            d = bytearray((self.tmp / 'A.lib').read_bytes()) if at == 0 else d
            d0 = bytes(d); d[L.blob_off + off + at] ^= 0x5a; (self.tmp / 'B.lib').write_bytes(bytes(d)); d = bytearray(d0)
            L2 = delta.Library(str(self.tmp / 'B.lib'))
            try: outcomes.add('other hash' if L2.hash_of(0, zstd)[1] != good else 'SAME')
            except ValueError: outcomes.add('refused')
            finally: L2.close()
        self.assertNotIn('SAME', outcomes)
        self.assertIn('refused', outcomes)

    def test_hash_sees_every_part(self):
        e, bd, c1, m = entry('00000000000000aa'), bind(0), b'\x01' * 16, [(0, spirv(40, 1))]
        h = delta.entry_hash(e, bd, c1, m)
        self.assertEqual(h, delta.entry_hash(entry('00000000000000aa', m0=7, b0=9, c1_off=48), bd, c1, m), 'positions in the file are not part of an entry')
        for other in (delta.entry_hash(entry('00000000000000aa', stage=0), bd, c1, m), delta.entry_hash(e, bind(1), c1, m), delta.entry_hash(e, bd, b'\x02' * 16, m),
                      delta.entry_hash(e, bd, c1, [(1, m[0][1])]), delta.entry_hash(e, bd, c1, [(0, spirv(40, 2))]), delta.entry_hash(e, bd, c1, m + [(1, spirv(8, 1))])):
            self.assertNotEqual(h, other)

    def test_high_offset_bits(self):
        """Offsets past 4 GiB (a blob as Pokemon Pokopia's, 9.8 GB) keep their high bits in the module's off_hi and the entry's c1_off_hi: read as part of the offset
        (here they point past this small blob, so the entry is refused), and not part of the hash, as the low bits are not"""
        write_lib(self.tmp / 'A.lib', '111111111111', shaders=[('00000000000000aa', [spirv(40, 1)], b'\x01' * 16)])
        L = delta.Library(str(self.tmp / 'A.lib')); L.entry(0); mo, eo = L.mo, L.eo; L.close()
        for at in (mo + 14, eo + 56):   # off_hi, c1_off_hi
            d = bytearray((self.tmp / 'A.lib').read_bytes()); struct.pack_into('<H', d, at, 1); (self.tmp / 'B.lib').write_bytes(bytes(d))
            L2 = delta.Library(str(self.tmp / 'B.lib'))
            with self.assertRaises(ValueError): L2.entry(0)
            L2.close()
        self.assertEqual(delta.mod_off(0x10, 2), 0x200000010)
        e = bytearray(entry('00000000000000aa', c1_off=0x20)); struct.pack_into('<I', e, 56, 3)
        self.assertEqual(delta.c1_off(e), 0x300000020)
        self.assertEqual(delta.entry_hash(bytes(e), bind(0), b'', []), delta.entry_hash(entry('00000000000000aa'), bind(0), b'', []), 'c1_off_hi is a position in the file')


@unittest.skipIf(zstd is None, 'no zstd in this Python')
class FindEntry(unittest.TestCase):
    def test_newest_whole_entry(self):
        """Two older libraries: a key comes from the newest one that has it with the wanted hash; a damaged entry is passed over for an older one"""
        A, B = '00000000000000aa', '00000000000000bb'
        a, b = [spirv(20, 1)], [spirv(21, 2)]
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            write_lib(d / 'v1.lib', '111111111111', shaders=[(A, a, b''), (B, b, b'')])
            write_lib(d / 'v2.lib', '111111111112', shaders=[(A, [spirv(9, 9)], b''), (B, b, b'')])
            _, want = delta.library_hashes(str(d / 'v1.lib'), zstd)
            libs = [delta.Library(str(d / f)) for f in ('v2.lib', 'v1.lib')]
            self.assertEqual([delta.find_entry(k, want[k], libs, zstd)[0].version for k in (A, B)], ['111111111111', '111111111112'])
            self.assertIsNone(delta.find_entry(A, '0' * 16, libs, zstd)[0])
            blob, off = libs[0].blob_off, delta.MOD.unpack_from(libs[0].m, libs[0].mo + delta.MOD.size)[0]
            for L in libs: L.close()
            data = bytearray((d / 'v2.lib').read_bytes()); data[blob + off:blob + off + 8] = b'\xff' * 8; (d / 'v2.lib').write_bytes(data)
            libs = [delta.Library(str(d / f)) for f in ('v2.lib', 'v1.lib')]
            self.assertEqual(delta.find_entry(B, want[B], libs, zstd)[0].version, '111111111111')
            for L in libs: L.close()


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
@unittest.skipIf(zstd is None, 'no zstd in this Python')
class Launcher(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='shlibs_'))
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', str(cls.tmp / 'classes'), str(SRC), str(SRC.with_name('Pace.java')), str(SRC.with_name('ShaderFailures.java')), str(WORDS), str(TEST)], check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *a):
        r = subprocess.run(['java', '-Dstdout.encoding=UTF-8', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.ShaderLibsJvmTest', *map(str, a)],
                           capture_output=True, text=True, encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.rstrip('\n').split(' ', 1)[1]

    def test_failures_are_grouped_by_reason_without_paths(self):
        """What a report says about shaders that were not converted: one line a reason, the most frequent first, nothing of the phone's files in it"""
        rows = [('00000000000000a%d' % i, 'cs', 'translation failed', f'Unknown opcode 0x{i}f at 0x{i}00 (/data/user/0/app/cache/b_{i}/job.json)') for i in range(3)]
        rows.append(('00000000000000b0', 'ps', 'spirv-val failed', 'line 12: %45 is no pointer'))
        path = self.tmp / 'failed.tsv'; path.write_text(''.join('\t'.join(r) + '\n' for r in rows))
        self.assertEqual(self.java('failures', path).split('\n'),
                         ['3 cs, translation failed: Unknown opcode # at # (<path>) (e.g. 00000000000000a0)', '1 ps, spirv-val failed: line #: # is no pointer (e.g. 00000000000000b0)'])
        self.assertEqual(self.java('failures', self.tmp / 'none.tsv'), '')

    def test_failures_keep_the_refused_opcode(self):
        from vk_publish import failure_reason
        rows = []
        for i, op in enumerate(('instruction 777', 'instruction 777', 'instruction 776', '593', 'f9b')):
            why = f'Ampere {op} at 0x{i}0 ({i + 10:032x})'
            self.assertEqual(failure_reason(why), f'Ampere {op} at # (#)')
            rows.append(f'{i:016x}\tcs\ttranslation failed\t{why}\n')
        path = self.tmp / 'opcodes.tsv'
        path.write_text(''.join(rows))
        self.assertEqual(self.java('failures', path).splitlines(), [
            '2 cs, translation failed: Ampere instruction 777 at # (#) (e.g. 0000000000000000)',
            '1 cs, translation failed: Ampere instruction 776 at # (#) (e.g. 0000000000000002)',
            '1 cs, translation failed: Ampere 593 at # (#) (e.g. 0000000000000003)',
            '1 cs, translation failed: Ampere f9b at # (#) (e.g. 0000000000000004)'])

    def test_card_updating_text(self):
        # the game card's state while the background shader update runs (MainActivity.updateTick)
        self.assertEqual(self.java('updating', 1234, 22852, 'about 12 min left', 0), 'You can play now \u00b7 Converting graphics 1,234 / 22,852 \u00b7 about 12 min left')
        self.assertEqual(self.java('updating', 1234, 22852, '-', 0), 'You can play now \u00b7 Converting graphics 1,234 / 22,852')
        self.assertEqual(self.java('updating', 0, 0, '-', 0), 'You can play now \u00b7 Converting graphics')                      # no count from the job yet
        self.assertEqual(self.java('updating', 500, 400, '-', 0), 'You can play now \u00b7 Converting graphics 400 / 400')         # never more than the total
        self.assertEqual(self.java('updating', 1234, 22852, 'about 12 min left', 1), 'You can play now \u00b7 shader update paused 1,234 / 22,852')

    def test_header_as_python_reads_it(self):
        p = self.tmp / 'h/v-222222222222/dmsh_vk.lib'
        write_lib(p, '222222222222', abi='0123456789ab', shaders=[('00000000000000aa', [spirv(10, 1)], b'')])
        L = delta.Library(str(p))
        self.assertEqual(self.java('header', p), '\t'.join([L.version, L.game, L.inputs, L.abi]))
        write_lib(p, '222222222222', shaders=[])
        self.assertEqual(self.java('header', p).split('\t')[3], '')
        p.write_bytes(b'not a library' * 20)
        self.assertEqual(self.java('header', p), 'null')

    def test_generated_scan_must_match_the_host_choice(self):
        pack = self.tmp / 'scanned'
        cur, abi, inputs = '333333333333', 'abcdef123456', '0123456789ab'
        path = pack / 'shaders/v-111111111111/dmsh_vk.lib'
        write_lib(path, '111111111111', abi=abi, inputs=inputs, shaders=[('00000000000000aa', [spirv(20, 1)], b'')])
        def scan(game=GAME, expected=abi, digest=inputs, count=1):
            return self.java('scan', pack, game, cur, expected, digest, count)
        self.assertEqual(scan(), 'v-111111111111')
        for other in (scan(game='0100000000000000'), scan(expected=cur), scan(digest=cur), scan(count=2), scan(count=0)):
            self.assertEqual(other, 'none')
        lost = path.with_name('failed.tsv')   # one shader did not build and is on record: the library is whole but for it
        lost.write_text('00000000000000bb\tps\ttranslation failed\tunknown instruction\n')
        self.assertEqual((scan(count=2), scan(count=1), scan(count=3)), ('v-111111111111', 'none', 'none'))
        lost.unlink()
        mark = path.with_name('sampled-keep.json')
        mark.write_text('{}')
        self.assertEqual(scan(), 'none')
        mark.unlink()
        path.write_bytes(path.read_bytes()[:-1])
        self.assertEqual(scan(), 'none')

    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_library_choice_within_a_second(self):
        """A generated scan must check the exact library that lib_load will map on the next launch."""
        vk = REPO / 'runtime/vulkan'
        code = (vk / 'vka_shader.c').read_text()
        begin = code.index('static int library_newer(')
        end = code.index('        if (*best && vka_shlib_open')
        probe = self.tmp / 'choice.c'
        exe = self.tmp / 'choice'
        probe.write_text(r'''
#include "vulkan/vka_shlib.h"
#include "versions.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
static vka_shlib g_lib;
static int g_lib_state;
static const char *root;
#define dm_module_dir() root
#define layer_root() NULL
#define DM_GAME_ID "''' + GAME + r'''"
#define VLOGQ(...) ((void)0)
''' + code[begin:end] + r'''
        puts(best);
        return *best != 0;
    }
    return 0;
}
int main(int argc, char **argv) {
    root = argv[1];
    return !lib_load();
}
''')
        dead = '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'
        subprocess.run(['cc', '-std=gnu11', '-ffunction-sections', dead, '-pthread', *INCLUDES, '-I', vk, probe, vk / 'vka_shlib.c', '-o', exe], check=True)
        pack = self.tmp / 'same-second'
        cur, abi, digest = '333333333333', versions.LIBRARY, '0123456789ab'
        shaders = [('00000000000000aa', [spirv(20, 1)], b'')]
        def library(v): return pack / 'shaders' / ('v-' + v) / 'dmsh_vk.lib'
        def put(v, ms, inputs=digest, fmt=abi):
            f = library(v)
            write_lib(f, v, abi=fmt, inputs=inputs, shaders=shaders)
            ns = 1700000000000000000 + ms * 1000000
            os.utime(f, ns=(ns, ns))
        def host():
            env = {k: v for k, v in os.environ.items() if k != 'DM_VK_SHLIB'}
            chosen = subprocess.check_output([exe, pack], env=env, text=True).strip()
            return Path(chosen).parent.name
        def check(v, approved):
            self.assertEqual(host(), 'v-' + v)
            self.assertEqual(self.java('scan', pack, GAME, cur, abi, digest, 1), 'v-' + v if approved else 'none')
        a, b = '111111111111', '222222222222'
        put(a, 100)
        put(b, 100)
        put(b, 800, cur)
        check(b, False)
        put(a, 900)
        check(b, False)
        put(a, 1000)
        check(a, True)
        put(a, 500)
        put(b, 500, cur)
        check(b, False)
        put(a, 1700, fmt='4e5aa1485a71')
        check(b, False)

    def test_playable(self):
        pack = self.tmp / 'pack'; abi = versions.LIBRARY; cur = '76b097613f15'
        sh = [('00000000000000aa', [spirv(10, 1)], b'')]
        write_lib(pack / 'shaders/v-111111111111/dmsh_vk.lib', '111111111111', abi=abi, shaders=sh)
        self.assertEqual(self.java('playable', pack, GAME, cur, abi), 'v-111111111111')
        time.sleep(0.02); os.utime(pack / 'shaders/v-111111111111/dmsh_vk.lib', (time.time() - 100, time.time() - 100))
        write_lib(pack / 'shaders/v-222222222222/dmsh_vk.lib', '222222222222', abi=abi, shaders=sh)
        write_lib(pack / 'shaders/v-333333333333/dmsh_vk.lib', '333333333333', abi='0123456789ab', shaders=sh)   # another ABI
        write_lib(pack / 'shaders/v-444444444444/dmsh_vk.lib', '444444444444', shaders=sh)                         # made before the field
        write_lib(pack / 'shaders/v-555555555555/dmsh_vk.lib', '555555555555', game='0100000000001000', abi=abi, shaders=sh)   # another game
        self.assertEqual(self.java('playable', pack, GAME, cur, abi), 'v-222222222222', 'the newest of this game with this ABI')
        self.assertEqual(self.java('playable', pack, GAME, '222222222222', abi), 'v-111111111111', 'never the current version (that is the usual check)')
        self.assertEqual(self.java('playable', pack, GAME, cur, 'unknown'), 'none', 'an APK built without the ABI plays its own version only')
        self.assertEqual(self.java('playable', self.tmp / 'nothing', GAME, cur, abi), 'none')

    def test_sample_candidate(self):
        """A sampled keep may take over an older library exactly when the update would be optional (same ABI and inputs, the layer covers the game) and no sample for this version
        concluded about that library yet; DM_SHADER_SAMPLE=0 turns it off; the result file's verdict is read back"""
        pack = self.tmp / 'pack_sample'; abi = versions.LIBRARY; cur = '76b097613f15'; inp = '5dd843bed8d1'
        write_lib(pack / 'shaders/v-222222222222/dmsh_vk.lib', '222222222222', abi=abi, shaders=[('00000000000000aa', [spirv(20, 1)], b'')], inputs=inp)
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, inp), 'v-222222222222', 'on by default')
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, inp, 'DM_SHADER_SAMPLE=300'), 'v-222222222222')
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, inp, 'DM_SHADER_SAMPLE=0'), 'none')
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, inp, 'DM_SHADER_SAMPLE=25\nDM_VK_LAYER=1'), 'v-222222222222')
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, inp, 'DM_VK_LAYER=0'), 'none', 'no layer: nothing would verify what is played')
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, 'bbbbbbbbbbbb'), 'none', 'other inputs')
        self.assertEqual(self.java('samplecand', pack, '0100000000001000', cur, abi, inp), 'none', 'another game\'s library')
        self.assertEqual((self.java('samplesize'), self.java('samplesize', 'DM_SHADER_SAMPLE=25'), self.java('samplesize', 'X=1;DM_SHADER_SAMPLE=0')), ('300', '25', '0'))
        self.assertEqual((self.java('samplefirst'), self.java('samplefirst', 'DM_SHADER_SAMPLE_FIRST=50'), self.java('samplesize', 'DM_SHADER_SAMPLE_FIRST=50'),
                          self.java('samplefirst', 'DM_SHADER_SAMPLE=25')), ('200', '50', '300', '200'))
        self.assertEqual(self.java('sampleresult', pack, cur), 'none')
        (pack / f'shaders/.sample-{cur}.json').write_text('{"accepted": false, "old": "222222222222", "version": "%s"}\n' % cur)
        self.assertEqual(self.java('sampleresult', pack, cur), 'declined 222222222222')
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, inp, 'DM_SHADER_SAMPLE=300'), 'none', 'a library a sample declined is not asked about again')
        write_lib(pack / 'shaders/v-333333333333/dmsh_vk.lib', '333333333333', abi=abi, shaders=[('00000000000000aa', [spirv(20, 1)], b'')], inputs=inp)
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, inp, 'DM_SHADER_SAMPLE=300'), 'v-333333333333', 'another older library is a new question')
        (pack / f'shaders/.sample-{cur}.json').write_text('{"accepted": true, "old": "333333333333"}\n')
        self.assertEqual(self.java('sampleresult', pack, cur), 'accepted 333333333333')
        write_lib(pack / f'shaders/v-{cur}/dmsh_vk.lib', cur, abi=abi, shaders=[], inputs=inp)
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, inp), 'none', 'this version\'s library is there')

    def test_optional_update(self):
        """An older library makes the update optional only when the host plays it as it was made (this APK's own ABI, not an older ABI's), from the profile's own inputs, and
        the shader layer covers what it lacks (a Switch title, DM_VK_LAYER not 0 in the player's lines)"""
        pack = self.tmp / 'pack_optional'; abi = versions.LIBRARY; cur = '76b097613f15'; inp = '5dd843bed8d1'
        sh = [('00000000000000aa', [spirv(10, 1)], b'')]
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, inp), 'none', 'no library at all: required')
        write_lib(pack / 'shaders/v-333333333333/dmsh_vk.lib', '333333333333', abi='0123456789ab', shaders=sh)   # another ABI
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, inp), 'none', 'another ABI: required')
        write_lib(pack / 'shaders/v-111111111111/dmsh_vk.lib', '111111111111', abi=abi, shaders=sh, inputs='aaaaaaaaaaaa')
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, inp), 'none', 'the same ABI from other shader tables: required')
        write_lib(pack / 'shaders/v-222222222222/dmsh_vk.lib', '222222222222', abi=abi, shaders=sh)
        os.utime(pack / 'shaders/v-222222222222/dmsh_vk.lib', (time.time() + 100, time.time() + 100))
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, inp), 'v-222222222222', 'the same ABI and inputs: optional (the library the host takes)')
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, inp, 'DM_FOO=1\nDM_VK_LAYER=1'), 'v-222222222222')
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, inp, 'DM_FOO=1\nDM_VK_LAYER=0'), 'none', 'the player switched the layer off: required')
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, inp, 'DM_VK_LAYER=00'), 'v-222222222222', 'only the value 0 switches it off')
        self.assertEqual(self.java('optional', pack, '0100000000001000', cur, abi, inp), 'none', 'another game\'s library')
        os.utime(pack / 'shaders/v-111111111111/dmsh_vk.lib', (time.time() + 200, time.time() + 200))
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, inp), 'none', 'the host takes the newest library of its ABI: this one has other tables')
        self.assertEqual(self.java('optional', pack, GAME, cur, 'unknown', inp), 'none')
        self.assertEqual(self.java('optional', pack, GAME, cur, abi, 'bbbbbbbbbbbb'), 'none', 'the profile has other inputs than the library')

    def test_on_demand(self):
        """A pack with no library this app can play on starts anyway when the shader layer covers the game (the launcher's "Ready"): no library at
        all, or only one of an ABI the host cannot play; an older library the host plays, one from before the ABI field, this version's own library and a layer
        switched off keep their usual states"""
        pack = self.tmp / 'pack_ondemand'; abi = versions.LIBRARY; cur = '76b097613f15'
        sh = [('00000000000000aa', [spirv(10, 1)], b'')]
        self.assertEqual(self.java('ondemand', pack, GAME, cur, abi), 'true', 'no library at all')
        write_lib(pack / 'shaders/v-333333333333/dmsh_vk.lib', '333333333333', abi='0123456789ab', shaders=sh)   # another ABI
        self.assertEqual(self.java('ondemand', pack, GAME, cur, abi), 'true', 'only a library of an ABI the host cannot play')
        self.assertEqual(self.java('ondemand', pack, GAME, cur, abi, 'DM_VK_LAYER=0'), 'false', 'layer switched off: Shaders needed')
        self.assertEqual(self.java('ondemand', pack, '0100000000001000', cur, abi), 'true', 'the layer covers a Maxwell title')
        write_lib(pack / 'shaders/v-222222222222/dmsh_vk.lib', '222222222222', abi=abi, shaders=sh)
        self.assertEqual(self.java('ondemand', pack, GAME, cur, abi), 'false', 'an older library of this ABI plays (the optional update)')
        shutil.rmtree(pack / 'shaders/v-222222222222'); shutil.rmtree(pack / 'shaders/v-333333333333')
        write_lib(pack / f'shaders/v-{cur}/dmsh_vk.lib', cur, abi=abi, shaders=sh, inputs='aaaaaaaaaaaa')
        self.assertEqual(self.java('ondemand', pack, GAME, cur, abi), 'false', 'this version\'s library (even of other tables) is the one the host loads')

    def test_layer_covers(self):
        self.assertEqual(self.java('layer', GAME), 'true')
        self.assertEqual(self.java('layer', '0100000000010000'), 'true', 'the host captures Maxwell controls')
        self.assertEqual(self.java('layer', '0100000000010000', 'DM_VK_LAYER=0'), 'false')
        self.assertEqual(self.java('layer', '0200000000010000'), 'false')
        self.assertEqual(self.java('layer', '01'), 'false')
        self.assertEqual(self.java('layer', GAME, 'DM_VK_LAYER = 0'), 'false')
        self.assertEqual(self.java('layer', GAME, 'DM_VK_LAYER=0;DM_X=1'), 'false')
        self.assertEqual(self.java('layer', GAME, 'XDM_VK_LAYER=0'), 'true')

    # Job.java's apk(), apkChanged(), keptLibrarySettles() and settleKeptChain() run as written, over ShaderLibs and a minimal stand-in for org.json and BuildConfig
    JOB_FIXTURE = r'''
package dev.nxnative.android;
import java.io.File;
import java.util.HashMap;
class JSONException extends Exception { private static final long serialVersionUID = 1; }
class JSONObject {
    final HashMap<String, Object> m = new HashMap<>();
    JSONObject put(String k, Object v) throws JSONException { m.put(k, v); return this; }
    void remove(String k) { m.remove(k); }
    boolean has(String k) { return m.containsKey(k); }
    JSONObject getJSONObject(String k) { return (JSONObject) m.get(k); }
    JSONObject optJSONObject(String k) { Object v = m.get(k); return v instanceof JSONObject ? (JSONObject) v : null; }
    String optString(String k) { Object v = m.get(k); return v == null ? "" : v.toString(); }
    boolean optBoolean(String k) { return Boolean.TRUE.equals(m.get(k)); }
    boolean optBoolean(String k, boolean fallback) { return has(k) ? optBoolean(k) : fallback; }
}
class BuildConfig { static String NX_PACK_ENGINE = "real", NX_DMSH_VK_CHAIN = "a0229957fa6d"; static int VERSION_CODE = 45; }
public class JobKeptFixture {
    static final String[] STEPS = {"identify", "rewrite", "split", "shaders", "pack"};
    static final int REWRITE = 1, SHADERS = 3, FIRST_CHAIN_STEP = SHADERS;
    JSONObject o = new JSONObject(); File pack; long created; boolean published;
    static class Outputs { static boolean complete(File split) { return false; } }
    File dir() { return pack; }
    String state() { return "paused"; }
    void resetProgress() {}
    boolean codeOnly() { return o.optBoolean("code_only"); }
    JSONObject step(String s) { return o.getJSONObject("steps").getJSONObject(s); }
    String stepState(String s) { return step(s).optString("state"); }
    void stepState(String s, String v) { step(s).m.put("state", v); }
    long created() { return created; }
    boolean publishedPack() { return published; }
    File pack() { return pack; }
    String titleId() { return "040074A01BF12000"; }
METHODS
    public static void main(String[] a) throws Exception {
        JobKeptFixture j = new JobKeptFixture(); j.pack = new File(a[0]);
        j.o.put("apk", apk().put("dmsh_vk_chain", a[1]).put("engine", a[2]));
        j.o.put("steps", new JSONObject());
        for (String s : STEPS) j.o.getJSONObject("steps").put(s, new JSONObject().put("state", "done"));
        for (int i = Integer.parseInt(a[3]); i >= 0 && i < STEPS.length; i++) j.stepState(STEPS[i], "pending");
        if (a.length > 4) {   // a job reset for the chain: created at a[4], its pack complete as Play judges it when a[5] is 1
            j.created = Long.parseLong(a[4]); j.published = a[5].equals("1");
            if (a.length > 6) {
                if (a[6].equals("generated_build") || a[6].equals("search")) j.o.put("generated_build", "scan");
                else j.o.put("adopted", j.pack.getPath());
                if (a[6].equals("retry")) {
                    j.retryRewrite(true);
                    j.stepState("rewrite", "done");
                } else if (a[6].equals("search")) {
                    j.codeOnly(true); j.needsSearch();   // a code update whose library does not fit: the search and the shaders run again
                    if (j.codeOnly()) throw new AssertionError("still a code update");
                } else if (a[6].startsWith("redo_")) {
                    j.o.put(a[6], true);
                    j.stepState("shaders", "done");
                }
                if (a[6].equals("code")) j.codeOnly(true);
                if (j.apkChanged()) j.resetChainSteps();
            }
            boolean ends = j.keptLibraryEndsReset();
            if (ends) j.endWithKeptLibrary();
            System.out.println(ends + " " + j.next());
            return;
        }
        boolean before = j.apkChanged(); String old = j.settleKeptChain();
        System.out.println(before + " " + old + " " + j.apkChanged() + " " + (j.o.optString("kept_from").isEmpty() ? "-" : j.o.optString("kept_from")));
    }
}
'''

    def test_kept_library_settles_the_job(self):
        """A finished Prepare job made under an older Vulkan chain, in a pack whose library a sample kept for this version, is settled by that library (it records this
        APK and no longer counts as changed, so PackService does not translate its shaders again); without the kept marker, with the result declined, with another engine, or with steps still to run, it still counts as changed. A shader-only reset ends from its complete pack (Job.keptLibraryEndsReset). A required scan or
        pack still runs, even if the job was paused after recording this APK."""
        job = (launcher_src.APP / 'ondevice/java/dev/nxnative/android/Job.java').read_text()
        methods = job[job.index("    /** What this APK's outputs depend on"):job.index('    synchronized void save()')]
        methods += job[job.index('    synchronized boolean redoesCode('):job.index('    /** The folder of shader libraries')]
        methods += job[job.index('    synchronized int next()'):job.index('    /** The game brings its own shaders')]
        methods += '\n'.join(line for line in job.splitlines() if 'synchronized String buildKey()' in line or 'synchronized boolean redoesPairs()' in line)
        service = (launcher_src.APP / 'ondevice/java/dev/nxnative/android/PackService.java').read_text()
        start = service[service.index('    @Override public int onStartCommand'):service.index('    private int restartMode()')]
        self.assertLess(start.index('settleKept(j)'), start.index('boolean go ='), 'settled before go, the GPU recheck and work() look at apkChanged')
        self.assertIn('j.settleKeptChain()', service)
        cls = self.tmp / 'jobkept'
        src = cls / 'JobKeptFixture.java'; cls.mkdir(exist_ok=True)
        src.write_text(self.JOB_FIXTURE.replace('METHODS', methods))
        r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-cp', str(self.tmp / 'classes'), '-d', str(cls), str(src)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        def run(pack, vk='5059bb97119b', chain='real', nxt=-1, *reset):
            r = subprocess.run(['java', '-cp', f'{self.tmp / "classes"}{os.pathsep}{cls}', 'dev.nxnative.android.JobKeptFixture', str(pack), vk, chain, str(nxt), *map(str, reset)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return r.stdout.strip()
        cur, abi, chain = 'a0229957fa6d', '4fbeb79f5ab7', 'real'
        sh = [('00000000000000aa', [spirv(10, 1)], b'')]
        pack = self.tmp / 'kept-job'
        write_lib(pack / 'shaders/v-5059bb97119b/dmsh_vk.lib', '5059bb97119b', abi=abi, shaders=sh)
        self.assertEqual(run(pack), 'true null true -', 'no library of this version: translate')
        self.assertEqual(self.java('samplecand', pack, GAME, cur, abi, '5dd843bed8d1'), 'v-5059bb97119b')
        (pack / 'shaders/v-5059bb97119b').rename(pack / f'shaders/v-{cur}')
        write_lib(pack / f'shaders/v-{cur}/dmsh_vk.lib', cur, abi=abi, shaders=sh)
        (pack / f'shaders/v-{cur}/sampled-keep.json').write_text('{"kind": "sampled-keep"}')
        (pack / f'shaders/.sample-{cur}.json').write_text('{"accepted": true, "old": "5059bb97119b"}')
        self.assertEqual(run(pack), 'true 5059bb97119b false 5059bb97119b', 'the kept library settles the shader step')
        self.assertEqual(run(pack, vk=cur), 'false null false -', 'a job of this chain is not touched')
        self.assertEqual(run(pack, chain='111111111111'), 'true null true -', 'another engine: not settled')
        self.assertEqual(run(pack, nxt=3), 'true null true -', 'a job still in its steps: not settled')
        # a job an earlier APK already reset for the chain (apk this APK's, split on pending), created before the keep: ended from its complete pack, nothing translated
        kept_at = int((pack / f'shaders/v-{cur}/sampled-keep.json').stat().st_mtime * 1000)
        (pack / 'pack.tsv').touch()
        self.assertEqual(run(pack, cur, chain, 2, kept_at - 60000, 1), 'true -1', 'reset job, complete pack, kept library: the remaining steps are done')
        self.assertEqual(run(pack, cur, chain, 3, kept_at - 60000, 1), 'true -1', 'stopped in its shader step: the same')
        os.utime(pack / 'pack.tsv', (kept_at / 1000 - 120,) * 2)
        self.assertEqual(run(pack, cur, chain, 2, kept_at - 60000, 1), 'false 2', 'a full Prepare has not yet replaced the older pack')
        old = '5059bb97119b'
        self.assertEqual(run(pack, old, chain, 2, kept_at - 60000, 1, 'adopted'), 'true -1', 'a shader update alone can still finish from the keep')
        # The launcher only offers keeps for curated profiles. Also exercise a generated job with a marker already on disk.
        for reason, nxt in (('redo_pairs', 2), ('redo_code', 4), ('generated_build', 2), ('retry', 4), ('search', 4)):
            with self.subTest(reason=reason):
                self.assertEqual(run(pack, old, chain, nxt, kept_at - 60000, 1, reason), 'false 2', 'a keep cannot publish a pending scan or pack')
                self.assertEqual(run(pack, cur, chain, nxt, kept_at - 60000, 1, reason), 'false 4' if reason == 'redo_code' else 'false 2',
                                 'resuming after a stop must preserve the outstanding work')
        self.assertEqual(run(pack, cur, chain, 2, kept_at - 60000, 0), 'false 2', 'no complete pack (a first Prepare): translate')
        self.assertEqual(run(pack, cur, chain, 2, kept_at + 60000, 1), 'false 2', 'a full build started after the keep: translate')
        self.assertEqual(run(pack, cur, chain, 1, kept_at - 60000, 1), 'false 1', 'its rewrite still to run: not this case')
        self.assertEqual(run(pack, cur, '111111111111', 2, kept_at - 60000, 1), 'false 2', 'the job is of another engine: translate')
        for kind in ('code', 'adopted'):
            self.assertEqual(run(pack, cur, 'fake', 4, kept_at - 60000, 0, kind), 'false 1', 'placeholders of a simulated engine: the rewrite runs again')
        self.assertEqual(run(pack, cur, 'fake', -1, kept_at - 60000, 0, 'code'), 'false -1', 'a finished code update stays')
        self.assertEqual(run(pack, old, chain, 4, kept_at - 60000, 0, 'code'), 'false 4', 'the same engine: a code update goes on')
        self.assertIn('j.keptLibraryEndsReset()', service)
        result = pack / f'shaders/.sample-{cur}.json'
        result.write_text(result.read_text().replace('"accepted": true', '"accepted": false'))
        self.assertEqual(run(pack), 'true null true -', 'this version\'s sample declined: translate')
        result.write_text(result.read_text().replace('"accepted": false', '"accepted": true'))
        (pack / f'shaders/v-{cur}/sampled-keep.json').unlink()
        self.assertEqual(run(pack), 'true null true -', 'no kept marker: translate')
        self.assertEqual(run(pack, cur, chain, 2, kept_at - 60000, 1), 'false 2', 'no kept marker: a reset job translates')

    def test_selection(self):
        """A profile's shader_seen.tsv: its keys that the map has, sorted, each once (the Mac's selected build: grep the keys, comm with the map's column 4)"""
        d = self.tmp / 'sel'; d.mkdir(exist_ok=True)
        (d / 'shader_map.tsv').write_text('# kind: evidence\npackage\tindex\tstage\tdm_ctl_sha16\tsource\n'
                                          'vs_0.bin\t0\tvs\t00000000000000bb\tx\nps_0.bin\t0\tps\t00000000000000aa\tx\ncs_0.bin\t0\tcs\t00000000000000cc\tx\n')
        self.assertEqual(self.java('selection', d), 'none', 'no shader_seen.tsv: the whole map')
        (d / 'shader_seen.tsv').write_text('# a comment 00000000000000cc\nkey\tstage\n00000000000000bb\tvertex\n00000000000000aa\tpixel\n00000000000000dd\tpixel\n00000000000000bb\tvertex\n')
        self.assertEqual(self.java('selection', d), '00000000000000aa,00000000000000bb', 'only keys of the map, sorted, once')

    def test_mac_pack_builds_the_phones_selection(self):
        """prepare/pack/pack_android.py builds the keys the phone builds (issue 178: it built Pokopia's whole map, 131,426 shaders, where its manifest and the phone hold
        the selected set, so a new version translated every other shader from scratch): pack_android.selected_keys is ShaderLibs.selection, on a fixture and on
        every profile with a shader_seen.tsv"""
        import pack_android
        d = self.tmp / 'sel_mac'; d.mkdir(exist_ok=True)
        (d / 'shader_map.tsv').write_text('# kind: evidence\npackage\tindex\tstage\tdm_ctl_sha16\tsource\n'
                                          'vs_0.bin\t0\tvs\t00000000000000bb\tx\nps_0.bin\t0\tps\t00000000000000aa\tx\n')
        self.assertIsNone(pack_android.selected_keys(d), 'no shader_seen.tsv: the whole map')
        (d / 'shader_seen.tsv').write_text('key\tstage\n00000000000000bb\tvertex\n00000000000000dd\tpixel\n')
        self.assertEqual(','.join(pack_android.selected_keys(d)), self.java('selection', d))
        seen = sorted(p.parent for p in (REPO / 'titles').glob('*/shader_seen.tsv') if (p.parent / 'shader_map.tsv').is_file())
        self.assertTrue(seen, 'Pokopia (0400A3A01EE4C000) has a selected set')
        for p in seen:
            with self.subTest(profile=p.name):
                self.assertEqual(','.join(pack_android.selected_keys(p)), self.java('selection', p))

    def test_windows_wrapper_reads_a_keys_file(self):
        """vk_android_win.py "@<file>": the keys of the file, one a line (pack_android.py passes a selected set so on Windows); other arguments as they are"""
        import vk_android_win
        f = self.tmp / 'keys.txt'; f.write_text('00000000000000aa\n\n00000000000000bb\n')
        self.assertEqual(vk_android_win.expand_args(['--target', 'vulkan', 'pkg', 'out', '@' + str(f)]),
                         ['--target', 'vulkan', 'pkg', 'out', '00000000000000aa', '00000000000000bb'])

    def test_absent_optional(self):
        """A split that lacks only keys of the profile's shader_optional.tsv is the profile's (PackService splitMatchesProfile), and the shaders step leaves those out;
        a missing key that is not optional, a key the profile lacks, or no shader_optional.tsv is not"""
        d = self.tmp / 'opt'; d.mkdir(exist_ok=True)
        head = '# kind: evidence\npackage\tindex\tstage\tdm_ctl_sha16\tsource\n'
        rows = lambda *ks: head + ''.join(f'cs_0.bin\t{i}\tcompute\t{k}\tsrc\n' for i, k in enumerate(ks))
        (d / 'shader_map.tsv').write_text(rows('00000000000000aa', '00000000000000bb', '00000000000000cc'))
        split = self.tmp / 'split_map.tsv'
        split.write_text(rows('00000000000000aa', '00000000000000bb'))
        self.assertEqual(self.java('absent', d, split), 'none', 'no shader_optional.tsv')
        (d / 'shader_optional.tsv').write_text('# keys\n00000000000000cc\t1.8.0 as version 0 only\n')
        self.assertEqual(self.java('absent', d, split), '00000000000000cc')
        split.write_text(rows('00000000000000aa'))
        self.assertEqual(self.java('absent', d, split), 'none', 'bb is not optional')
        split.write_text(rows('00000000000000aa', '00000000000000bb', '00000000000000dd'))
        self.assertEqual(self.java('absent', d, split), 'none', 'a key the profile does not have')
        split.write_text(rows('00000000000000aa', '00000000000000bb', '00000000000000cc'))
        self.assertEqual(self.java('absent', d, split), 'none', 'nothing lacking: the row comparison decides')

    def test_same_map(self):
        """PackService splitMatchesProfile compares the split's shader_map.tsv with the profile's row by row without the comment lines: the split tool's header
        prose changed ("no PC shader pairing supplied"), and profiles split before carry the older line, so a correct dump must still match them"""
        d = self.tmp / 'same'; d.mkdir(exist_ok=True)
        body = 'package\tindex\tstage\tdm_ctl_sha16\tsource\ncs_0.bin\t0\tcompute\t00000000000000aa\tsrc\ncs_0.bin\t1\tcompute\t00000000000000bb\tsrc\n'
        want, have = d / 'profile_map.tsv', d / 'split_map.tsv'
        want.write_text('# kind: evidence\n# column 5 records where each key first appears\n' + body)
        have.write_text('# kind: evidence\n# column 5 records where each key first appears; no PC shader pairing supplied\n' + body)
        self.assertEqual(self.java('same', want, have), 'true', 'only the header prose differs')
        have.write_text(body.replace('00000000000000bb', '00000000000000cc'))
        self.assertEqual(self.java('same', want, have), 'false', 'another key')
        have.write_text(body + 'cs_0.bin\t2\tcompute\t00000000000000dd\tsrc\n')
        self.assertEqual(self.java('same', want, have), 'false', 'an extra row')
        have.write_text(''.join(reversed(body.splitlines(keepends=True))))
        self.assertEqual(self.java('same', want, have), 'false', 'another order')
        for p in sorted((REPO / 'titles').glob('*/shader_map.tsv')):
            with self.subTest(profile=p.parent.name):
                self.assertEqual(self.java('same', p, p), 'true')

    def test_other_versions_shaders(self):   # tables that are the union of two versions (shader_versions), a dump of one: the other version's tagged rows may be lacking
        d = self.tmp / 'union'; d.mkdir(exist_ok=True)
        head = '# kind: evidence\npackage\tindex\tstage\tdm_ctl_sha16\tsource\n'
        A, B, C, D = ('00000000000000' + k for k in ('aa', 'bb', 'cc', 'dd'))
        srcs = {A: '/Common/a.ptcl#BNSH@0x1000#var0', B: 'main#BNSH@0x12#var0', C: '/v200/Common/a.ptcl#BNSH@0x7e3000#var113', D: 'main@v200#BNSH@0x12#var0'}
        rows = lambda *ks: head + ''.join(f'cs_0.bin\t{i}\tcompute\t{k}\t{srcs.get(k, "src")}\n' for i, k in enumerate(ks))
        (d / 'shader_map.tsv').write_text(rows(A, B, C, D))
        (d / 'game.tsv').write_text('# a profile\ntitle_id\t0100000000000000\nshader_versions\tv100 v200\n')
        split = self.tmp / 'union_split.tsv'
        split.write_text(rows(A, B))
        line = '2 of 4 shaders in this app\'s table belong to other versions of the game (v200): not needed for v100'
        self.assertEqual(self.java('versions', d, split, 100), f'{C},{D} | v200 | {C},{D} | {line}', 'a dump of the first version lacks the second\'s own: no failure')
        self.assertEqual(self.java('absent', d, split), 'none', 'without the dump\'s version nothing is optional')
        self.assertEqual(self.java('versions', d, split, 300), 'none |  |  | none', 'a version the tables were not made from: as before')
        split.write_text(rows(A, C))
        self.assertEqual(self.java('versions', d, split, 100), f'none | v200 | {C},{D} | none', 'an untagged shader missing too: not explained by the versions, as before')
        self.assertEqual(self.java('versions', d, split, 200), 'none | v100 |  | none', 'the tags do not say what a later version dropped: as before')
        split.write_text(rows(A, B, C, D))
        self.assertEqual(self.java('versions', d, split, 100), f'none | v200 | {C},{D} | none', 'nothing lacking: the byte comparison decides, all keys required')
        split.write_text(rows(A, B, C))
        self.assertEqual(self.java('versions', d, split, 100), f'{D} | v200 | {C},{D} | 1 of 4 shaders in this app\'s table belong to other versions of the game (v200): not needed for v100')
        (d / 'shader_optional.tsv').write_text(B + '\tv100 only\n')   # what the tags cannot say, said by the profile (Super Mario Bros. Wonder, Mario Kart 8 Deluxe)
        split.write_text(rows(A, C, D))
        self.assertEqual(self.java('versions', d, split, 200), f'{B} | v100 |  | none')
        (d / 'shader_optional.tsv').unlink()
        (d / 'game.tsv').write_text('shader_versions\tv100\n')   # one version: every shader of the map is needed
        split.write_text(rows(A, B))
        self.assertEqual(self.java('versions', d, split, 100), 'none |  |  | none')
        (d / 'game.tsv').write_text('shader_versions\tv100 v2000\n')   # v200 is not v2000
        self.assertEqual(self.java('versions', d, split, 100), 'none | v2000 |  | none')

    def test_selection_of_profiles(self):
        """Every profile with a selected set: the Java selection is what the Mac's selected build passes (shader_seen.tsv keys in shader_map.tsv)"""
        for seen in sorted((REPO / 'titles').glob('*/shader_seen.tsv')):
            mp = seen.parent / 'shader_map.tsv'
            keys = {c[3] for c in (l.rstrip('\n').split('\t') for l in mp.read_text().splitlines()) if len(c) > 3 and not c[0].startswith('#') and c[0] != 'package'}
            want = sorted({l[:16] for l in seen.read_text().splitlines() if re.match(r'[0-9a-f]{16}', l)} & keys)
            self.assertEqual(self.java('selection', seen.parent), ','.join(want), seen.parent.name)

    def test_minutes(self):
        # The shaders step measured on the Thor (Dev 740 to 750) lies in the promised range: Mario Kart World 10.7 min, Ocarina of Time 105 min
        for n, took in ((11609, 10.7), (42850, 105)):
            lo, hi, text = self.java('minutes', n).split(' ', 2)
            self.assertTrue(int(lo) <= took <= int(hi), (n, lo, hi))
        lo2, hi2, _ = self.java('minutes', 700).split(' ', 2)
        self.assertEqual((lo2, hi2), ('1', '3'), 'a small game takes a minute or less')
        self.assertRegex(text, r'^about \d+-\d+ minutes$')
        # A whole Prepare, the game's code too: 11.7 and 107 min
        for n, took in ((11609, 11.7), (42850, 107)):
            lo, hi = (int(x) for x in re.fullmatch(r'about (\d+)-(\d+) minutes', self.java('job', n)).groups())
            self.assertTrue(lo <= took <= hi, (n, lo, hi))
        self.assertNotRegex(self.java('job', 0), r'\d', 'no number for a game whose shaders are not counted yet')


if __name__ == '__main__':
    unittest.main()
