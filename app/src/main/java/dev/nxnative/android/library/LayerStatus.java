package dev.nxnative.android.library;

import dev.nxnative.android.base.Words;
import dev.nxnative.android.settings.LayerLabel;

import java.util.Locale;

/**
 * The words of the shader layer's state, in the game: the label at the top middle (LayerWatch) and the Shaders line of the in-game panel (SidePanel › General).
 * No Android classes: the JVM test (LayerPendingJvmTest, app/tests/test_android_layer.py) runs it on the Mac.
 */
public final class LayerStatus {
    private LayerStatus() {}

    /** The layer folder is full (LayerWatch passes this as the reason; LayerGuard.pauseReason gives "battery low") */
    static final String STORAGE = "storage";

    /**
     * The label over the game, null when nothing is pending (it clears when the requests are settled). pending: requests not settled; paused: why the build waits
     * (LayerGuard.pauseReason or {@link #STORAGE}), null when it may run; started: a build was asked for since the game started; busy: the packer is building now; retryIn: seconds to the
     * next try while the watcher waits between runs that settled nothing (0: no wait to name). The
     * count is always the requests still waiting, never 0. "Building shaders" is said only while the packer builds (or in the few seconds between two runs that did settle some);
     * "Starting shader build" says that the first run has not begun; a watcher that waits says so and when it tries again
     */
    static String label(int pending, String paused, boolean started, boolean busy, int retryIn) {
        if (pending <= 0) return null;
        if (paused != null) return LayerGuard.pausedText(paused) + " \u00b7 " + pending + " waiting";
        if (!busy && retryIn > 0) return Words.s("game_shader_build_waiting", "Shader build waiting (") + pending + Words.s("game_u00b7_next_try_in", ") \u00b7 next try in ") + retryIn + " s";
        return started ? LayerPending.text(pending) : Words.s("game_starting_shader_build", "Starting shader build (") + pending + ")";
    }

    /**
     * What the label shows under the player's choice (mode: LABEL_*), null for nothing. The words of {@link #label} are the full text; the count alone is just N. A build that waits
     * for the phone (paused: battery low, storage full) is said in every choice, Off included: the picture stays blank while it waits, and nothing else says why. The other
     * arguments are those of {@link #label}
     */
    static String shown(int mode, int pending, String paused, boolean started, boolean busy, int retryIn) {
        String full = label(pending, paused, started, busy, retryIn);
        if (full == null || paused != null || mode == LayerLabel.LABEL_FULL) return full;
        return mode == LayerLabel.LABEL_NUMBER ? Integer.toString(pending) : null;
    }

    /**
     * Whether the watcher asks the packer for a build now: requests wait (n > 0), it has not given up, the layer is not full, nothing makes it wait (paused: only a low battery),
     * the packer is not on a run already, and the wait since the last ask is over. The label is not an argument: what is drawn (Off, the count, the words) never decides
     * whether shaders are built
     */
    static boolean buildDue(int n, boolean gaveUp, boolean full, String paused, boolean busy, long now, long lastStart, long wait) {
        return n > 0 && !gaveUp && !full && paused == null && !busy && now - lastStart >= wait;
    }

    /**
     * The watcher's {empty runs, killed runs in a row} when the next run is due, from how the last one ended. A run that settled some: both 0. A run whose process was killed (its
     * build marker left behind: lmkd during a game's boot) is not an empty run: its results are kept for the next one, but built.tsv is written only at a run's end, so it would look
     * like a run that settled none and bring the slow retry (RETRY_SLOW_MS) and the give-up; kills in a row have a cap of their own (LayerWatch.MAX_KILLED_RUNS)
     */
    static int[] runCounts(int empty, int killedInRow, boolean first, boolean killed, int settled, int lastSettled) {
        if (first || settled > lastSettled) return new int[] {0, 0};
        return killed ? new int[] {empty, killedInRow + 1} : new int[] {empty + 1, 0};
    }

    /** The longest wait between asks while runs are killed one after the other */
    static final long KILLED_MAX_MS = 60_000;

