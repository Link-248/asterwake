package dev.nxnative.android.library;

import dev.nxnative.android.formats.Npdm;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;

import android.content.Context;

import java.io.File;
import java.io.IOException;
import java.util.HashMap;
import java.util.Map;

/**
 * A game's edition: a dump that also holds program 1 (a Switch 2 Edition: Super Mario Bros. Wonder's 040015100B514001 beside 010015100B514000, at
 * updates/&lt;v&gt;/program/1/ in the console's layout, DumpLayout.programDir) plays either program from one card. The card keeps the application's title ID; the
 * switch (per application, the game page; asked once at the first Play, MainActivity.launch) picks program 1, which has its own profile
 * when this APK has one, and its own pack (pack_android.py --program 1: made on a computer for a profile, on the phone without one, Ondevice.prepareProgram), while the save stays the application's, as on the console (GameActivity save_id). Program 1 is
 * offered whenever the dump has it: with a profile, or without one (Profile.canGenerate). A paired .nup uses the same choice after Nup verifies both program IDs.
 * A dump whose game this APK does not run but whose program 1 it does gets a card of program 1 itself
 * (Pack.playableIdOf), which has no switch either: there is nothing to switch to.
 */
public final class Edition {
    private Edition() {}

    private static final Map<String, String> cache = new HashMap<>();   // program 1's main.npdm path and identity → its title ID ("" when unreadable)

    /** Whether program 1 is a Switch 2 Edition of the application (a Switch 2 program beside a Switch game), not the second program of a collection (Programs) */
    public static boolean isEdition(String program1, String application) { return program1.startsWith("04") && (application == null || !application.startsWith("04")); }

    /** The title ID of a dump's Switch 2 Edition, its program 1 (upper case, from its main.npdm), null when the dump has none */
    public static String program1(File game) {
        if (Nup.isNup(game)) {
            try { String p1 = DumpLayout.programId(game, 1); return p1 != null && isEdition(p1, Pack.titleIdOf(game)) ? p1 : null; }
            catch (IOException e) { return null; }   // Prepare reports the file error
        }
        File d = DumpLayout.programDir(game, 1);
        if (d == null) return null;
        File npdm = new File(d, "exefs/main.npdm");
        String key = npdm.getAbsolutePath() + ":" + npdm.length() + ":" + npdm.lastModified();
        synchronized (cache) { if (cache.containsKey(key)) { String v = cache.get(key); return v.isEmpty() ? null : v; } }
        String id = "";
        try { id = Npdm.programId(npdm); if (!id.startsWith("04") || !isEdition(id, Pack.titleIdOf(game))) id = ""; } catch (IOException e) { /* unreadable: no edition offered (Play reports the dump's problem) */ }
        synchronized (cache) { cache.put(key, id); }
        return id.isEmpty() ? null : id;
    }

    /**
     * Whether the card can switch: it is the game's own card (program 0) and its dump has program 1, which this APK runs with its profile or, without one, on the
     * generic host (Profile.canGenerate: registered when the phone prepares it, DumpLayout.find with program 1)
     */
    public static boolean offered(Game g) {
        String p1 = program1(new File(g.gameDir));
        return p1 != null && (Profile.of(p1) != null || Profile.canGenerate(p1)) && !p1.equals(g.titleId);
    }

    /** Whether the card is program 1 itself (Pack.playableIdOf: the APK runs the Edition and not the game) */
    static boolean isProgram1(Game g) { return g.titleId.equals(program1(new File(g.gameDir))); }

    /**
     * Program 1's control folder when the card's switch is on and the dump has one (program 1's icon, version and publisher on the Home tile and the game page,
     * GameMeta.loadControl), else null: the card shows the game's own
     */
    public static File control(Context c, Game g) {
        if (Nup.extOf(g.gameDir) != null) return null;   // only folders can supply a separate control directory
        if (!isProgram1(g) && (!on(c, g.titleId) || !offered(g))) return null;
        File d = DumpLayout.programDir(new File(g.gameDir), 1), ctl = d == null ? null : new File(d, "control");
        return ctl != null && new File(ctl, "control.nacp").isFile() ? ctl : null;
    }

    /** The switch's state for an application: true = program 1 */
    public static boolean on(Context c, String appId) { return Prefs.of(c).getBoolean(Prefs.gameKey("edition_program1", appId), false); }

