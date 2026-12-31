package dev.nxnative.android.home;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.DumpCheck;
import dev.nxnative.android.library.DumpLayout;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameFile;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.PrepareText;
import dev.nxnative.android.library.ShaderState;
import dev.nxnative.android.options.ModsUi;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.Ui;

import android.os.Environment;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** Checks each game card and follows shader checks, updates and preparation while the screen is open. */
public final class GameChecks {
    private final MainActivity a;

    public GameChecks(MainActivity a) { this.a = a; }

    public boolean checking() { return checks > 0; }

    public void pause() {
        updateUi.removeCallbacks(modRun);
        updateUi.removeCallbacks(updateRun);
        updateUi.removeCallbacks(sampleRun);
        updateUi.removeCallbacks(verifyRun);
    }

    void reset() {
        updating.clear();
        verifyTiles.clear();
        sampleSig = Ondevice.sampleSignature();
        updateUi.removeCallbacks(sampleRun);
        if (Ondevice.sampleAny()) updateUi.postDelayed(sampleRun, 2000);
    }

    private final Runnable modRun = this::modTick;

    public void modTick() {
        updateUi.removeCallbacks(modRun);
        if (a.resumed() && !a.isFinishing() && !a.isDestroyed() && ModsUi.tick(a, a.currentGame())) updateUi.postDelayed(modRun, 500);
    }

    // ---- A game card whose shaders are updated in the background while it stays playable: its state line carries the update's count and time left,
    // every 2 s while Home shows ("Ready · updating shaders 1,234 / 22,852 · about 12 min left"); when the job is done the cards are checked again ----
    private final java.util.Map<TextView, Game> updating = new java.util.HashMap<>();
    private final android.os.Handler updateUi = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable updateRun = this::updateTick;
    private String updateDone;

    /** Whether this tile's game still needs an update, or has its shaders checked for one */
    boolean updating(TextView st) { return updating.containsKey(st) || (GameGrid.kindOf(st) & GameGrid.ST_UPDATE) != 0; }

    // ---- The quick shader check (Ondevice.sampledKeep, SampleQueue): on Home its pack's tile shows the corner ring with the check's progress (updateTick; its words are the ring's
    // description), on the game's page a card with the bar and Skip (GameSettings.shaderCheckCard). Home is rebuilt when the line changes, a check starts, ends or is skipped ----
    private final java.util.Set<TextView> sampleSeen = new java.util.HashSet<>();   // tiles that showed the quick check of the shaders
    private String sampleSig = "";
    private final Runnable sampleRun = this::sampleTick;

    public void sampleTick() {
        updateUi.removeCallbacks(sampleRun);
        if (!a.resumed()) return;
        if (!Ondevice.sampleSignature().equals(sampleSig)) { a.refresh(); return; }   // a check started, ended, was skipped, or the line moved: the tiles are built again
        if (Ondevice.sampleAny()) updateUi.postDelayed(sampleRun, 2000);
    }

    // The launcher's verify queue notifies Home when a check starts. Only running checks need progress updates.
    private final java.util.Map<TextView, Game> verifyTiles = new java.util.HashMap<>();
    private final Runnable verifyRun = this::verifyTick;

    public void verifyTick() {
        updateUi.removeCallbacks(verifyRun);
        if (!a.resumed() || verifyTiles.isEmpty()) return;
        boolean active = false;
        for (java.util.Map.Entry<TextView, Game> e : verifyTiles.entrySet()) {
            if (e.getKey().getParent() == null) continue;   // a card of an older list
            File pack = new File(e.getValue().packDir);
            if (Ondevice.verifying(pack)) { active = true; GameGrid.state(e.getKey(), PrepareText.CHECKING_SHADERS(), R.color.bn_leaf, GameGrid.ST_SOFT | GameGrid.ST_WORKING); continue; }
            if ((GameGrid.kindOf(e.getKey()) & GameGrid.ST_WORKING) != 0) { a.refresh(); return; }   // it ended: the cards are counted again (none left: the game page says "Shaders checked")
        }
        if (active) updateUi.postDelayed(verifyRun, 2000);
    }

    public void updateTick() {
        updateUi.removeCallbacks(updateRun);
        updateCards(updating);
    }