    /**
     * The watcher's wait since its last ask before the next: slow after an empty run; after kills in a row twice as long a kill, from retry up to {@link #KILLED_MAX_MS}
     * (5, 10, 20, 40, 60 s), so a long memory squeeze costs a few starts, not the give-up (LayerWatch.MAX_KILLED_RUNS: twelve at a flat 5 s were spent in 70 s of Ocarina's boot on
     * the Thor, 2026-11-28, each start killed in 0.3 s, and the shaders asked after it were not built that session); else retry
     */
    static long retryWait(int empty, int killedInRow, long retry, long slow) {
        if (empty > 0) return slow;
        return killedInRow > 0 ? Math.min(KILLED_MAX_MS, retry << Math.min(killedInRow, 4)) : retry;
    }

    /** The label of a build that runs at full pace */
    static String label(int pending, String paused, boolean started) { return label(pending, paused, started, started, 0); }

    /**
     * The panel's one line. on: the layer runs in this game (Shaders while playing was on at its start, a Switch 2 title); hasLibrary: the game started with a prepared library;
     * built: built.tsv's ok rows, failed: this version's failures (-1 before the first scan), pending: unsettled requests.
     * Only a full driver record without skips and a clean scan can say everything is ready.
     */
    public static String panelLine(boolean on, boolean hasLibrary, int built, int pending, String paused, boolean gaveUp, int failed, boolean allBuilt) {
        if (!on) return hasLibrary ? Words.s("game_shaders_from_the_prepared_library", "Shaders: from the prepared library only (building while playing is off)") : Words.s("game_shaders_not_built_while_playing", "Shaders: not built while playing (off for this run)");
        if (failed == 0 && pending <= 0) {
            if (!hasLibrary) return String.format(Locale.US, "Shaders: built while playing · %,d built · none waiting", built);
            return allBuilt ? Words.s("game_all_shaders_ready", "All shaders ready") : Words.s("game_no_shaders_waiting", "No shaders waiting");
        }
        String title = Words.s("game_shaders_built_while_playing", "Shaders: built while playing");
        if (failed < 0) return title;
        StringBuilder s = new StringBuilder(title);
        if (failed > 0) {
            java.text.NumberFormat n = java.text.NumberFormat.getIntegerInstance();
            s.append(" · ").append(Words.s("game_shader_failures", "%1$s built · %2$s failed · %3$s waiting", n.format(built), n.format(failed), n.format(pending)));
            if (pending <= 0) return s.toString();
        } else {
            if (!hasLibrary || built > 0) s.append(String.format(Locale.US, " · %,d built", built));
            s.append(String.format(Locale.US, " · %,d waiting", pending));
        }
        if (gaveUp) s.append(Words.s("game_stopped_the_shader_builder_could", " · stopped (the shader builder could not run)"));
        else if (STORAGE.equals(paused)) s.append(" · paused (storage: free space on the phone, or Import a library on the game's page)");
        else if (paused != null) s.append(" · paused (").append(paused).append(")");
        return s.toString();
    }

    /**
     * The game page's words for a layer past its quota (LayerGuard.full: used, quota bytes), with the ways forward: the game builds no more shaders until there is room.
     * library: the game has a prepared library to play meanwhile; dump: the phone can prepare the game (Build all)
     */
    public static String storageText(long used, long quota, boolean library, boolean dump) {
        return String.format(Locale.US, "Shader build paused: the phone is low on storage. The shaders built while playing take %,d MB, and %,d MB is all the phone can spare now. ", used >> 20, quota >> 20)
                + (library ? Words.s("game_the_game_plays_with_its", "The game plays with its shader library meanwhile. ") : Words.s("game_until_there_is_room_what", "Until there is room, what the game asks for next is not built and may not show. "))
                + Words.s("game_free_space_on_the_phone", "Free space on the phone, or add the whole set with Import a library (one built on a computer)") + (dump ? Words.s("game_or_build_all", " or Build all") : "")
                + Words.s("game_storage_u203a_shader_cache_built", ". Files and mods \u203a Shader cache built while playing frees this cache; it is then built again as you play.");
    }

