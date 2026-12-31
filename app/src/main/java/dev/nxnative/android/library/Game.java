package dev.nxnative.android.library;

import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.settings.GameOrder;
import dev.nxnative.android.settings.Prefs;

import android.content.Context;
import android.content.SharedPreferences;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * A game the user added: its folder and its pack folder, as /storage paths, and when it was last started. Remembered in the app's preferences, one entry per
 * game (GameList: an add through {@link #put} replaces the game's entry, also when it is another version; {@link #collapse} merges those an older app version left).
 */
public final class Game implements GameList.View {
    public final String titleId, name, gameDir, packDir;
    public final long used;   // when Play last started it (ms), 0: never

    public Game(String titleId, String name, String gameDir, String packDir) { this(titleId, name, gameDir, packDir, 0); }

    public Game(String titleId, String name, String gameDir, String packDir, long used) {
        this.titleId = titleId;
        this.name = name;
        this.gameDir = gameDir;
        this.packDir = packDir;
        this.used = used;
    }

    @Override public String titleId() { return titleId; }

    /** Keep the same owner through the picker, confirmation and background work, including release of the busy flag. */
    private String saveId;
    public synchronized String saveId() {
        return saveId == null ? currentSaveId() : saveId;
    }

    /** A pack can change while the sheet is open. Never switch owners under an existing selection. */
    synchronized String currentSaveId() {
        String id = Pack.saveId(new File(gameDir), new File(packDir), titleId);
        if (saveId == null) saveId = id;
        return saveId != null && saveId.equals(id) ? id : null;
    }

    /** True when the card has no real name: its title ID, or the SDK's default program name */
    public boolean unnamed() { return name.isEmpty() || name.equalsIgnoreCase(titleId) || name.equals("Application"); }

    /** The game's place in Home's order (GameOrder): its title ID and pack, never its position in the list */
    public String orderId() { return GameOrder.id(titleId, packDir); }
    @Override public String gameDir() { return gameDir; }
    @Override public long used() { return used; }

    JSONObject toJson() throws JSONException {
        JSONObject o = new JSONObject().put("title_id", titleId).put("name", name).put("game", gameDir).put("pack", packDir);
        if (used > 0) o.put("used", used);
        return o;
    }

    static Game fromJson(JSONObject o) throws JSONException {
        return new Game(o.getString("title_id"), o.getString("name"), o.getString("game"), o.getString("pack"), o.optLong("used", 0));
    }

    private static SharedPreferences prefs(Context c) { return Prefs.open(c, "games"); }

    public static List<Game> load(Context c) {
        List<Game> out = new ArrayList<>();
        synchronized (Game.class) {
            try {
                JSONArray a = new JSONArray(prefs(c).getString("list", "[]"));
                for (int i = 0; i < a.length(); i++) out.add(fromJson(a.getJSONObject(i)));
            } catch (JSONException e) {
                // a damaged list starts empty
            }
        }
        return out;
    }

    public static void save(Context c, List<Game> games) {
        JSONArray a = new JSONArray();
        String names = Prefs.gameNames(c);
        try {
            for (Game g : games) {
                String n = GameNames.apply(names, g.orderId(), g.name);   // a game added again with its own name keeps the player's name (Rename game)
                a.put((n.equals(g.name) ? g : new Game(g.titleId, n, g.gameDir, g.packDir, g.used)).toJson());
            }
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
        synchronized (Game.class) {
            prefs(c).edit().putString("list", a.toString()).commit();
        }
    }

    /** Renames the game (wanted from GameNames.clean); an empty name, or the game's own, gives its own name back. Every entry of the same title and pack changes */
    public static void rename(Context c, Game g, String wanted) {
        synchronized (Game.class) {
            String data = Prefs.gameNames(c), id = g.orderId(), own = GameNames.original(data, id, g.name), w = GameNames.clean(wanted);
            if (w.isEmpty() || w.equals(own)) { data = GameNames.remove(data, id); w = own; }
            else data = GameNames.put(data, id, own, w);
            Prefs.gameNames(c, data);
            List<Game> list = load(c);
            for (int i = 0; i < list.size(); i++) {
                Game x = list.get(i);
                if (x.orderId().equals(id)) list.set(i, new Game(x.titleId, w, x.gameDir, x.packDir, x.used));
            }
            save(c, list);
        }
    }

    /**
     * The name a game's own files give it (GameMeta), for a game without a profile in this APK: its card takes it, also one added before the app could read it,
     * and an update's new name; the player's own name stays. True when a card changed
     */
    public static boolean ownName(Context c, Game g, String title) {
        String own = GameNames.line(title);
        if (own.isEmpty() || Profile.curated(g.titleId) != null) return false;
        Profile.retitle(g.titleId, own);
        synchronized (Game.class) {
            String data = Prefs.gameNames(c), id = g.orderId(), next = GameNames.own(data, id, own);
            if (!next.equals(data)) Prefs.gameNames(c, next);
            List<Game> list = load(c);
            boolean changed = false;
            for (int i = 0; i < list.size(); i++) {
                Game x = list.get(i);
                if (!x.orderId().equals(id) || !x.gameDir.equals(g.gameDir) || x.name.equals(own) || GameNames.renamed(next, id, x.name)) continue;
                list.set(i, new Game(x.titleId, own, x.gameDir, x.packDir, x.used));
                changed = true;
            }
            if (changed) save(c, list);
            return changed;
        }
    }

    /** True when the game carries a name the player gave it */
    public static boolean renamed(Context c, Game g) { return GameNames.renamed(Prefs.gameNames(c), g.orderId(), g.name); }

    // ---- One entry per game ----

    private static final Map<String, String> keys = new HashMap<>();

    /** BuildCheck.gameKey of an entry's dump, cached by its path, size and time (a .nup's TOC and main header are read once) */
    public static String key(String gameDir, String titleId) {
        File f = new File(gameDir);
        String imported = Profile.dumpKey(f, titleId);
        if (imported != null) return titleId + ":" + imported;
        String id = GameList.canon(gameDir) + "|" + titleId + "|" + f.length() + "|" + f.lastModified();
        synchronized (keys) {
            if (keys.containsKey(id)) return keys.get(id);
        }
        String k = BuildCheck.gameKey(f, titleId);
        synchronized (keys) { keys.put(id, k); }
        return k;
    }

    public static String key(Game g) { return key(g.gameDir, g.titleId); }

    /**
     * The game into the list, one card per title (GameList): it replaces the entries of the same file and of the same title (the latest used time is kept), whatever
     * version they are, and those in replace, which the user chose to replace. Only an entry that would be the better card stays (GameList.winner: one that is ready
     * to play while g is not, or a newer version that is ready): then g gets no card, and a newer g is remembered as the update that waits ({@link #newer}).
     * Returns g as it would be listed, so it can still be started. Reads the dumps' build keys: call it off the main thread when it can be.
     */
    public static Game put(Context c, Game g, List<String> replace) {
        String k = key(g);
        for (Game x : load(c)) if (x.titleId.equalsIgnoreCase(g.titleId)) key(x);   // read outside the lock: inside it the keys come from the cache
        synchronized (Game.class) {
            List<Game> list = load(c), mine = new ArrayList<>(), out = new ArrayList<>();
            long used = g.used;
            int at = -1;
            for (Game x : list) {
                boolean chosen = replace != null && replace.contains(x.gameDir);
                // Home adds finished jobs here. Compare every path, but never open unrelated builds under the list lock.
                boolean drop = chosen || GameList.same(x, x.titleId.equalsIgnoreCase(g.titleId) ? key(x) : null, g, k);
                // Replacing another dump must not orphan an app-owned archive.
                if (drop && !x.gameDir.equals(g.gameDir) && x.nxOnly(c)) drop = false;
                if (!drop) { out.add(x); continue; }
                if (at < 0) at = out.size();   // the card keeps its place
                used = Math.max(used, x.used);
                if (!chosen && !GameList.samePath(x.gameDir, g.gameDir) && !java.util.Objects.equals(key(x), k)) mine.add(x);   // another version of it
            }
            Game n = new Game(g.titleId, Profile.shownName(g.titleId, g.name), g.gameDir, g.packDir, used);
            mine.add(n);
            Game best = mine.size() == 1 ? n : GameList.winner(mine, Game::key, Game::ready);
            newer(c, g.titleId, GameList.newer(mine, best, Game::key), best);
            if (best != n) {
                Logs.i("nxnative", "Home: " + g.gameDir + " gets no card of its own: " + best.gameDir + " is the game's card");
                return n;
            }
            if (Profile.curated(g.titleId) == null) Prefs.gameNames(c, GameNames.own(Prefs.gameNames(c), n.orderId(), n.name));
            for (Game x : list) if (!out.contains(x)) carry(c, x, n);
            if (at < 0) out.add(n);
            else out.add(at, n);
            save(c, out);
            return n;
        }
    }

    /** What the player gave the card (its name, its picture: both kept by title and pack) goes with the game to the version that takes the card */
    private static void carry(Context c, Game from, Game to) {
        if (from.orderId().equals(to.orderId())) return;
        String data = Prefs.gameNames(c);
        String[] own = GameNames.parse(data).get(from.orderId());
        if (own != null && !GameNames.parse(data).containsKey(to.orderId())) Prefs.gameNames(c, GameNames.put(data, to.orderId(), to.name, own[1]));
        Covers.carry(c, from, to);
    }

    /** A newer copy of a listed game that is not prepared yet: the card keeps playing its version, and the game's page offers to prepare this one. null: none, or gone */
    public static File newer(Context c, String titleId) {
        String p = prefs(c).getString("newer_" + titleId, null);
        return p != null && new File(p).exists() ? new File(p) : null;
    }

    /** Remembers the waiting update found (GameList.newer); with none, forgets a remembered one that the card now is, or is as new as */
    private static void newer(Context c, String titleId, Game found, Game card) {
        File old = newer(c, titleId);
        if (found == null && old != null && GameList.version(key(old.getPath(), titleId)) > GameList.version(key(card))) return;   // still newer than the card
        SharedPreferences.Editor e = prefs(c).edit();
        if (found == null) e.remove("newer_" + titleId); else e.putString("newer_" + titleId, found.gameDir);
        e.commit();
    }

    public boolean nxOnly(Context c) {
        return NxPlayback.only(c, titleId, new File(gameDir));
    }

    public static Game put(Context c, Game g) { return put(c, g, null); }

    /** The entry was just started: it is the one played last (the entry kept when duplicates are merged) */
    public static void touch(Context c, Game g) {
        synchronized (Game.class) {
            List<Game> list = load(c);
            for (int i = 0; i < list.size(); i++) {
                Game x = list.get(i);
                if (!x.titleId.equals(g.titleId) || !x.gameDir.equals(g.gameDir) || !x.packDir.equals(g.packDir)) continue;
                list.set(i, new Game(x.titleId, x.name, x.gameDir, x.packDir, System.currentTimeMillis()));
                save(c, list);
                return;
            }
        }
    }

    /** The game as the list has it now (this one when it is not listed): a preparation gives it a new pack while a page or a card still holds the old one */
    public Game listed(Context c) {
        for (Game x : load(c)) if (x.titleId.equals(titleId) && GameList.samePath(x.gameDir, gameDir)) return x;
        return this;
    }

    /**
     * Merges the list's duplicates (GameList.collapse with the build keys and {@link #ready}); true when it changed the list. Reads the dumps and packs: off the
     * main thread. Saves only when nothing changed the list while it read (else the next call merges).
     */
    public static boolean collapse(Context c) {
        List<Game> before = load(c);
        List<Game> after;
        try {
            after = GameList.collapse(before, Game::key, Game::ready);
        } catch (OutOfMemoryError e) {   // never the app's end: the list stays as it is, the next start tries again (Forgejo #214)
            android.util.Log.w("nxnative", "Home: duplicate merge skipped, out of memory: " + e.getMessage());
            return false;
        }
        List<Game> kept = new ArrayList<>();
        for (Game x : before) if (after.contains(x) || x.nxOnly(c)) kept.add(x);   // an app-owned archive is never orphaned
        if (kept.size() == before.size()) return false;
        synchronized (Game.class) {
            List<Game> now = load(c);
            if (!sameList(now, before)) return false;
            for (Game x : after) for (Game y : before) if (!kept.contains(y) && y.titleId.equalsIgnoreCase(x.titleId)) carry(c, y, x);
            save(c, kept);
            for (Game x : after) {
                List<Game> same = new ArrayList<>();
                for (Game y : before) if (y == x || !kept.contains(y) && y.titleId.equalsIgnoreCase(x.titleId)) same.add(y);
                if (same.size() > 1) newer(c, x.titleId, GameList.newer(same, x, Game::key), x);
            }
        }
        for (Game g : before)
            if (!kept.contains(g)) Logs.i("nxnative", "Home: duplicate entry merged: " + g.titleId + " " + g.gameDir + " (pack " + g.packDir + "); nothing deleted");
        return true;
    }

    /** A shortcut can change last played without adding a card, even during a duplicate merge. */
    public static boolean sameList(List<Game> a, List<Game> b) {
        if (a.size() != b.size()) return false;
        for (int i = 0; i < a.size(); i++) {
            Game x = a.get(i), y = b.get(i);
            if (x.used != y.used || !x.gameDir.equals(y.gameDir) || !x.packDir.equals(y.packDir) || !x.titleId.equals(y.titleId)) return false;
        }
        return true;
    }

    /** Whether the entry would start as it is (pack of this title, finished, of the dump's build, with a shader library the host plays): the entry a merge keeps */
    public static boolean ready(Game g) {
        try {
            Pack p = Pack.read(new File(g.packDir));
            if (!p.titleId.equalsIgnoreCase(g.titleId) || p.unfinishedModule() != null) return false;
            if (!BuildCheck.build(p, new File(g.gameDir)).ok()) return false;
            File pd = new File(g.packDir);
            return Pack.libraryProblem(pd, g.titleId) == null || Pack.playableLibrary(pd, g.titleId) != null
                    || Pack.shadersOnDemand(pd, g.titleId, null);   // (no context here for the player's lines: a layer switched off by them is not seen; only the merge's preference)
        } catch (IOException | RuntimeException | OutOfMemoryError e) {
            return false;
        }
    }
}
