"""Construct cartridge, compressed, sparse and patch archives; compare the phone importer's standalone NUPs."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import unittest
import launcher_src

from app.tests import test_nsp as fx
sys.path[:0] = [str(Path(__file__).resolve().parents[2] / 'prepare/tests')]
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from encrypted_nsp_fixture import Fixture, aes, xts_header
import nup_meta
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


def entries(archive):
    count, strings = struct.unpack_from('<II', archive, 4)
    pool = 16 + 24 * count
    data = pool + strings
    result = []
    for i in range(count):
        off, size, name = struct.unpack_from('<QQI', archive, 16 + 24 * i)
        result.append((archive[pool + name:archive.index(0, pool + name)].decode(), archive[data + off:data + off + size]))
    return result


def hfs(items):
    names = bytearray()
    rows = bytearray()
    data = bytearray()
    for name, payload in items:
        hashed = min(len(payload), 512)
        rows += struct.pack('<QQIIQ', len(data), len(payload), len(names), hashed, 0)
        rows += hashlib.sha256(payload[:hashed]).digest()
        names += name.encode() + b'\0'
        data += payload
    names += bytes(-(16 + len(rows) + len(names)) % 512)
    return struct.pack('<4sIII', b'HFS0', len(items), len(names), 0) + rows + names + data


def xci(items):
    header = bytearray(0x1000)
    header[0x100:0x104] = b'HEAD'
    struct.pack_into('<QQ', header, 0x130, len(header), 512)
    return header + hfs([('normal', b'not game data'), ('secure', hfs(items))])


def table(rows, end):
    data = bytearray(0x8000)
    struct.pack_into('<IIQ', data, 0, 0, 1, end)
    struct.pack_into('<IIQ', data, 0x4000, 0, len(rows), end)
    data[0x4010:0x4010 + sum(map(len, rows))] = b''.join(rows)
    return data


def descriptor(header, at, position, count):
    struct.pack_into('<QQ4sIII', header, at, position, 0x8000, b'BKTR', 1, count, 0)


def rom_header(size):
    head, _ = fx.section(0, bytes(size))
    return bytearray(head)


def lz4_section(payload, bad=False):
    # Copy the prefix literally and encode a long overlapping match of 'A's.
    first = payload.index(b'A' * 32) + 1
    end = first
    while end < len(payload) and payload[end] == ord('A'):
        end += 1
    def length(n):
        return bytes([255]) * (n // 255) + bytes([n % 255])
    tail = payload[end:]
    encoded = (b'\xff' + length(first - 15) + payload[:first] + (b'\0\0' if bad else b'\1\0')
               + length(end - first - 4 - 15) + bytes([min(len(tail), 15) << 4])
               + (length(len(tail) - 15) if len(tail) >= 15 else b'') + tail)
    physical = fx.align(len(encoded), 16)
    row = struct.pack('<QQB3xI', 0, 0, 3, len(encoded))
    layer = encoded.ljust(physical, b'\0') + table([row], len(payload))
    head = rom_header(len(layer))
    descriptor(head, 0x178, physical, 1)
    return bytes(head), bytes(512) + layer + bytes(-len(layer) % 512)


def control(version):   # a Control NCA
    nacp = bytearray(0x4000)
    for offset, value in [(0, b'Example Game'), (0x3060, version.encode())]: nacp[offset:offset + len(value)] = value
    struct.pack_into('<4Q', nacp, 0x3080, 4096, 8192, 16384, 32768)
    struct.pack_into('<4Q', nacp, 0x3148, 65536, 131072, 262144, 524288)
    struct.pack_into('<3QH', nacp, 0x3170, 1024, 2048, 3072, 7)
    return fx.nca([fx.section(0, fx.romfs({'control.nacp': bytes(nacp)}))], fx.TID, 2)


def archive(program, patch=False, version=0, others=None, shown=None, pages=()):   # others: the application's other programs, {index: its NCA}; shown: the display version in its control data
    digest = hashlib.sha256(program).digest()
    controls = [control(shown)] if shown else []
    tid = fx.TID + (0x800 if patch else 0)
    ext = struct.pack('<QII', fx.TID if patch else fx.TID + 0x800, 0, 0)
    meta = fx.cnmt(tid, version, 0x81 if patch else 0x80, [(digest, program, 1)] + [(hashlib.sha256(p).digest(), p, 1, i) for i, p in (others or {}).items()] + [(hashlib.sha256(p).digest(), p, 3) for p in controls] + [(hashlib.sha256(p).digest(), p, t) for t, p in pages], ext)
    meta = fx.nca([fx.section(1, fx.pfs0([('program.cnmt', meta)]))], tid, 1)
    return [(hashlib.sha256(p).hexdigest()[:32] + '.nca', p) for p in [program, *(others or {}).values(), *controls, *(p for _, p in pages)]] + [(hashlib.sha256(meta).hexdigest()[:32] + '.cnmt.nca', meta)]


def exefs(main, tid=fx.TID):
    return fx.section(1, fx.pfs0([('main', main), ('main.npdm', fx.npdm(tid))]))


def sparse_program(ex, tree, bad=False):
    header, data = fx.section(0, tree)
    gap = data.index(b'Z' * 64) + 64
    # The hole replaces actual zero bytes in the logical image. Move the second run before the first physically.
    gap_end = gap + 2048
    assert data[gap:gap_end] == bytes(2048)
    second = data[gap_end:]
    physical = second + data[:gap]
    start = 0xc00 + len(ex[1])
    rows = [struct.pack('<QQI', 0, len(second), 0), struct.pack('<QQI', gap, 0, 1),
            struct.pack('<QQI', gap_end, len(physical) if bad else 0, 0)]
    physical_offset = start + 512
    head = bytearray(header)
    head[4] = 3
    prefix = b'SPARSE00'
    head[0x140:0x148] = prefix[::-1]
    descriptor(head, 0x148, len(physical), len(rows))
    struct.pack_into('<QH', head, 0x168, physical_offset, 2)
    key = Fixture.section
    encrypted = aes('ctr', key, data, prefix + (start // 16).to_bytes(8, 'big'))
    encrypted_table = aes('ctr', key, table(rows, len(data)), prefix[:4] + b'\0\2\0\0'
                          + ((physical_offset + len(physical)) // 16).to_bytes(8, 'big'))
    body = bytes(512) + encrypted[gap_end:] + encrypted[:gap] + encrypted_table
    program = bytearray(fx.nca([ex, (head, body.ljust(fx.align(len(body), 512), b'\0'))], fx.TID, 0))
    struct.pack_into('<I', program, 0x254, (start + len(data)) // 512)
    program[0x300:0x340] = aes('ecb', Fixture.area, bytes(32) + key + bytes(16))
    return bytes(program)


def patch_program(ex, base_section, updated, bad=False, tid=fx.TID + 0x800):
    head, logical = fx.section(0, updated)
    marker = logical.index(b'unchanged from base')
    base_marker = base_section.index(b'unchanged from base')
    reused = 8192
    assert logical[marker:marker + reused] == base_section[base_marker:base_marker + reused]
    stored = logical[:marker] + logical[marker + reused:]
    stored = stored.ljust(fx.align(len(stored), 16), b'\0')
    rows = [struct.pack('<QQI', 0, 0, 1), struct.pack('<QQI', marker, len(base_section) if bad else base_marker, 0),
            struct.pack('<QQI', marker + reused, marker, 1)]
    sub = [struct.pack('<QII', 0, 0, 9), struct.pack('<QII', 48, 0, 14)]
    head = bytearray(head)
    head[4] = 4
    iv = b'PATCHCTR'
    head[0x140:0x148] = iv[::-1]
    descriptor(head, 0x100, len(stored), len(rows))
    descriptor(head, 0x120, len(stored) + 0x8000, len(sub))
    start = 0xc00 + (len(ex[1]) if ex else 0)
    def encrypt(data, prefix, offset):
        return aes('ctr', Fixture.section, data, prefix + ((start + offset) // 16).to_bytes(8, 'big'))
    body = encrypt(stored[:48], iv[:4] + struct.pack('>I', 9), 0)
    body += encrypt(stored[48:], iv[:4] + struct.pack('>I', 14), 48)
    body += encrypt(table(rows, len(logical)) + table(sub, len(stored)), iv, len(stored))
    sections = ([ex] if ex else []) + [(head, body.ljust(fx.align(len(body), 512), b'\0'))]
    program = bytearray(fx.nca(sections, tid, 0))
    program[0x300:0x340] = aes('ecb', Fixture.area, bytes(32) + Fixture.section + bytes(16))
    program[:0xc00] = xts_header(program[:0xc00], Fixture.header)
    return bytes(program)


def ncz(original, blocks):
    # The first 16 KiB is verbatim, the encoded body is the section plaintext.
    start = 0x4000
    iv = bytes.fromhex('0102030405060708')
    body = aes('ctr', Fixture.section, original[start:], iv + (start // 16).to_bytes(8, 'big'))
    header = (original[:start] + struct.pack('<8sQ', b'NCZSECTN', 1)
              + struct.pack('<4Q', start, len(body), 3, 0) + Fixture.section + iv + bytes(8))
    def zstd(chunk):
        return subprocess.run(['zstd', '-q', '-c'], input=chunk, capture_output=True, check=True).stdout
    if not blocks:
        return header + zstd(body)
    pieces = []
    for i in range(0, len(body), 0x4000):
        chunk = body[i:i + 0x4000]
        packed = zstd(chunk)
        pieces.append(packed if len(packed) < len(chunk) and i != 0 else chunk)
    return (header + struct.pack('<8s4BIQ', b'NCZBLOCK', 2, 1, 0, 14, len(pieces), len(body))
            + b''.join(struct.pack('<I', len(p)) for p in pieces) + b''.join(pieces))


def converted_card():
    fixture = Fixture()
    downloads = {}

    def encode(plain):
        header = bytearray(plain)
        header[0x204] = 1
        original = fixture.encrypt(header)
        downloads[original] = fixture.encrypt(plain)
        return original

    game = {'blob': b'0123456789abcdef' * 19000}
    original = fx.build('game', fx.TID, 0, game, encode=encode)
    return original, [(name, downloads[blob]) for name, blob in entries(original)]


@unittest.skipUnless(shutil.which('javac') and shutil.which('openssl'), 'JDK and OpenSSL required')
class Formats(fx.Base):
    @classmethod
    def setUpClass(cls):
        cls.temp = fx.tempfile.TemporaryDirectory()
        root = Path(cls.temp.name)
        compiler = fx.Launcher()
        compiler.dir = root
        compiler.compile_launcher()
        cls.java = ['java', '-Xmx256m', '-Djava.library.path=' + str(root), '-cp', str(root / 'classes'),
                    'dev.nxnative.android.NspJvmTest']
        if shutil.which('zstd'):
            java_home = Path(subprocess.check_output(['/usr/libexec/java_home'], text=True).strip()) if sys.platform == 'darwin' else Path(shutil.which('javac')).resolve().parents[1]
            platform = 'darwin' if sys.platform == 'darwin' else 'linux'
            lib = root / ('libnximport_zstd.dylib' if platform == 'darwin' else 'libnximport_zstd.so')
            subprocess.run(['cc', '-O2', '-fPIC', '-shared', *INCLUDES, '-I' + str(java_home / 'include'), '-I' + str(java_home / 'include' / platform),
                            '-I' + str(fx.REPO / 'third_party/zstd-zbic/lib'), str(launcher_src.APP / 'main/cpp/nsp_zstd.c'),
                            str(fx.REPO / 'third_party/zstd/zstddeclib.c'), '-o', str(lib)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def convert(self, source, error=None, base=None, title=None):
        keys = self.write('prod.keys', Fixture().keys().encode())
        output = self.dir / 'output.nup'
        output.unlink(missing_ok=True)
        proc = subprocess.run(self.java + ['import', str(source), str(keys), str(title or '-'), str(base or '-'), str(output)],
                              capture_output=True, text=True)
        if error:
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn(error, proc.stderr)
            self.assertFalse(output.exists())
        else:
            self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertFalse(list(self.dir.glob('*.part')))
        return output

    def compile_dialog(self):
        # Run the dialog's real convert method with synchronous UI callbacks.
        java = launcher_src.APP / 'main/java/dev/nxnative/android'
        ui = (java / 'NspImport.java').read_text()
        convert = ui[ui.index('    private Nsp.Built convert('):ui.index('    /** Whether the game of an application')]
        driver = self.dir / 'Dialog.java'
        driver.write_text(r"""
