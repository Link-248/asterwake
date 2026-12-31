"""The launcher's game page (app GameSettings.java with GameFilesPage.gameTab, Ui.java: ⋯ on a card opens it; tabs Performance, Saves, Storage): every per-game setting still has its row and its
picker or switch, rows keep their titles short enough for one line on a phone, and the page's parts (Recommended / Custom, the sections, the wide window's rail)
are there. The texture controls also run on the JVM. The look is checked on the phone (platform/android/README.md, The launcher)."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import javatext
import launcher_src

REPO = Path(__file__).resolve().parents[2]
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'

# A row's title, one line at the normal font scale on a 1080-wide phone (about 22 characters with a switch at its end)


def titles(src):   # the page's own rows and those of the list (Setting.java)
    listed = dict(re.findall(r'Setting<\w+> (\w+) = [^;]*?\.row\("[^"]+", R\.string\.(\w+)\)', (SRC / 'Setting.java').read_text(encoding='utf-8')))
    english = dict(re.findall(r'<string name="(\w+)">([^<]*)', (launcher_src.APP / 'main/res/values/strings.xml').read_text(encoding='utf-8')))
    return re.findall(r'new Ui\.Setting\((?:a|this), "[^"]+", "([^"]+)"', src) + [english[listed[k]] for k in re.findall(r'Setting\.(\w+)\.(?:row|toggle)\(', src)]


class GameSettingsPage(unittest.TestCase):
    def setUp(self):
        self.gs = (SRC / 'GameSettings.java').read_text(encoding='utf-8')

    @unittest.skipUnless(shutil.which('java'), 'no JDK')
    def test_measured_frame_limit_in_panel(self):
        # The launcher chooses the limiter once. The panel can reopen after the saved cap changes.
        prefs = (SRC / 'Prefs.java').read_text()
        source = (SRC / 'SidePanel.java').read_text()
        panel = source.split('caps = new RadioGroup(act);', 1)[1].split('box.addView(caps);', 1)[0]
        refresh = source.split('private void refresh()', 1)[1].split('int cap = Integer.parseInt(f[0])', 1)[1]
        branch = panel.split('if (', 1)[1].split(') {', 1)[0]
        self.assertIn('if (' + branch + ') {', refresh)
        body = panel.split('int v = list[id - 3000];', 1)[1].split('\n' + ' ' * 16 + 'refresh();', 1)[0] + '\n'
        code = '''class Panel {
    static class GameEnv { static boolean measuredRun, hostPacedRun; }
    static class Native { static int limit; static void fpsLimitSet(int v) { limit = v; } static String fpsCapStatus() { return ""; } }
    static class Prefs {
        static boolean own, paced;
        static boolean ownRateCaps(Object a, String id) { return own; }
        static boolean limited(String id) { return paced; }
        static boolean paced(String id) { return paced; }
        static boolean fpsProfile(String id) { return false; }
        static Integer saved;
        static void fpsCap(Object a, String id, Integer v) { saved = v; }
        @caps@
        static int[] paceCaps(Object a, String id) { return own ? new int[] {120, 90, 0, 45, 40, 30, 20} : PACE_CAPS; }
    }
    static Object act;
    static String game() { return "game"; }
    static void refresh() {}
    static boolean usesLimit() { return @branch@; }
    static void pick(int cur, int v) { @body@ }
    public static void main(String[] args) {
        if (usesLimit()) throw new AssertionError("ordinary target cap");
        GameEnv.measuredRun = true;
        for (boolean own : new boolean[] {false, true}) {
            Prefs.own = own;
            int cur = 40;
            for (int choice : new int[] {45, 30, 40, 0}) {
                if (!usesLimit()) throw new AssertionError("measured run would change target instead of limit at " + cur);
                @list@
                if (!java.util.Arrays.equals(list, new int[] {0, 45, 40, 30, 20})) throw new AssertionError("measured choices");
                pick(cur, choice);
                int wanted = choice == 0 ? 60 : choice;
                if (Native.limit != wanted || !Integer.valueOf(wanted).equals(Prefs.saved))
                    throw new AssertionError("limit " + Native.limit + " saved " + Prefs.saved);
                cur = choice;
            }
        }
        GameEnv.measuredRun = false;
        if (!usesLimit()) throw new AssertionError("game with no target lock");
        pick(40, 0);
        if (Native.limit != 0 || Prefs.saved != null) throw new AssertionError("game's own");
        Prefs.own = false; Prefs.paced = true;
        if (!usesLimit()) throw new AssertionError("paced game");
        pick(45, 0);
        if (Native.limit != 60 || Prefs.saved != 0) throw new AssertionError("paced 60");
    }
}'''
        code = code.replace('@branch@', branch).replace('@body@', body)
        code = code.replace('@caps@', re.search(r'static final int\[\] PACE_CAPS = [^;]+;', prefs)[0])
        code = code.replace('@list@', re.search(r'int\[\] list = [^;]+;', panel)[0])
        with tempfile.TemporaryDirectory() as d:
            Path(d, 'Panel.java').write_text(code)
            subprocess.run(['java', 'Panel.java'], cwd=d, check=True)
        activity = (SRC / 'GameEnv.java').read_text()
        self.assertIn('measuredRun = !timing && Prefs.measuredCap(act, id) > 0;', activity)
        launch = activity.split('else if (measuredRun) {', 1)[1].split('}', 1)[0]
        self.assertIn('DM_SEAD_STEP=rate', launch)
        self.assertIn('DM_FPS_LIMIT=" + cap', launch)

    @unittest.skipUnless(shutil.which('java'), 'no JDK')
    def test_timing_plan_caps(self):
        p = (SRC / 'Prefs.java').read_text()
        panel = (SRC / 'SidePanel.java').read_text()
        picker = self.gs.split('private static void cap(')[1].split('int[] caps = Prefs.fpsCaps')[0]
        self.assertIn('Prefs.limited(g.titleId)', picker)
        self.assertIn('Prefs.limited(game())', panel.split('caps = new RadioGroup(act);')[1].split('int cur =')[0])
        code = '''class Prefs {
    static class Profile {
        boolean decoupled;
        int fpsLimit;
        int[] fpsProfileCaps = {30, 60};
        static Profile of(String id) { return profile; }
    }
    static Profile profile = new Profile();
    static class Context {
        Integer saved;
        int getInt(String k, int d) { return saved == null ? d : saved; }
    }
    static Context act = new Context();
    static Context of(Context c) { return c; }
    static String gameKey(String k, String id) { return k + id; }
    static String game() { return "g"; }
    static void fpsCap(Context c, String id, Integer v) { c.saved = v; }
    static class Setting {
        static final Setting FPS_CAP = new Setting();
        boolean own(Context c, String id) { return c.saved != null; }
        Integer chosen(Context c, String id) { return c.saved; }
        int get(Context c) { return 0; }
    }
    static Integer recCap(Context c, String id) { return null; }
    static int ownCap(Context c, String id, int d) { return c.saved == null ? d : c.saved; }
    static boolean paced(String id) { return profile.decoupled; }
    static class Tx { static String s(String fmt, Object... args) { return String.format(fmt, args); } }
    static class Native {
        static String status = "0 0 30 0";
        static String fpsCapStatus() { return status; }
        static int live;
        static void fpsLimitSet(int v) { live = v; }
    }
    static final int VISIBLE = 0, GONE = 8;
    static class Label {
        boolean visible;
        void setVisibility(int v) { visible = v == VISIBLE; }
        void setText(String s) {}
    }
    static Label note(String text) { return new Label(); }
    static Label fpsNow = note("");
    static void refresh() {
        String[] f = Native.fpsCapStatus().split(" ");
        int now = Integer.parseInt(f[2]);
        @refresh@
    }
    @limited@
    @pace@
    static void settings(int w) {
        boolean timing = fpsProfile(game());
        int[] list = profile.fpsProfileCaps;
        String[] labels = new String[list.length + 2];
        act.saved = @choice@;
    }
    static void panel(int v) {
        int cur = paceCap(act, game());
        if (v == cur) throw new AssertionError("test needs a different radio button");
        @panel@
    }
    public static void main(String[] args) {
        String id = game();
        if (!limited(id)) throw new AssertionError("plan without a default needs the frame limiter");
        settings(3);
        if (paceCap(act, id) != 0 || !paceLabel(id, 0).equals("The game's own")) throw new AssertionError("clear");
        panel(60);
        if (!fpsNow.visible || Native.live != 0 || act.saved != 60) throw new AssertionError("inactive plan");
        fpsNow = note("");
        refresh();
        if (!fpsNow.visible) throw new AssertionError("reopened before restart");
        panel(30);
        if (!fpsNow.visible || Native.live != 0 || act.saved != 30) throw new AssertionError("changed pending rate");
        Native.status = "-1 0 0";
        panel(60);
        if (!fpsNow.visible || Native.live != 0) throw new AssertionError("host without limit status");
        settings(1);
        Native.status = "0 0 30 30";
        panel(60);
        if (fpsNow.visible || Native.live != 60 || paceCap(act, id) != 60) throw new AssertionError("live raise");
        panel(30);
        if (fpsNow.visible || Native.live != 30 || paceCap(act, id) != 30) throw new AssertionError("live lower");
        profile.fpsLimit = 30;
        act.saved = 0;
        if (paceCap(act, id) != 60) throw new AssertionError("legacy preference");
        settings(0);
        if (act.saved != null || paceCap(act, id) != 30) throw new AssertionError("profile default");
        profile.fpsProfileCaps = new int[0];
        if (!limited(id) || !paceLabel(id, 0).equals("Uncapped")) throw new AssertionError("regular limiter");
        profile.fpsLimit = 0;
        if (limited(id)) throw new AssertionError("ordinary cap");
        profile.decoupled = true;
        if (!limited(id) || !paceLabel(id, 0).equals("60 fps")) throw new AssertionError("paced");
    }
}'''
        code = code.replace('@limited@', p[p.index('static boolean limited('):p.index('/** A game the host found no limiter')])
        code = code.replace('@pace@', p[p.index('static boolean fpsProfile('):p.index('static Integer recCap(')])
        code = code.replace('@choice@', picker.split('Prefs.fpsCap(a, g.titleId, ')[1].split(');')[0])
        code = code.replace('@panel@', panel[panel.index('if (Prefs.fpsProfile(game())) {'):panel.index('Prefs.fpsCap(act, game(), v == 0')])
        code = code.replace('@refresh@', panel[panel.index('int chosen = Prefs.paceCap('):].split('} else {')[0])
        with tempfile.TemporaryDirectory() as d:
            Path(d, 'Prefs.java').write_text(code)
            subprocess.run(['java', 'Prefs.java'], cwd=d, check=True)

    @unittest.skipUnless(shutil.which('java'), 'no JDK')
    def test_edition_takes_over_the_page_s_choices_once(self):
        """Setting.carry as it is: what the page kept under the Switch game's ID goes to its Switch 2 Edition, the Edition's own choices win, and it happens once"""
        s = (SRC / 'Setting.java').read_text(encoding='utf-8')
        body = s[s.index('static synchronized void carry('):s.index('    /** Takes a game\'s own values away')]
        code = '''import java.util.*;
class Carry {
    static class Context {}
    static class Prefs {
        static Map<String, Object> disk = new HashMap<>();
        static Prefs of(Context c) { return new Prefs(); }
        static String gameKey(String k, String id) { return k + "@" + id; }
        boolean getBoolean(String k, boolean d) { return (boolean) disk.getOrDefault(k, d); }
        Prefs edit() { return this; } Prefs putBoolean(String k, boolean v) { disk.put(k, v); return this; } void commit() {}
    }
    static class AdvancedSettings { static void copy(Context c, String from, String to) {} }
    static class Profile { static boolean hand; static Object of(String id) { return id; } static boolean autoMode(Object p) { return !hand; } }
    static class Setting<T> {
        static final List<Setting<?>> GAME_OWN = new ArrayList<>();
        static final Setting<Integer> WINDOW = new Setting<>("window"), RES_PRESET = new Setting<>("res_preset"), SCENE_RES = new Setting<>("scene_res"),
                RENDER_PCT = new Setting<>("render_pct"), GFX_QUALITY = new Setting<>("gfx_quality"), CONSOLE_MODE = new Setting<>("op_mode"), VOLUME = new Setting<>("volume");
        final String key;
        Setting(String key) { this.key = key; GAME_OWN.add(this); }
        @SuppressWarnings("unchecked") T chosen(Context c, String id) { return (T) Prefs.disk.get(Prefs.gameKey(key, id)); }
        boolean own(Context c, String id) { return chosen(c, id) != null; }
        void set(Context c, String id, T v) { Prefs.disk.put(Prefs.gameKey(key, id), v); }
''' + body + '''
    }
    static void is(Object want, Object got) { if (!Objects.equals(want, got)) throw new AssertionError(want + " / " + got); }
    public static void main(String[] x) {
        Setting.CONSOLE_MODE.set(null, "a", 1); Setting.VOLUME.set(null, "a", 40); Setting.VOLUME.set(null, "e", 70);
        Setting.carry(null, "a", "e");
        is(1, Setting.CONSOLE_MODE.chosen(null, "e")); is(70, Setting.VOLUME.chosen(null, "e")); is(40, Setting.VOLUME.chosen(null, "a"));
        Prefs.disk.remove("op_mode@e");   // back to the default on the page
        Setting.carry(null, "a", "e");
        is(null, Setting.CONSOLE_MODE.chosen(null, "e"));
        Prefs.disk.clear(); Profile.hand = true;
        Setting.CONSOLE_MODE.set(null, "a", 1); Setting.VOLUME.set(null, "a", 40);
        Setting.carry(null, "a", "e");
        is(null, Setting.CONSOLE_MODE.chosen(null, "e")); is(40, Setting.VOLUME.chosen(null, "e"));
        Setting.carried(null, "b"); Setting.VOLUME.set(null, "b", 10);
        Setting.carry(null, "b", "f");
        is(null, Setting.VOLUME.chosen(null, "f"));
    }
}'''
        with tempfile.TemporaryDirectory() as d:
            Path(d, 'Carry.java').write_text(code)
            subprocess.run(['java', 'Carry.java'], cwd=d, check=True)

    def test_reset_clears_every_choice(self):   # the settings of a game reset themselves (Setting.reset); a key beside the list is in RESET_TOO, or here because it is no choice in the game's settings
        prefs, setting = (SRC / 'Prefs.java').read_text(encoding='utf-8'), (SRC / 'Setting.java').read_text(encoding='utf-8')
        cleared = set(re.findall(r'"(\w+)"', prefs.split('RESET_TOO = {')[1].split('};')[0]))
        kept = {'lp_mode', 'opt_', 'ndsr_seen', 'layer_explained', 'big_pages', 'save_migrated', 'shader_update_dismissed',   # reset by a line of its own, or a note of the app's
                'save_initialized', 'gpu_lost', 'own_rate', 'cheats_on', 'mods_off', 'edition_program1', 'lp_'}
        self.assertEqual(sorted(set(re.findall(r'gameKey\("(\w+)"', prefs)) - cleared - kept), [])
        stays = [m[1] for m in re.finditer(r'= (?:game|both)\("(\w+)".*?;\n', setting, re.S) if '.kept()' in m[0]]
        self.assertEqual(sorted(stays), ['companion_screen', 'env', 'layer_build'])

    def test_ram_saver_and_texture_detail(self):   # RAM saver is one switch; Texture detail (soft textures) is its own Picture row; old Strong moves to both, once
        prefs = (SRC / 'Prefs.java').read_text(encoding='utf-8')
        self.assertIn('if (p.contains(gameKey("ram_saver2", titleId))) return p.getBoolean(gameKey("ram_saver2", titleId), false) ? 1 : 0;', prefs, 'a stored switch is On or Off, never Strong')
        self.assertIn('Profile.switch2(titleId), memoryNote(c, titleId), m.totalMem);', prefs, 'never set: by the device and what the game needs, no profile (test_android_exitnotice.py test_ram_saver_start)')
        self.assertRegex(prefs, r'static int ramSaverLevel\(.*\n(.*\n){2}.*Setting.RAM_SAVER.chosen.*\n.*return level.*\n.*"ram_saver2".*\n.*return ramSaverDefault', 'the player\'s own choice comes first')
        self.assertIn('memoryFile(c, titleId).delete();', prefs, 'Reset to defaults forgets what was measured')
        self.assertIn('if (strong && !ownTexDetail(c, titleId)) editTexDetail(e, titleId, 2);', prefs, 'Strong starts Texture detail at Softest')
        self.assertRegex(prefs, r'RESET_TOO = \{[^}]*"ram_saver_strong", "ram_saver2"', 'Reset to defaults clears the old and new keys')
        act = (SRC / 'GameActivity.java').read_text(encoding='utf-8') + (SRC / 'GameEnv.java').read_text(encoding='utf-8')
        self.assertIn('if (Prefs.ramSaver(act, id) || Prefs.ownRamSaver(act, id)) env.add("DM_VK_RAM_SAVER=" + Prefs.ramSaverLevel(act, id));', act, 'On passes 1, Strong 2, a chosen Off 0')
        self.assertNotIn('env.add("DM_VK_TEX_SOFT', act, 'Texture detail is the Advanced rows: they come with the Advanced lines, once')
        self.assertIn('editTexDetail(e, titleId, null);   // (kept in its Advanced rows', prefs, 'Reset to defaults resets Texture detail')
        self.assertIn('v -> texDetail(a, g, again))', self.gs, 'a Picture row for every game')
        self.assertIn('return p != null && p.texSoft ? 1 : 0;', prefs, 'the default is Full unless the profile says tex_soft on')
        self.assertIn('return ownTexDetail(c, titleId) ? v + 1 : 0;', prefs, 'nothing chosen shows as Automatic, the first choice')
        self.assertIn('v == null || v == 0 ? null : v - 1', self.gs, 'Automatic clears the stored choice')
        for g in (REPO / 'titles').glob('*/game.tsv'):
            self.assertNotRegex(g.read_text(encoding='utf-8'), r'(?m)^tex_soft\s+on', f'{g}: no game needs softer textures set for it')

    @unittest.skipUnless(shutil.which('java'), 'no JDK')
    def test_texture_and_reset_at_first_commit(self):
        """End each action at its first durable edit. Texture settings must agree and a reset must clear this game's picture choices together."""
        p = (SRC / 'Prefs.java').read_text()
        a = (SRC / 'AdvancedSettings.java').read_text()
        code = '''import java.util.*;
class Prefs {
    static class Context {}
    static class Profile {
        boolean texSoft; static Profile of(String id) { return null; }
        static class Option { String env; } Option[] options;
    }
    static class Setting { static void reset(Context c, String id, SharedPreferences.Editor e) { for (String k : new String[] {"scene_hold", "op_mode", "dlss_mode"}) e.remove(gameKey(k, id)); } }
    static java.io.File memoryFile(Context c, String id) { return new java.io.File("note"); }
    static String gameKey(String k, String id) { return k + "@" + id; }
    static final SharedPreferences prefs = new SharedPreferences();
    static SharedPreferences of(Context c) { return prefs; }
    static int saver;
    static int ramSaverLevel(Context c, String id) { strongMoved(c, id); return saver; }
    static final Error stop = new Error();
    static class SharedPreferences {
        Map<String,Object> disk = new HashMap<>();
        String getString(String k, String d) { return (String)disk.getOrDefault(k, d); }
        boolean getBoolean(String k, boolean d) { return (boolean)disk.getOrDefault(k, d); }
        boolean contains(String k) { return disk.containsKey(k); }
        Editor edit() { return new Editor(); }
        class Editor {
            Map<String,Object> next = new HashMap<>(disk);
            Editor putString(String k, String v) { next.put(k, v); return this; }
            Editor putBoolean(String k, boolean v) { next.put(k, v); return this; }
            Editor remove(String k) { next.remove(k); return this; }
            boolean commit() { disk = next; throw stop; }
        }
    }
    static class AdvancedSettings {
        private static final String PREFIX = "adv:";
        @advanced@
    }
    @texture@
    @reset@
    static void cut(Runnable action, String on, String levels) {
        try { action.run(); throw new AssertionError("no commit"); }
        catch (Error e) { if (e != stop) throw e; }
        if (!Objects.equals(on, AdvancedSettings.own(null, "DM_VK_TEX_SOFT", "g"))
                || !Objects.equals(levels, AdvancedSettings.own(null, "DM_VK_TEX_SOFT_LEVELS", "g")))
            throw new AssertionError("partial texture choice " + prefs.disk);
    }
    static void advice(int recommended, boolean changeSaver, boolean changeDetail, String... extra) {
        Map<String,Object> before = new HashMap<>(prefs.disk);
        MemoryDefaults tip = memoryDefaults(null, "g", recommended, List.of(extra));
        if ((tip != null) != (changeSaver || changeDetail)
                || tip != null && (tip.saver != changeSaver || tip.detail != changeDetail) || !prefs.disk.equals(before))
            throw new AssertionError("memory advice " + saver + " " + recommended + " " + before);
    }
    public static void main(String[] args) {
        if (texDetail(null, "g") != 0) throw new AssertionError("automatic full");
        saver = 2;
        if (texDetail(null, "g") != 2 || ownTexDetail(null, "g")) throw new AssertionError("automatic Strong");
        advice(2, false, false);
        if (texDetail("g", 2, "0", null) != 0 || texDetail("g", 2, null, "1") != 1 ||
                texDetail("g", 2, "1", null) != 2 || texDetail("g", 1, null, "2") != 0 ||
                texDetail("g", 1, "0.0", null) != 0 || texDetail("g", 2, null, "1.0") != 1 ||
                texDetail("g", textureNumber("2 # strong"), null, null) != 2 ||
                texDetail("g", 0, "", "") != 0 || texDetail("g", 2, "", "0") != 1)
            throw new AssertionError("run overrides");
        if (!softOfferBlocked("g", 1, List.of("DM_VK_TEX_SOFT=0")) ||
                !softOfferBlocked("g", 0, List.of("DM_VK_RAM_SAVER=2")) ||
                softOfferBlocked("g", 2, List.of("DM_VK_RAM_SAVER=2", "DM_VK_RAM_SAVER=1")))
            throw new AssertionError("next launch overrides");
        saver = 1;
        if (texDetail(null, "g") != 0) throw new AssertionError("ordinary saver");
        advice(1, false, false);
        advice(2, true, false);
        advice(2, false, false, "DM_VK_RAM_SAVER=1");
        cut(() -> texDetail(null, "g", 0), "0", null);
        advice(2, true, true);
        advice(1, false, false);
        advice(2, false, false, "DM_VK_TEX_SOFT=0");
        prefs.disk.put("adv:DM_VK_TEX_SOFT", "0");
        advice(2, false, false);
        prefs.disk.remove("adv:DM_VK_TEX_SOFT");
        saver = 2;
        advice(2, false, true);
        cut(() -> texDetail(null, "g", 1), "1", "1");
        advice(2, false, true);
        saver = 1;
        cut(() -> texDetail(null, "g", 2), "1", "2");
        advice(2, true, false);
        cut(() -> texDetail(null, "g", null), null, null);
        prefs.disk.put("ram_saver_strong@g", true);
        cut(() -> strongMoved(null, "g"), "1", "2");
        if (prefs.contains("ram_saver_strong@g") || !prefs.getBoolean("ram_saver2@g", false)) throw new AssertionError("migration");
        advice(2, true, false);
        for (int hold : new int[]{0, 1}) {
            prefs.disk.put("scene_hold@g", hold);
            prefs.disk.put("scene_hold@other", 1 - hold);
            prefs.disk.put("op_mode@g", hold + 1);
            prefs.disk.put("dlss_mode@g", 2);
            cut(() -> resetGame(null, "g"), null, null);
            if (prefs.contains("scene_hold@g") || prefs.contains("op_mode@g") || prefs.contains("dlss_mode@g") ||
                    !Objects.equals(prefs.disk.get("scene_hold@other"), 1 - hold))
                throw new AssertionError("picture after reset " + prefs.disk);
        }
        if (prefs.contains("ram_saver2@g")) throw new AssertionError("reset");
        cut(() -> texDetail(null, "g", 0), "0", null);
        saver = 2;
        if (texDetail(null, "g") != 0) throw new AssertionError("explicit full on Strong");
        prefs.disk.put("ram_saver_strong@g", true);
        cut(() -> strongMoved(null, "g"), "0", null);
    }
}'''
        code = code.replace('@advanced@', a[a.index('private static String key('):a.index('/** Auto again')])
        code = code.replace('@texture@', p[p.index('private static void strongMoved('):p.index("/** The dialog's choices: Automatic")])
        code = code.replace('@reset@', p[p.index('private static final String[] RESET_TOO'):p.index('// ---- Recommended settings')])
        with tempfile.TemporaryDirectory() as d:
            Path(d, 'Prefs.java').write_text(code)
            subprocess.run(['java', 'Prefs.java'], cwd=d, check=True)

    def test_ui_helpers(self):
        ui = (SRC / 'Ui.java').read_text(encoding='utf-8')
        for h in ('static final class Segmented', 'static TextView navItem(', 'static TextView statusChip(', 'Setting says(CharSequence on, CharSequence off)', 'static LinearLayout tabs(',
                  'Setting badge(CharSequence s)', 'Setting sub()'):
            self.assertIn(h, ui)

    def test_upscaler_for_every_game(self):   # a game with Resolution presets (Ocarina of Time) has the Upscaler too, not only testers (Prefs.simpleRes hides the resolution rows alone)
        code = lambda s: re.sub(r'//.*', '', s)
        rows = self.gs.split('renderRows(a, g, prof, picture, again);')[1].split('v -> display(a, g, again)')[0]
        self.assertIn('Recommend.UPSCALER', rows)
        self.assertNotRegex(code(rows), r'\bsimple\b', 'Game settings: the Upscaler rows hang on simpleRes again')
        sp = (SRC / 'SidePanel.java').read_text(encoding='utf-8')
        for call in ('GameUpscaler.rows(act, game(), box, this::restyle);', 'GameUpscaler.screenRows(act, game(), box, gameScaler);'):
            self.assertIn(call, sp)
            gate = code(sp.split(call)[0].rstrip().rsplit('\n', 1)[1])
            self.assertNotRegex(gate, r'\bsimple|simpleRes', f'the in-game panel: {call} hangs on simpleRes again')

    def test_option_descriptions_for_players(self):   # game.tsv option rows: plain sentences for the player, no developer wording
        rows = [l.split('\t') for p in sorted((REPO / 'titles').glob('*/game.tsv')) for l in p.read_text(encoding='utf-8').splitlines() if l.startswith('option\t')]
        self.assertGreater(len(rows), 2)
        for r in rows:
            d = r[3]
            self.assertGreater(len(d), 40, r[2]); self.assertLess(len(d), 260, r[2])
            for word in ('guest memory', 'allocation', 'update step', 'capped at', ';', '|'): self.assertNotIn(word, d, f'{r[2]}: {word}')


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