    /**
     * The launcher's background verify of a kept library (Ondevice.verifyPump, platform/android/SHADERS.md "Verify what is played"), on the game's page and as the description of the Home
     * tile. running: it runs for this pack; left: LayerKept.toVerify's count at the packer's latest run ({@link #verifyLeft}; the count when it started until the first run wrote
     * one); checkedNow: {@link #verifyChecked}; counted: toVerify's count at the card's last evaluation (-1: not a kept library). While it runs, what is left, and no number once
     * none is known to be left (the count is a run old: a running check never says "0 left"); when the last count found none left and some were checked, "Shaders checked"; else
     * null (nothing to verify, nothing to say). Until 2026-11-24 what was left was the start's count less the shaders compared since, which also counts the pixel shaders
     * paired with a vertex shader: it reached 0 with half the check still to run
     */
    public static String verifyText(boolean running, int left, int checkedNow, int counted) {
        if (running) {
            if (left <= 0) return Words.s("game_check_title", "Checking shaders");
            return Words.s("game_checking_shaders_in_the_background", "Checking shaders in the background: %1$s left", String.format(Locale.US, "%,d", left));
        }
        return counted == 0 && checkedNow > 0 ? Words.s("game_shaders_checked", "Shaders checked") : null;
    }

    public static final String VERIFY_LEFT = "verify-left.json";   // beside verify.json, in the layer's library folder of this version

    /** The packer's side of {@link #verifyLeft}: written whole through a temporary file, so the launcher never reads half of it; a failure only leaves the older count */
    public static void writeVerifyLeft(java.io.File libDir, int left) {
        java.io.File f = new java.io.File(libDir, VERIFY_LEFT), t = new java.io.File(libDir, VERIFY_LEFT + ".tmp");
        try {
            if (!libDir.isDirectory() && !libDir.mkdirs()) return;
            java.nio.file.Files.write(t.toPath(), ("{\"left\": " + left + "}\n").getBytes(java.nio.charset.StandardCharsets.US_ASCII));
            java.nio.file.Files.move(t.toPath(), f.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        } catch (java.io.IOException e) {
            t.delete();
        }
    }

    /** What the packer's latest background verify run found left to verify (LayerService.sample's loop writes verify-left.json, {"left": n}, before each run and at its end); -1: none written */
    public static int verifyLeft(java.io.File leftJson) {
        if (leftJson == null || !leftJson.isFile() || leftJson.length() > 256) return -1;
        try {
            java.util.regex.Matcher m = java.util.regex.Pattern.compile("\"left\"\\s*:\\s*(\\d{1,9})").matcher(new String(java.nio.file.Files.readAllBytes(leftJson.toPath()), java.nio.charset.StandardCharsets.UTF_8));
            return m.find() ? Integer.parseInt(m.group(1)) : -1;
        } catch (java.io.IOException e) {
            return -1;
        }
    }

    /** How many played shaders the verify compared so far: verify.json's {"verified": n, "mismatched": m} (shader_sample.record_verify) as n + m; 0 when there is none */
    public static int verifyChecked(java.io.File verifyJson) {
        if (verifyJson == null || !verifyJson.isFile() || verifyJson.length() > 4096) return 0;
        try {
            String t = new String(java.nio.file.Files.readAllBytes(verifyJson.toPath()), java.nio.charset.StandardCharsets.UTF_8);
            long n = 0;
            java.util.regex.Matcher m = java.util.regex.Pattern.compile("\"(?:verified|mismatched)\"\\s*:\\s*(\\d{1,9})").matcher(t);
            while (m.find()) n += Long.parseLong(m.group(1));
            return (int) Math.min(n, Integer.MAX_VALUE);
        } catch (java.io.IOException e) {
            return 0;
        }
    }

    /** What the switch says under it: the host reads the setting once, when the game starts */
    static String SWITCH_NOTE() { return Words.s("game_applies_at_the_next_start_3", "Applies at the next start."); }
}
