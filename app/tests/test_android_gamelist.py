"""Home's list and the pack build check of the Android launcher on the JVM: javac compiles BuildCheck, GameList, Frontend, Nup, Zstd, Pack, Profile and ShaderLibs
with a stub BuildConfig and app/src/jvmtest's GameListJvmTest (its header). One card per game: the same file by any spelling or link, the same title and
build (a folder and its .nup), an older list's duplicates collapsed to the ready / last played entry. The build check: a pack fits a folder and the .nup made from it,
another build names every module whose build ID differs, a missing update, an unsupported build and a damaged .nup are told apart from it.
The three dump layouts (DumpLayout) and the RomFS check (RomfsCheck, game.tsv romfs_check) on folders and .nup files.
With NX_TEST_DKB_NUP set to a real Donkey Kong Bananza .nup (update 458752), or NX_TEST_DKB_DIR to its folder dump, the checks also run on it (read only); skipped otherwise. Skipped without a JDK."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
import launcher_src
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'app/tests')]; import prepare  # noqa: F401 (its folders)

REPO = Path(__file__).resolve().parents[2]
WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/GameListJvmTest.java'
FIX_TID = '0100000000AB0000'
FIX2 = '0100000000AC0000'   # a game whose supported build is its base, display version 1.8.0 (as Mario Kart World)
FIX3 = '0100000000AD0000'   # a game with a romfs_check row, as Donkey Kong Bananza's
CHECK = 'System/RegionLangMask.txt|4|main'   # build.gradle romfsChecksOf of titles/040074A01BF12000's romfs_check row
FIX4 = '0100000000AE0000'   # a game with a key:<name> romfs_check row, as Fire Emblem Fortune's Weave's
KEYCHECK = 'Fs.bin.zst|key:ReleaseName|002'   # titles/04007EF01F8AE000's row
DKB = ('040074A01BF12000', '458752', 'main=e25c90c1c136638885659fd55bf8a03b', 'sdk=18265daea2105b31f25346adfbbd09b5')

GENERAL = re.findall(r'"([0-9A-F]{16})"', re.search(r'List<String> GENERAL = List\.of\((.*?)\);', (SRC / 'Profile.java').read_text(), re.S)[1])   # games that start without their profile


def nso_id(seed):
    return bytes((seed * 31 + i) & 0xff for i in range(16)).hex()


STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_FPS_PLANS = "", NX_PACK_ENGINE = "real";
    public static final String NX_PROFILES = "%s\\tFixture\\t0\\tunknown\\t65536 main=%s sdk=%s\\n%s\\tDonkey Kong Bananza\\t0\\tunknown\\t%s %s %s\\t\\t\\t\\t\\t\\t%s"
            + "\\n%s\\tFixture Two\\t0\\tunknown\\t0 @1.8.0 main=%s sdk=%s"
            + "\\n%s\\tFixture Three\\t0\\tunknown\\t65536 main=%s sdk=%s\\t\\t\\t\\t\\t\\t%s"
            + "\\n0400000000CA0001\\tFixture Edition\\t0\\tunknown\\t0"
            + "\\n0100000000AF0000\\tTwo builds\\t0\\tunknown\\t0 main=%s sdk=%s;65536 main=%s sdk=%s"
            + "%s"
            + "\\n%s\\tFixture Four\\t0\\tunknown\\t131072 main=%s sdk=%s\\t\\t\\t\\t\\t\\t%s";
    public static final String NX_DMSH_VK_CHAIN = "c0ffee000001", NX_DMSH_VK_ABI = "abc123abc123";
}
''' % (FIX_TID, nso_id(2), nso_id(3), *DKB, CHECK, FIX2, nso_id(11), nso_id(3), FIX3, nso_id(2), nso_id(3), CHECK, nso_id(2), nso_id(3), nso_id(2), nso_id(4), ''.join(f'\\n{g}\\tGeneral\\t0\\tunknown\\t0' for g in GENERAL), FIX4, nso_id(2), nso_id(3), KEYCHECK)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class GameListJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='gamelist_'))
        (cls.tmp / 'stub').mkdir()
        (cls.tmp / 'stub/BuildConfig.java').write_text(STUB)
        (cls.tmp / 'stub/StatFs.java').write_text('package android.os; public class StatFs { public static long free = 1L << 40; public StatFs(String p) {} public long getAvailableBytes() { return free; } }')
        srcs = [launcher_src.APP / 'ondevice/java/dev/nxnative/android/DumpCheck.java', launcher_src.APP / 'ondevice/java/dev/nxnative/android/PrepareQueue.java', cls.tmp / 'stub/StatFs.java'] + [SRC / f'{n}.java' for n in ('BuildCheck', 'PartText', 'DumpLayout', 'RomfsCheck', 'GameList', 'Frontend', 'Nup', 'Npdm', 'Nsp', 'Pace', 'NspCrypto', 'Nacp', 'Zstd', 'Pack', 'Profile', 'VersionExtras', 'ShaderLibs', 'ShaderFailures', 'Streams')]
        r = subprocess.run(['javac', '-Xlint:all,-try', '-Werror', '-d', str(cls.tmp / 'classes'), str(WORDS), *map(str, srcs), str(TEST), str(cls.tmp / 'stub/BuildConfig.java')],
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *args):
        return subprocess.run(['java', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.GameListJvmTest', *map(str, args)], capture_output=True, text=True)

    def test_general_games_are_in_the_app(self):
        games = re.search(r'^nxGames=(.*)$', (REPO / 'app/gradle.properties').read_text(), re.M)[1].split(',')
        self.assertTrue(GENERAL and set(GENERAL) <= set(games), GENERAL)

    def test_frontend_launch(self):
        """Run the actual dispatch and Home redirect on folders with identical program 0 builds."""
        def part(file, start, end='\n    }'):
            s = (SRC / (file + '.java')).read_text()
            i = s.index(start)
            j = s.index(end, i)
            return s[i:j + (len(end) if end == '\n    }' else 0)]

        probe = self.tmp / 'Launch.java'
        probe.write_text(r'''package dev.nxnative.android;
import java.io.*;
import java.util.*;
import static dev.nxnative.android.GameListJvmTest.*;
class Context {}
class Launch extends Context {
    static List<Game> games = new ArrayList<>();
    static File packDir, second, missing;
    static boolean busy, saving, build, local, access = true;
    static String result;
    static Runnable ui;
    static int saves;
    static class NetIcons { static boolean due() { return false; } }
    static class Thread {
        Runnable r;
        Thread(Runnable r, String name) { this.r = r; }
        void start() { r.run(); }
    }
    static class PickedNup {
        static boolean is(Context c, String game) { return false; }
        static String problem(Context c, File f) { return null; }
    }
    static class Shortcuts { static String recentActivity(Context c) { return "recent"; } }
    Launch getComponent() { return this; }
    String getClassName() { return "recent"; }
    String getString(int id) { return ""; }
    static class Game implements GameList.View {
        ''' + part('Game', 'final String titleId,', 'boolean unnamed()') + '''
        public String gameDir() { return gameDir; } public long used() { return used; }
        static List<Game> load(Context c) { return games; }
        static void save(Context c, List<Game> list) { saves++; games = list; }
        ''' + part('Game', 'static void touch(') + '''
        ''' + part('Game', 'static boolean sameList(') + '''
        static void newer(Context c, String id, Game found, Game card) {}
        static void carry(Context c, Game a, Game b) {}
        boolean nxOnly(Context c) { return local; }
        static class Logs { static void i(String tag, String s) {} }
        static class GameNames { static String own(String data, String key, String name) { return ""; } }
        String orderId() { return ""; }
        ''' + part('Game', 'static Game put(Context c, Game g, List<String>') + '''
        static Game put(Context c, Game g) { return put(c, g, null); }
        ''' + part('Game', 'static boolean ready(Game g)') + '''
        ''' + part('Game', 'private static final Map<String, String> keys', '    /**\n     * The game into the list') + '''
    }
    static class Prefs {
        static Map<String,Boolean> choices = new HashMap<>();
        static Map<String,Long> times = new HashMap<>();
        static long playedMs(Context c, String id) { return times.getOrDefault(id, 0L); }
        static String gameNames(Context c, String... data) { return ""; }
        static Prefs of(Context c) { return new Prefs(); }
        static String gameKey(String k, String id) { return k + id; }
        boolean getBoolean(String k, boolean d) { return choices.getOrDefault(k, d); }
        boolean contains(String k) { return choices.containsKey(k); }
        Prefs edit() { return this; } Prefs putBoolean(String k, boolean b) { choices.put(k, b); return this; } void apply() {}
        static String layerEnv(Context c, String id) { return ""; }
        static String folder(Context c, String k) { return missing != null && k.equals("save_" + FIX_TID) ? missing.getPath() : null; }
    }
    static class Playable {
        ''' + part('Playable', 'static Pack pack(') + '''
    }
    static class AppStorage {
        static File root(Context c) { return packDir; }
        static File pack(Context c, String id) { return new File(second, id); }
        static File pack(Context c, File d, String id) { return second; }
        ''' + part('AppStorage', 'static File programPack(') + '''
    }
    static class CopyPlan { static boolean inApp(File root, String s) { return false; } }
    static class Folders {
        static File packFor(Context c, File game, String id) { return packDir; }
        ''' + part('Folders', 'static File goneSave(').replace('android.os.Environment.isExternalStorageManager()', 'access') + '''
    }
    static class Setting { static List<String> log = new ArrayList<>(); static void carry(Context c, String a, String e) { log.add(a + ">" + e); } static void carried(Context c, String a) {} }
    static class PackCheck { static String blocking(Context c, Pack p, File f) { return BuildCheck.build(p, f).message; } }
    static class SaveWork { static boolean busy(String id) { return saving && FIX_TID.equals(id); } }
    static class PackUi { static boolean busy(String id) { return busy && FIX_TID.equals(id); } }
    static class NxPlayback { static boolean only(Context c, String id, File d) { return local; } }
    static class Ondevice { static void playTakesLead(Context c) {} static void prepareProgram(Context c, File f, int i) { result = "prepare " + i; } }
    static class Toast { static int LENGTH_LONG; static Toast makeText(Context c, String s, int n) { return new Toast(); } void show() {} }
    static class R { static class string { static int home_program_needs_prepare, err_no_game_with_title_id, err_is_on_home_add_it, app_name; } }
    static class Tx { static String s(int i) { return ""; } }
    void runOnUiThread(Runnable r) { ui = r; }
    boolean isFinishing() { return false; }
    boolean isDestroyed() { return false; }
    void fail(String s) { throw new AssertionError(s); }
    void home(File f) { if (f == null) result = "library"; else new MainActivity().fromFrontend(f, 0); }
    void play(Game g) { result = "direct " + new File(g.gameDir).getName(); }
    static class StartGame {
        static boolean buildsFirst(Context c, Game g) { return build; }
    }
    static class MainActivity extends Launch {
        MainActivity a = this, addGames = this;
        void leavingForPlay() { returningFromPlay = true; }
        boolean onHome() { return true; } void page(boolean b) {}
        boolean returningFromPlay, refreshed;
        static class GameGrid {
            List<Game> games = Launch.games;
            boolean showing() { return true; }
        }
        GameGrid grid = new GameGrid();
        void refresh() { refreshed = true; }
        void resume(List<Game> games) {
            grid.games = games;
            ''' + part('MainActivity', 'if (grid.showing() && (returningFromPlay', 'returningFromPlay = false;') + '''
        }
        ''' + part('StartGame', 'private void start(Game g, Game artCard)', 'Intent intent =') + '''
        }
        boolean needAccess(File f) { if (!access) result = "access"; return !access; }
        void gamePicked(File f) { result = "add"; }
        void launch(Game g) {
            if (Edition.offered(g) && !Edition.chosen(this, g.titleId)) { result = "ask"; return; }
            Game chosen = Edition.forPlay(this, g);
            result = chosen == null ? "prepare" : Folders.goneSave(this, chosen) != null ? "save" :
                    SaveWork.busy(chosen.saveId()) ? "saving" : PackUi.busy(chosen.titleId) ? "busy" : "home " + chosen.titleId + " " + new File(g.gameDir).getName();
        }
        ''' + part('StartGame', 'void fromFrontend(').replace('FrontendLaunch.ready', 'Launch.ready') + '''
    }
    ''' + part('FrontendLaunch', 'static Game ready(', 'private void play(') + '''
    void recent(String tid) {
        Launch i = this;
        ''' + part('FrontendLaunch', 'if (i.getComponent()', '        Game pg') + '''
    }
    static List<String> failures = new ArrayList<>();
    record Tile(Game g, long editionMs) {}
    record Item(Game g, Tile ti, boolean ready) {}
    Launch a = this;
    ''' + part('GroupsHome', 'private long playedMs(Item i)', '\n') + '''
    void history(Game card, long expected) {
        Game g = Edition.shown(this, card);
        ''' + part('GameChecks', 'long editionMs = Edition.extraPlayedMs', '\n') + '''
        Tile ti = new Tile(card, editionMs);
        Item i = new Item(card, ti, true);
        List<Item> waiting = new ArrayList<>(), recent = new ArrayList<>(), fresh = new ArrayList<>();
        ''' + part('GroupsHome', 'if (!i.ready) waiting.add(i);', 'if (i.ready && updating') + '''
        ''' + part('GroupsHome', 'long played = i.g == null', 'return played > 0') + '''
        if (played != expected || recent.isEmpty() != (expected == 0))
            failures.add(card.gameDir + " expected " + expected + " got " + played + " recent " + recent.size());
    }
    void expect(File d, String wanted, boolean startImport) throws Exception {
        result = null;
        dispatch(ready(this, d, Pack.playableIdOf(d), true), d, null);
        busy |= startImport;
        verify(wanted);
    }
    void verify(String wanted) {
        while (ui != null) { Runnable r = ui; ui = null; r.run(); }
        busy = false;
        if (!wanted.equals(result)) failures.add(wanted + " got " + result);
        result = null;
    }
    static File made(File root, String id, String version, int sdk) throws Exception {
        File dir = pack(root, id, version, "main=" + id(2), "sdk=" + id(sdk)).dir;
        write(new File(dir, "shaders/v-c0ffee000001/dmsh_vk.lib"), library(id, 3));
        for (String m : List.of("main", "sdk")) write(new File(dir, m + ".android.key"), "ok");
        return dir;
    }
    public static void main(String[] args) throws Exception {
        Launch a = new Launch();
        File root = new File(args[0]);
        Profile.registry = new File(root, "registry");
        File plain = dump(new File(root, "plain"), 2), pair = dump(new File(root, "pair"), 2);
        File collection = dump(new File(root, "collection"), 2);
        String p1 = "0400000000AB0001";
        version(new File(pair, "base/program/1"), p1, 16, true);
        version(new File(collection, "base/program/1"), "0100000000AB0001", 17, true);
        packDir = made(new File(root, "pack"), FIX_TID, "65536", 3);
        Game g = new Game(FIX_TID, "Fixture", pair.getPath(), packDir.getPath());
        check(Edition.offered(g) && Game.key(g).equals(Game.key(plain.getPath(), FIX_TID)), "paired fixture");
        games.add(g);
        second = new File(root, "second");
        a.expect(pair, "ask", false);
        Edition.set(a, FIX_TID, false);
        a.byTitleId(p1, false);
        a.verify("home " + FIX_TID + " pair");
        Edition.set(a, FIX_TID, true);
        a.expect(pair, "prepare", false);
        made(second, p1, "0", 3);
        java.nio.file.Files.writeString(new File(second, "pack.tsv").toPath(), "program\\t1\\napplication\\t" + FIX_TID + "\\n", java.nio.file.StandardOpenOption.APPEND);
        check(FIX_TID.equals(Pack.read(second).saveId(p1)), "edition uses the application's save");
        a.byTitleId(FIX_TID, false);
        a.verify("home " + p1 + " pair");
        a.expect(pair, "home " + p1 + " pair", false);
        a.recent(p1);
        a.verify("home " + p1 + " pair");
        a.recent("0100000000000000");
        a.verify("library");
        Game edition = Edition.forPlay(a, g);
        check(Setting.log.contains(FIX_TID + ">" + p1) && Edition.settings(a, g).titleId.equals(p1), "the page has the settings of the version Play starts");
        Edition.set(a, FIX_TID, false);
        check(Edition.settings(a, g) == g, "and the Switch game's with the switch off");
        Edition.set(a, FIX_TID, true);
        File prepared = second;
        second = new File(root, "none");
        check(Edition.settings(a, g).titleId.equals(p1), "also before the Edition is prepared");
        second = prepared;
        new MainActivity().start(edition, g);
        if (games.get(0).used == 0) failures.add("edition did not touch its application card");
        Prefs.times.put(edition.titleId, 53000L);
        a.history(g, 53000);
        a.history(edition, 53000);
        a.history(new Game(FIX_TID, "Other", plain.getPath(), packDir.getPath()), 0);
        a.history(new Game(FIX_TID, "Collection", collection.getPath(), packDir.getPath()), 0);
        Prefs.times.put(FIX_TID, 29000L);
        Edition.set(a, FIX_TID, false);
        a.history(g, 82000);
        a.history(edition, 53000);
        a.history(new Game(FIX_TID, "Other", plain.getPath(), packDir.getPath()), 29000);
        Edition.set(a, FIX_TID, true);
        if (!Prefs.times.equals(Map.of(FIX_TID, 29000L, p1, 53000L))) failures.add("duration was rewritten");
        File basePack = packDir;
        packDir = new File(root, "not-made");
        games.set(0, new Game(FIX_TID, "Fixture", pair.getPath(), packDir.getPath()));
        a.recent(FIX_TID);
        a.verify("home " + p1 + " pair");
        packDir = basePack;
        games.clear();
        a.expect(plain, "direct plain", false);
        a.expect(pair, "home " + p1 + " pair", false);
        List<Game> before = List.copyOf(games);
        int writes = saves;
        a.expect(collection, "direct collection", false);
        if (!before.equals(games) || writes != saves) failures.add("unlisted sibling changed history");
        check(games.size() == 1 && games.get(0).gameDir.equals(plain.getPath()), "Home kept its copy");
        packDir = null;
        a.expect(pair, "home " + p1 + " pair", false);
        packDir = basePack;
        games.add(g);
        a.expect(pair, "home " + p1 + " pair", false);
        games.remove(g);
        missing = new File(root, "gone");
        a.expect(plain, "save", false);
        a.expect(pair, "save", false);
        missing.mkdirs();
        a.expect(plain, "direct plain", false);
        busy = true;
        a.expect(plain, "busy", false);
        a.expect(plain, "busy", true);
        a.dispatch(ready(a, plain, FIX_TID, true), plain, null);
        saving = true;
        a.verify("saving");
        saving = false;
        a.expect(new File(plain, "."), "direct plain", false);
        build = true;
        a.expect(plain, "home " + FIX_TID + " plain", false);
        access = false; local = true;
        a.expect(plain, "home " + FIX_TID + " plain", false);
        games.clear();
        local = false; access = true; missing = null;
        String two = "0100000000AF0000";
        File old = new File(root, "old"), newer = new File(root, "newer");
        version(new File(old, "base"), two, 2, true);
        version(new File(newer, "updates/65536"), two, 2, true);
        write(new File(newer, "updates/65536/exefs/sdk"), nso(4, 4096));
        packDir = made(new File(root, "new-pack"), two, "65536", 4);
        a.expect(newer, "home " + two + " newer", false);
        check(games.size() == 1 && Game.ready(games.get(0)), "new pack ready");
        packDir = made(new File(root, "old-pack"), two, "0", 3);
        a.expect(old, "home " + two + " old", false);
        check(games.size() == 1 && games.get(0).gameDir.equals(newer.getPath()), "Home kept the newer version");
        build = false;
        writes = saves;
        a.expect(old, "direct old", false);
        if (writes != saves || games.get(0).used != 0) failures.add("unlisted version changed history");
        games.add(g);
        MainActivity home = new MainActivity();
        home.start(g, g);
        if (games.get(1).used == 0) failures.add("Home play missed");
        home.returningFromPlay = false;
        before = List.copyOf(games);
        home.resume(before);
        if (home.refreshed) failures.add("unchanged Home refreshed");
        a.byTitleId(two, false);
        a.verify("direct newer");
        if (games.get(0).used == 0 || games.get(1).used != before.get(1).used) failures.add("shortcut did not touch its card");
        home.resume(before);
        if (!home.refreshed) failures.add("warm Home missed shortcut");
        writes = saves;
        a.recent(two);
        a.verify("direct newer");
        if (saves != writes + 1) failures.add("Recent Game missed");
        writes = saves;
        a.expect(pair, "home " + p1 + " pair", false);
        if (saves != writes) failures.add("Home redirect wrote history before Play");
        access = false;
        new MainActivity().fromFrontend(new File("other"), 1);
        check(result.equals("access"), "program access");
        access = true;
        new MainActivity().fromFrontend(new File("other"), 1);
        check(result.equals("prepare 1"), "program request");
        check(failures.isEmpty(), failures.toString());
    }
}
''')
        edition = self.tmp / 'Edition.java'
        edition.write_text((SRC / 'Edition.java').read_text().replace('import android.content.Context;', 'import static dev.nxnative.android.Launch.*;'))
        classes = self.tmp / 'classes'
        subprocess.run(['javac', '-cp', classes, '-d', classes, probe, edition, SRC / 'GameFile.java'], check=True)
        r = subprocess.run(['java', '-cp', classes, 'dev.nxnative.android.Launch', self.tmp / 'launch'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_prepare_update(self):
        """A supported update next to the old build. Run the actual Prepare choice and pack step's final check, with current tools and shaders."""
        java = launcher_src.APP / 'ondevice/java/dev/nxnative/android'
        panel = (java / 'Ondevice.java').read_text()
        service = (java / 'PackService.java').read_text()
        choose = panel[panel.index('f.build = PackCheck.blocking'):panel.index('if (f.build == null) f.code =')]
        need = panel[panel.index('boolean code = f.build'):panel.index('if (need == ShaderState.Need.NOTHING)')]
        finish = service[service.index('if (generated && s.equals("pack"))'):service.index('long t = j.stepTotal(i);', service.index('if (generated && s.equals("pack"))'))]
        probe = self.tmp / 'Update.java'
        probe.write_text('''package dev.nxnative.android;
import java.io.*;
import static dev.nxnative.android.GameListJvmTest.*;
class Update {
    static class PackCheck { static String blocking(Object a, Pack p, File d) { return BuildCheck.build(p, d).message; } }
    static class Prefs { static String layerEnv(Object a, String t) { return ""; } }
    final String tid = "0100000000AF0000";
    DumpCheck.Result r; String build; Boolean code = true; File pack;
    String titleId() { return tid; } boolean codeOnly() { return false; } void needsSearch() {} static void stepLog(Object j, String line) {} int program() { return 0; } long version() { return r.version; }
    void checkPack(String version, int sdk, boolean change) throws Exception {
        Update f = this, a = this; boolean again = false, repair = false, card = false;
        File pd = pack;
        Pack p = pack(pd, tid, version, "main=" + id(2), "sdk=" + id(sdk));
        for (String m : p.modules) write(new File(pd, m + ".android.key"), "key");
        write(new File(pd, "shaders/v-c0ffee000001/dmsh_vk.lib"), library(tid, 3));
        String lp = Pack.libraryProblem(pd, tid), env = "";
        check(lp == null && p.unfinishedModule() == null && BuildCheck.build(p, r.dump).ok(), "old and new both play");
        check(BuildCheck.played(p, r.dump) == (change ? 0 : 65536), "version actually played");
        ''' + choose + need + '''
        String error = finish();
        check(need == (change ? ShaderState.Need.CODE_ONLY : ShaderState.Need.NOTHING) && change == (error != null),
              "sdk " + sdk + ", selected " + r.version + ", played " + BuildCheck.played(p, r.dump) + ", Prepare " + need + ", publication error " + error);
    }
    String finish() throws IOException {
        Update j = this; File dump = r.dump; boolean generated = false; String s = "pack";
        ''' + finish + '''
        return null;
    }
    void run(File root) throws Exception {
        File d = new File(root, "dump"); pack = new File(root, "pack");
        GameListJvmTest.version(new File(d, "base"), tid, 2, true);
        GameListJvmTest.version(new File(d, "updates/65536"), tid, 2, true);
        write(new File(d, "updates/65536/exefs/sdk"), nso(4, 4096));
        r = DumpCheck.check(d, true);
        check(r.ok() && r.buildKey == null && r.version == 65536, "selected supported update " + r.error);
        checkPack("65536", 4, false);
        checkPack("0", 4, false);   // same code under a different version number
        checkPack("0", 3, true);    // old code still present and playable
        checkPack("65536", 3, true);   // a matching number alone is not enough
    }
    public static void main(String[] args) throws Exception { new Update().run(new File(args[0])); }
}
''')
        classes = self.tmp / 'classes'
        subprocess.run(['javac', '-cp', classes, '-d', classes, SRC / 'ShaderState.java', probe], check=True)
        subprocess.run(['java', '-cp', classes, 'dev.nxnative.android.Update', self.tmp / 'update'], check=True)

    def programs(self, case):
        """Run the service's list and the current card's branch on generated program packs. Supply the verdicts, job storage and Android calls."""
        java = launcher_src.APP / 'ondevice/java/dev/nxnative/android'
        service, panel, job = [(java / name).read_text() for name in ('PackService.java', 'Ondevice.java', 'Job.java')]
        home = (SRC / 'GameChecks.java').read_text()
        programs = service[service.index('private List<String> otherPrograms('):service.index('private void finished(Thread')]
        refresh = panel[panel.index('\n    }', panel.index('static boolean unreadOld(')) + 6:panel.index('private static final java.util.Set<String> lining')]
        checks = home[home.index('static int checks;'):home.index("/** The card's state, checked")]
        end = home.index('}, "nx-pack-check").start();')
        finish = home[home.rindex('a.runOnUiThread(', 0, end):end]
        verdict = home[home.index('Boolean ok = null;', home.index('void check(Game card')):home.index('boolean asks = problem != null')]
        card = home[home.index('if (!Boolean.FALSE.equals(code))'):home.index("// The app's own pack whose code")]
        adopt = job[job.index('static Job adopt('):job.index('\n    }', job.index('static Job adopt(')) + 6]
        probe = self.tmp / 'ProgramsCheck.java'
        probe.write_text(r'''package dev.nxnative.android;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import static dev.nxnative.android.GameListJvmTest.*;
class Context {
    static File dump;
    File getCacheDir() { return dump; } File getNoBackupFilesDir() { return dump; }
}
class ProgramsCheck extends Context {
    static String app = "0100000000CB0000";
    static Map<String, Job> saved = new HashMap<>();
    static List<Integer> starts = new ArrayList<>();
    static List<Runnable> work = new ArrayList<>();
    static boolean playing, dismissed, waiting, visible = true;
    static class Log { static void w(String tag, String s) { throw new AssertionError(s); } }
    static class JSONException extends Exception {}
    static class Job {
        static String[] STEPS = {"identify", "rewrite", "split", "shaders", "pack"};
        Map<String,Object> o = new HashMap<>();
        Set<String> done = new HashSet<>();
        DumpCheck.Result r; File file, pack;
        static File fileOf(File w) { return new File(w, "ondevice/job.json"); }
        static Job create(DumpCheck.Result r, File dir) throws JSONException {
            Job j = new Job(); j.r = r; j.pack = dir; j.file = fileOf(r.work); return j;
        }
        String titleId() { return r == null ? app : r.titleId; } File dump() { return dump; }
        int program() { return r == null ? 0 : r.program; } long version() { return r.version; }
        File pack() { return pack; } boolean apkChanged() { return false; }
        String state() { return (String)o.getOrDefault("state", "pending"); }
        static Job read(File f) throws IOException {
            Job j = saved.get(f.getPath()); j.o.put("state", Files.readString(f.toPath())); return j;
        }
        static boolean unfinished(File f) { return f.isFile() && !"done".equals(saved.get(f.getPath()).state()); }
        boolean stopped() { return List.of("failed", "paused").contains(state()); }
        boolean keepsShaders() { return o.containsKey("shader_cache"); }
        boolean gpuComplete() { return true; } String oldBuilt() { return null; } void oldBuilt(String s) {}
        void automatic(boolean b) { o.put("automatic", b); }
        void codeOnly(boolean b) { o.put("code_only", b); }
        void stepState(String s, String v) { if ("done".equals(v)) done.add(s); }
        void save() throws IOException { write(file, state()); saved.put(file.getPath(), this); }
        ''' + adopt + '''
    }
    static class AppStorage {
        static File pack(Context c, File d, String id) { return new File(d, id); }
        static File root(Context c) { return dump; }
        static File programPack(Context c, File d, String id) { File f = new File(d, id); return f.isDirectory() ? f : null; }
    }
    static class Edition { ''' + next(s for s in (SRC / 'Edition.java').read_text().splitlines() if 'static boolean isEdition(' in s) + ''' }
    static class Playable {
        static Pack pack(Context c, File d, String id, File dir) throws IOException {
            Pack p = Pack.read(dir);
            check(p.romfs(d) != null && BuildCheck.build(p, d).ok(), "program pack does not fit " + id);
            return p;
        }
    }
    static class PackCheck {
        static Boolean code(Context c, Pack p, File d) { return p.program == 4 ? null : p.program != 1 && p.program != 6; }
    }
    static class Prefs { static boolean shaderUpdateDismissed(Context c, String id, String chain) { return dismissed; } }
    static class PrepareLine {
        static List<String> queue(Context c) { return waiting ? List.of("", "paused") : List.of(""); }
    }
    static class PackService extends Context {
        static Job readJob(String path) throws IOException { return Job.read(new File(path)); }
        static void stepLog(Job j, String s) {}
        ''' + programs.replace('org.json.', '') + '''
    }
    static class Game {
        String titleId = app, gameDir = dump.getPath(), packDir = new File(dump, app).getPath();
        boolean onDemand, playable, legacy;
    }
    static class HomeScreen extends Context {
        HomeScreen a = this;
        ''' + checks + '''
        boolean homeForeground() { return visible; }
        void runOnUiThread(Runnable r) { r.run(); }
        void open() { checks++; card(); finish(); }
        void finish() { ''' + finish + ''' }
        void card() {
            Game g = new Game(), problem = null; File update = null; Job paused = null;
            boolean inside = false, plays = true;
            ''' + verdict + '''
            ''' + card + '''
        }
    }
    static class ExitWatch { static boolean gameRunning(Context c) { return playing; } }
    static class Ondevice {
        static HomeScreen a = new HomeScreen();
        static Ondevice panel = new Ondevice();
        static Set<String> autoTried = new HashSet<>();
        static java.util.concurrent.Executor UPDATE_CHECKS = work::add;
        void startService(Job j, boolean automatic) { check(automatic, "manual start"); starts.add(j.program()); }
        static boolean ownPack(File d, File p, String id) throws IOException { return Pack.read(p).madeByApp(); }
        static boolean unreadOld(Context c, File d, File p, String id) { return Profile.program(id) == 3; }
        static boolean failedOld(Context c, File d, File p, String id) { return false; }
        static boolean pairsOld(Context c, File d, File p, String id) { return Profile.program(id) == 2 || Profile.program(id) == 4; }
        ''' + refresh.replace('org.json.', '').replace('android.util.Log', 'Log') + r'''
    }
    static void home() {
        Ondevice.a.open();
        while (!work.isEmpty()) work.remove(0).run();
    }
    public static void main(String[] args) throws Exception {
        dump = new File(args[0], "dump"); Profile.registry = new File(args[0], "registry");
        version(new File(dump, "base"), app, 1, true);
        pack(new File(dump, app), app, "0", "main=" + id(1), "sdk=" + id(3));
        // Old code, old pairs, unread files, unknown code, current, external pack, missing Edition, missing game.
        for (int n = 1; n <= 8; n++) {
            String id = (n == 7 || args[1].equals("edition") && n == 1 ? "04" : "01") + "00000000CB000" + n;
            File dir = new File(dump, "base/program/" + n);
            version(dir, id, n, true);
            byte[] meta = npdm(id); meta[12] = 1; write(new File(dir, "exefs/main.npdm"), meta);
            if (n >= 7) continue;
            DumpCheck.Result r = DumpCheck.check(dump, true, false, n);
            check(r.ok(), r.error);
            File pd = new File(dump, id);
            pack(pd, id, "0", "main=" + id(n), "sdk=" + id(3));
            Files.writeString(new File(pd, "pack.tsv").toPath(), "program\t" + n + "\napplication\t" + app
                    + "\nsource_build\tmain=" + id(n) + "\nsource_build\tsdk=" + id(3) + (n == 6 ? "\n" : "\nmade_by\tapp old\n"), StandardOpenOption.APPEND);
            write(new File(pd, "shaders/v-" + BuildConfig.NX_DMSH_VK_CHAIN + "/dmsh_vk.lib"), "keep");
            Job j = Job.create(r, pd); j.o.put("state", "done"); j.save();
        }
        if (args[1].equals("guards")) {
            playing = true; home(); playing = false; Ondevice.autoTried.clear();
            waiting = true; home(); waiting = false; Ondevice.autoTried.clear();
            dismissed = true; home(); dismissed = false; Ondevice.autoTried.clear();
            android.os.StatFs.free = 0; home(); android.os.StatFs.free = 1L << 40; Ondevice.autoTried.clear();
            Ondevice.a.open(); visible = false; home(); visible = true;
            check(starts.isEmpty() && saved.values().stream().allMatch(j -> j.state().equals("done")), "changed a job without starting " + starts);
            Ondevice.autoTried.clear();
            for (Job j : saved.values()) if (j.program() <= 3) { j.o.put("state", "paused"); j.save(); }
            home();
            check(starts.isEmpty(), "resumed a paused update " + starts);
            return;
        }
        if (args[1].equals("home") || args[1].equals("failure")) {
            HomeScreen.checks = 1;
            Ondevice.a.open();
            check(starts.isEmpty() && work.isEmpty(), "started before cards finished");
            Ondevice.a.finish();
            home();
            check(starts.equals(List.of(1, 2, 3)), "current main, Home started " + starts);
            if (args[1].equals("failure")) {
                for (Job j : saved.values()) if (starts.contains(j.program())) { j.o.put("state", "failed"); j.save(); }
                starts.clear(); Ondevice.a.open(); check(work.isEmpty() && starts.isEmpty(), "retried on refresh " + starts);
                for (Job j : saved.values()) j.o.clear();   // only the state on disk survives
                Ondevice.autoTried.clear(); home(); check(starts.isEmpty(), "retried after restart " + starts);
            }
            return;
        }
        for (String path : new PackService().otherPrograms(new Job())) {
            Job j = saved.get(path); int n = j.program(); starts.add(n);
            if (n == 8) continue;
            check(Boolean.TRUE.equals(j.o.get("automatic")) && j.pack().getPath().equals(j.o.get("adopted")), "whole job " + n);
            check(j.done.equals(n == 1 ? Set.of("identify", "split", "shaders") : n == 2 ? Set.of("identify", "rewrite", "shaders")
                    : Set.of("identify", "rewrite")), "steps kept for " + n + ": " + j.done);
        }
        check(starts.equals(List.of(1, 2, 3, 8)), "after main, service queued " + starts);
    }
}
''')
        classes = self.tmp / 'classes'
        subprocess.run(['javac', '-cp', classes, '-d', classes, probe], check=True)
        subprocess.run(['java', '-cp', classes, 'dev.nxnative.android.ProgramsCheck', self.tmp / case, case], check=True)

    def test_playable_programs_after_prepare(self): self.programs('service')

    def test_programs_on_home_with_current_main(self): self.programs('home')

    def test_failed_program_on_reopening_home(self): self.programs('failure')

    def test_only_prepared_edition_is_updated(self): self.programs('edition')

    def test_program_update_guards(self): self.programs('guards')

    def test_edition_saves(self):
        """A program card and its base share Play's folder, including the picked save, every user and the device."""
        def part(name, start, end):
            s = (SRC / (name + '.java')).read_text()
            i = s.index(start)
            return s[i:s.index(end, i)]

        code = r'''
package dev.nxnative.android;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import static dev.nxnative.android.GameListJvmTest.*;
class EditionSave {
    static final String APP = "010015100B514000", EDITION = "040015100B514001";
    static final String OTHER = "2".repeat(32), REMOVED = "3".repeat(32);
    static final File root = new File("app").getAbsoluteFile(), game = new File("dump").getAbsoluteFile();
    static final Map<String,String> prefs = new HashMap<>();
    static class Context {}
    static class HomeScreen extends Context {
        boolean needAccess(File game) { return false; }
        void error(String s) {}
    }
    static class Tx { static String s(int key, Object... args) { return ""; } }
    static class R { static class string {
        static int err_cannot_be_read, game_not_restored, err_save_still_working, err_game_running_holds_save;
    } }
    static class Game {
        String titleId, gameDir = game.getPath(), packDir, name = "Edition";
        Game(String id, File pack) { titleId = id; packDir = pack.getPath(); }
        ''' + part('Game', 'private String saveId;', '/** True when the card') + '''
        static List<Game> cards;
        static List<Game> load(Context c) { return cards; }
    }
    static class AppStorage {
        static File root(Context c) { return root; }
        static File save(Context c, String id) { return new File(root, "saves/" + id); }
        static File firstSave(Context c, String id) { return new File(root, "private/" + id); }
    }
    static class Prefs {
        static String folder(Context c, String key) { return prefs.get(key); }
        static Prefs of(Context c) { return new Prefs(); }
        Prefs edit() { return this; }
        boolean commit() { return true; }
        Prefs putBoolean(String key, boolean value) { prefs.put(key, String.valueOf(value)); return this; }
        boolean getBoolean(String key, boolean fallback) { return Boolean.parseBoolean(prefs.getOrDefault(key, String.valueOf(fallback))); }
        String getString(String key, String fallback) { return prefs.getOrDefault(key, fallback); }
        static void put(Context c, String key, String value) { prefs.put(key, value); }
        ''' + part('Prefs', 'static String gameKey(', '/** Game settings › Console mode') + '''
        ''' + part('Prefs', '/** The old default save folder whose', '/** Where a game\'s save backups') + '''
        static File oldSaveDefault(File dir, String id) { return new File(dir.getParent(), "old/" + id); }
        static File backupsDir(File dir, String id) { return new File(dir.getParent(), "save-backups/" + id); }
    }
    static class Environment { static boolean isExternalStorageManager() { return true; } }
    static class Users {
        static final String FIRST = "1".repeat(32);
        static String uid = FIRST;
        static String defaultUid(Context c) { return uid; }
        static class User { String uid; User(String id) { uid = id; } }
        static List<User> list(Context c) { return List.of(new User(FIRST), new User(OTHER)); }
        ''' + part('Users', 'static java.io.File saveDir(', '/** The host\'s lines') + '''
    }
    static class Folders {
        ''' + part('Folders', 'static File save(Context', '/** The default save folder') + '''
        ''' + part('Folders', 'private static boolean isEmpty(', '\n}') + '''
    }
    static class SaveWork {
        static boolean busy(String id) { return false; }
        ''' + part('SaveWork', 'static File backups(', '/** Whether Back up saves') + '''
    }
    static class SaveUi {
        ''' + part('SaveUi', 'static List<SaveStore.Backup> copies(', '/** The Manage sheet') + '''
        ''' + part('SaveUi', 'private static boolean ready(', '/** Runs work') + '''
    }
    static class SaveZip {
        ''' + part('SaveZip', 'static File appBackups(', '/** The zip\'s file name') + '''
    }
    ''' + part('UpdateBackupUi', 'static List<UpdateBackup.Item> items(', 'private static String label(') + '''
    static String play(Pack pack, String id) throws IOException {
        ''' + 'String ' + part('GameStart', 'saveId = pack', '\n') + '''
        return saveId;
    }
    static String slot(File dir) throws IOException { return Files.readString(new File(dir, "slot").toPath()); }
    public static void main(String[] args) throws Exception {
        HomeScreen c = new HomeScreen();
        version(new File(game, "base/program/0"), APP, 16, true);
        version(new File(game, "updates/65536/program/1"), EDITION, 17, true);
        File packDir = new File("edition-pack");
        pack(packDir, EDITION, "65536", "main=" + id(17));
        Files.writeString(new File(packDir, "pack.tsv").toPath(), "program\\t1\\napplication\\t" + APP + "\\n", StandardOpenOption.APPEND);
        Game card = new Game(EDITION, packDir), base = new Game(APP, new File("base-pack"));
        File save = AppStorage.save(c, play(Pack.read(packDir), EDITION));
        File earlier = Prefs.oldSaveDefault(game, APP);
        write(new File(Users.saveDir(earlier, OTHER), "slot"), "earlier");
        assert Folders.save(c, card).equals(earlier);
        String program = APP.substring(0, 14) + "01";
        File soloPack = new File("solo-pack");
        String owner = play(pack(soloPack, program, "0", "main=" + id(18)), program);
        Game solo = new Game(program, soloPack);
        solo.gameDir = new File("solo-dump").getAbsolutePath();
        version(new File(solo.gameDir, "base"), program, 18, true);
        File oldSolo = Prefs.oldSaveDefault(new File(solo.gameDir), program);
        write(new File(oldSolo, "slot"), "solo");
        assert owner.equals(program) && Prefs.settingsId(owner).equals(APP);
        assert Prefs.markSaveInitialized(c, play(Pack.read(packDir), EDITION));
        assert Folders.save(c, card).equals(save) && Folders.save(c, base).equals(save);
        assert Folders.save(c, solo).equals(oldSolo) : "application marker hid the standalone save";
        prefs.clear();
        assert Prefs.markSaveInitialized(c, owner);
        assert Folders.save(c, card).equals(earlier) : "standalone marker hid the application save";
        prefs.clear();
        prefs.put("save_migrated@" + APP, oldSolo.getPath());
        assert Folders.save(c, solo).equals(AppStorage.save(c, owner)) && Folders.save(c, card).equals(earlier);
        Prefs.migratedFrom(c, APP, earlier.getPath());
        assert oldSolo.getPath().equals(Prefs.migratedFrom(c, owner));
        prefs.clear();
        prefs.put("save_migrated@" + APP, earlier.getPath());
        assert Folders.save(c, solo).equals(oldSolo) && slot(oldSolo).equals("solo");
        prefs.put("save_migrated@" + owner, oldSolo.getPath());
        assert Folders.save(c, solo).equals(AppStorage.save(c, owner)) : "migration before shared settings";
        Prefs.migratedFrom(c, owner, oldSolo.getPath());
        assert earlier.getPath().equals(Prefs.migratedFrom(c, APP));
        assert Folders.save(c, card).equals(save);
        write(new File(save, "slot"), "first");
        write(new File(SaveStore.device(save), "slot"), "shared");
        for (String uid : List.of(OTHER, REMOVED)) write(new File(Users.saveDir(save, uid), "slot"), uid);
        File stale = new File("old-pick").getAbsoluteFile();
        write(new File(stale, "slot"), "unrelated");
        prefs.put("save_" + EDITION, stale.getPath());
        assert save.equals(Folders.save(c, card)) : "Play uses " + save + ", card uses " + Folders.save(c, card);
        File copy = new File("copy").getAbsoluteFile();
        Files.createDirectory(copy.toPath());
        Folders.copyTree(Folders.save(c, card), copy);
        prefs.put("save_" + APP, copy.getPath());
        assert Folders.save(c, card).equals(copy) && Folders.save(c, base).equals(copy);
        assert SaveWork.backups(card).equals(SaveWork.backups(base)) && SaveWork.backups(card).getName().equals(APP);
        assert SaveWork.appBackups(c, card).equals(SaveWork.appBackups(c, base));
        SaveStore.backup(stale, Prefs.backupsDir(game, EDITION), "earlier");
        SaveStore.backup(stale, SaveZip.appBackups(root, EDITION), "local");
        assert SaveUi.copies(c, card).size() == 2 && SaveUi.copies(c, base).isEmpty();
        assert SaveUi.copies(c, card).stream().allMatch(b -> b.source.equals(stale.getPath()));
        Game.cards = List.of(card, base);
        List<UpdateBackup.Item> all = items(c);
        assert all.size() == 2 && all.stream().allMatch(it -> it.lock.equals(copy) && it.titleId.equals(APP));
        SaveStore.Target expected = Folders.userSave(c, card);
        try (SaveStore.Lock lock = SaveStore.lock(copy)) {
            assert UpdateBackup.inUse(all) && !SaveUi.ready(c, card, "restore", expected);
        }
        assert SaveUi.ready(c, card, "restore", expected);
        Users.uid = OTHER;
        assert !SaveUi.ready(c, card, "restore", expected) : "player changed during confirmation";
        Users.uid = Users.FIRST;
        List<UpdateBackup.Result> results = UpdateBackup.run(all, root, "update", null, null);
        assert results.size() == 3 && results.stream().allMatch(r -> r.outcome == UpdateBackup.Outcome.BACKED_UP);
        assert SaveUi.copies(c, card).size() == 5 && SaveUi.copies(c, base).size() == 3;
        assert slot(new File(results.get(0).detail, "device")).equals("shared");
        for (UpdateBackup.Result r : results) {
            assert slot(new File(r.detail, "main")).equals(slot(r.item.save));
            Users.uid = r.item.user.isEmpty() ? Users.FIRST : r.item.user.equals("22222222") ? OTHER : REMOVED;
            SaveStore.Target target = Folders.userSave(c, card);
            assert target.base.equals(copy) && target.main.equals(r.item.save);
            SaveStore.Backup b = SaveStore.backup(target, r.item.backups, "manual");
            assert slot(new File(b.dir, "device")).equals("shared");
            write(new File(target.main, "slot"), "changed");
            write(new File(SaveStore.device(copy), "slot"), "changed");
            SaveStore.restore(b.dir, target, r.item.backups, "undo");
            assert slot(target.main).equals(slot(Users.saveDir(save, Users.uid))) && slot(SaveStore.device(copy)).equals("shared");
        }
        File manifest = new File(packDir, "pack.tsv");
        String rows = Files.readString(manifest.toPath());
        Files.move(manifest.toPath(), new File(packDir, "backup.tsv").toPath());
        assert Folders.save(c, new Game(EDITION, packDir)).equals(copy) : "missing pack";
        for (String bad : List.of(rows.replace(EDITION, "040015100B514002"), rows.replace(APP, "010015100B515000"),
                rows.replace("program\\t1", "program\\t2"))) {
            write(manifest, bad);
            try { play(Pack.read(packDir), EDITION); throw new AssertionError("wrong pack accepted"); }
            catch (IOException rejected) {}
            assert Folders.save(c, new Game(EDITION, packDir)).equals(copy) : "replaced pack";
        }
        Game missing = new Game(EDITION, packDir);
        missing.gameDir = "offline";
        assert Folders.save(c, missing) == null && Folders.userSave(c, missing).main == null;
        Game.cards = List.of(missing, base);
        List<UpdateBackup.Item> mixed = items(c);
        assert !UpdateBackup.inUse(mixed) && UpdateBackup.blocked(mixed, root).isEmpty();
        List<UpdateBackup.Result> attempted = UpdateBackup.run(mixed, root, "mixed", null, null);
        assert attempted.size() == 4 && UpdateBackup.with(attempted, UpdateBackup.Outcome.FAILED).size() == 1;
        assert UpdateBackup.with(attempted, UpdateBackup.Outcome.FAILED).get(0).item.titleId.equals(EDITION);
        write(manifest, rows);
        assert Folders.save(c, missing).equals(copy) : "pack back";
        Pack single = pack(packDir, EDITION, "65536", "main=" + id(17));
        assert play(single, EDITION).equals(EDITION);
        assert Folders.save(c, card) == null : "pack changed while dialog open";
        assert !SaveUi.ready(c, card, "restore", expected);
        Game standalone = new Game(EDITION, packDir);
        standalone.gameDir = "standalone";
        version(new File(standalone.gameDir, "base"), EDITION, 17, true);
        assert Folders.save(c, standalone).equals(stale);
        Files.delete(manifest.toPath());
        assert Folders.save(c, standalone).equals(stale) : "standalone without pack";
        assert Folders.save(c, card).equals(copy) : "program card without pack";
        assert slot(stale).equals("unrelated") && slot(save).equals("first");
    }
}
'''
        run = self.tmp / 'save'
        run.mkdir()
        src = run / 'EditionSave.java'
        src.write_text(code)
        classes = str(self.tmp / 'classes')
        files = [SRC / f'{name}.java' for name in ('SaveStore', 'SaveMigrate', 'UpdateBackup', 'CopyPlan')]
        subprocess.run(['javac', '-cp', classes, '-d', classes, *files, src], check=True)
        r = subprocess.run(['java', '-ea', '-cp', classes, 'dev.nxnative.android.EditionSave'], cwd=run, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_list_and_build_check(self):
        run = self.tmp / 'run'
        run.mkdir()
        r = self.java(REPO, run, sys.executable)
        self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-3000:])
        self.assertRegex(r.stdout, r'^ok \d+')

    @unittest.skipUnless(os.environ.get('NX_TEST_DKB_NUP') and Path(os.environ.get('NX_TEST_DKB_NUP', '')).is_file(), 'NX_TEST_DKB_NUP: no real .nup')
    def test_real_dkb_nup(self):
        run = self.tmp / 'real'
        run.mkdir()
        r = self.java('real', os.environ['NX_TEST_DKB_NUP'], run, *DKB)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('real ok key=040074A01BF12000:458752:e25c90c1c136638885659fd55bf8a03b', r.stdout)

    @unittest.skipUnless(os.environ.get('NX_TEST_DKB_DIR') and Path(os.environ.get('NX_TEST_DKB_DIR', ''), 'updates/458752').is_dir(), 'NX_TEST_DKB_DIR: no real folder dump')
    def test_real_dkb_folder(self):
        """The real folder dump (base/, updates/458752/): the pack check and the RomFS check (its patched update RomFS's RegionLangMask.txt) pass, read only"""
        run = self.tmp / 'realdir'
        run.mkdir()
        r = self.java('real', os.environ['NX_TEST_DKB_DIR'], run, *DKB)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('real ok key=040074A01BF12000:458752:e25c90c1c136638885659fd55bf8a03b', r.stdout)


