package dev.nxnative.android;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.base.App;
import dev.nxnative.android.base.ExitNotice;
import dev.nxnative.android.base.RunGuard;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.controllers.PadOrder;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.formats.PickedPath;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameHost;
import dev.nxnative.android.library.GpuCacheLease;
import dev.nxnative.android.library.OrigFill;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.play.BigPagesAsk;
import dev.nxnative.android.play.Companion;
import dev.nxnative.android.play.CtrlScreen;
import dev.nxnative.android.play.GameAudio;
import dev.nxnative.android.play.GameEnv;
import dev.nxnative.android.play.GameHold;
import dev.nxnative.android.play.GameMessage;
import dev.nxnative.android.play.GameOrientation;
import dev.nxnative.android.play.GamePads;
import dev.nxnative.android.play.GameReturn;
import dev.nxnative.android.play.GpuSetup;
import dev.nxnative.android.play.HomeKeeper;
import dev.nxnative.android.play.PanelSkin;
import dev.nxnative.android.play.PlayTime;
import dev.nxnative.android.play.PrepareOverlay;
import dev.nxnative.android.play.ProgramLaunch;
import dev.nxnative.android.play.Programs;
import dev.nxnative.android.play.ReadinessHold;
import dev.nxnative.android.play.SaveChoice;
import dev.nxnative.android.play.Shortcuts;
import dev.nxnative.android.play.SidePanel;
import dev.nxnative.android.play.TextInput;
import dev.nxnative.android.play.ThorLowerScreen;
import dev.nxnative.android.play.TouchControls;
import dev.nxnative.android.play.UserPicker;
import dev.nxnative.android.play.WebPage;
import dev.nxnative.android.settings.BigPages;
import dev.nxnative.android.settings.Cheats;
import dev.nxnative.android.settings.GameUpscaler;
import dev.nxnative.android.settings.Lsfg;
import dev.nxnative.android.settings.PadPanel;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.AppVolume;
import dev.nxnative.android.ui.GroupsDialog;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Slab;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.updates.ExitWatch;
import dev.nxnative.android.updates.ReportUi;
import dev.nxnative.android.updates.Reports;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.res.Configuration;
import android.graphics.Color;
import android.hardware.input.InputManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.util.List;
import java.util.Map;

/**
 * Runs one game in this process (":game"): sets up its folders and environment, starts nxhost_main, and shows a SurfaceView (handed to the host's Vulkan replay with
 * nxhost_set_window) with the newest log lines and the on-screen controls (TouchControls) over it. Gamepad keys and axes, touches, the Activity lifecycle, audio focus and audio route changes go to the host through
 * Native (libnxlaunch.so → libnxhost.so's C interface); all of it reaches the host instance of this process. Leaving ends the process: the host starts once per process.
 */
public final class GameActivity extends Activity implements SurfaceHolder.Callback, InputManager.InputDeviceListener, GameUpscaler.Running {
    private TouchControls controls;
    private SidePanel panel;
    private View handle;   // the panel's strip along the right edge (clean mode hides it too; Back still opens the menu, and the panel from it)
    private final ReportUi reports = new ReportUi(this);
    private String exitRun;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final PrepareOverlay hud = new PrepareOverlay(this, ui);
    private final GamePads devices = new GamePads(this, ui);
    private boolean started;
    private boolean clean;   // the saved clean picture: stats, log, tag, controls and the panel strip hidden together
    private final GameAudio sound = new GameAudio(this, ui);
    private boolean movedToTop;   // this instance only handed its start to the top screen (ThorLowerScreen.moveToTop): nothing of its own to release

