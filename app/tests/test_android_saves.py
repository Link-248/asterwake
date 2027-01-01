"""Cross-process save locks and recovery of identical journals by the JVM and host."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
from test_launcher import compile_launcher, RES

REPO = Path(__file__).resolve().parents[2]


def tree(d):
    """{relative path: bytes or None for a folder} of everything under d (and beside it: the save's markers and siblings); d's own path in a marker reads ROOT, and the
    launcher's lock file (the host takes none) is left out"""
    out = {}
    for p in sorted(Path(d).rglob('*')):
        if p.name.endswith('.lock'): continue
        out[str(p.relative_to(d))] = None if p.is_dir() else p.read_bytes().replace(str(d).encode(), b'ROOT')
    return out


def scenarios(root):
    """name → a function making that state under root/<name>; returns the save folder"""
    def base(r, tag='old'):
        s = r / 'saves/040074A01BF12000'; s.mkdir(parents=True)
        (s / 'slot0.bin').write_text('slot0 ' + tag); (s / 'stale.bin').write_text('stale'); return s

    def copy(s, suffix, files):
        a = Path(str(s) + suffix)
        for k, v in files.items(): (a / k).parent.mkdir(parents=True, exist_ok=True); (a / k).write_text(v)
        return a

    def pend1(r):
        s = base(r); a = copy(s, '.restore', {'slot0.bin': 'new', 'd/x.bin': 'x'}); Path(str(s) + '.pend1').write_text(str(a)); return s

    def pend2_partial(r):
        s = base(r); a = copy(s, '.new', {'slot0.bin': 'newer', 'c.bin': 'c'}); (s / 'stale.bin').unlink()
        Path(str(s) + '.pend2').write_text(str(a)); (a / 'c.bin').rename(s / 'c.bin'); return s

    def empty_pend2(r):
        s = base(r); a = copy(s, '.new', {'only.bin': 'only'}); Path(str(s) + '.pend1').write_text(str(a)); Path(str(s) + '.pend2').write_text(''); return s

    def pend1_gone(r):
        s = base(r); Path(str(s) + '.pend1').write_text(str(s) + '.new'); return s

    def foreign(r):
        s = base(r); f = r / 'foreign'; f.mkdir(); (f / 'keep.bin').write_text('keep'); Path(str(s) + '.pend1').write_text(str(f)); return s

    def foreign_dir(r):
        s = base(r); f = r / 'elsewhere' / (s.name + '.new'); f.mkdir(parents=True); (f / 'keep.bin').write_text('keep')
        Path(str(s) + '.pend1').write_text(str(f)); return s

    def both_markers(r):   # a stop after .pend2 was written and before .pend1 went: .pend1 must go before stage 2
        s = base(r); a = copy(s, '.new', {'slot0.bin': 'new'}); (s / 'stale.bin').unlink()
        Path(str(s) + '.pend1').write_text(str(a)); Path(str(s) + '.pend2').write_text(str(a)); return s

    def emptied_copy(r):   # what an older recovery left by stopping after its stage 2, before deleting .pend1: stage 1 against the emptied a would delete the save
        s = base(r, 'new'); a = Path(str(s) + '.new'); (a / 'd/e').mkdir(parents=True); Path(str(s) + '.pend1').write_text(str(a)); return s

    def emptied_restore(r):
        s = base(r, 'new'); a = Path(str(s) + '.restore'); a.mkdir(); Path(str(s) + '.pend1').write_text(str(a)); return s

    def clear(r):   # the launcher finished stage 1 under the restore set and handed off an intentionally empty part
        s = r / 'saves/040074A01BF12000_device'; s.mkdir(parents=True)
        a = Path(str(s) + '.restore'); (a / 'empty').mkdir(parents=True); Path(str(s) + '.pend2').write_text(str(a)); return s

    def clear_back(r):   # one old slot moved aside, .pend2 still points back
        s = base(r); a = Path(str(s) + '.new'); a.mkdir()
        undo = Path(str(s) + '.re'); undo.mkdir(); (s / 'slot0.bin').rename(undo / 'slot0.bin')
        Path(str(s) + '.pend1').write_text(str(a)); Path(str(s) + '.pend2').write_text(str(undo)); return s

    def clear_done(r):   # the decision changed, the old files still stand beside the save
        s = base(r); s.rename(Path(str(s) + '.re')); s.mkdir()
        a = Path(str(s) + '.new'); (a / 'empty').mkdir(parents=True); Path(str(s) + '.pend2').write_text(str(a)); return s

    def clear_slots(r, case):
        s = base(r)
        copy(s, '.re', {'keep': 'earlier'})
        a = Path(str(s) + ('.restore' if case in ('restore', 'trailing') else '.new'))
        if case == 'link':
            (r / 'other').mkdir()
            a.symlink_to(r / 'other')
        elif case != 'missing':
            (a / 'empty').mkdir(parents=True)
        if case == 'occupied':
            (a / 'unexpected').write_text('keep')
        if case in ('deleting', 'moving'):
            (s / 'slot0.bin').unlink()
        if case == 'moving':
            (s / 'stale.bin').unlink()
        marker = '.pend2' if case == 'moving' else '.pend1'
        tail = {'trailing': '/', 'nul': '\0damaged', 'padding': '\0', 'space': ' '}.get(case, '')
        Path(str(s) + marker).write_text('clear\t' + ('' if case == 'short' else str(a) + tail))
        return s

    def user_restore(r):
        s = r / 'saves/040074A01BF12000_user_00000000000000000000000000000002'; s.mkdir(parents=True)
        (s / 'first').write_text('moved')
        a = copy(s, '.restore', {'second': 'next'}); Path(str(s) + '.pend2').write_text(str(a)); return s

    def legacy_old(r):
        s = base(r); o = Path(str(s) + '.old'); shutil.move(str(s), str(o)); return s

    def own_old(r):   # beside a save that is there: the player's own backup
        s = base(r); shutil.copytree(s, str(s) + '.old'); return s

    def group(r, case):
        s = base(r)
        user = '_user_' + '0' * 31 + '2'
        main = copy(s, '.new', {'slot0.bin': 'new', 'd/x': 'x'})
        dev = copy(s, '_device', {'old': 'device'})
        copy(s, '_device.new', {'slot': 'new device'})
        copy(s, user, {'old': 'user'})
        copy(s, user + '.new', {'slot': 'new user'})
        record = 'commit\t3\nmain\n_device\n' + user + '\n'
        suffix = '.commit-set'
        if case == 'deleting': (s / 'stale.bin').unlink()   # killed part way through stage 1
        if case in ('moving', 'nested_link'):
            suffix = '.commit-move'
            (s / 'stale.bin').unlink(); (dev / 'old').unlink(); (Path(str(s) + user) / 'old').unlink()
            (main / 'slot0.bin').replace(s / 'slot0.bin')
            if case == 'nested_link':
                keep = r / 'keep'; keep.mkdir(); (keep / 'x').write_text('mine')
                (s / 'd').symlink_to(keep, target_is_directory=True)
        if case == 'short': record = 'commit\t3\nmain\n_device\n'
        if case == 'duplicate': record = 'commit\t2\nmain\nmain\n'
        if case == 'foreign': record = 'commit\t2\nmain\n../foreign\n'
        if case == 'missing': shutil.rmtree(str(s) + user + '.new')
        if case == 'link':
            d = Path(str(dev) + '.new')
            d.rename(r / 'keep'); d.symlink_to(r / 'keep', target_is_directory=True)
        if case == 'conflict': Path(str(s) + '.commit-move').write_text(record)
        Path(str(s) + suffix).write_text(record)
        return s

    return {'clear_back': clear_back, 'clear_done': clear_done,
            **{'slots_' + c: lambda r, c=c: clear_slots(r, c) for c in ('start', 'deleting', 'moving', 'missing', 'occupied', 'link', 'restore', 'trailing', 'nul', 'padding', 'short', 'space')},
            'own_old': own_old, 'pend1': pend1, 'pend2_partial': pend2_partial, 'empty_pend2': empty_pend2, 'pend1_gone': pend1_gone, 'foreign': foreign, 'foreign_dir': foreign_dir,
            'legacy_old': legacy_old, 'both_markers': both_markers, 'emptied_copy': emptied_copy, 'emptied_restore': emptied_restore, 'clear': clear, 'user_restore': user_restore,
            **{'group_' + c: lambda r, c=c: group(r, c) for c in ('start', 'deleting', 'moving', 'short', 'duplicate', 'foreign', 'missing', 'link', 'nested_link', 'conflict')}}


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class LauncherJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        d = Path(cls.tmp.name)
        cls.classes, _ = compile_launcher(d)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def java(self, *args, **kw):
        return subprocess.run(['java', '-Dnx.res=' + str(RES / 'values/strings.xml'), '-cp', str(self.classes), 'dev.nxnative.android.library.LauncherProbe', *map(str, args)], capture_output=True, text=True, **kw)

    def test_saves_and_profiles(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.java(d)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith('ok '), r.stdout)

    def test_lock_held_by_another_process(self):
        with tempfile.TemporaryDirectory() as d:
            s = Path(d) / 'saves/040074A01BF12000'; s.mkdir(parents=True); (s / 'slot0.bin').write_text('x')
            (Path(d) / 'src').mkdir(); (Path(d) / 'src/a.bin').write_text('a')
            h = subprocess.Popen(['java', '-cp', str(self.classes), 'dev.nxnative.android.library.LauncherProbe', 'holdtwice', str(s)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
            try:
                self.assertEqual(h.stdout.readline().strip(), 'held')
                r = self.java('locked', s)
                self.assertEqual(r.stdout.strip(), 'refused 3 inUse', r.stdout + r.stderr)
                self.assertEqual((s / 'slot0.bin').read_text(), 'x')
            finally:
                h.stdin.close(); h.wait(10)
                h.stdout.close()   # both pipes closed once the holder ended
            r = self.java('locked', s)   # released when the holder ended
            self.assertEqual(r.stdout.strip(), 'refused 0', r.stdout + r.stderr)

    @unittest.skipUnless(shutil.which('cc'), 'no C compiler')
    def test_journal_matches_the_host(self):
        """Each stopped swap, recovered by the host's plat_swap_recover and by SaveStore.recover from the same state: the same files after, the same refusals"""
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            subprocess.run(['cc', '-std=gnu11', '-I', REPO / 'runtime', '-I', REPO / 'runtime/base',
                            '-o', d / 'recover', Path(__file__).with_name('save_recovery.c')], check=True)
            refused = {'pend1_gone', 'foreign', 'foreign_dir', 'group_short', 'group_duplicate', 'group_foreign', 'group_missing', 'group_link', 'group_nested_link', 'group_conflict'}
            refused.update({'slots_missing', 'slots_occupied', 'slots_link', 'slots_restore', 'slots_trailing', 'slots_nul', 'slots_padding', 'slots_short', 'slots_space'})
            for name, make in scenarios(d).items():
                with self.subTest(name):
                    host, app = d / 'host' / name, d / 'app' / name
                    sh, sa = make(host), make(app)
                    before = tree(host)
                    rh = subprocess.run([str(d / 'recover'), str(sh)], capture_output=True, text=True)
                    ra = self.java('recover', sa)
                    self.assertEqual(tree(host), tree(app), f'{name}: host {rh.stdout!r}, app {ra.stdout!r}')
                    if name in refused:
                        self.assertIn('[RED]', rh.stdout); self.assertTrue(ra.stdout.startswith('refused'), ra.stdout)
                        self.assertEqual(tree(host), before, f'{name}: a refused marker changes nothing')
                    else:
                        if name not in ('emptied_copy', 'emptied_restore'): self.assertNotIn('[RED]', rh.stdout)   # the emptied copy is logged: stage 1 refused, the marker dropped
                        self.assertFalse(ra.stdout.startswith('refused'), ra.stdout)
                        if name in ('emptied_copy', 'emptied_restore'): self.assertEqual((sh / 'slot0.bin').read_text(), 'slot0 new', 'the save survives')
                        if name == 'clear': self.assertEqual(tree(sh), {'empty': None})
                        if name == 'clear_back':
                            key = str(sh.relative_to(host))
                            self.assertEqual(tree(host), {'saves': None, key: None, key + '.new': None,
                                                         key + '/slot0.bin': b'slot0 old', key + '/stale.bin': b'stale'})
                            self.assertEqual(self.java('recover', sa).stdout.strip(), 'nothing')
                            continue
                        if name == 'clear_done':
                            self.assertEqual(tree(sh), {'empty': None})
                            self.assertEqual(tree(str(sh) + '.re'), {'slot0.bin': b'slot0 old', 'stale.bin': b'stale'})
                        if name.startswith('slots_'):
                            self.assertEqual(tree(sh), {'empty': None})
                            self.assertEqual(tree(str(sh) + '.re'), {'keep': b'earlier'})
                            self.assertEqual(self.java('recover', sa).stdout.strip(), 'nothing')
                        if name == 'user_restore': self.assertEqual(tree(sh), {'first': b'moved', 'second': b'next'})
                        if name == 'both_markers': self.assertEqual((sh / 'slot0.bin').read_text(), 'new')
                        if name == 'own_old': self.assertEqual(tree(host), before); continue
                        if name.startswith('group_'):
                            self.assertEqual(tree(sh), {'slot0.bin': b'new', 'd': None, 'd/x': b'x'})
                            self.assertEqual(tree(str(sh) + '_device'), {'slot': b'new device'})
                            self.assertEqual(tree(str(sh) + '_user_' + '0' * 31 + '2'), {'slot': b'new user'})
                            self.assertFalse(any('.commit-' in k for k in tree(host)))
                            self.assertEqual(self.java('recover', sa).stdout.strip(), 'nothing')
                        self.assertFalse(any(k.endswith(('.pend1', '.pend2', '.old', '.restore', '.new')) for k in tree(host)), f'{name}: {list(tree(host))}')


if __name__ == '__main__':
    unittest.main()