class DumpLayouts(unittest.TestCase):
    """prepare/formats/gamedump.py's side of the three layouts (what pack_android.py packs from, as the launcher's DumpLayout reads them): the base alone, an update alone that
    carries the whole game, both; a version's exefs and romfs its own, else the base's. Each as a folder and as a .nup of it (nup_pack.py --raw)"""

    def test_layouts(self):
        import gamedump
        tid = int(FIX2, 16)
        npdm = bytearray(0x100); npdm[:4] = b'META'; npdm[0x70] = 0x80; npdm[0x74] = 0x20; npdm[0x80:0x84] = b'ACI0'; npdm[0x90:0x98] = tid.to_bytes(8, 'little')

        def version(d, code=True, rom=True):
            if code:
                (d / 'exefs').mkdir(parents=True); (d / 'exefs/main').write_bytes(b'NSO0' + bytes(0x200)); (d / 'exefs/main.npdm').write_bytes(bytes(npdm))
            if rom: (d / 'romfs').mkdir(parents=True); (d / 'romfs/a.txt').write_text(d.name)

        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            cases = {'base-only': [('base', True, True)], 'update-only': [('updates/65537', True, True)], 'both': [('base', True, True), ('updates/65537', True, True)],
                     'code-in-update': [('base', True, True), ('updates/65537', True, False)]}
            for name, parts in cases.items():
                folder = t / name
                for sub, code, rom in parts: version(folder / sub, code, rom)
                r = subprocess.run([sys.executable, '-I', str(REPO / 'prepare/formats/nup_pack.py'), str(folder), str(t / f'{name}.nup'), '--raw'], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                for d in (folder, t / f'{name}.nup'):
                    with self.subTest(d.name):
                        if d.is_dir(): self.assertTrue(gamedump.is_dump(d))
                        app, vers, dlc = gamedump.scan(d)
                        self.assertEqual(app, tid)
                        ver = max(vers, default=0)
                        self.assertEqual(ver, 0 if name == 'base-only' else 65537)
                        exe, rom = gamedump.version_part(d, vers, ver, 'exefs'), gamedump.version_part(d, vers, ver, 'romfs')
                        self.assertTrue((exe / 'main.npdm').is_file() and rom.is_dir(), (exe, rom))
                        own = 'base' if name == 'base-only' else 'update/65537' if d.suffix == '.nup' else 'updates/65537'
                        base = 'base'
                        self.assertTrue(str(exe).endswith(f'{own}/exefs'), exe)
                        self.assertTrue(str(rom).endswith(f'{base if name == "code-in-update" else own}/romfs'), rom)



class ProfileRows(unittest.TestCase):
    """The profiles' romfs_check rows, as build.gradle romfsChecksOf gives them; with NX_TEST_MKW_ROMFS set to a Mario Kart World 1.8.0 RomFS folder, its file holds
    the profile's main build ID on that line (read only; skipped otherwise)"""
    def rows(self, game):
        return ['|'.join(c.strip() for c in l.split('\t')[1:4]) for l in (REPO / f'titles/{game}/game.tsv').read_text().splitlines() if l.startswith('romfs_check\t')]

    def test_rows(self):
        self.assertEqual(self.rows('040074A01BF12000'), [CHECK])
        self.assertEqual(self.rows('0400C3F00006E000'), [CHECK])
        self.assertEqual(self.rows('04007EF01F8AE000'), [KEYCHECK])   # GameListJvmTest romfsKeyChecks reads this form

    @unittest.skipUnless(os.environ.get('NX_TEST_MKW_ROMFS'), 'NX_TEST_MKW_ROMFS not set')
    def test_mkw_dump(self):
        lines = (Path(os.environ['NX_TEST_MKW_ROMFS']) / 'System/RegionLangMask.txt').read_text().splitlines()
        main = next(c.split('=')[1] for l in (REPO / 'titles/0400C3F00006E000/game.tsv').read_text().splitlines() if l.startswith('build\t') for c in l.split('\t') if c.startswith('main='))
        self.assertEqual(lines[3].strip().lower(), main.lower())

if __name__ == '__main__':
    unittest.main()
