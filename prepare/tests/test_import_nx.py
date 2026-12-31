"""NXConvert exports distinct snapshots which must follow the launcher's dump layout."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from app.tests.test_nup import DLC, TID, VER, npdm

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import import_nx  # noqa: E402
import pack_android  # noqa: E402
import gamedump  # noqa: E402


class ImportNx(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.archive = self.root / 'Source.nx'
        self.archive.write_bytes(b'archive')
        self.output = self.root / 'Game'

    def extract(self, cmd, check):
        self.assertEqual(cmd[:3], ['nxconvert', 'extract', str(self.archive)])
        self.assertTrue(check)
        self.assertEqual(cmd[4:], ['--no-restore'])
        out = Path(cmd[3])
        manifest = ['NXIMPORT\t1']
        for kind, version, program, path in (
            ('base', 0, TID, f'base-{TID:016x}'),
            ('base', 0, TID + 1, f'base-{TID + 1:016x}'),
            ('update', VER, TID, f'updates/{VER}'),
            ('dlc', 0, None, f'dlc/{DLC:016x}/0'),
        ):
            snapshot = out / path
            (snapshot / 'romfs').mkdir(parents=True)
            (snapshot / 'romfs/fixture').write_text(kind)
            if program is not None:
                (snapshot / 'exefs').mkdir()
                (snapshot / 'exefs/main').write_bytes(b'code')
                (snapshot / 'exefs/main.npdm').write_bytes(npdm(program))
            program_id = '-' if program is None else f'{program:016x}'
            manifest.append(f'snapshot\tkey\t{path}\tswitch2\t{TID:016x}\t{program_id}\tprimary\t{kind}\t{version}\tcomplete')
        (out / 'extracted.nximport').write_text('\n'.join(manifest) + '\n')

    def test_import_keeps_versions_programs_and_dlc(self):
        with mock.patch.object(import_nx.subprocess, 'run', side_effect=self.extract):
            import_nx.import_nx(self.archive, self.output)
        app, versions, dlc = gamedump.scan(self.output)
        self.assertEqual(app, TID)
        self.assertEqual(versions.keys(), {VER})
        self.assertEqual((versions[VER] / 'romfs/fixture').read_text(), 'update')
        self.assertEqual((dlc[DLC] / 'fixture').read_text(), 'dlc')
        self.assertEqual(gamedump.program_dir(self.output, 1), (0, self.output / 'base/program/1'))
        self.assertEqual(self.archive.read_bytes(), b'archive')

    def test_partial_conversion_is_removed(self):
        def fail(cmd, check):
            Path(cmd[3]).mkdir()
            raise subprocess.CalledProcessError(1, cmd)

        with mock.patch.object(import_nx.subprocess, 'run', side_effect=fail):
            with self.assertRaisesRegex(gamedump.Error, 'could not extract'):
                import_nx.import_nx(self.archive, self.output)
        self.assertEqual(list(self.root.iterdir()), [self.archive])

    def pack(self):
        """What pack_android.py does with the archive as its game, up to the scan of the dump: the scanned folder"""
        class Scanned(Exception): pass
        with mock.patch.object(sys, 'argv', ['pack_android.py', str(self.archive)]), \
                mock.patch.object(gamedump, 'scan', side_effect=Scanned) as scan:
            with self.assertRaises(Scanned):
                pack_android.main()
        return scan.call_args.args[0]

    def test_packer_takes_an_archive_and_extracts_it_once(self):
        dump = self.root / 'Source'
        import_nx.subprocess.run, real = mock.Mock(side_effect=self.extract), import_nx.subprocess.run
        self.addCleanup(setattr, import_nx.subprocess, 'run', real)
        self.assertEqual(import_nx.dump_of(self.archive), dump)
        self.assertEqual(gamedump.scan(dump)[0], TID)
        self.assertEqual(self.pack(), dump)
        self.assertEqual(import_nx.subprocess.run.call_count, 1, 'the second run uses the dump of the first')

    def test_packer_names_the_missing_converter(self):
        with mock.patch.object(import_nx.subprocess, 'run', side_effect=FileNotFoundError), \
                mock.patch.object(sys, 'argv', ['pack_android.py', str(self.archive)]):
            with self.assertRaisesRegex(SystemExit, 'install NXConvert'):
                pack_android.main()

    def test_archive_of_several_games_asks_for_one(self):
        for app in (TID, TID + 0x2000):
            (self.root / f'Source/switch2-{app:016x}/base').mkdir(parents=True)
        with self.assertRaisesRegex(gamedump.Error, f'several games.*switch2-{TID:016x}'):
            import_nx.dump_of(self.archive)
