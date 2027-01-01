"""The on-device job's automatic pause (app/src/ondevice PackPolicy.java, used by PackService) on the JVM: battery below 20 % and not charging, charger preference and play.
Also the readings each pause writes to the step's log. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'ondevice/java/dev/nxnative/android/PackPolicy.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/PackPolicyJvmTest.java'
SERVICE = launcher_src.APP / 'ondevice/java/dev/nxnative/android/PackService.java'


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
        r = subprocess.run(['java', '-cp', str(self.tmp), 'dev.nxnative.android.PackPolicyJvmTest', *lines], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.splitlines()

    def test_reopening_home_keeps_interrupted_attempts(self):
        """Exercise the service's actual restart choices against the Job counter: Home's own recovery keeps it, the player's start and an app update do not."""
        service = SERVICE.read_text()
        job = SERVICE.with_name('Job.java').read_text()
        home = SERVICE.with_name('Ondevice.java').read_text()
        self.assertIn('setAction(PackService.ACTION_RESUME_QUEUE)', home.split('void resumeCutOff(int left)', 1)[1].split('void pause()', 1)[0])

        def statement(start):
            pos = service.index(start)
            return service[pos:service.index(';', pos) + 1]

        counters = job[job.index('synchronized String stepState(String s)'):job.index('/** A step\'s count')]
        gpu = job[job.index('synchronized int gpuStarts()'):job.index('private ComputeProgress.Pass pass;')]
        resume = next(line for line in job.splitlines() if 'synchronized void resumeGpuByUser()' in line)
        prepare = service[service.index('if (userStart)'):service.index('if (!receiptOnly || otherDone(j))')]
        report = service[service.index('private boolean reportPackExit('):service.index('private ApplicationExitInfo packExit(')]
        returned = service.split('String why = tail.reason();', 1)[1].split('if (code == PackEngine.NO_SPACE', 1)[0]
        source = '''package dev.nxnative.android;
import java.util.*;
class Job {
    static final String ACTION_START = "start", ACTION_RESUME_QUEUE = "home", ACTION_GPU_RECHECK = "gpu", EXTRA_AUTOMATIC = "auto", EXTRA_RESUME_REPLY = "reply";
    static final String[] STEPS = {"split"};
    static class JSONException extends RuntimeException {}
    static class JobHistory { static void add(JSONObject o, String line) {} }
    static class SystemClock { static long elapsedRealtime() { return 1; } }
    static class PrepareProgress { static class Rate {} }
    PrepareProgress.Rate rate;
    static class JSONObject {
        Map<String,Object> values = new HashMap<>();
        int optInt(String k, int d) { return (int)values.getOrDefault(k,d); }
        int optInt(String k) { return optInt(k,0); }
        long optLong(String k) { return ((Number)values.getOrDefault(k, 0L)).longValue(); }
        long getLong(String k) { return (long)values.get(k); }
        String optString(String k, String d) { return (String)values.getOrDefault(k,d); }
        JSONObject put(String k, Object v) { if (v == null) remove(k); else values.put(k,v); return this; } void remove(String k) { values.remove(k); }
    }
    JSONObject step = new JSONObject(), o = new JSONObject();
    JSONObject step0(String s) { return step; } JSONObject step(String s) { return step; }
    ''' + counters + statement('private static final int MAX_STARTS') + '''
    boolean automatic, missing, updated, reply, graphics;
    int reason = ApplicationExitInfo.REASON_CRASH_NATIVE;
    int next() { return graphics ? -1 : 0; }
    static long installed(Job j) { return j.updated ? 400L : 100L; }
    class ApplicationExitInfo {
        static final int REASON_CRASH_NATIVE = 5, REASON_CRASH = 4, REASON_LOW_MEMORY = 3, REASON_SIGNALED = 2;
        int getPid() { return 1; } int getStatus() { return reason == REASON_SIGNALED ? 9 : 0; }
        String getDescription() { return reason == REASON_SIGNALED ? "lowmem" : ""; }
        long getRss() { return 0; } long getPss() { return 0; }
        int getReason() { return reason; }
    }
    ApplicationExitInfo packExit(Job j, long saved) { return missing ? null : new ApplicationExitInfo(); }
    void stepLog(Job j, String message) {}
    ''' + report + '''
    boolean hasExtra(String name) { return reply; }
    String state() { return "running"; }
    boolean getBooleanExtra(String name, boolean fallback) { return automatic; }
    ''' + gpu + resume + '''
    void prepareWorker(Job j, boolean userStart, boolean receiptOnly, Object reply) {
        ''' + prepare + '''
    }
    void recover(String action) {
        Job j = this, intent = action == null ? null : this;
        String path = enqueued ? null : "job";
        Object reply = null;
        boolean go = true;
        long previousSave = 300L;
        ''' + statement('boolean manual = ACTION_START') + statement('boolean receiptOnly = ACTION_GPU_RECHECK') + statement('boolean died =') + statement('if (go && receiptOnly && !died)') + statement('prepareWorker(j,') + '''
    }
    boolean enqueued;
    int workers(String s) {
        Job j = this; int requestedSplitWorkers = 4;
        PackPolicy.Budget budget = budget(8192, s);
        ''' + statement('if (j.starts(s) > 1)') + statement('int count = Math.max(1, Math.min(budget.split') + '''
        return count;
    }
    PackPolicy.Budget budget(long available, String s) {
        return new PackPolicy.Budget(8, 0, available << 20, 512L << 20, false, memoryLimited(s));
    }
    void returned(String s, String why) {
        Job j = this;
        ''' + returned + '''
        j.ended(s);
    }
    public static void main(String[] args) {
        List<String> failures = new ArrayList<>();
        for (String a : new String[]{null, "home", "auto", "retry", "updated", "resume", "queued", "missing"}) {
            Job j = new Job();
            j.enqueued = "queued".equals(a);
            j.automatic = "auto".equals(a); j.updated = "updated".equals(a); j.reply = "resume".equals(a);
            j.missing = j.updated || "missing".equals(a) || j.automatic || j.reply;
            String s = "split";
            j.start(s); j.crash(s, "native crash");
            for (int i = 2; i <= MAX_STARTS + 1; i++) {
                j.recover(j.automatic || "retry".equals(a) || j.enqueued ? ACTION_START : a == null ? null : ACTION_RESUME_QUEUE);
                int n = j.start(s);
                boolean retry = a != null && List.of("retry", "updated", "resume").contains(a);   // asked for, or not ended by the step itself
                if (n != (retry ? 1 : i) || (j.crash(s) == null) != (retry || j.missing) || j.workers(s) != (retry ? 4 : 1))
                    failures.add(a + " attempt " + i + " saw " + n + ", crash=" + j.crash(s) + ", workers=" + j.workers(s));
            }
            if ("missing".equals(a)) {
                j.ended(s);
                j.recover(ACTION_START);
                if (j.start(s) != 1 || j.workers(s) != 4) failures.add("Retry after the stop");
            }
        }
        for (int why : new int[]{ApplicationExitInfo.REASON_LOW_MEMORY, ApplicationExitInfo.REASON_SIGNALED, 0}) {
            Job j = new Job();
            String s = "split";
            PackPolicy.Budget first = j.budget(8192, s), tight = j.budget(1600, s);
            if (first.shaders != 7 || first.batch != 64 || first.windowMiB != 64 || tight.shaders != 1 ||
                    tight.windowMiB >= first.windowMiB || tight.batch >= first.batch) failures.add("free memory budget");
            j.start(s);
            if (why == 0) {
                j.returned(s, "[RED] MemoryError.bin: short read");
                if (j.memoryLimited(s)) failures.add("memory limit from a file name");
                j.returned(s, "[RED] MemoryError (reader.py:1)");
            } else {
                j.reason = why;
                j.recover(ACTION_RESUME_QUEUE);
            }
            j.start(s);
            if (j.workers(s) != 1) failures.add("search after memory pressure");
            j.ended(s);
            j.missing = true;
            j.recover(ACTION_START);
            if (j.start(s) != 1 || j.workers(s) != 1) failures.add("Retry forgot the memory limit");
            PackPolicy.Budget retry = j.budget(8192, s);
            if (retry.shaders != 1 || retry.rewrite != 1 || retry.batch >= tight.batch || retry.windowMiB >= tight.windowMiB)
                failures.add("Retry too large after memory recovered");
            j.stepState(s, "done");
            if (j.memoryLimited(s)) failures.add("completed step kept the memory limit");
        }
        for (String a : List.of("gpu", "home", "updated", "retry", "resume", "crash")) {
            Job j = new Job();
            j.graphics = true; j.missing = !"crash".equals(a);
            j.updated = "updated".equals(a); j.reply = "resume".equals(a);
            j.startGpuAttempt();
            j.gpuDisconnected(1000L, 2000L);
            j.gpuRetry();
            if (j.gpuLossStart() != 1000L || j.gpuLossEnd() != 2000L) failures.add("missing GPU disconnect after retry");
            j.recover("retry".equals(a) ? ACTION_START : j.reply || "home".equals(a) ? ACTION_RESUME_QUEUE : ACTION_GPU_RECHECK);
            int expected = List.of("updated","retry","resume").contains(a) ? 1 : 2;
            if (j.startGpuAttempt() != expected) failures.add("GPU recovery after " + a);
            if (j.gpuLossStart() != 0 || j.gpuLossEnd() != 0) failures.add("stale GPU disconnect on new pass");
        }
        if (!failures.isEmpty()) throw new AssertionError(failures);
    }
}'''
        p = self.tmp / 'Job.java'
        p.write_text(source)
        subprocess.run(['javac', '-cp', self.tmp, '-d', self.tmp, p], check=True)
        subprocess.run(['java', '-cp', self.tmp, 'dev.nxnative.android.Job'], check=True)

    def test_the_line_of_games_is_whole_for_a_reader_in_another_process(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC.with_name('PrepareQueue.java')), str(launcher_src.APP / 'main/java/dev/nxnative/android/Streams.java'), str(TEST.with_name('PrepareQueueJvmTest.java'))], check=True)
            r = subprocess.run(['java', '-Dfile.encoding=UTF-8', '-cp', d, 'dev.nxnative.android.PrepareQueueJvmTest', d], capture_output=True, text=True)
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
        src = SERVICE.read_text(encoding='utf-8')
        end = src[src.index('private void endForPlay('):]
        self.assertLess(end.index('save(j, true)'), end.index('killProcess'))   # the job is on the storage as waiting before the process ends
        self.assertIn('if (!restartsItself()) return;', end[:end.index('killProcess')])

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
        app = ET.parse(launcher_src.APP / 'ondevice/AndroidManifest.xml').find('application')
        android = '{http://schemas.android.com/apk/res/android}'
        job, service = (app.find(f"service[@{android}name='.{n}']") for n in ('ChargingPrepare', 'PackService'))
        self.assertEqual(job.get(android + 'permission'), 'android.permission.BIND_JOB_SERVICE')   # else Android refuses the job
        self.assertEqual(job.get(android + 'process'), service.get(android + 'process'))   # it calls the service directly
        src = SERVICE.read_text(encoding='utf-8')
        limit = src[src.index('void onTimeout('):]
        self.assertIn('ChargingPrepare.schedule(this)', limit[:limit.index('stopSelf();')])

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
        app = ET.parse(launcher_src.APP / 'ondevice/AndroidManifest.xml').find('application')
        android = '{http://schemas.android.com/apk/res/android}'
        screen = app.find(f"activity[@{android}name='.PrepareResumeActivity']")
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

    def test_status_and_estimate(self):
        job = SERVICE.with_name('Job.java').read_text()
        service = SERVICE.read_text()
        screen = SERVICE.with_name('Ondevice.java').read_text()
        self.assertIn('optionalGpu = job.gpuPhase() && "running".equals(st)', screen)
        self.assertIn('optionalGpu ? job.gpuStepText() : job.statusText(alive)', screen)
        self.assertIn('String full = j.summary(false);', service)
        eta = job[job.index('    private long eta(int i)'):].split('\n    }', 1)[0]
        self.assertIn('if (!"running".equals(state())', eta)
        self.assertIn('return alive && "running".equals(state()) && started > 0', job)

    def test_battery(self):   # below 20 % on battery pauses, and says battery, whatever the heat
        self.assertEqual(self.reasons('19 0 0', '19 1 0', '20 0 0', '10 0 3'),
                         ['battery', '-', '-', 'battery'])

    def test_a_game_pauses_and_its_kills_do_not_count(self):   # a game of this app runs: the job waits ("play"), and Android ending its process then does not count toward failure
        out = [l.split('\t') for l in self.run_on('80 1 0 1', '80 1 0 0', '10 0 0 1')[:-1]]
        self.assertEqual([(r[0], r[2]) for r in out], [('play', 'false'), ('-', 'true'), ('battery', 'false')])
        src = SERVICE.read_text(encoding='utf-8')
        self.assertRegex(src, r'if \(!PackPolicy\.killCounts\(playing\)\) \{[^}]*j\.endedAll\(\);')   # the sticky restart forgets the start a game's kill ended
        self.assertRegex(src, r'if \(remembered != null\) \{\s*j\.state\("paused", "play", null\);\s*save\(j, true\);\s*stopSelf\(startId\);\s*return START_NOT_STICKY;')   # and does not come back during the game
        self.assertIn('"paused".equals(j.state()) && PackPolicy.waits(j.reason())', src)   # a job waiting for a game comes back after a kill too

    def test_a_long_step_that_gets_further_each_time_is_not_a_failure(self):   # what the best run before had left (-1: never got there), done, total
        """The search and the translation keep what they made. Android ended a three-hour translation twice and the third start gave up, with most of it done"""
        cases = [('-1 0 20000', True), ('12000 8000 20000', False), ('12000 8399 20000', False), ('12000 8400 20000', True), ('3 1 3', True), ('2 1 3', False), ('0 3 3', False), ('5 0 0', False)]
        out = self.run_on(*(f'further {args}' for args, _ in cases))
        self.assertEqual(out[:-1], [str(expected).lower() for _, expected in cases])
        job = (SERVICE.with_name('Job.java')).read_text(encoding='utf-8')
        at = job.index('PackPolicy.further(')
        self.assertIn('j.put("starts", 1)', job[at:at + 300])

    def test_only_while_charging(self):   # the player's choice: off the charger the job waits; a game or an empty battery is named first
        self.assertEqual(self.reasons('80 0 0 0 1', '80 1 0 0 1', '80 0 0 1 1', '10 0 0 0 1', '80 0 0 0 0'),
                         ['charger', '-', 'play', 'battery', '-'])

    def test_readings(self):
        out = self.run_on('80 1 3')
        self.assertEqual(out[0].split('\t')[1], 'thermal status 3 (severe), headroom 0.50, battery 80 %, charging')
        self.assertEqual(out[-1], 'thermal status 1 (light), headroom not known, battery 50 %')

    def test_first_long_job_can_offer_notifications(self):
        home = SRC.with_name('Ondevice.java').read_text()
        service = home[home.index('        void startService(Job j, boolean'):home.index('        /** from: who asked')]
        # Run the permission part of resume too, stopping before the service binding and GPU checks.
        at = home.index('        void resume()')
        resume = home[at:home.index('            gpuSent = null;', at)] + '}'
        source = r"""
package dev.nxnative.android;
import java.io.File;
public class Notify {
    static class android { static class os { static class Build { static class VERSION { static int SDK_INT; } } } }
    static class Manifest { static class permission { static String POST_NOTIFICATIONS = "notifications"; } }
    static class PackageManager { static int PERMISSION_GRANTED = 0; }
    static class Intent {
        Intent(Object a, Class<?> c) {}
        Intent setAction(String s) { return this; }
        Intent setIdentifier(String id) { return this; }
        Intent putExtra(String k, Object v) { return this; }
    }
    static class PackService {
        static String ACTION_START, EXTRA_JOB, EXTRA_AUTOMATIC, EXTRA_PLAIN_START;
        static boolean joinsChargingQueue(App a, Job j, boolean automatic) { return a.joining; }
        static String identifier(Job j) { return j.file.getPath(); }
    }
    static class PrepareResumeActivity {}
    static class Context { static int BIND_AUTO_CREATE = 1; }
    static class SystemClock { static long elapsedRealtime() { return 1; } }
    static class Job {
        File file = new File("job");
        String state() { return "pending"; } String reason() { return ""; }
        String titleId() { return "game"; } long version() { return 0; }
    }
    static class Profile {
        static boolean ordinary;
        static Profile of(String id) { return ordinary ? new Profile() : null; }
        boolean prepareOnImport(long v) { return true; }
    }
    static class Prefs { static SharedPreferences open(App a, String store) { return a.prefs; } }
    static class SharedPreferences {
        boolean asked;
        boolean getBoolean(String name, boolean base) { return asked; }
        SharedPreferences edit() { return this; }
        SharedPreferences putBoolean(String name, boolean value) { asked = value; return this; }
        void apply() {}
    }
    static class App {
        final SharedPreferences prefs = new SharedPreferences();
        boolean joining;
        int starts, requests, queued, grant = -1;
        int checkSelfPermission(String p) { return grant; }
        void startActivity(Intent i) {}
        void startForegroundService(Intent i) { starts++; }
        void startService(Intent i) { starts++; queued++; }
        boolean bindService(Intent i, Object c, int f) { return true; }
        void requestPermissions(String[] p, int code) {
            if (starts == 0 || code != ASK_NOTIFY || !p[0].equals("notifications")) throw new AssertionError("permission before work");
            requests++;
        }
    }
    static final int ASK_NOTIFY = 101;
    App a = new App(); boolean userAsked, bound, resumed = true, offerNotify; Object silentGpu; Job job; long resumedAt;
    Notify h = this;
    static class R { static class string { static int big_pages_prepare; } }
    static class BigPages { static boolean asks(App a, String id) { return false; } static void ask(App a, String id, int go, Runnable yes, Runnable no) {} }
    void show() {}
    void post(Runnable r) {} void reveal(App a) {} boolean sheetShowing() { return false; } void scheduleTick() {}
""" + service + resume + r"""
    public static void main(String[] args) {
        Profile.ordinary = Boolean.parseBoolean(args[0]);
        Notify n = new Notify();
        android.os.Build.VERSION.SDK_INT = 32;
        n.startService(new Job(), true);
        if (n.a.requests != 0 || n.a.starts != 1) throw new AssertionError("before Android 13");
        android.os.Build.VERSION.SDK_INT = 33;
        n.a.grant = 0; n.startService(new Job(), true);
        if (n.a.requests != 0 || n.a.starts != 2) throw new AssertionError("already granted");
        n.a.grant = -1; n.startService(new Job(), true);
        if (n.a.requests != 1 || n.a.starts != 3) throw new AssertionError("first job with notifications off");
        n.startService(new Job(), false);
        if (n.a.requests != 1 || n.a.starts != 4) throw new AssertionError("asked again after refusal");
        n = new Notify(); n.resumed = false;
        n.startService(new Job(), true);
        if (!n.offerNotify || n.a.requests != 0 || n.a.starts != 1) throw new AssertionError("background request");
        n.resume();
        if (n.offerNotify || n.a.requests != 1) throw new AssertionError("deferred offer");
        android.os.Build.VERSION.SDK_INT = 35;
        n = new Notify(); n.a.joining = true;
        n.startService(new Job(), true);
        if (n.a.requests != 1 || n.a.queued != 1 || n.a.starts != 1) throw new AssertionError("queued offer");
    }
}
"""
        file = self.tmp / 'Notify.java'
        file.write_text(source)
        subprocess.run(['javac', '-cp', str(self.tmp), '-d', str(self.tmp), str(file)], check=True)
        for ordinary in ('true', 'false'):
            with self.subTest(ordinary=ordinary):
                result = subprocess.run(['java', '-cp', str(self.tmp), 'dev.nxnative.android.Notify', ordinary], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_work_does_not_promise_smooth_play_or_a_single_pass(self):
        main = launcher_src.APP / 'main'
        work = (main / 'java/dev/nxnative/android/GroupsWork.java').read_text()
        self.assertIn('R.string.groups_work_once', work)
        text = ET.parse(main / 'res/values/strings.xml').find('string[@name="groups_work_once"]').text
        self.assertNotRegex(text.lower(), r'once|smooth')
        self.assertRegex(text.lower(), 'shader|graphics')
        self.assertIn('play', text)


if __name__ == '__main__':
    unittest.main()