    /** A check just finished for one tile. Show its progress now without rereading earlier jobs or delaying their next poll. */
    private void watchUpdate(TextView st, Game g) {
        updating.put(st, g);
        updateCards(java.util.Map.of(st, g));
    }

    private void updateCards(java.util.Map<TextView, Game> cards) {
        if (!a.resumed() || cards.isEmpty()) return;
        boolean done = false;
        for (java.util.Map.Entry<TextView, Game> e : cards.entrySet()) {
            if (e.getKey().getParent() == null) continue;   // a card of an older list
            Game g = e.getValue();
            a.grid.shaderProgress.remove(e.getKey());
            Job j = Ondevice.cardJob(a, g);
            if (j == null && Ondevice.sampling(new File(g.packDir))) {   // the quick check: its words and its bar on the tile's ring
                Ondevice.SampleView sv = Ondevice.sampleView(new File(g.packDir));
                String check = sv != null && !sv.running ? sv.waiting : Tx.s(R.string.prepare_check_graphics);
                if (sv != null && sv.bar > 0) check += " · " + Tx.percent(sv.bar / 1000f);
                GameGrid.state(e.getKey(), GroupsHome.playNow(check), R.color.bn_leaf, GameGrid.ST_SOFT | GameGrid.ST_WORKING);
                if (sv != null && sv.bar > 0) a.grid.shaderProgress.put(e.getKey(), sv.bar / 1000f);
                sampleSeen.add(e.getKey());
                continue;
            }
            if (j == null && sampleSeen.remove(e.getKey())) {   // the quick check ended: kept (the library is this version's: the card is checked again, "Ready") or not (the update goes on as before)
                if (Pack.libraryOf(new File(g.packDir)) != null) Toast.makeText(a, PrepareText.SHADERS_UP_TO_DATE(), Toast.LENGTH_SHORT).show();
                done = true;
                continue;
            }
            if (j == null) {   // its own update stopped and waits for the player, while the launcher remembers another game's job
                Job own = stoppedJob(new File(g.gameDir), g.titleId);
                if (own != null && own.stopped()) j = own;
            }
            if (j == null) {   // no update runs for this card: say why instead of "updating" with no count
                boolean busy = Ondevice.busy(a) || Ondevice.liningUp(a, new File(g.gameDir));
                if (!busy) {
                    done = true;   // recheck the idle tile, including whether its manual offer was dismissed
                    continue;
                }
                GameGrid.state(e.getKey(), GroupsHome.queued(true, false), R.color.bn_leaf, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);
                continue;
            }
            String s = j.state();
            a.grid.shaderProgress.put(e.getKey(), Ondevice.part(j));
            if (s.equals("done")) {   // once per finished job: a card that still reads as updating after the check is not checked again and again
                String key = j.file.getPath() + ":" + j.file.lastModified();
                if (!key.equals(updateDone)) { updateDone = key; done = true; }
                continue;
            }
            String line = j.summary(true);
            if (s.equals("running") || s.equals("paused")) {
                String part = Tx.percent(Ondevice.part(j));
                line = s.equals("running") ? Tx.s(R.string.groups_updating, part) : line + " · " + part;
            }
            GameGrid.state(e.getKey(), GroupsHome.playNow(line), R.color.bn_leaf, s.equals("running") ? GameGrid.ST_SOFT | GameGrid.ST_WORKING : GameGrid.ST_SOFT);
        }
        if (done) { a.refresh(); return; }   // the new library is in: the cards' states are checked again ("Ready")
        if (!updateUi.hasCallbacks(updateRun)) updateUi.postDelayed(updateRun, 2000);
    }

