package dev.nxnative.android;

import android.app.Application;
import android.content.Context;
import android.util.AtomicFile;
import dev.nxnative.android.base.App;
import dev.nxnative.android.formats.*;
import dev.nxnative.android.library.*;
import dev.nxnative.android.settings.*;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import org.json.*;
import static dev.nxnative.android.NxPlayback.*;
import static dev.nxnative.android.NxPlayback.Conversion.*;
import static dev.nxnative.android.library.GameListProbe.*;
import static dev.nxnative.android.library.SaveStore.sha256;

/** Synthetic source and verified converter output. Publish and recover through the real card and files. */
public class PlaybackProbe {
    static final Application c = new Application() { public File getExternalFilesDir(String type) { return new File("external").getAbsoluteFile(); } };
    static final String title = "0100000000CB0000";
    static final File root = AppStorage.root(c), pack = new File("pack"), work = new File("work");
    static final File own = new File(CopyPlan.games(root), "title.nup"), outside = new File("other/game.nup");
    static final File nx = new File(work, "game.nx"), rebuilt = new File(work, "game.nup");
    static final File picked = PickedPath.standIn(root, "0123456789abcdef", "external.nup");
    static Game g;
    static byte[] original, restored;
    static String digest;
    static int left = -1;
    static String stop;
    static final List<String> changes = new ArrayList<>();

    static class Killed extends Error {}
    public static void step(String op) {
        changes.add(op);
        if (op.equals(stop) || --left == 0) throw new Killed();
    }

    public static JSONObject checkConverted(Game game, File file) throws IOException {
        assert Files.readString(file.toPath()).equals("archive");
        return new JSONObject().put("enabled", true).put("identity", sha256(file)).put("version", "0")
                .put("builds", String.join("\n", buildRows(Pack.read(pack))));
    }

    public static String standaloneChecks(Context context, Game game) { return "verified"; }

    interface Action { void run() throws IOException; }
    static void refuse(Action run) throws IOException {
        try { run.run(); throw new AssertionError("accepted unsafe publication"); }
        catch (IOException expected) {}
    }

    static void select(File file) {
        g = new Game(title, "Test", file.getPath(), pack.getPath());
        Game.save(c, List.of(g));
    }

    static void clear(File dir) throws IOException {
        dir.mkdirs();
        for (File f : dir.listFiles()) Files.delete(f.toPath());
    }

    static void stage() throws IOException {
        Files.writeString(nx.toPath(), "archive");
        Files.writeString(index(nx).toPath(), "manifest");
    }

    static void reset(File game) throws IOException {
        clear(work);
        clear(archives(c));
        clear(new File(c.getFilesDir(), "nx-playback"));
        select(game);
        if (!game.equals(picked)) Files.write(game.toPath(), original);
        stage();
    }

    static void convert(Conversion mode, String name) throws IOException {
        publish(c, g, mode, work, digest, name);
    }

    static void stopAt(String op, Action action) throws IOException {
        stop = op;
        try { action.run(); throw new AssertionError("no interruption at " + op); }
        catch (Killed expected) {} finally { stop = null; }
    }

    static void interruptions(boolean restore) throws Exception {
        for (int n = 1; n < 20; n++) {
            reset(own);
            if (restore) {
                convert(REPLACE, "");
                Files.write(rebuilt.toPath(), restored);
            }
            String name = restore ? currentArchive(c, g, RESTORE).getName() : "";
            changes.clear();
            left = n;
            boolean done = false;
            try { convert(restore ? RESTORE : REPLACE, name); done = true; }
            catch (Killed expected) {} finally { left = -1; }
            clear(work);
            if (source(c, g) == Source.ORIGINAL) {
                assert own.exists() : changes + " restore=" + restore + " " + Arrays.toString(archives(c).list()) + " " + Arrays.toString(new File("nx-playback").list());
                assert Arrays.equals(Files.readAllBytes(own.toPath()), restore ? restored : original) : changes;
            } else {
                File kept = currentArchive(c, g, RESTORE);
                assert Files.readString(kept.toPath()).equals("archive");
                assert Files.readString(index(kept).toPath()).equals("manifest");
                if (restore) {
                    if (!own.exists()) Files.write(rebuilt.toPath(), restored);
                    convert(RESTORE, name);
                    assert Arrays.equals(Files.readAllBytes(own.toPath()), restored) && !kept.exists();
                }
            }
            if (done) return;
        }
        throw new AssertionError("never finished");
    }

