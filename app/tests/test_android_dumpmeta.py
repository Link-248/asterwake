"""A folder dump's control data and other programs in the Android launcher, on the JVM (Nacp, DumpLayout.controlDir and DumpLayout.programDir with
app/src/jvmtest's DumpMetaJvmTest), and prepare/formats/nacp.py on the same control data: the title, publisher and display version in the phone's language (a
compressed title area too), the icon of that language, else American English's, else any; the newest version's control/ in the console's and the flattened
layout; the name and icon of each kind of dump (DumpLayout.details: a folder, a .nup with an update beside it, a split source's program); program 1 at program/1/, program1/ or Yoink's switch2/. Skipped without a JDK (the nacp.py part runs without one)."""
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/DumpMetaJvmTest.java'
sys.path[:0] = [str(REPO), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
import nacp  # noqa: E402
import nup_meta  # noqa: E402

STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_FPS_PLANS = "";
    public static final String NX_PROFILES = "040015100B514001\\tSuper Mario Bros. Wonder - Nintendo Switch 2 Edition\\t0\\tabcdef012345\\t327680 main=aa";
    public static final String NX_DMSH_VK_CHAIN = "c0ffee000001", NX_DMSH_VK_ABI = "abc123abc123";
}
'''


def nacp_bytes(titles, version, compressed=False):
    """A control.nacp: {language index: (name, publisher)}, the display version at 0x3060; compressed: the title area as newer SDKs keep it (u16 size, raw deflate of 32 entries)"""
    area = bytearray(0x300 * (32 if compressed else 16))
    for i, (n, p) in titles.items():
        area[i * 0x300:i * 0x300 + len(n.encode())] = n.encode()
        area[i * 0x300 + 0x200:i * 0x300 + 0x200 + len(p.encode())] = p.encode()
    b = bytearray(0x4000)
    if compressed:
        c = zlib.compressobj(9, zlib.DEFLATED, -15); z = c.compress(bytes(area)) + c.flush()
        struct.pack_into('<H', b, 0, len(z)); b[2:2 + len(z)] = z
    else: b[:0x3000] = area
    b[0x3060:0x3060 + len(version)] = version.encode()
    return bytes(b)


def control(d, titles, version, icons=(), compressed=False):
    d.mkdir(parents=True, exist_ok=True)
    (d / 'control.nacp').write_bytes(nacp_bytes(titles, version, compressed))
    for lang, size in icons: (d / f'icon_{lang}.dat').write_bytes(b'\xff\xd8' + b'\0' * (size - 2))
    return d


def npdm(tid):   # a main.npdm: META with its ACI0 at 0x80, the program ID at ACI0+0x10 (Pack.programId)
    d = bytearray(0x100); d[:4] = b'META'; struct.pack_into('<II', d, 0x70, 0x80, 0x20); d[0x80:0x84] = b'ACI0'; struct.pack_into('<Q', d, 0x90, tid)
    return bytes(d)


def program(d, tid=None):
    (d / 'exefs').mkdir(parents=True); (d / 'exefs/main.npdm').write_bytes(b'META' if tid is None else npdm(tid)); (d / 'romfs').mkdir()
    if tid is not None: (d / 'exefs/main').write_bytes(b'NSO0' + bytes(0x100))


class NacpPy(unittest.TestCase):
    def test_name_publisher_version(self):
        with tempfile.TemporaryDirectory() as t:
            f = control(Path(t) / 'c', {0: ('Game', 'Studio'), 2: ('ゲーム', 'スタジオ')}, '1.2.1', compressed=True) / 'control.nacp'
            self.assertEqual((nacp.name(f), nacp.publisher(f), nacp.version(f)), ('Game', 'Studio', '1.2.1'))
            g = control(Path(t) / 'd', {3: ('Jeu', 'Studio FR')}, '2.0') / 'control.nacp'   # no American English entry: the first with a name
            self.assertEqual((nacp.name(g), nacp.publisher(g)), ('Jeu', 'Studio FR'))


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class DumpMetaJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='dumpmeta_'))
        (cls.tmp / 'stub').mkdir()
        (cls.tmp / 'stub/BuildConfig.java').write_text(STUB)
        srcs = [SRC / f'{n}.java' for n in ('Nacp', 'BuildCheck', 'DumpLayout', 'RomfsCheck', 'Nup', 'Npdm', 'Nsp', 'Pace', 'NspCrypto', 'Zstd', 'Pack', 'Frontend', 'Profile', 'VersionExtras', 'ShaderLibs', 'ShaderFailures', 'Streams')]
        r = subprocess.run(['javac', '-Xlint:all,-try', '-Werror', '-encoding', 'UTF-8', '-d', str(cls.tmp / 'classes'), str(WORDS), *map(str, srcs), str(TEST), str(cls.tmp / 'stub/BuildConfig.java')],
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *a):
        r = subprocess.run(['java', '-Dstdout.encoding=UTF-8', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.DumpMetaJvmTest', *map(str, a)],
                           capture_output=True, text=True, encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.strip()

    def test_languages(self):
        d = self.tmp / 'langs'
        n = control(d / 'base' / 'control', {0: ('Game', 'Studio')}, '1.0') / 'control.nacp'
        self.assertEqual(self.java('languages', d), 'null')   # no flag: unknown, no limit
        b = bytearray(n.read_bytes()); struct.pack_into('<I', b, 0x302C, 1 << 0 | 1 << 2 | 1 << 15 | 1 << 17); n.write_bytes(b)
        self.assertEqual(self.java('languages', d), 'en-US ja pt-BR th')
        n.write_bytes(b[:0x3000])
        self.assertEqual(self.java('languages', d), 'null')

    def test_nacp(self):
        d = self.tmp / 'nacp'
        c = control(d / 'a', {0: ('Game', 'Studio'), 2: ('ゲーム', 'スタジオ')}, '1.2.1', [('AmericanEnglish', 100), ('Japanese', 200)], compressed=True)
        self.assertEqual(self.java('nacp', c, 'en-US'), 'Game|Studio|1.2.1|100')
        self.assertEqual(self.java('nacp', c, 'ja-JP'), 'ゲーム|スタジオ|1.2.1|200')   # the phone's language, its icon
        self.assertEqual(self.java('nacp', c, 'de-DE'), 'Game|Studio|1.2.1|100')   # no German entry or icon: American English's
        u = control(d / 'b', {3: ('Jeu', 'Studio FR')}, '2.0', [('French', 50)])   # uncompressed; no American English: the first entry and any icon
        self.assertEqual(self.java('nacp', u, 'en-US'), 'Jeu|Studio FR|2.0|50')
        self.assertEqual(self.java('nacp', d / 'none', 'en-US'), 'null')

    def test_control_dir(self):
        k = self.tmp / 'console'   # the console's layout: the newest version's program/0/control
        program(k / 'base/program/0'); program(k / 'updates/65536/program/0'); program(k / 'updates/131072/program/0')
        control(k / 'base/program/0/control', {0: ('Game', 'S')}, '1.0.0')
        control(k / 'updates/65536/program/0/control', {0: ('Game', 'S')}, '1.0.1')
        self.assertEqual(self.java('control', k), 'updates/65536/program/0/control')   # 131072 has no control/: the newest that has one
        f = self.tmp / 'flat'   # the flattened layout: <version>/control
        program(f / 'base', 0x0100000000CC0000); program(f / 'updates/65536', 0x0100000000CC0000); control(f / 'updates/65536/control', {0: ('Game', 'S')}, '1.0.1')
        self.assertEqual(self.java('control', f), 'updates/65536/control')
        self.assertEqual(self.java('control', self.tmp / 'nothing'), '-')

    def test_damaged_parts(self):
        """A damaged name or icon gives way to another language's, then to the version before; it never shows as text or stops the read"""
        d = self.tmp / 'damaged'; program(d / 'base'); program(d / 'updates/65536')
        control(d / 'base/control', {0: ('Old', 'S')}, '1.0.0', [('AmericanEnglish', 70)])
        u = control(d / 'updates/65536/control', {0: ('Bad', 'S'), 2: ('ゲーム', 'S')}, '1.1.0', [('Japanese', 80)])
        b = bytearray((u / 'control.nacp').read_bytes()); b[0:3] = b'\xff\xfe\x01'; (u / 'control.nacp').write_bytes(b)
        (u / 'icon_AmericanEnglish.dat').write_bytes(b'not a picture')
        self.assertEqual(self.java('details', d, 'en-US'), 'ゲーム|S|1.1.0|80')
        (u / 'icon_Japanese.dat').write_bytes(b''); (u / 'control.nacp').write_bytes(b'\x07')
        self.assertEqual(self.java('details', d, 'en-US'), 'Old|S|null|70')   # the base's name and icon, not its version
        self.assertEqual(self.java('details', self.tmp / 'nothing', 'en-US'), 'null')

    def nup(self, out, tid, name, version, icon, shown=None):   # a .nup of one version (0: the base), with its meta block
        src = out.parent / (out.stem + '-src'); program(src / (f'updates/{version}' if version else 'base'), tid)
        (src / (f'updates/{version}' if version else 'base') / 'romfs/a').write_bytes(b'a')
        subprocess.run([sys.executable, str(REPO / 'prepare/formats/nup_pack.py'), '--raw', str(src), str(out)], check=True, capture_output=True)
        nup_meta.set_meta(str(out), None, icon and b'\xff\xd8' + b'\0' * (icon - 2), name, f'1.{version >> 16}' if shown is None else shown or None, None)

    def test_nup_and_the_update_beside_it(self):
        d = self.tmp / 'nups/g'; d.mkdir(parents=True)
        self.nup(d / 'game.nup', 0x0100000000AA0000, 'Game', 0, 100)
        self.assertEqual(self.java('details', d / 'game.nup', 'en-US'), 'Game|None|1.0|100'.replace('None', 'null'))
        key = self.java('key', d / 'game.nup')
        self.nup(d / 'other.nup', 0x0100000000BB0000, 'Other', 131072, 90)   # another game's update: not this one's
        self.nup(d / 'update.nup', 0x0100000000AA0000, 'Game: Complete', 65536, None)
        self.assertNotEqual(self.java('key', d / 'game.nup'), key)   # Home reads it again
        self.assertEqual(self.java('details', d / 'game.nup', 'en-US'), 'Game: Complete|null|1.1|100')   # the update's name, the base's icon
        self.assertEqual(self.updates(d / 'game.nup'), ['update: Update 1.1'])

    def test_converted_game_keeps_its_details(self):
        """A .nup converted to NX is gone: its recovery index (header, table, meta blocks: nx_restore.rs) still gives the card its icon, name and version"""
        d = self.tmp / 'converted'; d.mkdir(); f = d / 'game [v1.2.1].nup'; tid = 0x0100000000AA0000; src = d / 'src'
        for v in ('base', 'updates/65536'): program(src / v, tid); (src / v / 'romfs/a').write_bytes(b'a' * 5000)
        subprocess.run([sys.executable, str(REPO / 'prepare/formats/nup_pack.py'), '--raw', str(src), str(f)], check=True, capture_output=True)
        nup_meta.set_meta(str(f), None, b'\xff\xd8' + b'\0' * 98, 'Game', None, 'Studio')
        asks = [('details', f, 'en-US'), ('version', f, 65536), ('version', f, 0)]
        before, key = [self.java(*a) for a in asks], self.java('key', f)
        self.assertEqual(before, ['Game|Studio|null|100', '1.2.1', 'null'])
        b = f.read_bytes(); toc, size = struct.unpack_from('<QQ', b, 8); index = b[:toc + size]
        for i in range(struct.unpack_from('<I', b, 0x48)[0]):
            at, n = struct.unpack_from('<QI', b, toc + 0x30 + 0x40 * i + 0x20); index += b[at:at + n]
        f.unlink()
        with self.assertRaisesRegex(AssertionError, 'is not a file'): self.java(*asks[0])   # nothing without the index
        f.with_name(f.name + '.index').write_bytes(index)
        self.assertEqual([self.java(*a) for a in asks], before)
        self.assertNotEqual(self.java('key', f), key)

    def updates(self, dump):
        """The updates' names on the game's files page, without their details"""
        return [l.split(' — ')[0] for l in self.java('contents', dump).splitlines() if l.startswith('update')]

    def test_game_update_offer(self):
        # Exercise the card's chosen update file. Its own display version beats the file name.
        card = (SRC / 'GameChecks.java').read_text().split('// A newer version is there', 1)[1].split('// an untested build:', 1)[0]
        self.assertNotIn('R.string.state_offer', card, 'a fixed label drops the update version')
        self.assertIn('GroupsHome.playNow(gameOffer)', card)
        d = self.tmp / 'offers'
        for sub in ('base', 'updates/458752'):
            program(d / sub, 0x0100000000CC0000)
            (d / sub / 'romfs/a').write_bytes(b'a')
        unnamed, named = self.tmp / 'Game [v458752].nup', self.tmp / 'Game [v1.3.3].nup'
        subprocess.run([sys.executable, str(REPO / 'prepare/formats/nup_pack.py'), '--raw', str(d), str(unnamed)], check=True, capture_output=True)
        nup_meta.set_meta(str(unnamed), 'base', None, None, '1.0.0', None)
        shutil.copyfile(unnamed, named)
        nup_meta.set_meta(str(named), 'update/458752', None, None, '1.4.0', None)
        classes, probe = self.tmp / 'classes', self.tmp / 'Offer.java'
        probe.write_text('''package dev.nxnative.android;
