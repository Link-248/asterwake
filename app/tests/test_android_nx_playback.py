"""Exercise the Android NX input and pack identity checks with a file-picker stand-in."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from test_launcher import compile_launcher, RES


HERE = Path(__file__).resolve().parent


def nxformat_source():
    """The pinned NXFormat source CMake builds from: NXFORMAT_SOURCE_DIR, for a machine that has it unpacked."""
    source = os.environ.get('NXFORMAT_SOURCE_DIR')
    return Path(source) if source and shutil.which('cargo') else None


class Converter(unittest.TestCase):
    @unittest.skipUnless(nxformat_source(), 'no cargo, or NXFORMAT_SOURCE_DIR not set')
    def test_patched_converter_under_android_storage(self):
        """Staged as platform/android/host/CMakeLists.txt does it. nx_restore.rs hides an ancestor folder as Android hides /storage/emulated."""
        host = Path(__file__).resolve().parents[2] / 'platform/android/host'
        with tempfile.TemporaryDirectory() as tmp:
            packer = Path(tmp) / 'packer'
            shutil.copytree(nxformat_source() / 'packer', packer)
            shutil.copytree(nxformat_source() / 'ffi', Path(tmp) / 'ffi')
            shutil.copy(host / 'nx_restore.rs', packer / 'src/import/restore.rs')
            subprocess.run(['git', 'apply', '--no-index', str(host / 'nxformat-android.patch')], cwd=tmp, check=True)
            subprocess.run(['cargo', 'test', '--locked', '--lib', 'restore::tests'], cwd=packer, check=True)


class ConversionProgress(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'no C compiler')
    def test_frontend_progress_is_per_run_and_waits_for_verification(self):
        host = HERE.parents[1] / 'platform/android/host'
        with tempfile.TemporaryDirectory() as tmp:
            test = Path(tmp) / 'progress.c'
            test.write_text(r'''
#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
typedef struct nxformat_cancel nxformat_cancel;
#include "nxconvert_progress.h"
int main(void) {
    Conversion a = {0}, b = {0};
    assert(!progress_line(&a, "PASS nx_bytes=500"));
    assert(progress_line(&a, "@PROGRESS\t0") && a.percent == 0);
    assert(progress_line(&a, "@TOTAL\t4294967296"));
    assert(progress_line(&a, "@TOTAL\t4294967296"));
    assert(progress_line(&a, "@PROGRESS\t2147483648") && a.percent == 25);
    assert(progress_line(&a, "@PROGRESS\t4294967296") && a.percent == 50);
    assert(progress_line(&a, "@TOTAL\t8589934592"));
    assert(progress_line(&a, "@PROGRESS\t4294967296") && a.percent == 50);
    assert(progress_line(&a, "@PROGRESS\t17179869184") && a.percent == 99);
    assert(progress_line(&a, "@PROGRESS\t17179869185") && a.percent == 99);
    assert(progress_line(&b, "@TOTAL\t100"));
    assert(progress_line(&b, "@PROGRESS\t3") && b.percent == 3);
}
''')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', host, 'progress.c', '-o', 'progress'],
                           cwd=tmp, check=True)
            subprocess.run(['./progress'], cwd=tmp, check=True)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Playback(unittest.TestCase):
    def test_inputs_publication_and_recovery(self):
        from test_nup import module, npdm, two_bases, write_nup
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            title = 0x0100000000CB0000
            pair = two_bases(root / 'pair', original=title, second=title + 1, record=title + 1)
            for name in ('original', 'restored', 'patch', 'addon'):
                src = root / name
                folder = src / ('updates/1' if name == 'patch' else 'base')
                (folder / 'exefs').mkdir(parents=True)
                (folder / 'romfs').mkdir()
                (folder / 'exefs/main').write_bytes(module(name.encode()))
                (folder / 'exefs/main.npdm').write_bytes(npdm(title))
                if name == 'addon':
                    (src / 'dlc/0100000000cb1001/0/romfs').mkdir(parents=True)
                write_nup(src, root / (name + '.nup'), '--raw')
            classes, _ = compile_launcher(root)
            export = '--add-exports=java.base/jdk.internal.org.objectweb.asm=ALL-UNNAMED'
            subprocess.run(['javac', export, '-d', root, HERE / 'NxFaults.java'], check=True)
            subprocess.run(['java', export, '-cp', root, 'NxFaults', root / 'product'], check=True)
            subprocess.run(['java', '-ea', f'-Dlauncher.res={RES}', '-cp', classes,
                            'dev.nxnative.android.PlaybackProbe', pair], cwd=root, check=True)


if __name__ == '__main__':
    unittest.main()
