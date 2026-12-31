package dev.nxnative.android.home;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.MainActivity;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.GameMeta;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.settings.GameOrder;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.ProgressRing;
import dev.nxnative.android.ui.Ui;

import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

/** Game tiles, selection and reordering, including the live card for a preparation. */
public final class GameGrid {
    private final MainActivity a;

    public GameGrid(MainActivity a) { this.a = a; }

    public final List<Game> games = new ArrayList<>();
    LinearLayout gameBox;   // the game cards (refresh)
    private boolean merged;   // the list's duplicates were merged (Game.collapse) since this activity started
    View selectedTile;
    public GroupsHome groups;   // Home sorted into groups (HomeLayout.GROUPS); null in the other layouts and on every other page
    View addFab;   // Add game, a round banana button at the bottom right of Home

    // ---- Home: the games as one row of artwork tiles, a dock of round buttons under it, and under the dock what is selected (as the console's home screen) ----

    /** What a tile says to the dock's label: the game's name, its state (a TextView kept out of sight, the check writes it) and what the state's chip does */
    static final class TileInfo {
        final String name;
        final TextView st;
        final View.OnClickListener open;
        View ov;   // the state over the picture
        TextView ot;   // its words
        android.widget.ProgressBar pb;   // its moving bar
        ProgressRing badge, ring;   // the small corner ring (something checked or updated in the background), the big ring (the game is being prepared)
        boolean work;   // the game is being prepared (workTile): the ring shows the job's progress
        Job workJob;
        long editionMs;
        TextView sub;   // the grid's and the list's second line (HomeLayout.caption)
        String version, workLine;   // the game's version once read; the step of the job being prepared
        String id;   // the game's Game.orderId (gameCard; null on the tile of a game being added)
        Game g;   // for GroupsHome: the game, the action its state needs (check), whether it has to be prepared before it can start (null: not known yet), and what redraws its cover
        Ui.Action act;
        Boolean prep;
        Runnable changed;
        TileInfo(String name, TextView st, View.OnClickListener open) { this.name = name; this.st = st; this.open = open; }
    }

    public boolean showing() { return gameBox != null; }
    public void clear() { gameBox = null; }
    public boolean moving() { return moveId != null; }
    public void leave() { moveId = null; moveOrig = null; }

    public void rememberSelection() {
        if (gameBox != null && selectedTile != null && selectedTile.getTag() instanceof TileInfo && keepSelected == null)
            keepSelected = ((TileInfo) selectedTile.getTag()).id;   // Home left: Back comes back to this game (refresh), not to the first one
    }

    public static boolean tile(View v) { return v.getTag() instanceof TileInfo; }
    public static boolean gameTile(View v) { return v != null && v.getTag() instanceof TileInfo && !((TileInfo) v.getTag()).work; }

    /** The tile the focus or a touch is on: it grows */
    public void selectTile(View t) { selectTile(t, true); }

    /** The tile the focus or a swipe is on grows; with centre, a sideways row also moves so it is in the middle (not just near the edge, then jumping to the next) */
    void selectTile(View t, boolean centre) {
        if (t != null && centre && t.getParent() instanceof LinearLayout && t.getParent().getParent() instanceof android.widget.HorizontalScrollView && t.getTag() instanceof TileInfo) {
            android.widget.HorizontalScrollView hs = (android.widget.HorizontalScrollView) t.getParent().getParent();
            int to = Math.max(0, t.getLeft() + t.getWidth() / 2 - hs.getWidth() / 2);
            if (hs.getWidth() > 0 && Math.abs(to - hs.getScrollX()) > a.dp(2)) hs.smoothScrollTo(to, 0);
        }
        if (t == selectedTile) return;
        View old = selectedTile;
        if (old != null) { old.setSelected(false); old.setFocusedByDefault(false); }
        selectedTile = t;
        if (t != null) { t.setSelected(true); t.setFocusedByDefault(true); }   // the first D-pad press after a touch (or the app's start) lands on this game, not the top bar
        // The selected tile grows
        ViewGroup row = (ViewGroup) (t != null ? t.getParent() : old != null ? old.getParent() : null);
        if (row == null || layoutNow != HomeLayout.ROW) return;   // only the sideways row grows the selected tile; the grid and the list have the ring
        int sel = t == null ? -1 : row.indexOfChild(t);
        final float[] grow = {1.2f};   // only the selected tile is big, the others stay as they are
        for (int k = 0; k < row.getChildCount(); k++) {
            View c = row.getChildAt(k);
            if (!(c.getTag() instanceof TileInfo)) continue;
            int d = sel < 0 ? 99 : Math.abs(k - sel);
            float f = d < grow.length ? grow[d] : 1f;
            c.animate().scaleX(f).scaleY(f).translationZ(d < grow.length ? a.dp(10) : 0).setDuration(140).start();
        }
    }