    static File external(File game) throws IOException {
        reset(game);
        convert(EXTERNAL, "");
        return currentArchive(c, g, KEEP);
    }

    static void reuse(File game, Conversion mode) throws IOException {
        File kept = external(game);
        stopAt("move", () -> convert(mode, kept.getName())); // force archive and index, then move the index
        assert game.isFile() && kept.isFile() && !only(c, title, game);
        assert Files.readString(index(kept).toPath()).equals("manifest");
        Files.writeString(index(kept).toPath(), "older");
        Files.writeString(index(nx).toPath(), "manifest");
        convert(mode, kept.getName());
        assert only(c, title, game) && Files.readString(index(kept).toPath()).equals("manifest");
        assert game.isFile() == (mode == VERIFY_EXTERNAL);
        if (mode == KEEP) {
            Files.write(game.toPath(), restored);
            refuse(() -> convert(RESTORE, kept.getName()));
            assert kept.isFile();
            Files.write(game.toPath(), original);
            convert(RESTORE, kept.getName());
        } else {
            refuse(() -> convert(RESTORE, kept.getName()));
            convert(USE_ORIGINAL, kept.getName());
        }
        assert !kept.exists() && !index(kept).exists() && sha256(game).equals(digest);
    }

    static void safeguards() throws IOException {
        reset(own);
        Path link = Files.createSymbolicLink(own.toPath().resolveSibling("link.nup"), outside.toPath().toAbsolutePath());
        assert !ownCopy(root, outside) && !ownCopy(root, link.toFile());
        Action replace = () -> convert(REPLACE, "");
        Files.delete(index(nx).toPath());
        refuse(replace);
        Files.createSymbolicLink(index(nx).toPath(), outside.toPath().toAbsolutePath());
        refuse(replace);
        Files.delete(index(nx).toPath());
        stage();
        refuse(() -> publish(c, g, REPLACE, work, "other", ""));
        preparing = game -> true;
        refuse(replace);
        preparing = game -> false;
        AtomicFile.refuse = true;
        refuse(replace);
        assert own.isFile() && source(c, g) == Source.ORIGINAL && archives(c).list().length == 0;
        AtomicFile.refuse = false;
        stage();
        changes.clear();
        replace.run();
        assert changes.indexOf("force") >= 0 && changes.indexOf("force") < changes.indexOf("move");
        assert changes.lastIndexOf("force") > changes.lastIndexOf("move") && changes.lastIndexOf("force") < changes.indexOf("delete");
        File kept = currentArchive(c, g, RESTORE);
        assert !own.exists() && index(kept).equals(records(c, own)) && records(c, outside) == null;
        Action restore = () -> convert(RESTORE, kept.getName());
        refuse(restore);
        Files.write(rebuilt.toPath(), restored);
        Files.writeString(index(kept).toPath(), "corrupt");
        refuse(restore);
        Files.writeString(index(kept).toPath(), "manifest");
        Files.writeString(own.toPath(), "new");
        refuse(restore);
        assert Files.readString(own.toPath()).equals("new") && only(c, title, own);
        Files.delete(own.toPath());
        assert restoreBytes(c, g) == original.length;
        AtomicFile.refuse = true;
        refuse(restore);
        assert !own.exists() && rebuilt.isFile() && kept.isFile();
        AtomicFile.refuse = false;
        restore.run();
        assert !kept.exists() && !index(kept).exists() && records(c, own) == null;
        assert Arrays.equals(Files.readAllBytes(own.toPath()), restored) && sha256(outside).equals(digest);
    }

