package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.GameMeta;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.PrepareLine;
import dev.nxnative.android.library.Users;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.HintBar;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Skin;
import dev.nxnative.android.ui.Sky;
import dev.nxnative.android.ui.Slab;
import dev.nxnative.android.ui.Slant;
import dev.nxnative.android.ui.Tabs;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.updates.Updater;

import android.annotation.SuppressLint;
import android.graphics.Insets;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.LayerDrawable;
import android.text.Editable;
import android.text.TextUtils;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.text.Collator;
import java.text.NumberFormat;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * Home sorted into groups by itself: what was played last, what is new, what is getting ready, and everything. The groups' names are across the top, the covers of the open
 * one below them, and the chosen game has the large picture with its state and buttons; the whole screen takes its colours. The games' own tiles ({@link MainActivity#gameCard}) stay in the page, out of sight: they do the checks and hold the state.
 */
@SuppressLint("ViewConstructor")
public final class GroupsHome extends FrameLayout {
    private static final long HOLD_MS = 500, REGROUP_MS = 120;
    private static final float HERO = 340, SHELF_TOP = 52, SHELF_SIDE = 16, GAP = 12, TILE = 112, PHONE_TILE = 180, PHONE_TABS = 60, PHONE_SHELF = 110, DOCK = 184, CARD = 124, ROW_STEP = 80, CHARGING = 44;
    private static final int NAME = 0, MOST_PLAYED = 1, LAST_PLAYED = 2, NEWEST = 3;

    /** What the player looked at last; Home is built anew after every change */
    private static String openKey, chosen, coming, spot = "cover";
    private static int order = LAST_PLAYED;
    private static boolean ordered;   // Your games keeps the library order until the player chooses one
    /** Whether a game still has to be prepared, as last found: a new Home knows it before its checks are done */
    private static final Map<String, Boolean> PREP = new HashMap<>();
    private static final Map<String, String> LAST = new HashMap<>();
    /** What each game's check said last: a new Home looks as the one before it */
    private static final Map<String, String> SAID = new HashMap<>();
    /** Whether Play asks first because not everything is built (StartGame.buildsFirst) */
    private static final Map<String, Boolean> ASKS = new HashMap<>();
    private Set<String> updates = Set.of();   // the games that can be played and are listed as getting ready too
    private GameGrid.TileInfo checking;

    /** One game in one group */
    static final class Item {
        final TextView tile;   // holds its picture
        final GameGrid.TileInfo ti;
        final Game g;
        final String name, id;
        String suffix = "";   // only on Getting ready, when the name alone is ambiguous
        boolean ready = true;
        int turn = -1;   // its place among those that wait
        Job queued;   // the request this row was drawn for, also for files with no game card yet
        boolean first;   // it can be done first
        Cover cover;

        Item(TextView tile, GameGrid.TileInfo ti, String name, String id) {
            this.tile = tile;
            this.ti = ti;
            this.g = ti == null ? null : ti.g;
            this.name = name;
            this.id = id;
        }

        boolean ready() { return ready; }
        String displayName() { return name + suffix; }

        /** The game's picture once it is read, or null */
        Drawable picture() {
            Drawable d = tile == null ? null : tile.getBackground();
            return d instanceof Ui.CoverDrawable || d instanceof LayerDrawable ? d : null;
        }

        Item copy() {
            Item i = new Item(tile, ti, name, id);
            i.ready = ready;
            i.turn = turn;
            i.queued = queued;
            i.first = first;
            return i;
        }
    }

    private static final class Group {
        final String key, name;
        final List<Item> items;

        Group(String key, int name, List<Item> items) {
            this.key = key;
            this.name = Tx.s(name);
            this.items = items;
        }
    }

    private final MainActivity a;
    private final FrameLayout holder;
    private final List<View> tiles = new ArrayList<>();
    private final Sky sky;
    private final Runnable regroup = () -> arrange();
    private List<Group> groups = new ArrayList<>();
    private Slab s;
    private Insets edge = Insets.NONE;
    private float wide, high;   // this view in design units
    private String made = "";
    private boolean ready, pad;
    private int open;
    private Tabs tabs;
    private Shelf shelf;
    private View charging;   // over the games that get ready, which scroll under it; null in every other group
    public Slant hero;   // the chosen game's large picture
    private Shelf.Card card;
    private final Map<String, Slab.Btn> touch = new HashMap<>();   // the button on each row of those that wait
    private Item now;
    private TextView title, line;
    private Slab.Btn main, more, sort, add, settings, users, tileBtn;

