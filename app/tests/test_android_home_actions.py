"""The order actually opened by Home, and the actions and picture choices its rows describe."""
import re
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
import launcher_src

APP = launcher_src.APP
SRC = APP / 'main/java/dev/nxnative/android'
RES = APP / 'main/res'
JDK = shutil.which('javac') and shutil.which('java')


def between(s, start, stop):
    a = s.index(start)
    return s[a:s.index(stop, a)]


def words(path):
    return {s.get('name'): s.text for s in ET.parse(path).findall('string')}


class HomeActions(unittest.TestCase):
    def run_java(self, body, *sources):
        with tempfile.TemporaryDirectory() as tmp:
            java = Path(tmp) / 'Check.java'
            java.write_text('package dev.nxnative.android;\nimport java.util.*;\nimport java.io.File;\n'
                            'import java.text.Collator;\n' + body)
            for cmd in (['javac', '-d', tmp, java, *[SRC / s for s in sources]],
                        ['java', '-cp', tmp, 'dev.nxnative.android.Check']):
                r = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    @unittest.skipUnless(JDK, 'no JDK')
    def test_progress_checks_each_arriving_card_once(self):
        # Run the real card registration and polling loop, counting visits in
        # place of the per-card job and storage checks.
        main = (SRC / 'GameChecks.java').read_text()
        update = between(main, 'if (problem.playable && Ondevice.sampling(', 'else if (problem.playable)')
        registration = between(update, 'watchUpdate(', ';') + ';'
        poll = between(main, 'void updateTick()', '    /** Why a game cannot start')
        body = between(poll, 'a.grid.shaderProgress.remove(e.getKey());', '\n        }\n        if (done)')
        self.run_java('''
class Check {
    static class TextView { Object getParent() { return this; } }
    static class Game { int visits; }
    static class Handler {
        int posts;
        boolean pending;
        boolean hasCallbacks(Runnable r) { return pending; }
        void removeCallbacks(Runnable r) { pending = false; }
        void postDelayed(Runnable r, long delay) {
            if (pending || delay != 2000) throw new AssertionError();
            posts++;
            pending = true;
        }
    }
    Handler updateUi = new Handler();
    Runnable updateRun = this::updateTick;
    Check a = this;
    boolean resumed = true;
    boolean resumed() { return resumed; }
    Map<TextView, Game> updating = new HashMap<>();
    void refresh() { throw new AssertionError(); }
    void add(TextView st, Game g) { %s }
    %s
    public static void main(String[] args) {
        Check c = new Check();
        for (int i = 0; i < 64; i++) c.add(new TextView(), new Game());
        int visits = c.updating.values().stream().mapToInt(g -> g.visits).sum();
        if (visits != 64 || c.updateUi.posts != 1) throw new AssertionError(visits + " visits, " + c.updateUi.posts + " timers");
        c.updateRun.run();
        for (Game g : c.updating.values()) if (g.visits != 2) throw new AssertionError();
        c.resumed = false;
        c.updateTick();
        Game later = new Game();
        c.add(new TextView(), later);
        if (later.visits != 0 || c.updateUi.pending) throw new AssertionError();
        c.resumed = true;
        c.updateTick();
        if (later.visits != 1 || !c.updateUi.pending) throw new AssertionError();
    }
}
''' % (registration, poll.replace(body, 'g.visits++;')))

    @unittest.skipUnless(JDK, 'no JDK')
    def test_prepared_card_only_reads_its_own_title(self):
        # Home receives finished jobs on the main thread. Exercise Game.put's selection
        # under its list lock, counting build lookups instead of timing storage.
        game = (SRC / 'Game.java').read_text()
        selection = between(game, 'String k = key(g);', '            Game n = new Game(')
        self.run_java('''
class Check {
    record Game(String titleId, String gameDir, long used) implements GameList.View {
        boolean nxOnly(Object c) { return false; }
    }
    static List<Game> cards = new ArrayList<>();
    static List<Game> load(Object c) { return cards; }
    static int unrelated;
    static String key(Game x) {
        if (!x.titleId.equalsIgnoreCase("ab")) unrelated++;
        return x.gameDir.equals("offline") ? null : x.gameDir;
    }
    static void put(Object c, Game g, List<String> replace) {
        %s
            if (out.size() != 65 || !out.contains(cards.get(64)) || used != 9
                    || !mine.equals(List.of(cards.get(65)))) throw new AssertionError(out);
            if (unrelated != 0) throw new AssertionError("unrelated build reads: " + unrelated);
        }
    }
    public static void main(String[] args) {
        for (int i = 0; i < 64; i++) cards.add(new Game("other" + i, "file" + i, 0));
        cards.add(new Game("AB", "offline", 0));
        cards.add(new Game("AB", "old", 3));
        cards.add(new Game("different", "/sdcard/new", 9));
        put(null, new Game("ab", "/storage/emulated/0/new", 0), null);
    }
}
''' % selection, 'GameList.java', 'Frontend.java')

    @unittest.skipUnless(JDK, 'no JDK')
    def test_sort_the_page_that_exists(self):
        # Run the real menu callback, comparators and page construction, with one
        # queued file (no Game) and with the Android resource locale fixed.
        home = (SRC / 'GroupsHome.java').read_text()
        states = (APP / 'ondevice/java/dev/nxnative/android/Ondevice.java').read_text()
        make = between(home, 'waiting.sort(', '\n    }')
        self.run_java('''
class Ondevice { %s }
class Check {
    static boolean inWork(Item i) { return i.turn >= 0; }
    int recentFit() { return 4; }
    %s
    static final Map<String,String> LAST = new HashMap<>();
    static class R { static class string { static int groups_yours, groups_recent, groups_new, groups_ready, groups_all; } }
    static class Prefs { static long playedMs(Object a, String id) { return Long.parseLong(id); } }
    record Game(String titleId, String gameDir, long used) {}
    static class Info { boolean work; long editionMs; }
    record Item(Game g, String id, String name, Info ti, int turn) { Item copy() { return this; } }
    record Group(String key, int label, List<Item> items) {}
    Object a;
    String made;
    List<Group> groups;
    List<Item> all = new ArrayList<>(), waiting = new ArrayList<>();
    void distinguish(List<Item> rows) { assert rows == waiting; }
    List<Group> sorted() {
        List<Item> recent = new ArrayList<>(all), fresh = new ArrayList<>();
        %s
    }
    %s
    void arrange() { groups = sorted(); }
    void pick(int w) { %s }
    public static void main(String[] args) throws Exception {
        StringBuilder wrong = new StringBuilder();
        for (int count : new int[]{2, 6, 7}) {
            Check p = new Check();
            String page = count <= 6 ? "yours" : "all";
            for (int i = 0; i < count; ++i) {
                String id = String.valueOf(i);
                File f = new File(id);
                f.createNewFile();
                if (!f.setLastModified(1000000000L + 5000L * (i == 1 ? 20 : i))) throw new AssertionError();
                p.all.add(new Item(new Game(id, id, i == 0 ? 20 : i), id, "ZABCDXY".substring(i, i+1), new Info(), -1));
            }
            if (count == 7) p.all.get(0).ti.editionMs = 100;
            p.waiting.add(new Item(null, "queue", "first", null, 0));
            p.arrange();
            for (int w : new int[]{NAME, MOST_PLAYED, LAST_PLAYED, NEWEST}) {
                LAST.put(page, "0");
                chosen = "0";
                p.pick(w);
                List<Item> sorted = p.groups.stream().filter(g -> g.key.equals(page)).findFirst().orElseThrow().items;
                int first = w == NAME || w == NEWEST ? 1 : w == MOST_PLAYED && count != 7 ? count-1 : 0;
                if (!Integer.toString(first).equals(sorted.get(0).id) || !page.equals(openKey)
                        || LAST.containsKey(page) || chosen != null || sorted.size() != count + (count <= 6 ? 1 : 0)
                        || count <= 6 && sorted.get(count).g != null || p.waiting.get(0).g != null)
                    wrong.append(count + " games, order " + w + " opened " + openKey + ", first " + sorted.get(0).id + ", wanted " + first + "\\n");
            }
        }
        if (wrong.length() != 0) throw new AssertionError(wrong);
    }
}''' % (re.search(r'static final int TILE_RUNNING = [^;]*;', states)[0],
         between(home, 'private static final int NAME', '/** Whether a game still'),
         make.replace('getResources().getConfiguration().getLocales().get(0)', 'Locale.ROOT'),
         between(home, 'private Comparator<Item> by(', '/** Whether a game that can be played'),
         between(home, 'order = w;', '}).setNegativeButton')), 'HomeWork.java')

    def test_tap_names_the_action(self):
        check = between((SRC / 'GameChecks.java').read_text(), 'void check(Game card', '// an untested build: the tile')
        for start, tap in [('if (gpu != null && held', 'Ondevice.prepare('), ('else if (offer)', 'updateShaders(g)')]:
            offer = check[check.index(start):].split('st.setOnClickListener', 1)
            with self.subTest(tap=tap):
                self.assertIn('GroupsHome.playNow(Tx.s(R.string.game_update_shaders))', offer[0])
                self.assertIn(tap, offer[1].splitlines()[0])
        self.assertIn('GroupsHome.playNow(gameOffer)', check[check.index('// A newer version is there'):])
        self.assertRegex(check, r'playNow\(gameOffer\).*\n.*st.setOnClickListener\(v -> a\.addGames\.prepareNewer\(g\)\)')
        self.assertLess(check.index('DumpLayout.updateOffer('), check.index('runOnUiThread('))
        for path in RES.glob('values*/strings.xml'):
            w = words(path)
            self.assertNotEqual(w['state_offer'], w['game_update_shaders'], path)
            self.assertIn('%1$s', w['state_game_update_version'], path)

    @unittest.skipUnless(JDK, 'no JDK')
    def test_resume_uses_the_paused_update(self):
        # The row forwards its tap to this status button. Another job can own
        # the progress panel, so a new Prepare or a click on that panel is wrong.
        main = (SRC / 'GameChecks.java').read_text()
        row = between(main, 'if (paused != null && !Ondevice.shows(g)', 'if (!Boolean.FALSE.equals(code))')
        tap = next(line for line in row.splitlines() if 'st.setOnClickListener' in line)
        source = APP / 'ondevice/java/dev/nxnative/android'
        panel = (source / 'Ondevice.java').read_text()
        job = (source / 'Job.java').read_text()
        self.run_java('''
import java.io.IOException;
class Check {
    static class Job {
        static Job saved;
        File file = new File("job"), dump = new File("update"), pack = new File("pack");
        int created = 1;
        String state = "paused", reason = "user";
        File dump() { return dump; } File pack() { return pack; }
        String titleId() { return "game"; } String buildKey() { return null; }
        int version() { return 3; } int program() { return 1; } int created() { return created; }
        String state() { return state; } String reason() { return reason; }
        boolean gpuUserPaused() { return false; }
        static Job read(File f) throws IOException { if (saved == null) throw new IOException(); return saved; }
        %s
    }
    static class PrepareLine {
        static String active = "other";
        static String active(Check a) { return active; }
        static List<String> line = new ArrayList<>();
        static List<String> queued(Check a) { return line; }
    }
    static class Found { File existing = new File("job"); Found r = this; int version = 3; String titleId = "game"; }
    static class Ondevice {
        static Ondevice panel = new Ondevice();
        Check a;
        static Job resumed;
        boolean alive() { return true; }
        void select(Job j) {} void show() {}
        void startService(Job j) { resumed = j; }
        Found checked = new Found();
        void picked(File f, boolean start, File target, boolean again, boolean card, boolean any, int program, Job paused) {
            if (!start || again || card || any || f != paused.dump() || target != paused.pack() || program != 1)
                throw new AssertionError("asked to prepare again");
            resumeChecked(checked, paused);
        }
        %s
        %s
    }
    void refresh() {}
    void setOnClickListener(java.util.function.Consumer<Object> listener) { listener.accept(null); }
    void tap(Job paused) {
        Check st = this, a = this;
        Ondevice.resumed = null;
        %s
    }
    void stale(Job j) { tap(j); if (Ondevice.resumed != null) throw new AssertionError("stale tap"); }
    public static void main(String[] args) {
        Check home = Ondevice.panel.a = new Check();
        Job selected = new Job();
        Job.saved = new Job();
        home.tap(selected);
        if (Ondevice.resumed != Job.saved) throw new AssertionError("wrong preparation");
        PrepareLine.line.add("job"); home.stale(selected); PrepareLine.line.clear();
        PrepareLine.active = "job"; home.stale(selected); PrepareLine.active = null;
        for (String state : List.of("running", "done", "failed")) { Job.saved.state = state; home.stale(selected); }
        Job.saved.state = "paused"; Job.saved.reason = "storage"; home.stale(selected);
        Job.saved.reason = "user"; Job.saved.created++; home.stale(selected); Job.saved.created--;
        Ondevice.panel.checked.version++; home.stale(selected); Ondevice.panel.checked.version--;
        Job.saved.dump = new File("other"); home.stale(selected);
        Job.saved = null; home.stale(selected);
    }
}
''' % (between(job, 'boolean sameRequest(Job original)', '/**'),
       between(panel, 'static void resumeUpdate(', '/**').replace('HomeScreen', 'Check'),
       between(panel, 'private void resumeChecked(', '/**'), tap))

    @unittest.skipUnless(JDK, 'no JDK')
    def test_nx_warning_sizes_one_file(self):
        main = (SRC / 'NxConvertUi.java').read_text()
        labels = words(RES / 'values/strings.xml')
        self.run_java('''
class Check {
    static class R { static class string { static String nx_big_file = "%s", nx_small, nx_raw, nx_unavailable; } }
    static class Tx { static String s(String text, Object... args) { return String.format(Locale.ROOT, text, args); } }
    %s
    %s
    public static void main(String[] args) {
        String message = nxReason(96L << 20);
        if (!message.contains("One compressed file inside the game expands to 96 MiB")) throw new AssertionError(message);
    }
}
''' % (labels['nx_big_file'], between(main, 'static boolean nxLarge(', 'static int nxHeading('),
       between(main, 'static String nxReason(', '/**')))

    def test_preparation_messages_name_their_actions(self):
        actions = {
            'prepare_the_pack_s_game_code': 'common_prepare_again',
            'prepare_preparing_was_not_finished_tap': 'home_continue_preparing',
            'prepare_stopped_because_of_an_error': 'prepare_retry',
            'job_storage_help': 'prepare_resume',
        }
        for path in RES.glob('values*/strings.xml'):
            labels = words(path)
            for message, button in actions.items():
                with self.subTest(locale=path.parent.name, message=message):
                    self.assertIn(labels[button].casefold(), labels[message].casefold())

    @unittest.skipUnless(JDK, 'no JDK')
    def test_prepare_button_matches_the_stop_message(self):
        od = APP / 'ondevice/java/dev/nxnative/android'
        dialog = between((od / 'Ondevice.java').read_text(), 'String title = s.equals("failed")', ';')
        action = between((od / 'PackService.java').read_text(), 'PendingIntent action = inPack', ', action).build()')
        labels = words(RES / 'values/strings.xml')
        self.run_java('''
class Check {
    static class R { static class string { static String prepare_retry = "%s", prepare_resume = "%s", prepare_resume_preparing; } }
    static class Tx { static String s(String text) { return text; } }
    String name() { return "Game"; }
    void check(String state, String message) {
        String s = state;
        Check j = this;
        %s;
        String notification = %s;
        if (!go.equals(notification) || !message.toLowerCase(Locale.ROOT).contains("tap " + go.toLowerCase(Locale.ROOT) + "."))
            throw new AssertionError(message + " Dialog: " + go + ", notification: " + notification);
    }
    public static void main(String[] args) {
        new Check().check("failed", "%s");
        new Check().check("paused", "%s");
    }
}
''' % (labels['prepare_retry'], labels['prepare_resume'], dialog, action[action.index('Tx.s('):],
       labels['prepare_stopped_because_of_an_error'], labels['job_storage_help']))

    @unittest.skipUnless(JDK, 'no JDK')
    def test_waiting_cards_use_their_own_files(self):
        home = (SRC / 'GroupsHome.java').read_text()
        waiting = between(home, 'private final Map<String, TextView> files', 'private Comparator<Item> by(')
        unnamed = next(line for line in (SRC / 'Game.java').read_text().splitlines() if 'boolean unnamed()' in line)
        self.run_java('''
class Check {
    Object a = new Object();
    void lineChanged() {}
    static class Job {
        String id, name;
        File dump, pack, file;
        Job(String id, String name, File dump, File pack) {
            this.id = id; this.name = name; this.dump = dump; this.pack = pack; this.file = new File(dump, "job");
        }
        File dump() { return dump; } File pack() { return pack; }
        String titleId() { return id; } String name() { return name; }
        long created() { return 1; }
    }
    record Game(String titleId, String name, String gameDir, String packDir) { %s }
    static class TextView {
        String title, icon;
        TextView(Object screen) {}
        void setText(String s) { title = s; }
        String card() { return title + "/" + icon; }
    }
    static class Covers { static boolean show(TextView t, Game g) { return false; } }
    static class Edition { static File control(Object a, Game g) { return null; } }
    static class Ui { static void tileIcon(TextView t, String icon) { t.icon = icon; } }
    static Deque<Runnable> reads = new ArrayDeque<>();
    record GameMeta(String title, String icon) {
        static void loadControl(File file, File control, String icon, String name, java.util.function.Consumer<GameMeta> done) {
            reads.push(() -> done.accept(new GameMeta(file.getName(), file.getName() + ".png")));
        }
    }
    %s
    public static void main(String[] args) {
        Check home = new Check();
        Job one = new Job("01", "Application", new File("One"), new File("p1"));
        Job two = new Job("01", "Application", new File("Two"), new File("p2"));
        TextView first = home.waiting(one), second = home.waiting(two);
        while (!reads.isEmpty()) reads.pop().run();   // the second file finishes first
        if (!first.card().equals("One/One.png") || !second.card().equals("Two/Two.png"))
            throw new AssertionError(first.card() + ", " + second.card());
        if (!home.waiting(two).card().equals("Two/Two.png") || !home.waiting(one).card().equals("One/One.png"))
            throw new AssertionError("wrong card after the queue changed order");
    }
}
''' % (unnamed, waiting))

    @unittest.skipUnless(JDK, 'no JDK')
    def test_readded_game_has_no_old_ready_state(self):
        home = (SRC / 'GroupsHome.java').read_text()
        cache = '\n'.join(line for line in home.splitlines() if any(key in line for key in
                          ('Map<String, Boolean> PREP ', 'Map<String, Boolean> ASKS ', 'static boolean needsPreparing(', 'static boolean asks(', 'static void asks(')))
        refresh = between(home, 'Set<String> cards =', 'for (int n = 0; n < queue.size(); n++)')
        self.run_java('''
class Check {
    record Game(String titleId, String orderId) {}
    record Tile(Boolean prep, boolean work) {}
    record Item(Game g, Tile ti, int turn) {}
    %s
    %s
    static void refresh(List<Item> all) { %s }
    public static void main(String[] args) {
        Game gone = new Game("01", "first"), kept = new Game("01", "second");
        Item other = new Item(kept, new Tile(false, false), -1);
        waiting(new Item(gone, new Tile(false, false), -1));
        waiting(other);
        asks(gone, true);
        if (asks(kept)) throw new AssertionError("shared another copy's prompt");
        if (needsPreparing(gone)) throw new AssertionError("was ready");
        refresh(List.of(other));
        Game added = new Game("01", "first");
        Item queued = new Item(added, new Tile(null, false), 1);
        if (!waiting(queued)) throw new AssertionError("the readded game looked ready while waiting for setup");
        if (!needsPreparing(added) || asks(added)) throw new AssertionError("reused the removed game's status");
        if (needsPreparing(kept)) throw new AssertionError("lost the other game's status");
    }
}
''' % (cache, between(home, 'private static boolean waiting(Item i)', '// ---- The screen'), refresh))

    @unittest.skipUnless(JDK, 'no JDK')
    def test_completed_preparation_after_relink(self):
        """Run the panel and Home's placement again with the same pack under a relinked game."""
        panel = (APP / 'ondevice/java/dev/nxnative/android/Ondevice.java').read_text()
        main = (SRC / 'GameGrid.java').read_text()
        methods = '\n'.join(line for line in panel.splitlines() if any(key in line for key in
                            ('static boolean showing()', 'static Job currentJob()', 'static String addedKey(Job j)')))
        self.run_java('''
class Check {
    static class View {
        static final int VISIBLE=0, GONE=8;
        int visibility = GONE;
        int getVisibility() { return visibility; }
        void setVisibility(int v) { visibility = v; }
    }
    static List<Game> games;
    record Game(String titleId, String gameDir, String packDir, boolean playable) {
        static List<Game> load(Object a) { return games; }
        static boolean ready(Game g) { return g.playable; }
        static String key(Game g) {
            if (g.gameDir.equals("away")) return null;
            return g.titleId + (g.gameDir.equals("update") ? ":2:other" : ":1:main");
        }
    }
    static class Job {
        File file = new File("job");
        String state = "done";
        boolean gpu, changed, kept, lost;
        int program;
        String titleId() { return "01"; }
        File dump() { return new File("old"); }
        File pack() { return new File("/sdcard/pack"); }
        long created() { return 10; }
        long version() { return 1; }
        int program() { return program; }
        String state() { return state; }
        boolean sameRequest(Job j) { return j == this; }
        boolean gpuPhase() { return gpu; }
        boolean apkChanged() { return changed; }
        boolean outdated() { return changed && !kept; }
        boolean publishedPack() { return !lost; }
        boolean lostPack() { return lost; }
    }
    static class Prefs {
        static String added;
        static Prefs open(Object a, String name) { return new Prefs(); }
        String getString(String k, String def) { return added; }
    }
    static class Ondevice {
        static Ondevice panel;
        Check a = new Check();
        Job job, finished;
        View view = new View();
        String placedFor, needSeen;
        boolean needBase;
        boolean alive() { return "running".equals(job.state()); }
        void closeSheet() {}
        void keepScreen(boolean b) {}
        boolean playable(Job j) { return false; }
        int writes;
        void receive(Job done) { %s }
        void addGame(Job j) {
            Prefs.added = addedKey(j);
            %s
            writes++;
            games = List.of(new Game(j.titleId(), j.dump().getPath(), j.pack().getPath(), true));
        }
        %s
        %s
        %s
        %s
        %s }
    }
    int count;
    View row;
    View prepTile() { return new View(); }
    void addTile(View row, View t) { count++; }
    void workTile(View t) {}
    void refresh() {
        count = games.size();
        %s
    }
    static List<String> wrong = new ArrayList<>();
    static void check(String name, Job j, boolean work, int cards, Game... listed) {
        games = List.of(listed);
        Prefs.added = Ondevice.addedKey(j);
        for (int i = 0; i < 2; i++) {
            Ondevice p = Ondevice.panel = new Ondevice();
            p.job = j;
            if (i == 0) p.view.setVisibility(View.VISIBLE);
            p.show();
            if (i == 0 && !work && p.a.count != cards)
                wrong.add(name + " did not refresh the cards on completion");
            p.a.refresh();
            if (p.writes != 0 || p.a.count != cards || Ondevice.showing() != work) {
                wrong.add(name + " got " + p.a.count + " cards, progress " + Ondevice.showing());
                return;
            }
        }
    }
    public static void main(String[] args) throws Exception {
        Job j = new Job();
        Game old = new Game("01", "old", "/sdcard/pack", true);
        Game moved = new Game("01", "new", "/storage/emulated/0/pack", true);
        Game copy = new Game("01", "copy", "/sdcard/other", true);
        check("normal", j, false, 1, old);
        check("distinct pack", j, true, 2, copy);
        check("other game", j, true, 2, new Game("02", "new", moved.packDir, true));
        check("incompatible build", j, true, 2, new Game("01", "new", moved.packDir, false));
        check("different version", j, true, 2, new Game("01", "update", moved.packDir, true));
        check("detached card", j, true, 2, new Game("01", "away", moved.packDir, true));
        j.program = 1;
        check("edition", j, true, 2, moved);
        check("edition with base", j, false, 1, old);
        j.program = 0;
        for (String state : List.of("queued", "pending", "running", "paused", "failed")) {
            j.state = state;
            check(state, j, true, 2, moved);
            j.gpu = true;
            check(state + " graphics", j, true, 2, moved);
            j.gpu = false;
        }
        j.state = "done";
        j.lost = true;
        check("repair", j, true, 2, moved);
        check("repair on card", j, false, 1, old);
        j.lost = false;
        j.changed = true;
        check("update", j, true, 2, moved);
        j.changed = false;
        check("relinked", j, false, 1, moved);
        check("two installs", j, false, 2, moved, copy);
        j.changed = j.kept = true;
        check("library kept after upgrade", j, false, 1, moved);
        j.changed = j.kept = false;
        Ondevice p = Ondevice.panel;
        Prefs.added = "other job";
        p.receive(j);
        p.show();
        if (p.writes != 0 || games.get(0) != moved || Ondevice.showing())
            wrong.add("late receipt tried to restore the missing source");
        games = List.of(moved);
        p.writes = 0;
        if (!j.dump().createNewFile()) throw new AssertionError();
        Prefs.added = "other job";
        p.receive(j);
        p.receive(j);
        p.show();
        if (p.writes != 1 || !games.get(0).gameDir.equals("old") || Ondevice.showing())
            wrong.add("a new preparation must publish exactly once");
        if (!wrong.isEmpty()) throw new AssertionError(wrong);
    }
}
''' % (between(panel, 'if (done != null && (ready(done)', 'else if (done != null'),
       between(panel[panel.index('void addGame(Job j)'):], 'if (listed(j)', 'Pack p;'),
       methods, between(panel, 'static boolean shows(Game g)', '/**'),
       between(panel, 'Game listedGame(Job j)', '/** The finished job'),
       between(panel, 'boolean ready(Job j)', '/** What a background check'),
       between(panel, 'void show() {', 'view.setVisibility(View.VISIBLE);') + 'view.setVisibility(View.VISIBLE);',
       between(main, 'boolean prep = Ondevice.showing()', 'View keep = null;')), 'GameList.java', 'Frontend.java')

    def test_final_step_names_graphics_before_and_after_the_count(self):
        labels = words(RES / 'values/strings.xml')
        for key in ('compute_tile', 'compute_checkpoint'):
            with self.subTest(key=key):
                self.assertEqual(labels[key].split(' · ')[0], 'Building graphics for play')

    def test_picture_stages(self):
        w = words(RES / 'values/strings.xml')
        self.assertEqual(w['common_upscaler'], 'Game image')
        self.assertEqual(w['common_screen_scaling'], 'Final screen scaling')
        self.assertEqual(w['game_same_as_game'], 'Same as game')
        for path in RES.glob('values*/strings.xml'):
            w = words(path)
            for key in ('common_upscaler', 'common_screen_scaling', 'game_same_as_game'):
                self.assertTrue(w[key], path)
        self.assertIn('GameUpscaler.screenDefaultLabel(a, g.titleId)', (SRC / 'GameSettings.java').read_text())
        self.assertIn('i < 0 ? screenDefaultLabel(c, titleId)', (SRC / 'GameUpscaler.java').read_text())

    @unittest.skipUnless(JDK, 'no JDK')
    def test_inherited_and_selected_values_differ(self):
        gs = (SRC / 'GameSettings.java').read_text()
        up = (SRC / 'GameUpscaler.java').read_text()
        row = next(l for l in gs.splitlines() if 'Setting.SCREEN_SCALING.row(' in l)
        self.run_java('''
class Check {
    static class Context {}
    static class Prefs { static boolean dlssGame(String id) { return id.equals("dlss"); } }
    static class R {
        static class array { static int arr_screen_scale; }
        static class string { static String game_same_as_game = "same", game_default_value = "Default (%%1$s)"; }
    }
    static class Tx {
        static String s(String key, Object... args) { return String.format(key, args); }
        static String[] arr(int key) { return DlssTune.SCREEN_NAMES; }
    }
    static int mode;
    static Integer stored;
    static class Setting { static class One { Integer chosen(Context c, String id) { return stored; } } static final One SCREEN_SCALING = new One(); }
    static class GameUpscaler {
        %s
        static int liveMode(Context c, String id) { return mode; }
        static boolean ownScreen(Context c, String id) { return stored != null; }
        static Integer storedScreen(Context c, String id) { return stored; }
        %s
    }
    %s
    %s
    static void check(int m, Integer choice, String id, String expected) {
        Context a = new Context();
        stored = choice;
        mode = m;
        int sc = GameUpscaler.screen(a, id);
        String value = %s;
        if (!value.equals(expected)) throw new AssertionError(value + " instead of " + expected);
    }
    public static void main(String[] args) {
        for (int m : new int[]{0, 1, 2, 4}) check(m, null, "game", "same");
        check(4, 4, "game", "SGSR 1");
        check(4, 1, "game", "Bilinear");
        check(3, null, "game", "Default (Bilinear)");
        check(5, null, "game", "Default (SGSR 1)");
        check(4, null, "dlss", "Default (SGSR 1)");
    }
}''' % (between(up, 'static final int MODE_DEFAULT', '/** RCAS'),
         between(up, 'static int screen(Context', 'static void screen('),
         re.search(r'static String shortName\(.*', gs)[0], re.search(r'static String dflt\(.*', gs)[0],
         row.split('.value(', 1)[1].split(').wrapValue()', 1)[0].split(').chevron(', 1)[0]),
         'DlssTune.java', 'Words.java')

    @unittest.skipUnless(JDK, 'no JDK')
    def test_default_picture_matches_next_start(self):
        prefs = (SRC / 'Prefs.java').read_text()
        game = (SRC / 'GameSettings.java').read_text()
        labels = (SRC / 'SettingLabels.java').read_text()
        self.run_java('''
class Check {
    static class Context {}
    static final File note = new File("auto-mode");
    static final Profile profile = new Profile();
    static final List<String> failures = new ArrayList<>();
    static int own = -1;
    static boolean ready, sixty;
    static class Profile {
        VersionExtras extras;
        static Profile of(String id) { return profile; }
        boolean fps60Ready() { return extras != null && ready; }
        static String modeName(int i) { return "Handheld"; }
    }
    static class Prefs {
        static File autoNote(Context c, String id) { return note; }
        static boolean wants60(Context c, String id) { return sixty; }
        static int sizeChoice(Context c, String id) { return own; }
        %s
    }
    static class R { static class string {
        static String game_size_sharp = "Sharp", game_size_fast = "Fast", game_default_value = "Default (%%s)",
                      game_size_room = "room", game_size_note = "note";
    } }
    static class Tx { static String s(String key, Object... args) { return String.format(key, args); } }
    static class SettingLabels { %s }
    %s
    static void check(String id, String name, String start, String hint) {
        String got = pictureSizeName(null, id) + " " + SettingLabels.pictureSizeDefault(null, id) + " " + SettingLabels.pictureSizeNote(null, id);
        if (!got.equals(name + " Default (" + start + ") " + hint)) failures.add(id + " " + got + ", expected " + name + " / " + start);
    }
    public static void main(String[] args) throws Exception {
        check("04", "Fast", "Fast", "note");
        java.nio.file.Files.writeString(note.toPath(), "7 1 0 0");
        check("04", "Fast", "Fast", "note");   // incomplete note
        java.nio.file.Files.writeString(note.toPath(), "7 1 1 1 0 518400 60 0 2 1");
        check("04", "Handheld", "Handheld", "note");
        own = 1; check("04", "Fast", "Handheld", "note");
        own = 0; check("04", "Sharp", "Handheld", "note");
        own = -1;
        java.nio.file.Files.writeString(note.toPath(), "7 1 1 1 3686400 2073600 60 0 2 2");
        check("04", "Fast", "Fast", "room");
        profile.extras = VersionExtras.of("e25c90c1c136638885659fd55bf8a03b");
        check("04", "Sharp", "Sharp", "note");   // a fixed window
        profile.extras = VersionExtras.of("db93b0125f4850601d61c3edde012f8e");
        check("04", "Handheld", "Handheld", "note");   // a fixed mode
        profile.extras = VersionExtras.of("9ede03836568bcd34434dfc29bc61e04");
        check("04", "Fast", "Fast", "room");   // the settled picture wins
        java.nio.file.Files.writeString(note.toPath(), "7 1 1 0 0 2073600 0 0");
        check("04", "Sharp", "Sharp", "note");   // known sizes beat an unsettled note
        own = 2; check("04", "Handheld", "Sharp", "note");
        own = -1; note.delete();
        profile.extras = VersionExtras.of("89048449ba238c8cf565518b83bf02d3");
        sixty = true; check("01", "Sharp", "Sharp", "note");
        ready = true; check("01", "Handheld", "Handheld", "note");
        sixty = false; check("01", "Sharp", "Sharp", "note");
        if (!failures.isEmpty()) throw new AssertionError(failures);
    }
}''' % (between(prefs, '/** The picture a game without a choice', '/** What the host learned'),
         between(labels, 'static String[] pictureSizes', '\n}').replace('android.content.', ''),
         between(game, 'private static String pictureSizeName', 'private static void pictureSize(').replace('android.content.', '')),
         'VersionExtras.java')

    def test_long_values_can_wrap(self):
        game = (SRC / 'GameSettings.java').read_text()
        for label in ('STRETCH', 'SCREEN_SCALING'):
            row = next(l for l in game.splitlines() if f'Setting.{label}.row(' in l)
            ui = (SRC / 'Ui.java').read_text()
            end = re.search(r'value.setMaxLines\(end \? (\d+)', ui)
            if '.wrapValue()' not in row:
                self.assertGreater(int(end[1]), 1, row)
        self.assertRegex((SRC / 'Ui.java').read_text(), r'Setting wrapValue\(\).*value.setMaxLines\([2-9]\)')


if __name__ == '__main__':
    unittest.main()