    private final SaveChoice saves = new SaveChoice(this);
    private final GpuSetup gpu = new GpuSetup(this, ui, hud);
    private final GameEnv settings = new GameEnv(this, gpu);
    private final ReadinessHold readiness = new ReadinessHold(this, ui, hud, settings);

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (getIntent().getStringExtra("title_id") == null) { restoredEmpty(); return; }
        Profile.pack(titleId(), getIntent().getStringExtra("pack"));
        if (saved == null && ThorLowerScreen.moveToTop(this)) { movedToTop = true; return; }   // the Thor: started on the lower screen, the game starts on the top one instead
        if (finishing) { movedToTop = true; startAfterEnd(); return; }   // this process ends, or finishes a game that was swiped away: a new process plays
        if (!hostRunning && BigPages.asks(this, titleId())) {   // before any native code of the game loads
            movedToTop = true;
            BigPagesAsk.instead(this);
            return;
        }
        fitOrientation();
        setShowWhenLocked(true);
        setTurnScreenOn(true);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // A screen created for another game in a process whose host runs one (RunGuard): it shows the running game, with the same "stop it first" as onNewIntent,
        // never Native.load of the other title or attach() to a host that is not the one asked for
        Intent otherAsked = null;
        if (RunGuard.otherRunning(hostRunning, runIntent != null ? runIntent.getStringExtra("title_id") : null, getIntent().getStringExtra("title_id"))) {
            otherAsked = getIntent();
            setIntent(runIntent);
        }
        // Named profiles load their compiled host. Surveyed games use the shared host.
        String id = String.valueOf(getIntent().getStringExtra("title_id"));
        // The run's exit record and the uncaught-exception handler (ExitWatch): first, so even a failure below reaches the launcher's notice. A new record only for a new run
        boolean helper = saved != null && saved.getBoolean("npuHelper");
        boolean starting = RunGuard.startsGame(hostRunning, saved != null, helper, saved != null && saved.getBoolean("npuPreparing"));
        exitRun = ExitWatch.game(this, id, getIntent().getStringExtra("name"), starting);
        if (exitRun == null && saved != null) exitRun = saved.getString("exitRun");
        try {
            GameHost.load(id);
        } catch (IllegalStateException e) {
            setContentView(new FrameLayout(this));
            fail(e.getMessage());
            return;
        }
        FrameLayout root = new FrameLayout(this);
        rootView = root;
        SurfaceView surface = screen = new SurfaceView(this);
        if (ThorLowerScreen.supported()) thorGameSurface = surface;
        surface.getHolder().addCallback(this);
        root.addView(surface);
        hud.addLog(root);
        // The on-screen controls take every touch and pass it to the host, which tells controls from touchscreen fingers
        controls = new TouchControls(this, Native.hasInput());
        controls.setOnCapturedPointerListener((v, e) -> devices.mouseMoved(e));
        root.addView(controls, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        hud.addStats(root);
        panel = new SidePanel(this, new SidePanel.Rows() {
            @Override public void controls(LinearLayout box) { controls.controlRows(GameActivity.this, box); }
            @Override public void position(LinearLayout box) { controls.positionRows(GameActivity.this, box); }
        });
        root.addView(panel, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        controls.openSettings = panel::open;
        devices.bind(controls, panel, id);
        // The layout editor needs the whole screen: the panel closes, and Paused (over the controls: its first tap would continue the game) hides while it is open;
        // the game stays paused
        controls.onEditStart = () -> { panel.close(); pausedView.setVisibility(View.GONE); };
        controls.onEditEnd = () -> { if (paused) pausedView.setVisibility(View.VISIBLE); };
        // The panel's handle: an invisible strip along the end edge, from a sixth to a half of the way down (over the HUD rather than the controls), that opens the panel
        // on a swipe in from the edge (a tap goes nowhere: a stray touch near the edge does not open it). Under gesture navigation the system's own Back swipe from that
        // edge wins and opens the in-game menu instead (onBackPressed, SidePanel.openMenu), as Back does. The one-time hint (panelHint) says so; TalkBack reads it as a button
        float dp = getResources().getDisplayMetrics().density;
        handle = new View(this);
        int inward = Ui.rtl(this) ? 1 : -1;
        float[] downX = {-1};
        handle.setOnTouchListener((v, e) -> {
            int a = e.getActionMasked();
            if (a == MotionEvent.ACTION_DOWN) downX[0] = e.getRawX();
            else if (a == MotionEvent.ACTION_MOVE && downX[0] >= 0 && inward * (e.getRawX() - downX[0]) > 24 * dp) { downX[0] = -1; panel.open(); }
            else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) downX[0] = -1;
            return true;
        });
        handle.setContentDescription(Tx.s(R.string.game_open_the_in_game_panel));
        handle.setOnClickListener(v -> panel.open());   // TalkBack's double tap
        root.addView(handle, root.indexOfChild(panel), new FrameLayout.LayoutParams(Math.round(20 * dp), Math.round(140 * dp), Gravity.END | Gravity.TOP));
        // Auto with a gamepad connected, or Off: the handle goes with the controls (Back or a gamepad's Home button opens the menu, and the panel from it)
        controls.onSwitch = v -> updateHandle(v);
        controls.setMode(Setting.TOUCH_CONTROLS.get(this, id));
        root.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> handle.setTranslationY((b - t) * 0.3f - 70 * dp));
        // Paused (pause(): the in-game panel's Pause, or the screen coming back with pause-on-return on): the game is suspended until a tap, or A / Start on a gamepad.
        // Under the panel and its handle, so Stop stays reachable
        pausedView = new TextView(this);
        pausedView.setText(Tx.s(R.string.game_paused_n_ntap_to_continue));
        pausedView.setTextColor(Color.WHITE);
        pausedView.setTextSize(22);
        pausedView.setGravity(Gravity.CENTER);
        pausedView.setBackgroundColor(0x99000000);
        if (Ui.groups()) GroupsDialog.slab(this).style(pausedView, 26, Color.WHITE, Slab.HEAVY);
        pausedView.setVisibility(View.GONE);
        pausedView.setOnClickListener(v -> unpause());
        root.addView(pausedView, root.indexOfChild(handle), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        panelHint(root);
        root.setOnApplyWindowInsetsListener((v, in) -> { hud.insetOverlay(in); return in; });   // again whenever the insets change (a turn, a fold)
        setContentView(root);
        clean(Setting.CLEAN_PICTURE.get(this));   // the saved clean picture applies to the controls and the panel strip too, not only to the overlay/log settings
        immersive();
        TextInput.screen(this);
        GameMessage.screen(this);
        WebPage.screen(this);
        CtrlScreen.screen(this);   // the controller applet's join screen shows on this screen (again, when the game was waiting on it as the screen was recreated)
        Programs.screen(this);
        UserPicker.screen(this);   // the user selector shows on this screen, as the input box   // the keyboard applet's input box shows on this screen (again, when the game was waiting on it as the screen was recreated)
        // The host starts once per process. A screen created again while it runs (Android recreated the activity: "Don't keep activities", a font or language
        // change while in the background) takes its window over; a screen restored into a new process (Android ended the old one while it was in the background)
        // has no game to show: the game was stopped, and the user starts it again
        if (hostRunning) {
            // A replacement screen can have a new intent for the same title. Keep the running game's choice, as onNewIntent does.
            if (runIntent != null) getIntent().putExtra(ProgramLaunch.RETURN_TO_FRONTEND, runIntent.getBooleanExtra(ProgramLaunch.RETURN_TO_FRONTEND, false));
            hud.progress(id);
            attach();
            if (otherAsked != null) otherRunning(otherAsked);
        }
        else if (helper) gpu.restoreHelper();
        else if (starting)
            gpu.prepareAccelerator(saved == null || !saved.getBoolean("npuReturned"));
        else stoppedInBackground(id);
    }

    public boolean started() { return started; }
    public boolean stopping() { return stopping; }
    public boolean resumedNow() { return resumedNow; }
    public boolean clean() { return clean; }
    public boolean stopped() { return stopped; }

    /** The panel's one-tap clean picture: stats, tag, log, touch controls and the panel arrow, saved as one flag. The overlay and log settings are left
     *  alone (the host's present stops drawing because overlayOn() is false); Back / Home still opens the menu and the panel from it, where the same button restores them. */
    public void clean(boolean hidden) {
        clean = hidden;
        Setting.CLEAN_PICTURE.set(this, hidden);
        hud.clean(hidden);
        if (controls != null) controls.setClean(hidden);
        updateHandle(controls == null || controls.normalVisible());
    }

    /** The panel arrow follows the clean picture and the controls' own rule (Auto with a gamepad, On, Off). */
    private void updateHandle(boolean controlsVisible) {
        if (handle != null) handle.setVisibility(!clean && controlsVisible ? View.VISIBLE : View.GONE);
    }