    public GroupsHome(MainActivity a) {
        super(a);
        this.a = a;
        setClipChildren(false);
        holder = new FrameLayout(a);
        holder.setVisibility(GONE);
        addView(holder);
        sky = new Sky(a, false);
        addView(sky, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        Look.on(this);
    }

    /** Keeps a view of Home that is not shown here attached, so that its owner can go on using it */
    public void keep(View v) {
        if (v.getParent() instanceof ViewGroup p) p.removeView(v);
        holder.addView(v);
    }

    public void add(View tile) {
        GameGrid.TileInfo ti = (GameGrid.TileInfo) tile.getTag();
        tiles.add(tile);
        keep(tile);
        ti.changed = () -> changed(ti);
        ti.st.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence t, int start, int count, int after) { }
            @Override public void onTextChanged(CharSequence t, int start, int before, int count) { }
            @Override public void afterTextChanged(Editable t) { changed(ti); }
        });
    }

    /** The line of games changed: their order, and what each says */
    public void lineChanged() {
        if (!ready) return;
        made = "";
        post(regroup);
    }

    /** All tiles are in */
    public void done(String keepSelected) {
        ready = true;
        if (keepSelected != null) chosen = keepSelected;
        arrange();
    }

    public void regroupSoon() {
        removeCallbacks(regroup);
        postDelayed(regroup, REGROUP_MS);
    }

    private void changed(GameGrid.TileInfo ti) {
        if (!ready || now == null) return;
        if (ti.g != null && ti.prep != null && (!ti.prep.equals(PREP.put(ti.g.orderId(), ti.prep)) || ti == checking)) {
            if (ti == checking) checking = null;
            regroupSoon();
        }
        else if (ti.g != null && updating(ti, -1) && !updates.contains(ti.g.orderId())) regroupSoon();   // (one that ended: Home is built anew)
        if (shelf != null) for (View v : shelf.cells) if (v instanceof Cover c && c.item.ti == ti) { say(c.item); c.invalidate(); }
        card();
        if (now.ti != ti) return;
        foot();
        picture(true);
    }

    @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
        super.onSizeChanged(w, h, ow, oh);
        post(regroup);
    }

    @Override public WindowInsets onApplyWindowInsets(WindowInsets in) {
        post(regroup);
        return super.onApplyWindowInsets(in);
    }

    @Override protected void onDetachedFromWindow() {
        removeCallbacks(regroup);
        removeCallbacks(hold);
        super.onDetachedFromWindow();
    }

    // ---- What is in which group ----

    /** Sorts the games anew, and builds the screen only when something moved */
    private void arrange() {
        View from = getWidth() > 0 || !(getParent() instanceof View) ? this : (View) getParent();
        int w = from.getWidth(), h = from.getHeight();
        if (!ready || w == 0 || h == 0) return;
        measure(from, w, h);
        List<Group> next = sorted();
        StringBuilder sig = new StringBuilder().append(w).append('x').append(h).append(edge).append(pad);
        for (Group g : next) {
            sig.append('|').append(g.key);
            for (Item i : g.items) sig.append(',').append(i.id).append(i.ready);
        }
        if (sig.toString().equals(made)) return;
        made = sig.toString();
        groups = next;
        build();
    }

    private void measure(View from, int w, int h) {
        s = new Slab(a, w, h);
        wide = w / s.unit;
        high = h / s.unit;
        pad = HintBar.hasPad(a);
        WindowInsets in = a.getWindow().getDecorView().getRootWindowInsets();
        Insets all = in == null ? Insets.NONE : in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        int[] at = new int[2];
        from.getLocationInWindow(at);
        edge = Insets.of(all.left, Math.max(0, all.top - at[1]), all.right, all.bottom);   // the file access card above already stands clear of the top
    }

    private List<Group> sorted() {
        List<String> paths = PrepareLine.queued(a);
        List<Job> queue = Ondevice.line(paths);
        List<Item> all = new ArrayList<>(), recent = new ArrayList<>(), fresh = new ArrayList<>(), waiting = new ArrayList<>();
        Set<String> updated = new HashSet<>();
        for (View tile : tiles) {
            GameGrid.TileInfo ti = (GameGrid.TileInfo) tile.getTag();
            Item i = new Item((TextView) ((ViewGroup) tile).getChildAt(0), ti, ti.name, ti.id == null ? HomeWork.ADDING : ti.id);
            if (ti.g != null && !ti.work) for (int n = 0; n < queue.size(); n++) {
                Job j = queue.get(n);
                if (!ti.g.titleId.equals(j.titleId()) || !GameList.samePath(ti.g.gameDir, j.dump().getPath())) continue;
                i.queued = j;
                i.turn = n;
                i.first = n > 0 && paths.contains(j.file.getPath());
                break;
            }
            i.ready = !waiting(i);
            if (ti.g != null) all.add(i);
            if (!i.ready) waiting.add(i);
            else (playedMs(i) > 0 ? recent : fresh).add(i);
            if (i.ready && updating(ti, i.turn)) { waiting.add(i.copy()); updated.add(ti.g.orderId()); }   // an update: the game keeps its place and is on the page of the work as well
        }
        updates = updated;
        Set<String> cards = new HashSet<>();
        for (Item i : all) cards.add(i.g.orderId());
        PREP.keySet().retainAll(cards);   // a game that is removed and added again has nothing to play yet
        ASKS.keySet().retainAll(cards);
        for (int n = 0; n < queue.size(); n++) {   // queued, and not in the list yet
            Job job = queue.get(n);
            boolean listed = false;
            for (Item i : all) listed |= i.turn == n;
            if (listed) continue;
            TextView file = waiting(job);
            Item i = new Item(file, null, file.getText().toString(), HomeWork.QUEUE + key(job));
            i.queued = job;
            i.ready = false;
            i.turn = n;
            i.first = n > 0 && paths.contains(job.file.getPath());
            waiting.add(i);
        }
        waiting.sort(Comparator.comparingInt((Item i) -> i.ti != null && i.ti.work ? -1 : i.turn < 0 ? Integer.MAX_VALUE : i.turn));
        recent.sort(Comparator.comparingLong((Item i) -> i.g.used).reversed());
        int most = waiting.stream().anyMatch(i -> inWork(i)) ? recentFit() : HomeWork.RECENT_MAX;
        if (recent.size() > most) recent = recent.subList(0, most);
        Collator words = Collator.getInstance(getResources().getConfiguration().getLocales().get(0));
        Comparator<Item> name = (x, y) -> words.compare(x.name, y.name);
        List<Item> every = new ArrayList<>();
        for (Item i : all) every.add(i.copy());
        every.sort(by(name));
        List<Item> yours = new ArrayList<>();
        for (Item i : ordered ? every : all) yours.add(i.copy());
        for (Item i : waiting) if (i.g == null) yours.add(i.copy());   // files still being added have no game to sort by
        distinguish(waiting);
        List<Group> out = new ArrayList<>();
        for (String page : HomeWork.pages(all.size(), yours.size(), recent.size(), fresh.size(), waiting.size())) out.add(switch (page) {
            case HomeWork.YOURS -> new Group(page, R.string.groups_yours, yours);
            case HomeWork.RECENT -> new Group(page, R.string.groups_recent, recent);
            case HomeWork.NEW -> new Group(page, R.string.groups_new, fresh);
            case HomeWork.READY -> new Group(page, R.string.groups_ready, waiting);
            default -> new Group(page, R.string.groups_all, every);
        });
        return out;
    }

    /** Keep the name and the order. Distinguish editions, then title IDs, then copies of the same game. */
    private static void distinguish(List<Item> waiting) {
        Map<String, List<Item>> names = new HashMap<>();
        for (Item i : waiting) names.computeIfAbsent(i.name.replace('\n', ' ').trim(), k -> new ArrayList<>()).add(i);
        for (List<Item> same : names.values()) {
            if (same.size() < 2) continue;
            Map<String, List<Item>> ids = new HashMap<>();
            for (Item i : same) {
                Job job = i.queued != null ? i.queued : i.ti != null ? i.ti.workJob : null;
                String id = job != null ? job.titleId() : i.g != null ? i.g.titleId : "";
                ids.computeIfAbsent(id, k -> new ArrayList<>()).add(i);
            }
            if (ids.containsKey("")) { ids.clear(); ids.put("", same); }   // a new job may still be identifying its game
            boolean editions = ids.size() == 2 && ids.keySet().stream().anyMatch(id -> id.startsWith("01"))
                    && ids.keySet().stream().anyMatch(id -> id.startsWith("04"));
            for (String id : ids.keySet()) {
                String label = "";
                if (editions) label = Tx.s(id.startsWith("04") ? R.string.groups_switch_2 : R.string.groups_switch);
                else if (ids.size() > 1) {
                    int from = Math.max(0, id.length() - 4);
                    for (String other : ids.keySet()) if (!id.equals(other))
                        while (from > 0 && other.endsWith(id.substring(from))) from--;
                    label = id.substring(from);
                }
                List<Item> copies = ids.get(id);
                copies.sort(Comparator.comparing(i -> i.id));   // changing queue order must not renumber copies
                for (int n = 0; n < copies.size(); n++) {
                    String number = copies.size() > 1 ? "#" + (n + 1) : "";
                    copies.get(n).suffix = " · " + (label + " " + number).trim();
                }
            }
        }
    }

    private final Map<String, TextView> files = new HashMap<>();

    private static String key(Job j) { return j.file.getPath() + "@" + j.created(); }

    /** The picture and the name of a game that waits and has no card yet, from its own file: both are there before its turn comes. Read once, off the main thread */
    private TextView waiting(Job job) {
        TextView known = files.get(key(job));
        if (known != null) return known;
        TextView t = new TextView(a);
        files.put(key(job), t);
        t.setText(job.name());
        Game g = new Game(job.titleId(), job.name(), job.dump().getPath(), job.pack().getPath());
        boolean own = Covers.show(t, g);
        GameMeta.loadControl(job.dump(), Edition.control(a, g), own ? null : g.titleId, g.unnamed() ? g.titleId : null, m -> {
            if (m.icon != null && !own) Ui.tileIcon(t, m.icon);
            if (g.unnamed() && m.title != null) t.setText(m.title);
            lineChanged();
        });
        return t;
    }

    private Comparator<Item> by(Comparator<Item> name) {
        return switch (order) {
            case MOST_PLAYED -> Comparator.comparingLong((Item i) -> playedMs(i)).reversed().thenComparing(name);
            case LAST_PLAYED -> Comparator.comparingLong((Item i) -> i.g.used).reversed().thenComparing(name);
            case NEWEST -> {
                Map<String, Long> since = new HashMap<>();   // read once: a file's date must not change while they are being sorted
                yield Comparator.comparingLong((Item i) -> since.computeIfAbsent(i.id, x -> new File(i.g.gameDir).lastModified())).reversed().thenComparing(name);
            }
            default -> name;
        };
    }

    private long playedMs(Item i) { return Prefs.playedMs(a, i.g.titleId) + i.ti.editionMs; }

    /** Whether a game that can be played gets an update: it runs, is paused, failed, or waits */
    private boolean updating(GameGrid.TileInfo ti, int turn) {
        // The worker may move on before a playable game's new card finds its paused update.
        // Keep the selected row through that check unless the player leaves the page.
        if (ti.prep == null && !ti.work && turn < 0 && HomeWork.READY.equals(openKey) && ti.id != null && ti.id.equals(chosen)) {
            checking = ti;
            return true;
        }
        return HomeWork.lists(true, ti.work && Ondevice.tileState() != Ondevice.TILE_DONE, turn, a.gameChecks.updating(ti.st));
    }

    /** A game that has to be prepared before it can be played. One that only gets an update stays where it is, and is listed as getting ready besides (updating). */
    private static boolean waiting(Item i) {
        if (i.g == null) return true;
        if (i.ti.prep != null) PREP.put(i.g.orderId(), i.ti.prep);
        Boolean known = PREP.get(i.g.orderId());
        return known != null ? known : i.ti.work || i.turn >= 0;
    }

    // ---- The screen ----

    private void build() {
        boolean focused = hasFocus();
        String back = spot;
        while (getChildCount() > 2) removeViewAt(getChildCount() - 1);
        shelf = null;
        charging = null;
        card = null;
        tileBtn = null;
        now = null;
        tabs = null;
        hero = null;
        boolean none = groups.isEmpty();
        buildInfo(none);
        if (!none) buildTabs();
        buildTop(none);
        if (none) { main.setFocusedByDefault(true); foot(); Look.set(Look.OWN, false); }
        else fill(open, item(groups.get(open), chosen), 0);
        View chip = a.dock.buildKindChip();
        if (chip != null) {
            LayoutParams lp = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, (s.wide ? Gravity.BOTTOM : Gravity.TOP) | Gravity.START);
            lp.setMargins(s.px(s.wide ? 16 : 150) + edge.left, s.px(20) + edge.top, s.px(16) + edge.right, s.px(12) + edge.bottom);
            addView(chip, lp);
        }
        if (focused || !isInTouchMode() && a.getCurrentFocus() == null) focus(back);
    }

    /** The player added this game: once it is on "Getting ready", Home opens there with it chosen, unless the player goes to a page before that */
    public static void coming(String titleId) { coming = titleId; }

    /** Resolve once for both the tab and its contents, since this can consume a pending Add or Update. */
    private int home() {
        List<String> pages = new ArrayList<>(), ids = new ArrayList<>();
        for (Group g : groups) pages.add(g.key);
        int work = pages.indexOf(HomeWork.READY);
        if (coming != null && work >= 0) {
            List<Item> items = groups.get(work).items;
            for (Item i : items) ids.add(i.g != null ? i.g.titleId : i.queued != null ? HomeWork.QUEUE + i.queued.titleId() : i.id);
            int at = HomeWork.comes(ids, coming);
            if (at >= 0) {
                chosen = items.get(at).id;
                if (!chosen.equals(HomeWork.ADDING)) coming = null;
                return work;
            }
        }
        return HomeWork.opens(pages, openKey, i -> item(groups.get(i), chosen) != null);
    }

    private static Item item(Group g, String id) {
        for (Item i : g.items) if (i.id.equals(id)) return i;
        return null;
    }

    private Item last(int group) {
        Item i = item(groups.get(group), LAST.get(groups.get(group).key));
        return i != null ? i : groups.get(group).items.get(0);
    }

    private void buildTabs() {
        List<String> names = new ArrayList<>(), counts = new ArrayList<>();
        for (Group g : groups) { names.add(g.name); counts.add(NumberFormat.getInstance().format(g.items.size())); }
        open = home();
        tabs = new Tabs(s, names, counts, 12, open, which -> { if (which != open) go(which, last(which), false); });
        for (int i = 0; i < groups.size(); i++) track(tabs.at(i), "tab");
        float x = s.wide ? 48 + edge.left / s.unit : 8, y = (s.wide ? 2 : PHONE_TABS) + edge.top / s.unit;
        tabs.put(this, x, y, s.wide ? shelfWidth() - 8 : wide - 16);
    }

    /** A phone's lower part, taller for large letters */
    private float dock() { return DOCK * (1 + .6f * Math.max(0, s.text - 1)); }

    private float shelfWidth() { return s.wide ? wide - HERO - 7 - (edge.left + edge.right) / s.unit : wide; }

    /** Opens a group with one of its games chosen */
    private void go(int which, Item item, boolean focus) {
        coming = null;
        int from = Integer.signum(which - open);
        open = which;
        tabs.open(which, true);
        fill(which, item, from);
        if (focus) shelf.post(() -> focus("cover"));
    }

    private void fill(int which, Item first, int from) {
        Group g = groups.get(which);
        openKey = g.key;
        if (shelf != null) removeView(shelf);
        if (charging != null) removeView(charging);
        charging = null;
        touch.clear();
        card = null;
        tileBtn = null;
        float side = SHELF_SIDE, top = shelfTop(), room = room();
        if (g.key.equals("ready")) {
            float tall = CHARGING * s.text;
            charging = GroupsWork.charging(s);
            track(charging, "charging");
            s.put(this, charging, side + edge.left / s.unit, top + Shelf.TOP, room - (s.wide ? 18 : 0), tall);
            top += Shelf.TOP + tall + 2;
        }
        shelf = new Shelf(s, side, 0, 12 + (s.wide ? edge.bottom / s.unit : 0));
        s.put(this, shelf, edge.left / s.unit, top, shelfWidth(), shelfHigh(top));
        if (g.key.equals("ready")) rows(g, room - (s.wide ? 18 : 0)); else covers(g, room);
        for (View v : new View[] {hero, shelf}) { removeView(v); addView(v, 2); }   // the shelf, the picture over it, everything else over both
        for (Item i : g.items) say(i);
        choose(first != null ? first : g.items.get(0), from != 0);
        if (from != 0) shelf.enter(from);
    }

    private float gap() { return s.wide ? GAP : GAP + 2; }

    /** Covers in a row (more: smaller ones on an upright phone, so that the card of the game being prepared finds room), a cover's side, and the way to the next row */
    private int per(float room, boolean more) { return Math.max(s.wide || more ? 3 : 2, (int) ((room + gap()) / ((s.wide ? TILE : PHONE_TILE) + gap()))); }
    private float tile(float room, int per) { return (room - gap() * (per - 1)) / per; }
    private float step(float tile) { return tile + Cover.UNDER + 2 * Cover.NAME_LINE * s.text + gap(); }

    /** The width for covers, and where the shelf starts and how high it is */
    private float room() { return shelfWidth() - 2 * SHELF_SIDE + (s.wide ? 4 : 0); }
    private float shelfTop() { return (s.wide ? SHELF_TOP : PHONE_SHELF) + edge.top / s.unit; }
    private float shelfHigh(float top) { return s.wide ? high - top : high - top - dock() - edge.bottom / s.unit + 10; }

    /** What is to be seen of the shelf without scrolling */
    private float shelfSeen() { return shelfHigh(shelfTop()) - Shelf.TOP - (s.wide ? 4 + edge.bottom / s.unit : 10); }

    /** The games on "Recent" while one is prepared, whose card stays in view under them */
    private int recentFit() {
        int per = per(room(), true);
        float tile = tile(room(), per);
        return HomeWork.recent(per, s.wide ? 2 : per, step(tile), (s.wide ? tile : CARD) * s.text, shelfSeen());
    }

    private void covers(Group g, float room) {
        Item job = g.key.equals("all") ? null : working();
        int per = per(room, job != null && !g.key.equals("new")), n = g.items.size(), from = 0;
        float gap = gap(), tile = tile(room, per), step = step(tile), down = 0;
        boolean recent = g.key.equals("recent"), first = g.key.equals("new");   // the new games are all listed there: the card stands before them
        if (job != null && g.key.equals("yours")) {   // the game stands there itself, but may be out of view
            int own = 0;
            while (own < n && !g.items.get(own).id.equals(job.id)) own++;
            first = own / per * step + tile > shelfSeen();
        }
        if (job != null && (recent || first)) {
            int at = first ? 0 : HomeWork.at(n, per, s.wide ? 2 : per);
            card = new Shelf.Card(s);
            card.setOnClickListener(v -> ready());
            card.setOnLongClickListener(v -> menu(working()));
            track(card, "card");
            shelf.add(card, at % per * (tile + gap), at / per * step, s.wide ? 2 * tile + gap : room, (s.wide ? tile : CARD) * s.text);
            card();
            if (first && s.wide) from = 2;
            else if (first) down = CARD * s.text + gap;
        }
        for (int i = 0; i < n; i++) shelf.add(cover(g.items.get(i), -1), (from + i) % per * (tile + gap), (from + i) / per * step + down, tile, step - gap);
        if (!g.key.equals("new") && n > 3) return;
        int at = from + n;
        if (recent && job != null) {   // behind the card
            at = HomeWork.at(n, per, s.wide ? 2 : per) + (s.wide ? 2 : 0);
            if (!s.wide) down = CARD * s.text + gap;
        }
        tileBtn = new Slab.Btn(s, Tx.s(R.string.home_add_game), Skin.Kind.DASHED, 15, 6, v -> a.addGame());
        tileBtn.setBackground(new Skin(s, Skin.Kind.DASHED, Cover.RADIUS).lean(0));
        tileBtn.setMaxLines(3);
        track(tileBtn, "tileBtn");
        shelf.add(tileBtn, at % per * (tile + gap), at / per * step + down, tile, tile);
    }

    private void rows(Group g, float room) {
        float tall = (ROW_STEP - 8) * s.text, step = tall + 8;
        for (int i = 0; i < g.items.size(); i++) {
            Item item = g.items.get(i);
            Cover c = cover(item, ROOM);
            shelf.add(c, 0, i * step, room, tall);
            Slab.Btn b = new Slab.Btn(s, "", Skin.Kind.MAIN, 15, 12, v -> { choose(item, true); work(item); });
            b.setOnLongClickListener(v -> { choose(item, true); return menu(item); });   // the button covers part of the row
            if (pad && item.ready) b.letter("Y");
            b.setTypeface(Slab.face(a, Slab.BOLD));
            b.setFocusable(false);   // the selected row's action is also on the controller
            if (!item.ready) b.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
            b.setMaxWidth(s.px(112));
            LayoutParams lp = new LayoutParams(LayoutParams.WRAP_CONTENT, s.px(48), Gravity.TOP | Gravity.START);
            lp.topMargin = s.px(i * step + (tall - 48) / 2);
            lp.setMarginStart(s.px(room - 122));
            lp.width = s.px(112);
            b.setMaxLines(2);
            b.setEllipsize(null);
            s.shrink(b);
            shelf.over(b, lp);
            touch.put(item.id, b);
        }
    }

    private static final int ROOM = 134;   // what a row keeps free for its button or tag

    private Cover cover(Item i, float room) {
        Cover c = new Cover(s, i, room);
        i.cover = c;
        c.setFocusable(true);
        c.setOnClickListener(v -> {
            if (leads(i, room >= 0)) { if (now != i) choose(i, true); details(i); }
            else if (now != i) choose(i, true);
            else if (room >= 0 && tapUpdates(i)) i.ti.st.performClick();
            else main.performClick();
        });
        c.setOnLongClickListener(v -> { choose(i, true); return menu(i); });
        track(c, "cover");
        return c;
    }

    /** Of those on "Getting ready": prepared or updated now, or in the line for it */
    private static boolean inWork(Item i) { return i.ti != null && i.ti.work || i.turn >= 0; }

    /** Whether a tap on its cover opens the page of its work, never what the large button does (Pause, Play): on "Getting ready" for all that are in work, elsewhere until it can be played */
    private static boolean leads(Item i, boolean row) { return inWork(i) && (row || !i.ready); }

    /** The first of those that are getting ready */
    private Item working() {
        for (Group g : groups) if (g.key.equals("ready")) for (Item i : g.items) if (inWork(i)) return i;
        return null;
    }

    private void card() {
        Item i = card == null ? null : working();
        if (i == null) return;
        int others = -1;
        for (Group g : groups) if (g.key.equals("ready")) for (Item o : g.items) if (inWork(o)) others++;
        boolean active = i.ti != null && i.ti.work;
        if (active && !Ondevice.current(i.ti.workJob)) return;
        String state = active ? working(i.ready, true) : Tx.s(i.ready ? R.string.state_soon : R.string.groups_turn);
        card.tell(i, state, active ? Ondevice.progress() : 0, others);
    }

    /** The card's game on "Getting ready": not the first one there, which may be an update that runs before it */
    private void ready() {
        Item shown = working();
        for (int i = 0; i < groups.size(); i++) if (groups.get(i).key.equals("ready")) go(i, shown != null ? shown : groups.get(i).items.get(0), !isInTouchMode());
    }

    /** The covers' order, asked for in a pop-up. It counts for the group with every game. */
    private void askOrder() {
        String[] names = {Tx.s(R.string.game_name_row), Tx.s(R.string.groups_most_played), Tx.s(R.string.groups_last_played), Tx.s(R.string.groups_newest)};
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.groups_sort_by)).setSingleChoiceItems(names, order, (d, w) -> {
            d.dismiss();
            order = w;
            ordered = true;
            openKey = HomeWork.ALL;
            for (Group g : groups) if (g.key.equals(HomeWork.YOURS)) openKey = g.key;
            LAST.remove(openKey);
            chosen = null;
            made = "";
            arrange();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The options of a game on Home */
    private boolean menu(Item i) {
        if (i == null) return false;
        Game g = i.g != null ? i.g : i.queued != null ? Ondevice.game(i.queued) : Ondevice.jobGame();   // the last two: not in the list yet
        if (g == null) return false;
        a.grid.optionsMenu(g);
        return true;
    }

    /** Remembers where a controller is, for a Home that is built anew under it */
    private void track(View v, String where) {
        v.setOnFocusChangeListener((x, on) -> {
            if (on) {
                spot = where;
                if (x instanceof Cover c && c.item != now) choose(c.item, true);
            }
            if (now != null && shelf != null) shelf.away(!now.cover.isFocused() && !isInTouchMode());
        });
    }

    private void choose(Item i, boolean animate) {
        now = i;
        chosen = i.id;
        LAST.put(openKey, i.id);
        i.cover.setFocusedByDefault(true);
        shelf.ring(i.cover, animate);
        foot();
        picture(animate);
    }

    /** The large picture, and the screen's colours from it */
    private void picture(boolean animate) {
        Drawable d = now.picture();
        hero.show(d, animate);
        Look.set(Look.of(now.id, d), animate);
    }

    // ---- The chosen game and what can be done with it ----

    private void buildInfo(boolean none) {
        float over = edge.bottom / s.unit, end = edge.right / s.unit;
        hero = s.wide ? new Slant(s, 40, -8, -70, -8, 24, 11, 0).edges(-6, 0, -12, 0).fade(Slant.FOOT).head(54 + edge.top / s.unit)
                : new Slant(s, -16, 16, -16, -40, 26, 0, 3.3f).edges(0, -6, 0, 0).fade(Slant.START);
        LayoutParams hl = s.wide ? new LayoutParams(s.px(HERO + end), LayoutParams.MATCH_PARENT, Gravity.END) : new LayoutParams(LayoutParams.MATCH_PARENT, s.px(dock() + over), Gravity.BOTTOM);
        if (!none) addView(hero, hl);
        LinearLayout info = new LinearLayout(a);
        info.setOrientation(LinearLayout.VERTICAL);
        info.setGravity(none ? Gravity.CENTER : Gravity.BOTTOM);
        info.setClipChildren(false);
        info.setClipToPadding(false);
        if (none) {
            ImageView drone = new ImageView(a);
            drone.setImageResource(R.drawable.aster_drone_open);
            info.addView(drone, new LinearLayout.LayoutParams(s.px(112), s.px(112)));
        }
        title = s.words("", s.wide || none ? 28 : 20, Slab.HEAVY, 2);
        line = s.words("", s.wide ? 15 : 14, Slab.BOLD, 3);
        line.setEllipsize(null);
        s.shrink(line);
        if (none) { title.setTextAlignment(TEXT_ALIGNMENT_CENTER); line.setTextAlignment(TEXT_ALIGNMENT_CENTER); }
        LinearLayout.LayoutParams ll = Ui.fill(), tl = Ui.fill();
        if (!none && !s.wide) { tl.setMarginEnd(s.px(dock() + over - 56)); ll.setMarginEnd(s.px(dock() + over - 96)); }   // beside the picture, not over it
        info.addView(title, tl);
        ll.topMargin = s.px(s.wide ? 6 : 3);
        info.addView(line, ll);
        main = new Slab.Btn(s, "", Skin.Kind.MAIN, 20, 10, null);
        more = new Slab.Btn(s, "", Skin.Kind.PLAIN, 15, 15, null);
        LinearLayout row = new LinearLayout(a);
        row.setBaselineAligned(false);   // a label that shrank must not push its button down
        row.setClipChildren(false);
        float tall = 48 * Math.max(1, s.text * .9f);
        boolean fills = s.wide && !none;
        row.addView(main, new LinearLayout.LayoutParams(fills ? 0 : LayoutParams.WRAP_CONTENT, s.px(tall), fills ? 1 : 0));
        if (!fills) main.setMinWidth(s.px(160));
        LinearLayout.LayoutParams ml = new LinearLayout.LayoutParams(LayoutParams.WRAP_CONTENT, s.px(tall));
        ml.setMarginStart(s.px(8));
        row.addView(more, ml);
        if (fills) more.setMaxWidth(s.px(120));
        else if (!none) main.setMaxWidth(s.px(wide - 180));
        for (Slab.Btn b : new Slab.Btn[]{main, more}) {
            b.setMaxLines(2);
            b.setEllipsize(null);
            s.shrink(b);
        }
        LinearLayout.LayoutParams rl = none ? Ui.wrap() : Ui.fill();
        rl.topMargin = s.px(none ? 16 : s.wide ? 10 : 8);
        info.addView(row, rl);
        LayoutParams il;
        if (none) il = new LayoutParams(s.px(Math.min(wide - 32, 460)), LayoutParams.WRAP_CONTENT, Gravity.CENTER);
        else if (s.wide) {
            il = new LayoutParams(s.px(HERO - 38 - 14), LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.END);
            il.setMarginEnd(s.px(14 + end));
            il.bottomMargin = s.px(22 + over);
        } else {
            il = new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
            il.setMargins(s.px(16) + edge.left, 0, s.px(16) + edge.right, s.px(20 + over));
        }
        addView(info, il);
        track(main, "main");
        track(more, "more");
        if (pad) { main.letter("A"); more.letter("X"); }
    }

    /** Asterwake's mark at the start, the round of icons at the end */
    private void buildTop(boolean none) {
        ImageView mark = new ImageView(a);
        mark.setImageResource(R.drawable.aster_drone_open);
        mark.setContentDescription(Tx.s(R.string.app_name));
        s.put(this, mark, 12 + edge.left / s.unit, (s.wide ? 10 : 18) + edge.top / s.unit, 32, 32);
        if (!s.wide) s.put(this, s.words(Tx.s(R.string.app_name), 20, Slab.HEAVY, 1), 52, 22 + edge.top / s.unit, LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT);
        LinearLayout icons = new LinearLayout(a);
        icons.setClipChildren(false);
        if (s.wide && !none) icons.setBackground(new Skin(s, Skin.Kind.PANEL, 11));
        users = Users.list(a).size() < 2 ? null : icon(icons, R.drawable.line_person, Users.current(a).name, "users", v -> a.openUsers());
        sort = none ? null : icon(icons, R.drawable.line_sort, Tx.s(R.string.groups_sort_by), "sort", v -> askOrder());
        add = none ? null : icon(icons, R.drawable.line_plus, Tx.s(R.string.home_add_game), "add", v -> a.addGame());
        settings = icon(icons, R.drawable.line_sliders, Tx.s(R.string.home_settings), "settings", v -> a.page(true));
        settings.dot(Updater.dot(a));
        LayoutParams lp = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END);
        lp.topMargin = s.px(s.wide ? 6 : 12) + edge.top;
        lp.setMarginEnd(s.px(12) + edge.right);
        addView(icons, lp);
    }

    private Slab.Btn icon(LinearLayout into, int drawable, String says, String where, OnClickListener act) {
        Slab.Btn b = Slab.Btn.icon(s, drawable, says, act);
        into.addView(b, new LinearLayout.LayoutParams(s.px(48), s.px(s.wide ? 40 : 44)));
        track(b, where);
        return b;
    }

    public void updateDot(boolean on) { if (settings != null) settings.dot(on); }

    /** Home shows again: file access may have been allowed meanwhile */
    public void look() {
        if (shelf != null) for (View v : shelf.cells) if (v instanceof Cover c) say(c.item);
        card();
        foot();
    }

    /** Says the chosen game's name and state and sets what the two buttons do */
    private void foot() {
        if (main == null) return;
        String name = now == null ? Tx.s(R.string.groups_empty) : now.displayName();
        set(title, name);
        set(line, now == null ? Tx.s(R.string.home_add_a_game_to_start) : line(now));
        boolean blocked = now == null ? a.addGames.lacksAccess(null) : now.g != null && a.addGames.lacksAccess(now.g);
        more.setVisibility(now == null && !blocked ? GONE : VISIBLE);
        line.setOnClickListener(null);
        line.setClickable(false);
        if (now == null) {
            act(R.string.home_add_game, v -> a.addGame());
            set(more, Tx.s(R.string.home_allow_file_access));
            more.setOnClickListener(v -> a.addGames.openAccessSettings());
            return;
        }
        Item i = now;
        // (an update: its words come before what a tap on them does, and this runs in between)
        if (i.turn < 0 && i.ti != null && !i.ti.work && (i.ti.st.hasOnClickListeners() || a.gameChecks.updating(i.ti.st))) line.setOnClickListener(v -> i.ti.st.performClick());
        set(more, Tx.s(i.ready ? R.string.groups_options : R.string.home_more));
        more.setOnClickListener(v -> { if (i.ti != null && !i.ti.work) a.manage(i.g); else if (i.ti != null && i.ready) a.manage(i.g); else details(i); });
        boolean work = i.ti != null && i.ti.work;
        TextView go = work && !i.ready ? Ondevice.goButton(i.ti.workJob) : null;
        if (work && !i.ready && Ondevice.tileState() == Ondevice.TILE_FAILED) set(more, Tx.s(R.string.common_details));
        if (blocked) act(R.string.home_allow_file_access, v -> a.addGames.openAccessSettings());
        else if (go != null) {
            set(main, go.getText());
            main.setOnClickListener(v -> work(i));
        }
        else if (!i.ready && i.first) act(R.string.groups_first, v -> doFirst(i));
        else if (i.ti == null || !i.ready && (work || i.turn >= 0)) act(R.string.common_details, v -> details(i));
        else if (i.ti.act == null) act(R.string.common_details, v -> a.manage(i.g));
        else {
            String label = i.ti.act.label.getText().toString(), button = "button " + i.id;
            if (label.isEmpty() && i.ti.prep == null) label = SAID.getOrDefault(button, ""); else SAID.put(button, label);
            set(main, label.isEmpty() ? Tx.s(R.string.common_play) : label);
            main.setOnClickListener(v -> i.ti.act.performClick());
        }
    }

    /** The row's preparation action. A playable game keeps Play on its large button. */
    private void work(Item i) {
        if (i.queued != null) { doFirst(i); return; }
        if (paused(i) || tapUpdates(i)) { i.ti.st.performClick(); return; }
        if (i.ti == null || !i.ti.work) return;
        TextView go = Ondevice.goButton(i.ti.workJob);
        if (go != null) go.performClick();
    }

    /** An update the player paused, of a game whose job the launcher does not show (it remembers another's) */
    private static boolean paused(Item i) { return i.turn < 0 && i.ti != null && !i.ti.work && (GameGrid.kindOf(i.ti.st) & GameGrid.ST_PAUSED) != 0; }

    /** An update that waits for a tap ("Tap to update"): on "Getting ready" the row starts it, as it says; Play is the large button */
    private static boolean tapUpdates(Item i) { return i.ready && i.ti != null && !i.ti.work && i.turn < 0 && (GameGrid.kindOf(i.ti.st) & GameGrid.ST_UPDATE) != 0 && i.ti.st.hasOnClickListeners(); }

    /** Do this first: the game goes to the front of those that wait */
    private void doFirst(Item i) {
        if (i.first && i.queued != null) Ondevice.first(a, i.queued);
    }

    private void act(int words, OnClickListener does) {
        set(main, Tx.s(words));
        main.setOnClickListener(does);
    }

    private static void set(TextView t, CharSequence words) { if (!TextUtils.equals(t.getText(), words)) t.setText(words); }

    /** Whether the game cannot be played before it is prepared, as its last check said */
    static boolean needsPreparing(Game g) { return PREP.getOrDefault(g.orderId(), true); }

    /** Always open the selected game, including a game still waiting its turn. */
    private void details(Item i) {
        if (i.queued != null) { Ondevice.queuedDetails(a, i.queued); return; }
        if (i.ti == null || !i.ti.work || !Ondevice.current(i.ti.workJob)) return;
        Game job = i.g != null ? i.g : Ondevice.jobGame();
        if (job != null) GameSettings.openWork(a, job);
    }

    private void say(Item i) {
        if (i.cover == null) return;
        boolean work = i.ti != null && i.ti.work;
        if (work && !Ondevice.current(i.ti.workJob)) return;
        float done = work ? Ondevice.progress() : -1;
        String state = line(i), tag = i.ready ? "" : work && done >= 0 ? Tx.percent(done) : i.turn == 0 ? Tx.s(R.string.groups_next) : i.turn > 0 ? Tx.s(R.string.groups_waiting) : "";
        i.cover.say(state, tag, i.ready ? -1 : done, i.displayName() + ", " + state);
        Slab.Btn b = touch.get(i.id);
        if (b == null) return;
        TextView go = work ? Ondevice.goButton(i.ti.workJob) : null;
        set(b, go != null ? go.getText() : i.first ? Tx.s(R.string.groups_first) : paused(i) ? Tx.s(R.string.prepare_resume) : tapUpdates(i) ? Tx.s(R.string.settings_update) : "");
        if (i.ready) b.setContentDescription(i.displayName() + ", " + b.getText());
        b.setVisibility(b.length() == 0 ? GONE : VISIBLE);
        i.cover.room(b.length() == 0 && tag.isEmpty() ? 12 : ROOM);   // without a button the words have the whole row
    }

    private String line(Item i) {
        if (i.ti == null) return queued(false, false);
        if (i.ti.work) return Ondevice.current(i.ti.workJob) ? working(i.ready, asks(i.g)) : "";
        if (i.g != null && a.addGames.lacksAccess(i.g)) return Tx.s(R.string.groups_needs_access);
        if (i.turn >= 0) return queued(i.ready, asks(i.g));
        boolean hidden = i.ti.st.getTag() instanceof Integer kind && (kind & GameGrid.ST_HIDDEN) != 0;
        String said = i.ti.st.getText().toString().replaceFirst("^[\\u25CF\\u2022\\s]+", "");
        if (i.ti.prep == null && SAID.containsKey(i.id)) return SAID.get(i.id);   // until this check is done
        SAID.remove(i.id);
        if (!hidden && !said.isEmpty()) { SAID.put(i.id, said); return said; }
        if (i.ti.prep == null && !i.ready) return Tx.s(R.string.home_needs_preparing);   // as its last check said, until this one is done
        long played = i.g == null ? 0 : playedMs(i);
        return played > 0 ? Tx.s(R.string.groups_played, GameSettings.playedTime(a, played)) : Tx.s(R.string.groups_ready_to_play);
    }

    /** Whether Play asks first, as GameGrid.workTick last found */
    public static boolean asks(Game g) { return g != null && ASKS.getOrDefault(g.orderId(), false); }

    public static void asks(Game g, boolean asks) { ASKS.put(g.orderId(), asks); }

    /** "You can play now", and what is done meanwhile: every state of a game that can be played reads so */
    public static String playNow(String meanwhile) { return join(Tx.s(R.string.state_play), meanwhile); }

    /** The line of a game that waits. The list shows the order, so no other game is named: its title would be cut */
    public static String queued(boolean ready, boolean asks) {
        if (!ready) return Tx.s(R.string.groups_turn);
        return asks ? Tx.s(R.string.state_soon) : playNow(Tx.s(R.string.state_soon));
    }

    /** How the running job stands; `ready` when its game can be started meanwhile, `asks` when Play then asks first */
    static String working(boolean ready, boolean asks) {
        float part = Ondevice.progress();
        String done = Tx.percent(part), more = Ondevice.progressLine();
        if (Ondevice.paused()) {
            String pause = join(more, done);
            return ready && !asks ? playNow(pause) : pause;
        }
        String update = done.isEmpty() ? more : Tx.s(R.string.groups_updating, done);
        return switch (HomeWork.says(Ondevice.tileState(), ready, asks)) {
            case GETTING_READY -> join(more, done);
            case UPDATING -> update;
            case UPDATING_PLAY -> playNow(update);
            case PAUSED -> more;
            case UPDATE_PAUSED_PLAY -> playNow(more);
            case TURN -> more;
            case UPDATE_TURN_PLAY -> playNow(more);
            case OTHER -> more.isEmpty() ? Tx.s(R.string.groups_ready_to_play) : more;
        };
    }

    private static String join(String x, String y) { return y.isEmpty() ? x : x + " · " + y; }

    // ---- A controller or keyboard ----

    private final Runnable hold = () -> { held = true; menu(card != null && card.isFocused() ? working() : now); };   // (the large card is not a cover: now is still the last one)
    private boolean held;

    /** The group before or after this one; false at the ends */
    public boolean turn(int step, boolean focus) {
        int to = open + step;
        if (main == null || now == null || to < 0 || to >= groups.size()) return false;
        go(to, last(to), focus);
        return true;
    }

    /** What the buttons of a controller do, and its way from part to part of the screen */
    public boolean key(KeyEvent e) {
        int code = e.getKeyCode();
        boolean move = code == KeyEvent.KEYCODE_DPAD_LEFT || code == KeyEvent.KEYCODE_DPAD_RIGHT || code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN;
        boolean x = code == KeyEvent.KEYCODE_BUTTON_X, y = code == KeyEvent.KEYCODE_BUTTON_Y && now != null
                && (now.ready ? touch.containsKey(now.id) && touch.get(now.id).getVisibility() == VISIBLE : now.first);
        boolean start = code == KeyEvent.KEYCODE_BUTTON_START, select = code == KeyEvent.KEYCODE_BUTTON_SELECT;
        if (main == null || !move && !x && !y && !start && !select) return false;
        boolean down = e.getAction() == KeyEvent.ACTION_DOWN, once = down && e.getRepeatCount() == 0;
        if (x) {
            if (once) { held = false; postDelayed(hold, HOLD_MS); }
            if (!down) { removeCallbacks(hold); if (!held && now != null) more.performClick(); }
        } else if (y) { if (once) work(now); }
        else if (start) { if (once) settings.performClick(); }
        else if (select) { if (once) a.addGame(); }
        else if (down) {
            if (!hasFocus()) focus(now == null ? "main" : "cover");
            else if (code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN) vertical(code == KeyEvent.KEYCODE_DPAD_DOWN ? 1 : -1);
            else sideways((code == KeyEvent.KEYCODE_DPAD_RIGHT ? 1 : -1) * (s.rtl ? -1 : 1));
        }
        return true;
    }

    private void sideways(int by) {
        View at = findFocus();
        switch (spot) {
            case "cover", "card", "tileBtn" -> {
                View next = shelf.next(at, s.rtl ? -by : by, 0);
                if (next != null) next.requestFocus();
                else if (by > 0 && s.wide) main.requestFocus();
            }
            case "charging" -> { if (by > 0 && s.wide) main.requestFocus(); }
            case "main", "more" -> {
                if (by > 0) { if (more.getVisibility() == VISIBLE) more.requestFocus(); }
                else if (at == more) main.requestFocus();
                else if (s.wide && now != null) focus("cover");
            }
            case "tab" -> {
                if (open + by >= 0 && open + by < groups.size()) { go(open + by, last(open + by), false); tabs.at(open).requestFocus(); }
                else if (by > 0) top().get(0).requestFocus();
            }
            default -> {
                List<View> row = top();
                int to = row.indexOf(at) + by;
                if (to >= 0 && to < row.size()) row.get(to).requestFocus();
                else if (to < 0 && tabs != null) tabs.at(open).requestFocus();
            }
        }
    }

    private List<View> top() {
        List<View> row = new ArrayList<>();
        for (View v : new View[] {users, sort, add, settings}) if (v != null) row.add(v);
        return row;
    }

    private void vertical(int by) {
        boolean top = spot.equals("tab") || top().contains(findFocus());
        switch (spot) {
            case "cover", "card", "tileBtn" -> {
                View next = shelf.next(findFocus(), 0, by);
                if (next != null) next.requestFocus();
                else if (by < 0) (charging != null ? charging : tabs.at(open)).requestFocus();
                else if (!s.wide) main.requestFocus();   // beside the games it is reached sideways: down ends on the last row
            }
            case "main", "more" -> { if (by < 0) (s.wide || now == null ? settings : now.cover).requestFocus(); }
            case "charging" -> { if (by > 0) focus("cover"); else tabs.at(open).requestFocus(); }
            case "tab" -> { if (by > 0) focus(charging != null ? "charging" : "cover"); else if (!s.wide) settings.requestFocus(); }
            default -> {
                if (!top || by < 0) return;
                if (now == null || s.wide) main.requestFocus(); else tabs.at(open).requestFocus();
            }
        }
    }

    private void focus(String where) {
        View v = switch (where) {
            case "main" -> main;
            case "more" -> more;
            case "add" -> add;
            case "tileBtn" -> tileBtn;
            case "card" -> card;
            case "settings" -> settings;
            case "users" -> users;
            case "sort" -> sort;
            case "charging" -> charging;
            case "tab" -> tabs == null ? null : tabs.at(open);
            default -> null;
        };
        if (v == null || v.getVisibility() != VISIBLE) v = now != null ? now.cover : main;
        v.requestFocus();
    }
}
