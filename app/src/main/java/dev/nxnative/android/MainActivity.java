package dev.nxnative.android;

import dev.nxnative.android.base.AdbControl;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.controllers.PadKeys;
import dev.nxnative.android.devices.DriverUi;
import dev.nxnative.android.devices.GpuGl;
import dev.nxnative.android.devices.NpuDevice;
import dev.nxnative.android.devices.NpuSettings;
import dev.nxnative.android.devices.NpuSetup;
import dev.nxnative.android.devices.ReadinessActivity;
import dev.nxnative.android.formats.PathUtil;
import dev.nxnative.android.home.AddGames;
import dev.nxnative.android.home.CoverUi;
import dev.nxnative.android.home.GameChecks;
import dev.nxnative.android.home.GameGrid;
import dev.nxnative.android.home.GameSettings;
import dev.nxnative.android.home.GroupsPage;
import dev.nxnative.android.home.GroupsSettings;
import dev.nxnative.android.home.HomeDock;
import dev.nxnative.android.home.NxConvertUi;
import dev.nxnative.android.home.SettingsPage;
import dev.nxnative.android.home.StartGame;
import dev.nxnative.android.library.CompanionFile;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameCopy;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.library.NetIcons;
import dev.nxnative.android.options.AdvancedPage;
import dev.nxnative.android.options.CheatsUi;
import dev.nxnative.android.options.ModsUi;
import dev.nxnative.android.play.GameReturn;
import dev.nxnative.android.play.Programs;
import dev.nxnative.android.play.ThorLowerScreen;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.prepare.PackUi;
import dev.nxnative.android.saves.SaveUi;
import dev.nxnative.android.saves.UsersUi;
import dev.nxnative.android.settings.Lsfg;
import dev.nxnative.android.settings.PadPanel;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.settings.ThorProfile;
import dev.nxnative.android.ui.BananaBackgroundView;
import dev.nxnative.android.ui.HintBar;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.PageTurn;
import dev.nxnative.android.ui.Sky;
import dev.nxnative.android.ui.Slant;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.ui.UiLook;
import dev.nxnative.android.ui.UiSound;
import dev.nxnative.android.updates.ExitWatch;
import dev.nxnative.android.updates.LogProvider;
import dev.nxnative.android.updates.ReleasePage;
import dev.nxnative.android.updates.ReportUi;
import dev.nxnative.android.updates.Updater;