    /**
     * What a tile says about its game while it is not simply ready, over the picture as an install does: a dim veil with the words (Needs preparing, Preparing…, a problem)
     * and, while something is being made, a thin moving bar. "Ready" shows nothing; an optional update ("Ready · update") is a light veil with its words
     */
    // What a tile's state is, as a value the launcher compares (the words are in the app's language and never matched): ST_SOFT "Ready · note" (a light veil),
    // ST_WORKING something is being made (the moving bar), ST_HIDDEN nothing to say (Ready, Checking…). No flag: the veil with its words (needs preparing, a problem)
    static final int ST_SOFT = 1, ST_WORKING = 2, ST_HIDDEN = 4, ST_UPDATE = 8, ST_PAUSED = 16;   // ST_UPDATE: the game still needs an update; ST_PAUSED: the player paused it

    /** Sets a tile's state words and colour and remembers the kind of state it is (ST_*) */
    static void state(TextView t, CharSequence words, int colorRes, int kind) {
        t.setTag(kind);   // before the words: Groups writes its line again as soon as they change (TileInfo.changed)
        Ui.status(t, words, colorRes);
    }

    static int kindOf(TextView t) { return t.getTag() instanceof Integer ? (Integer) t.getTag() : 0; }

    final java.util.Map<TextView, Float> shaderProgress = new java.util.WeakHashMap<>();   // a card's background shader update: done / total (none: not known)

    private void overlay(View ov, TextView ot, android.widget.ProgressBar pb, ProgressRing badge, TextView st) {
        if (ov.getTag() != null) return;   // a game that is being prepared: workTick draws it
        int kind = kindOf(st);
        badge.setVisibility(View.GONE);
        String s = st.getText().toString();
        s = s.replaceFirst("^[\\u25CF\\u2022\\s]+", "").trim();   // the state's dot (Ui.status) is not part of the words
        if (s.isEmpty() || (kind & ST_HIDDEN) != 0) { ov.setVisibility(View.GONE); return; }
        boolean soft = (kind & ST_SOFT) != 0, working = (kind & ST_WORKING) != 0;
        if (soft && working) {   // still playable, something goes on in the background (a check of the shaders, an update): the small ring, and since 2026-11-24 its words on the
            Float p = shaderProgress.get(st);   // light veil as any other "Ready · note" (a ring alone did not say what was going on, or that anything was)
            badge.set(p == null ? -1f : p);
            badge.setContentDescription(s);
            badge.setVisibility(View.VISIBLE);
        }
        ov.setBackground(Ui.round(soft ? 0x66000000 : 0xB3000000, a.dp(22), 0, 0));
        ot.setText(soft ? s.replaceFirst("^[^\\u00b7]*\\u00b7\\s*", "") : s);   // "Ready · note": the note alone
        pb.setVisibility(working && !soft ? View.VISIBLE : View.GONE);   // (the ring is the moving part of a soft state)
        ov.setVisibility(View.VISIBLE);
    }