    /** Why a game cannot start as it is, in a few words (unfinished or busy pack code, another game build, no current shader library), and whether Prepare fixes it */
    private static final class Problem {
        final String label;
        final boolean prepare;   // Prepare (on the phone, from the dump) makes what is missing
        boolean working;       // something is being made now: the tile shows its moving bar
        boolean interrupted;   // the warning offers Prepare again for an interrupted update
        boolean shadersOnly;   // only the shader library is missing
        boolean playable;      // ... and an older library of the same ABI plays while the update makes it (Pack.playableLibrary)
        boolean onDemand;      // no library to play on at all, but the shader layer covers the game: Play starts it and the shaders are built as it runs (Pack.shadersOnDemand); Prepare shaders is optional
        boolean anyway;        // Play still starts it after a warning (an untested game version, another version's RomFS: MainActivity.launch)
        boolean converted;     // only an NX archive is left, which Prepare cannot read: a tap turns it back into the game's file first (backToOriginal)
        boolean lost;          // the app's own pack no longer reads, or its shader library is gone: prepared again by itself (Ondevice.autoRepair)
        boolean resume;        // a Prepare beside the dump stopped part way: the button continues it
        boolean repick;        // the game's file is gone (GameFile): the button picks it again
        File saveGone;         // the picked save folder is gone: the button asks (the app's save, or pick the folder again)
        ShaderState.Off off = ShaderState.Off.NONE;   // "Shaders needed" with no library to play on: why the shader layer does not let it play now (the switch, a line, the folder)
        String reason = "";    // one short line under the state: why, and what the button does
        String detail = "";    // the technical part (what was compared: build IDs, the pack's error, its folder), in the card's Details and the log

        Problem(String label, boolean prepare) { this.label = label; this.prepare = prepare; }
    }

    /** The card's short state when the game cannot start as it is; null when it can */
    private Problem problem(Game g) {
        File pd = new File(g.packDir), gd = new File(g.gameDir);
        File saveGone = Folders.goneSave(a, g);
        if (saveGone != null) {   // a picked save folder that is gone: the start would make a new empty save there, so it asks first
            Problem s = new Problem(Tx.s(R.string.prepare_save_folder_gone), false);
            s.saveGone = saveGone;
            s.reason = GameFile.saveGoneText(saveGone.getName());
            s.detail = saveGone.getPath();
            return s;
        }
        String gone = gone(g);
        if (gone != null) {   // deleted, moved, renamed (or, for a .nup used where it is, its permission taken back): nothing else can be told
            Problem s = new Problem(Tx.s(R.string.home_game_file_gone), false);
            s.repick = true;
            s.reason = GameFile.goneText(gd.getName());
            s.detail = gone;
            return s;
        }
        boolean nx = NxPlayback.restorable(a, g.titleId, gd), dump = nx || Ondevice.isDump(gd);
        Pack p;
        String readError = null;
        try { p = Pack.read(pd); } catch (IOException e) { p = null; readError = e.getMessage(); }
        String unfinished = p == null ? null : p.unfinishedModule();
        if (p == null || unfinished != null) {
            // Why it needs preparing, so the card does not only say "Needs preparing": no pack yet, one that cannot be read, code left unfinished, or a Prepare that
            // stopped part way (its job beside the dump: the button continues it rather than asking to start over)
            Job j = stoppedJob(gd, g.titleId);
            Problem s = new Problem(j != null ? Tx.s(R.string.home_preparing_not_finished) : Tx.s(R.string.home_needs_preparing), dump || j != null);
            s.resume = j != null;
            s.interrupted = unfinished != null;
            s.lost = dump && !nx && j == null && Ondevice.appMade(a, gd, pd, g.titleId);
            s.reason = dump || j != null ? PrepareText.needsPreparing(pd.isDirectory() && readError != null && new File(pd, "pack.tsv").isFile(), unfinished != null, j != null)
                    : Tx.s(R.string.home_this_game_has_no_pack_3);
            s.detail = (j != null ? j.statusText(false) + "\n\n" : "") + (readError != null ? readError : "The code of " + unfinished + " is not whole: replacing it did not finish.")
                    + "\nPack: " + pd + (j != null ? "\n" + j.errorDetail() : "");
            return s;
        }
        if (PackCheck.rewriting(a, pd, gd, p.titleId) != null) { Problem w = new Problem(Tx.s(R.string.home_preparing), false); w.working = true; return w; }
        BuildCheck.Result b = NxPlayback.build(a, p, gd);
        if (!b.ok()) {
            android.util.Log.w("nxnative", g.titleId + " " + g.gameDir + " with pack " + g.packDir + ": " + b.label() + ": " + b.detail);
            Problem s = new Problem(b.label(), dump && (b.kind == BuildCheck.Kind.OTHER_BUILD || b.kind == BuildCheck.Kind.MISSING));   // Prepare makes a pack of the dump's build; it cannot fix unreadable files, an unsupported build or another version's data
            s.anyway = b.kind == BuildCheck.Kind.UNSUPPORTED || b.kind == BuildCheck.Kind.ROMFS;
            s.reason = s.anyway ? Tx.s(R.string.home_unsupported_version_parts_of_the) : s.prepare ? b.message.split("\n\n")[0] : "";
            s.detail = b.message + "\n\n" + b.detail + "\nPack: " + pd;
            return s;
        }
        String lost = Pack.libraryProblem(pd, g.titleId);
        boolean started = dump && lost != null && Ondevice.withoutShaders(a, gd, pd, g.titleId);   // meant to: it plays as it is
        if (lost != null && (!dump || nx || started) && Pack.shadersOnDemand(pd, g.titleId, Prefs.layerEnv(a, g.titleId))) {
            // Never blocks Play: the layer builds what the game asks for while it runs (LayerWatch), and the game page offers Prepare shaders for the whole set (GameSettings)
            Problem s = new Problem(Tx.s(R.string.home_ready), false);
            s.onDemand = true;
            s.converted = nx && !started;   // it plays, but its shaders were never made ahead
            s.shadersOnly = true;
            s.reason = Tx.s(R.string.prepare_no_shaders_yet) + " " + Tx.s(dump ? R.string.prepare_build_all_makes_set : R.string.prepare_import_library_makes_set);
            s.detail = Pack.libraryProblem(pd, g.titleId);
            return s;
        }
        if (Pack.libraryProblem(pd, g.titleId) != null) {
            Problem s = new Problem(Tx.s(dump ? R.string.home_needs_preparing : R.string.game_shaders_needed), dump);   // the button beside it prepares
            s.shadersOnly = true;
            s.playable = Pack.playableLibrary(pd, g.titleId) != null;
            s.converted = nx;
            s.lost = dump && !nx && !s.playable && !started && stoppedJob(gd, g.titleId) == null && Ondevice.appMade(a, gd, pd, g.titleId);
            if (!s.playable) {
                // why the game cannot build them as it plays (the switch, a line of its own, no folder to build in, not a Switch 2 title) and what the player can do: ShaderState
                s.off = GameSettings.layerOff(a, pd, g.titleId);
                s.reason = GameSettings.neededText(pd, g.titleId, s.off, dump);
                s.detail = Pack.libraryProblem(pd, g.titleId);
            }
            return s;
        }
        return null;
    }

