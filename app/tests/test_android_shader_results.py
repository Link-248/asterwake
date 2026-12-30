"""The Android app's Retry of the shaders step: ShaderResults.java (app/src/ondevice) removes the kept results of shaders that failed, so a rerun of
vk_android_build.py translates them again instead of failing on them every time (DMSH_VK_REQUIRE_ALL). The result files here are written in the tool's own layout
(vk_results.py write_result: its RESULT_MAGIC, the JSON head's length as uint32 LE, the head, the modules). Skipped without a JDK."""
import json
import os
from unittest.mock import patch
import sys
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
SRC = launcher_src.APP / 'ondevice/java/dev/nxnative/android/ShaderResults.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/ShaderResultsJvmTest.java'
sys.path.insert(0, str(REPO)); import prepare  # noqa: E702 (its folders)
import vk_results
from vk_results import RESULT_MAGIC, write_result


def result(d, key, st, err, refl=None, modules=()):
    with patch.multiple(vk_results, create=True, RES=str(d), VKV='bdf12a2caade', INPUTS='0123456789ab', RAW=False, VAL_ID='v2025.1',
                        STAGE_OF={key: 'ps'}, _split_scope=None):
        payload = (refl, [(v, len(b), b, 0, None) for v, b in modules]) if refl else None
        write_result(key, st, err, payload, None)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Retry(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='shres_'))
        cls.classes = cls.tmp / 'classes'
        subprocess.run(['javac', '-d', str(cls.classes), str(SRC), str(TEST)], check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_on(self, d):
        r = subprocess.run(['java', '-cp', str(self.classes), 'dev.nxnative.android.ShaderResultsJvmTest', str(d)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return [l.split(' ', 1)[1].split('\t') for l in r.stdout.splitlines()]

    def test_drops_only_failures(self):
        d = self.tmp / 'xlate'; d.mkdir()
        big = {'bindings': [{'kind': 'ubo', 'set': 0, 'binding': i, 'name': 'x' * 40} for i in range(200)]}   # a head far longer than the start the app reads first
        result(d, '00000000000000aa', 'ok', '', big, [('', b'\x03\x02\x23\x07' * 50)])
        result(d, '00000000000000bb', 'translation failed', 'out of memory "here"')
        result(d, '00000000000000cc', 'spirv-val failed', 'ID 12 has not been defined')
        result(d, '00000000000000dd', 'reflection failed', 'ValueError: no slot')
        (d / '00000000000000ee.r').write_bytes(b'DMVKRES1\x00')   # cut short: left for the tool, which rebuilds it
        (d / '00000000000000ff.r').write_bytes(b'not a result')
        (d / 'x.r.tmp').write_bytes(b'')
        got = self.run_on(d)
        self.assertEqual([g[:2] for g in got], [['00000000000000bb', 'translation failed'], ['00000000000000cc', 'spirv-val failed'], ['00000000000000dd', 'reflection failed']])
        self.assertEqual(got[1][2], 'ID 12 has not been defined')
        self.assertEqual(sorted(p.name for p in d.iterdir()), ['00000000000000aa.r', '00000000000000ee.r', '00000000000000ff.r', 'x.r.tmp'])
        self.assertEqual(self.run_on(d), [])   # a second Retry finds nothing more to drop

    def test_no_folder(self):   # a first run: the tool has made no results yet
        self.assertEqual(self.run_on(self.tmp / 'missing'), [])

    def test_status_after_long_head(self):   # "st" past the first 4 KiB (a head whose earlier fields grew): the whole head is read
        d = self.tmp / 'long'; d.mkdir()
        h = {'vk': 'x' * 5000, 'key': '0000000000000011', 'st': 'translation failed', 'err': 'e'}
        j = json.dumps(h, separators=(',', ':')).encode()
        (d / '0000000000000011.r').write_bytes(RESULT_MAGIC + struct.pack('<I', len(j)) + j)
        self.assertEqual([g[:2] for g in self.run_on(d)], [['0000000000000011', 'translation failed']])

    def seed(self, cache, title, step):
        r = subprocess.run(['java', '-cp', str(self.classes), 'dev.nxnative.android.ShaderResultsJvmTest', 'seed', str(cache), title, step], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.strip()

    def test_a_new_build_starts_from_the_newest_other_build_of_its_game(self):
        p = self.tmp / 'prepare'
        older, newer = p / '0100F43008C44000-1-bb' / 'shaders', p / '0100F43008C44000-0-aa' / 'shaders'
        older.mkdir(parents=True); newer.mkdir(parents=True)
        (older / 'x.r').write_bytes(b'older')
        (newer / '00000000000000aa.r').write_bytes(b'kept'); (newer / 'proofs.json').write_text('{}'); (newer / '00000000000000bb.r.7.tmp').write_bytes(b'')
        os.utime(older, (1, 1))
        (p / '0100000000010000-0-cc' / 'shaders').mkdir(parents=True)   # another game's
        (p / '0100000000010000-0-cc' / 'shaders' / 'y.r').write_bytes(b'other game')
        mine = p / '0100F43008C44000-393216-dd'
        self.assertIn('starts from 0100F43008C44000-0-aa: 2 files, 2 linked', self.seed(mine, '0100F43008C44000', 'shaders'))
        self.assertEqual(sorted(f.name for f in (mine / 'shaders').iterdir()), ['.seeded', '00000000000000aa.r', 'proofs.json'])
        self.assertEqual((mine / 'shaders' / '00000000000000aa.r').stat().st_ino, (newer / '00000000000000aa.r').stat().st_ino)   # linked, not copied
        self.assertFalse((mine / '.shaders.seed').exists())
        self.assertEqual(self.seed(mine, '0100F43008C44000', 'shaders'), 'seed null')   # its own folder now: left as it is
        self.assertEqual(self.seed(p / '0100000000020000-0-ee', '0100000000020000', 'shaders'), 'seed null')   # no other build of that game
        self.assertEqual(self.seed(mine, '0100F43008C44000', 'split'), 'seed null')   # no build has that step's folder
        early = p / '0100F43008C44000-262144-ff'   # a step begun without a seed, paused after one result: the other build's results take its place
        (early / 'shaders').mkdir(parents=True); (early / 'shaders' / '00000000000000cc.r').write_bytes(b'own')
        self.assertIn('replacing 1 of its own', self.seed(early, '0100F43008C44000', 'shaders'))
        self.assertEqual(sorted(f.name for f in (early / 'shaders').iterdir()), ['.seeded', '00000000000000aa.r', 'proofs.json'])
        self.assertEqual(sorted(f.name for f in early.iterdir()), ['shaders'])
        far = p / '0100F43008C44000-458752-ab'   # an unseeded run with more results than the other build: kept
        (far / 'shaders').mkdir(parents=True)
        for k in ('1', '2', '3'): (far / 'shaders' / f'{k}.r').write_bytes(b'own')
        self.assertEqual(self.seed(far, '0100F43008C44000', 'shaders'), 'seed null')
        self.assertEqual(len(list((far / 'shaders').iterdir())), 3)


if __name__ == '__main__':
    unittest.main()
