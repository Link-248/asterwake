"""A 32-bit program's way through the preparation: read by the survey, translated by the packer. A module made here, no game files needed; macOS with a C compiler."""
from pathlib import Path
import hashlib, importlib.util, os, re, struct, subprocess, sys, tempfile, unittest
import launcher_src

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
import arm32_module, nso_syms

ID = 0x0100AAAA00000000


def module(imports):   # an NSO with ARM code that calls a Thumb function, and a 32-bit symbol table
    text = bytearray(0x1000)
    struct.pack_into('<II', text, 0, 0xEA000006, 0x20)                    # b 0x20; the offset of MOD0
    struct.pack_into('<4s6i', text, 0x20 + 0x20, b'MOD0', 0, 0, 0, 0, 0, 0)
    struct.pack_into('<I', text, 4, 0x40)
    struct.pack_into('<II', text, 0x20, 0xFA000016, 0xE12FFF1E)           # blx 0x80; bx lr
    struct.pack_into('<3H', text, 0x80, 0xB510, 0x3001, 0xBD10)           # push {r4, lr}; adds r0, #1; pop {r4, pc}
    names, strings = [], b'\0'
    for n in imports: names.append(len(strings)); strings += n.encode() + b'\0'
    symbols = bytes(16) + b''.join(struct.pack('<IIIBBH', n, 0, 0, 0x12, 0, 0) for n in names)
    ro = bytearray(0x1000); ro[0x100:0x100 + len(symbols)] = symbols; ro[0x800:0x800 + len(strings)] = strings
    struct.pack_into('<II', ro, 0xE00, 1, len(names) + 1)
    data = struct.pack('<10I', 4, 0x1E00, 5, 0x1800, 6, 0x1100, 17, 0, 0, 0)
    struct.pack_into('<i', text, 0x44, 0x2000 - 0x40)
    head, body = bytearray(0x100), b''
    head[:4] = b'NSO0'; head[0x40:0x50] = b'32-bit unit test'
    for i, (part, at) in enumerate(((text, 0), (ro, 0x1000), (data, 0x2000))):
        struct.pack_into('<III', head, 0x10 + 16 * i, 0x100 + len(body), at, len(part)); struct.pack_into('<I', head, 0x60 + 4 * i, len(part)); body += part
    return bytes(head) + body


def nro(nso):   # the same module as one the game loads later: its image, the header in the first bytes
    image = bytearray(0x3000)
    for i in range(3):
        off, at, size = struct.unpack_from('<III', nso, 0x10 + 16 * i); image[at:at + size] = nso[off:off + size]
    image[0x80:0xA0] = image[0x40:0x60]; struct.pack_into('<I', image, 4, 0x80); struct.pack_into('<i', image, 0x84, 0x2000 - 0x80)   # MOD0 after the header
    struct.pack_into('<II', image, 0, 0xEAFFFFFE, 0x80); struct.pack_into('<4sIII6II', image, 0x10, b'NRO0', 0, 0x3000, 0, 0, 0x1000, 0x1000, 0x1000, 0x2000, 0x1000, 0x1000)
    image[0x40:0x60] = b'32-bit library'.ljust(32, b'\0')
    return bytes(image)


def nrr(*images):
    b = bytearray(0x350); b[:4] = b'NRR0'; struct.pack_into('<II', b, 0x340, 0x350, len(images))
    return bytes(b) + b''.join(hashlib.sha256(i).digest() for i in images)


def npdm(flags):
    b = bytearray(0x400); b[:4] = b'META'; b[0xC] = flags
    struct.pack_into('<IIII', b, 0x70, 0x100, 0x100, 0x200, 0x100); b[0x100:0x104] = b'ACI0'; struct.pack_into('<Q', b, 0x110, ID)
    return bytes(b)


