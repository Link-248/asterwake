package dev.nxnative.android;

import android.view.Surface;

/**
 * libnxlaunch.so (src/main/cpp/nxlaunch.c), which forwards to the C interface of libnxhost.so (runtime/shell/launcher.h, runtime/vulkan/vk_android.h).
 * One host runs every game. A process runs one game: {@link GameHost} gives the host its settings before GPU readiness and game startup.
 * Each call does nothing (false, -1) in a host without that entry point.
 */
public final class Native {
    private static String loaded;

    private Native() {}

    /**
     * Loads the host for a game, or for a screen that needs only the graphics driver ("": the phone check, the graphics test).
     * Throws IllegalStateException with a sentence for the user when this process has it for another one
     */
    public static synchronized void load(String titleId) {
        if (titleId.equals(loaded)) return;
        if (loaded != null) throw new IllegalStateException("this process runs the host of " + loaded + ", not " + titleId);
        try {
            System.loadLibrary("nxhost");
            System.loadLibrary("nxlaunch");
        } catch (UnsatisfiedLinkError e) {
            throw new IllegalStateException("The host of " + titleId + " cannot be loaded: " + e.getMessage());
        }
        loaded = titleId;
    }

    /** The title the host was loaded for */
    public static String loaded() { return loaded; }

    /** The game's settings (game.tsv rows: runtime/base/generic_profile.c), checked against the pack's title, modules and build. null, or why the host can't take them */
    public static native String configure(String profile, String titleId, String modules, String build);

    /** File worker. Open the log, apply the environment and bind the host callbacks once. */
    public static native int prepareStart(String[] args, String[] env, String logPath, String cwd);

    /** Resumed screen. Start the prepared host thread once. 0 = started. */
    public static native int start();

    /** The tool service has already connected fds 0/1 and set the host environment. */
    static native int startDecoder(String[] args);

    /** A launcher line in the host's log. */
    public static native void note(String line);

    /** Takes a file out of Android's file cache, without a change to the file. */
    public static native void dropCache(String path);

    /** The game screen's surface for the host (nxhost_set_window), null when it goes. */
    public static native void setSurface(Surface surface);

    /** Whether this host takes input events (nxhost_input_*). */
    public static native boolean hasInput();

    /** A gamepad connected (player 0..7, -1 when every player is taken) or gone. */
    public static native int deviceAdded(int device, String name, boolean labelled);

    public static native void deviceRemoved(int device);

    /** A gamepad / D-pad key; true when it is a pad button (the event is consumed). */
    public static native boolean key(int device, int keyCode, boolean down);

    /** One joystick MotionEvent: the axes the device has (MotionEvent.AXIS_*) and their values. True when any is used. */
    public static native boolean axes(int device, int[] axes, float[] values);

    /** A keyboard's key: KeyEvent.getScanCode() (0: all are let go) and getMetaState(). False when the game reads no keyboard. */
    public static native boolean keyboard(int scanCode, boolean down, int metaState);

    /** A captured mouse's relative movement and MotionEvent.getButtonState(). False when the game reads no mouse. */
    public static native boolean mouse(float dx, float dy, int buttons);

    /** One pointer: MotionEvent.getActionMasked(), the pointer ID, the position divided by the view's width and height. */
    public static native void touch(int action, int pointer, float x, float y);

    /** The view's size in pixels and the game picture's rectangle in it, normalized. */
    public static native void touchLayout(float viewW, float viewH, float picX, float picY, float picW, float picH);

    public static native void touchControlsEnable(boolean on);

    /** The on-screen controls' layout, six floats per control: kind (0 button, 1 stick, 2 D-pad), buttons (DM_BTN_* bits), stick (0 left, 1 right), x, y (normalized
     *  to the view), r (in units of the view's height). The number the host kept; -1 when this host has no such entry point (no controls are drawn). */
    public static native int touchControlsSet(float[] controls);

    /** What each control holds now (DM_BTN_* bits) and the sticks (lx, ly, rx, ry; -1..1, y up). */
    public static native void touchControlsState(long[] pressed, float[] stick);

    /** One sample of a gamepad's own accelerometer (m/s², Android's specific force) and gyroscope (rad/s), PadMotion: the player's six-axis sensor. False: the host takes none (DM_MOTION=0 / DM_PAD_MOTION=0, or no such entry point). side 1: the right Joy-Con of a pair (JoyCons), else 0. */
    public static native boolean padMotion(int device, int side, float ax, float ay, float az, float gx, float gy, float gz);

    static native boolean motionStart();

    static native void motionStop();

    /** The in-game panel's Motion sensitivity, live (a factor: 1 = the real turn). */
    public static native void motionSens(float factor);

    /** Display.getRotation(). */
    static native void motionRotation(int rotation);

    /** 0 onPause, 1 onStop, 2 onStart, 3 onResume, 4 pause (the game suspended while its screen shows), 5 continue, 6 process stopping, 7 Stop: returns once the game may be ended (input_android.h). */
    public static native void lifecycle(int event);
    public static synchronized void stopping() { if (loaded != null) lifecycle(6); }