    /** Thread placement (Native.pinThreads): every 5 s, for threads the game and the replay start later; stops when the phone reports no clocks */
    private final Runnable pinRun = this::pinTick;
    private void pinTick() {
        if (Native.pinThreads() < 0) return;
        ui.postDelayed(pinRun, 5000);
    }
    /** At the start and when a recreated screen attaches to the running game (attach: the old screen's loops were stopped); one loop, never two */
    private void pinStart() {
        ui.removeCallbacks(pinRun);
        if (Setting.FAST_CORES.get(this, titleId())) ui.postDelayed(pinRun, 2000);
    }

    private FrameLayout rootView; private SurfaceView screen;
    private SurfaceView thorGameSurface;
    private long lastWindowPresent = -1, nextWindowSample;
    public void refreshThorWindow() {
        if (thorGameSurface == null) return;
        if (!resumedNow || stopped || paused || !thorGameSurface.isShown() || !thorGameSurface.getHolder().getSurface().isValid()) {
            lastWindowPresent = -1;
            return;
        }
        long now = android.os.SystemClock.uptimeMillis();
        if (now < nextWindowSample) return;
        nextWindowSample = now + 1000;
        long presented = Native.gamePresent();
        // The Thor checks the fullscreen Activity window's frame stats. The SurfaceView's
        // window drawing punches the transparent viewport through to the separate Vulkan layer.
        if (lastWindowPresent >= 0 && presented > lastWindowPresent) thorGameSurface.invalidate();
        lastWindowPresent = presented;
    }

    private final PlayTime playTime = new PlayTime();
    // The host lives for one run. A new screen can attach with a fresh interval timer.
    private static long runForegroundMs;
    private boolean playSurface;

    public void updatePlayTime() {
        trackPlayTime(started && resumedNow && hasWindowFocus() && playSurface && !stopped && !paused && !hud.failed()
                && (hud.drawing() || Native.gamePresent() > 0));
    }

    private void trackPlayTime(boolean playing) {
        long elapsed = playTime.sample(android.os.SystemClock.uptimeMillis(), playing);
        if (elapsed > 0) {
            Prefs.addPlayedMs(this, titleId(), elapsed);
            runForegroundMs += elapsed;
            Native.note("foreground this run " + runForegroundMs / 1000 + " s");
        }
    }

    public Profile.Render startRender() { return settings.startRender(); }

    private void watchFrameRate() {
        // Whether this game picks its own frame rate (the host's cap status: no rate it can hold), remembered for its Game settings, which then offer no cap.
        // Read once the game has run a while (the host finds the game's limiter after it starts); the in-game panel updates it too
        ui.postDelayed(this::noteOwnRate, 30000);
    }

    private void noteOwnRate() {
        try {
            String[] f = Native.fpsCapStatus().split(" ");
            if (Integer.parseInt(f[0]) >= 0 && Integer.parseInt(f[2]) > 0) Prefs.ownRate(this, titleId(), Integer.parseInt(f[1]) == 0);   // presenting: main is loaded
        } catch (RuntimeException e) { /* no answer: left as it was */ }
    }

    public List<Cheats.Entry> cheats() { return settings.cheats(); }

    public String readinessDriverName() { return readiness.readinessDriverName(); }

