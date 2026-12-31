package dev.nxnative.android.library;

import dev.nxnative.android.base.App;
import dev.nxnative.android.formats.Nacp;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.Ui;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.os.Handler;
import android.os.Looper;

import java.io.File;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Objects;
import java.util.function.Consumer;

/**
 * The icon, name, version and publisher of a game, for the game cards, from its own files (DumpLayout.details), in the phone's language where they hold several.
 * It's read in the background, once per file (until the file changes), and handed to the card on the main thread.
 */
public final class GameMeta {
    public final Bitmap icon;
    public final String title, version, publisher;

    private GameMeta(Bitmap icon, String title, String version, String publisher) { this.icon = Ui.whole(icon); this.title = title; this.version = version; this.publisher = publisher; }

    private static GameMeta of(Nacp.Control c) {
        if (c == null) return null;
        Bitmap icon = c.icon == null ? null : BitmapFactory.decodeByteArray(c.icon, 0, c.icon.length);
        return icon == null && c.title == null && c.version == null && c.publisher == null ? null : new GameMeta(icon, c.title, c.version, c.publisher);
    }

    /** For example "1.8.0 · Nintendo", with whatever parts it has; null if it has neither */
    public String line() {
        String s = (version != null ? version : "") + (version != null && publisher != null ? " · " : "") + (publisher != null ? publisher : "");
        return s.isEmpty() ? null : s;
    }

    private static final Map<String, GameMeta> cache = new LinkedHashMap<String, GameMeta>(16, 0.75f, true) {   // an icon is 256 KiB; a game past the limit is read again at each refresh of Home
        @Override protected boolean removeEldestEntry(Map.Entry<String, GameMeta> e) { return size() > 64; }
    };
    /** What each game's card got last, so that a card built anew shows it at once and does not flash */
    private static final Map<String, GameMeta> shown = new LinkedHashMap<String, GameMeta>(16, 0.75f, true) {
        @Override protected boolean removeEldestEntry(Map.Entry<String, GameMeta> e) { return size() > 64; }
    };
    private static final Handler main = new Handler(Looper.getMainLooper());

    /** Reads the game's details and passes them to done on the main thread. Does nothing for a dump without them, or one that can't be read */
    static void load(File dump, Consumer<GameMeta> done) { loadControl(dump, null, done); }

    /**
     * As load; control names the control folder to read instead of the dump's own (another program's, such as a Switch 2 Edition's program 1), null for the
     * dump's. A folder dump is read from its control data, a .nup from its meta block
     */
    public static void loadControl(File dump, File control, Consumer<GameMeta> done) { loadControl(dump, control, null, null, done); }

    /**
     * As loadControl; with a title ID in iconId or nameId, a game whose own data has no icon or no name gets that from the internet (NetIcons, fetched once and
     * kept): done then runs a second time, with it and the rest unchanged (or once, for a game without its own details).
     * Called on the main thread for a game asked for before, done runs at once with what it got then, and again only if that has changed since
     */
    public static void loadControl(File dump, File control, String iconId, String nameId, Consumer<GameMeta> done) {
        boolean nup = Nup.isNup(dump) || Nup.picked(dump);
        boolean local = nup || control != null || dump.isDirectory();
        if (!local && iconId == null && nameId == null) return;
        String key = dump + "|" + control + "|" + iconId + "|" + nameId + "|" + Nacp.phoneLanguage() + "|" + Setting.ONLINE_DETAILS.get(App.context);
        GameMeta known;
        synchronized (shown) { known = shown.get(key); }
        boolean again = known != null && Looper.myLooper() == Looper.getMainLooper();
        if (again) done.accept(known);
        new Thread(() -> {
            GameMeta m = !local ? null : control == null ? read(dump) : readFolder(control);
            if (m != null && !again) main.post(() -> done.accept(m));
            boolean online = Setting.ONLINE_DETAILS.get(App.context) && (dump.exists() || Nup.picked(dump) || Nup.records(dump) != null);   // a game on a card that is out may well have its own
            String name = nameId == null || m != null && m.title != null ? null : NetIcons.name(App.context, nameId, online);
            Bitmap icon = iconId == null || m != null && m.icon != null ? null : NetIcons.get(App.context, iconId, online);
            GameMeta all = name == null && icon == null ? m : new GameMeta(icon != null || m == null ? icon : m.icon, name != null || m == null ? name : m.title,
                    m != null ? m.version : null, m != null ? m.publisher : null);
            if (all == null) return;
            synchronized (shown) { shown.put(key, all); }
            if (!all.same(again ? known : m)) main.post(() -> done.accept(all));
        }, "nx-game-meta").start();
    }

    private boolean same(GameMeta o) {
        return o != null && Objects.equals(title, o.title) && Objects.equals(version, o.version) && Objects.equals(publisher, o.publisher)
                && (icon == o.icon || icon != null && o.icon != null && icon.sameAs(o.icon));
    }

    private static GameMeta readFolder(File control) {
        File nacp = new File(control, "control.nacp");
        String key = nacp.getAbsolutePath() + ":" + nacp.length() + ":" + nacp.lastModified() + ":" + Nacp.phoneLanguage();
        synchronized (cache) { if (cache.containsKey(key)) return cache.get(key); }
        GameMeta g = of(Nacp.read(control, Nacp.phoneLanguage()));
        synchronized (cache) { cache.put(key, g); }
        return g;
    }

    private static GameMeta read(File dump) {
        try {
            String lang = Nacp.phoneLanguage(), key = DumpLayout.detailsKey(dump, lang);
            synchronized (cache) { if (cache.containsKey(key)) return cache.get(key); }
            GameMeta g = of(DumpLayout.details(dump, lang));
            synchronized (cache) { cache.put(key, g); }
            return g;
        } catch (java.io.IOException | RuntimeException e) {
            return null;
        }
    }
}