    static void inputs(File pair) throws Exception {
        select(own);
        Profile.registry = new File("registry");
        Profile.register(own, title, "Game", 0, Map.of("main", id(1), "rtld", id(2), "sdk", id(3)));
        pack(pack, title, "0", "main=" + id(1), "sdk=" + id(3));
        String[] rows = {"main=" + id(1), "rtld=" + id(2), "sdk=" + id(3)};
        for (String row : rows)
            Files.writeString(new File(pack, "pack.tsv").toPath(), "source_build\t" + row + "\n", StandardOpenOption.APPEND);
        Pack p = Pack.read(pack);
        assert Arrays.equals(buildRows(p), rows);
        p.sourceBuilds.put("main", id(4));
        refuse(() -> buildRows(p));
        p.sourceBuilds.remove("main");
        refuse(() -> buildRows(p));
        p.romfsProgram.put(1, "other");
        refuse(() -> buildRows(p));
        assert canConvert(c, g) && standsAlone(own);
        assert !canConvert(c, new Game(title, "Game", "other.nsp", pack.getPath()));
        assert !canConvert(c, new Game("other", "Game", own.getPath(), pack.getPath()));
        assert !canConvert(c, new Game(title, "Game", pair.getPath(), pack.getPath()));
        assert !standsAlone(pair) && !standsAlone(new File("missing.nup")) && !standsAlone(new File("addon.nup"));
        var stamp = NxPlayback.class.getDeclaredMethod("adviceStamp", File.class, Pack.class);
        stamp.setAccessible(true);
        Object before = stamp.invoke(null, own, p);
        Files.writeString(own.toPath().resolveSibling("unrelated.txt"), "unrelated");
        assert before.equals(stamp.invoke(null, own, p));
        Files.write(own.toPath(), restored);
        assert !before.equals(stamp.invoke(null, own, p));
        Files.write(own.toPath(), original);
        assert !before.equals(stamp.invoke(null, own, pack(new File("other-pack"), title, "1", "main=" + id(1))));
        Path update = own.toPath().resolveSibling("update.nup");
        Files.copy(Path.of("patch.nup"), update);
        assert !standsAlone(own) && !standsAlone(update.toFile());
        assert !before.equals(stamp.invoke(null, own, p));
        Files.delete(update);
        Prefs.open(c, "picked").edit().putString("0123456789abcdef", "content://test/document").commit();
        Nup.opener = new Nup.Opener() {
            public boolean owns(File file) { return picked.equals(file); }
            public Nup.Source open(File file) throws IOException { return Nup.source(own); }
        };
        select(picked);
        assert canConvert(c, g);
        c.resolver.files.put("content://test/document", original);
        try (var descriptor = conversionInput(c, g)) { assert descriptor != null; }
        Object document = stamp.invoke(null, picked, p);
        write(new File(picked.getParentFile(), "ignored.nup"), original);
        assert document.equals(stamp.invoke(null, picked, p));
    }

    public static void main(String[] args) throws Exception {
        App.context = c;
        busy = (context, games, back) -> null;
        preparing = game -> false;
        original = Files.readAllBytes(Path.of("original.nup"));
        restored = Files.readAllBytes(Path.of("restored.nup"));
        write(own, original);
        write(outside, original);
        digest = sha256(own);
        inputs(new File(args[0]));
        interruptions(false);
        interruptions(true);
        reuse(own, KEEP);
        reuse(outside, VERIFY_EXTERNAL);
        safeguards();
        reset(picked);
        stopAt("finishWrite", () -> convert(EXTERNAL, ""));
        clear(work);
        assert source(c, g) == Source.ORIGINAL;
        File kept = external(picked);
        convert(VERIFY_EXTERNAL, kept.getName());
        assert only(c, title, picked);
        stopAt("delete", () -> convert(USE_ORIGINAL, kept.getName()));
        assert source(c, g) == Source.ORIGINAL;
    }
}