    private static NxPlayback.Selection runNx;  // the descriptor stays open for the host process
    @Override public boolean liteReady() { return gpu.liteReady(); }
    @Override protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putString("exitRun", exitRun);
        gpu.save(out);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == ReportUi.PICK) {
            reports.picked(result == RESULT_OK && data != null ? data.getData() : null);
            return;
        }
        gpu.result(request);
    }

    private void showPreparation(String id, File packDir) {
        hud.skipStart();
        String lacks = Pack.incomplete(packDir, id);
        if (lacks != null) { settings.addLaunchNote("[nxlaunch] " + lacks); hud.notice(lacks); }
        for (String why : Pack.notConverted(packDir, id)) settings.addLaunchNote("[nxlaunch] not converted: " + why);
        hud.prepareStart(); hud.layerStart();   // the compiling-shaders screen (PrepareScreen)
    }

    public void showStartupWarning(String line) {
        android.widget.Toast.makeText(this, line.replace("[RED] ", ""), android.widget.Toast.LENGTH_LONG).show();
    }

    private boolean startPending;

    public void start() {
        if (started || isFinishing() || isDestroyed()) return;
        // The shader check can finish after Home. Wait before opening the save, starting the host or asking for audio focus.
        if (gpu.layerReady() && !resumedNow) { startPending = true; return; }
        String id = getIntent().getStringExtra("title_id"), name = getIntent().getStringExtra("name");
        hud.bootName(name != null && !name.isEmpty() ? name : String.valueOf(id));
        File game = new File(getIntent().getStringExtra("game")), packDir = new File(getIntent().getStringExtra("pack"));
        boolean nxOnly = NxPlayback.only(this, id, game);
        if (!nxOnly && CopyPlan.otherApp(packDir.getPath(), BuildConfig.APPLICATION_ID) == null) OrigFill.startIfNeeded(this, id, game, packDir);   // a companion needs main's original code at the rewriter's runs: older packs lack the file
        File files = getExternalFilesDir(null);
        NxPlayback.Selection nx = null;
        try {
            Pack pack = Pack.read(packDir);
            String saveId = pack.saveId(id);
            String runProfileKey = settings.configureHost(pack);
            String romfs = nxOnly ? null : pack.romfsPath(game);   // a folder's RomFS folder, or <file>.nup:<selector>/romfs (NUP.md)
            if (!nxOnly && romfs == null) throw new IOException(Nup.isNup(game) ? game.getName() + " has no " + pack.romfsSelector() + " with a RomFS" : "no RomFS in " + game);

            File temp = GameEnv.mkdirs(GpuCacheLease.cacheDirectory(files, id, runProfileKey));
            if (!gpu.takeGpuCache(GpuCacheLease.scope(getNoBackupFilesDir(), id, runProfileKey))) return;
            hud.progress(id);
            if (readiness.readinessHold(id)) return;   // after the pack's own checks (a missing pack says so first), before the save is locked or anything is written
            if (!gpu.layerReady()) { gpu.prepareLayer(id, packDir, temp, settings); return; }

            // A .nup used where it is (PickedNup): the host gets a descriptor of it, fd:<n>/<name>, wherever it would get the file's path (DM_ROMFS, the add-on links);
            // it stays open for this process's life, and the host duplicates it for each image it opens (nup_image.h)
            int nupFd = !nxOnly && PickedNup.is(this, game.getPath()) ? PickedNup.detachedFd(this, game) : -1;
            if (nupFd >= 0) romfs = PickedPath.forHost(romfs, game, nupFd);
            nx = NxPlayback.selection(this, id, game, pack);
            if (nx != null) romfs = nx.spec();
            if (romfs == null) throw new IOException(Tx.s(R.string.nx_only_unavailable));

            GameEnv.Launch launch = settings.new Launch(id, game, packDir, files, pack, nxOnly, nupFd);
            String testSave = launch.readOverrides();
            // the save is the application's: a program pack (a Switch 2 Edition's program 1, its pack.tsv's application row) keeps the game's save, as on the console;
            // its temp, logs and host are its own. So every start of it (the card's edition switch, a frontend, a shortcut) plays the same save
            File save = saves.saveDir(game, saveId, testSave);
            launch.folders();
            File log = hud.openLog(id);
            WebPage.of(id, nxOnly || nx != null ? null : pack.romfsPath(game));
            launch.configure(save, temp, romfs, nx != null);
            pinStart();   // Use fast cores (Game settings, Settings)
            showPreparation(id, packDir);
            launch.applyOverrides(controls);

            String[] args = {"nxhost", packDir.getPath()};
            launch.tagRun();
            if ("0".equals(pack.version)) ExitWatch.baseOnly();
            gpu.startingHost(files, game, packDir, temp);
            int r = Native.start(args, launch.lines(), log.getPath(), files.getPath());
            if (r != 0) throw new IOException("the host did not start (" + r + (r == -1 ? ": a start was already tried in this process" : "") + ")");
            if (stopped) pauseAfterReturn();

            devices.startRumble(id);
            watchFrameRate();
            runNx = nx;
            nx = null;
            hostRunning = true;
            Companion.start(this, id, pack, game);
            HomeKeeper.start(this);
            runIntent = new Intent(getIntent());
            launch.log(name, romfs, save, saves, readiness, ui);
            devices.hostInput();
            started = true;
            hostSetup();
            if (!getIntent().hasExtra(Programs.PREVIOUS)) Shortcuts.played(this, getIntent().getStringExtra("title_id"), name, game, packDir);
            hud.starting(name);
        } catch (IOException | RuntimeException e) {
            fail(String.valueOf(e.getMessage()));
        } finally {
            if (nx != null) try { nx.close(); } catch (IOException ignored) {}
        }
    }

    /** Native.start returned 0 in this process: the game runs (until the process ends), and a new screen attaches to it instead of starting it */
    private static boolean hostRunning;
    /** The intent of the screen that started the host: a screen created in this process for another game shows this one instead (RunGuard) */
    private static Intent runIntent;

    public boolean layerShown() { return hud.layerShown(); }
    public String layerLine() { return hud.layerLine(); }
    public boolean layerIssue() { return hud.layerIssue(); }
    public String layerDetails() { return hud.layerDetails(); }

    public boolean live() { return hostRunning && settings.live(); }
    public boolean runStretch() { return settings.runStretch(); }
    public int runPictureSize() { return settings.runPictureSize(); }
    public void picture(boolean stretch, int sizePct) { settings.picture(controls, stretch, sizePct); }

    public void rumble(boolean on) { devices.rumble(on); }
    public List<PadOrder.Pad> gamepads() { return devices.gamepads(); }
    public PadOrder.Pad playerOne() { return devices.playerOne(); }
    public void choosePlayerOne(String key) { devices.choosePlayerOne(key); }

    /** The in-game panel's Button mapping shortcut: this game as Game settings sees it */
    public Game game() {
        android.content.Intent i = getIntent();
        return new Game(titleId(), String.valueOf(i.getStringExtra("name")), String.valueOf(i.getStringExtra("game")), String.valueOf(i.getStringExtra("pack")));
    }

    /**
     * This screen takes over the running game's window (the activity was created again while the game runs). Nothing of start() runs: the save is locked and in use
     * by the host (its recovery must not run beside the host's commits), the DLC links and the log are the first screen's
     */
    private void attach() {
        Native.note("the game's screen opened again; the running game carries on");
        hud.attach();
        devices.hostInput();
        started = true;
        controls.setPicture(runStretch(), runPictureSize());
        hostSetup();
        // The host is still stopped (the screen that went sent onStop; nothing runs before onStart). It stays paused when it was (the in-game panel's Pause, or a return
        // not yet continued), and is paused when pause-on-return is on, as a return from the background is: the overlay shows whenever the host is paused, a tap continues
        int hostPaused = Native.paused();
        if (hostPaused < 0) Native.lifecycle(5);   // a host without nxhost_paused: its pause is not known, so it is continued and paused again by the setting alone
        // Pause-on-return only after a real trip to the background: a screen recreated while it showed (a wallpaper colour or theme change) does not pause the game
        if (hostPaused == 1 || hostInBackground && Setting.PAUSE_ON_RETURN.get(this, titleId())) { paused = true; Native.lifecycle(4); pausedView.setVisibility(View.VISIBLE); }
        ui.postDelayed(hud::fpsTick, 500);
        pinStart();
        hud.skipStart();
        hud.prepareStart();   // the compiling-shaders screen (PrepareScreen)
        hud.layerStart();
    }

    /** The game's screen was stopped (the game in the background) and not started again; a stop for a configuration change is no trip to the background */
    private static boolean hostInBackground;

    private void stoppedInBackground(String id) {
        Map<String, String> rec = ExitNotice.restored(ExitWatch.read(this), id, exitRun);
        File previous = ExitWatch.logOf(this, rec);
        ExitWatch.End end = ExitWatch.restoredExit(this, previous, rec);
        String why = Tx.s(R.string.err_stopped_in_background) + (end == null ? "" : " " + end.why) + " " + Tx.s(R.string.err_unsaved_progress_lost);
        fail(why, () -> reports.exitPrompt(previous, rec, end));
    }

    /**
     * A start that cannot go on: the reason, then the activity and its process end, as Stop does. A failed start must not leave an idle :game process: it would hold
     * this game's host (the next Play of another game would land in it, Native.load) and the save's lock
     */
    public void fail(String why) {
        fail(why, () -> reports.current(titleId(), why == null ? "" : why));
    }

    private void fail(String why, Runnable report) {
        idle = !hostRunning;
        gpu.releaseUnstartedGpu();
        AlertDialog.Builder b = new PadFocus.Builder(this).setTitle(Tx.s(R.string.err_cannot_start_name, getIntent().getStringExtra("name"))).setMessage(why)
                .setPositiveButton(android.R.string.ok, (d, w) -> end()).setCancelable(false);
        boolean canReport = Reports.enabled() && Reports.validTitle(titleId());
        if (canReport) b.setNeutralButton(Tx.s(R.string.report_problem), null);
        AlertDialog dialog = b.show();
        // Keep OK available. Ending the game process here would also close the report editor.
        if (canReport) dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(v -> report.run());
    }

    public void reportGame() { reports.inGame(titleId(), screen); }

    public void end() {
        trackPlayTime(false);
        ExitWatch.stopped();   // first, as before: the launcher never takes this end for an unexpected one
        // The Thor's lower-screen cover goes now: onStop (which releases it) may not come before endProcess kills the process, and Android then started the
        // process again just to restore the cover's still-open task (an empty game process left running, a splash on the lower screen)
        ThorLowerScreen.coverEnd(this);
        backToHome();
        ThorLowerScreen.release(this);
        leave();
    }

    /** Another program of the game takes over (Programs.ask, on the main thread): next, ProgramLaunch, starts it once this process has ended */
    public boolean handOver(Intent next) {
        if (isFinishing() || isDestroyed()) return false;
        ThorLowerScreen.coverEnd(this);
        try { startActivity(next); }
        catch (RuntimeException e) { Native.note("[RED] programs: " + e); return false; }
        trackPlayTime(false);
        ExitWatch.stopped();
        ThorLowerScreen.release(this);
        leave();
        return true;
    }

    /** This process ends (leave), or its game was swiped out of Recents and finishes a save (finishThenEnd): a screen opened now cannot have it back */
    private static boolean finishing;
    private boolean left;   // leave() ends this screen's process: the game was asked already, or needs no asking

    /**
     * The screen went for good without Stop (swiped out of Recents): the game gets the same chance to finish as at Stop, off screen and without sound. GameHold keeps
     * the process until then; a game outside an exit request section ends at once, as before
     */
    private void finishThenEnd() {
        finishing = true;
        ExitWatch.stopped();
        ThorLowerScreen.release(this);
        new Thread(() -> { Native.lifecycle(7); new Handler(Looper.getMainLooper()).post(this::endProcess); }, "exit-request").start();
    }

    /** Play while the last run still finishes: ProgramLaunch waits for this process to end, then starts the game asked for */
    private void startAfterEnd() {
        Intent next = new Intent(this, ProgramLaunch.class).putExtras(getIntent()).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION)
                .addFlags(Intent.FLAG_ACTIVITY_MULTIPLE_TASK)   // the wait of a Stop may show already: Android would only bring that one to the front, and drop this start
                .putExtra(Programs.OLD_PID, android.os.Process.myPid()).putExtra(ProgramLaunch.FINISHING, true);
        try { startActivity(next); }
        catch (RuntimeException e) { Native.note("[RED] start after the last run: " + e); }
        finish();
    }

    private void leave() {
        left = finishing = true;   // a game started before this process is gone waits for a new one (onCreate)
        finishAndRemoveTask();   // the game's own task (taskAffinity <application ID>.game) leaves Recents with it
        endProcess();   // now, not at onDestroy: Android may hold a finishing screen's destroy until the next one is idle
    }

    /**
     * Stop (the in-game panel): as the player asked, the game ends with its screen. A game that asked the console to let it finish first (an exit request section, around
     * a save usually) is told and runs on until it is done, 15 s at most, as on a console; every other game ends at once. A tap, or Stop again, ends it without waiting
     */
    public void stop() {
        Native.note("stopped by the user");
        boolean requestExit = started && !stopping;
        stopping = true;
        if (!requestExit) { end(); return; }
        paused = false;   // the host lets a paused game run again for this
        ui.postDelayed(() -> {
            if (isFinishing()) return;
            pausedView.setText(Tx.s(R.string.game_finishing_before_stop));
            pausedView.setOnClickListener(v -> end());
            pausedView.setVisibility(View.VISIBLE);
        }, STOP_NOTICE_MS);
        new Thread(() -> { Native.lifecycle(7); ui.post(() -> { if (!isFinishing()) end(); }); }, "stop-request").start();
    }

    private static final long STOP_NOTICE_MS = 400;
    private boolean stopping;

    /**
     * The game ends with its screen: end() (Stop, Back at a start that cannot go on) and onDestroy of a screen that goes for good (RunGuard.endsProcess: any
     * other finish, such as its task removed from Recents or a system finish). The process ends as Stop always ended it, so no host runs on without a screen
     * (holding the save's lock and its memory, and catching the next Play of another game: Native.load refuses it). Saves are as safe as at Stop: each commit is
     * journaled by the host (plat_android.c) and recovered at the next start (SaveStore.recover). Home's card comes back to Recents (GameReturn.homeInRecents)
     * for a frontend's game, whose end shows no Home to do it. Twice (end(), then its onDestroy) is harmless
     */
    private void endProcess() {
        ThorLowerScreen.release(this);   // (an end through onDestroy: the cover goes first, as at end())
        GameHold.stop();
        Companion.finish();
        ExitWatch.stopped();   // once per process: the player's end, not one to tell as unexpected
        GameReturn.homeInRecents(this, true);
        // On its own handler: onDestroy clears ui's callbacks. The delay lets Android take the finish first, as end() always did; the kill then waits up to END_COVER_MS
        // for the Thor's lower-screen cover to go (ThorLowerScreen.coverGone): taken down with the process, its window stayed the system's lower-screen keyboard target
        Handler h = new Handler(Looper.getMainLooper());
        long until = android.os.SystemClock.uptimeMillis() + END_COVER_MS;
        h.postDelayed(new Runnable() {
            @Override public void run() {
                if (!ThorLowerScreen.coverGone() && android.os.SystemClock.uptimeMillis() < until) { h.postDelayed(this, 50); return; }
                saveBeforeEnd();
                android.os.Process.killProcess(android.os.Process.myPid());
            }
        }, 300);
    }

    private static final long END_COVER_MS = 2000;

    private static final long END_SAVE_MS = 3000;
    /**
     * The host's background step before the kill, off screen: graphics drained and the pipeline cache saved (vka_pso_save(1)). onStop may not come before the kill, and a
     * cache over 32 MiB is not saved on a schedule in play (DM_VK_PCACHE_SAVE_BIG_S: a 376 MB save stalled 4 frames), so without it Stop kept none of the pipelines made in
     * play until the next boot hold made them again. On its own thread, waited for at most END_SAVE_MS: a save cut off by the kill leaves the old cache whole (written to a
     * snapshot, renamed when complete). Twice (end(), then onDestroy) is harmless: the host's step does nothing when it is already in the background
     */
    private void saveBeforeEnd() {
        if (!started) return;
        Thread save = new Thread(() -> Native.lifecycle(1), "end-save");
        save.start();
        try { save.join(END_SAVE_MS); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
    }

    /**
     * By default every game ends on Home's screen, a frontend's too (the user's choice, 2026-11-27: a frontend's game used to end on the frontend, which on the Thor's
     * own launcher looked as if the app had closed), started here by name before the game's task goes: the order of the tasks does not say so on a device whose second
     * screen takes the focus when the game starts. The Thor's ThorLowerScreen then brings the game's task forward the way Recents does (AppTask.moveToFront), which
     * puts the phone's home screen between the game's task and Home's, and Android trims Home's task (left out of Recents while the game shows,
     * GameReturn.homeInRecents) as one behind the home screen: 0.3.51-aw39 to aw41 ended a game on the phone's home screen. ActivityManager.moveTaskToFront moves no
     * home screen, but left the lower screen focused with no window to take a key (aw42: the first button press ended in "Input dispatching timed out"), so that
     * call stays as it is. Home's screen is made again if its task went. ProgramLaunch, in the launcher's process, comes first and starts Home by name once this
     * process has ended and its memory is free
     */
    void backToHome() {
        Intent wait = new Intent(this, ProgramLaunch.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION)
                .putExtra(ProgramLaunch.END, true).putExtra(Programs.OLD_PID, android.os.Process.myPid());
        // Only Stop honours a direct launch's request. Back on a failed start still leads to Home.
        if (stopping && getIntent().getBooleanExtra(ProgramLaunch.RETURN_TO_FRONTEND, false))
            wait.putExtra(ProgramLaunch.RETURN_TO_FRONTEND, true);
        try { startActivity(wait); }
        catch (RuntimeException e) { android.util.Log.w("nxnative", "Home after the game: " + e); }
    }

    /**
     * The screen goes (Stop, or Android recreating the activity while the game runs, which then attaches a new one): what hostSetup registered is let go, and the
     * overlay and log loops stop, so a screen created again does not double them (two deviceAdded per pad, two route resets per change) or keep this one alive.
     * A screen recreated leaves the game as it is (onStop has suspended it); a screen that goes for good ends the process (endProcess)
     */
    private Runnable lsfgFollow;   // stops Lsfg.follow (frame generation's choices following the screen while the game runs)

    @Override protected void onDestroy() {
        trackPlayTime(false);
        if (movedToTop) { super.onDestroy(); return; }   // the static GPU lease and the screens' owners may already be the new instance's
        gpu.releaseUnstartedGpu();
        if (lsfgFollow != null) { lsfgFollow.run(); lsfgFollow = null; }
        hud.stopLayer();
        TextInput.gone(this);
        UserPicker.gone(this);
        Programs.gone(this);
        GameMessage.gone(this);
        WebPage.gone(this);
        CtrlScreen.gone(this);
        ui.removeCallbacksAndMessages(null);
        devices.release();
        sound.release();
        boolean ends = RunGuard.endsProcess(isFinishing(), isChangingConfigurations());
        super.onDestroy();
        if (ends && started && !left) finishThenEnd();
        else if (ends) endProcess();
    }

    /** No game runs on this screen and none will: its start failed, or Android restored it without its game. The next Play starts in a new process */
    private boolean idle;

    /**
     * The game's card in Recents after its process ended without Stop (an app update while it ran): Android keeps no extras for it, so no game is known. A Play that
     * brought this screen up reaches onNewIntent before the posted step runs; otherwise the player tapped the card, and Home shows
     */
    private void restoredEmpty() {
        idle = movedToTop = true;
        ui.post(() -> {
            if (isFinishing()) return;
            startActivity(App.home(this).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            leave();
        });
    }

    /** Play on another game while this one runs reaches this activity (singleTask, the same :game process): this game stays, and the user is told to stop it first */
    @Override protected void onNewIntent(android.content.Intent i) {
        super.onNewIntent(i);
        String want = i.getStringExtra("title_id"), have = getIntent().getStringExtra("title_id");
        if (want == null) return;
        if (idle) {
            setIntent(i);
            startAfterEnd();
            endProcess();
            return;
        }
        if (want.equals(have)) return;
        otherRunning(i);
    }

    /** Another game asked for (i) while this one runs: this game stays, and the user is told to stop it first */
    private void otherRunning(Intent i) {
        new PadFocus.Builder(this).setTitle(Tx.s(R.string.err_name_is_running, getIntent().getStringExtra("name")))
                .setMessage(Tx.s(R.string.err_stop_it_first_then_start, i.getStringExtra("name")))
                .setPositiveButton(android.R.string.ok, null).show();
    }

    // ---- The host's side of the Activity: input devices, audio focus and route, motion, lifecycle ----
    private void hostSetup() {
        if (lsfgFollow == null) lsfgFollow = Lsfg.follow(this, ui);   // the screen's refresh set higher or lower while the game runs: frame generation's choices follow
        devices.listen();
        Native.motionRotation(getDisplay().getRotation());
        // The screen was resumed before the game started (onResume then returned before lifecycle(3): the readiness check of a first start after an install comes
        // first). Without this the host never learned it, and the first Pause > Continue left the game OutOfFocus for good (input_android.c suspend_apply gives InFocus
        // only when resumed): Ocarina of Time, which asks for focus notifications, stopped its frames at a loading screen and waited (0.3.51-aw50, 2026-11-24)
        if (resumedNow) Native.lifecycle(3);
        if (resumedNow && !paused) { Native.motionStart(); devices.startMotion(); }   // the screen was resumed before the game started (onResume then did nothing): the sensors start here
        sound.start();
        if (resumedNow) lowerScreen();   // started after the first onStart (the usual order); an earlier start leaves it to onStart
        sound.watchRoute();
    }

    // ---- Paused: the game suspended while its screen shows (nxhost_lifecycle 4 / 5); on its return from the background with pause-on-return on (the game's setting, on by
    // default), and by the in-game panel's Pause. The host keeps it suspended (clock, graphics, guest threads, audio, focus Background) until unpause() ----
    private boolean paused, stopped;
    private TextView pausedView;

    public String titleId() { return String.valueOf(getIntent().getStringExtra("title_id")); }

    /**
     * Once per install: how the in-game panel opens, now that it has no visible button (a pill beside the handle for 8 s, touches pass through it). Settings ›
     * Controller: in-game panel says the same
     */
    private void panelHint(FrameLayout root) {
        if (Prefs.panelHinted(this)) return;
        Prefs.panelHinted(this, true);
        int how = Setting.PANEL_BUTTON.get(this, titleId());
        String pad = how == PadPanel.OPEN_OFF ? "" : how == PadPanel.OPEN_HOME ? "\n" + Tx.s(R.string.game_controller_press_home) : how == PadPanel.OPEN_MINUS_PLUS ? "\n" + Tx.s(R.string.game_controller_hold_minus_plus)
                : "\n" + Tx.s(R.string.game_controller_press_home_or_hold);
        TextView h = new TextView(this);
        h.setText(Tx.s(R.string.game_menu_hint) + pad);
        h.setTextColor(Color.WHITE);
        h.setTextSize(14);
        float dp = getResources().getDisplayMetrics().density;
        int p = Math.round(10 * dp);
        h.setPadding(p, p, p, p);
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(0xCC000000);
        bg.setCornerRadius(10 * dp);
        h.setBackground(bg);
        PanelSkin skin = PanelSkin.of(this);
        if (skin != null) skin.hint(h);
        h.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.END | Gravity.CENTER_VERTICAL);
        lp.setMarginEnd(Math.round(28 * dp));
        root.addView(h, root.indexOfChild(panel), lp);
        h.postDelayed(() -> h.animate().alpha(0).setDuration(600).withEndAction(() -> root.removeView(h)).start(), 8000);
    }

    /** The in-game menu's Pause */
    public void pause() {
        if (!started || paused) return;
        trackPlayTime(false);
        lastWindowPresent = -1;
        paused = true;
        devices.releaseMouse();
        Native.lifecycle(4);
        Native.motionStop();
        devices.pauseMotion();
        devices.stopRumble();
        pausedView.setVisibility(View.VISIBLE);
    }

    /** The game is paused (the in-game menu offers Resume instead of Pause) */
    public boolean paused() { return paused; }

    /** Continues a paused game: a tap on Paused, A or Start, or the in-game menu's Resume */
    public void unpause() {
        if (!paused) return;
        paused = false;
        pausedView.setVisibility(View.GONE);
        Native.lifecycle(5);
        if (resumedNow) { Native.motionStart(); devices.resumeMotion(); }
        updatePlayTime();
    }

    /**
     * The orientation request, by the display's size (GameOrientation): sensorLandscape from the manifest on a phone; none on a large screen (a tablet, a foldable's inner
     * screen), where the system does not turn the display for the request but letterboxes the landscape-locked window inside the portrait-shaped display (the bottom
     * 346 px of a 2172x2352 inner screen showed the wallpaper). Without a request the window is the whole display and the present fits the 16:9 picture into it, so a
     * resize (the window's size changes, surfaceChanged) stands in for the rotation. Not resizeableActivity, minAspectRatio or the compat-override properties: the window
     * is already resizable (targetSdk 35), and these only change which part of the display the system gives a window that asks for an orientation, not the request
     */
    private void fitOrientation() {
        int want = orientationFixed() ? android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE : android.content.pm.ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
        if (getRequestedOrientation() != want) setRequestedOrientation(want);
    }
    /** Whether the window asks for landscape (GameOrientation): Settings › Screen rotation Landscape, on a phone; Automatic asks for nothing */
    public boolean orientationFixed() {
        // DeX or another external display (PR #73): the activity's own display is not the default one, so the desktop sizes the window and the monitor's orientation decides.
        // The activity's display is what counts: screen recording, casting and virtual displays appear in DisplayManager.getDisplays() and must not unlock the phone.
        android.view.Display d = getDisplay();
        if (d != null && d.getDisplayId() != android.view.Display.DEFAULT_DISPLAY) return false;
        android.graphics.Rect b = getWindowManager().getMaximumWindowMetrics().getBounds();
        return GameOrientation.fixedLandscape(b.width(), b.height(), getResources().getDisplayMetrics().density, Setting.ROTATION.get(this, titleId()));
    }

    /** Full screen: the status and navigation bars (and the swipe handle) are hidden, a swipe from the edge shows them for a moment; the picture also runs under a display cutout */
    private void immersive() {
        getWindow().getAttributes().layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        getWindow().setDecorFitsSystemWindows(false);
        android.view.WindowInsetsController c = getWindow().getInsetsController();
        if (c == null) return;
        c.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        c.hide(android.view.WindowInsets.Type.systemBars());
    }

    // Keys (Back, a keyboard's; the Thor's pad goes to the top screen either way) go to the screen in front. Touching a window over the lower one that is no activity, as
    // AYN's assistant is, puts that screen in front; when it closes only ThorLowerScreen is left there, whose window takes no key: the game runs on, and the first key ends
    // in "isn't responding" (issue 19). Android says so at the touch, by the cover becoming the top resumed activity: the game's screen comes to the front again
    private static final int KEYS_BACK_MS = 500;   // well under the 5 s a key waits before Android says the app is not responding
    private final Runnable keysBack = () -> { if (this.resumedNow) ThorLowerScreen.returnKeys(this); };

    @Override public void onTopResumedActivityChanged(boolean isTop) {
        super.onTopResumedActivityChanged(isTop);
        ui.removeCallbacks(keysBack);
        if (!isTop) ui.postDelayed(keysBack, KEYS_BACK_MS);
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) updatePlayTime(); else trackPlayTime(false);
        if (hasFocus) immersive();   // the bars come back after a dialog, the keyboard or the notification shade
        else {   // a dialog, the Thor's lower screen, the shade or the background: the combination's keys, and the game's, may come up elsewhere
            devices.focusLost();
        }
        // Gamepad sticks, triggers and a DualShock's d-pad (hat axes) come as joystick motion events, which Android batches by default and hands over at the window's next
        // frame (Choreographer): up to one display refresh late (16.7 ms at 60 Hz), later when the main thread is busy then. Unbuffered, each reaches onGenericMotionEvent
        // and the host (Native.axes) as it arrives; the game reads it at its next input read. Button presses (key events) were never batched. Asked of the window's root
        // once it is attached (focus), so its ViewRootImpl takes it (View.requestUnbufferedDispatch(int), API 30)
        if (hasFocus) getWindow().getDecorView().requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK);
    }

    /**
     * The Thor's lower-screen cover, shown only once the game has asked for the audio focus: the Thor gives a game's sound the volume of the screen whose activity of this
     * app was in front at the request (MediaFocusControl, its own addition), and follows that activity from then on. Asked for with the cover up, the sound had the lower
     * screen's volume and the top screen's did nothing (issue 25)
     */
    private void lowerScreen() {
        if (ThorLowerScreen.supported()
                && (Setting.QUIET_LOWER_SCREEN.get(this, titleId()) || Companion.wanted(this, titleId()))) {   // (the companion's page is in the cover)
            ThorLowerScreen.showFor(this);
        }
    }

    @Override protected void onStart() {
        super.onStart();
        GameHold.stop();
        if (!started) return;
        Native.audioVolume(AppVolume.gain(Setting.VOLUME.get(this, titleId())));   // a volume changed in the launcher meanwhile (the game's own, or the default)
        pauseAfterReturn();
        sound.resumeFocus();
        if (sound.ready()) lowerScreen();   // As in hostSetup, request focus while the game is still in front on the Thor.
        Native.lifecycle(2);
    }

    private void pauseAfterReturn() {
        // back from the background: stays suspended (4 before 2, so the host never lets it run in between) until the tap
        if (stopped && !paused && Setting.PAUSE_ON_RETURN.get(this, titleId()) && !getIntent().getBooleanExtra("no_pause", false)) {
            paused = true; Native.lifecycle(4);
            if (!controls.editing()) pausedView.setVisibility(View.VISIBLE);   // the layout editor stays usable; its Done shows Paused (onEditEnd)
        }
        stopped = false;
        hostInBackground = false;
    }

    @Override protected void onResume() {
        super.onResume();
        WebPage.running(true);
        GameReturn.homeInRecents(this, false);   // one card in Recents while the game shows: the game's (Home puts its own back when it shows)
        resumedNow = true;   // also before the start: start() can come after the first onResume (the readiness check), and hostSetup() then starts the sensors
        if (startPending) { startPending = false; start(); return; }   // hostSetup sends the resume
        if (!started) return;
        Native.lifecycle(3);
        Native.motionRotation(getDisplay().getRotation());
        if (!paused) { Native.motionStart(); devices.resumeMotion(); }   // paused: the sensors stay off (they would wake the host at their rate for a frozen game); unpause starts them
        updatePlayTime();
    }
    private boolean resumedNow;
    @Override protected void onPause() {
        trackPlayTime(false);
        resumedNow = false;
        lastWindowPresent = -1;
        if (started) GameUpscaler.shown(this, titleId());   // (keeps which upscaler the game has)
        if (started) { Native.motionStop(); devices.pauseMotion(); Native.lifecycle(0); }
        super.onPause();
        WebPage.running(false);
    }
    @Override protected void onStop() {
        ThorLowerScreen.release(this);
        if (!started && !isChangingConfigurations() && !gpu.awaitingHelper()) stopped = true;
        if (started) {
            stopped = true; if (!isChangingConfigurations()) hostInBackground = true;
            if (!isFinishing() && !isChangingConfigurations()) GameHold.start(this);   // before the graphics drain: Android refuses it a few seconds after the screen went
            Native.lifecycle(1);
        }
        super.onStop();
    }
    @Override public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        ThorLowerScreen.keepOnTop(this);   // the Thor: the game moved to the lower screen is sent back to the top one
        fitOrientation();   // a fold or an unfold changes the display: the other screen may want the other answer
        if (started) Native.motionRotation(getDisplay().getRotation());
    }

    @Override public void surfaceCreated(SurfaceHolder h) {
        Native.setSurface(h.getSurface());
        playSurface = true;
        updatePlayTime();
    }
    // The replay letterboxes the game's 16:9 picture into the window (vka_present.c); TouchControls gives the host that rectangle (nxhost_touch_layout) with its own size
    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int ht) { Native.setSurface(h.getSurface()); }
    @Override public void surfaceDestroyed(SurfaceHolder h) {
        playSurface = false;
        trackPlayTime(false);
        lastWindowPresent = -1;
        Native.setSurface(null);
    }

    @Override public void onInputDeviceAdded(int id) { devices.onInputDeviceAdded(id); }
    @Override public void onInputDeviceRemoved(int id) { devices.onInputDeviceRemoved(id); }
    @Override public void onInputDeviceChanged(int id) { devices.onInputDeviceChanged(id); }

    @Override public boolean dispatchKeyEvent(KeyEvent raw) {
        if (panel == null) return super.dispatchKeyEvent(raw);   // no host for this game (onCreate): only the message is shown
        KeyEvent e = devices.joyKey(raw);
        return devices.key(e) || super.dispatchKeyEvent(e);
    }

    @Override public boolean dispatchTouchEvent(MotionEvent e) { return devices.takesMouse(e) || super.dispatchTouchEvent(e); }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) { return devices.takesMouse(e) || super.dispatchGenericMotionEvent(e); }

    @Override public boolean onGenericMotionEvent(MotionEvent e) {
        if (panel != null && panel.isOpen() && (e.getSource() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) return panel.padMotion(e);   // the panel's, never the game's
        return devices.motion(e) || super.onGenericMotionEvent(e);
    }
    /**
     * Back (the phone's button or its edge swipe) opens the in-game menu (SidePanel.openMenu: Pause or Resume, the four sections, Stop) and goes one level up in it (SidePanel.back);
     * while the controller applet's join screen shows, it cancels that
     */
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() {
        if (panel != null && !panel.isOpen() && CtrlScreen.back()) return;
        if (controls != null && controls.editing()) { controls.endEditLayout(); return; }
        if (panel != null) panel.back(); else end();
    }

    // For CtrlScreen: the view tree it goes into (under the in-game panel), and whether a gamepad is connected (then the on-screen controls are hidden and cannot join)
    public FrameLayout rootView() { return rootView; }
    public View panelView() { return panel; }
    public boolean gamepadConnected() { return devices.connected(); }
}
