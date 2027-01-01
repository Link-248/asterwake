"""Import worker policy, persistence and native results. Binder cases run in test_launcher."""
from contextlib import ExitStack
import select
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile, ZipInfo

APP = Path(__file__).resolve().parents[1] / "src"
PROBES = APP.parent / "tests/java/library"
REPO = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class GpuPrepareClient(unittest.TestCase):
    def test_shader_reader_version(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            for name in ('libpython3.14', 'libnxpack', 'libcra', 'libzbicdec', 'libnxaes'):
                (root / (name + '.so')).write_bytes(b'first')
            with ZipFile(root / 'python.zip', 'w') as z: z.writestr('module.py', 'first')
            def reader(year, readme, archive='first'):
                with ZipFile(root / 'tools.zip', 'w') as z:
                    for path, data in [('prepare/shaders/shader_split.py', 'same'), ('prepare/formats/nup.py', archive), ('titles/example/README.md', readme)]:
                        z.writestr(ZipInfo(path, (year, 1, 1, 0, 0, 0)), data)
                return subprocess.check_output([sys.executable, REPO / 'prepare/formats/split_reader.py', root, root], text=True).strip()
            version = reader(2025, 'old')
            self.assertRegex(version, '^[0-9a-f]{16}$')
            self.assertEqual(version, reader(2026, 'new'))
            self.assertNotEqual(version, reader(2026, 'new', 'second'))
            (root / 'libcra.so').write_bytes(b'second')
            self.assertNotEqual(version, reader(2025, 'old'))

    def test_cross_process_game_priority(self):
        src = APP / 'main/java/dev/nxnative/android/library'
        probe = PROBES / 'GpuCacheLeaseProbe.java'
        with tempfile.TemporaryDirectory() as d, ExitStack() as processes:
            subprocess.run(['javac', '-d', d, str(src / 'SaveStore.java'), str(src / 'GpuCacheLease.java'), str(probe)], check=True)
            def receive(proc):
                self.assertTrue(select.select([proc.stdout], [], [], 5)[0], 'timed out waiting for lease holder')
                return proc.stdout.readline().strip()

            def start(build):
                proc = processes.enter_context(subprocess.Popen(
                    ['java', '-cp', d, 'dev.nxnative.android.library.GpuCacheLeaseProbe', d, build],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True))
                processes.callback(proc.kill)
                self.assertEqual(receive(proc), 'ready')
                return proc

            def ask(proc, command):
                proc.stdin.write(command + '\n')
                proc.stdin.flush()
                return receive(proc)

            worker, player, next_worker, other = [start(k) for k in ('a', 'a', 'a', 'b')]
            self.assertEqual(ask(worker, 'compile'), 'acquired')
            self.assertEqual(ask(player, 'play'), 'waiting')
            self.assertEqual(ask(worker, 'priority'), 'play')
            self.assertEqual(ask(next_worker, 'compile'), 'waiting')
            self.assertEqual(ask(other, 'compile'), 'acquired', 'a separate build must remain independent')
            packaged_worker, packaged_player = start(''), start('')
            self.assertEqual(ask(packaged_worker, 'compile'), 'acquired')
            self.assertEqual(ask(packaged_player, 'play'), 'waiting')
            packaged_worker.kill()
            packaged_worker.wait(timeout=5)
            self.assertEqual(ask(packaged_player, 'play'), 'acquired')
            worker.kill()
            worker.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'compile'), 'waiting', 'compiler jumped ahead of the waiting game')
            self.assertEqual(ask(player, 'play'), 'acquired')
            self.assertEqual(ask(next_worker, 'compile'), 'waiting')
            player.kill()
            player.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'priority'), 'none', 'game death left a stale reservation')
            self.assertEqual(ask(next_worker, 'compile'), 'acquired', 'import did not regain the cache')
            waiting = start('a')
            self.assertEqual(ask(waiting, 'play'), 'waiting')
            waiting.kill()
            waiting.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'priority'), 'none', 'abandoning Play must clear the preemption request')


if __name__ == '__main__':
    unittest.main()
