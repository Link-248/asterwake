package dev.nxnative.android.library;

import dev.nxnative.android.base.Words;

import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The words of Prepare (the on-device job's card and Home's game cards) for the player: what happened and what to do, in one or two short sentences, with the
 * technical part (file paths, a tool's last [RED] line, exit codes, build IDs) kept apart for the card's Details, which the player can open and copy. Also what a
 * failure offers: Retry when running the step again can help, Try anyway when the job can go on with a check relaxed (with an honest warning), nothing when this app
 * version does not include the game, and an update when this app build itself is broken (its files do not match each other). No Android classes: LauncherJvmTest
 * runs it on the Mac.
 */
public final class PrepareText {
    private PrepareText() {}

    /**
     * What a failed job's card offers: run the step again, go on with the check relaxed (Job "try_anyway"), nothing (this app cannot do it), or another app build
     * (this build is broken: no Retry; the release app offers Check for updates)
     */
    public static final String FIX_RETRY = "retry", FIX_ANYWAY = "anyway", FIX_NONE = "none", FIX_UPDATE = "update";

    /**
     * The start of vk_tools.py check_translator's refusal after "[RED] ": the APK's translator library is not the one its own tools expect (a library from
     * another source tree, an embedded source that is not the lock's, a library without --tree-sha). Nothing on the phone can mend it; Gradle's nxPackXlateCheck
     * stops such a build. test_android_preparetext.py checks the tool still prints this text
     */
    static final String XLATE_MISMATCH = "translator does not match the lock file: ";   // the tool's own words (vk_tools.py check_translator): matched, never translated

    /** The card's text for an APK whose translator does not match its tools (XLATE_MISMATCH) */
    static String XLATE_MISMATCH_TEXT() { return Words.s("prepare_this_app_build_s_shader_transl", "App files don’t match. Install the latest version.")
            + " " + Words.s("prepare_of_the_app_or_report", "Or send the log from Details."); }

    /** A failure: text for the card (short, plain), detail for Details (may be long), fix: FIX_* */
    public static final class Failure {
        public final String text, detail, fix;

        public Failure(String text, String detail, String fix) { this.text = text; this.detail = detail == null ? "" : detail; this.fix = fix; }
    }

    /** The warning Try anyway shows before it relaxes a check: what may go wrong, plainly */
    public static String ANYWAY_WARNING() { return Words.s("prepare_this_goes_on_without_the_check", "This goes on without the check that stopped it. The game may not start, may crash, or may draw parts wrongly or not at all. ")
            + Words.s("prepare_it_has_not_been_tested", "It has not been tested this way. Your dump and saves are not changed."); }

    /** The warning of a build the profile does not list (Try anyway / Play anyway on it): the app has the shaders and fixes of the listed builds only, so it is likely, not just possible, that parts are missing (Forgejo #258, #281) */
    public static String UNSUPPORTED_WARNING() { return Words.s("prepare_this_version_is_not_supported", "This version is not supported: the app has the shaders and fixes of the supported version only, so parts of the picture are likely to be missing, ")
            + Words.s("prepare_and_the_game_may_not", "and the game may not start or may crash. Bug reports for it can't be fixed. Your dump and saves are not changed."); }

    static String lower(String s) { return s.isEmpty() ? s : s.substring(0, 1).toLowerCase(Locale.ROOT) + s.substring(1); }

    public static String capital(String s) { return s.isEmpty() ? s : s.substring(0, 1).toUpperCase(Locale.ROOT) + s.substring(1); }

    /** Worker exceptions reach the parent as text. Match the error, excluding words in a file name. */
    private static final Pattern NO_SPACE = Pattern.compile("(?:^|: |\\()(?:\\[Errno 28\\](?: |$)|ENOSPC(?: \\(|$)|No space left(?: on device)?(?:\\)|: |$))");

    private static final Pattern BAD_MODULE = Pattern.compile("the file is (?:cut short or )?damaged|does not decompress|header is cut short|: short read|not an NSO or NRO");

    public static boolean storageFull(String reason) {
        return reason != null && NO_SPACE.matcher(reason).find();
    }

    /**
     * A tool step (step: Job.STEP_TEXT's words) that ended with a non-zero exit code; lastRed: its log's last [RED] line (or null), log: the step's log file. The
     * kinds the tools report most (memory, shaders that did not translate, a dump whose shaders are not the profile's) get a sentence of their own
     */
    public static Failure toolStopped(String step, int code, String lastRed, String log, boolean generated) {
        String red = lastRed == null ? "" : lastRed.replaceFirst("^\\[RED\\]\\s*", "").trim();
        String detail = step + ": exit code " + code + (red.isEmpty() ? "" : "\n" + red) + (log == null ? "" : "\nLog: " + log);
        if (red.startsWith(XLATE_MISMATCH))
            return new Failure(XLATE_MISMATCH_TEXT(), detail, FIX_UPDATE);
        if (red.contains("MemoryError") || red.contains("out of memory") || code == 137)
            return new Failure(Words.s("prepare_the_phone_ran_out_of", " The phone ran out of memory. Close other apps, then tap Retry.").trim(), detail, FIX_RETRY);
        // prepare/pack/split_android.py's checksum check after a stop, nup.py's refused zstd extent. Try anyway splits without what does not read (DM_SPLIT_INCOMPLETE):
        // the parts of a copy with zeros in it are often ones the game reaches late or never (Pokémon Legends: Z-A's French text)
        if (red.contains("The .nup is damaged"))
            return new Failure(Words.s("prepare_your_game_file_is_damaged", "Game file damaged. Copy it again and tap Retry, or use Try anyway to skip damaged parts. The game may crash."), detail, FIX_ANYWAY);
        // nso.py's checks of the game's code against its own header: without all of it nothing can be prepared, and a retry reads the same file
        if (BAD_MODULE.matcher(red).find())
            return new Failure(Words.s("prepare_your_game_code_is_damaged", "Game file damaged. Make a fresh copy of the game and tap Retry."), detail, FIX_RETRY);
        if (red.contains("cannot publish a complete shader survey"))   // files no reader could read in an intact dump (shader_split.py split)
            return new Failure(Words.s("prepare_some_files_of_your_game", "Some files could not be read. Use Try anyway to skip them. Graphics may be missing."), detail, FIX_ANYWAY);
        // the game's own decoder ended on a stream (Yoshi and the Mysterious Book: its nn::diag abort): Try anyway leaves that stream out and starts the decoder again
        if (red.contains("archive decoder service exited"))
            return new Failure(Words.s("prepare_the_game_s_decoder_stopped", "The game couldn’t unpack a file. Tap Retry, or skip it with Try anyway. Graphics may be missing."), detail, FIX_ANYWAY);
        if (!generated && red.contains("did not build: no library written"))
            return new Failure(Words.s("prepare_some_shaders_could_not_be", "Some graphics failed to convert. With Try anyway, they may be missing."), detail, FIX_ANYWAY);
        if (red.contains("are not in the package"))
            return new Failure(Words.s("prepare_your_dump_s_shaders_are_2", "Graphics don’t match this version. Make a fresh copy of the game and tap Retry."), detail, FIX_RETRY);
        return new Failure(step + " ·" + Words.s("prepare_tap_retry_if_it_stops", " Tap Retry. If it stops again, Details has the log."), detail, FIX_RETRY);
    }

    /**
     * A stop on single items: files or parts the scan cannot read, also damaged ones of the game's data (the game often reaches them late or never, and is told as
     * incomplete: Pack.incomplete), or shaders that do not translate. Not damaged code, which every start needs
     */
    public static boolean canLeaveOut(String red) {
        return red != null && (red.contains("cannot publish a complete shader survey") || red.contains("archive decoder service exited")
                || red.contains("did not build: no library written") || red.contains("The .nup is damaged") && !red.contains("exefs/"));
    }

    /**
     * A step's log read for the reason of a stop: the last [RED] line, or a Python traceback's last line ("KeyError: 'x'") when it comes later. The packer's runner
     * (platform/android/ondevice/dm_pack.c) writes an uncaught exception as a [RED] line of its own; the traceback is read too, so a tool run without it (or whose [RED] line
     * could not be written) still gives its card a reason. Lines as PackService's Tail hands them over: trimmed, one at a time
     */
    public static final class StopReason {
        private static final Pattern EXCEPTION = Pattern.compile("^(?:[A-Za-z_][A-Za-z0-9_]*\\.)*[A-Za-z_][A-Za-z0-9_]*(?:Error|Exception|Exit|Interrupt)(?::\\s.*)?$");
        // Keep the failing keys and reasons with the final count when the player copies Details.
        private static final Pattern EXAMPLE = Pattern.compile("^\\[RED\\] (?:translation|reflection|spirv-val) failed: [0-9]+ shaders, e\\.g\\. [0-9a-f]{16}: .*");
        private final StringBuilder examples = new StringBuilder();
        private boolean inTrace;
        public volatile String reason;   // read by the step once its Tail thread is done

        /** line: one trimmed log line; true when it is a [RED] line */
        public boolean line(String line) {
            if (line.startsWith("[RED] ")) {
                inTrace = false;
                reason = line;
                if (EXAMPLE.matcher(line).matches()) {
                    if (examples.length() < 1536) examples.append('\n').append(line, 6, Math.min(line.length(), 517));
                } else {
                    if (line.contains("shaders did not build: no library written")) reason = line + examples;
                    examples.setLength(0);
                }
                return true;
            }
            if (line.startsWith("Traceback (most recent call last):")) { inTrace = true; examples.setLength(0); }
            else if (inTrace && EXCEPTION.matcher(line).matches()) { reason = line; inTrace = false; }   // frames and code lines before it never match: "File …", "raise …"
            return false;
        }
    }

    /** The job itself failed (an exception in the service): plain words, the exception in Details */
    public static Failure crashed(String step, String exception) {
        return new Failure(Words.s("prepare_stopped_because_of_an_error", "App error. Tap Retry. See Details if it happens again."), step + "\n" + exception, FIX_RETRY);
    }

    /** A step that Android ended several times (most likely for memory) */
    public static Failure killed(String step, int times, String gb) {
        return new Failure(Words.s("prepare_android_stop", "Android stopped setup %1$d times, likely due to low memory (up to %2$s GB needed). Close other apps and tap Retry.", times, gb),
                step, FIX_RETRY);
    }

    /** The split's shaders differ from the profile's list: a dump of another version, modified or incomplete; Try anyway builds what the profile's list finds in it */
    public static Failure shadersDiffer(String name, String version, String detail) {
        return new Failure(Words.s("prepare_graphics_differ", "Graphics differ in %1$s (%2$s). Copy the game again and tap Retry, or select Try anyway.", name, version), detail, FIX_ANYWAY);
    }

    /** A job for a game this app version does not include (Profile.missing): nothing to retry */
    public static Failure notIncluded(String sentence) { return new Failure(sentence, "", FIX_NONE); }

    /**
     * The card's main text for a failed job. A job of this version keeps its short text in "error" (structured) and the rest in "error_detail"; an older job kept
     * everything in "error": then the card says only where it stopped, and the old text goes to Details (failedDetail)
     */
    public static String failedText(String step, String error, boolean structured) {
        if (structured && !error.isEmpty()) return error;
        return Words.s("prepare_preparing_stopped_while", "Preparing stopped while ") + lower(step) + Words.s("prepare_tap_retry_details_says_why", ". Tap Retry. Details says why.");
    }

    static String failedDetail(String error, String detail, boolean structured) { return structured ? detail : error; }

    /**
     * The line under the progress bar: "37 %", then the shaders when the job knows how many there are ("21,548 shaders left" during the step, "1,234 of 22,852
     * shaders" otherwise), the time left and the unchanged ones a shader update keeps. Never "0 of 0": without a total the shaders are left out
     */
    static String progressLine(long percent, boolean during, long done, long total, String eta, long kept) {
        StringBuilder s = new StringBuilder(String.format(Locale.getDefault(), "%d %%", percent));
        if (total > 0) {
            if (during) s.append(String.format(Locale.getDefault(), "  ·  %,d shaders left", Math.max(0, total - done)));
            else if (done > 0) s.append(String.format(Locale.getDefault(), "  ·  %,d of %,d shaders", done, total));
            else s.append(String.format(Locale.getDefault(), "  ·  %,d shaders to make", total));
        } else if (kept > 0) {
            s.append(Words.s("prepare_shaders_up_to_date_nothing", "  ·  Graphics up to date"));
        }
        if (during && eta != null && !eta.isEmpty()) s.append("  ·  ").append(eta);
        if (kept > 0 && total > 0) s.append(String.format(Locale.getDefault(), "  ·  the other %,d are reused", kept));
        return s.toString();
    }

    /**
     * A step and what its tool says it is doing now (a "stage: <text>" line), with a count when there is one: "Finding the shaders: reading the game's program",
     * "Rewriting the game's code: rewriting main (1 of 3)". The tools write the text in lower case after the colon
     */
    static String withNote(String step, String note, String count) {
        return step + (note == null || note.isEmpty() ? "" : ": " + note) + (count == null || count.isEmpty() ? "" : " · " + count);
    }

    /**
     * " · still working, last update 3 min ago" after a minute or more without a line from the running step's tool, else "": a phase that prints nothing for long
     * (a large file read, a storage flush) shows that the app has not stopped watching it, and how long it has been
     */
    static String quietText(long seconds) {
        if (seconds < 60) return "";
        long m = seconds / 60;
        String elapsed = m < 60 ? Words.s("prepare_progress_minutes", "%1$s min", m)
                : Words.s("prepare_progress_hours", "%1$s h %2$s min", m / 60, String.format(Locale.getDefault(), "%02d", m % 60));
        return " · " + Words.s("prepare_still_working_last_update", "Still working. Last update %1$s ago", elapsed);
    }

    /**
     * The shaders step while a delta update writes out the shaders it keeps from the older library (vk_android_build.py's "keep" stage, before it translates the
     * others): "Reusing graphics: 12,000 of 42,800"
     */
    static String keepText(long done, long total) {
        return Words.s("prepare_keeping_the_shaders_already_transl", "Reusing graphics") + (total > 0 ? String.format(Locale.getDefault(), ": %,d of %,d", Math.min(done, total), total) : "");
    }

    /**
     * A step and its count from the tool's progress lines (Job.stepText; not the shaders step's, which counts shaders). The split counts the dump's files it
     * reads, not shaders (shader_split.py's "progress: <files done>/<files>"), so its count says so: "Finding the shaders: 1,203 of 1,890 files". part: the
     * tool's "<n>%" inside a large file, added as "(40 % of a large file)"
     */
    /** A step's count alone, for after its stage text (withNote): "203 of 1,442 files", "40 % of a large file"; "" while it has none */
    static String countText(boolean files, long done, long total, String part) {
        String c = total > 0 ? String.format(Locale.getDefault(), files ? "%,d of %,d " + (total == 1 ? "file" : "files") : "%,d / %,d", done, total) : "";
        String p = part != null && part.matches("\\d+%") ? part.replace("%", " %") + " of a large file" : "";
        return c.isEmpty() ? p : p.isEmpty() ? c : c + " (" + p + ")";
    }

    static String stepCountText(String step, boolean files, long done, long total, String part) {
        String count = files ? (total > 0 ? String.format(Locale.getDefault(), ": %,d of %,d %s", done, total, total == 1 ? "file" : "files") : "")
                : total > 1 ? String.format(Locale.getDefault(), " %,d / %,d", done, total) : total == 1 || done == 0 ? "" : String.format(Locale.getDefault(), " %,d", done);
        return step + count + (part != null && part.matches("\\d+%") ? " (" + part.replace("%", " %") + " of a large file)" : "");
    }

    /**
     * Why a game card needs preparing, in a few words for the card (the full reason goes to its Details): no pack yet, a pack that cannot be read, a pack whose code
     * was left unfinished, or a Prepare that stopped part way (a job beside the dump that is not done)
     */
    public static String needsPreparing(boolean packThere, boolean unfinished, boolean jobStopped) {
        if (jobStopped) return Words.s("prepare_preparing_was_not_finished_tap", "Preparing was not finished. Tap Continue to go on where it stopped.");
        if (unfinished) return Words.s("prepare_the_pack_s_game_code", "An update of this game stopped part way. Prepare again finishes it and keeps the shaders that are done. This can take a while.");
        if (packThere) return Words.s("prepare_the_pack_cannot_be_read", "What was prepared for this game cannot be read. Prepare makes it again.");
        return Words.s("prepare_no_pack_yet_prepare_makes", "Not prepared yet. Prepare does it from your game file.");
    }

    /** vk_package.py open_packs under Try anyway (DMSH_VK_REQUIRE_ALL=0): "[RED] <n> of the <m> shaders to build are not in the package …" */
    private static final Pattern MISSING = Pattern.compile("^\\[RED\\] (\\d+) of the (\\d+) shaders to build are not in the package .*library is written without them");

    /** {n, m} from the shaders step's line naming the shaders this game version lacks (Try anyway), else null */
    public static long[] missingShaders(String line) {
        Matcher m = MISSING.matcher(line);
        return m.find() ? new long[] {Long.parseLong(m.group(1)), Long.parseLong(m.group(2))} : null;
    }

    /** One sentence for the player after a Try anyway whose game version lacks some of the profile's shaders; supported: Profile.supportedShort */
    static String missingShadersText(long n, long of, String supported) {
        return String.format(Locale.US, "%,d of its %,d shaders are not in this game version, so some things may not draw. All of them are in %s.", n, of, supported);
    }

    // ---- Prepare without shaders (a game the shader layer covers, ShaderLibs.layerCovers; platform/android/SHADERS.md "Prepare without shaders") ----

    /** The done line of a code-only job (Job.codeOnly) */
    static String READY_CODE_ONLY() { return Words.s("prepare_ready_to_play_it_builds", "Ready. Graphics are prepared as you play."); }

    /** A whole Prepare of a game the layer covers that stopped in its shader translation (Ondevice: the resume question, the job's Manage): finish with the code only */
    public static String SKIP_SHADERS() { return Words.s("prepare_finish_without_shaders", "Skip graphics setup"); }
    public static String SKIP_SHADERS_TEXT() { return Words.s("prepare_or_finish_with_the_game", "Or finish with the game's code only: the game then plays and builds its shaders while you play; Build all on its page makes the whole set later."); }

    /** The checkbox of Prepare's dialog: the whole shader set in the same job */
    public static String ALSO_SHADERS() { return Words.s("prepare_also_build_all_shaders_now", "Also build all shaders now"); }

    /** Prepare's text for a game the layer covers: the code and, with the box ticked (the default), all shaders; without them it plays with parts of the picture missing */
    public static String codeOnlyText(String timeText) {
        return Words.s("prepare_code_and_all_shaders", "The app rewrites the game's code (a few minutes) and builds all its shaders (%1$s, best on the charger). Without them, parts of the picture can be missing and the game can stutter.", timeText);
    }

    /** The one-time explanation at the first start of a game with no shader library (MainActivity.launch, Prefs.layerExplained) */
    public static String LAYER_FIRST_RUN() { return Words.s("prepare_shaders_build_as_you_play_the", "Shaders build as you play. The first start can show a black or half-empty picture for several minutes, ")
            + Words.s("prepare_longest_in_a_big_game", "longest in a big game (it starts with the title and intro, then each new place): the phone is making the first shaders and gets warm, so keep it charging. ")
            + Words.s("prepare_a_label_at_the_top", "A label at the top shows the progress, and later starts are much faster because the shaders are kept. ")
            + Words.s("prepare_build_all_on_the_game_2", "Build all on the game's page makes the whole set now, and Import a library there takes one built on a computer."); }

    /** The game page's shaders row for a game that builds its shaders as it plays (GameSettings): its title, with the count built so far (LayerPending.built) */
    static String layerRowTitle(int built) { return String.format(Locale.US, "Shaders: built while playing (%,d built)", built); }

    /** The game page's row title for a game on an older library that the layer fills (Pack.shaderLayerFills) */
    public static String OLDER_LAYER_TITLE() { return Words.s("prepare_shaders_older_built_while_playing", "Shaders: older, built while playing"); }

    /**
     * Its words: the game plays now and what the older library lacks is built while it runs. same: the library is of the profile's own inputs (its shaders are as this version
     * makes them); otherwise they may differ, and only Update shaders makes them all again. dump: Prepare can run on the phone
     */
    public static String olderLayerText(boolean same, boolean dump) {
        return Words.s("prepare_the_game_plays_now_on", "You can play now. Missing graphics are prepared as you play. ")
                + (same ? "" : Words.s("prepare_the_ones_it_has_stay", "Existing graphics stay unchanged until you update them. "))
                + (dump ? Words.s("prepare_update_shaders_builds_the_whole", "Update graphics prepares everything now. Keep the phone plugged in. To do it later, choose Files and mods › Prepare again.")
                        : Words.s("prepare_the_whole_set_can_come", "The whole set can come from a computer with Import a library."));
    }

    /** Its Build all button; minutes: ShaderLibs.minutes of the game's shader count */
    public static String buildAllLabel(String minutes) { return "Build all (" + minutes + ")"; }

    /** The game page's row for a game the phone cannot prepare that plays on an older shader library (GameSettings.olderShadersRow) */
    public static String OLDER_NO_DUMP() { return Words.s("prepare_the_game_plays_with_the_shader", "The game plays with the shaders it has, of an older version. This game's file is not one the phone can prepare, so the new ones come from a computer: ")
            + Words.s("prepare_build_them_there_scripts_pack", "build them there (prepare/pack/pack_android.py) and add the library with Import a library."); }

    /** The game card's state for that game (MainActivity.check): it plays; nothing is updated on the phone */
    public static String READY_OLDER() { return Words.s("prepare_ready_u00b7_older_shaders", "You can play now · Older graphics"); }
    /** The card's state while a pack's shaders are checked in the background (Ondevice.sampledKeep), and what the page says once they are found current */
    public static String CHECKING_SHADERS() { return Words.s("prepare_ready_u00b7_checking_shaders_u2026", "You can play now · Checking graphics"); }
    public static String SHADERS_UP_TO_DATE() { return Words.s("prepare_shaders_up_to_date", "Graphics up to date"); }

    /**
     * The recommendation of an optional shader build (ShaderState.need: the game plays without it): minutes: ShaderLibs.minutesText of what it translates; layer: the shader
     * layer builds the missing shaders while the game runs (else the game plays on its older shaders)
     */
    public static String recommendText(String minutes, boolean layer) {
        return Words.s("prepare_recommended_build_all_shaders", "Recommended: build all shaders now for smoother play (%1$s, best on the charger).", minutes) + " "
                + (layer ? Words.s("prepare_you_can_play_now_built_as_you_play", "You can play now; missing shaders are built as you play.")
                        : Words.s("prepare_you_can_play_now_older", "You can play now on the older shaders."));
    }
}
