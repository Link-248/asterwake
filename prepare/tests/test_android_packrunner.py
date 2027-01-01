"""The on-device packer's tool runner (platform/android/ondevice/dm_pack.c RUNNER, android/ONDEVICE.md): the Python it runs each tool with comes from the compiled packer and run
here, in a Python of its own. A run that ends with an uncaught exception or a sys.exit(<text>) leaves a [RED] line in the step's log, the reason Prepare's card
shows (PackService's Tail reads only [RED] lines; before, an exception left only its traceback, and the card said "exit code 1" with no reason); an exit code
or red() is passed on as it was."""
import json
import sysconfig
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DM_PACK = REPO / 'platform/android/ondevice/dm_pack.c'

TOOLS = {
    'raises.py': 'import os\ndef f(): raise FileNotFoundError(2, "No such file", "/x/romfs/a.bin")\nprint("progress: 1/2", flush=True)\nf()\n',
    'red_then_raises.py': 'print("[RED] /a.bin: an earlier red line (its shaders are left out)", flush=True)\nraise KeyError("vs_lib.bin")\n',
    'memory.py': 'raise MemoryError()\n',
    'full.py': 'import errno\nraise OSError(errno.ENOSPC, "full", "module.r.tmp")\n',
    'worker.py': 'raise RuntimeError("shader worker, the batch from 1234: OSError: [Errno 28] No space left on device")\n',
    'log_full.py': 'import errno, sys\nclass Full:\n    def write(self, text): raise OSError(errno.ENOSPC, "full")\n    def flush(self): pass\nsys.stderr = Full()\nraise RuntimeError("worker stopped")\n',
    'exit_text.py': 'import sys\nsys.exit("usage: exit_text.py <in> <out>")\n',
    'exit_red.py': 'import sys\nsys.exit("[RED] the dump has no RomFS")\n',
    'exit_code.py': 'import sys\nsys.exit(3)\n',
    'ok.py': 'print("done")\n',
    # what the split does: every shader's code in a table of the module, which the module's own functions hold in a cycle; and the collector left off (vk_android_build.py's workers)
    # a worker interpreter as the shader build's: its tables frozen and still held when it closes
    'workers.py': 'from concurrent import interpreters as ci\nit = ci.create()\nit.exec("import gc\\ngc.disable()\\nHELD = [[i, str(i)] for i in range(300000)]\\ndef f(): return HELD\\ngc.freeze()")\nit.close()\n',
    'keeps.py': 'import gc\ngc.disable()\nHELD = [bytes(1 << 20) for _ in range(64)]\ndef f(): return HELD\n',
}

DRIVER = '''import errno, gc, io, json, os, resource, sys, tracemalloc
ns = {}
exec(compile(sys.argv[1], 'dm_pack.c RUNNER', 'exec'), ns)
d = sys.argv[2]
out = {}
for t in sorted(os.listdir(d)):
    if not t.endswith('.py'): continue
    log = os.path.join(d, t + '.log')
    traced = t == 'keeps.py'   # (tracemalloc and worker interpreters crash Python 3.14 together)
    if traced: tracemalloc.start()
    code = ns['run'](os.path.join(d, t), [], [], log); left = tracemalloc.get_traced_memory()[0]
    if traced: tracemalloc.stop()
    with open(log, encoding='utf-8') as f: out[t] = [code, f.read().splitlines(), left, gc.isenabled()]
def full(*args):
    raise OSError(errno.ENOSPC, "full")
opener = ns['_open']
for where in ('open', 'flush', 'close'):
    stream = io.StringIO()
    if where != 'open': setattr(stream, where, full)
    ns['_open'] = full if where == 'open' else lambda log: stream
    out[where] = ns['run'](os.path.join(d, 'ok.py'), [], [], 'log')
ns['_open'] = opener
out['resumed'] = ns['run'](os.path.join(d, 'ok.py'), [], [], os.devnull)
peaks = []   # the process's peak after 2 and after 6 more rounds of a worker: grows by a worker's memory each round when a close leaves it
if sys.version_info >= (3, 14):
    for n in (2, 6):
        for _ in range(n): ns['run'](os.path.join(d, 'workers.py'), [], [], os.devnull)
        peaks.append(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss * (1 if sys.platform == 'darwin' else 1024))
print(json.dumps([out, peaks]))
'''