    /** Home's games: one artwork tile per game in a row that scrolls sideways (also a progress tile while a game is being prepared); with none, a single welcome */
    public void refresh() {
        a.gameChecks.reset();
        games.clear();
        games.addAll(Game.load(a));
        if (a.currentGame() != null && games.stream().noneMatch(x -> x.titleId.equals(a.currentGame().titleId)) && !Ondevice.working(a.currentGame())) { a.page(false); return; }   // removed: its page goes too
        if (gameBox == null) return;
        if (BuildConfig.DEBUG && Setting.SAMPLE_GAMES.get(a)) { refreshDemo(); return; }   // test builds only: sample tiles to judge the look
        if (!merged && games.size() > 1) {   // a list an older version left with two entries of one game: one card each (GameList.collapse; reads the dumps: off the main thread)
            merged = true;
            new Thread(() -> { if (Game.collapse(a)) a.runOnUiThread(() -> { if (!a.isFinishing()) refresh(); }); }, "nx-list-merge").start();
        }
        gameBox.removeAllViews();
        selectedTile = null;
        if (addFab != null) addFab.setVisibility(View.VISIBLE);   // Add game is always there: with no game it is the only way in (#381: it was hidden and the welcome card had no button)
        if (games.isEmpty() && !Ondevice.showing() && HomeLayout.mode(a) != HomeLayout.GROUPS) {   // no game: one line, the button has the focus
            gameBox.addView(emptyHint(), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
            MainActivity.noFocusTint(gameBox);
            if (addFab != null) addFab.post(() -> { if (addFab.isAttachedToWindow() && !addFab.isInTouchMode() && a.getCurrentFocus() == null) addFab.requestFocus(); });
            a.hintUpdate();
            return;
        }
        // One tile per game: while a game is being prepared its tile carries the ring (workTile) and a tap opens the job's sheet (Ondevice.sheet); a game not listed yet gets its tile first
        workTiles.clear();
        ViewGroup row = homeBox();
        boolean prep = Ondevice.showing(), placed = false;
        if (prep) for (Game g : games) placed |= Ondevice.shows(g);
        if (prep && !placed) { View t = prepTile(); addTile(row, t); workTile(t); }   // a game not listed yet: its tile first
        View keep = null;
        for (Game g : shownGames()) {
            View t = gameCard(g);
            addTile(row, t);
            if (prep && Ondevice.shows(g)) workTile(t);
            if (g.orderId().equals(keepSelected)) keep = layoutNow == HomeLayout.ROW ? t : (View) t.getParent();   // the grid's and the list's item holds the tile
        }
        if (groups != null) {
            groups.done(keepSelected);
            keepSelected = null;
            MainActivity.noFocusTint(gameBox);
            a.hintUpdate();
            return;
        }
        startSelection(row);
        if (keep != null) {   // after a move the selection stays on the moved game and the row scrolls to it (once the tiles are laid out)
            final View moved = keep;
            if (!moved.isInTouchMode()) moved.requestFocus();
            selectTile(moved, false);
            gameBox.postDelayed(() -> { if (moved.isAttachedToWindow()) selectTile(moved, true); }, 250);
        }
        keepSelected = null;
        if (moveId != null && keep != null) { keep.setTranslationY(-a.dp(10)); keep.setScaleX(1.06f); keep.setScaleY(1.06f); keep.setTranslationZ(a.dp(12)); }   // the lifted game
        a.hintUpdate();
    }

    // ---- Reorder games: a long press (or Y on a controller) on a tile opens Move left / Move right; the order is kept as game ids (GameOrder, Prefs.gameOrder) ----
    private String keepSelected;

    /** Home's games in the player's order; a game not in it goes last */
    private List<Game> shownGames() { return GameOrder.sort(games, Prefs.gameOrder(a), Game::orderId); }

    /**
     * A game's options, from a long press on its tile (Hold X or Y on a controller): Move (a reorder mode, below), Set cover image (and Reset cover when it has one: CoverUi)
     * and Remove game (GameDelete). A game that is still being added has only the last
     */
    void optionsMenu(Game g) {
        if (moveId != null) return;
        if (games.stream().noneMatch(x -> GameList.samePath(x.gameDir, g.gameDir))) { GameDelete.ask(a, g); return; }
        List<String> labels = new ArrayList<>();
        List<Runnable> acts = new ArrayList<>();
        if (groups == null && shownGames().size() > 1) { labels.add(Tx.s(R.string.home_move_game)); acts.add(() -> startMove(g)); }
        labels.add(Tx.s(R.string.game_cover_set)); acts.add(() -> CoverUi.start(a, g));
        if (Covers.has(a, g)) { labels.add(Tx.s(R.string.game_cover_reset)); acts.add(() -> CoverUi.reset(a, g)); }
        labels.add(Tx.s(R.string.home_rename_game)); acts.add(() -> renameGame(g, () -> {}));
        if (Game.renamed(a, g)) { labels.add(Tx.s(R.string.home_reset_name)); acts.add(() -> { Game.rename(a, g, ""); refresh(); }); }
        labels.add(Tx.s(R.string.home_delete_game_menu)); acts.add(() -> GameDelete.ask(a, g));
        new PadFocus.Builder(a).setTitle(g.name).setItems(labels.toArray(new String[0]), (d, w) -> acts.get(w).run()).show();
    }

    /** Rename game: a text box with the game's name; Save keeps what was typed (Game.rename), an empty box gives the game's own name back */
    void renameGame(Game g, Runnable then) {
        android.widget.EditText t = new android.widget.EditText(a);
        t.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_FLAG_CAP_WORDS);
        t.setSingleLine(true);
        t.setText(g.name);
        t.setSelection(t.getText().length());
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_rename_game)).setView(t)
                .setPositiveButton(Tx.s(R.string.game_save), (x, w) -> { Game.rename(a, g, t.getText().toString()); refresh(); then.run(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    // ---- Move: a reorder mode. The game is lifted; D-pad (the grid: all four directions) or a tap on another game's place moves it, A or a tap on it puts it down, B cancels ----
    private String moveId;
    private List<String> moveOrig;

    private void startMove(Game g) {
        moveId = g.orderId();
        moveOrig = new ArrayList<>();
        for (Game x : shownGames()) moveOrig.add(x.orderId());
        keepSelected = moveId;
        refresh();
        a.hintUpdate();
    }

    /** Moves the lifted game by delta places (clamped at the ends) */
    private void stepMove(int delta) {
        List<String> ids = new ArrayList<>();
        for (Game x : shownGames()) ids.add(x.orderId());
        List<String> now = GameOrder.move(ids, moveId, delta);
        if (now.equals(ids)) return;
        Prefs.gameOrder(a, GameOrder.write(now));
        keepSelected = moveId;
        refresh();
    }

    public void endMove(boolean keep) {
        if (moveId == null) return;
        if (!keep) Prefs.gameOrder(a, GameOrder.write(moveOrig));
        keepSelected = moveId;
        moveId = null;
        moveOrig = null;
        refresh();
        a.hintUpdate();
    }

    /** A tap in move mode: on the lifted game puts it down, on another moves the lifted one to that place */
    private void tapMove(Game g) {
        if (g.orderId().equals(moveId)) { endMove(true); return; }
        List<Game> shown = shownGames();
        int from = -1, to = -1;
        for (int k = 0; k < shown.size(); k++) { if (shown.get(k).orderId().equals(moveId)) from = k; if (shown.get(k).orderId().equals(g.orderId())) to = k; }
        if (from >= 0 && to >= 0) stepMove(to - from);
    }

    /** A key while a game is lifted: true when it was used (the others are swallowed so nothing else on Home moves) */
    public boolean moveKey(KeyEvent e) {
        int k = e.getKeyCode();
        boolean down = e.getAction() == KeyEvent.ACTION_DOWN;
        if (PadFocus.isBack(k) || k == KeyEvent.KEYCODE_BACK) { if (!down) endMove(false); return true; }
        if (k == KeyEvent.KEYCODE_BUTTON_A || k == KeyEvent.KEYCODE_DPAD_CENTER || k == KeyEvent.KEYCODE_ENTER) { if (down && e.getRepeatCount() == 0) endMove(true); return true; }
        boolean rtl = layoutNow == HomeLayout.ROW && a.getResources().getConfiguration().getLayoutDirection() == View.LAYOUT_DIRECTION_RTL;
        int cols = layoutNow == HomeLayout.GRID ? HomeLayout.columns(gameBox) : 1;
        int d = 0;
        if (k == KeyEvent.KEYCODE_DPAD_LEFT) d = rtl ? 1 : -1;
        else if (k == KeyEvent.KEYCODE_DPAD_RIGHT) d = rtl ? -1 : 1;
        else if (k == KeyEvent.KEYCODE_DPAD_UP) d = layoutNow == HomeLayout.GRID ? -cols : layoutNow == HomeLayout.LIST ? -1 : 0;
        else if (k == KeyEvent.KEYCODE_DPAD_DOWN) d = layoutNow == HomeLayout.GRID ? cols : layoutNow == HomeLayout.LIST ? 1 : 0;
        else return false;
        if (down && d != 0) stepMove(d);
        return true;
    }

    // ---- A game being prepared: its tile dims and shows a ring with the job's progress and a line on the step, as an install on an icon; a tap opens the job's sheet ----
    private final java.util.List<TileInfo> workTiles = new java.util.ArrayList<>();
    final android.os.Handler workUi = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable workRun = this::workTick;
    private static final long ASK_MS = 3000;
    private final Runnable namesRun = this::namesChanged;

    private void namesChanged() {   // a game's files gave its card another name (Game.ownName)
        if (a.isFinishing() || a.isDestroyed() || moveId != null) return;   // while a game is being moved: the next refresh shows it
        if (selectedTile != null && selectedTile.getTag() instanceof TileInfo && keepSelected == null) keepSelected = ((TileInfo) selectedTile.getTag()).id;
        refresh();
    }

    /** The tile of a game that is not listed yet, made from the job (its name and the picture its card will show) */
    private View prepTile() {
        TextView st = Ui.status(a, "", R.color.bn_text_2);
        st.setTag(ST_HIDDEN);
        FrameLayout c = artTile(Ondevice.jobName(), st, new LinearLayout(a), v -> Ondevice.sheet(a));
        TextView tile = (TextView) c.getChildAt(0);
        Game g = Ondevice.jobGame();
        if (g != null) c.setOnLongClickListener(v -> { optionsMenu(g); return true; });
        if (g != null && !Covers.show(tile, g))
            GameMeta.loadControl(new File(g.gameDir), Edition.control(a, g), g.titleId, null, m -> { if (m.icon != null) Ui.tileIcon(tile, m.icon); HomeLayout.caption((TileInfo) c.getTag()); });
        return c;
    }

    private void workTile(View c) {
        TileInfo ti = (TileInfo) c.getTag();
        ti.work = true;
        ti.workJob = Ondevice.currentJob();
        ti.ov.setTag(Boolean.TRUE);
        View.OnClickListener sheet = Ui.clickFeedback(v -> { if (Ondevice.current(ti.workJob)) Ondevice.sheet(a); });
        c.setOnClickListener(sheet);
        ti.ov.setBackground(Ui.round(0xB3000000, a.dp(22), 0, 0));
        ti.ov.setVisibility(View.VISIBLE);
        ti.ring.setVisibility(View.VISIBLE);
        ti.pb.setVisibility(View.GONE);
        ti.badge.setVisibility(View.GONE);
        ti.ot.setEllipsize(null);
        ti.ot.setAutoSizeTextTypeUniformWithConfiguration(a.dp(10), Math.max(a.dp(11), Math.round(ti.ot.getTextSize())), 1, android.util.TypedValue.COMPLEX_UNIT_PX);
        ti.ot.setPadding(a.dp(12), a.dp(8), a.dp(12), 0);
        workTiles.add(ti);
        workTick();
    }

    public void workTick() {
        workUi.removeCallbacks(workRun);
        if (!a.resumed() || workTiles.isEmpty()) return;
        boolean demo = BuildConfig.DEBUG && Setting.SAMPLE_GAMES.get(a);   // the sample tiles: a made-up progress
        float p = demo ? (System.currentTimeMillis() / 150 % 100) / 100f : Ondevice.progress();
        String line = demo ? Tx.s(R.string.common_preparing) : Ondevice.progressLine();
        int state = demo ? Ondevice.TILE_RUNNING : Ondevice.tileState();
        for (TileInfo ti : workTiles) {   // the job's state on the ring: running (the arc), waiting (it goes round), paused (the arc stays, II), failed (full, red, !), done
            if (!demo && !Ondevice.current(ti.workJob)) continue;
            ti.ring.set(state == Ondevice.TILE_QUEUED ? -1f : state == Ondevice.TILE_FAILED || state == Ondevice.TILE_DONE ? 1f : p);
            ti.ring.look(state == Ondevice.TILE_FAILED ? Ui.col(a, R.color.bn_danger) : state == Ondevice.TILE_PAUSED ? 0xFFFFFFFF : ti.ring.baseColor(),
                    state == Ondevice.TILE_FAILED ? "!" : state == Ondevice.TILE_PAUSED ? "II" : null);
            ti.workLine = line;
            HomeLayout.caption(ti);
            ti.ot.setText(line + "\n" + Tx.s(R.string.home_tile_details));   // a hint that the tile opens the job's sheet
            ti.ring.setContentDescription(null);
        }
        if (groups != null && !demo) askTick();
        workUi.postDelayed(workRun, 700);
    }

    private boolean asking;
    private long askedAt;

    /** Keeps what Home says of the job's game ("You can play now") in step with what Play does (buildsFirst), every few seconds and off the main thread, as it reads files */
    private void askTick() {
        if (asking || android.os.SystemClock.elapsedRealtime() - askedAt < ASK_MS) return;
        Game g = Ondevice.jobGame();
        if (g == null) return;
        asking = true;
        new Thread(() -> {
            boolean asks = StartGame.buildsFirst(a, g);
            a.runOnUiThread(() -> { asking = false; askedAt = android.os.SystemClock.elapsedRealtime(); GroupsHome.asks(g, asks); });
        }, "nx-play-asks").start();
    }

    /** A controller or keyboard starts on the first game's tile (nothing happens in touch mode, where tiles take no focus); the first game is the selected one either way */
    private void startSelection(ViewGroup row) {
        if (gameBox != null) MainActivity.noFocusTint(gameBox);   // the tiles were made after the page was
        for (int k = 0; k < row.getChildCount(); k++)
            if (row.getChildAt(k).getTag() instanceof TileInfo) {
                View t = row.getChildAt(k);
                selectTile(t, false);
                if (a.getCurrentFocus() == null) t.requestFocus();
                return;
            }
    }

    /** Home's row: a sideways scroll over a line of tiles, in gameBox; returns the line. The tiles are as high as the row leaves room for, in the Card style's shape (the selected one grows) */
    private LinearLayout tileRow() {
        android.widget.HorizontalScrollView hs = new android.widget.HorizontalScrollView(a);
        hs.setHorizontalScrollBarEnabled(false);
        hs.setClipToPadding(false);
        hs.setClipChildren(false);
        hs.setOnTouchListener(a.popListener(hs));   // a tap on the empty part of the row pops a banana
        hs.setHorizontalFadingEdgeEnabled(true);   // a soft edge where more tiles are off screen
        hs.setFadingEdgeLength(a.dp(40));
        hs.setOverScrollMode(View.OVER_SCROLL_NEVER);
        // A tall window (a phone upright): one big tile in the middle, the next peeking in, the row centred in the space above the bottom bar (no text under the tiles; the tile's content description carries the name), and a swipe settles on a tile
        boolean tall = a.getResources().getConfiguration().screenWidthDp < 600 && a.getResources().getConfiguration().orientation == android.content.res.Configuration.ORIENTATION_PORTRAIT;
        final int tallSide = a.dp(Math.round(a.getResources().getConfiguration().screenWidthDp * 0.56f));
        LinearLayout row = new LinearLayout(a);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setClipChildren(false);
        row.setClipToPadding(false);
        int edge = tall ? (a.getResources().getDisplayMetrics().widthPixels - tallSide) / 2 : a.dp(14);
        row.setPadding(tall ? Math.min(a.dp(14), edge) : a.dp(14), 0, edge, 0);
        hs.addView(row, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT));
        if (tall) {
            gameBox.setGravity(Gravity.CENTER_VERTICAL);
            gameBox.setPadding(0, 0, 0, a.dp(64));
            gameBox.addView(hs, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.round(tallSide * 1.3f)));
            final Runnable[] snap = new Runnable[1];
            snap[0] = () -> {   // the tile nearest the middle is the selected one, and the row settles on it
                int mid = hs.getScrollX() + hs.getWidth() / 2, best = Integer.MAX_VALUE, to = hs.getScrollX();
                View pick = null;
                for (int k = 0; k < row.getChildCount(); k++) {
                    View c = row.getChildAt(k);
                    if (!(c.getTag() instanceof TileInfo)) continue;
                    int cc = c.getLeft() + c.getWidth() / 2, d = Math.abs(cc - mid);
                    if (d < best) { best = d; pick = c; to = cc - hs.getWidth() / 2; }
                }
                if (pick == null) return;
                selectTile(pick, false);
                if (Math.abs(to - hs.getScrollX()) > a.dp(2)) hs.smoothScrollTo(Math.max(0, to), 0);
            };
            hs.setOnScrollChangeListener((v, x, y, ox, oy) -> { hs.removeCallbacks(snap[0]); hs.postDelayed(snap[0], 140); });
        } else gameBox.addView(hs, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        final int style = HomeLayout.style(a);
        hs.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            int h = b - t, side = tall ? tallSide : Math.min(a.dp(180), Math.round(h * 0.68f));   // room above and below for the selected tile's growth
            int[] wh = HomeLayout.size(style, side);   // the card's shape (Card style): square, portrait or wide
            for (int k = 0; k < row.getChildCount(); k++) {
                View c = row.getChildAt(k);
                if (!(c.getTag() instanceof TileInfo)) continue;
                ViewGroup.LayoutParams p = c.getLayoutParams();
                if (p.width != wh[0] || p.height != wh[1]) { p.width = wh[0]; p.height = wh[1]; c.setLayoutParams(p); }
            }
            int pad = Math.max(a.dp(14), (r - l - wh[0]) / 2);   // room at both ends so the first and the last tile can stand in the middle
            if (row.getPaddingLeft() != pad || row.getPaddingRight() != pad) row.setPadding(pad, 0, pad, 0);
        });
        return row;
    }

    /** Add game: a round banana-yellow button (the plus of the dock's yellow), floating at the bottom right of Home */
    View addButton() {
        ImageView b = new ImageView(a);
        b.setImageDrawable(Ui.icon(a, R.drawable.ic_add, R.color.bn_on_banana));
        b.setPadding(a.dp(13), a.dp(13), a.dp(13), a.dp(13));
        b.setBackground(Ui.round(Ui.col(a, R.color.bn_banana), a.dp(999), 0, 0));
        b.setForeground(a.ring(999, false));
        b.setElevation(a.dp(4));
        b.setContentDescription(Tx.s(R.string.home_add_game));
        b.setTooltipText(Tx.s(R.string.home_add_game));
        b.setClickable(true);
        b.setFocusable(true);
        b.setOnClickListener(v -> a.addGame());
        return b;
    }

    private int layoutNow = HomeLayout.ROW;   // the layout Home was built in (Setting.HOME_LAYOUT, read at each refresh)

    /** The box Home's tiles go into, for the chosen layout: the sideways row, or the grid or the list (HomeLayout) */
    private ViewGroup homeBox() {
        layoutNow = HomeLayout.mode(a);
        groups = null;
        if (layoutNow == HomeLayout.GROUPS) {
            groups = new GroupsHome(a);
            groups.keep(Ondevice.queueButton());
            gameBox.addView(groups, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
            return groups;
        }
        return layoutNow == HomeLayout.ROW ? tileRow() : HomeLayout.container(a, gameBox, layoutNow);
    }

    private void addTile(ViewGroup row, View v) {
        if (groups != null) { groups.add(v); return; }
        if (layoutNow != HomeLayout.ROW) { HomeLayout.add(a, row, layoutNow, (FrameLayout) v); return; }
        int[] wh = HomeLayout.size(HomeLayout.style(a), a.dp(150));   // until the row's first layout sizes it
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(wh[0], wh[1]);
        if (row.getChildCount() > 0) lp.setMarginStart(a.dp(16));
        row.addView(v, lp);
    }

    /**
     * A game's artwork tile: its picture (or its letter on a colour) over the whole tile, rounded, no text. The name and state are in the dock's label (TileInfo);
     * a tap opens the game's page (GameSettings: settings, saves, storage, Play in its header), as does a long press. The view that gets the state (st) is kept
     * out of sight, with the "Why?" badge the check adds: Home shows neither
     */
    private FrameLayout artTile(String name, TextView st, LinearLayout meta, View.OnClickListener open) {
        FrameLayout c = new FrameLayout(a);
        TextView tile = Ui.tile(a, name, 64);
        tile.setTextSize(48);
        c.addView(tile, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        LinearLayout ov = new LinearLayout(a);   // the state over the picture (overlay)
        ov.setOrientation(LinearLayout.VERTICAL);
        ov.setGravity(Gravity.CENTER);
        ov.setVisibility(View.GONE);
        ProgressRing ring = new ProgressRing(a, Ui.col(a, R.color.bn_banana), true);   // while the game is being prepared: its progress on the dimmed picture, as an install on an icon
        ring.setVisibility(View.GONE);
        ov.addView(ring, new LinearLayout.LayoutParams(a.dp(64), a.dp(64)));
        TextView ot = Ui.text(a, "", 12, R.color.bn_on_leaf, 700);
        ot.setTextColor(android.graphics.Color.WHITE);
        ot.setGravity(Gravity.CENTER);
        ot.setPadding(a.dp(10), 0, a.dp(10), 0);
        ov.addView(ot);
        android.widget.ProgressBar pb = new android.widget.ProgressBar(a, null, android.R.attr.progressBarStyleHorizontal);
        pb.setIndeterminate(true);
        pb.setIndeterminateTintList(android.content.res.ColorStateList.valueOf(Ui.col(a, R.color.bn_banana)));
        LinearLayout.LayoutParams pl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(4));
        pl.setMargins(a.dp(14), a.dp(8), a.dp(14), 0);
        ov.addView(pb, pl);
        c.addView(ov, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        ProgressRing badge = new ProgressRing(a, Ui.col(a, R.color.bn_banana), false);   // a game that stays playable while something is checked or updated: a small ring in the corner
        badge.setBackground(Ui.round(0x99000000, a.dp(999), 0, 0));
        badge.setPadding(a.dp(4), a.dp(4), a.dp(4), a.dp(4));
        badge.setVisibility(View.GONE);
        FrameLayout.LayoutParams bl = new FrameLayout.LayoutParams(a.dp(32), a.dp(32), Gravity.TOP | Gravity.END);
        bl.setMargins(a.dp(10), a.dp(10), a.dp(10), a.dp(10));
        c.addView(badge, bl);
        meta.setVisibility(View.GONE);
        meta.addView(st);
        c.addView(meta);
        TileInfo info = new TileInfo(name, st, open);
        info.ov = ov; info.ot = ot; info.pb = pb; info.badge = badge; info.ring = ring;
        ov.setTag(null);
        c.setTag(info);
        c.setForeground(a.ring(22, true));
        c.setFocusable(true);
        c.setClickable(true);
        c.setContentDescription(name);
        c.setOnClickListener(v -> {
            if (moveId == null && ov.getVisibility() == View.VISIBLE && st.hasOnClickListeners()) st.performClick();
            else {
                Ui.feedback(v, android.view.HapticFeedbackConstants.CLOCK_TICK);
                open.onClick(v);
            }
        });   // a tile with something to do (Prepare, Fix the save folder) does it; a long press opens the page
        c.setOnLongClickListener(v -> { open.onClick(v); return true; });   // a game's tile: gameCard makes this the reorder menu
        c.setOnTouchListener((v, e) -> { if (e.getActionMasked() == android.view.MotionEvent.ACTION_DOWN) selectTile(c, false); return false; });   // a touch selects it (it grows) before the tap
        st.addTextChangedListener(new android.text.TextWatcher() {
            @Override public void beforeTextChanged(CharSequence a, int b, int d, int e) { }
            @Override public void onTextChanged(CharSequence a, int b, int d, int e) { }
            @Override public void afterTextChanged(android.text.Editable e) { c.post(() -> overlay(ov, ot, pb, badge, st)); }
        });
        overlay(ov, ot, pb, badge, st);
        return c;
    }

    private View gameCard(Game g) {
        TextView st = Ui.status(a, Tx.s(R.string.home_checking), R.color.bn_text_2);
        st.setTag(ST_HIDDEN);
        LinearLayout meta = new LinearLayout(a);
        meta.setOrientation(LinearLayout.VERTICAL);
        FrameLayout c = artTile(g.name, st, meta, v -> { if (moveId != null) tapMove(g); else a.manage(g); });   // in move mode a tap places the lifted game
        c.setOnLongClickListener(v -> { optionsMenu(g); return true; });   // the game's options
        TileInfo info = (TileInfo) c.getTag();
        info.id = g.orderId();
        info.g = g;
        TextView tile = (TextView) c.getChildAt(0);
        boolean ownCover = Covers.show(tile, g);   // the player's own cover wins over the game's icon
        File edition = Edition.control(a, g);
        GameMeta.loadControl(new File(g.gameDir), edition, ownCover ? null : g.titleId, edition == null && g.unnamed() ? g.titleId : null, m -> {   // no icon or name of its own: from the internet (NetIcons)
            if (m.icon != null && !ownCover) Ui.tileIcon(tile, m.icon);
            if (edition == null && Game.ownName(a, g, m.title)) {   // the cards are made again once, however many names came
                workUi.removeCallbacks(namesRun);
                workUi.postDelayed(namesRun, 300);
            }
            TileInfo ti = (TileInfo) c.getTag();
            ti.version = m.version;
            HomeLayout.caption(ti);   // the grid's and the list's second line
        });   // with the edition switch on, program 1's icon
        if (Profile.of(g.titleId) == null) {   // no profile in this APK: it cannot run here (Profile.missing says why); the page still has its folders, saves and Remove
            info.prep = false;
            state(st, Tx.s(R.string.common_not_in_this_app_version), R.color.bn_danger, 0);
            return c;
        }
        // The action a state needs (check sets its label and click); it is never shown as a button: the state chip, in the dock's label, runs it
        Ui.Action act = Ui.action(a, 0, "", Ui.Kind.PRIMARY, v -> a.launch(g));
        info.act = act;
        a.gameChecks.check(g, st, act, meta, info);
        return c;
    }

    /** No game yet: one line over the plain page; the round Add game button (always on Home) is how a game comes in */
    private View emptyHint() {
        TextView t = Ui.small(a, Tx.s(R.string.home_add_a_game_to_start));
        t.setGravity(Gravity.CENTER);
        t.setTextSize(15);
        return t;
    }

    // ---- Sample games (test builds): what Home looks like with games, without any ----

    private static final String[][] DEMO = {
            {"Mario Kart World", "Ready", "#2B6FD1"}, {"Donkey Kong Bananza", "Ready", "#E8A317"}, {"Zelda: Ocarina of Time", "Needs preparing", "#2E9D5B"},
            {"Pok\u00e9mon Pokopia", "You can play now \u00b7 Update available", "#C0392B"}, {"Star Fox", "Preparing\u2026", "#6C5CE7"}, {"Mario Tennis Fever", "Not in this app version", "#8A5A2B"},
            {"Splatoon Raiders", "You can play now \u00b7 updating shaders", "#D35400"}, {"Metroid Prime 4", "You can play now \u00b7 checking shaders", "#16A085"}};

    private void refreshDemo() {
        gameBox.removeAllViews();
        selectedTile = null;
        workTiles.clear();
        ViewGroup row = homeBox();
        for (String[] d : DEMO) {
            boolean bad = d[1].startsWith("Not"), ready = d[1].startsWith("Ready");
            TextView st = Ui.status(a, d[1], bad ? R.color.bn_danger : ready && !d[1].contains("update") ? R.color.bn_leaf : R.color.bn_accent);
            st.setTag(d[1].contains("ing shaders") ? ST_SOFT | ST_WORKING : ready && !d[1].contains("update") ? ST_HIDDEN : ready ? ST_SOFT : 0);   // sample tiles: the kind of state, as the real ones
            if (d[1].contains("updating shaders")) shaderProgress.put(st, 0.4f);
            FrameLayout c = artTile(d[0], st, new LinearLayout(a), v -> a.gameSettings(new Game(d[0].startsWith("Donkey") ? "040074A01BF12000" : "0000000000000000", d[0], "/sdcard/Download/demo/" + d[0], "/sdcard/Download/demo/pack")));   // the sample opens a real game page (the first sample has the APK's profile, so every tab shows)
            TileInfo info = (TileInfo) c.getTag();
            info.id = d[0];
            info.g = new Game("0000000000000000", d[0], "", "");
            info.prep = d[1].startsWith("Prepar") || d[1].startsWith("Needs");
            TextView tile = (TextView) c.getChildAt(0);
            tile.setBackground(Ui.round(android.graphics.Color.parseColor(d[2]), a.dp(22), 0, 0));
            tile.setTextColor(android.graphics.Color.WHITE);
            addTile(row, c);
            if (d[1].startsWith("Prepar")) workTile(c);   // the sample of a game being prepared: a ring that goes round
        }
        if (groups != null) { groups.done(null); return; }
        startSelection(row);
    }
}