    /** Whether the host is paused (4 until 5; nxhost_paused): 1 or 0, -1 when this host has no such entry point. */
    static native int paused();

    public static native void audioInterrupt(boolean on);

    public static native void audioRouteChanged();

    /** The app's volume, 0 muted to 1 full, live on every output (AppVolume; nxhost_audio_volume) */
    public static native void audioVolume(float gain);

    /** The overlay's frame rate (nxhost_fps): out[0] game frames a second, out[1] images presented a second, out[2] the game's frame time in ms, out[3] frame generation
     *  (0 off, 1 generating, 2 on and not generating, -1 unavailable), out[4] images per game frame, out[5] GPU ms a game frame (-1: none), optional out[6] milliseconds since publication. False when stale (no present for 2.5 s) or not in this host. */
    public static native boolean fps(float[] out);
    public static native long gamePresent();

    /** The overlay's block for the present to draw into the game's images (nxhost_overlay_set): slot 0 top left (the build tag), 1 top right (the frame rate and the other items);
     *  px a direct buffer with an ARGB_8888 bitmap's pixels (stride bytes a row), null to empty the slot. False: the present does not draw it, the launcher's views show it */
    public static native boolean overlaySet(int slot, java.nio.ByteBuffer px, int w, int h, int stride);

    /** 1 = the present has drawn the overlay (the launcher's views hide), 0 = not yet, -1 = the present does not draw it (DM_VK_OVERLAY=0, a failure, or not in this host) */
    public static native int overlayState();

    /** Frame generation's settings for the next frames (nxhost_framegen_set): on, images per game frame 2..4, target rate (0 = fixed), flow scale % (0 = auto). */
    public static native void frameGenSet(boolean on, int multiplier, int targetRate, int flowPct);
    /** Frame generation's shader set (nxhost_framegen_quality): true quality, false performance; the chain is made again at the next frame. */
    public static native void frameGenQuality(boolean quality);

    /** "<state> <reason>": state 0 off, 1 generating, 2 on and not generating, -1 unavailable, -2 not in this host. */
    public static native String frameGenStatus();

    /** Where the letterboxed picture sits in the window's free space (nxhost_picture_place), never scaled: 0 = left / top, 0.5 = centred, 1 = right / bottom. */
    public static native void picturePlace(float x, float y);

    /** The frame rate cap while the game runs: 0 = the game's own, else 15, 20, 30 or 60, the launcher's choices (Prefs.FPS_CAPS; nxhost_fps_cap_set) */
    public static native void fpsCapSet(int fps);

    /** "<cap> <rates> <game fps>[ <limit held>]": the cap in effect, a bit per cap this game can hold (the host's bits: 15, 20, 30, 40, 45, 60), the game's frame rate now, and the rate
     *  the frame limit holds (0 = none; a game that steps in whole vsyncs holds 60, 30 or 20: 45 and 40 run at 30); "-1 0 0" without a cap in the host. rates 0: the game picks its own frame rate */
    public static native String fpsCapStatus();

    /** The app-private marker of the next readiness check and device creation. */
    public static native void watchDriver(String path);

    /** The readiness check's Vulkan facts ("key=value" lines, nxhost_vk_readiness) on the driver env names (DM_VK_DRIVER / DM_VK_HOOKDIR; the other keys are not set);
     *  null when this host has no such entry point. Before start: the driver is opened once per process, and the host's replay gets the same one */
    public static native String readiness(String[] env);

    /** Sends stdout / stderr to logPath (and logcat), without starting the host: for the selftest. 0 = done. */
    public static native int openLog(String logPath);

    /** Whether this host has nxhost_vk_selftest. */
    public static native boolean hasSelftest();

    /** The graphics test with the current window: blocks for about frames / 60 s. 0 = passed, -1 = not in this host. */
    public static native int selftest(int frames);
    /** The environment the selftest's Vulkan device is made under (KEY=VALUE: the picked GPU driver), set and logged before {@link #selftest} */
    public static native void selftestEnv(String[] env);

    /** The player a gamepad drives (0..7), -1 when it has none (yet). */
    public static native int devicePlayer(int device);

    /** The gamepad becomes player 1 (PadOrder); player 1's device moves to its old player. 0, or -1 (every player taken, or not in this host). */
    public static native int deviceFirst(int device, String name);

    /** The controller applet's join screen (CtrlScreen): its state as UTF-8 text (nxhost_ctrl_state: "closed", or "open" and a line per player). */
    public static native byte[] ctrlState();

    /** The join screen's own buttons: 0 cancel (Back), 1 OK, 2 the on-screen controls join as player 1 (nxhost_ctrl_button). */
    public static native void ctrlButton(int what);

    /** The device is a left and a right Joy-Con together (JoyCons), or one of them again. After deviceAdded. */
    public static native void devicePair(int device, boolean on);

    /** The device's own button mapping (PadMap's spec), in place of DM_PAD_MAP. After deviceAdded. */
    public static native void deviceMap(int device, String spec);