import java.io.File;
class Offer {
    public static void main(String[] args) {
        System.out.println(DumpLayout.updateOffer(new File(args[0]), null, Long.parseLong(args[1])));
    }
}''')
        subprocess.run(['javac', '-cp', classes, '-d', classes, probe], check=True)
        for file, version, label in [(unnamed, 458752, 'Prepare game update'), (named, 458752, 'Prepare game update 1.4.0'),
                                     (named, -1, 'Prepare game update 1.4.0')]:
            with self.subTest(file=file.name, version=version):
                p = subprocess.run(['java', '-cp', classes, 'dev.nxnative.android.Offer', file, str(version)], capture_output=True, text=True)
                self.assertEqual((p.returncode, p.stdout.strip()), (0, label), p.stderr)

    def test_unknown_version_is_left_out(self):
        """An update that does not say its version shows none: not the base's, not its number"""
        d = self.tmp / 'unsaid'; d.mkdir()
        self.nup(d / 'game.nup', 0x0100000000CC0000, 'Game', 0, 100); self.nup(d / 'update.nup', 0x0100000000CC0000, 'Game', 65536, None, '')
        self.assertEqual(self.java('details', d / 'game.nup', 'en-US'), 'Game|null|null|100')
        self.assertEqual(self.updates(d / 'game.nup'), ['update: Update'])
        f = self.tmp / 'unsaid-folder'; program(f / 'base', 0x0100000000CC0000); program(f / 'updates/65536', 0x0100000000CC0000); control(f / 'base/control', {0: ('Game', 'S')}, '1.0.0')
        for v in ('base', 'updates/65536'): (f / v / 'romfs/a').write_bytes(b'a')
        self.assertEqual(self.java('details', f, 'en-US'), 'Game|S|null|-1')
        self.assertEqual(self.updates(f), ['update: Update'])
        control(f / 'updates/65536/control', {0: ('Game', 'S')}, '1.0.1')
        self.assertEqual(self.java('details', f, 'en-US'), 'Game|S|1.0.1|-1')
        self.assertEqual(self.updates(f), ['update: Update 1.0.1'])

    def split(self, d, assets, cut=0x90):
        """A split source: an index, two staged modules and two volumes that hold the program (.nro) with its assets across the volumes' boundary"""
        nro = bytearray(0x80); nro[0x10:0x14] = b'NRO0'; struct.pack_into('<I', nro, 0x18, len(nro))
        joined = b'zip head' + bytes(nro) + assets + b'zip tail'
        d.mkdir(parents=True)
        (d / 'game.zip.001').write_bytes(joined[:cut]); (d / 'game.zip.002').write_bytes(joined[cut:])
        for i, m in enumerate(('main', 'sdk')):
            f = d / 'stage/exefs' / m; f.parent.mkdir(parents=True, exist_ok=True)
            f.write_bytes(b'NSO0' + bytes(0x3c) + bytes([i + 1]) * 0x20 + bytes(0xa0))
        (d / 'stage/My Game.json').write_text('{"title": "0400000000AA0000", "profile": "v65536", "volumes": [%d, %d], "zip_members": {"romfs.bin.00": [1, 2], "g.nro": [\n 8,\n %d\n]}}'
                                              % (cut, len(joined) - cut, len(nro) + len(assets)))
        return d / 'stage'

    def test_split_source(self):
        icon, info = b'\xff\xd8' + bytes(60), nacp_bytes({i: ('Split Game', 'Studio') for i in range(12)}, '3.1')
        def block(at, n): return b'ASET' + bytes(4) + struct.pack('<6Q', 0x38, len(icon), at, n, 0, 0)
        good = block(0x38 + len(icon), len(info)) + icon + info
        s = self.split(self.tmp / 'split/good', good)
        self.assertEqual(self.java('details', s, 'fr-FR'), 'Split Game|Studio|3.1|62')
        self.assertEqual(self.java('label', s, self.tmp / 'split/reg').splitlines(), ['Split Game|Split Game', 'New name'])   # the pack's name is the title ID: the card's is not
        for name, assets in (('none', b''), ('short', good[:0x20]), ('outside', block(1 << 40, len(info)) + bytes(len(icon)))):
            with self.subTest(name):   # no usable assets: the index's own name
                self.assertEqual(self.java('details', self.split(self.tmp / 'split' / name, assets, cut=0x40), 'en-US'), 'My Game|null|null|-1')

    def test_folder_import_label(self):
        """An unlisted game's folder takes its control data's name; without one, main.npdm's own unless it is the SDK's default"""
        for tid, npdm_name, titled, want in ((0xAA0000, b'Application', True, 'Ein Spiel'), (0xAB0000, b'Blaster', False, 'Blaster'), (0xAC0000, b'Application', False, '0100000000AC0000')):
            with self.subTest(want):
                d = self.tmp / f'label-{tid:x}'; p = d / 'base'; program(p, 0x0100000000000000 + tid); (p / 'romfs/a').write_bytes(b'a')
                n = bytearray(npdm(0x0100000000000000 + tid)); n[0xc] = 1; n[0x20:0x20 + len(npdm_name)] = npdm_name; (p / 'exefs/main.npdm').write_bytes(n)
                (p / 'exefs/main').write_bytes(b'NSO0' + bytes(0x3c) + b'\x05' * 0x20 + bytes(0xa0))
                if titled: control(p / 'control', {4: ('Ein Spiel', 'S')}, '1.0')
                self.assertEqual(self.java('label', d, self.tmp / 'label-reg').splitlines(), [f'{want}|{want}', 'New name'])

    def test_program_dir(self):
        c = self.tmp / 'p-console'; program(c / 'base/program/0'); program(c / 'updates/65536/program/1')
        self.assertEqual(self.java('program', c, 1), 'updates/65536/program/1')
        f = self.tmp / 'p-flat'; program(f / 'base'); program(f / 'updates/65536'); program(f / 'updates/65536/program01')
        self.assertEqual(self.java('program', f, 1), 'updates/65536/program01')
        y = self.tmp / 'p-yoink'; program(y / 'base'); program(y / 'switch2/base'); program(y / 'switch2/updates/131072')
        self.assertEqual(self.java('program', y, 1), 'switch2/updates/131072')
        self.assertEqual(self.java('program', y, 2), '-')

    # The APK of v0.3.24: Super Mario Bros. Wonder - Nintendo Switch 2 Edition's profile (program 1, 040015100B514001), not the game's (010015100B514000)
    def test_edition_card_without_the_game(self):
        """A dump with program 1: its card is program 1 (no refusal for the game's ID, no edition switch); Prepare says what it said before for the game"""
        d = self.tmp / 'w-edition'; program(d / 'base/program/0', 0x010015100B514000); program(d / 'updates/327680/program/0', 0x010015100B514000)
        program(d / 'updates/327680/program/1', 0x040015100B514001)
        self.assertEqual(self.java('playable', d), '040015100B514001')
        self.assertEqual(self.java('find', d), 'This app version does not include this game (010015100B514000). Install a build that includes it.')

    def test_switch1_only_dump(self):
        """A dump of the Switch game alone: its card stays the game's, and the sentence says the dump lacks the Edition this app runs"""
        d = self.tmp / 'w-switch1'; program(d / 'base/program/0', 0x010015100B514000); program(d / 'updates/327680/program/0', 0x010015100B514000)
        self.assertEqual(self.java('playable', d), '010015100B514000')
        why = self.java('missing', '010015100B514000')
        self.assertTrue(why.startswith('This dump has only the Switch game (010015100B514000).'), why)
        self.assertIn('Super Mario Bros. Wonder - Nintendo Switch 2 Edition (040015100B514001), program 1', why)
        self.assertEqual(self.java('find', d), why)   # Prepare says the same
        self.assertTrue(self.java('missing', '0100000000010000').startswith('This app version does not include this game'))   # another game: as before
        self.assertEqual(self.java('missing', '040015100B514001'), 'null')


if __name__ == '__main__':
    unittest.main()