import android.app.AlertDialog;
import android.content.ClipData;
import android.content.Intent;
import android.content.res.Configuration;
import android.net.Uri;
import android.os.Bundle;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * The launcher. Two pages in one activity (so every picker's result comes back here): Home, the short path to playing (pick your dump, prepare it, Play), and Settings
 * (the defaults of every game, GPU driver, folders, the Readiness check, the self-test, logs, the build), opened with the gear in Home's header; Back returns to Home.
 * <p>
 * Home: the All files access card while it is missing, a game being prepared (Ondevice: shown while there is a job), then the games, each a square tile (TileGrid) with its letter or icon, name,
 * state chip and warning badge, no button: a tap opens the game's page (GameSettings: its settings, saves, folders, Prepare again, removal; Play in its header);
 * a state that needs an action (Prepare, Pick it again) is done by tapping its chip. A controller works as in the in-game panel (PadFocus). With no game, a single card says what to do and has Add game. "Add game" takes a dump folder or .nup of any game this APK has a profile for
 * (Profile: one host per game), or a folder that holds several (all added, one summary: addAll): the best pack PackFind finds (the picked pack folder, the app's,
 * beside the game, &lt;id&gt;-work/&lt;any&gt; up to three folders above it) is used when it fits or only needs the automatic shader update, else the app offers to
 * prepare one on the phone (or a card with Prepare, from a folder of games). A game without a profile in this APK is refused with a sentence (Profile.missing),
 * never started.
 * <p>
 * Each page sits in one ScrollView over the drifting bananas, so it scrolls on any screen (the folded phone's outer display, landscape, a split window), at a
 * readable width, centered on a wide window. The activity handles rotation itself (configChanges), so a size change builds the page again (onConfigurationChanged).
 */
public final class MainActivity extends HomeScreen {
    public static final int PICK_GAME = 1, PICK_DLL = 3, PICK_DRIVER = 4, PICK_NUP = 5, PICK_NUP_HERE = 6, PICK_BG = 7, PICK_SND = 8;
    public static final int RELINK_NUP = 112, RELINK_NUP_HERE = 113;

    public final StartGame starter = new StartGame(this);
    public final SettingsPage settings = new SettingsPage(this);
    public final HomeDock dock = new HomeDock(this);
    private BananaBackgroundView bananas;   // the drifting starfield behind the screen
    private boolean resumed, settingsPage;
    private boolean usersFromSettings;
    private boolean usersPage;   // the Users page (UsersUi) in place of Home
    private String usersEdit;   // the player whose own page it shows, else the page of all players
    private boolean advancedOpen;   // the Advanced page (AdvancedPage) is open over Settings or a game's page
    private String advancedTitleId, advancedName;   // its game (null: Settings' page for every game)
    private Game settingsGame;   // the game whose settings page shows (GameSettings), else null
    private long settingsPlayedMs;
    private boolean returningFromPlay;
    public final NxConvertUi nx = new NxConvertUi(this);
    public final AddGames addGames = new AddGames(this);
    public final ReportUi reports = ReportUi.of(this);
    public final GameChecks gameChecks = new GameChecks(this);
    public final GameGrid grid = new GameGrid(this);
    private static boolean bundledCompanions;   // CompanionFile.installBundled started in this process
    private static boolean bundledDrivers;   // ThorProfile.ensureBundled started in this process

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Logs.init(this);   // DM_LOG in env.txt: the launcher's info lines in logcat (default none)
        if (saved == null && ThorLowerScreen.moveToTop(this)) return;   // the Thor: opened on the lower screen, Home starts again on the top one
        ReportService.resume(this);
        NxConvertService.cleanInterrupted(this);
        if (!bundledCompanions && ThorLowerScreen.presentationDisplay(this) != null) {   // once per process, two screens only: the APK's companion packages
            bundledCompanions = true;
            android.content.Context app = getApplicationContext();
            new Thread(() -> CompanionFile.installBundled(app), "companion-bundled").start();
        }
        if (!bundledDrivers) {   // once per process: the APK's Turnip builds on Adreno phones (ThorProfile.ensureBundled)
            bundledDrivers = true;
            android.content.Context app = getApplicationContext();
            new Thread(() -> {
                try {
                    ThorProfile.ensureBundled(app);
                    // The settings page can open while an updated driver is still unpacking.
                    runOnUiThread(() -> { if (!isFinishing() && !isDestroyed()) gameSettingsAgain(); });
                }
                catch (IOException e) { android.util.Log.e("nxnative", "Bundled drivers: " + e); }
            }, "thor-drivers").start();
        }
        addGames.restore(saved);
        if (saved != null) {
            settingsPage = saved.getBoolean("settings");
            nx.restore(saved);
            pendingSave = saved.getBundle("save_pick");
            pendingMod = saved.getBundle("mod_pick");
        }
        if (saved != null && saved.getString("game_settings") != null)   // a fold or unfold makes the activity again: the game's settings page stays open
            for (Game g : Game.load(this)) if (g.gameDir.equals(saved.getString("game_settings"))) { settingsGame = g; break; }
        FrameLayout frame = new FrameLayout(this);
        bananas = new BananaBackgroundView(this);
        getWindow().setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(Ui.col(this, R.color.bn_bg)));
        frame.addView(bananas, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        bananas.setOnPop(() -> {   // a burst star: counted, a light tick, and Settings' counter if it shows
            long n = Prefs.addBananaPopped(this);
            bananas.performHapticFeedback(android.view.HapticFeedbackConstants.CLOCK_TICK);
            settings.popped(n);
        });
        bananas.setLook(Setting.BACKGROUND.get(this));
        getWindow().setDecorFitsSystemWindows(false);   // the page reaches under the bars; only Ui.page said so, and the Overhaul pages are not made by it (purple bars before Android 15)
        setContentView(frame);
        frame.getViewTreeObserver().addOnGlobalFocusChangeListener((o, n) -> {
            if (n == null) return;
            if (!n.isInTouchMode()) UiSound.tick(this);   // a controller or keyboard moves the focus
            if (GameGrid.tile(n)) grid.selectTile(n);   // the focused tile grows and the dock says what it is
            hintUpdate();
        });   // a controller or keyboard moves the focus
        PadFocus.watch(getWindow());   // a controller: the focus frame (PadFocus)
        if (Setting.UI_SOUNDS.get(this)) UiSound.init(this);   // ready before the first press
        build();
        if (saved == null) { setIntent(gated(getIntent())); fromIntent(getIntent()); GameReturn.back(this, getIntent()); }   // start() reads no_pause from getIntent() too; GameReturn: Home made anew by the app's icon while a game runs
        resumeImport();
        GameCopy.resume(this);
        GpuGl.probe(this, () -> { if (!isFinishing() && settingsGame != null) gameSettingsAgain(); });   // the GPU's name and, before any readiness check, the system driver's facts for the recommendations
        Updater.changed = this::updatesChanged;
        Updater.onStart(this);   // the release app: a newer release on GitHub opens the update popup (once per process start: not on a resume or a rotation)
    }

    @Override protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putBoolean("settings", settingsPage);
        addGames.save(out);
        nx.save(out);
        if (pendingSave != null) out.putBundle("save_pick", pendingSave);
        if (pendingMod != null) out.putBundle("mod_pick", pendingMod);
        if (settingsGame != null) out.putString("game_settings", settingsGame.gameDir);
    }

    @Override protected void onDestroy() {
        addGames.stop();
        nx.close();
        for (AlertDialog dialog : new ArrayList<>(saveDialogs)) dialog.dismiss();
        super.onDestroy();
    }

    /** Rotation, a window resize: the same page again */
    @Override public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        ThorLowerScreen.keepOnTop(this);   // the Thor: Home moved to the lower screen is sent back to the top one
        int y = settingsGame != null ? scrollY() : 0;
        build();
        if (settingsGame != null) scrollTo(y);
        if (resumed) { onResumeViews(); if (onHome()) Ondevice.resume(this); }
    }

    /** Home shows (not Settings, not a game's settings page) */
    public void clearHome() { dock.clear(); grid.clear(); }
    public void background(int look) { bananas.setLook(look); }

    public boolean onHome() { return !settingsPage && !usersPage && settingsGame == null; }
    public Game currentGame() { return settingsGame; }

    /** No installer hand-off while a game is about to take the screen or Home is in the background. */
    @Override public boolean canInstall() { return resumed && !returningFromPlay; }
    @Override public boolean checking() { return gameChecks.checking(); }
    @Override public boolean preparing() { return Ondevice.busy(this) || PackUi.busy(); }
    @Override public void openWork(Game g) { GameSettings.openWork(this, g); }
    @Override public boolean homeForeground() { return resumed && onHome() && !advancedOpen; }

    /** Home ↔ Settings */
    /** The Advanced page in place of the current one (AdvancedPage); Back returns to it */
    @Override public void openAdvanced(String titleId, String name) {
        advancedOpen = true;
        advancedTitleId = titleId;
        advancedName = name;
        build();
    }

    private void closeAdvanced() {
        advancedOpen = false;
        build();
        if (resumed) onResumeViews();
    }

    /** The Users page: the players as round pictures (UsersUi); Back returns to where it was opened */
    public void openUsers() {
        usersFromSettings = settingsPage;
        advancedOpen = false;
        settingsPage = false;
        settingsGame = null;
        usersPage = true;
        usersEdit = null;
        Ondevice.pause(this);
        build();
        if (resumed) onResumeViews();
    }

    @Override public void leaveUsers() { page(usersFromSettings); }

    /** UsersUi: a player's own page, back to all players, a changed player (the dock's picture), the page built again */
    @Override public void usersEdit(String uid) { usersEdit = uid; build(); }
    @Override public void usersBack() { usersEdit = null; build(); }
    @Override public void userChanged() { dock.styleUserButton(); }
    @Override public void rebuildUsers() { build(); }

    public void page(boolean settings) {
        advancedOpen = false;
        this.settings.settingsOpen = -1;
        boolean wasUsers = usersPage;
        usersPage = false;
        usersEdit = null;
        if (!wasUsers && settingsPage == settings && settingsGame == null) return;
        settingsPage = settings;
        settingsGame = null;
        if (settings) Ondevice.pause(this);   // the job's tile is on Home only: no updates while Settings shows
        build();
        if (resumed) { onResumeViews(); if (!settings) Ondevice.resume(this); }
    }

    /** A game's settings page (a tap on its tile, GameSettings): a full page in place of Home; Back returns to Home */
    public void gameSettings(Game g) {
        advancedOpen = false;
        nx.reset();
        settingsGame = g;
        settingsPage = false;
        if (!Ui.groups() || !Ondevice.shows(g)) Ondevice.pause(this);   // the Groups page of a game that is getting ready follows its job
        build();
        if (resumed) onResumeViews();
    }

    /** The game's settings page again after a choice changed its rows, scrolled where it was */
    public void gameSettingsAgain() {
        if (settingsGame == null) return;
        int y = scrollY();
        View f = getCurrentFocus();
        int at = f == null ? -1 : PadFocus.focusables(pageRoot()).indexOf(f);   // a controller's focus stays on the same row after the page is built again
        build();
        scrollTo(y);
        if (at >= 0 && !pageRoot().isInTouchMode()) pageRoot().post(() -> { java.util.ArrayList<View> l = PadFocus.focusables(pageRoot()); if (at < l.size()) l.get(at).requestFocus(); });
    }

    private View pageRoot() { return bananas.getParent() instanceof View ? (View) bananas.getParent() : bananas; }

    /** A controller: B goes back one level (a game's page or Settings to Home), L1 / R1 go to the tab at that side; the rest is Android's focus (D-pad, A) */
    @Override public boolean dispatchKeyEvent(KeyEvent raw) {
        KeyEvent e = PadKeys.joyKey(raw, false);
        int k = e.getKeyCode();
        if (PadFocus.isBack(k) && (settingsPage || usersPage || settingsGame != null || advancedOpen)) {
            if (e.getAction() == KeyEvent.ACTION_UP) onBackPressed();
            return true;
        }
        if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0 && (k == KeyEvent.KEYCODE_BUTTON_A || k == KeyEvent.KEYCODE_DPAD_CENTER || k == KeyEvent.KEYCODE_ENTER) && getCurrentFocus() != null) UiSound.press(getCurrentFocus());
        boolean once = e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0;
        if (grid.moving() && onHome() && grid.moveKey(e)) return true;
        if (grid.groups != null && onHome() && !advancedOpen && grid.groups.key(e)) { if (once && !isMove(k)) UiSound.select(this); return true; }
        if (k == KeyEvent.KEYCODE_BUTTON_X && onHome() && !advancedOpen) {   // Hold X: the focused game's options, as a long press
            View f = getCurrentFocus();
            if (GameGrid.gameTile(f)) {
                if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 1) f.performLongClick();
            }
            return true;   // elsewhere on Home X does nothing: Android's fallback made it a click (a held X on Add game opened the file picker)
        }
        if (k == KeyEvent.KEYCODE_BUTTON_Y && !settingsPage && !usersPage && settingsGame == null && !advancedOpen) {   // Home: the focused game's reorder menu, as a long press
            View f = getCurrentFocus();
            if (GameGrid.gameTile(f)) {
                if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) f.performLongClick();
            }
            return true;   // elsewhere Y does nothing: Android's fallback made it Back, which closed the app from the top bar or Add game
        }
        if (groupsPage != null && groupsPage.key(e)) { if (once) UiSound.select(this); return true; }
        int side = PadFocus.tabStep(k);
        if (side != 0) { if (once) turnTab(side, true); return true; }
        return super.dispatchKeyEvent(e);
    }

    /** L / R, or a finger's swipe: the tab at that side (-1 left, +1 right) of Home, Settings or a game's page */
    private boolean turnTab(int side, boolean pad) {
        int step = getResources().getConfiguration().getLayoutDirection() == View.LAYOUT_DIRECTION_RTL ? -side : side, to = SettingsPage.settingsGroup + step;
        if (advancedOpen || grid.moving()) return false;
        if (onHome()) { if (grid.groups == null || !grid.groups.turn(step, pad)) return false; }
        else if (settingsPage && groupsPage != null && to >= 0 && to < GroupsSettings.SECTIONS) { SettingsPage.settingsGroup = to; build(); }
        else if (settingsGame != null && GameSettings.stepTab(settingsGame, step)) gameSettingsTop();
        else return false;
        UiSound.tick(this);
        return true;
    }

    private static boolean isMove(int k) { return k >= KeyEvent.KEYCODE_DPAD_UP && k <= KeyEvent.KEYCODE_DPAD_RIGHT; }

    private float tapX, tapY;
    private long tapAt;
    private boolean swipes;   // the finger may turn a tab: alone, and not on something that itself moves sideways

    /** The select sound (UiSound) for a tap that lands on something with a click action: a touch that goes nowhere, or a scroll, is silent */
    @Override public boolean dispatchTouchEvent(android.view.MotionEvent e) {
        int a = e.getActionMasked();
        if (a == android.view.MotionEvent.ACTION_DOWN) { tapX = e.getRawX(); tapY = e.getRawY(); tapAt = e.getEventTime(); swipes = !sideways(getWindow().getDecorView(), tapX, tapY); }
        else if (a == android.view.MotionEvent.ACTION_POINTER_DOWN) swipes = false;
        else if (a == android.view.MotionEvent.ACTION_UP) {
            float slop = android.view.ViewConfiguration.get(this).getScaledTouchSlop();
            boolean tap = Math.abs(e.getRawX() - tapX) <= slop && Math.abs(e.getRawY() - tapY) <= slop && e.getEventTime() - tapAt < android.view.ViewConfiguration.getLongPressTimeout();
            if (tap) UiSound.press(clickableAt(getWindow().getDecorView(), e.getRawX(), e.getRawY()));
            int side = swipes ? PadPanel.swipe(e.getRawX() - tapX, e.getRawY() - tapY, e.getEventTime() - tapAt, dp(SWIPE)) : 0;
            if (side != 0 && turnTab(side, false)) {   // what lay under the finger is not pressed
                android.view.MotionEvent off = android.view.MotionEvent.obtain(e);
                off.setAction(android.view.MotionEvent.ACTION_CANCEL);
                super.dispatchTouchEvent(off);
                off.recycle();
                return true;
            }
        }
        return super.dispatchTouchEvent(e);
    }

    private static final int SWIPE = 56;

    /** Whether a slider or a row that scrolls sideways is there */
    private static boolean sideways(View v, float x, float y) {
        int[] at = new int[2];
        v.getLocationOnScreen(at);
        if (v.getVisibility() != View.VISIBLE || x < at[0] || y < at[1] || x >= at[0] + v.getWidth() || y >= at[1] + v.getHeight()) return false;
        if (v instanceof android.widget.AbsSeekBar || v instanceof android.widget.HorizontalScrollView) return true;
        if (v instanceof ViewGroup g) for (int i = 0; i < g.getChildCount(); i++) if (sideways(g.getChildAt(i), x, y)) return true;
        return false;
    }

    private static View clickableAt(View v, float x, float y) {
        int[] at = new int[2];
        v.getLocationOnScreen(at);
        if (v.getVisibility() != View.VISIBLE || x < at[0] || y < at[1] || x >= at[0] + v.getWidth() || y >= at[1] + v.getHeight()) return null;
        if (v instanceof ViewGroup) {
            ViewGroup g = (ViewGroup) v;
            for (int i = g.getChildCount() - 1; i >= 0; i--) { View hit = clickableAt(g.getChildAt(i), x, y); if (hit != null) return hit; }
        }
        return v.hasOnClickListeners() && v.isEnabled() ? v : null;   // a view that is only "clickable" (a card with no action) is silent
    }

    /** The game's page at its top (another tab) */
    @Override public void gameSettingsTop() { if (settingsGame != null) build(); }

    /** The page's ScrollView (Ui.page: the first view above the bananas) */
    private android.widget.ScrollView pageScroll() {
        FrameLayout frame = (FrameLayout) bananas.getParent();
        for (int i = 1; i < Math.min(3, frame.getChildCount()); i++) if (frame.getChildAt(i) instanceof android.widget.ScrollView s) return s;   // the Groups look has its sky in between
        return null;
    }
    public GroupsPage groupsPage;   // a page in the Groups look, else null
    private android.widget.ScrollView splitScroll;   // the right pane of a split page (newPane), else null
    private int scrollY() { android.widget.ScrollView s = splitScroll != null ? splitScroll : pageScroll(); return s == null ? 0 : s.getScrollY(); }
    private void scrollTo(int y) { android.widget.ScrollView s = splitScroll != null ? splitScroll : pageScroll(); if (s != null && y > 0) s.post(() -> s.scrollTo(0, y)); }

    /** The right pane of a split page: a column in its own scroll view beside the left column in body; returns the column */
    public LinearLayout newPane(LinearLayout body) {
        Ui.PadScroll sv = new Ui.PadScroll(this) {
            /** Down past the last row stays on it: Android's search went on to the left column (Settings' list, a game's tabs), off the rows being read */
            @Override public View focusSearch(View focused, int dir) {
                View n = super.focusSearch(focused, dir);
                if (dir != View.FOCUS_DOWN || n == null) return n;
                for (android.view.ViewParent p = n.getParent(); p != null; p = p.getParent()) if (p == this) return n;
                return focused;
            }
        };
        sv.room = dp(HintBar.ROOM_DP);   // the page ends right above the navigation bar, under the hint bar
        sv.setClipToPadding(false);
        sv.setVerticalScrollBarEnabled(false);
        sv.setOverScrollMode(View.OVER_SCROLL_NEVER);
        LinearLayout pane = new LinearLayout(this);
        pane.setOrientation(LinearLayout.VERTICAL);
        pane.setPadding(0, dp(4), dp(4), dp(HintBar.ROOM_DP + 4));   // room for the last row to scroll clear of the hint bar
        sv.addView(pane, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
        lp.setMarginStart(dp(16));
        body.addView(sv, lp);
        splitScroll = sv;
        return pane;
    }

    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() {
        if (!onHome() || grid.moving() || advancedOpen) UiSound.back(this);   // on Home it leaves the app
        if (ReleasePage.back(this)) return;   // the release page over Home
        if (grid.moving()) { grid.endMove(false); return; }   // a lifted game goes back to its place
        if (advancedOpen) closeAdvanced();
        else if (usersPage) { if (usersEdit != null) usersBack(); else leaveUsers(); }
        else if (settingsPage && settingsGame == null && settings.settingsOpen >= 0 && groupsPage == null && getResources().getConfiguration().screenWidthDp < 600) { settings.settingsOpen = -1; build(); }   // a section back to the list
        else if (groupsPage != null) groupsPage.back.run();
        else if (settingsPage || settingsGame != null) page(false);
        else super.onBackPressed();
    }

    /** (Re)builds the current page above the bananas (Ui.page: the same gutter, width and header spacing as every screen; a game's settings page wider on a wide window, for its rail) */
    public void build() {
        FrameLayout frame = (FrameLayout) bananas.getParent();
        PageTurn turn = PageTurn.leave(frame, pageArt());
        if (!onHome()) grid.leave();   // a lifted game is put back when Home is left
        boolean wide = getResources().getConfiguration().screenWidthDp >= 600;
        boolean home = settingsGame == null && !settingsPage && !usersPage;   // Home never scrolls up or down: its games are one row that scrolls sideways
        if (!home) grid.rememberSelection();
        splitScroll = null;
        groupsPage = null;
        modsRow = null;
        Ui.Setting.hush = false;
        // A wide window (a phone sideways, a tablet): Home, a game's page and Settings are full width and the page itself does not scroll; the two pages are a left column
        // (back, the game or "Settings", the list of sections) and a right pane that scrolls on its own (newPane). The Advanced switches page keeps the scrolling page
        grid.groups = null;
        LinearLayout content;
        if (!advancedOpen && (home || settingsGame != null || settingsPage && !usersPage) && Ui.groups()) {   // Groups draws to the screen's edges
            content = new LinearLayout(this);
            content.setOrientation(LinearLayout.VERTICAL);
            frame.addView(content, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        }
        else {
            if (Ui.groups()) frame.addView(new Sky(this, true), new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
            content = home || wide && !advancedOpen && !usersPage ? Ui.page(this, frame, 4000, false, true) : Ui.page(this, frame, 640);
        }
        settings.clearCounter();
        if (settingsGame != null) for (Game x : Game.load(this)) if (x.gameDir.equals(settingsGame.gameDir)) { settingsGame = x; break; }   // its folders as they are now (Folders, Import pack)
        if (advancedOpen) { clearHome(); settings.hide(); AdvancedPage.build(this, content, advancedTitleId, advancedName, this::closeAdvanced); }
        else if (settingsGame != null) {
            clearHome();
            settings.hide();
            settingsPlayedMs = Prefs.playedMs(this, settingsGame.titleId);
            GameSettings.build(this, content, settingsGame, this::gameSettingsAgain, () -> page(false));
        }
        else if (usersPage) { clearHome(); settings.hide(); UsersUi.build(this, content, usersEdit); }
        else if (settingsPage) settings.buildSettings(content);
        else dock.buildHome(content);
        if (groupsPage != null) splitScroll = groupsPage.scroll;
        hint = groupsPage != null ? null : new HintBar(this);   // its buttons carry their letters themselves
        FrameLayout.LayoutParams hl = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        hl.bottomMargin = dp(12);
        if (hint != null) hint.setOnApplyWindowInsetsListener((v, in) -> {   // above the navigation bar: over it the gesture handle ran through the hints
            hl.bottomMargin = in.getInsets(android.view.WindowInsets.Type.navigationBars()).bottom + dp(6);
            v.setLayoutParams(hl);
            return in;
        });
        if (hint != null) frame.addView(hint, hl);
        turn.enter(this::pageArt);
        hintUpdate();
        bananaTaps(frame);
        noFocusTint(frame);
        if (settingsGame != null || settingsPage || usersPage || advancedOpen) frame.post(() -> {   // a controller: the focus starts on the page's selected tab, else its first row (Home: selectTile)
            View v = groupsPage == null ? null : PadFocus.first(PadFocus.focusables(groupsPage.scroll));
            if (v == null) v = PadFocus.first(PadFocus.focusables(frame));
            if (v == null) return;
            v.setFocusedByDefault(true);   // in touch mode the first D-pad press lands here too (ViewRootImpl.leaveTouchMode), not on whatever is first on the screen
            if (frame.isInTouchMode() || getCurrentFocus() != null && frame.hasFocus()) return;
            v.requestFocus();
        });
    }

    /**
     * A controller or keyboard gives the focus to the outermost view that takes it (a page's scroll view), and Android paints the whole screen with its focus
     * highlight: a yellow tint. The pages draw their own banana ring on tiles and rows, so the default highlight is off everywhere, and the scroll views that
     * only hold the page (they never take a tap) leave the focus to the tiles and rows
     */
    public static void noFocusTint(View v) {
        v.setDefaultFocusHighlightEnabled(false);
        if (v instanceof android.widget.ScrollView || v instanceof android.widget.HorizontalScrollView) v.setFocusable(false);
        if (v instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) v).getChildCount(); i++) noFocusTint(((ViewGroup) v).getChildAt(i));
    }

    /**
     * A tap on the page where nothing is (no button, no card, no text row with a background) pops the banana behind it (BananaBackgroundView.popAt). The page's
     * ScrollView gets only the touches no child took, and this never takes one: scrolling goes on, and a drag is not a tap.
     */
    private void bananaTaps(FrameLayout frame) {
        android.widget.ScrollView scroll = pageScroll();
        if (scroll == null) return;
        scroll.setOnTouchListener(popListener(scroll));
    }

    /**
     * The touch listener that pops a banana at a tap where nothing is: on the page's scroll view, and on Home's sideways row, which covers the page and takes
     * every touch (it is a scroll view too). It never takes a touch itself: scrolling goes on, and a drag is not a tap
     */
    public View.OnTouchListener popListener(ViewGroup root) {
        final float slop = android.view.ViewConfiguration.get(this).getScaledTouchSlop();
        final float[] down = new float[3];   // x, y, whether a tap may still follow (1)
        return (v, e) -> {
            switch (e.getActionMasked()) {
                case android.view.MotionEvent.ACTION_DOWN:
                    down[0] = e.getX(); down[1] = e.getY(); down[2] = emptyAt(root, e.getX(), e.getY()) ? 1 : 0;
                    break;
                case android.view.MotionEvent.ACTION_MOVE:
                    if (Math.abs(e.getX() - down[0]) > slop || Math.abs(e.getY() - down[1]) > slop) down[2] = 0;
                    break;
                case android.view.MotionEvent.ACTION_UP:
                    if (down[2] == 1 && e.getEventTime() - e.getDownTime() < android.view.ViewConfiguration.getLongPressTimeout()) {
                        int[] a = new int[2], b = new int[2];
                        v.getLocationInWindow(a);
                        bananas.getLocationInWindow(b);
                        bananas.popAt(e.getX() + a[0] - b[0], e.getY() + a[1] - b[1]);
                    }
                    down[2] = 0;
                    break;
                default:
                    down[2] = 0;
            }
            return false;
        };
    }

    /** No view with a background (a card, a row, a button) is at this point of the scroll view: the bananas show there */
    private static boolean emptyAt(ViewGroup root, float x, float y) {
        for (int i = root.getChildCount() - 1; i >= 0; i--) {
            View c = root.getChildAt(i);
            float cx = x + root.getScrollX() - c.getLeft(), cy = y + root.getScrollY() - c.getTop();
            if (cx < 0 || cy < 0 || cx >= c.getWidth() || cy >= c.getHeight() || c.getVisibility() != View.VISIBLE) continue;
            if (c.getBackground() != null) return false;
            if (c instanceof ViewGroup && !emptyAt((ViewGroup) c, cx, cy)) return false;
        }
        return true;
    }

    private Slant pageArt() { return groupsPage != null ? groupsPage.art : grid.groups != null ? grid.groups.hero : null; }

    /** A check stored its results (Updater.changed): the dot, and the Updates rows when Settings shows */
    private void updatesChanged() {
        if (settingsPage && settingsGame == null) Updater.seen(this);
        dock.refreshUpdateDot();
        settings.updatesChanged();
    }

    /** A banana ring (focused, or selected when withSelected) over a view, and a dim wash while it is pressed */
    public android.graphics.drawable.Drawable ring(int radiusDp, boolean withSelected) {
        android.graphics.drawable.StateListDrawable s = new android.graphics.drawable.StateListDrawable();
        android.graphics.drawable.Drawable on = Ui.round(0, dp(radiusDp), Ui.col(this, R.color.bn_banana_deep), Ui.dp(this, 3.5f));
        s.addState(new int[]{android.R.attr.state_focused}, on);
        if (withSelected) s.addState(new int[]{android.R.attr.state_selected}, on);
        s.addState(new int[]{android.R.attr.state_pressed}, Ui.round(0x22000000, dp(radiusDp), 0, 0));
        return s;
    }

    @Override public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (focus) settings.refreshSettings();   // back from a dialog (GPU driver, Folders, …)
    }

    @Override protected void onNewIntent(Intent i) {
        super.onNewIntent(i);
        if (GameReturn.back(this, i)) return;   // the app's icon while a game runs: back to the game, not Home (the icon brought Home's task forward; the game's own task waits behind it)
        fromIntent(i);
    }

    /** adb: am start -n dev.nxnative.android/.MainActivity --es game <game folder> [--es pack <pack folder>] [--es save <save folder>] [--ez run true] adds the game without
     *  the pickers (platform/android/TESTING.md); --es add_game <folder or .nup> takes Add game's own path instead (gamePicked: all of a folder's games added, Prepare asked); save is the save folder Folders would pick for it (test runs of a play or release app keep away from the user's saves/<id>) */
    private void fromIntent(Intent i) {
        i = gated(i);
        if ((settingsPage || settingsGame != null) && (i.hasExtra("game") || i.hasExtra("add_game") || i.hasExtra("ondevice_dump") || i.hasExtra("ondevice_pause"))) page(false);   // these act on Home's cards
        Ondevice.fromIntent(this, i);   // --es ondevice_dump <dump folder> [--ez ondevice_start true] (Ondevice)
        DriverUi.fromIntent(this, i);   // --es gpu_driver_zip <zip> / --es gpu_driver <name | system>
        if (!BuildConfig.NX_LIVE && i.getBooleanExtra("release_page_sample", false)) Updater.popup(this, ReleasePage.sample(this));   // test builds: --ez release_page_sample true shows the release page with a sample body
        PackUi.fromIntent(this, i);   // test app: --es pack_title <id> --es pack_export <folder> | --es pack_import <zip or folder>
        String fg = i.getStringExtra("frontend_game");   // FrontendLaunch: a game it could not start at once
        if (fg != null) { starter.fromFrontend(new File(fg), i.getIntExtra(Programs.PROGRAM, 0)); return; }
        addGames.fromIntent(i);
    }

    /** The intent without its adb control extras (AdbControl) while Prefs.adbControl refuses them: MainActivity is exported, so any app may send them (a toast and a
     *  log line say that some were dropped). Ported from Anka Native 0.2.2 (EddizEge, MIT; its issue #7) */
    private Intent gated(Intent i) {
        if (i == null || Prefs.adbControl(this)) return i;
        List<String> asked = AdbControl.asked(i::hasExtra);
        if (asked.isEmpty()) return i;
        android.util.Log.w("nxnative", "launcher intent from " + getReferrer() + " with " + asked + " ignored: ADB control is off (Settings › Help › ADB control)");
        Toast.makeText(this, Tx.s(R.string.home_a_command_from_another_app), Toast.LENGTH_LONG).show();
        Intent out = new Intent(i);
        for (String k : asked) out.removeExtra(k);
        return out;
    }

    @Override protected void onResume() {
        super.onResume();
        Ui.hideNavigation(getWindow());
        resumed = true;
        GameReturn.homeInRecents(this, true);   // Home's card in Recents again (a game's screen leaves it out while it shows: one card, the game's)
        addGames.resumeAccess();
        // A game may have requested new shaders even when its tile was fully checked before Play.
        if (grid.showing() && (returningFromPlay || !Game.sameList(Game.load(this), grid.games) || NetIcons.due())) refresh();   // due: a missing picture is looked for again
        returningFromPlay = false;
        if (settingsGame != null && !advancedOpen && settingsPlayedMs != Prefs.playedMs(this, settingsGame.titleId)) gameSettingsAgain();
        onResumeViews();
        Ondevice.resume(this);
        Updater.resume(this);   // back from "Install unknown apps" with an update download waiting
        ExitWatch.resume(this);
        modTick();
        gameChecks.sampleTick();
        gameChecks.updateTick();   // a game that ended unexpectedly: "The game stopped unexpectedly", once (and every 2 s while a game runs and Home shows)
    }

    private void onResumeViews() {
        dock.resume();
        if (grid.groups != null) grid.groups.look();
        bananas.setRunning(true);
        settings.refreshSettings();
        grid.workTick();
    }

    /** The bananas stop while the screen is covered (a game, the self-test, settings) or off */
    @Override protected void onPause() {
        resumed = false;
        nx.pause();
        UsersUi.commitName(this);
        bananas.setRunning(false);
        Ondevice.pause(this);
        ExitWatch.pause();
        gameChecks.pause();
        super.onPause();
    }

    @Override public void modTick() { gameChecks.modTick(); }
    @Override public void verifyTick() { gameChecks.verifyTick(); }

    /** The line of games that wait changed (Ondevice) */
    @Override public void lineChanged() { if (grid.groups != null) grid.groups.lineChanged(); }

    public int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    @Override public void refresh() { grid.refresh(); }

    // ---- The hint bar: the buttons that work now (HintBar), at the bottom of every page ----
    private HintBar hint;

    public void hintUpdate() {
        if (hint == null) return;
        boolean pad = HintBar.hasPad(this);
        if (grid.groups != null) hint.set();   // its buttons say what they do
        else if (grid.moving()) {
            if (pad) hint.set(new String[] {"\u2194", Tx.s(R.string.hint_move)}, new String[] {"A", Tx.s(R.string.hint_place)}, new String[] {"B", Tx.s(R.string.hint_cancel)});
            else hint.set(new String[] {null, Tx.s(R.string.hint_tap_move)});
        } else if (onHome()) {
            View f = getCurrentFocus();
            boolean onTile = f != null && GameGrid.tile(f);
            if (grid.games.isEmpty()) { if (pad) hint.set(new String[] {"A", Tx.s(R.string.home_add_game)}); else hint.set(); }
            else if (pad && onTile) hint.set(new String[] {"A", Tx.s(R.string.hint_open)}, new String[] {"X", Tx.s(R.string.hint_options_hold)});
            else hint.set();
        } else if (pad) hint.set(new String[] {"A", Tx.s(R.string.hint_select)}, new String[] {"B", Tx.s(R.string.hint_back)});
        else hint.set();
    }

    /** The game's Manage sheet, also from its progress card while it is being prepared (Ondevice) */
    @Override public void manageGame(Game g) { manage(g); }

    /** The optional shader update from the game's page: Home, then Prepare (Ondevice asks first and says what it will make) */
    public void updateShaders(Game g) { page(false); Ondevice.prepareShaders(this, new File(g.gameDir), true); }

    /** The optional "Prepare shaders" of a game that starts with no library (GameSettings): Home, then Prepare shaders for the whole set (Ondevice asks first and says what it will make) */
    public void prepareShaders(Game g) { page(false); Ondevice.prepareShaders(this, new File(g.gameDir), false); }

    /** A game's page (a tap or long press on its tile; GameSettings): its settings, saves and storage under tabs, Play in its header */
    public void manage(Game g) { GameSettings.open(this, g); }

    @Override public boolean needAccess(File game) { return addGames.needAccess(game); }
    @Override public boolean gameRunning() { return ExitWatch.gameRunning(this); }
    @Override public void resumeImport() { addGames.resumeImport(); }
    @Override public void imported(List<File> made) { addGames.imported(made); }
    @Override public void copied(File game) { addGames.copied(game); }
    @Override public void pickFolder(int request, String title) { addGames.pickFolder(request, title); }
    @Override public void addGame() { addGames.addGame(); }
    @Override public void askImportFile(File input, String why, boolean base) { addGames.askImportFile(input, why, base); }
    @Override public Game cardFor(File game, String id) { return addGames.cardFor(game, id); }
    @Override public void pickPackFor(File game, String id) { addGames.pickPackFor(game, id); }

    @Override public boolean backToOriginal(File game, boolean ask) { return nx.backToOriginal(game, ask); }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == ReportUi.PICK) {
            reports.picked(result == RESULT_OK && data != null ? data.getData() : null);
            return;
        }
        if (request == NpuSetup.FEATURE) {
            if (settingsGame != null) gameSettingsAgain();
            return;
        }
        if (request == NpuSetup.ENABLE) {
            if (settingsGame == null) return;
            if (result == RESULT_OK) NpuSettings.turnOn(this, settingsGame.titleId, this::gameSettingsAgain);
            else gameSettingsAgain();   // cancelled: the switch goes back to off
            return;
        }
        if (request == NpuSetup.REQUEST) {
            if (result == RESULT_OK) NpuDevice.home(this);
            return;
        }
        if (SaveUi.documentResult(this, request, result, data)) return;
        if (ModsUi.documentResult(this, request, result, data)) return;
        if (request == NxConvertUi.PICK_NX) { nx.nxPicked(result, data); return; }
        if (addGames.importResult(request, result, data)) return;
        if (Ondevice.activityResult(this, request, result, data)) return;
        if (CoverUi.activityResult(this, request, result, data)) return;
        if (request == ReadinessActivity.REQUEST) { if (result == ReadinessActivity.FIX_DRIVER) DriverUi.dialog(this, PICK_DRIVER); return; }   // its "Pick a GPU driver"
        Game target = null;
        if (request == PICK_GAME || request == RELINK_NUP || request == RELINK_NUP_HERE) {
            target = addGames.takeRelink();
            if (target == null) return;
            if (request != PICK_GAME) request = request == RELINK_NUP ? PICK_NUP : PICK_NUP_HERE;
        }
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (request == PICK_BG) {
            if (UiLook.pickBackground(this, data.getData())) { Setting.BACKGROUND.set(this, 2); bananas.setLook(2); }
            else Toast.makeText(this, Tx.s(R.string.home_that_file_is_not_a), Toast.LENGTH_LONG).show();
            if (settingsPage) build();
            return;
        }
        if (request == UsersUi.PICK_PHOTO) {   // a player's own picture
            if (usersEdit != null && !UsersUi.setPhoto(this, usersEdit, data.getData())) Toast.makeText(this, Tx.s(R.string.settings_that_picture_could_not_be_read), Toast.LENGTH_LONG).show();
            userChanged();
            if (usersPage) build();
            return;
        }
        if (request == PICK_SND) {
            if (UiSound.pick(this, data.getData())) UiSound.select(this);
            else Toast.makeText(this, Tx.s(R.string.home_that_sound_could_not_be), Toast.LENGTH_LONG).show();
            if (settingsPage) build();
            return;
        }
        if (request == PICK_DRIVER) { DriverUi.picked(this, data.getData()); return; }
        if (GameCopy.activityResult(this, request, data)) return;
        if (PackUi.documentResult(this, request, data.getData())) return;
        if (CheatsUi.documentResult(this, request, data.getData())) return;
        if (request == PICK_NUP_HERE) { addGames.nupHere(data.getData(), target); return; }
        if (request == PICK_NUP) {
            addGames.documentPicked(data.getData(), target);
            return;
        }
        if (request == PICK_DLL) {
            String err = Lsfg.install(this, data.getData());
            Toast.makeText(this, err == null ? Tx.s(R.string.home_lossless_dll_installed) : Tx.s(R.string.home_lossless_dll_not_installed, err), Toast.LENGTH_LONG).show();
            return;
        }
        String path = PathUtil.treeToPath(data.getData());
        if (path == null) { error(Tx.s(R.string.err_folder_not_on_storage, data.getData())); return; }
        File dir = new File(path);
        if (Folders.activityResult(this, request, dir)) return;
        if (PackUi.activityResult(this, request, dir)) return;
        addGames.folderPicked(request, dir, target);
    }

    @Override public void launch(Game card) { starter.launch(card); }

    public boolean resumed() { return resumed; }
    public void leavingForPlay() { returningFromPlay = true; }

    public void shareLog() { shareLog((String) null); }

    /** The newest log of a game (titleId), or of any run (null) */
    public void shareLog(String titleId) {
        File log = LogProvider.newest(this, titleId);
        if (log == null) { error(titleId == null ? Tx.s(R.string.home_no_log_yet) : Tx.s(R.string.home_no_log_of_this_game)); return; }
        shareLog(log);
    }

    /** One log file */
    public void shareLog(File log) { shareLog(log, null); }

    /** One log file, with its digest beside it when there is one (ExitWatch's notice: the log of the run that ended and LogDigest's text of it) */
    @Override public void shareLog(File log, File digest) {
        Uri uri = LogProvider.uri(log);
        Intent send;
        if (digest == null) send = new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_STREAM, uri);
        else {
            Uri du = LogProvider.uri(digest);
            send = new Intent(Intent.ACTION_SEND_MULTIPLE).setType("text/plain").putParcelableArrayListExtra(Intent.EXTRA_STREAM, new ArrayList<>(List.of(uri, du)));
        }
        send.putExtra(Intent.EXTRA_SUBJECT, "nxnative log " + log.getName());
        ClipData clip = ClipData.newRawUri(log.getName(), uri);
        if (digest != null) clip.addItem(new ClipData.Item(LogProvider.uri(digest)));
        send.setClipData(clip);
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivity(Intent.createChooser(send, "Share " + log.getName()));
    }

    /** A web page (a rule's doc from ExitWatch's notice) in the phone's browser */
    @Override public void openLink(String url) {
        try { startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url))); }
        catch (android.content.ActivityNotFoundException e) { error(Tx.s(R.string.err_no_app_can_open, url)); }
    }

    @Override public void error(String msg) { new PadFocus.Builder(this).setMessage(msg).setPositiveButton(android.R.string.ok, null).show(); }
}