package dev.nxnative.android;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.function.LongConsumer;
public class Dialog {
    static class HomeScreen {
        File getNoBackupFilesDir() { return new File("."); }
        void runOnUiThread(Runnable r) { r.run(); }
        java.util.function.BooleanSupplier heldForPlay(java.util.function.BooleanSupplier stopped) { return stopped; }
    }
    static class Uri {}
    static class Prefs { static SharedPreferences open(HomeScreen a, String name) { return new SharedPreferences(); } }
    static class SharedPreferences {
        String getString(String k, String value) { return remembered == null ? value : remembered.getPath(); }
        Editor edit() { return new Editor(); }
        static class Editor { Editor putString(String k, String v) { return this; } void apply() {} }
    }
    static class PickedNup {
        static File picked(HomeScreen a, Uri u) { throw new AssertionError(); }
        static File real(HomeScreen a, File f) { return f; }
    }
    static File remembered;
    static List<Game> games = new ArrayList<>();
    static class Game { String titleId, gameDir; static List<Game> load(HomeScreen a) { return games; } }
    static boolean listed(HomeScreen a, long id) { return !games.isEmpty(); }
    static File keyFile(HomeScreen a) { return new File("prod.keys"); }
    static class R { static class string {
        static final int home_decrypted_progress = 1, home_check_progress = 2, home_unpack_progress = 3;
    } }
    static class Tx { static String s(int label, Object... args) { return label + " " + args[0]; } }
    static class Formatter { static String formatFileSize(HomeScreen a, long n) { return Long.toString(n); } }
    static class TextView {
        void setText(String line) { System.out.println((out.exists() ? "after " : "before ") + line); }
    }
    static File out = new File("output.nup");
    boolean stopped; long shown;
""" + convert + r"""
    public static void main(String[] args) throws Exception {
        if (args.length > 1) {
            remembered = new File("picked/moved.nsp");
            Game g = new Game();
            g.titleId = args[1];
            g.gameDir = args[2];
            games.add(g);
            Nup.opener = new Nup.Opener() {
                public boolean owns(File f) { return remembered.equals(f); }
                public Nup.Source open(File f) throws IOException {
                    if (args.length == 4) return Nup.source(new File(args[3]));
                    throw new FileNotFoundException("moved document");
                }
            };
        }
        Nsp.Built built = new Dialog().convert(new HomeScreen(), new File(args[0]), null, out, new TextView(), n -> {
            if (!out.exists() && !args[0].endsWith(".nsz")) throw new AssertionError("check counted as saved work");
        });
        if (remembered != null) System.out.println("base " + built.baseSource);
    }
}
""")
        classes = str(self.dir / 'classes')
        subprocess.run(['javac', '-cp', self.java[-2], '-d', classes, str(driver)], check=True)
        return self.java[:-2] + [classes + os.pathsep + self.java[-2], 'dev.nxnative.android.Dialog']

    def test_remembered_picker_base(self):
        dialog = self.compile_dialog()
        parts = self.parts_of_a_game(cartridge=False)
        for case, listed, expected in [('listed', 'other/game.nsp', 'other/game.nsp'),
                                       ('near', 'gone.nup', 'game.nsp'),
                                       ('stale-card', 'picked/moved.nsp', 'game.nsp'),
                                       ('missing', 'gone.nup', None),
                                       ('valid', 'other/game.nsp', 'picked/moved.nsp')]:
            with self.subTest(case=case):
                files = {'prod.keys': Fixture().keys().encode(), 'patch.nsp': parts['update1.nsp']}
                if expected:
                    files['game.nsp' if expected == 'game.nsp' else 'other/game.nsp'] = parts['game.nsp']
                folder = self.folder(case, files)
                args = ['patch.nsp', f'{fx.TID:016X}', listed] + ([listed] if case == 'valid' else [])
                r = subprocess.run(dialog + args, cwd=folder, capture_output=True, text=True)
                if expected:
                    self.assertEqual(r.returncode, 0, r.stderr)
                    source = next(line[5:] for line in r.stdout.splitlines() if line.startswith('base '))
                    self.assertEqual((folder / source).resolve(), (folder / expected).resolve())
                    game = fx.nup.open_nup(folder / 'output.nup')
                    self.assertEqual(game.read(game.node('update/65536/romfs/last')), b'v1')
                else:
                    self.assertIn('BaseNeeded', r.stderr)
                    self.assertFalse((folder / 'output.nup').exists())

    def test_import_reports_checks_before_writing(self):
        # None of the checks before the output exists may advance ImportLine's count of bytes kept on storage.
        dialog = self.compile_dialog()
        raw = fx.build('game', fx.TID, 0, {'data': b'a' * (3 << 20)}, encode=Fixture().encrypt)
        files = {'game.nsp': raw, 'game.xci': xci(entries(raw))}
        if shutil.which('zstd'):
            items = entries(raw)
            files['game.nsz'] = fx.pfs0([(items[0][0][:-1] + 'z', ncz(items[0][1], True))] + items[1:])
        for name, content in files.items():
            with self.subTest(name=name):
                folder = self.folder(name[5:], {name: content, 'prod.keys': Fixture().keys().encode()})
                p = subprocess.run(dialog + [name],
                                   cwd=folder, capture_output=True, text=True)
                self.assertEqual(p.returncode, 0, p.stderr)
                phase = 3 if name.endswith('.nsz') else 2
                self.assertRegex(p.stdout, rf'before {phase} [1-9]\d*')
                self.assertRegex(p.stdout, r'after 1 [1-9]\d*')
                for step in (f'before {phase} ', 'after 1 '):
                    counts = [int(row[len(step):]) for row in p.stdout.splitlines() if row.startswith(step)]
                    self.assertEqual(counts, sorted(set(counts)))
                    self.assertGreaterEqual(counts[-1], 2 << 20)
                self.assertNotIn('before 1 ', p.stdout)
                self.assertLess(p.stdout.index(f'before {phase} '), p.stdout.index('after 1 '))

    def test_cartridge(self):
        original = fx.build('game', fx.TID, 0, fx.GAME0, encode=Fixture().encrypt)
        expected = self.convert(self.write('source.nsp', original)).read_bytes()
        cartridge = xci(entries(original))
        self.assertEqual(self.convert(self.write('game.xci', cartridge)).read_bytes(), expected)
        # A member of secure extends into bytes after that partition but still inside the outer file.
        cut = bytearray(cartridge + bytes(4096))
        length, = struct.unpack_from('<Q', cut, 0x1000 + 16 + 64 + 8)
        struct.pack_into('<Q', cut, 0x1000 + 16 + 64 + 8, length - 512)
        self.convert(self.write('cut.xci', cut), 'outside')

    def test_converted_card(self):
        original, converted = converted_card()
        expected = self.convert(self.write('original.nsp', original)).read_bytes()
        output = self.convert(self.write('converted.nsp', fx.pfs0(converted)))
        self.assertEqual(output.read_bytes(), expected)
        for i, (name, payload) in enumerate(converted):
            with self.subTest(entry=name):
                damaged = converted.copy()
                damaged[i] = (name, payload[:-1] + bytes([payload[-1] ^ 1]))
                self.convert(self.write('damaged.nsp', fx.pfs0(damaged)), 'SHA-256')

    @unittest.skipUnless(shutil.which('zstd'), 'zstd fixture encoder required')
    def test_converted_card_ncz(self):
        original, converted = converted_card()
        expected = self.convert(self.write('original.nsp', original)).read_bytes()
        name, program = converted[0]
        for corrupt in (False, True):
            payload = program[:-1] + bytes([program[-1] ^ int(corrupt)])
            compressed = [(name[:-1] + 'z', ncz(payload, True))] + converted[1:]
            source = self.write('converted.nsz', fx.pfs0(compressed))
            if corrupt:
                self.convert(source, 'reconstructed NCA content ID mismatch')
            else:
                self.assertEqual(self.convert(source).read_bytes(), expected)

    def test_root_header_length(self):
        cartridge = xci(entries(fx.build('game', fx.TID, 0, fx.GAME0)))
        for size in (0, 16 + 2 * 64 - 1, 511):
            with self.subTest(size=size):
                struct.pack_into('<Q', cartridge, 0x138, size)
                self.convert(self.write('short-header.xci', cartridge), 'XCI root')

    def test_update_npdm_checked_with_valid_base(self):
        rom = fx.section(0, fx.romfs(fx.GAME0))
        base = archive(fx.nca([exefs(b'base'), rom], fx.TID, 0))
        for metadata, error in ((b'META', 'not an NPDM'), (b'META' + bytes(124), 'no ACI0'),
                                (fx.npdm(fx.TID).ljust((4 << 20) + 1, b'\0'), 'maximum metadata size')):
            with self.subTest(error=error):
                ex = fx.section(1, fx.pfs0([('main', b'update'), ('main.npdm', metadata)]))
                patch = archive(fx.nca([ex, rom], fx.TID + 0x800, 0), True, 65536)
                self.convert(self.write('combined.nsp', fx.pfs0(base + patch)), error)

    def test_lz4(self):
        tree = fx.romfs({'a': b'A' * 3200 + b'END!!'})
        ex = exefs(b'NSO0')
        expected = self.convert(self.write('plain.nsp', fx.pfs0(archive(fx.nca([ex, fx.section(0, tree)], fx.TID, 0))))).read_bytes()
        for bad in (False, True):
            image = fx.nca([ex, lz4_section(tree, bad)], fx.TID, 0)
            output = self.convert(self.write('compressed.nsp', fx.pfs0(archive(image))), 'LZ4' if bad else None)
            if not bad:
                self.assertEqual(output.read_bytes(), expected)

    def test_sparse(self):
        tree = fx.romfs({'run': b'Z' * 64 + bytes(2048) + b'hello' * 1000})
        for bad in (False, True):
            program = sparse_program(exefs(b'NSO0'), tree, bad)
            output = self.convert(self.write('sparse.nsp', fx.pfs0(archive(program))), 'Sparse extent' if bad else None)
            if not bad:
                package = fx.nup.open_nup(output)
                self.assertEqual(package.read(package.node('base/romfs/run')), b'Z' * 64 + bytes(2048) + b'hello' * 1000)

    def test_update(self):
        common = b'unchanged from base'.ljust(8192, b'!')
        before = fx.section(0, fx.romfs({'kept': common, 'old': b'old'}))
        after = fx.romfs({'extra': b'new', 'kept': common, 'last': b'changed'})
        base = archive(fx.nca([exefs(b'old main'), before], fx.TID, 0))
        basefile = self.write('base.nsp', fx.pfs0(base))
        for bad in (False, True):
            patch = archive(patch_program(exefs(b'updated main'), before[1], after, bad), True, 65536)
            updatefile = self.write('update.nsp', fx.pfs0(patch))
            if bad:
                self.convert(updatefile, 'BKTR extent', base=basefile)
                continue
            away = self.dir / f'away-{bad}'   # with its game nowhere near it
            away.mkdir()
            self.convert(Path(shutil.copy(updatefile, away)), 'original base dump')
            for source, original in [(updatefile, basefile), (self.write('both.nsp', fx.pfs0(patch + base)), None)]:
                package = fx.nup.open_nup(self.convert(source, base=original))
                for path, contents in [('exefs/main', b'updated main'), ('romfs/extra', b'new'), ('romfs/kept', common), ('romfs/last', b'changed')]:
                    self.assertEqual(package.read(package.node('update/65536/' + path)), contents)

    def test_own_pages(self):
        """The game's web pages and legal texts come along: an update's, else the base's; a damaged one only leaves the pages out"""
        page = lambda text, tid=fx.TID, kind=3: fx.nca([fx.section(0, fx.romfs({'html-document/main.htdocs/index.html': text}))], tid, kind)
        common = b'unchanged from base'.ljust(8192, b'!')
        before = fx.section(0, fx.romfs({'kept': common, 'last': b'v0'}))
        program = fx.nca([exefs(b'v0'), before], fx.TID, 0)
        base = archive(program, pages=[(4, page(b'old')), (5, page(b'legal'))])
        where = '/html-document/main.htdocs/index.html'
        package, said = self.game(self.write('pages.nsp', fx.pfs0(base)))
        self.assertEqual([package.read(package.node('base/' + d + where)) for d in ('html', 'legal')], [b'old', b'legal'])
        self.assertEqual(package.read(package.node('base/romfs/last')), b'v0')
        self.assertNotIn('left out', said)
        patch = lambda pages: archive(patch_program(exefs(b'v1'), before[1], fx.romfs({'kept': common, 'last': b'v1'})), True, 65536, pages=pages)
        for update, original, want in ([(4, page(b'new', fx.TID + 0x800))], base, {'html' + where: b'new', 'legal' + where: b'legal'}), ([], base, {'html' + where: b'old'}):
            package, said = self.game(self.write('pages.nsp', fx.pfs0(patch(update) + original)))
            for path, text in want.items():
                self.assertEqual(package.read(package.node('update/65536/' + path)), text)
        for wrong in page(b'x', kind=2), b'no content at all':
            package, said = self.game(self.write('pages.nsp', fx.pfs0(archive(program, pages=[(4, wrong)]))))
            self.assertEqual(package.read(package.node('base/romfs/last')), b'v0')
            self.assertEqual([k[0] for k in package.children(package.node('base'))], ['exefs', 'romfs'])
            self.assertIn('Pages (html)', said)

    @unittest.skipUnless(shutil.which('node'), 'needs node to run the page script')
    def test_a_page_ends_itself(self):
        subprocess.run(self.java + ['page-script'], check=True)

    def test_a_page_as_it_is_shown(self):
        doc = '<!DOCTYPE html>\n<html lang="en">\n<head id="h"><title>é</title></head><body></body></html>'.encode()
        files = {'html-document/a.htdocs/index.html': doc, 'html-document/a.htdocs/css/x.css': b'css', 'html-document/common/y.css': b'shared', 'secret': b'no page',
                 'html-document/a+b 1.htdocs/page#.html': doc, 'html-document/a+b 1.htdocs/x.css': b'own', 'html-document/a.htdocs/%20.css': b'percent'}
        program = fx.nca([exefs(b'v0'), fx.section(0, fx.romfs({'last': b'v0'}))], fx.TID, 0)
        self.game(self.write('pages.nsp', fx.pfs0(archive(program, pages=[(4, fx.nca([fx.section(0, fx.romfs(files))], fx.TID, 3))]))))
        spec = f"{self.dir / 'out' / 'game.nup'}:base/romfs"
        def shown(address, start='a.htdocs/index.html?p=1#top', kind=1):
            r = subprocess.run(self.java + ['page', spec, str(kind), start, address], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return r.stdout
        page = shown('/a.htdocs/index.html')
        self.assertTrue(page.startswith('<!DOCTYPE html>\n<html lang="en">\n<head id="h"><script>'))
        self.assertTrue(page.endswith('</script><title>é</title></head><body></body></html>'))
        self.assertEqual([shown(a) for a in ('/a.htdocs/css/x.css', '/css/x.css', '/common/y.css')], ['css', 'css', 'shared'])
        # The applet gets a URL. WebView asks for the decoded path, including a literal + and any encoded #.
        start = 'a+b%201.htdocs/page%23.html?p=1#top'
        self.assertEqual(shown('/a+b 1.htdocs/page#.html', start), page)
        self.assertEqual(shown('/x.css', start), 'own')
        self.assertEqual(shown('/%20.css', 'a.htdocs/%2520.css'), 'percent')
        self.assertEqual(shown('/common/y.css', '%2e%2e/secret'), 'none')
        for none in shown('/../secret'), shown('/a.htdocs'), shown('/'), shown('/a.htdocs/index.html', kind=2), shown('/common/y.css', 'b.htdocs/index.html'):
            self.assertEqual(none, 'none')

    def test_every_program(self):
        """The programs of an application import with it: one the update patches, one only the update has (a whole NCA), one the update leaves as it was. A program
        that cannot be read is left out and the game still imports"""
        common = b'unchanged from base'.ljust(8192, b'!')
        old = fx.section(0, fx.romfs({'kept': common, 'which': b'old'}))
        after = lambda name: fx.romfs({'kept': common, 'which': name})
        whole = lambda n, name, tid=None: fx.nca([exefs(name, tid or fx.TID + n), fx.section(0, fx.romfs({'which': name}))], fx.TID + n, 0)
        base = archive(fx.nca([exefs(b'game v0'), old], fx.TID, 0), others={1: fx.nca([exefs(b'one v0', fx.TID + 1), old], fx.TID + 1, 0), 3: whole(3, b'three v0')})
        patch = archive(patch_program(exefs(b'game v1'), old[1], after(b'game v1')), True, 65536, others={
            1: patch_program(exefs(b'one v1', fx.TID + 1), old[1], after(b'one v1'), tid=fx.TID + 1), 2: whole(2, b'two v1'), 4: whole(4, b'four', fx.TID + 0x2004)})
        for name, parts, want in [('base', base, {'base': b'game v0', 'program/1': b'one v0', 'program/3': b'three v0'}),
                                  ('both', base + patch, {'update/65536': b'game v1', 'program/1': b'one v1', 'program/2': b'two v1', 'program/3': b'three v0'})]:
            with self.subTest(name):
                package = fx.nup.open_nup(self.convert(self.write(name + '.nsp', fx.pfs0(parts))))
                self.assertEqual({p.selector for p in package.packages}, set(want))
                for selector, code in want.items():
                    self.assertEqual(package.read(package.node(selector + '/exefs/main')), code)
                    self.assertEqual(package.read(package.node(selector + '/romfs/which')), b'old' if code in (b'game v0', b'one v0') else code)

    def sizes(self, path, version):
        return subprocess.check_output(self.java + ['sizes', str(path), str(version)], text=True).strip()

    def test_control_sizes(self):
        program = fx.nca([exefs(b'main'), fx.section(0, fx.romfs(fx.GAME0))], fx.TID, 0)
        source = self.write('base.nsp', fx.pfs0(archive(program, shown='1.0.0')))
        output = self.convert(source)
        n = fx.nup.open_nup(output)
        offset, length = fx.nup.PKG.unpack_from(n.toc, n.o_pkg)[9:11]
        control = [b for t, b in nup_meta.records(output.read_bytes()[offset:offset + length]) if t == 2]
        fx.nsp_extract.extract(source, self.dir / 'dump', say=lambda *a: None)
        expected = (self.dir / 'dump/base/control/control.nacp').read_bytes()
        self.assertEqual(len(control), 1)
        self.assertEqual(control[0], expected)
        sizes = 'DM_NACP_SIZES=4096,8192,16384,32768,65536,131072,262144,524288,1024,2048,3072,7|1.0.0'
        self.assertEqual(self.sizes(output, 0), sizes)
        self.assertEqual(self.sizes(source, 0), sizes)

    def test_old_conversion_without_control(self):
        old = self.nup_split('previous') / 'game.nup'
        nup_meta.set_meta(str(old), None, None, 'Example Game', '1.0.0', None)
        before = old.read_bytes()
        self.assertEqual(self.sizes(old, 0), 'null|1.0.0')
        self.assertEqual(old.read_bytes(), before)

    def test_update_keeps_its_own_version(self):
        """The version an import stores is the update's; one without control data has the base's name but not its version"""
        before = fx.section(0, fx.romfs({'kept': b'unchanged from base'.ljust(8192, b'!')}))
        after = fx.romfs({'kept': b'unchanged from base'.ljust(8192, b'!'), 'last': b'v1'})
        base = archive(fx.nca([exefs(b'v0'), before], fx.TID, 0), shown='1.0.0')
        basefile = self.write('base.nsp', fx.pfs0(base))
        self.assertEqual(fx.nup.open_nup(self.convert(basefile)).display_version('base'), '1.0.0')
        for shown in ('1.3.3', None):
            with self.subTest(shown=shown):
                patch = self.write('update.nsp', fx.pfs0(archive(patch_program(exefs(b'v1'), before[1], after), True, 65536, shown=shown)))
                output = self.convert(patch, base=basefile)
                self.assertEqual(fx.nup.open_nup(output).display_version('update/65536'), shown)
                sizes, version = self.sizes(output, 65536).split('|')
                self.assertEqual(version, shown or 'null')
                self.assertEqual(sizes, 'DM_NACP_SIZES=4096,8192,16384,32768,65536,131072,262144,524288,1024,2048,3072,7' if shown else 'null')
                self.assertIn(b'Example Game', output.read_bytes())

    def test_update_inherits_exefs(self):
        common = b'unchanged from base'.ljust(8192, b'!')
        before = fx.section(0, fx.romfs({'kept': common, 'last': b'v0'}))
        after = fx.romfs({'kept': common, 'last': b'v1'})
        base = archive(fx.nca([exefs(b'base main'), before], fx.TID, 0))
        update = archive(patch_program(None, before[1], after), True, 65536)
        source = self.write('update.nsp', fx.pfs0(update))
        original = self.write('base.nsp', fx.pfs0(base))
        keys = self.write('prod.keys', Fixture().keys().encode())
        file = self.dir / 'updated.nup'
        subprocess.run(self.java + ['installed-update', str(original), str(source), str(keys),
                                    str(self.dir / 'installed.nup'), str(file)], check=True)
        game = fx.nup.open_nup(file)
        self.assertEqual(game.read(game.node('update/65536/exefs/main')), b'base main')
        self.assertEqual(game.read(game.node('update/65536/romfs/last')), b'v1')

    def test_update_picked_first_or_last(self):
        """An update picked before its game asks for that game by its ID, writes nothing, and then gives the same package as one picked after the game"""
        before = fx.section(0, fx.romfs({'kept': b'unchanged from base'.ljust(8192, b'!')}))
        after = fx.romfs({'kept': b'unchanged from base'.ljust(8192, b'!'), 'last': b'v1'})
        base = self.write('base.nsp', fx.pfs0(archive(fx.nca([exefs(b'v0'), before], fx.TID, 0))))
        update = self.write('update.nsp', fx.pfs0(archive(patch_program(exefs(b'v1'), before[1], after), True, 65536)))
        keys = self.write('prod.keys', Fixture().keys().encode())
        early, first, last = (self.dir / (n + '.nup') for n in ('early', 'first', 'last'))
        (self.dir / 'away').mkdir()   # with its game nowhere near it
        r = subprocess.run(self.java + ['import', shutil.copy(update, self.dir / 'away'), str(keys), '-', '-', str(early)], capture_output=True, text=True)
        self.assertIn('BaseNeeded', r.stderr)
        self.assertIn('%016X' % fx.TID, r.stderr.upper())
        self.assertFalse(early.exists())
        subprocess.run(self.java + ['import', str(update), str(keys), '-', str(base), str(first)], check=True)
        subprocess.run(self.java + ['installed-update', str(base), str(update), str(keys), str(self.dir / 'installed.nup'), str(last)], check=True)
        self.assertEqual(first.read_bytes(), last.read_bytes())
        game = fx.nup.open_nup(first)
        self.assertEqual(game.read(game.node('update/65536/romfs/last')), b'v1')
        self.assertIn(b'unchanged from base', game.read(game.node('update/65536/romfs/kept')))

    def game(self, source, error=None, free=-1):
        """An import of a game that is not on the list yet → (its package, what it printed)"""
        keys = self.write('prod.keys', Fixture().keys().encode())
        out = self.dir / 'out'
        out.mkdir(exist_ok=True)
        output = out / 'game.nup'
        output.unlink(missing_ok=True)
        r = subprocess.run(self.java + ['game', str(source), str(keys), str(output), str(free)], capture_output=True, text=True)
        self.assertEqual(r.returncode != 0, bool(error), r.stderr)
        self.assertEqual([p.name for p in out.iterdir()], [] if error else ['game.nup'])
        if error:
            self.assertIn(error, r.stdout)
            return None, r.stdout
        return fx.nup.open_nup(output), r.stdout

    def parts_of_a_game(self, cartridge=True):
        """A game, two updates of it and a DLC, each an archive of its own: {name: bytes}"""
        common = b'unchanged from base'.ljust(8192, b'!')
        before = fx.section(0, fx.romfs({'kept': common, 'last': b'v0'}))
        update = lambda n: fx.pfs0(archive(patch_program(exefs(b'v%d' % n), before[1], fx.romfs({'kept': common, 'last': b'v%d' % n})), True, 65536 * n))
        game = archive(fx.nca([exefs(b'v0'), before], fx.TID, 0))
        return {'game.xci' if cartridge else 'game.nsp': xci(game) if cartridge else fx.pfs0(game),
                'update1.nsp': update(1), 'update2.nsp': update(2),
                'dlc.nsp': fx.build('dlc', fx.DLC, 0, fx.DLCT)}

    def folder(self, name, files):
        d = self.dir / name
        d.mkdir()
        for n, data in files.items():
            (d / n).parent.mkdir(exist_ok=True)
            (d / n).write_bytes(data)
        return d

    def test_files_of_one_game_beside_each_other(self):
        """Whichever of them is picked, whatever they are called: the game comes with its newest update and its DLC"""
        parts = self.parts_of_a_game()
        other = fx.build('game', fx.TID + 0x10000, 0, fx.GAME0)
        files = {'A.bin': parts['game.xci'], 'B.xci': parts['update1.nsp'], 'C': parts['update2.nsp'], 'D.nsp': parts['dlc.nsp'], 'another game.nsp': other, 'notes.txt': b'x' * 5000}
        folder = self.folder('mixed', files)
        for picked in 'A.bin', 'B.xci', 'C', 'D.nsp':
            with self.subTest(picked=picked):
                game, said = self.game(folder / picked)
                self.assertTrue({p.selector for p in game.packages} >= {'update/131072', f'addon/{fx.DLC:016x}'}, said)
                self.assertEqual(game.read(game.node('update/131072/exefs/main')), b'v2')
                self.assertEqual(game.read(game.node('update/131072/romfs/last')), b'v2')
                self.assertNotIn('another game', said)
                self.assertNotIn('left out', said)

    def test_a_missing_update_or_a_damaged_part_does_not_stop_the_game(self):
        parts = self.parts_of_a_game()
        game, said = self.game(self.folder('alone', {'game.xci': parts['game.xci']}) / 'game.xci')
        self.assertEqual([p.selector for p in game.packages], ['base'])
        broken = lambda name, at: parts[name][:at] + bytes([parts[name][at] ^ 1]) + parts[name][at + 1:]
        for name, want in ('update2.nsp', {'base'}), ('dlc.nsp', {'update/131072'}):
            for cut in (False, True):
                with self.subTest(damaged=name, cut=cut):
                    at = parts[name].index(b'dlc data' * 9) if name == 'dlc.nsp' else 0x1400
                    bad = parts[name][:-600] if cut else broken(name, at)
                    folder = self.folder(f'{name}-{cut}', {'game.xci': parts['game.xci'], 'update2.nsp': parts['update2.nsp'], 'dlc.nsp': parts['dlc.nsp']} | {name: bad})
                    game, said = self.game(folder / 'game.xci')
                    self.assertTrue(want <= {p.selector for p in game.packages}, (said, [p.selector for p in game.packages]))
        folder = self.folder('game-cut', {'game.xci': parts['game.xci'][:-600], 'dlc.nsp': parts['dlc.nsp']})
        self.game(folder / 'game.xci', 'said This file is incomplete or damaged.')

    def test_split_files(self):
        """A dump cut for a FAT32 card: a folder of parts, or files that count up; any part may be picked, and a missing one is named"""
        card = bytes(self.parts_of_a_game()['game.xci'])
        cuts = [card[i:i + 9000] for i in range(0, len(card), 9000)]
        self.assertGreater(len(cuts), 2)
        want = self.game(self.folder('whole', {'game.xci': card}) / 'game.xci')[0]
        for label, name in ('folder', 'game.xci/%02d'), ('xc', 'game.xc%d'), ('dots', 'game.xci.%02d'), ('one', 'game.xci.%03d'):
            first = int(label == 'one')
            folder = self.folder('split-' + label, {name % (i + first): c for i, c in enumerate(cuts)})
            for pick in [folder / 'game.xci'] if label == 'folder' else [folder / (name % (first + i)) for i in range(2)]:
                with self.subTest(label=label, pick=pick.name):
                    self.assertEqual(self.game(pick)[0].read(want.node('base/romfs/kept')), want.read(want.node('base/romfs/kept')))
            self.assertEqual(self.inputs(folder)[1], [min(folder.iterdir()).name])
            gone = folder / (name % (first + 1))
            gone.unlink()
            pick = folder / 'game.xci' if label == 'folder' else folder / (name % first)
            r = subprocess.run(self.java + ['game', str(pick), str(self.write('prod.keys', Fixture().keys().encode())), str(self.dir / 'none.nup')], capture_output=True, text=True)
            self.assertIn(f'part {first + 1} of this split file is missing', r.stderr)

    @unittest.skipUnless(shutil.which('zstd'), 'zstd fixture encoder required')
    def test_too_little_space_is_said_before_anything_is_written(self):
        reserve = 2 << 30   # CopyPlan.RESERVE
        original = fx.build('game', fx.TID, 0, {'blob': b'0123456789abcdef' * 19000}, encode=Fixture().encrypt)
        items = entries(original)
        files = {'plain.xci': xci(items), 'packed.nsz': fx.pfs0([(items[0][0][:-1] + 'z', ncz(items[0][1], True))] + items[1:])}
        for name, data in files.items():
            with self.subTest(name):
                source = self.folder(name + '-space', {name: data}) / name
                _, said = self.game(source, 'needs ', free=reserve + 200000)
                needs = int(said.split('needs ')[1].split()[0])
                self.assertGreater(needs, 300000 * (2 if name == 'packed.nsz' else 1))   # a packed one is unpacked first
                self.game(source, free=reserve + 2 * needs)

    def inputs(self, folder):
        lines = subprocess.run(self.java + ['inputs', str(folder)], capture_output=True, text=True, check=True).stdout.splitlines()
        return [l for l in lines if not l.startswith('lists ')], [l[6:] for l in lines if l.startswith('lists ')]

    def test_the_content_tells_a_file_not_its_name(self):
        parts = self.parts_of_a_game()
        card, nsp = bytes(parts['game.xci']), fx.build('game', fx.TID, 0, fx.GAME0)
        nup = self.convert(self.write('source.nsp', nsp)).read_bytes()
        full = bytes(0x1000) + card   # a card image with the card's key area before it
        folder = self.folder('names', {'a.nsp': card, 'b.NUP': nup, 'c.xci': nup, 'd': nup, 'e.nup.txt': nsp, 'f.xci': full, 'g.jpg': b'\xff\xd8' + bytes(9000), 'h.nsz': nsp,
                                       'Game 1': nup, 'Game 2': nup})
        self.assertEqual(self.inputs(folder)[0], ['Game 1 NUP as Game 1.nup', 'Game 2 NUP as Game 2.nup', 'a.nsp XCI import as a.nsp.xci', 'b.NUP NUP as b.nup', 'c.xci NUP as c.xci.nup',
                                                  'd NUP as d.nup', 'e.nup.txt NSP as e.nup.txt.nsp', 'f.xci XCI import as f.xci', 'g.jpg OTHER as g.jpg', 'h.nsz NSP import as h.nsz'])
        self.assertEqual(self.inputs(folder)[1], ['Game 1', 'Game 2', 'a.nsp', 'b.NUP', 'c.xci', 'd', 'e.nup.txt', 'f.xci', 'h.nsz'])
        self.assertEqual([p.selector for p in self.game(self.folder('key-area', {'f.xci': full}) / 'f.xci')[0].packages], ['base'])

    @unittest.skipUnless(shutil.which('zstd'), 'zstd fixture encoder required')
    def test_ncz(self):
        game = {'blob': b'0123456789abcdef' * 19000}
        original = fx.build('game', fx.TID, 0, game, encode=Fixture().encrypt)
        expected = self.convert(self.write('game.nsp', original)).read_bytes()
        items = entries(original)
        for blocks in (False, True):
            compressed = ncz(items[0][1], blocks)
            def wrap(payload):
                return [(items[0][0][:-1] + 'z', payload)] + items[1:]
            self.assertEqual(self.convert(self.write('game.nsz', fx.pfs0(wrap(compressed)))).read_bytes(), expected)
            self.assertEqual(self.convert(self.write('game.xcz', xci(wrap(compressed)))).read_bytes(), expected)
            self.convert(self.write('cut.nsz', fx.pfs0(wrap(compressed[:-1]))), 'NCZ')
            if blocks:
                # Damage a raw block. The framing and lengths remain valid.
                corrupt = bytearray(compressed)
                count, = struct.unpack_from('<I', corrupt, 0x4050 + 12)
                corrupt[0x4050 + 24 + 4 * count] ^= 1
                self.convert(self.write('corrupt.nsz', fx.pfs0(wrap(corrupt))), 'content ID mismatch')
            wrong = bytearray(compressed)
            struct.pack_into('<Q', wrong, 0x4018, 2**64-1)
            self.convert(self.write('bad.nsz', fx.pfs0(wrap(wrong))), 'extent')

    def line(self, games, *inputs, end=-1, base='-'):
        """Import's line of files in a process of its own, ended without a word at step end → (whether it was ended, what it printed)"""
        keys = self.write('prod.keys', Fixture().keys().encode())
        r = subprocess.run(self.java + ['line', str(games), str(keys), str(base), str(end), *map(str, inputs)], capture_output=True, text=True)
        self.assertIn(r.returncode, (0, 9), r.stderr)
        return r.returncode == 9, r.stdout.splitlines()

    def made(self, games, said):
        """The finished games that Home is given; nothing else may be left"""
        names = sorted(l[5:] for l in said if l.startswith('made '))
        self.assertEqual(sorted(p.name for p in games.iterdir()), names)
        return sorted((games / n).read_bytes() for n in names)

    def every_end(self, *inputs, least):
        """The app ends at every step in turn. The next start makes the same games as a run nobody disturbed"""
        whole = self.folder('undisturbed', {})
        ended, said = self.line(whole, *inputs)
        self.assertFalse(ended)
        want = self.made(whole, said)
        self.assertTrue(want)
        cut = 0
        while True:
            games = self.folder(f'ended-{cut}', {})
            ended, said = self.line(games, *inputs, end=cut)
            if not ended: break
            with self.subTest(end=cut):
                self.assertFalse([p.name for p in games.iterdir() if p.name != '.import.part' and p.suffix != '.nup'])
                said = self.line(games)[1]
                self.assertEqual(self.made(games, said), want, said)
            shutil.rmtree(games)
            cut += 1
        self.assertGreater(cut, least)
        return want

    @unittest.skipUnless(shutil.which('zstd'), 'zstd fixture encoder required')
    def test_an_import_goes_on_after_the_app_was_ended_at_any_step(self):
        content = {f'part{i}': bytes([i]) * 9000 + hashlib.sha256(bytes([i])).digest() * 900 for i in range(4)}
        items = entries(fx.build('game', fx.TID, 0, content, encode=Fixture().encrypt))
        for blocks in (True, False):
            files = {'game.nsz': fx.pfs0([(items[0][0][:-1] + 'z', ncz(items[0][1], blocks))] + items[1:]), 'other.xci': xci(entries(fx.build('game', fx.TID + 0x10000, 0, fx.GAME0)))}
            folder = self.folder(f'sources-{blocks}', files)
            shutil.rmtree(self.dir / 'undisturbed', ignore_errors=True)
            self.assertEqual(len(self.every_end(folder / 'game.nsz', folder / 'other.xci', least=8)), 2)

    @unittest.skipUnless(shutil.which('zstd'), 'zstd fixture encoder required')
    def test_an_import_that_goes_on_uses_what_is_there(self):
        content = {f'part{i}': bytes([65 + i]) * 60000 for i in range(4)}
        items = entries(fx.build('game', fx.TID, 0, content, encode=Fixture().encrypt))
        folder = self.folder('sources', {'game.nsz': fx.pfs0([(items[0][0][:-1] + 'z', ncz(items[0][1], True))] + items[1:]), 'game.xci': xci(items)})
        want = self.made(whole := self.folder('undisturbed', {}), self.line(whole, folder / 'game.xci')[1])[0]
        # The written game: its bytes before the mark are not made again, which only a changed one can show
        for end in range(3, 40):
            games = self.folder(f'game-{end}', {})
            self.assertTrue(self.line(games, folder / 'game.xci', end=end)[0])
            output, mark = games / '.import.part/game', games / '.import.part/game.mark'
            if mark.is_file(): break
        reached = int(mark.read_text().split()[1])
        self.assertGreaterEqual(reached, 20000)
        data = bytearray(output.read_bytes()); at = data.index(b'A' * 64); self.assertLess(at + 64, reached); data[at] = ord('Z')
        output.write_bytes(data[:reached] + b'never on the storage')
        have = self.made(games, self.line(games)[1])[0]
        self.assertEqual((have[at], len(have)), (ord('Z'), len(want)))
        self.assertEqual(have[at + 1:reached], want[at + 1:reached]); self.assertEqual(have[reached:], want[reached:])
        # Another file never takes over what is there for this one
        games = self.folder('changed', {})
        source = folder / 'changed.xci'; source.write_bytes((folder / 'game.xci').read_bytes())
        self.assertTrue(self.line(games, source, end=end)[0])
        source.write_bytes(xci(entries(fx.build('game', fx.TID, 0, {n: d.lower() for n, d in content.items()}, encode=Fixture().encrypt))))
        self.assertEqual(fx.nup.open_nup(games / self.line(games)[1][-1][5:]).read(fx.nup.open_nup(next(games.glob('*.nup'))).node('base/romfs/part0')), b'a' * 60000)
        # The unpacked member: kept by its content's hash, so one the storage lost bytes of is made again
        for damage in (False, True):
            games = self.folder(f'packed-{damage}', {})
            self.assertTrue(self.line(games, folder / 'game.nsz', end=8)[0])
            kept, = (games / '.import.part').glob('*.ncz')
            self.assertGreater(kept.stat().st_size, 0x8000)
            if damage: kept.write_bytes(bytes(kept.stat().st_size))
            self.assertEqual(self.made(games, self.line(games)[1]), [want])

    def test_import_after_power_loss_with_a_full_length_zeroed_file(self):
        # A standalone add-on has no executable header to catch the missing payload.
        source = self.write('dlc.nsp', fx.build('dlc', fx.DLC, 0, {'part0': b'A' * 60000, 'part1': b'B' * 60000}))
        whole = self.folder('whole', {})
        want, = self.made(whole, self.line(whole, source)[1])
        for end in range(3, 40):
            games = self.folder(f'cut-{end}', {})
            self.assertTrue(self.line(games, source, end=end)[0])
            work = games / '.import.part'
            if (work / 'game.mark').is_file(): break
        output = work / 'game'
        reached = int((work / 'game.mark').read_text().split()[1])
        self.assertTrue(b'A' * 64 in output.read_bytes()[:reached])
        output.write_bytes(bytes(output.stat().st_size))   # length and the separate checkpoint survived
        said = self.line(games)[1]
        actual, = self.made(games, said)
        self.assertEqual(actual.count(b'A' * 64), want.count(b'A' * 64), said)
        self.assertEqual(actual, want)

    def test_an_import_that_never_gets_further_is_given_up(self):
        source = self.write('game.xci', self.parts_of_a_game()['game.xci'])
        games = self.folder('stuck', {})
        self.assertTrue(self.line(games, source, end=0)[0])
        for start in range(3): self.assertTrue(self.line(games, end=0)[0])
        ended, said = self.line(games)
        self.assertEqual((ended, said, list(games.iterdir())), (False, ['given up'], []))

    def test_giving_up_one_file_keeps_the_others(self):
        parts = self.parts_of_a_game()
        first, second = self.write('first.xci', parts['game.xci']), self.write('second.xci', bytes(xci(entries(fx.build('game', fx.TID + 0x10000, 0, fx.GAME0)))))
        games = self.folder('stuck-two', {})
        self.assertTrue(self.line(games, first, second, end=0)[0])
        for start in range(3): self.assertTrue(self.line(games, end=0)[0])
        said = self.line(games)[1]
        self.assertEqual(said[:2], ['given up', 'makes second.xci'])
        self.assertEqual(len(self.made(games, said)), 1)

    def test_a_game_is_kept_when_the_line_cannot_be_written(self):
        source = self.write('game.xci', self.parts_of_a_game()['game.xci'])
        games = self.folder('full', {})
        self.assertEqual(len(self.made(games, self.line(games, 'full', source)[1])), 1)

    def test_a_whole_folder_at_once(self):
        """Add game on a folder of games: each once, with its update and DLC, the ones that are read in place left as they are, a damaged one named; also when the app ends"""
        parts = self.parts_of_a_game()
        card = bytes(xci(entries(fx.build('game', fx.TID + 0x10000, 0, fx.GAME0))))
        nup = self.convert(self.write('source.nsp', fx.build('game', fx.TID + 0x20000, 0, fx.GAME0))).read_bytes()
        folder = self.folder('all', {'1 update.nsp': parts['update2.nsp'], '2 dlc.nsp': parts['dlc.nsp'], '3.xci': parts['game.xci'], 'cut.xc0': card[:9000], 'cut.xc1': card[9000:],
                                     'ready.nup': nup, 'broken.xci': card[:-600], 'readme.txt': b'hello'})
        games = self.folder('made', {})
        said = self.line(games, folder)[1]
        self.assertIn('as it is ready.nup', said)
        self.assertEqual([l.split(':')[0] for l in said if l.startswith('problem ')], ['problem broken.xci'], said)
        have = [fx.nup.open_nup(games / l[5:]) for l in said if l.startswith('made ')]
        found = sorted(sorted(p.selector for p in g.packages) for g in have)
        self.assertEqual(len(have), 2, said)
        self.assertEqual({l for l in said if l.startswith('instead of ')}, {'instead of 1 update.nsp + 2 dlc.nsp + 3.xci', 'instead of cut.xc0'})
        self.assertTrue(any({'update/131072', f'addon/{fx.DLC:016x}'} <= set(f) for f in found), found)
        (folder / 'broken.xci').unlink()
        self.assertEqual(len(self.every_end(folder, least=6)), 2)

    def test_originals_stay_when_something_was_left_out(self):
        parts = self.parts_of_a_game()
        dlc = bytearray(parts['dlc.nsp'])
        dlc[-1] ^= 1
        folder = self.folder('damaged', {'game.xci': parts['game.xci'], 'dlc.nsp': dlc})
        said = self.line(self.folder('made', {}), folder / 'game.xci')[1]
        self.assertEqual([l.split()[0] for l in said], ['makes', 'made'], said)

    def test_title_keys(self):
        blob = fx.build('dlc', fx.DLC, 0, fx.DLCT, encode=Fixture().encrypt)
        source = self.write('dlc.nsp', blob)
        self.convert(source, 'No matching ticket')
        wrapped = aes('ecb', Fixture.titlekek, Fixture.section).hex()
        for value in ('invalid', wrapped):
            keys = self.write('title.keys', (Fixture.rights(fx.DLC).hex() + ' = ' + value).encode())
            output = self.convert(source, 'Invalid length' if value == 'invalid' else None, title=keys)
            if value == wrapped:
                package = fx.nup.open_nup(output)
                self.assertEqual(package.read(package.node(f'addon/{fx.DLC:016x}/romfs/dlc.bin')), fx.DLCT['dlc.bin'])

        valid = keys.read_bytes() + b'\n  ; comment\r\n\t# another\n \t\n'
        self.convert(source, title=self.write('title.keys', valid))
        self.convert(source, 'Invalid title.keys entry', title=self.write('title.keys', valid + b'missing delimiter # comment'))


if __name__ == '__main__':
    unittest.main()