    /** Why a game's file or folder is gone, for Details; null when it is there (or cannot be told: no All files access for a game read by its path) */
    String gone(Game g) {
        File gd = new File(g.gameDir);
        if (NxPlayback.only(a, g.titleId, gd)) return null;
        if (PickedNup.is(a, g.gameDir)) return PickedNup.problem(a, gd);
        boolean readable = Environment.isExternalStorageManager() || CopyPlan.inApp(AppStorage.root(a), g.gameDir);
        return GameFile.gone(gd.exists(), readable) ? Tx.s(R.string.err_path_is_not_there, gd.getPath()) : null;
    }

    /** A Prepare of this dump that stopped part way (its job.json beside the dump, not done), else null */
    static Job stoppedJob(File dump, String titleId) {
        File f = Job.fileOf(DumpCheck.workOf(dump, titleId));
        try {
            Job j = f.isFile() ? Job.read(f) : null;
            return j != null && !"done".equals(j.state()) && !j.state().isEmpty() ? j : null;
        } catch (IOException e) {
            return null;
        }
    }

    /** The update the player paused of a game that can be played, also while the launcher remembers another game's job; null: none. One that stopped for another reason may start again by itself */
    private Job pausedUpdate(Game g) {
        File f = a.addGames.updateOf(g) == null ? new File(g.gameDir) : a.addGames.updateOf(g);
        try {
            Job j = stoppedJob(f, Edition.wouldPrepareFirst(a, f) ? DumpLayout.programId(f, 1) : g.titleId);   // the job is named after the version that is prepared (Ondevice.picked)
            return j != null && GameList.samePath(f.getPath(), j.dump().getPath()) && (j.gpuUserPaused() || "paused".equals(j.state()) && "user".equals(j.reason())) ? j : null;
        } catch (IOException e) { return null; }   // (the card's check says what is wrong with the file)
    }

    private static int checks;   // the cards being checked now; main thread only
    private static final List<Runnable> afterChecks = new ArrayList<>();   // the other programs wait until every card has its verdict