def runner_source(directory):
    exe = Path(directory, 'runner')
    strip = '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'
    subprocess.run(['cc', '-std=gnu11', '-ffunction-sections', '-fdata-sections', strip, '-pthread',
                    '-I', sysconfig.get_path('include'), '-I', DM_PACK.parent, '-x', 'c', '-', '-o', exe],
                   input='#include "dm_pack.c"\nint main(void) { return fputs(RUNNER, stdout) < 0; }',
                   text=True, check=True)
    return subprocess.check_output([exe], text=True)


class Runner(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory(prefix='packrunner_') as d:
            for name, text in TOOLS.items(): Path(d, name).write_text(text)
            r = subprocess.run([sys.executable, '-c', DRIVER, runner_source(d), d], capture_output=True, text=True)
            assert r.returncode == 0, r.stderr
            cls.runs, cls.peaks = json.loads(r.stdout)

    def last_red(self, tool):   # what PackService's Tail takes for the card: the log's last line starting with "[RED] "
        reds = [l for l in self.runs[tool][1] if l.startswith('[RED] ')]
        return reds[-1] if reds else None

    def test_exception_gives_a_reason(self):
        code, lines = self.runs['raises.py'][:2]
        self.assertEqual(code, 1)
        self.assertIn('Traceback (most recent call last):', lines, 'the traceback stays in the log')
        self.assertEqual(self.last_red('raises.py'), "[RED] FileNotFoundError: [Errno 2] No such file: '/x/romfs/a.bin' (raises.py:2)")
        self.assertEqual(lines[-1], self.last_red('raises.py'), 'after the traceback')

    def test_exception_after_another_red_line(self):   # the card names the exception, not an earlier file's red line
        self.assertEqual(self.runs['red_then_raises.py'][0], 1)
        self.assertEqual(self.last_red('red_then_raises.py'), "[RED] KeyError: 'vs_lib.bin' (red_then_raises.py:2)")

    def test_memory_error(self):   # PrepareText.toolStopped: "MemoryError" in the line gives the out-of-memory text
        self.assertEqual(self.runs['memory.py'][0], 1)
        self.assertEqual(self.last_red('memory.py'), '[RED] MemoryError (memory.py:1)')

    def test_full_storage(self):
        self.assertEqual(self.runs['full.py'][0], -28)
        self.assertIn('[Errno 28]', self.last_red('full.py'))
        self.assertIn('[Errno 28]', self.last_red('worker.py'))
        self.assertEqual(self.runs['log_full.py'][:2], [-28, []])
        for where in ('open', 'flush', 'close'):
            self.assertEqual(self.runs[where], -28, where)
        self.assertEqual(self.runs['resumed'], 0)

    def test_exit_text_is_a_red_line(self):
        self.assertEqual(self.runs['exit_text.py'][:2], [1, ['[RED] usage: exit_text.py <in> <out>']])
        self.assertEqual(self.runs['exit_red.py'][:2], [1, ['[RED] the dump has no RomFS']], 'red() is not prefixed twice')

    def test_codes_pass_through(self):
        self.assertEqual(self.runs['exit_code.py'][:2], [3, []])
        self.assertEqual(self.runs['ok.py'][:2], [0, ['done']])

    def test_nothing_stays_after_a_run(self):   # the steps and the queued games run in one process: 64 MB a run stayed for all of them
        code, _, left, enabled = self.runs['keeps.py']
        self.assertEqual(code, 0)
        self.assertLess(left, 8 << 20, 'the tool\'s memory is given back when it ends')
        self.assertTrue(enabled, 'the next tool has the collector on')

    def test_a_closed_worker_leaves_nothing(self):
        if not self.peaks: self.skipTest('needs Python 3.14 (interpreters)')
        self.assertEqual(self.runs['workers.py'][0], 0)
        self.assertLess(self.peaks[1] - self.peaks[0], 40 << 20, 'six more workers of about 40 MB each')


if __name__ == '__main__':
    unittest.main()
