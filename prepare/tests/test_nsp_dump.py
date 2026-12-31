"""A dump folder (prepare/formats/gamedump.py): its layout is read and packed into what preparation's later steps read. No game files needed."""
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
import cnmt
import gamedump

TID = 0x040074A01BF12000   # a game with a profile in titles, whose registered version is an update
VER = 458752


def npdm(tid):
    d = bytearray(0x100)
    d[:4] = b'META'
    struct.pack_into('<II', d, 0x70, 0x80, 0x20)
    d[0x80:0x84] = b'ACI0'
    struct.pack_into('<Q', d, 0x90, tid)
    return bytes(d)


def cnmt_record(rid, ver, typ, ext, contents, extdata=b''):   # a content meta record in switchbrew's layout: header, extended header, content infos, extended data, digest
    b = struct.pack('<QIBBHHHB3xI4x', rid, ver, typ, 1, len(ext), len(contents), 0, 0, 0) + ext
    for t, off in contents: b += b'\0' * 0x20 + b'\x11' * 0x10 + (1000).to_bytes(5, 'little') + bytes([1, t, off])
    return b + extdata + b'\0' * 0x20


def version(folder, tid=TID, main=b'code', marker='marker'):
    (folder / 'exefs').mkdir(parents=True); (folder / 'romfs/dir').mkdir(parents=True)
    (folder / 'exefs/main').write_bytes(main)
    (folder / 'exefs/main.npdm').write_bytes(npdm(tid))
    (folder / 'exefs/.listing').write_text('not a module')
    (folder / f'romfs/dir/{marker}').write_text('data')