    /** The card's state, checked off the main thread (NSO headers, the stamp, and for a ready pack the rewriter's key, which hashes the modules) */
    void check(Game card, TextView st, Ui.Action play, LinearLayout info, GameGrid.TileInfo tile) {
        checks++;
        new Thread(() -> {
            Game g = Folders.repack(a, Edition.shown(a, card));   // a remembered pack folder that is gone: the usual search instead (app storage first)
            long editionMs = Edition.extraPlayedMs(a, card, g);
            Problem problem = problem(g);
            Profile fallback = problem != null && problem.playable ? Profile.of(g.titleId) : null;
            if (problem == null || fallback != null && fallback.generated)
                Ondevice.keptVerify(a, new File(g.packDir), g.titleId);
            boolean plays = problem == null || problem.onDemand || problem.playable;
            long waits = -1;
            if (plays) try { waits = BuildCheck.update(Pack.read(new File(g.packDir)), new File(g.gameDir)); } catch (IOException e) { /* problem says it */ }
            if (waits >= 0) AddGames.updates.add(g.gameDir); else AddGames.updates.remove(g.gameDir);
            File update = plays ? a.addGames.updateOf(g) : null;
            String gameOffer = update == null ? null : DumpLayout.updateOffer(update, Profile.of(g.titleId),
                    update.getPath().equals(g.gameDir) ? waits : GameList.version(Game.key(update.getPath(), g.titleId)));
            Job paused = plays ? pausedUpdate(g) : null;
            float part = paused == null ? 0 : Ondevice.part(paused);
            boolean inside = waits >= 0;   // the app's own updates of the pack read the newest version of this file: they would make that one, not this pack's
            Boolean ok = null;
            if (!inside && plays) try {
                Ondevice.Refresh refresh = Ondevice.refresh(a, new File(g.gameDir), Pack.read(new File(g.packDir)));
                if (refresh != null) ok = !refresh.needed();
            } catch (IOException e) { /* cannot tell */ }
            Boolean code = ok;
            boolean asks = problem != null && problem.converted && StartGame.buildsFirst(a, g);
            boolean lacks = problem == null && Pack.filesMissing(new File(g.packDir), g.titleId);
            boolean held = Ondevice.onTapOnly(a);   // a test: updates wait for a tap, and every one of them can be tapped
            Job gpu = problem == null && !Boolean.FALSE.equals(code) ? Ondevice.gpuRecheck(a, g) : null;
            boolean own = Boolean.FALSE.equals(ok) && !NxPlayback.restorable(a, g.titleId, new File(g.gameDir)) && Ondevice.ownPack(new File(g.gameDir), new File(g.packDir), g.titleId);   // the app's own pack, its code from older tools
            boolean renews = !inside && problem != null && problem.playable && problem.prepare && !Boolean.FALSE.equals(ok) && Ondevice.shadersRenew(a, new File(g.gameDir), new File(g.packDir), g.titleId);
            a.runOnUiThread(() -> {
                if (info.getParent() == null) return;
                if (editionMs > 0 && a.grid.groups != null) {
                    tile.editionMs = editionMs;
                    a.grid.groups.regroupSoon();
                }
                tile.prep = problem != null && problem.prepare && !problem.playable;
                if (gpu != null && !held) Ondevice.queueGpuRecheck(a, gpu);
                // An APK update's new shaders: the quick check of the pack's older library (Ondevice.autoCheck)
                if (!own && !inside && problem != null && problem.shadersOnly && problem.prepare && !problem.converted) Ondevice.autoCheck(a, new File(g.gameDir), new File(g.packDir), g.titleId);
                if (problem == null) {   // ready; while the launcher verifies a kept library's played shaders, the tile's ring says so (verifyTick)
                    File pack = new File(g.packDir);
                    boolean verifying = Ondevice.verifying(pack);
                    if (gpu != null && held && !verifying && !Ondevice.liningUp(a, new File(g.gameDir))) {
                        GameGrid.state(st, GroupsHome.playNow(Tx.s(R.string.game_update_shaders)), R.color.bn_accent, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);
                        st.setOnClickListener(v -> Ondevice.prepare(a, new File(g.gameDir), false));   // the job is done but for the driver's pass: it starts with no question
                    }
                    else if (gpu != null && !verifying) GameGrid.state(st, GroupsHome.queued(true, false), R.color.bn_leaf, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);   // its shader parts are gone over once after an app update
                    else if (lacks && !verifying) GameGrid.state(st, Tx.s(R.string.home_ready_lacks), R.color.bn_accent, GameGrid.ST_SOFT);
                    else GameGrid.state(st, verifying ? PrepareText.CHECKING_SHADERS() : Tx.s(R.string.home_ready), R.color.bn_leaf, verifying ? GameGrid.ST_SOFT | GameGrid.ST_WORKING : GameGrid.ST_HIDDEN);
                    if (Ondevice.verifyWanted(pack)) { verifyTiles.put(st, g); verifyTick(); }
                }
                else if (problem.converted && (problem.onDemand || problem.playable)) {
                    GameGrid.state(st, asks ? Tx.s(R.string.state_tap) : GroupsHome.playNow(Tx.s(R.string.state_tap)), R.color.bn_accent, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);
                    st.setOnClickListener(v -> Ondevice.prepareNow(a, new File(g.gameDir), false));
                }
                else if (problem.onDemand) GameGrid.state(st, problem.label, R.color.bn_leaf, GameGrid.ST_HIDDEN);   // Play starts it; the layer builds the shaders as it runs
                else if (problem.playable && !problem.prepare) GameGrid.state(st, PrepareText.READY_OLDER(), R.color.bn_leaf, GameGrid.ST_SOFT);   // not a dump: nothing is updated on the phone (the page says where new ones come from)
                else if (problem.playable && Ondevice.sampling(new File(g.packDir))) { GameGrid.state(st, PrepareText.CHECKING_SHADERS(), R.color.bn_leaf, GameGrid.ST_SOFT | GameGrid.ST_WORKING); watchUpdate(st, g); updateUi.removeCallbacks(sampleRun); updateUi.postDelayed(sampleRun, 2000); }   // the quick check of the older library (Ondevice.sampledKeep): the card follows it
                else if (problem.playable) {
                    File pack = new File(g.packDir);
                    boolean offer = !Prefs.shaderUpdateDismissed(a, g.titleId, BuildConfig.NX_DMSH_VK_CHAIN) && Ondevice.verifyText(pack) == null
                            && (held || Pack.shadersKnownStale(pack, g.titleId) || !Pack.shaderLayerFills(pack, g.titleId, Prefs.layerEnv(a, g.titleId)));
                    if (renews && paused == null && Ondevice.verifyText(pack) == null && Ondevice.autoShaderUpdate(a, new File(g.gameDir), pack))
                        GameGrid.state(st, GroupsHome.queued(true, false), R.color.bn_leaf, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);
                    else if (offer) {
                        GameGrid.state(st, GroupsHome.playNow(Tx.s(R.string.game_update_shaders)), R.color.bn_accent, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);
                        st.setOnClickListener(v -> a.updateShaders(g));
                    }
                    else GameGrid.state(st, Tx.s(R.string.home_ready), R.color.bn_leaf, GameGrid.ST_HIDDEN);
                }
                else GameGrid.state(st, problem.label, problem.prepare || problem.anyway ? R.color.bn_accent : R.color.bn_danger, problem.working ? GameGrid.ST_WORKING : 0);
                if (problem != null && !problem.playable && !problem.onDemand && (!problem.reason.isEmpty() || !problem.detail.isEmpty())) {   // why, and what the chip does, behind a badge
                    TextView why = Ui.warnChip(a, Tx.s(R.string.home_why), problem.label, problem.reason);
                    why.setOnClickListener(v -> Ui.explain(a, problem.label, problem.reason.isEmpty() ? problem.label : problem.reason, problem.detail).setPositiveButton(android.R.string.ok, null).show());
                    LinearLayout.LayoutParams wl = Ui.wrap();
                    wl.topMargin = a.dp(6);
                    info.addView(why, wl);
                }
                // A newer version is there (an update was added): the prepared one plays on, and a tap prepares the new one
                if (update != null && !Ondevice.shows(g) && update.equals(a.addGames.updateOf(g))) {
                    boolean lined = Ondevice.liningUp(a, update);
                    GameGrid.state(st, lined ? GroupsHome.queued(true, false) : GroupsHome.playNow(gameOffer), lined ? R.color.bn_leaf : R.color.bn_accent, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);
                    if (!lined) st.setOnClickListener(v -> a.addGames.prepareNewer(g));
                }
                // an untested build: the tile opens the page; Play there asks first (launch)
                if (problem != null && problem.saveGone != null) {
                    play.setText(Tx.s(R.string.home_fix_the_save_folder));
                    play.setOnClickListener(v -> Folders.saveGoneDialog(a, g, problem.saveGone));
                    st.setOnClickListener(v -> play.performClick());   // the state chip does what the state needs
                    st.setContentDescription(play.label.getText() + ": " + st.getText());
                }
                if (problem != null && problem.repick) {
                    play.setText(Tx.s(R.string.home_pick_it_again));
                    play.setIcon(R.drawable.ic_add);
                    play.setOnClickListener(v -> a.addGames.relink(g));
                    st.setOnClickListener(v -> play.performClick());   // the state chip does what the state needs
                    st.setContentDescription(play.label.getText() + ": " + st.getText());
                }
                if (problem != null && problem.prepare && !problem.playable) {   // the big button prepares (Ondevice asks first and says what it will make)
                    play.setText(problem.resume ? Tx.s(R.string.home_continue_preparing)
                            : problem.interrupted ? Tx.s(R.string.common_prepare_again)
                            : problem.shadersOnly ? Tx.s(R.string.common_prepare_shaders) : Tx.s(R.string.common_prepare));
                    play.setIcon(R.drawable.ic_build);
                    play.setOnClickListener(v -> { if (!a.needAccess(new File(g.gameDir))) Ondevice.prepare(a, new File(g.gameDir), false); });
                    st.setOnClickListener(v -> play.performClick());   // the state chip does what the state needs
                    st.setContentDescription(play.label.getText() + ": " + st.getText());
                }
                if (problem != null && problem.lost && !a.addGames.lacksAccess(g) && Ondevice.autoRepair(a, new File(g.gameDir), new File(g.packDir)))
                    GameGrid.state(st, GroupsHome.queued(false, false), R.color.bn_accent, GameGrid.ST_WORKING);
                if (paused != null && !Ondevice.shows(g) && !Ondevice.liningUp(a, paused.dump())) {
                    GameGrid.state(st, GroupsHome.playNow(part < 0 ? Tx.s(R.string.prepare_paused) : Tx.s(R.string.state_update_paused, Tx.percent(part))), R.color.bn_accent, GameGrid.ST_SOFT | GameGrid.ST_UPDATE | GameGrid.ST_PAUSED);
                    st.setOnClickListener(v -> Ondevice.resumeUpdate(a, paused));
                    return;
                }
                if (!Boolean.FALSE.equals(code)) {
                    if (Boolean.TRUE.equals(code) && update == null && paused == null && Profile.program(g.titleId) == 0) afterChecks.add(() -> Ondevice.autoPrograms(a, g));
                    return;
                }
                // The app's own pack whose code older tools made (an APK update changed the rewriter or the profile's patches): updated in the background, no question;
                // the card says so like a shader update. Play stays on: the new code is swapped in only when the rewrite is complete
                if (own) {
                    if (Ondevice.autoCodeUpdate(a, new File(g.gameDir), new File(g.packDir))) {
                        GameGrid.state(st, GroupsHome.queued(true, false), R.color.bn_leaf, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);
                        watchUpdate(st, g);
                    } else {
                        boolean stopped = Ondevice.codeUpdateTried(new File(g.gameDir));   // started this run and the code is still not new (stopped, failed): nothing starts it again by itself
                        GameGrid.state(st, GroupsHome.playNow(Tx.s(stopped ? R.string.state_tap : R.string.state_after_game)), stopped ? R.color.bn_accent : R.color.bn_leaf, GameGrid.ST_SOFT | GameGrid.ST_UPDATE);
                        // a tap runs Prepare again either way (it asks first): the chip may wait for a game or a job that is stuck, and a chip that does nothing when tapped is the report this answers
                        st.setOnClickListener(v -> { if (!a.needAccess(new File(g.gameDir))) Ondevice.prepare(a, new File(g.gameDir), true); });
                    }
                    return;
                }
                // A pack whose code other tools made shows no chip: it usually runs; the game page offers Prepare again
            });
            a.runOnUiThread(() -> {
                if (--checks != 0) return;
                for (Runnable r : afterChecks) r.run();
                afterChecks.clear();
            });
        }, "nx-pack-check").start();
    }
}