    /** Rumble (Rumble.java): the listener's onRumble(player, intensity, sharpness) gets every change of a player's vibration; set once, before start. False without rumble in this host. */
    public static native boolean setRumbleListener(Object listener);

    /** Whether a player has a vibrator: the host sends that player's vibration only while it has one. */
    public static native void rumbleRoute(int player, boolean on);

    /** Places the replay thread on the phone's fastest cores and the encoder and the game's threads off the small ones (nxlaunch.c); the number placed by this call, -1 when the phone reports no clocks */
    static native int pinThreads();
    /** The frame limit while the game runs (games whose speed follows the measured rate: Prefs.paced); 0 = none */
    public static native void fpsLimitSet(int fps);
    /** Full game speed at low frame rates while the game runs (games whose profile has fps_decouple: Prefs.fullSpeed; hle_fpslock.c nxhost_fps_decouple_set) */
    public static native void decoupleSet(boolean on);
    /** Hold 60 fps while the game runs (games whose profile has fps_steps: Prefs.steps; hle_fpslock.c nxhost_fps_hold60_set) */
    public static native void hold60Set(boolean on);
    /** A cheat on or off while the game runs, by its key (Cheats.Entry.key: the name, "Name #2" for a duplicate's second entry), for a game started with its Cheats switch on
     *  (hle_cheats.c nxhost_cheat_set, which also rewrites the folder's &lt;build&gt;.enabled): 1 now in that state, 0 no plain cheat, -1 no such key, -2 not in this host */
    public static native int cheatSet(String key, boolean on);
    /** Game resolution while the game runs, for a game with graphics_scale rows (Profile.resolutionLive): the graphics scale (0-2, -1 following the operation mode) and the operation mode
     *  (0 handheld, 1 console, -1 the profile's own); the host posts the console's change notifications and the game queries them again (hle_oe.c nxhost_graphics_mode_set). False when this host has no such call */
    static native boolean graphicsModeSet(int scale, int opmode);
    /** Game resolution while the game runs with a graphics size too (DM_GRAPHICS_SIZE, a game whose size gate draws below its scales; 0x0 the game's own): the scale, mode and size
     *  set together, one round of notifications (hle_oe.c nxhost_graphics_set). False when this host has no such call */
    static native boolean graphicsStateSet(int scale, int opmode, int width, int height);
    /** Profile.resolutionLive's {scale, mode, width, height} while the game runs */
    public static boolean graphicsSet(int[] m) { return graphicsStateSet(m[0], m[1], m[2], m[3]); }
    /** Resolution and Upscaling quality while the game runs, for a game with a render_cfg row (Profile.renderCfg): the output height (0 Original), the render scale in percent and the
     *  graphics quality (1 quality, 0 performance), -1 keeping one; the host writes them at the game's next notification 31, clamped to the render target pool the game started with
     *  (hle_render.c nxhost_render_set). False when this host has no such call */
    public static native boolean renderSet(int outh, int pct, int quality);
    /** Donkey Kong Bananza's dynamic resolution range while it runs, % of the window (probe.c nxhost_drs_set); 100, 100 = off (the native size) */
    public static native void drsSet(int minPct, int maxPct);
    /** Whether the running game has dispatched a neural upscaler network that the Upscaler can replace (vka_draw.c nxhost_ndsr_status): 1 yes, 2 no, but its own DLSS ran, 0 not yet, -1 this host cannot say */
    public static native int ndsrStatus();
    public static native int prepareProgress();
    /** The shader libraries made ahead (vka_pso.c nxhost_pso_libs_progress): percent of the programs queued so far, -1 off or nothing waiting */
    public static native int psoLibsProgress();
    public static native int sourceProgress();
    public static native long[] computeCacheReport();
    /** Headless import pass: compute pipelines only, graphics need actual draw state. */
    public static native int prepareCompute(java.util.function.IntSupplier workerLimit);
    public static native void stopImport();
    /** The FSR 4.1 Lite mode's state for the overlay (vka_ndsr.c nxhost_fsr4_status): whether the NPU or the GPU runs it, or why not; empty when the mode is not in use */
    public static native String fsr4Status(boolean mode, boolean time, boolean size);
    public static native int npuProbe(String dspDir);
    /** The skipped-work warning (vka_exec.c nxhost_skip_status): "<percent> <causes>" once the replay skipped a large share of the game's draws for causes of the GPU driver or for shaders missing from the pack, "" before or when it is off; SkipNotice reads it */
    public static native String skipStatus();
    /** The compiling-shaders screen (vka_pso.c nxhost_pso_prepare_status): "<checked> <total> <seconds left or -1>" while the host's boot hold runs (DM_VK_PREPARE), "" otherwise or from a host without it; PrepareScreen reads it */
    public static native String prepareStatus();
    /** Ends the boot hold: the game goes on and the rest of the pipelines are made beside it (vka_pso.c nxhost_pso_prepare_skip; nothing from a host without it) */
    public static native void prepareSkip();
}