class Base(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory(); self.addCleanup(td.cleanup)
        self.dump = Path(td.name).resolve() / 'dump'
        version(self.dump / 'base', marker='old')
        version(self.dump / f'updates/{VER}', main=b'new code', marker='new')
        (self.dump / 'dlc/040074a01bf13001/0/romfs').mkdir(parents=True)
        (self.dump / 'dlc/040074a01bf13001/0/romfs/dlcfile').write_text('dlc')
        (self.dump / 'dlc/.listing').write_text('not a DLC')


class Scan(Base):
    def test_layout(self):
        self.assertEqual(gamedump.scan(self.dump), (TID, {VER: self.dump / f'updates/{VER}'}, {TID + 0x1001: self.dump / 'dlc/040074a01bf13001/0/romfs'}))

    def test_base_alone(self):
        d = self.dump.parent / 'alone'; version(d / 'base')
        self.assertEqual(gamedump.scan(d), (TID, {}, {}))

    def test_update_romfs_only(self):   # a phone's dump: base/exefs only, the update's RomFS is the whole tree
        shutil.rmtree(self.dump / 'base/romfs')
        self.assertEqual(gamedump.scan(self.dump)[1], {VER: self.dump / f'updates/{VER}'})
        self.assertTrue(gamedump.is_dump(self.dump))
        shutil.rmtree(self.dump / f'updates/{VER}/romfs')
        with self.assertRaisesRegex(gamedump.Error, 'base/romfs'): gamedump.scan(self.dump)

    def test_ouncecake_dlc(self):   # OunceCake's DLC layout: <version>/base/program/<index>/romfs and its data patches' updates/<version>/...; the newest patch is the patched tree
        d = self.dump / 'dlc/040074a01bf13002/0'
        for p in ('base/program/0/romfs', 'updates/65536/program/0/romfs', 'updates/131072/program/0/romfs', 'base/program/0/meta'): (d / p).mkdir(parents=True)
        self.assertEqual(gamedump.scan(self.dump)[2][TID + 0x1002], d / 'updates/131072/program/0/romfs')
        shutil.rmtree(d / 'updates')
        self.assertEqual(gamedump.scan(self.dump)[2][TID + 0x1002], d / 'base/program/0/romfs')
        shutil.rmtree(d / 'base/program/0/romfs'); (d / 'base/program/0/data/romfs').mkdir(parents=True)   # a program and a data content at one index
        self.assertEqual(gamedump.scan(self.dump)[2][TID + 0x1002], d / 'base/program/0/data/romfs')
        (d / 'base/program/1/romfs').mkdir(parents=True)
        with self.assertRaisesRegex(gamedump.Error, 'expected one RomFS folder'): gamedump.scan(self.dump)

    def test_ouncecake_game(self):   # OunceCake's unflattened layout: each version's package at program/0/; a Switch 2 Edition's program/1 is not program 0's
        d = self.dump.parent / 'ounce'
        version(d / 'base/program/0', marker='old')
        version(d / f'updates/{VER}/program/0', main=b'new code', marker='new')
        version(d / f'updates/{VER}/program/1', tid=TID + 0x1, main=b'switch 2 code')
        (d / f'updates/{VER}/program/0/control').mkdir()
        self.assertTrue(gamedump.is_dump(d))
        app, vers, _ = gamedump.scan(d)
        self.assertEqual((app, vers), (TID, {VER: d / f'updates/{VER}/program/0'}))
        self.assertEqual(gamedump.version_dir(d, vers, 0), d / 'base/program/0')
        self.assertEqual(gamedump.version_part(d, vers, VER, 'exefs'), d / f'updates/{VER}/program/0/exefs')
        shutil.rmtree(d / f'updates/{VER}/program/0/romfs')   # an update without a RomFS of its own: the base's
        self.assertEqual(gamedump.version_part(d, vers, VER, 'romfs'), d / 'base/program/0/romfs')
        e = self.dump.parent / 'ounce-data'; version(e / 'base/program/0/program')   # a program and a data content at one index
        self.assertEqual(gamedump.scan(e)[0], TID)
        self.assertEqual(gamedump.base_dir(e), e / 'base/program/0/program')

    def test_program_1(self):   # a Switch 2 Edition's program 1 (gamedump.program_dir): the newest version that has it, its own ID; the add-ons stay the application's
        d = self.dump.parent / 'edition'
        version(d / 'base/program/0', marker='old')
        version(d / f'updates/{VER}/program/0', main=b'new code', marker='new')
        self.assertIsNone(gamedump.program_dir(d, 1))
        version(d / 'updates/65536/program/1', tid=TID + 1, main=b'older switch 2 code')
        version(d / f'updates/{VER}/program/1', tid=TID + 1, main=b'switch 2 code')
        self.assertEqual(gamedump.program_dir(d, 1), (VER, d / f'updates/{VER}/program/1'))
        self.assertEqual(gamedump.program_id(gamedump.program_dir(d, 1)[1] / 'exefs/main.npdm'), TID + 1)
        self.assertEqual(gamedump.scan(d)[0], TID)   # the dump is still the game's (program 0)
        f = self.dump.parent / 'edition-flat'   # the flattened layout: program 0 in the version folder, program 1 at program1/
        version(f / 'base'); version(f / f'updates/{VER}', main=b'new code'); version(f / f'updates/{VER}/program1', tid=TID + 1, main=b'switch 2 code')
        self.assertEqual(gamedump.program_dir(f, 1), (VER, f / f'updates/{VER}/program1'))
        self.assertEqual(gamedump.scan(f)[1], {VER: f / f'updates/{VER}'})
        z = self.dump.parent / 'edition-zeros'; version(z / 'base'); version(z / 'base/program01', tid=TID + 1)   # leading zeros, in the base
        self.assertEqual(gamedump.program_dir(z, 1), (0, z / 'base/program01'))
        y = self.dump.parent / 'edition-yoink'   # Yoink's: program 1 at switch2/base/ and switch2/updates/<version>/, flattened
        version(y / 'base'); version(y / f'updates/{VER}', main=b'new code')
        version(y / 'switch2/base', tid=TID + 1); version(y / f'switch2/updates/{VER}', tid=TID + 1, main=b'switch 2 code')
        self.assertEqual(gamedump.program_dir(y, 1), (VER, y / f'switch2/updates/{VER}'))
        self.assertIsNone(gamedump.program_dir(y, 2))

    def test_program_1_splits_the_addons(self):   # BananaNative #356: a program n > 0 keeps its shaders in the application's add-ons, also when base/ is the program itself
        self.assertEqual(gamedump.split_addons(*gamedump.scan(self.dump)[::2]), [])   # program 0: the game alone
        d = self.dump.parent / 'edition-as-base'   # program 1's exefs in base/, program 0's RomFS beside it, the application's add-on under dlc/
        version(d / 'base', tid=TID + 1)
        (d / 'dlc/040074a01bf13001/0/romfs').mkdir(parents=True)
        app, _, dlc = gamedump.scan(d)
        self.assertEqual((app, dlc), (TID + 1, {TID + 0x1001: d / 'dlc/040074a01bf13001/0/romfs'}))
        self.assertEqual(gamedump.dlc_index(TID + 0x1001, app), 1)
        self.assertEqual(gamedump.split_addons(app, dlc), [d / 'dlc/040074a01bf13001/0/romfs'])
        with mock.patch.dict('os.environ', DM_GAME=f'{TID:016X}'): import shader_split   # it loads a profile on import
        with mock.patch('builtins.print'):
            self.assertEqual(shader_split.dump_addons(str(d)), [str(d / 'dlc/040074a01bf13001/0/romfs')])   # the phone's split (DM_SPLIT_DUMP)
            self.assertEqual(shader_split.dump_addons(str(self.dump)), [])
        self.assertEqual(shader_split.dump_addons(''), [])

    def test_phone_split_of_program_1_reads_the_addons(self):   # the phone's program-1 job: DM_SPLIT_DUMP is the whole dump (scan gives program 0), DM_GAME the job's program
        d = self.dump.parent / 'edition-phone'
        app0 = TID & gamedump.TITLE_NUMBER | 0x0100_0000_0000_0000   # a Switch 1 game whose Switch 2 Edition is program 1 (another platform byte)
        version(d / 'base', tid=app0); version(d / f'updates/{VER}/program/1', tid=TID + 1)
        (d / 'dlc/040074a01bf13001/0/romfs').mkdir(parents=True)
        with mock.patch.dict('os.environ', DM_GAME=f'{TID:016X}'): import shader_split
        with mock.patch('builtins.print'):
            for job, want in ((app0, []), (TID + 1, [str(d / 'dlc/040074a01bf13001/0/romfs')]), (0x0100000000010001, [])):   # the game's job, program 1's, another application's
                with mock.patch.dict('os.environ', DM_GAME=f'{job:016X}'): self.assertEqual(shader_split.dump_addons(str(d)), want, f'{job:016X}')

    def test_yoink_data_patch(self):   # Yoink files an add-on's data patch as its own dlc/<data patch ID>/<version>/ (ID + 0x800): its RomFS, the patched tree, is the add-on's
        (self.dump / 'dlc/040074a01bf13801/131072/romfs').mkdir(parents=True)
        (self.dump / 'addons/040074a01bf13002/0/romfs').mkdir(parents=True)   # add-ons under addons/ too
        dlc = gamedump.scan(self.dump)[2]
        self.assertEqual(dlc, {TID + 0x1001: self.dump / 'dlc/040074a01bf13801/131072/romfs', TID + 0x1002: self.dump / 'addons/040074a01bf13002/0/romfs'})
        self.assertEqual(gamedump.dlc_index(0x010074A01BF13001, TID + 1), 1)   # an add-on keeps the application's 01… and relates to it without the program index
        self.assertEqual(gamedump.dlc_index(TID + 0x1002, TID), 2)

    def test_content_meta_records(self):   # the records in meta/ (the layout of Super Mario Bros. Wonder's add-on and data patch records): checked, and their version needs read
        d = self.dump / 'dlc/040074a01bf13002/0'
        (d / 'base/program/0/romfs').mkdir(parents=True); (d / 'updates/131072/program/0/romfs').mkdir(parents=True)
        def put(path, rec): (d / path).mkdir(parents=True, exist_ok=True); (d / path / 'r.cnmt').write_bytes(rec)
        put('base/program/0/meta', cnmt_record(TID + 0x1002, 0, 0x82, struct.pack('<QIB3xQ', TID, 196608, 0, TID + 0x1802), [(2, 0)]))
        put('updates/131072/program/0/meta', cnmt_record(TID + 0x1802, 131072, 0x84, struct.pack('<QQII8x', TID + 0x1002, TID, VER, 0), [(2, 0), (6, 0)]))
        rom = gamedump.scan(self.dump)[2][TID + 0x1002]
        self.assertEqual(rom, d / 'updates/131072/program/0/romfs')
        self.assertEqual(gamedump.dlc_required_version(rom), VER)   # the data patch's need, the package the RomFS came from
        self.assertEqual(gamedump.dlc_required_version(d / 'base/program/0/romfs'), 196608)
        r = cnmt.read(d / 'base/program/0/meta/r.cnmt')
        self.assertEqual((r.id, r.type, r.application_id, r.data_patch_id, r.contents), (TID + 0x1002, cnmt.ADDON, TID, TID + 0x1802, [(2, 0, 1000)]))
        put('updates/131072/program/0/meta', cnmt_record(TID + 0x1803, 131072, 0x84, struct.pack('<QQII8x', TID + 0x1003, TID, VER, 0), []))   # another add-on's
        with self.assertRaisesRegex(gamedump.Error, 'data patch 040074A01BF13803 of add-on 040074A01BF13003'): gamedump.scan(self.dump)
        put('base/program/0/meta', cnmt_record(TID + 0x1009, 0, 0x82, struct.pack('<QIB3xQ', TID, 0, 0, 0), []))
        with self.assertRaisesRegex(gamedump.Error, 'add-on 040074A01BF13009, the folder is 040074A01BF13002'): gamedump.scan(self.dump)
        (d / 'base/program/0/meta/r.cnmt').write_bytes(b'\0' * 0x10)
        with self.assertRaisesRegex(gamedump.Error, 'shorter than a content meta header'): gamedump.scan(self.dump)

    def test_dlc_highest_version(self):   # the console keeps one version of an add-on installed: of several version folders the highest is read
        d = self.dump / 'dlc/040074a01bf13003'
        for p in ('0/base/program/0/romfs', '65536/base/program/0/romfs', '65536/updates/131072/program/0/romfs', '9/romfs'): (d / p).mkdir(parents=True)
        self.assertEqual(gamedump.scan(self.dump)[2][TID + 0x1003], d / '65536/updates/131072/program/0/romfs')

    def test_refuses(self):
        (self.dump / 'dlc/0100000000000000/romfs').mkdir(parents=True)
        with self.assertRaisesRegex(gamedump.Error, 'is not a DLC of'): gamedump.scan(self.dump)
        d = self.dump.parent / 'patch'; version(d / 'base', tid=TID + 0x800)
        with self.assertRaisesRegex(gamedump.Error, 'not a base title ID'): gamedump.scan(d)
        with self.assertRaisesRegex(gamedump.Error, 'no base/exefs'): gamedump.scan(self.dump.parent)

    def test_paths_in_the_pack_start_at_the_games_folder(self):   # an add-on the app imported lies outside it: the pack step stopped there with a ValueError
        import pack_android, romfs
        at = lambda p: pack_android.from_folder(romfs.Path(p), Path('/games/a'))
        self.assertEqual(at('/games/a/g.nup:update/65536/romfs'), 'g.nup:update/65536/romfs')
        self.assertEqual(at('/app/imports/d.nup:addon/0100000000001001/romfs'), '../../app/imports/d.nup:addon/0100000000001001/romfs')

    def test_layout_is_the_only_input(self):
        self.assertTrue(gamedump.is_dump(self.dump))
        self.assertFalse(gamedump.is_dump(self.dump / 'dlc'))


import dump_layout, nup_pack


class Layout(Base):
    """prepare/formats/dump_layout.py: a flattened dump (a Switch 2 Edition's program1/, control/, a flattened add-on) moved into the console's layout and back"""
    def setUp(self):
        super().setUp()
        version(self.dump / f'updates/{VER}/program1', tid=TID + 1, main=b'switch 2 code')
        (self.dump / f'updates/{VER}/control').mkdir(); (self.dump / f'updates/{VER}/control/control.nacp').write_bytes(b'nacp')
        (self.dump / '.listing').write_text('ftp listing')
        self.files = sorted(p.relative_to(self.dump).as_posix() for p in self.dump.rglob('*') if p.is_file())

    def run_layout(self, *opts):
        with mock.patch('builtins.print'): return dump_layout.main([str(self.dump), *opts])

    def test_moves_and_undo(self):
        before = gamedump.scan(self.dump)
        self.assertEqual(self.run_layout(), 0)   # a listing only
        self.assertTrue((self.dump / 'base/exefs').is_dir())
        self.assertEqual(self.run_layout('--apply'), 0)
        for p in ('base/program/0/exefs/main', 'base/program/0/romfs/dir/old', f'updates/{VER}/program/0/exefs/main', f'updates/{VER}/program/0/control/control.nacp',
                  f'updates/{VER}/program/1/exefs/main', 'dlc/040074a01bf13001/0/base/program/0/romfs/dlcfile', '.listing'):
            self.assertTrue((self.dump / p).is_file(), p)
        self.assertFalse((self.dump / 'base/exefs').exists() or (self.dump / f'updates/{VER}/program1').exists())
        app, vers, dlc = gamedump.scan(self.dump)
        self.assertEqual((app, sorted(vers), sorted(dlc)), (before[0], sorted(before[1]), sorted(before[2])))
        self.assertEqual(vers[VER], self.dump / f'updates/{VER}/program/0')
        self.assertEqual(dump_layout.plan(self.dump), [])   # already in it
        self.assertEqual(self.run_layout('--undo'), 0)
        self.assertEqual(sorted(p.relative_to(self.dump).as_posix() for p in self.dump.rglob('*') if p.is_file()), self.files)   # every file back, the log gone
        self.assertFalse((self.dump / 'base/program').exists())

    def test_both_layouts_refused(self):
        (self.dump / 'base/program/0/exefs').mkdir(parents=True)
        with self.assertRaisesRegex(dump_layout.Error, 'both layouts'): dump_layout.plan(self.dump)

    def test_yoink(self):   # Yoink's: program 1 at switch2/updates/<version>/, a data patch as dlc/<data patch ID>/<version>/, an add-on under addons/
        shutil.rmtree(self.dump / f'updates/{VER}/program1')
        version(self.dump / f'switch2/updates/{VER}', tid=TID + 1, main=b'switch 2 code')
        (self.dump / 'dlc/040074a01bf13801/131072/romfs').mkdir(parents=True); (self.dump / 'dlc/040074a01bf13801/131072/romfs/patched').write_text('p')
        (self.dump / 'addons/040074a01bf13002/0/romfs').mkdir(parents=True); (self.dump / 'addons/040074a01bf13002/0/romfs/f').write_text('a')
        before = dump_layout.read(self.dump)
        self.assertEqual(before[3][0], VER)   # program 1 found in switch2/
        self.assertEqual(self.run_layout('--apply'), 0)
        for p in (f'updates/{VER}/program/1/exefs/main', 'dlc/040074a01bf13001/0/updates/131072/program/0/romfs/patched',
                  'dlc/040074a01bf13001/0/base/program/0/romfs/dlcfile', 'dlc/040074a01bf13002/0/base/program/0/romfs/f'):
            self.assertTrue((self.dump / p).is_file(), p)
        self.assertFalse((self.dump / 'switch2').exists() or (self.dump / 'addons').exists() or (self.dump / 'dlc/040074a01bf13801').exists())
        self.assertEqual(dump_layout.read(self.dump), before)
        self.assertEqual(self.run_layout('--undo'), 0)
        self.assertTrue((self.dump / f'switch2/updates/{VER}/exefs/main').is_file() and (self.dump / 'dlc/040074a01bf13801/131072/romfs/patched').is_file())

    def test_one_version_folder(self):   # exefs/, romfs/ and program1/ in the dump folder itself: the base
        d = self.dump.parent / 'one'; version(d); version(d / 'program1', tid=TID + 1)
        with mock.patch('builtins.print'): self.assertEqual(dump_layout.main([str(d), '--apply']), 0)
        self.assertTrue((d / 'base/program/0/exefs/main').is_file() and (d / 'base/program/1/exefs/main').is_file())
        self.assertEqual(gamedump.program_dir(d, 1), (0, d / 'base/program/1'))
        self.assertEqual(gamedump.scan(d)[0], TID)

    def test_nup_writer_reads_both(self):   # prepare/formats/nup_pack.py finds the same packages in either layout
        def packages():
            return [(k, t, v, sorted(c.name for c in r.kids)) for k, t, v, _, r in nup_pack.discover(str(self.dump), ('base', 'update', 'addon'))]
        flat = packages()
        self.run_layout('--apply')
        self.assertEqual(packages(), flat)
        self.assertEqual([p[3] for p in flat], [[b'exefs', b'romfs']] * 2 + [[b'romfs']])


if __name__ == '__main__':
    unittest.main()
