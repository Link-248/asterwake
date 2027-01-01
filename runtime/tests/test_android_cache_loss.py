"""Cache opening, checkpoint scheduling and publication after device loss."""
import tempfile
import unittest

from prepare.tests.vka_replay import run_replay


class CacheLoss(unittest.TestCase):
    def test_open_and_schedule(self):
        for index, case in enumerate(('warm', 'new cache', 'driver rejects cached data',
                                      'bad header', 'missing library stamp', 'Turnip keeps the file by reference',
                                      'Turnip ignores the request', 'verified library update', 'unstamped shader list',
                                      'default cache path', 'forced sysmem cache path', "another library's cache is set aside",
                                      "this library's cache is taken back")):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as folder:
                run_replay("cache", str(index), cwd=folder)

    def test_publication(self):
        cases = ('healthy', 'loss before save', 'loss after query', 'loss after copy',
                 'driver loss on query', 'driver loss on copy', 'incomplete then success',
                 'three incomplete copies', 'loss during incomplete copy', 'identical cache preserves inode',
                 'empty copy', 'invalid header', 'another writer has the staging file',
                 'process death left a staging file', 'driver reports more bytes than fit',
                 'reservation fails', 'filesystem sync fails', 'device loss just before rename',
                 "the driver's cache has not grown")
        for fileback in (0, 1):
            for index, case in enumerate(cases):
                if not fileback and index in (12, 13, 15, 16, 17):
                    continue
                with self.subTest(fileback=fileback, case=case), tempfile.TemporaryDirectory() as folder:
                    run_replay("cache", str(index), str(fileback), cwd=folder)

    def test_import_and_guest_layouts_and_cursor(self):
        identities = set()
        for args in [('0', '0', '64'), ('1', '0', '64'), ('1', '1', '64'), ('1', '1', '32')]:
            with tempfile.TemporaryDirectory() as folder:
                identities.add(int(run_replay("cache", *args, cwd=folder, capture=True).splitlines()[-1]))
        self.assertEqual(len(identities), 4)
