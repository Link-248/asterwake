"""Exercise the Home queue callbacks and service decisions on a host JVM."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

APP = launcher_src.APP
HOME = APP / 'main/java/dev/nxnative/android'
PACK = APP / 'ondevice/java/dev/nxnative/android'


def method(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n    }', start) + 6]


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Actions(unittest.TestCase):
    def run_java(self, source, *files):
        with tempfile.TemporaryDirectory() as tmp:
            java = Path(tmp) / 'Check.java'
            java.write_text('package dev.nxnative.android;\nimport java.io.*;\nimport java.util.*;\n' + source)
            for command in (['javac', '-d', tmp, java, *files], ['java', '-ea', '-cp', tmp, 'dev.nxnative.android.Check']):
                result = subprocess.run(command, cwd=tmp, text=True, capture_output=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_home_refresh_restores_the_focused_shelf_action(self):
        home = (HOME / 'GroupsHome.java').read_text()
        covers = method(home, 'private void covers(')
        bindings = [line.strip() for line in covers.splitlines() if line.strip().startswith('track(')]
        self.run_java('''
class Check {
    static final int VISIBLE = 0;
    View focused, main = new View(), more, add, settings, users, sort, charging, card, tileBtn;
    Check tabs, shelf;
    int open;
    String spot;
    Item now = new Item();
    class Item { Cover cover = new Cover(); }
    class Cover extends View { Item item; }
    class View {
        java.util.function.BiConsumer<View, Boolean> listener;
        void setOnFocusChangeListener(java.util.function.BiConsumer<View, Boolean> l) { listener = l; }
        int getVisibility() { return VISIBLE; }
        boolean isFocused() { return focused == this; }
        void requestFocus() {
            focused = this;
            if (listener != null) listener.accept(this, true);
        }
    }
    boolean isInTouchMode() { return false; }
    void away(boolean away) {}
    void choose(Item i, boolean animate) { throw new AssertionError(); }
    View at(int index) { return null; }
    %s
    %s
    void populate() {
        card = new View();
        tileBtn = new View();
        %s
    }
    public static void main(String[] args) {
        Check p = new Check();
        p.populate();
        p.tileBtn.requestFocus();
        p.populate();
        p.focus(p.spot);
        assert p.focused == p.tileBtn : "Add game lost focus during refresh";
        p.card.requestFocus();
        p.populate();
        p.focus(p.spot);
        assert p.focused == p.card : "setup card lost focus during refresh";
        p.card = null;
        p.focus(p.spot);
        assert p.focused == p.now.cover : "finished setup";
        p.focus("cover");
        assert p.focused == p.now.cover : "ordinary game";
        p.now = null;
        p.tileBtn = null;
        p.focus("tileBtn");
        assert p.focused == p.main : "empty library";
    }
}
''' % (method(home, 'private void track('), method(home, 'private void focus('), '\n        '.join(bindings)))

    def test_restore_can_share_only_another_games_preparation(self):
        storage = (HOME / 'StorageUi.java').read_text()
        panel = (PACK / 'Ondevice.java').read_text()
        self.run_java('''
class Check {
    static class Context {
        static String ACTIVITY_SERVICE = "activity";
        Object getSystemService(String name) { return new ActivityManager(); }
    }
    static class ActivityManager {
        static class RunningAppProcessInfo {
            static int IMPORTANCE_CACHED = 400;
            int importance = 100;
            String processName = "app:pack";
        }
        List<RunningAppProcessInfo> getRunningAppProcesses() { return List.of(new RunningAppProcessInfo()); }
    }
    static class Game { String gameDir = "/game.nup", titleId, name; String saveId() { return titleId; } }
    static class GameList { static boolean samePath(String a, String b) { return a.equals(b); } }
    static class GameCopy { static boolean running() { return false; } }
    static class SaveWork { static boolean busy(String id) { return false; } }
    static class PackUi extends SaveWork {}
    static class R { static class string { static int game_prepare_or_a_shader_build, game_backup_or_export_running, game_a_copy_into_the_app; } }
    static class Tx { static String s(int key, Object... args) { return "busy"; } }
    record Job(File dump) {}
    static class PrepareLine { static String active(Context c) { return "/work/ondevice/job.json"; } }
    static class PackService {
        static Job job;
        static Job queuedJob(Context c, String path) throws IOException {
            if (job == null) throw new IOException();
            return job;
        }
    }
    static class Ondevice {
        %s
    }
    %s
    public static void main(String[] args) {
        Context c = new Context();
        Game g = new Game();
        PackService.job = new Job(new File("/other.nup"));
        assert busy(c, List.of(g), g) == null;
        assert busy(c, List.of(g), null) != null;
        PackService.job = new Job(new File(g.gameDir));
        assert busy(c, List.of(g), g) != null : "restore allowed while the same game was preparing";
        PackService.job = null;
        assert busy(c, List.of(g), g) != null : "could not identify the running job";
    }
}''' % (method(panel, 'static String active(Context c)'), method(storage, 'static String busy(Context c, List<Game> games, Game back)')
            + method(storage, 'static String busy(Context c, List<Game> games, boolean others)')))

    def test_removing_a_game_ends_its_preparation_and_no_other(self):
        service = (PACK / 'PackService.java').read_text()
        self.run_java('''
class Check {
    static final int START_NOT_STICKY = 2, START_STICKY = 1, NOTE = 1;
    static final String EXTRA_DUMP = "dump", EXTRA_PACK = "pack", EXTRA_DROP_REPLY = "reply";
    static class android { static class os { static class ResultReceiver { int sent; void send(int code, Object data) { sent++; } } } }
    static class Intent {
        final String game; final android.os.ResultReceiver reply = new android.os.ResultReceiver();
        Intent(String game) { this.game = game; }
        String getStringExtra(String key) { return "/" + key + "/" + game; }
    }
    static class GameList { static boolean samePath(String a, String b) { return a.equals(b); } }
    static class Job {
        static File shown;
        final File file, dump, pack;
        Job(String game) { file = new File("/job/" + game); dump = new File("/dump/" + game); pack = new File("/pack/" + game); }
        File dump() { return dump; }
        File pack() { return pack; }
        static File remembered(Object c) { return shown; }
        static void remember(Object c, File f) { shown = f; }
    }
    static class PrepareLine {
        static List<String> line; static String head; static boolean charge;
        static List<String> queued(Object c) { return new ArrayList<>(line); }
        static String active(Object c) { return head; }
        static boolean awaitingCharge(Object c) { return charge; }
    }
    static class Notes { int gone; void cancel(int id) { gone++; } }
    Notes nm = new Notes();
    Thread worker; Job job; android.os.ResultReceiver dropReply; List<String> programs = new ArrayList<>(); String writeError, stop; int started;
    static Job readJob(String path) { return new Job(new File(path).getName()); }
    static Job readJob(List<String> line, String path) { return readJob(path); }
    static android.os.ResultReceiver replyReceiver(Intent i, String key) { return i.reply; }
    boolean storeQueue(List<String> paths, String active) { PrepareLine.line = new ArrayList<>(paths); PrepareLine.head = active; return true; }
    void logPause(Job j, String from) {}
    void requestStop(String why) { stop = why; }
    int restartWithQueue() { return START_STICKY; }
    void stopSelf(int id) {}
    void publish(Job j, boolean force) { assert j != null && worker == null; }
    boolean startNext() { assert Job.shown == null : "Home would get a card for the removed game"; started++; PrepareLine.head = PrepareLine.line.remove(0); return true; }
    void finished() { if (!PrepareLine.line.isEmpty()) startNext(); else storeQueue(PrepareLine.line, null); }
    %s
    %s
    %s
    static Check with(String running, String... waiting) {
        Check c = new Check();
        c.job = running == null ? null : new Job(running);
        PrepareLine.head = running == null ? null : "/job/" + running;
        PrepareLine.line = new ArrayList<>();
        PrepareLine.charge = false;
        for (String w : waiting) PrepareLine.line.add("/job/" + w);
        Job.shown = null;
        return c;
    }
    public static void main(String[] args) {
        Intent a = new Intent("a");   // idle
        Check c = with(null);
        assert c.drop(a, 1) == START_NOT_STICKY && a.reply.sent == 1 && c.stop == null;

        a = new Intent("a");   // running: answered only when the worker has ended, and the next game goes on
        c = with("a", "b", "a2");
        c.worker = new Thread();
        c.programs.add("/job/a");
        Job.shown = new File("/job/a");
        c.drop(a, 1);
        assert "user".equals(c.stop) && a.reply.sent == 0;
        c.finished(c.worker);
        assert a.reply.sent == 1 && c.job == null && c.started == 1;
        assert PrepareLine.head.equals("/job/b") && PrepareLine.line.equals(List.of("/job/a2")) : PrepareLine.line;

        a = new Intent("a");   // waiting behind another game, which runs on
        c = with("b", "a", "c");
        c.worker = new Thread();
        c.drop(a, 1);
        assert c.stop == null && a.reply.sent == 1 && PrepareLine.head.equals("/job/b") && PrepareLine.line.equals(List.of("/job/c"));

        a = new Intent("a");   // its process died while it ran: its place and its notification go
        c = with("a", "b");
        Job.shown = new File("/job/a");
        assert c.drop(a, 1) == START_STICKY && c.nm.gone == 1 && c.started == 1 && a.reply.sent == 1 && PrepareLine.head.equals("/job/b");

        a = new Intent("a");   // held until the phone charges: nothing else starts
        c = with("a", "b");
        PrepareLine.charge = true;
        c.drop(a, 1);
        assert c.started == 0 && PrepareLine.head == null && PrepareLine.line.equals(List.of("/job/b"));
    }
}''' % (method(service, 'private int drop(Intent'), method(service, 'static boolean uses('), method(service, 'private void finished(Thread')))

    def test_prepare_after_restore_waits_for_success(self):
        home = (HOME / 'NxConvertUi.java').read_text()
        service = (PACK / 'NxConvertService.java').read_text()
        finish = service[service.index('void finish(String error)'):service.index('else if (mode == Conversion.VERIFY_EXTERNAL)')]
        self.run_java('''
class Check {
    static class Game { static List<Game> load(Check c) { return List.of(); } }
    static class NxPlayback { enum Conversion { RESTORE } }
    static class StorageUi { static String busy(Check c, List<Game> games, Game g) { return null; } }
    static class R { static class string { static int nx_read_failed; } }
    static class Tx { static String s(int key, String error) { return error; } }
    static class NxConvertService {
        static Session start(Check a, Game g, NxPlayback.Conversion mode, java.util.function.Consumer<Boolean> refresh) { return new Session(a, refresh); }
        record Session(Check activity, java.util.function.Consumer<Boolean> refresh) {
            static boolean closed, publishing;
            void close() {}
            %s
            }
        }
    }
    int errors, updates, starts;
    Check a = this;
    Game currentGame() { return null; }
    NxConvertService.Session nxConversion;
    boolean isFinishing() { return false; }
    boolean isDestroyed() { return false; }
    void error(String message) { errors++; }
    void refresh() { updates++; }
    void gameSettingsAgain() {}
    %s
    public static void main(String[] args) {
        Check a = new Check();
        // After an interrupted rename even a rejected restore can leave a readable NUP.
        a.convertNx(new Game(), NxPlayback.Conversion.RESTORE, () -> a.starts++);
        a.nxConversion.finish("different file");
        assert a.nxConversion == null && a.errors == 1 && a.updates == 1;
        assert a.starts == 0 : "resumed Prepare after a failed restore";
        a.convertNx(new Game(), NxPlayback.Conversion.RESTORE, () -> a.starts++);
        a.nxConversion.finish(null);
        assert a.starts == 1 && a.updates == 2 && a.errors == 1;
    }
}''' % (finish, method(home, 'private void convertNx(')))

    def test_pause_keeps_the_selected_row_during_refresh(self):
        home = (HOME / 'GroupsHome.java').read_text()
        self.run_java('''
class Ondevice {
    static final int TILE_RUNNING = 0, TILE_QUEUED = 1, TILE_PAUSED = 2, TILE_FAILED = 3, TILE_DONE = 4;
    static int state;
    static int tileState() { return state; }
    static TextView go = new TextView();
    static TextView goButton(Object job) { return go; }
}
class TextView {
    int state, clicks;
    void performClick() { clicks++; }
    boolean hasOnClickListeners() { return true; }
}
class MainActivity { GameChecks gameChecks = new GameChecks(); }
class GameGrid {
    static final int ST_PAUSED = 1, ST_UPDATE = 2;
    static class TileInfo {
        Game g;
        boolean work;
        Object workJob;
        Boolean prep;
        TextView st = new TextView();
        String id;
    }
    static int kindOf(TextView st) { return st.state; }
}
class GameChecks {
    boolean updating(TextView st) { return (GameGrid.kindOf(st) & GameGrid.ST_UPDATE) != 0; }
}
class Game {
    String titleId, id;
    Game(String titleId, String id) { this.titleId = titleId; this.id = id; }
    String orderId() { return id; }
}
class Check {
    static class Job { String titleId() { return "game"; } }
    static class Item {
        String id;
        Game g;
        Job queued;
        boolean ready = true;
        int turn = -1;
        GameGrid.TileInfo ti = new GameGrid.TileInfo();
        Item(String copy) { ti.id = id = copy; ti.g = g = new Game("game", copy); }
    }
    record Group(String key, List<Item> items) {}
    MainActivity a = new MainActivity();
    GameGrid.TileInfo checking;
    List<Group> groups = new ArrayList<>();
    static Map<String, Boolean> PREP = new HashMap<>();
    String openKey = HomeWork.READY, chosen = "b", coming;
    boolean recent, otherWaiting = true;
    Item item(Group group, String id) {
        for (Item i : group.items) if (i.id.equals(id)) return i;
        return null;
    }
    %s
    void doFirst(Item i) { throw new AssertionError(); }
    %s
    %s
    %s
    %s
    %s
    Item selected;
    void choose(Item i, boolean animate) { selected = i; chosen = i.id; }
    void fill(int which, Item first, int from) {
        Group g = groups.get(which);
        openKey = g.key;
        %s
    }
    void refresh(Item target, String expected, String stage) {
        Item other = new Item("a");
        List<Item> rows = new ArrayList<>();
        if (otherWaiting) rows.add(other);
        if (waiting(target) || updating(target.ti, target.turn)) rows.add(target);
        groups.clear();
        groups.add(new Group(HomeWork.RECENT, recent ? List.of(other, target) : List.of(other)));
        if (!rows.isEmpty()) groups.add(new Group(HomeWork.READY, rows));
        groups.add(new Group(HomeWork.ALL, List.of(other, target)));
        int open = home(); // buildTabs consumes a pending Add or Update.
        %s
        assert openKey.equals(expected) : stage + " opened " + openKey;
        Item wanted = expected.equals(HomeWork.READY) && !rows.contains(target) ? other : target;
        assert selected == wanted : stage + " selected " + chosen;
    }
    public static void main(String[] args) {
        Check home = new Check();
        Item target = new Item("b");
        target.ti.work = true;
        target.ti.prep = false;
        home.refresh(target, HomeWork.READY, "running");
        home.work(target);
        assert Ondevice.go.clicks == 1;
        home.refresh(target, HomeWork.READY, "pause tapped");
        Ondevice.state = Ondevice.TILE_PAUSED;
        home.refresh(target, HomeWork.READY, "stopping");
        home.refresh(target, HomeWork.READY, "idle");
        target = new Item("b");
        home.refresh(target, HomeWork.READY, "next worker, checking the card");
        target.ti.prep = false;
        target.ti.st.state = GameGrid.ST_PAUSED | GameGrid.ST_UPDATE;
        home.refresh(target, HomeWork.READY, "checked");
        assert paused(target);
        home.work(target);
        assert target.ti.st.clicks == 1 && Ondevice.go.clicks == 1 : "Resume operated another game";
        home.openKey = HomeWork.ALL;
        home.refresh(target, HomeWork.ALL, "manual navigation");
        home.openKey = HomeWork.READY;
        target.ti.st.state = 0;
        home.refresh(target, HomeWork.READY, "finished with another job running");
        home = new Check();
        home.otherWaiting = false;
        home.refresh(target, HomeWork.ALL, "finished alone");

        home.otherWaiting = true;
        target.g.titleId = "update";
        home.coming = target.g.titleId;
        home.chosen = "a";
        home.recent = true;
        target.ti.st.state = GameGrid.ST_UPDATE;
        home.refresh(target, HomeWork.READY, "update offered");
        home.work(target);
        assert target.ti.st.clicks == 2 && Ondevice.go.clicks == 1;
        target = new Item("b");
        home.refresh(target, HomeWork.READY, "checking after Update");
        target.ti.work = true;
        Ondevice.state = Ondevice.TILE_RUNNING;
        home.refresh(target, HomeWork.READY, "updating");
        target.ti.prep = false;
        home.refresh(target, HomeWork.READY, "checked while updating");
        home.openKey = HomeWork.RECENT;
        home.refresh(target, HomeWork.RECENT, "manual navigation during update");
        home.openKey = HomeWork.READY;
        Ondevice.state = Ondevice.TILE_DONE;
        home.refresh(target, HomeWork.READY, "update completed with another job waiting");
        home = new Check();
        home.recent = true;
        home.otherWaiting = false;
        home.refresh(target, HomeWork.RECENT, "update completed");
    }
}
''' % (next(line for line in home.splitlines() if 'private static boolean tapUpdates(' in line),
       method(home, 'private boolean updating('), method(home, 'private static boolean waiting('),
       method(home, 'private int home('), method(home, 'private void work('),
       next(line for line in home.splitlines() if 'private static boolean paused(' in line),
       next(line for line in method(home, 'private void fill(').splitlines() if 'choose(' in line),
       'fill(' + method(home, 'private void build()').split('else fill(', 1)[1].splitlines()[0]), HOME / 'HomeWork.java')

    def test_same_name_rows_keep_distinct_labels(self):
        home = (HOME / 'GroupsHome.java').read_text()
        self.run_java('''
class Check {
    static class R { static class string { static int groups_switch = 1, groups_switch_2 = 2; } }
    static class Tx { static String s(int id) { return id == 1 ? "Switch" : "Switch 2"; } }
    record Job(String titleId) {}
    record Game(String titleId) {}
    static class Tile { Job workJob; }
    static class Item {
        String id, name = "The same title", suffix = "";
        Game g;
        Tile ti;
        Job queued;
        Item(String id, String title) { this.id = id; g = new Game(title); }
    }
    %s
    public static void main(String[] args) {
        Item a = new Item("pack-a", "010019A01E2F2000"), b = new Item("pack-b", "040019A01E2F2001");
        Item other = new Item("pack-c", "040019A01E2F2001");
        other.name = "Other title";
        List<Item> rows = List.of(b, other, a);
        distinguish(rows);
        assert a.suffix.equals(" · Switch") && b.suffix.equals(" · Switch 2");
        assert other.suffix.isEmpty() && rows.get(0) == b && a.name.equals(b.name);
        b.g = null;
        b.queued = new Job("010019A01E2A2000");
        distinguish(rows);
        assert a.suffix.equals(" · F2000") && b.suffix.equals(" · A2000");
        b.queued = null;
        b.ti = new Tile();
        b.ti.workJob = new Job("010019A01E2F2001");
        distinguish(rows);
        assert a.suffix.equals(" · 2000") && b.suffix.equals(" · 2001");
        b.ti.workJob = new Job(a.g.titleId);
        distinguish(rows);
        assert a.suffix.equals(" · #1") && b.suffix.equals(" · #2");
        distinguish(List.of(a, b));
        assert a.suffix.equals(" · #1") && b.suffix.equals(" · #2");
    }
}
''' % method(home, 'private static void distinguish('))

    def test_handover_keeps_controls_with_their_game(self):
        home = (HOME / 'GroupsHome.java').read_text()
        page = (HOME / 'GroupsWork.java').read_text()
        panel = (PACK / 'Ondevice.java').read_text()
        self.run_java('''
class Check {
    static class Job {
        String state = "running", reason = "";
        boolean sameRequest(Job j) { return this == j; }
        String state() { return state; }
        String reason() { return reason; }
        boolean outdated() { return false; }
    }
    static class TextView {
        int taps;
        void performClick() { taps++; }
        int getVisibility() { return 0; }
        boolean isEnabled() { return true; }
    }
    static class View { static final int VISIBLE = 0; }
    static class Ondevice {
        static Ondevice panel = new Ondevice();
        Job job, finished;
        String placedFor;
        long oldAt;
        boolean open;
        void closeSheet() { open = false; }
        void show(String key, boolean was) {
            %s
            }
        }
        TextView go = new TextView(), view = new TextView();
        boolean alive() { return true; }
        static final int TILE_RUNNING = 0, TILE_QUEUED = 1, TILE_PAUSED = 2, TILE_FAILED = 3, TILE_DONE = 4;
        %s
        %s
        %s
    }
    static class Tile {
        boolean work = true;
        Job workJob;
        TextView st = new TextView();
    }
    static class Item { Tile ti = new Tile(); Job queued; }
    boolean paused(Item i) { return false; }
    boolean tapUpdates(Item i) { return false; }
    void doFirst(Item i) { throw new AssertionError(); }
    %s
    static class Page {
        Job shown;
        boolean done, left;
        int exits, updates;
        Runnable options = () -> exits++;
        void post(Runnable r) { r.run(); }
        void tick() {
            %s
            updates++;
        }
        %s
    }
    public static void main(String[] args) {
        Ondevice p = Ondevice.panel;
        Page page = new Page();
        Check home = new Check();
        Item i = new Item();
        p.show("a", false);
        p.open = true;
        p.oldAt = 100;
        p.show("a", true);
        assert p.open && p.oldAt == 100;
        page.shown = i.ti.workJob = p.job = new Job();
        home.work(i); page.press();
        assert p.go.taps == 2;
        page.tick();
        p.finished = p.job;
        p.job = new Job();
        p.show("b", true);
        assert !p.open && p.oldAt == 0 : "a sheet changed games while open";
        home.work(i); page.press();
        assert p.go.taps == 2 : "the previous game operated the next job";
        page.tick();
        assert page.done && page.exits == 0 : "finished game lost its Play action";
        page = new Page(); page.shown = new Job();
        page.tick(); page.tick();
        assert !page.done && page.exits == 1 && page.updates == 0 : "removed game displayed the next job";
        i.ti.workJob = p.job; home.work(i);
        assert p.go.taps == 3;
        p.job.state = "paused";
        for (String reason : List.of("thermal", "battery", "user", "storage", "timeout")) {
            p.job.reason = reason;
            assert Ondevice.tileState() == Ondevice.TILE_PAUSED : reason;
        }
    }
}
''' % (panel[panel.index('if (!was || !key.equals(placedFor))'):panel.index('a.refresh();', panel.index('if (!was || !key.equals(placedFor))'))],
       method(panel, 'static int tileState('),
       panel[panel.index('    static Job currentJob('):panel.index("    /** The card's button")],
       next(line for line in panel.splitlines() if 'static TextView goButton(' in line),
       method(home, 'private void work('),
       page[page.index('        if (!done)', page.index('@Override void tick()')):page.index('        super.tick();')],
       method(page, 'private void press(')))

    def test_choose_one_of_two_copies(self):
        home = (HOME / 'GroupsHome.java').read_text()
        panel = (PACK / 'Ondevice.java').read_text()
        self.run_java('''
class Check {
    static class Context {
        void startService(Intent i) { Ondevice.taps.add(i.action + i.path); }
    }
    static class Intent {
        String action, path;
        Intent(Context c, Class<?> cls) {}
        Intent setAction(String s) { action = s; return this; }
        Intent setIdentifier(String id) { return this; }
        Intent putExtra(String k, String v) { path = v; return this; }
    }
    static class R { static class string {
        static String groups_next="next", groups_waiting="waiting", common_close="close", common_remove="remove",
            groups_first="first", prepare_resume="resume", prepare_cancel_queued_name="remove?";
    }}
    static class Tx { static String s(String text, Object... args) { return text; } }
    interface Click { void click(int d, int w); }
    static class PadFocus {
        static Builder dialog;
        static class Builder {
            String title, message, action;
            Click positive, remove;
            Builder(Context a) {}
            Builder setTitle(String s) { title = s; return this; }
            Builder setMessage(String s) { message = s; return this; }
            Builder setNegativeButton(String s, Click c) { return this; }
            void setNeutralButton(String s, Click c) { remove = c; }
            void setPositiveButton(String s, Click c) { positive = c; action = s; }
            void show() { dialog = this; }
        }
    }
    Context a = new Context();
    static class Job {
        static Map<String, Job> jobs = new HashMap<>();
        File file;
        Job(String path) { file = new File(path); jobs.put(path, this); }
        String titleId() { return "same game"; }
        String name() { return titleId(); }
        File dump() { return file; }
        File pack() { return new File(file, "pack"); }
        static Job queued(File file, String json) throws IOException { return jobs.get(file.getPath()); }
        boolean sameRequest(Job j) { return this == j; }
    }
    static class Game {
        String titleId, gameDir, packDir;
        Game(String title, String dir) { titleId = title; gameDir = dir; packDir = dir + "/pack"; }
    }
    static class GameList { static boolean samePath(String a, String b) { return a.equals(b); } }
    static class Tile { Game g; Job workJob; boolean work; Cover st; }
    static class Cover {
        java.util.function.Consumer<Cover> click;
        void setOnClickListener(java.util.function.Consumer<Cover> listener) { click = listener; }
        void performClick() { click.accept(this); }
    }
    Item now;
    Cover main = new Cover();
    void choose(Item i, boolean focus) { now = i; }
    boolean tapUpdates(Item i) { throw new AssertionError("started update"); }
    Cover cover(Item i, float room) {
        Cover c = new Cover();
        %s
        return c;
    }
    %s
    %s
    static class GameSettings { static void openWork(Context a, Game g) { throw new AssertionError(); } }
    static class Item {
        Game g;
        Tile ti = new Tile();
        String id = "chosen";
        Job queued;
        int turn = -1;
        boolean first, ready;
    }
    static class PrepareLine {
        static List<String> paths = new ArrayList<>(List.of("/a", "/b"));
        static List<String> queued(Context c) { return paths; }
        static String active;
        static String active(Context c) { return active; }
    }
    static class PackService {
        static String identifier(Job j) { return j.file.getPath(); }
        static Job queuedJob(Context c, String path) throws IOException { return Job.jobs.get(path); }
        static String ACTION_QUEUE_FIRST = "first", ACTION_CANCEL_QUEUED = "remove", EXTRA_JOB = "job";
        /*uses*/
    }
    static class Log { static void w(String tag, String text, Exception e) {} }
    static class Ondevice {
        static List<String> taps = new ArrayList<>();
        static boolean current(Job j) { return false; }
        static Game jobGame() { return null; }
        Context a;
        Runnable confirmed;
        void confirm(String title, String body, String yes, Runnable action) { confirmed = action; }
        void resumeQueue(Job j) { taps.add("resume"); }
        void refreshQueue() {}
        boolean alive() { return false; }
        static Map<File, Job> gpuQueue = new LinkedHashMap<>();
        static Ondevice panel = new Ondevice();
        String activeSeen;
        %s
        %s
        %s
        %s
    }
    %s
    %s
    static Item waiting(String dump, boolean work) {
        List<String> paths = PrepareLine.paths;
        List<Job> queue = Ondevice.line(paths);
        Item i = new Item();
        Tile ti = i.ti;
        ti.work = work;
        ti.g = i.g = new Game("same game", dump);
        %s
        return i;
    }
    public static void main(String[] args) {
        Check home = new Check();
        Ondevice.panel.a = home.a;
        Job a = new Job("/a"), b = new Job("/b"), c = new Job("/c");
        Game other = new Game(a.titleId(), "/c");
        assert !Ondevice.waits(home.a, other) : "a queued copy blocked deletion of a separate copy";
        assert Ondevice.waits(home.a, new Game(b.titleId(), "/b"));
        PrepareLine.active = "/a";
        assert !Ondevice.waits(home.a, other) : "the active copy blocked a separate copy";
        other.packDir = a.pack().getPath();
        assert Ondevice.waits(home.a, other) : "a shared pack must stay protected";
        PrepareLine.active = null;
        Item item = waiting("/b", false);
        assert item.queued == b && item.first && item.turn == 1;
        assert waiting("/a", false).queued == a && !waiting("/a", false).first;
        assert waiting("/c", false).queued == null;
        assert waiting("/b", true).queued == null;
        home.now = waiting("/a", false);
        Cover row = home.cover(item, 200);
        row.performClick();  // touch on another waiting game
        assert home.now == item && PadFocus.dialog.message.endsWith("/b");
        assert Ondevice.taps.isEmpty();
        PadFocus.dialog = null;
        item.ready = true;  // focused Getting ready cover of a playable update
        row.performClick();
        assert home.now == item && Ondevice.taps.isEmpty();
        PadFocus.Builder dialog = PadFocus.dialog;
        assert dialog.title.equals(b.name()) && dialog.message.equals("waiting  2 / 2\\n\\n/b");
        dialog.positive.click(0,0);
        assert Ondevice.taps.equals(List.of("first/b"));
        Ondevice.taps.clear();
        home.doFirst(item);
        assert Ondevice.taps.equals(List.of("first/b")) : Ondevice.taps;
        dialog.remove.click(0,0);
        assert Ondevice.taps.size() == 1;
        Ondevice.panel.confirmed.run();
        assert Ondevice.taps.equals(List.of("first/b", "remove/b"));
        Ondevice.taps.clear();
        Ondevice.gpuQueue.put(b.file, b);
        Ondevice.gpuQueue.put(c.file, c);
        assert Ondevice.line(PrepareLine.queued(home.a)).equals(List.of(a, b, c));
        Ondevice.panel.activeSeen = c.file.getPath();
        assert Ondevice.line(PrepareLine.queued(home.a)).equals(List.of(a, b)) : "active also appeared in the waiting list";
        Ondevice.panel.activeSeen = null;
        new Job("/b");   // a different request replaced the one on screen
        home.doFirst(item);
        dialog.positive.click(0,0); Ondevice.panel.confirmed.run();
        assert Ondevice.taps.isEmpty();
        item.queued = c;
        home.details(item);
        assert PadFocus.dialog.remove == null && PadFocus.dialog.positive == null;
        item.queued = a;
        home.details(item);
        assert PadFocus.dialog.action.equals("resume");
        PadFocus.dialog.positive.click(0,0);
        assert Ondevice.taps.equals(List.of("resume"));
        PrepareLine.paths.remove("/a");  // the game was promoted since the dialog opened
        PadFocus.dialog.positive.click(0,0);
        assert Ondevice.taps.equals(List.of("resume"));
    }
}
'''.replace('/*uses*/', method((PACK / 'PackService.java').read_text(), 'static boolean uses(')) % (home[home.index('c.setOnClickListener(', home.index('private Cover cover(')):home.index('c.setOnLongClickListener(', home.index('private Cover cover('))],
       next(line for line in home.splitlines() if 'private static boolean inWork(' in line),
       next(line for line in home.splitlines() if 'private static boolean leads(' in line),
       method(panel, 'static boolean waits('), method(panel, 'static List<Job> line(').replace('android.util.Log', 'Log'),
       panel[panel.index('    static int queuedTurn('):panel.index('    private static final class Panel ')].replace('android.util.Log', 'Log').replace('HomeScreen', 'Context'),
       panel[panel.index('        void showQueued('):panel.index('        private void resumeQueue(')],
       method(home, 'private void doFirst('),
       method(home, 'private void details('),
       home[home.index('if (ti.g != null && !ti.work) for'):home.index('i.ready = !waiting(i)')]),
                      PACK / 'PrepareQueue.java', HOME / 'Streams.java')

    def test_daily_limit_keeps_selected_request(self):
        service = (PACK / 'PackService.java').read_text().replace('android.os.Build.VERSION.SDK_INT', 'sdk')
        panel = (PACK / 'Ondevice.java').read_text()
        send = panel.index('boolean joining = PackService.joinsChargingQueue(')
        start = service[service.index('boolean manual = ACTION_START'):service.index('// An absent card')]
        start = start.replace('android.os.ResultReceiver', 'PackService').replace('android.widget.Toast', 'Toast')
        self.run_java('''
class Check {
    static int sdk = 35;
    static class Intent {
        String path, id, action;
        Map<String, Boolean> flags = new HashMap<>();
        Intent(PackService a, Class<?> cls) {}
        Intent setAction(String value) { action = value; return this; }
        Intent setIdentifier(String value) { id = value; return this; }
        Intent putExtra(String key, String value) { path = value; return this; }
        Intent putExtra(String key, boolean value) { flags.put(key, value); return this; }
        boolean getBooleanExtra(String key, boolean fallback) { return flags.getOrDefault(key, fallback); }
        boolean hasExtra(String key) { return flags.containsKey(key); }
        Intent(Job j) { path = j.file.getPath(); id = PackService.identifier(j); }
        String getStringExtra(String key) { return path; }
        String getIdentifier() { return id; }
    }
    static class Nup {
        static java.security.MessageDigest sha256() {
            try { return java.security.MessageDigest.getInstance("SHA-256"); }
            catch (Exception e) { throw new AssertionError(e); }
        }
    }
    static class AppStorage { static boolean away(PackService s, File f) { return false; } }
    static class SystemClock { static long elapsedRealtime() { return 0; } }
    static class Job {
        static Job home;
        static File remembered(PackService s) { return home.file; }
        static Map<String, Job> disk = new HashMap<>();
        final File file;
        final String request;
        String state = "running", reason;
        Job(String path, String request) {
            file = new File(path); this.request = request; disk.put(path, this);
        }
        String state() { return state; } String reason() { return reason; }
        String json() { return request; }
        String titleId() { return "game"; } String buildKey() { return request; }
        long created() { return 1; } int version() { return 2; } int program() { return 0; }
        File dump() { return file; } File pack() { return new File(file, "pack"); }
        boolean automatic() { return false; } boolean stopped() { return false; }
        boolean renewsCode() { return false; } boolean publishedPack() { return false; }
        String name() { return request; }
        void save() throws IOException {} void endedAll() {}
        boolean apkChanged() { return false; } boolean needsPublishedGpuPass(PackService s) { return false; }
        int next() { return 0; } String adopted() { return ""; }
        Job forTurn(boolean ready) { return this; }
        boolean gpu, paused;
        boolean gpuPhase() { return gpu; } boolean gpuUserPaused() { return paused; }
        boolean interruptedGpuPass() { return gpu && !paused && (state.equals("running") || "game".equals(reason)); }
        void pauseGpuByUser() { paused = true; state("paused", "user", null); }
        void resumeGpuByUser() { paused = false; }
        void saveProgress(PackService s, boolean force) throws IOException {}
        void state(String value, String why, String details) { state = value; reason = why; }
        static void rememberCompleted(PackService s, Job j) {}
    }
    static class ChargingPrepare { static void schedule(PackService s) { s.scheduled = true; } }
    static class PrepareLine {
        static final File file = new File("queue");
        static File queueFile(PackService s) { return file; }
        static PrepareQueue.Line queue(PackService s) {
            try { return PrepareQueue.read(file); } catch (IOException e) { throw new AssertionError(e); }
        }
        static String active(PackService s) { String path = queue(s).get(0); return path.isEmpty() ? null : path; }
        static List<String> queued(PackService s) { return PrepareQueue.waiting(queue(s), f -> false); }
        static boolean awaitingCharge(PackService s) { return queue(s).charging; }
    }
    static class PackService {
        static PackService live;
        static final String EXTRA_JOB = "job", ACTION_START = "start", ACTION_GPU_RECHECK = "gpu", ACTION_RESUME_QUEUE = "resume";
        static final String EXTRA_RESUME_REPLY = "resume_reply", EXTRA_RECHECK_REPLY = "reply", EXTRA_AUTOMATIC = "automatic";
        static final String EXTRA_PLAIN_START = "plain_start";
        static final int START_NOT_STICKY = 2;
        static class R { static class string { static int prepare_name_queued; } }
        static class Tx { static String s(int resource, String name) { return name; } }
        static class Toast {
            static int LENGTH_SHORT;
            static Toast makeText(PackService s, String name, int length) { return new Toast(); }
            void show() {}
        }
        int restartWithQueue() { return 1; }
        PackService replyReceiver(Intent intent, String key) { return null; }
        void stopSelf(int id) {}
        static Job visible;
        int promotions, foregroundStarts, resumes;
        static class PrepareResumeActivity {}
        void startActivity(Intent i) { resumes++; }
        boolean refused;
        boolean promote(Job j) { promotions++; if (refused) return false; visible = j; return true; }
        %s
        void startForegroundService(Intent i) { foregroundStarts++; startService(i); }
        void startService(Intent intent) {
            handleStart(intent, 1);
        }
        int handleStart(Intent intent, int startId) {
            String action = intent.action, path = intent.path;
            %s
            throw new AssertionError("unexpected start");
        }
        %s
        %s
        void join(Job j, boolean automatic) {
            PackService a = this;
            %s
        }
        static final int NOTE = 1, STOP_FOREGROUND_DETACH = 2, STOP_FOREGROUND_REMOVE = 3;
        static Job readJob(String path) { return Job.disk.get(path); }
        static Job readJob(List<String> waiting, String path) {
            Job j = readJob(path);
            String saved = PrepareQueue.request(waiting, path);
            return saved == null || j != null && saved.equals(j.request) ? j : null;
        }
        void writeFailed(File file, Exception e) { throw new AssertionError(e); }
        long lastSave;
        boolean shuttingDown, queueFailed;
        PackService main = this;
        void post(Runnable r) { r.run(); }
        Runnable inJob;
        PackService nm = this, worker, recheckReply;
        Job job;
        boolean scheduled;
        String stopReason, writeError;
        void send(int code, Object data) {} void notify(int code, Job j) { visible = j; } Job note(Job j) { return j; }
        void start() {} void save(Job j, boolean force) { assert checkpoint(j, force); }
        void stopForeground(int n) { if (n == STOP_FOREGROUND_REMOVE) visible = null; } void stopSelf() {}
        void stepLog(Job j, String text) {} String readings() { return ""; }
        void clearWriteError() {} void requestStop(String why) { stopReason = why; }
        void prepareWorker(Job j, boolean user, boolean receipt, Object reply) {
            job = j; worker = this; stopReason = null; shuttingDown = false;
        }
        void publish(Job j, boolean force) {} void showWritePause(Job j) { throw new AssertionError(); }
        File getExternalFilesDir(String type) { return new File("."); }
        void settleKept(Job j) {}
        %s
        %s
        %s
        %s
        %s
        %s
        %s
        %s
        %s
        %s
        %s
        %s
        %s
        %s
    }
    public static void main(String[] args) {
        Job a = Job.home = new Job("/a", "copy one"), b = new Job("/b", "copy two");
        PackService s = PackService.live = new PackService();
        s.storeQueue(List.of("/a"), "/b");
        s.prepareWorker(b, false, false, null);
        s.onTimeout(1, 0);
        assert s.scheduled && PrepareLine.awaitingCharge(s);
        b.state("running", null, null);
        s.save(b, true);
        assert b.reason.equals("timeout") : "late worker undid timeout";
        s.storeQueue(PrepareLine.queued(s), "/b");
        s.worker = null; s.finished();
        s = PackService.live = new PackService();
        Job c = new Job("/c", "new game"), d = new Job("/d", "update");
        s.join(b, false);
        assert s.resumes == 1 : "explicit Resume must still open the service activity";
        s.join(c, false);
        Job e = new Job("/e", "earlier timeout");
        e.state("paused", "timeout", null);
        s.join(e, false);
        assert s.resumes == 1 : "a different request cannot resume the held head";
        s.join(c, false);   // repeated tap
        assert PackService.visible == b : "queuing removed the held notification";
        assert s.promotions == 0 && s.foregroundStarts == 0;
        assert PrepareLine.queued(s).equals(List.of("/a", "/c", "/e"));
        Runnable owner = () -> {};
        assert PackService.goOnInJob(owner);
        assert s.job == b : "charging resumed " + s.job.file + " instead of /b";
        s.join(d, true);
        assert s.inJob == owner && PrepareLine.awaitingCharge(s) : "an update took over charging";
        assert s.promotions == 0 && s.foregroundStarts == 0;
        assert PrepareLine.queued(s).equals(List.of("/a", "/c", "/e", "/d"));
        assert !PackService.stopInJob(() -> {}) && s.stopReason == null;
        assert PackService.stopInJob(owner);
        s.worker = null; s.finished();
        b.state("running", null, null);
        assert PackService.goOnInJob(owner) && s.job == b : "interrupted charging job";
        s.pauseSelected(new Intent(a), "/a");
        assert s.stopReason == null && a.state.equals("running");
        s.pauseSelected(new Intent(b), "/b");
        b.state("running", null, null);
        s.save(b, true);
        assert b.reason.equals("user") : "late save undid Pause";
        assert !PackService.stopInJob(owner) : "scheduler stop undid Pause";
        s.onTimeout(1, 0);
        assert b.reason.equals("user");
        s.worker = null; s.finished();
        assert !PackService.goOnInJob(owner) && !PrepareLine.awaitingCharge(s);

        s.storeQueue(List.of("/b"), "/a");
        b.state("pending", null, null);
        assert s.holdForCharge(b, "refused") : "foreground refused at handover";
        assert PrepareLine.active(s).equals("/b") && PrepareLine.queued(s).isEmpty();
        s.finished();
        assert PackService.goOnInJob(owner) && s.job == b;
        s.onTimeout(1, 0);
        s.pauseSelected(new Intent(b), "/b");
        assert b.reason.equals("user") : "Pause just after timeout";
        s.worker = null; s.finished();
        assert !PackService.goOnInJob(owner);

        assert s.holdForCharge(b, "refused");
        s.pauseSelected(new Intent(b), "/b");
        assert b.reason.equals("user") && !PackService.goOnInJob(owner) : "Pause after worker stopped";
        assert s.holdForCharge(b, "refused");
        s.storeQueue(List.of(), "/b", false);
        assert !PackService.goOnInJob(owner) : "foreground already took over";
        for (String wait : List.of("battery", "thermal", "play", "charger", "game")) {
            s.storeQueue(List.of(), "/b", true);
            b.gpu = wait.equals("game");
            b.state("paused", wait, null);
            assert PackService.goOnInJob(owner) && s.job == b : wait;
            assert PackService.stopInJob(owner);
            s.worker = null; s.finished();
        }
        b.pauseGpuByUser();
        assert s.holdForCharge(b, "refused") && PackService.goOnInJob(owner) : "a requested GPU resume was refused";
        s.pauseSelected(new Intent(b), "/b");
        s.worker = null; s.finished();
        assert !PackService.goOnInJob(owner);
        b.gpu = false; b.resumeGpuByUser();
        for (String end : List.of("done", "failed")) {
            s.storeQueue(List.of(), "/b", false);
            s.prepareWorker(b, false, false, null);
            b.state(end, null, null);
            s.scheduled = false;
            s.onTimeout(1, 0);
            assert b.state().equals(end) && !s.scheduled : end;
            s.worker = null; s.finished();
        }
        for (String state : List.of("done", "failed", "user", "storage")) {
            s.storeQueue(List.of(), "/b", true);
            b.state(List.of("user", "storage").contains(state) ? "paused" : state, state, null);
            assert !PackService.goOnInJob(owner) && !PrepareLine.awaitingCharge(s) : state;
        }
        s.storeQueue(List.of(), "/b", true);
        Job newer = new Job("/b", "different request");
        assert !PackService.goOnInJob(owner) : "a replacement checkpoint inherited a charging job";
        s.prepareWorker(newer, false, false, null);
        s.pauseSelected(new Intent(b), "/b");
        assert s.stopReason == null && newer.state.equals("running") : "stale notification";
        newer.gpu = true;
        s.pauseSelected(new Intent(newer), "/b");
        assert newer.paused && newer.reason.equals("user");

        s = PackService.live = new PackService();
        c.state("pending", null, null);
        s.storeQueue(List.of(), "/a", false);
        s.prepareWorker(a, false, false, null);
        s.join(c, false);
        assert s.foregroundStarts == 1 && s.promotions == 1 && PackService.visible == a;
        assert PrepareLine.queued(s).equals(List.of("/c"));

        List<String> failures = new ArrayList<>();
        for (String state : List.of("done", "failed")) for (String event : List.of("death", "limit", "unplug", "normal")) {
            s = PackService.live = new PackService();
            s.storeQueue(List.of("/c", "/d"), "/a", !event.equals("limit"));
            a.state("running", null, null);
            if (event.equals("limit")) s.prepareWorker(a, false, false, null);
            else if (!event.equals("death")) assert PackService.goOnInJob(owner);
            a.state(state, null, null);
            if (event.equals("limit")) s.onTimeout(1, 0);
            if (event.equals("unplug")) s.scheduled = PackService.stopInJob(owner);
            if (!event.equals("death")) { s.worker = null; s.finished(); }
            if (!event.equals("normal")) {
                if (!event.equals("death") && !s.scheduled) failures.add(event + " unscheduled " + state);
                s = PackService.live = new PackService();
                PackService.goOnInJob(owner);
            }
            if (s.job != c || s.inJob != owner || !PrepareLine.queued(s).equals(List.of("/d"))
                    || !state.equals(a.state())) failures.add(event + " stranded " + state);
        }
        s = PackService.live = new PackService();
        s.storeQueue(List.of("/c"), "/a", true);
        a.state("paused", "timeout", null);
        PackService.visible = a;
        s.startForegroundService(new Intent(d).setAction(PackService.ACTION_START).setIdentifier("stale"));
        if (PackService.visible != a) failures.add("stale action removed held notification");
        s.pauseSelected(new Intent(a), "/a");
        assert "user".equals(a.reason()) && !PackService.goOnInJob(owner);
        assert PrepareLine.queued(s).equals(List.of("/c"));
        s.refused = true; PackService.visible = null;
        if (s.startForeground(a) || PackService.visible != a || !s.scheduled) failures.add("refused start lost notification");
        sdk = 34;
        s = PackService.live = new PackService();
        s.storeQueue(List.of("/c"), "/a", false);
        a.state("paused", "charger", null);
        s.refused = true;
        assert !s.startForeground(a);
        if (!PackService.recoverable(a, true)) failures.add("older system lost automatic wait");
        a.state("running", null, null);
        s.pauseSelected(new Intent(a), "/a");
        if (!"user".equals(a.reason())) failures.add("older system dropped Pause");
        assert failures.isEmpty() : failures;
    }
}
''' % (method(service, 'private boolean startForeground('), start, method(service, 'private int ignoreStart(').replace('android.os.ResultReceiver', 'PackService'),
       method(service, 'static boolean joinsChargingQueue(').replace('Context c', 'PackService c'),
       panel[send:panel.index('scheduleTick();', send)].replace('android.os.Build.VERSION.SDK_INT', '35'),
       method(service, 'private boolean startNext('),
       service[service.index('    private boolean storeQueue('):service.index('    private static Job readJob(')],
       method(service, 'static String identifier('), method(service, 'private static boolean matches('),
       method(service, 'private void pauseSelected('), method(service, 'private boolean checkpoint('),
       method(service, 'private static boolean recoverable('), method(service, 'private static boolean canCharge('),
       method(service, 'private boolean holdForCharge('), method(service, 'public void onTimeout('), method(service, 'static boolean goOnInJob('),
       method(service, 'static boolean stopInJob('), method(service, 'private void leaveJob('),
       method(service, 'private void finished()')), PACK / 'PackPolicy.java', PACK / 'PrepareQueue.java', HOME / 'Streams.java')

    def test_stopped_charging_bindings_do_not_control_the_next_run(self):
        charging = (PACK / 'ChargingPrepare.java').read_text()
        self.run_java('''
class Check {
    interface ServiceConnection {
        void onServiceConnected(ComponentName name, IBinder binder);
        void onServiceDisconnected(ComponentName name);
    }
    interface ComponentName {} interface IBinder {}
    record JobParameters(int getJobId) {}
    static class Intent { Intent(Context app, Class<?> service) {} }
    static class Context {
        Set<ServiceConnection> bindings = new HashSet<>();
        boolean bindService(Intent i, ServiceConnection run, int flags) { return bindings.add(run); }
        void unbindService(ServiceConnection run) { assert bindings.remove(run); }
    }
    static class PrepareLine {
        static boolean pending = true;
        static boolean awaitingCharge(Context app) { return pending; }
    }
    static class PackService {
        static Runnable owner;
        static boolean goOnInJob(Runnable run) { if (!PrepareLine.pending) return false; owner = run; return true; }
        static boolean stopInJob(Runnable run) { assert owner == run; return true; }
    }
    static final int BIND_AUTO_CREATE = 1;
    Context app = new Context();
    Context getApplicationContext() { return app; }
    int rescheduled, finished;
    void schedule(Context app, int id) { rescheduled++; }
    void jobFinished(JobParameters p, boolean retry) { finished++; assert !retry; }
    Run current;
    %s
    public static void main(String[] args) {
        Check c = new Check();
        JobParameters one = new JobParameters(1), two = new JobParameters(2);
        assert c.onStartJob(one);
        Run delayed = c.current;
        c.onStopJob(one);
        assert c.app.bindings.isEmpty() && c.rescheduled == 1;
        assert c.onStartJob(two);
        delayed.onServiceConnected(null, null);
        assert PackService.owner == null;
        Run old = c.current;
        old.onServiceConnected(null, null);
        assert PackService.owner == old;
        c.onStopJob(two);
        assert c.rescheduled == 2 && c.onStartJob(one);
        Run next = c.current;
        old.run();
        assert c.current == next && c.app.bindings.equals(Set.of(next)) && c.finished == 0;
        next.onServiceConnected(null, null);
        next.run();
        assert c.finished == 1 && c.app.bindings.isEmpty();
        PrepareLine.pending = false;
        assert c.onStartJob(two);
        c.current.onServiceConnected(null, null);
        assert c.finished == 2 && c.app.bindings.isEmpty();
    }
}
''' % charging[charging.index('    @Override public boolean onStartJob('):charging.rindex('}')].replace('@Override public boolean', 'public boolean'))

    def test_delete_confirmation_checks_the_retry_again(self):
        panel = (PACK / 'Ondevice.java').read_text()
        confirm = panel.index('if (!current(j) || alive() || !idle(j)')
        worker = panel.index('if (!idle(j))', confirm)
        self.run_java('''
class Check {
    static class Job {
        File file = new File("/b");
        long changed;
        String state = "failed";
        static File remembered;
        static Job disk;
        static File remembered(Check a) { return remembered; }
        static void remember(Check a, File f) { remembered = f; }
        static Job read(File f) throws IOException { if (disk == null) throw new IOException(); return disk; }
        int request;
        boolean sameRequest(Job j) { return request == j.request && file.equals(j.file); }
        String state() { return state; } String reason() { return ""; }
        long updated() { return changed; }
    }
    static class PrepareLine {
        static String active;
        static List<String> paths = new ArrayList<>();
        static String active(Check a) { return active; }
        static List<String> queued(Check a) { return paths; }
    }
    static class Tx { static int s(int id) { return id; } }
    static class R { static class string { static int prepare_pause_first_to_forget_or; } }
    Check a = this, h = this, wait = this;
    Job job = new Job();
    int refused, deleted;
    boolean busy;
    boolean alive() { return busy; }
    boolean current(Job j) { return job != null && job.sameRequest(j); }
    void post(Runnable work) { work.run(); }
    void error(int id) { refused++; }
    void dismiss() {} void show() {}
    File ownPack(Job j) { return null; }
    %s
    void confirm(Job j, Runnable beforeWorker) {
        File pk = null;
        %s
        beforeWorker.run();
        %s
        deleted++;
        clearCard(j);
    }
    public static void main(String[] args) {
        Check c = new Check();
        Job selected = c.job;
        Job.remembered = selected.file;
        Job.disk = new Job();
        c.busy = true;
        c.confirm(selected, () -> {});
        c.busy = false;
        PrepareLine.paths.add("/b");
        c.confirm(selected, () -> {});
        PrepareLine.paths.clear();
        c.confirm(selected, () -> PrepareLine.active = "/b");
        PrepareLine.active = null;
        c.confirm(selected, () -> Job.disk.state = "running");
        Job.disk.state = "failed";
        Job.disk.changed++;
        c.confirm(selected, () -> {});
        Job.disk = new Job(); Job.disk.request++;
        c.confirm(selected, () -> {});
        c.job = Job.disk;
        c.clearCard(selected);
        assert c.job != null && Job.remembered != null;
        c.job = selected;
        Job.disk = null;
        c.confirm(selected, () -> {});
        assert c.refused == 7 && c.deleted == 0 && c.job == selected;
        Job.disk = new Job();
        PrepareLine.paths.add("/a");
        c.confirm(selected, () -> {});
        assert c.deleted == 1 && c.job == null && Job.remembered == null;
    }
}
''' % (panel[panel.index('private boolean idle(Job'):panel.index('void forget(Job')],
       panel[confirm:panel.index('android.app.AlertDialog wait', confirm)],
       panel[worker:panel.index('for (File g : gone)', worker)]))

    def test_repeated_resume_and_pause(self):
        panel = (PACK / 'Ondevice.java').read_text()
        self.run_java('''
class Check {
    static class Job {
        String state = "paused", reason = "user";
        String state() { return state; }
        String reason() { return reason; }
        String titleId() { return ""; } String name() { return ""; }
        File dump() { return new File("/dump"); }
        boolean sameRequest(Job j) { return this == j; }
    }
    static class Profile { static String missing(String id, String name) { return null; } }
    static class SystemClock { static long now; static long elapsedRealtime() { return now; } }
    boolean alive() { return job.state.equals("running"); }
    boolean needAccess(File f) { return false; }
    void error(String s) { throw new AssertionError(); }
    Job job = new Job();
    Check a = this;
    int starts, pauses;
    void startService(Job j) { starts++; }
    void pauseJob(String from) { pauses++; }
    %s
    public static void main(String[] args) {
        Check p = new Check();
        p.goOrPause(); SystemClock.now += 80; p.goOrPause();
        assert p.starts == 1 : "a repeated tap started the job twice";
        p.job.state = "running"; p.goOrPause();
        assert p.pauses == 0 : "a repeated tap undid Resume";
        SystemClock.now += 1000; p.goOrPause(); p.goOrPause();
        assert p.pauses == 1;
        p.job = new Job(); p.goOrPause();
        assert p.starts == 2 : "the second game must still respond";
    }
}
''' % panel[panel.index('        private Job tapped;'):panel.index('        void play() {', panel.index('        void goOrPause()'))])

    def test_resume_after_storage_wait_keeps_its_place(self):
        service = (PACK / 'PackService.java').read_text()
        start = service.index('        File resuming =')
        self.run_java('''
class Check {
    static class Job {
        static File remembered(Check c) { return new File("/a"); }
        String reason = "storage", state = "paused";
        String reason() { return reason; }
        String state() { return state; }
    }
    Job job = new Job();
    Job readJob(String path) { return job; }
    boolean reply;
    boolean hasExtra(String k) { return reply; }
    String EXTRA_RESUME_REPLY = "reply";
    String remembered;
    Object worker;
    List<String> waiting = List.of("/b", "/c");
    boolean waits(String path) {
        Check intent = this;
        boolean manual = true;
        %s
            return true;
        }
        return false;
    }
    public static void main(String[] args) {
        Check p = new Check();
        assert !p.waits("/a") : "Resume after storage sent the stopped game to the back";
        assert p.waits("/d");
        p.worker = new Object();
        assert p.waits("/a");
        p.worker = null;
        p.job.reason = "user";
        assert !p.waits("/a") && p.waits("/d") : "Resume queued the paused request at the back";
        p.job.reason = "timeout"; p.reply = true;
        assert !p.waits("/a") && p.waits("/d");
        p.reply = false; p.job.state = "done";
        assert p.waits("/a");
        p.remembered = "/a";
        assert !p.waits("/a") && p.waits("/d");
    }
}
''' % service[start:service.index('            if ((worker == null', start)], PACK / 'PackPolicy.java')

    def test_controller_uses_visible_row_once(self):
        home = (HOME / 'GroupsHome.java').read_text()
        self.run_java('''
class Check {
    record KeyEvent(int code, int repeat) {
        static final int KEYCODE_DPAD_LEFT=1, KEYCODE_DPAD_RIGHT=2, KEYCODE_DPAD_UP=3, KEYCODE_DPAD_DOWN=4,
            KEYCODE_BUTTON_A=96, KEYCODE_BUTTON_X=5, KEYCODE_BUTTON_Y=6, KEYCODE_BUTTON_START=7, KEYCODE_BUTTON_SELECT=8, ACTION_DOWN=0;
        int getKeyCode() { return code; } int getAction() { return ACTION_DOWN; } int getRepeatCount() { return repeat; }
    }
    static class Item { boolean ready=true, first; int turn=-1; String id="a"; }
    Item now = new Item();
    int taps, HOLD_MS, VISIBLE=0, visibility=VISIBLE;
    Check a=this, main=this, s=this, more=this, settings=this;
    boolean held, rtl;
    Runnable hold;
    Map<String, Check> touch = Map.of("a", this);
    int getVisibility() { return visibility; }
    boolean hasFocus() { return true; }
    void focus(String target) {} void sideways(int by) {} void vertical(int by) {} void addGame() {}
    void postDelayed(Runnable r, int t) {} void removeCallbacks(Runnable r) {}
    void performClick() { throw new AssertionError("Play instead of the update"); }
    void work(Item i) { taps++; }
    void doFirst(Item i) { taps++; }
    %s
    public static void main(String[] args) {
        Check p = new Check();
        KeyEvent y = new KeyEvent(KeyEvent.KEYCODE_BUTTON_Y, 0);
        assert p.key(y) : "no controller action for the playable game's update";
        assert p.key(new KeyEvent(y.code(), 1));
        assert p.taps == 1;
        p.visibility = 8;
        p.now.first = true;
        assert !p.key(y);
        p.now.ready = false; p.now.turn = 2; p.now.first = true;
        assert !p.key(new KeyEvent(KeyEvent.KEYCODE_BUTTON_A, 0)) : "intercepted the focused cover click";
        assert p.key(y) && p.taps == 2;
        p.now.first = false;
        assert !p.key(y) && p.taps == 2;
    }
}
''' % method(home, 'boolean key('))