    /** A choice of the switch (the first Play's question, the game page's switch): it is then the player's, and Play no longer asks (chosen). From here on the page has the
     *  settings of the version it starts (settings), so what the Switch game has is its own */
    public static void set(Context c, String appId, boolean program1) { Setting.carried(c, appId); Prefs.of(c).edit().putBoolean(Prefs.gameKey("edition_program1", appId), program1).apply(); }

    /**
     * Whether the player chose the switch's state for an application: set wrote it (the first Play's question, or the game page's switch, also before Play asked),
     * so the stored state is the choice and no other key is needed. Until then Play asks which program it starts (MainActivity.launch)
     */
    public static boolean chosen(Context c, String appId) { return Prefs.of(c).contains(Prefs.gameKey("edition_program1", appId)); }

    /**
     * The game Play starts for a card: the card itself, or with the switch on, program 1 of its dump as a game of its own (its title ID and name, the same dump
     * folder, its pack: the app's packs/&lt;program 1 ID&gt;, else &lt;program 1 ID&gt;-work/android-pack beside the dump folder, as pack_android.py writes it, else the
     * one the phone's own prepare writes for the generic host, packs/&lt;program 1 ID&gt;-&lt;build&gt; (AppStorage.pack with the dump's registered build; not the wider
     * Folders.packFor, whose Pack.find takes any pack inside the dump folder, program 0's too), null when the switch is on but program 1 has no pack yet
     */
    public static Game forPlay(Context c, Game g) {
        if (!on(c, g.titleId) || !offered(g)) return g;
        String p1 = program1(new File(g.gameDir));
        Setting.carry(c, g.titleId, p1);
        File game = new File(g.gameDir).getAbsoluteFile();
        File pack = AppStorage.programPack(c, game, p1);
        return pack == null ? null : new Game(p1, name(g), g.gameDir, pack.getPath());
    }

    /** The game whose settings a card's page shows and changes: what Play starts, also before the Edition has a pack, so the page and the in-game panel have the same ones */
    public static Game settings(Context c, Game card) {
        Game g = forPlay(c, card);
        if (g != null) return g;
        String p1 = program1(new File(card.gameDir));
        return new Game(p1, name(card), card.gameDir, AppStorage.pack(c, new File(card.gameDir).getAbsoluteFile(), p1).getPath());
    }

    /**
     * Whether a preparation of the whole file makes its Switch 2 Edition: the version a file with both plays unless the player chose the Switch one. The first one makes that
     * choice, so Play has nothing to ask; later the Switch version's pack goes on being prepared where the player has one. Reads the file: off the main thread
     */
    public static boolean preparesFirst(Context c, File game) {
        if (!wouldPrepareFirst(c, game)) return false;
        try { String app = Pack.titleIdOf(game); if (!chosen(c, app)) set(c, app, true); } catch (IOException e) { return false; }
        return true;
    }

    /** preparesFirst for a look at the game (Home): it makes no choice, so Play still asks */
    public static boolean wouldPrepareFirst(Context c, File game) {
        String p1 = program1(game);
        if (p1 == null || Profile.curated(p1) != null || !Profile.canGenerate(p1)) return false;
        String app;
        try { app = Pack.titleIdOf(game); } catch (IOException e) { return false; }   // DumpCheck says what is wrong
        if (!app.equals(playable(game))) return false;
        return !chosen(c, app) || on(c, app) && Folders.packFor(c, game, app) == null;
    }

    private static String playable(File game) { try { return Pack.playableIdOf(game); } catch (IOException e) { return null; } }

    /** Whether a pack is of the file's Switch 2 Edition */
    public static boolean isPack(File game, File pack) {
        try { return pack != null && Pack.read(pack).titleId.equals(program1(game)); } catch (IOException e) { return false; }
    }

    /** The game whose state the card shows: what Play starts (forPlay), the card's own while the Edition has no pack */
    public static Game shown(Context c, Game g) { Game e = forPlay(c, g); return e == null ? g : e; }

    /** Home shows both programs' time on their shared card. Keep each program's counter intact.
     * The card check already resolved a selected edition. After switching back, verify the file still has it. */
    public static long extraPlayedMs(Context c, Game card, Game shown) {
        if (card.titleId.startsWith("04") || !chosen(c, card.titleId)) return 0;
        String id = shown.titleId.equals(card.titleId) ? program1(new File(card.gameDir)) : shown.titleId;
        return id == null ? 0 : Prefs.playedMs(c, id);
    }

    /** Program 1's name on the card: the game's with the edition */
    public static String name(Game g) { return Nup.plain(g.name) + " - Nintendo Switch 2 Edition"; }
}
