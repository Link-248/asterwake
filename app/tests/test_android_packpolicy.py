"""The on-device job's automatic pause (app/src/ondevice PackPolicy.java, used by PackService) on the JVM: battery below 20 % and not charging, charger preference and play.
Also the readings each pause writes to the step's log. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

APP = Path(__file__).resolve().parents[1] / "src"
PROBES = APP.parent / "tests/java/library"
SRC = APP / 'ondevice/java/dev/nxnative/android/library/PackPolicy.java'
TEST = PROBES / 'PackPolicyProbe.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Policy(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='packpolicy_'))
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', str(cls.tmp), str(SRC), str(TEST)], check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_on(self, *lines):
        r = subprocess.run(['java', '-cp', str(self.tmp), 'dev.nxnative.android.library.PackPolicyProbe', *lines], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.splitlines()

    def test_the_line_of_games_is_whole_for_a_reader_in_another_process(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC.with_name('PrepareQueue.java')), str(APP / 'main/java/dev/nxnative/android/formats/Streams.java'), str(TEST.with_name('PrepareQueueProbe.java'))], check=True)
            r = subprocess.run(['java', '-Dfile.encoding=UTF-8', '-cp', d, 'dev.nxnative.android.library.PrepareQueueProbe', d], capture_output=True, text=True)
            self.assertEqual((r.returncode, r.stdout), (0, 'ok\n'), r.stderr)

    def test_resume_in_pack_only_for_manual_quota_recovery(self):
        # API level, automatic, state, reason. A failed retry on an older install stored "refused" over "timeout".
        cases = [('35 0 paused timeout', True), ('37 0 paused refused', True), ('34 0 paused refused', False),
                 ('35 1 paused timeout', False), ('37 1 paused refused', False), ('37 0 running timeout', False),
                 ('37 0 paused user', False), ('37 0 paused battery', False), ('37 0 paused play', False)]
        out = self.run_on(*(f'resume {args}' for args, _ in cases))
        self.assertEqual(out[:-1], [str(expected).lower() for _, expected in cases])

    def test_a_step_a_game_stopped_gives_its_memory_back(self):   # reason, RssAnon and VmSwap in kB, a layer build running
        out = self.run_on('ends play 1833000 22000 0', 'ends play 60000 47000 0', 'ends play 380000 40000 0', 'ends battery 1833000 22000 0', 'ends play 1833000 22000 1')
        self.assertEqual(out[:-1], ['1855000 true', '107000 false', '420000 true', '1855000 false', '1855000 false'])

    def test_a_game_waits_only_for_jobs_that_hold_memory(self):   # process, its own memory in kB
        out = self.run_on('holds app:pack 1833000', 'holds app:pack 107000', 'holds app:gpu_prepare 50000', 'holds app:nx_convert 2000000', 'holds app 900000', 'holds app:game 9000000')
        self.assertEqual(out[:-1], ['true', 'false', 'true', 'true', 'false', 'false'])

    def test_a_starting_game_keeps_only_its_own_files_cached(self):
        with tempfile.TemporaryDirectory() as root:
            for name, mb in [('games/a.nup', 20), ('games/b.nup', 20), ('packs/a/shaders/lib', 20), ('packs/b/shaders/lib', 20), ('packs/b/small', 1), ('temp/a/cache', 20), ('temp/b/cache', 20), ('saves/b', 20)]:
                path = Path(root, name)
                path.parent.mkdir(parents=True, exist_ok=True)
                with path.open('wb') as f: f.truncate(mb << 20)
            out = self.run_on(f'cached {root} games/a.nup packs/a temp/a')
        self.assertEqual(sorted(out[:-1]), ['games/b.nup', 'packs/b/shaders/lib', 'temp/b/cache'])

    def test_a_charging_job_goes_on_only_after_the_time_limit(self):   # API level, state, reason. "running": Android ended the process in the middle of such a job
        cases = [('35 paused timeout', True), ('37 paused refused', True), ('37 running -', True), ('34 paused refused', False), ('33 running -', False),
                 ('37 paused user', False), ('37 paused battery', False), ('37 done -', False), ('37 failed -', False)]
        out = self.run_on(*(f'charging {args}' for args, _ in cases))
        self.assertEqual(out[:-1], [str(expected).lower() for _, expected in cases])
        app = ET.parse(APP / 'ondevice/AndroidManifest.xml').find('application')
        android = '{http://schemas.android.com/apk/res/android}'
        job, service = (app.find(f"service[@{android}name='.{n}']") for n in ('ChargingPrepare', 'PackService'))
        self.assertEqual(job.get(android + 'permission'), 'android.permission.BIND_JOB_SERVICE')   # else Android refuses the job
        self.assertEqual(job.get(android + 'process'), service.get(android + 'process'))   # it calls the service directly

    def test_only_retry_stale_steps_once(self):
        cases = [(step, generated, code, retried) for step in ('identify', 'rewrite', 'split', 'shaders', 'pack')
                 for generated in (0, 1) for code in (-1, 0, 1, 2, 3, 4, 5) for retried in (0, 1)]
        out = self.run_on(*(f'retry {s} {g} {c} {r}' for s, g, c, r in cases))
        allowed = {('pack', 0, 3, 0), ('pack', 1, 3, 0), ('pack', 0, 4, 0), ('pack', 1, 4, 0), ('split', 1, 4, 0)}
        self.assertEqual(out[:-1], [str(case in allowed).lower() for case in cases])

    def test_timed_out_job_keeps_its_place_ahead_of_the_queue(self):
        # Busy, waiting, active, requested, remembered for Resume. Only the interrupted job can reclaim its place.
        cases = [('0 1 - A A', False), ('0 1 - C A', True), ('0 1 - C -', True),
                 ('0 1 B A A', True), ('0 1 A A -', False), ('1 1 - A A', True), ('0 0 - A -', False),
                 ('0 0 B A -', True), ('0 0 B B -', False)]   # interrupted before the second game arrived
        out = self.run_on(*(f'queue {args}' for args, _ in cases))
        self.assertEqual(out[:-1], [str(expected).lower() for _, expected in cases])

    def test_an_update_by_itself_waits_behind_what_runs_waits_or_was_cut_off(self):   # busy, waiting, active, requested
        cases = [('0 0 - A', False), ('1 0 B A', True), ('0 1 - A', True), ('0 0 B A', True), ('0 0 A A', False), ('1 1 A A', False)]
        out = self.run_on(*(f'automatic {args}' for args, _ in cases))
        self.assertEqual(out[:-1], [str(expected).lower() for _, expected in cases])

    def test_resume_screen_is_private_and_runs_in_the_service_process(self):
        app = ET.parse(APP / 'ondevice/AndroidManifest.xml').find('application')
        android = '{http://schemas.android.com/apk/res/android}'
        screen = app.find(f"activity[@{android}name='.prepare.PrepareResumeActivity']")
        service = app.find(f"service[@{android}name='.PackService']")
        self.assertEqual(screen.get(android + 'exported'), 'false')
        self.assertEqual(screen.get(android + 'process'), service.attrib[android + 'process'])

    def test_shader_workers_adapt_to_the_phone(self):
        # request (0 = Auto), available CPUs, MiB available, Android's low-memory threshold, low flag
        cases = [('0 8 8192 512 0', 7), ('0 12 12000 512 0', 11), ('8 4 8192 512 0', 3),
                 ('0 1 800 512 0', 1), ('3 12 12000 512 0', 3), ('8 8 2560 512 0', 2),
                 ('8 8 2560 1024 0', 1), ('0 8 8000 512 1', 1), ('1 8 8192 512 0', 1)]
        values = self.run_on(*(f'shaders {args}' for args, _ in cases))
        self.assertEqual(list(map(int, values[:len(cases)])), [expected for _, expected in cases])

    def reasons(self, *lines):
        return [l.split('\t')[0] for l in self.run_on(*lines)[:-1]]

    def test_temperature_does_not_pause_preparation(self):
        for plugged in (0, 1):
            rows = self.run_on(*(f'80 {plugged} {th}' for th in range(-1, 7)))
            for th, row in zip(range(-1, 7), rows[:-1], strict=True):
                self.assertTrue(row.startswith(f'-\tthermal status {th} '), row)

    def test_battery(self):   # below 20 % on battery pauses, and says battery, whatever the heat
        self.assertEqual(self.reasons('19 0 0', '19 1 0', '20 0 0', '10 0 3'),
                         ['battery', '-', '-', 'battery'])

    def test_a_game_pauses_and_its_kills_do_not_count(self):   # a game of this app runs: the job waits ("play"), and Android ending its process then does not count toward failure
        out = [l.split('\t') for l in self.run_on('80 1 0 1', '80 1 0 0', '10 0 0 1')[:-1]]
        self.assertEqual([(r[0], r[2]) for r in out], [('play', 'false'), ('-', 'true'), ('battery', 'false')])

    def test_a_long_step_that_gets_further_each_time_is_not_a_failure(self):   # what the best run before had left (-1: never got there), done, total
        """The search and the translation keep what they made. Android ended a three-hour translation twice and the third start gave up, with most of it done"""
        cases = [('-1 0 20000', True), ('12000 8000 20000', False), ('12000 8399 20000', False), ('12000 8400 20000', True), ('3 1 3', True), ('2 1 3', False), ('0 3 3', False), ('5 0 0', False)]
        out = self.run_on(*(f'further {args}' for args, _ in cases))
        self.assertEqual(out[:-1], [str(expected).lower() for _, expected in cases])

    def test_only_while_charging(self):   # the player's choice: off the charger the job waits; a game or an empty battery is named first
        self.assertEqual(self.reasons('80 0 0 0 1', '80 1 0 0 1', '80 0 0 1 1', '10 0 0 0 1', '80 0 0 0 0'),
                         ['charger', '-', 'play', 'battery', '-'])

    def test_readings(self):
        out = self.run_on('80 1 3')
        self.assertEqual(out[0].split('\t')[1], 'thermal status 3 (severe), headroom 0.50, battery 80 %, charging')
        self.assertEqual(out[-1], 'thermal status 1 (light), headroom not known, battery 50 %')

    def test_work_does_not_promise_smooth_play_or_a_single_pass(self):
        main = APP / 'main'
        text = ET.parse(main / 'res/values/strings.xml').find('string[@name="groups_work_once"]').text
        self.assertNotRegex(text.lower(), r'once|smooth')
        self.assertRegex(text.lower(), 'shader|graphics')
        self.assertIn('play', text)


if __name__ == '__main__':
    unittest.main()