@unittest.skipUnless(sys.platform == 'darwin', 'the desktop library is built for macOS')
class Module(unittest.TestCase):
    @classmethod
    def setUpClass(cls): subprocess.run(['make', '-s', '-C', str(REPO / 'prepare/rewrite'), 'libnxarm32.dylib'], check=True)

    def setUp(self):
        t = tempfile.TemporaryDirectory(); self.addCleanup(t.cleanup); self.tmp = Path(t.name)

    def translate(self, data):
        (self.tmp / 'main').write_bytes(data)
        return arm32_module.translate(self.tmp / 'main', self.tmp / 'out', self.tmp / 'log')

    def test_one_version(self):   # the host, the preparation and the app's import refuse files of another one
        found = {re.search(r'ARM32_TR_VERSION\s*=?\s*(\d+)', launcher_src.path(p).read_text()).group(1) for p in
                 ('runtime/guest/arm32.h', 'prepare/pack/pack_android.py', 'app/src/main/java/dev/nxnative/android/PackZip.java')}
        self.assertEqual(len(found), 1, found)

    def test_files_and_thumb_entries(self):
        self.assertEqual(self.translate(module(['nvnBootstrapLoader'])), 0)
        self.assertIn('ARCH\t32', (self.tmp / 'out.fixups.tsv').read_text())
        index = (self.tmp / 'out.tr.idx').read_bytes()[16 + 0x1000:]
        self.assertEqual([p for p, _ in struct.iter_unpack('<II', index)], [0x81, 0x83, 0x85])
        self.assertTrue(arm32_module.current(self.tmp / 'out'))

    def test_code_that_ends_between_two_words(self):   # Thumb code may; the host's table counts whole ones
        nso = bytearray(module([])); struct.pack_into('<I', nso, 0x120, 0xFA0003F4)   # blx 0xff8
        struct.pack_into('<3H', nso, 0x100 + 0xFF8, 0xB510, 0x3001, 0xBD10); struct.pack_into('<I', nso, 0x18, 0xFFE)
        self.assertEqual(self.translate(bytes(nso)), 0)
        self.assertIn('TEXT_END\t1000\n', (self.tmp / 'out.fixups.tsv').read_text())
        index = (self.tmp / 'out.tr.idx').read_bytes()[16 + 0x1000:]
        self.assertEqual([p for p, _ in struct.iter_unpack('<II', index)], [0xFF9, 0xFFB, 0xFFD])

    def test_size_of_a_branch_table(self):   # all are push {r4, lr}; ...; tbb [pc, r0]; the table; pop {r4, pc} for each case
        def entries(*code):
            nso = bytearray(module([])); struct.pack_into(f'<{len(code)}H', nso, 0x180, *code); self.assertEqual(self.translate(bytes(nso)), 0)
            return [p for p, _ in struct.iter_unpack('<II', (self.tmp / 'out.tr.idx').read_bytes()[16 + 0x1000:])]
        cases = [0x91, 0x93, 0x95]
        self.assertEqual(entries(0xB510, 0x2802, 0x4408, 0xE8DF, 0xF000, 0x0403, 0x0505, 0x0505, 0xBD10, 0xBD10, 0xBD10)[-3:], cases, 'no comparison of the sum: adds writes r0')
        self.assertEqual(entries(0xB510, 0x2800, 0x7808, 0x3801, 0xE8DF, 0xF000, 0x0302, 0x0304, 0xBD10, 0xBD10, 0xBD10)[-3:], cases, 'compared before it was loaded again')
        self.assertEqual(entries(0xB510, 0x2800, 0xF000, 0xF807, 0xE8DF, 0xF000, 0x0302, 0x0304, 0xBD10, 0xBD10, 0xBD10, 0x4770)[-4:], [*cases, 0x97], 'compared before a call')
        self.assertEqual(entries(0xB510, 0x7808, 0x2801, 0xE8DF, 0xF000, 0x0403, 0x0505, 0x0505, 0xBD10, 0xBD10, 0xBD10)[-2:], cases[:2], 'the comparison counts: two cases, then other data')

    def test_damaged_files_are_refused_with_a_reason(self):
        good = module([])
        for at, value in ((0x10, 0x7FFFFFFF), (0x18, 0x7FFFFFFF), (0x14, 0x40), (0x3C, 0xFFFFFFFF), (0x0C, 0x80)):
            bad = bytearray(good); struct.pack_into('<I', bad, at, value)
            self.assertEqual(self.translate(bytes(bad)), 1, hex(at))
        self.assertEqual(self.translate(good[:0x80]), 1)
        self.assertEqual(len((self.tmp / 'log').read_text().splitlines()), 6)

    def test_symbols(self):
        image = nso_syms.load(self.write('main', module(['nvnBootstrapLoader', 'memcpy'])))
        self.assertEqual(nso_syms.dynsyms(image), [('nvnBootstrapLoader', False, 1), ('memcpy', False, 1)])

    def write(self, name, data):
        p = self.tmp / name; p.parent.mkdir(parents=True, exist_ok=True); p.write_bytes(data); return p

    @unittest.skipUnless(importlib.util.find_spec('capstone') and importlib.util.find_spec('lz4'), 'the packer needs capstone and lz4')
    def test_packer(self):
        game = f'{ID:016X}'
        self.write(f'{game}/base/exefs/main', module(['nvnBootstrapLoader'])); self.write(f'{game}/base/exefs/sdk', module([]))
        self.write(f'{game}/base/exefs/main.npdm', npdm(0)); self.write(f'{game}/base/romfs/a.txt', b'a')
        library = nro(module(['memcpy'])); self.write(f'{game}/base/romfs/nro/library.nro', library); self.write(f'{game}/base/romfs/.nrr/game.nrr', nrr(library))
        run = lambda: subprocess.run([sys.executable, str(REPO / 'prepare/pack/pack_android.py'), str(self.tmp / game), '--out', str(self.tmp / 'pack'), '--code-only', '--in-process'],
                                     capture_output=True, text=True, env={**{k: v for k, v in os.environ.items() if k != 'DM_GAME'}, 'DM_GAMES_DIR': str(self.tmp / 'games')})
        r = run(); self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        rows = [l.split('\t') for l in (self.tmp / 'pack/nro.tsv').read_text().splitlines() if not l.startswith('#')]
        self.assertEqual([l[1:3] for l in rows], [[hashlib.sha256(library).hexdigest(), str(len(library))]])
        for m in ('main', 'sdk', rows[0][0]):
            for f in ('.patched.bin', '.tr.bin', '.tr.idx', '.fixups.tsv', '.android.key'): self.assertTrue((self.tmp / 'pack' / (m + f)).is_file(), m + f)
        self.assertIn('main: unchanged, kept', run().stdout)


if __name__ == '__main__': unittest.main()
