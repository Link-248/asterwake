package dev.nxnative.android;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.CompanionFile;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.RomfsCheck;
import dev.nxnative.android.library.SaveStore;
import dev.nxnative.android.settings.Prefs;

import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.util.AtomicFile;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.TreeMap;
import java.util.UUID;
import java.util.concurrent.atomic.AtomicBoolean;
import org.json.JSONException;
import org.json.JSONObject;

/** Per-card RomFS source. Keep the original card and pack paths even when only the converted archive remains. */
public final class NxPlayback {
    private NxPlayback() {}

    private static final AtomicBoolean checking = new AtomicBoolean();

    static boolean beginCheck() { return checking.compareAndSet(false, true); }
    static void endCheck() { checking.set(false); }

    private static String cardKey(String title, File game) {
        return UUID.nameUUIDFromBytes((title + "\n" + GameList.canon(game.getPath())).getBytes(StandardCharsets.UTF_8)).toString();
    }

    private static AtomicFile settings(Context c, String title, File game) {
        return new AtomicFile(new File(c.getFilesDir(), "nx-playback/" + cardKey(title, game) + ".json"));
    }

    private static JSONObject read(Context c, String title, File game) throws IOException {
        JSONObject data = stored(c, title, game);
        // A crash before the first NX rename or after the final NX unlink
        // leaves the NUP authoritative. Never depend on a missing archive.
        if (data != null && data.has("local") && !local(c, data.optString("local")).exists()
                && (game.isFile() || Nup.picked(game))) return null;
        return data;
    }

    private static JSONObject stored(Context c, String title, File game) throws IOException {
        try {
            return new JSONObject(new String(settings(c, title, game).readFully(), StandardCharsets.UTF_8));
        } catch (FileNotFoundException e) {
            return null;
        } catch (JSONException e) {
            throw new IOException(Tx.s(R.string.nx_pick_again), e);
        }
    }

    private static void write(Context c, String title, File game, JSONObject next) throws IOException {
        AtomicFile file = settings(c, title, game);
        FileOutputStream out = file.startWrite();
        try {
            out.write(next.toString().getBytes(StandardCharsets.UTF_8));
            file.finishWrite(out);
        } catch (IOException e) {
            file.failWrite(out);
            throw e;
        }
    }

    public enum Source { ORIGINAL, NX, SAVED_NX }

    public static Source source(Context c, Game g) {
        try {
            JSONObject data = read(c, g.titleId, new File(g.gameDir));
            if (data == null) return Source.ORIGINAL;
            return data.optBoolean("enabled") ? Source.NX : Source.SAVED_NX;
        } catch (IOException e) {
            return Source.ORIGINAL;
        }
    }

    public static boolean checking() { return checking.get(); }

    public static synchronized void enable(Context c, Game g, boolean on) throws IOException {
        File game = new File(g.gameDir);
        JSONObject data = read(c, g.titleId, game);
        if (data == null || checking() || only(data)) return;
        try {
            write(c, g.titleId, game, data.put("enabled", on));
        } catch (JSONException e) {
            throw new IOException(Tx.s(R.string.nx_pick_again), e);
        }
    }

    /** Cheap invalidation for advice only. The NUP header includes the SHA-256 of its file index.
     * An adjacent update can change which package Play selects without changing the base file. */
    private static String adviceStamp(File game, Pack pack) throws IOException {
        StringBuilder stamp = new StringBuilder();
        try (Nup.Source input = Nup.source(game)) {
            byte[] header = new byte[128];
            input.read(0, header, 0, header.length);
            stamp.append(input.key).append(UUID.nameUUIDFromBytes(header));
        }
        stamp.append('|').append(pack.titleId).append('|').append(pack.version).append('|').append(pack.romfsRel)
                .append('|').append(pack.builds).append('|').append(pack.sourceBuilds);
        if (!Nup.picked(game)) {
            File[] others = game.getAbsoluteFile().getParentFile().listFiles(f -> !f.equals(game) && Nup.extOf(f.getName()) != null);
            if (others != null) {
                Arrays.sort(others);
                for (File other : others) stamp.append('|').append(other.getName()).append('|').append(other.length()).append('|').append(other.lastModified());
            }
        }
        return UUID.nameUUIDFromBytes(stamp.toString().getBytes(StandardCharsets.UTF_8)).toString();
    }

    /** Use the same version, companion and base selection as Play. Never use this hint to validate a launch. */
    public static long largestCompressed(Context c, Game g) {
        try {
            File game = new File(g.gameDir);
            Pack pack = Pack.read(new File(g.packDir));
            String key = cardKey(g.titleId, game);
            String stamp = adviceStamp(game, pack);
            android.content.SharedPreferences cache = Prefs.open(c, "nx-advice-v1");
            if (stamp.equals(cache.getString(key, null))) {
                long result = cache.getLong(key + ".bytes", -1);
                if (result >= 0) {
                    android.util.Log.d("asterwake-nx", "saved advice " + g.titleId);
                    return result;
                }
            }
            String path = pack.romfsPath(game);
            Nup.Ref ref = Nup.parse(path);
            if (ref == null || !"romfs".equals(ref.sub)) return -1;
            Nup nup = Nup.open(new File(ref.path));
            long result = nup.largestCompressedRomfs(nup.resolve(ref.selector));
            if (result >= 0) cache.edit().putString(key, stamp).putLong(key + ".bytes", result).apply();
            return result;
        } catch (IOException | SecurityException | IllegalArgumentException e) {
            return -1;
        }
    }

    private static boolean supports(Pack pack) {
        return pack.program == 0 && pack.romfsProgram.isEmpty();
    }

    public static boolean canConvert(Context c, Game g) {
        File file = new File(g.gameDir);
        if (!file.getName().endsWith(Nup.EXT) || !(PickedNup.is(c, file) || file.isFile() && file.canRead())) return false;
        try {
            Pack pack = Pack.read(new File(g.packDir));
            // The original's pack is single-program even when its NUP also holds the application's other programs.
            return g.titleId.equals(pack.titleId) && supports(pack) && Nup.open(file).of(Nup.PROGRAM).isEmpty()
                    && Nup.open(file).packages.stream().noneMatch(p -> p.found);   // the converter reads only the folders the records name
        } catch (IOException e) {
            return false;
        }
    }

    static ParcelFileDescriptor conversionInput(Context c, Game g) throws IOException {
        File file = new File(g.gameDir);
        return PickedNup.is(c, file) ? PickedNup.descriptor(c, file)
                : ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY);
    }

    static String[] buildRows(Pack pack) throws IOException {
        if (!supports(pack))
            throw new IOException(Tx.s(R.string.nx_single_program));
        Profile known = Profile.of(pack.titleId);
        // A generated scan includes source-only NSOs such as rtld. The rewritten
        // modules must match the pack exactly, and the archive must match *all* sources.
        Map<String, String> builds = new TreeMap<>(BuildCheck.builds(pack));
        if (pack.modules.length == 0 || !builds.keySet().equals(new java.util.HashSet<>(Arrays.asList(pack.modules))))
            throw new IOException(Tx.s(R.string.nx_build_ids));
        if (known != null && known.generated) {
            if (pack.generatedKey() == null) throw new IOException(Tx.s(R.string.nx_build_ids));
            builds.putAll(pack.sourceBuilds);
        }
        return builds.entrySet().stream().map(e -> e.getKey() + "=" + e.getValue()).toArray(String[]::new);
    }

    private static Map<String, byte[]> markers(File game, Pack pack) throws IOException {
        Map<String, byte[]> markers = new LinkedHashMap<>();
        Profile profile = Profile.of(pack.titleId);
        if (profile == null || profile.romfsChecks.isEmpty()) return markers;
        String romfs = pack.romfsPath(game);
        if (romfs == null) throw new IOException(Tx.s(R.string.nx_build_ids));
        for (String row : profile.romfsChecks.split(";")) {
            String[] fields = row.split("\\|", -1);
            if (fields.length == 3 && !markers.containsKey(fields[0]))
                markers.put(fields[0], RomfsCheck.prefix(romfs, fields[0]));
        }
        return markers;
    }

    public static void choose(Context c, Game g, Uri uri) throws IOException {
        if (!beginCheck()) throw new IOException(Tx.s(R.string.nx_checking));
        try {
            saveChoice(c, g, uri);
        } finally {
            endCheck();
        }
    }

    private static void saveChoice(Context c, Game g, Uri uri) throws IOException {
        File game = new File(g.gameDir);
        JSONObject selection;
        try (ParcelFileDescriptor fd = open(c, uri)) {
            selection = checked(g, game, fd);
        }
        remember(c, g, game, uri, selection);
    }

    private static JSONObject checked(Game g, File game, ParcelFileDescriptor fd) throws IOException {
        Pack pack = Pack.read(new File(g.packDir));
        if (!pack.titleId.equals(g.titleId)) throw new IOException(Tx.s(R.string.nx_build_ids));
        String[] builds = buildRows(pack);
        String version = pack.gameVersion(game);
        Map<String, byte[]> markers = markers(game, pack);
        try {
            long number = Long.parseLong(version);
            if (number < 0 || number > 0xffffffffL) throw new NumberFormatException(version);
            System.loadLibrary("nxarchive");
            String identity = validate(fd.getFd(), Long.parseUnsignedLong(g.titleId, 16), number, builds,
                    markers.keySet().toArray(new String[0]), markers.values().toArray(new byte[0][]));
            return new JSONObject().put("enabled", true).put("identity", identity).put("version", version)
                    .put("builds", String.join("\n", builds));
        } catch (NumberFormatException | JSONException e) {
            throw new IOException(Tx.s(R.string.nx_build_ids), e);
        }
    }

    static File archives(Context c) {
        return new File(AppStorage.root(c), "converted-nx");
    }

    private static File local(Context c, String name) throws IOException {
        if (!name.matches("[0-9a-f-]{36}\\.nx")) throw new IOException(Tx.s(R.string.nx_pick_again));
        return new File(archives(c), name);
    }

    static JSONObject checkConverted(Game g, File archive) throws IOException {
        try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(archive, ParcelFileDescriptor.MODE_READ_ONLY)) {
            return checked(g, new File(g.gameDir), fd);
        }
    }

    static File index(File nx) { return new File(nx.getPath() + ".index"); }

    /** The recovery index of a game only its NX archive is left of (Nup.records), null for any other */
    public static File records(Context c, File game) {
        for (Game g : Game.load(c)) {
            if (!g.gameDir.equals(game.getPath())) continue;
            try {
                JSONObject data = read(c, g.titleId, game);
                File index = only(data) ? index(local(c, data.optString("local"))) : null;
                if (index != null && index.isFile()) return index;
            } catch (IOException e) { /* its details are only shown */ }
        }
        return null;
    }

    public enum Conversion {
        EXTERNAL, VERIFY_EXTERNAL, USE_ORIGINAL, REPLACE, KEEP, RESTORE;

        boolean verifyExternal() { return this == VERIFY_EXTERNAL || this == USE_ORIGINAL; }
        public boolean reuse() { return this == KEEP || verifyExternal(); }
        boolean replace() { return this == REPLACE || this == KEEP; }
        public boolean toOriginal() { return this == RESTORE || this == USE_ORIGINAL; }
    }

    static File currentArchive(Context c, Game g, Conversion mode) throws IOException {
        File game = new File(g.gameDir);
        JSONObject data = read(c, g.titleId, game);
        if (data == null || !data.optBoolean("enabled") || mode.toOriginal() != only(data))
            throw unavailable();
        File nx = local(c, data.optString("local"));
        if (mode == Conversion.USE_ORIGINAL && data.has("indexSha256")) throw unavailable();
        if (mode == Conversion.RESTORE && (!ownPath(AppStorage.root(c), game)
                || !SaveStore.sha256(index(nx)).equals(data.optString("indexSha256"))))
            throw unavailable();
        return nx;
    }

    static IOException unavailable() { return new IOException(Tx.s(R.string.nx_only_unavailable)); }

    static long restoreBytes(Context c, Game g) throws IOException {
        File game = new File(g.gameDir);
        JSONObject data = read(c, g.titleId, game);
        if (data == null || !data.has("nupBytes")) throw unavailable();
        return data.optLong("nupBytes");
    }

    /** Verification can read dirty pages. A failed flush must keep the other copy of the game. */
    private static void syncFile(File file) throws IOException {
        try (java.nio.channels.FileChannel f = java.nio.channels.FileChannel.open(file.toPath(), java.nio.file.StandardOpenOption.WRITE, java.nio.file.LinkOption.NOFOLLOW_LINKS)) {
            f.force(true);
        }
    }

    /** The new name is on the disk before the other copy of the game goes: a power loss must not keep the delete and lose the rename. The files' contents already are */
    private static void sync(File folder) {
        try (java.nio.channels.FileChannel f = java.nio.channels.FileChannel.open(folder.toPath(), java.nio.file.StandardOpenOption.READ)) {
            f.force(true);
        } catch (IOException e) { /* storage that cannot do this for a folder: the order of the steps still holds when only the app is stopped */ }
    }

    // Both renames happen on app storage. Record the verified NUP digest before
    // publishing either file. If interrupted between rename and unlink, retry
    // can finish with the exact verified NUP, never an unrelated replacement.
    private static long restore(Context c, Game g, File game, File archive, File rebuilt) throws IOException {
        JSONObject data = read(c, g.titleId, game);
        if (data == null) throw unavailable();
        boolean resume = !rebuilt.exists();
        File target = resume ? game : rebuilt;
        if (Nup.open(target).base() == null) throw unavailable();
        String digest = SaveStore.sha256(target);
        if (resume && !digest.equals(data.optString("nupSha256"))) throw unavailable();
        syncFile(target);
        synchronized (Game.class) {
            idle(c, g, g);
            if (!archive.equals(currentArchive(c, g, Conversion.RESTORE))) throw unavailable();
            if (!resume) {
                if (game.exists()) throw unavailable();
                try {
                    write(c, g.titleId, game, data.put("nupSha256", digest));
                } catch (JSONException e) { throw unavailable(); }
                JSONObject saved = read(c, g.titleId, game);
                if (saved == null || !digest.equals(saved.optString("nupSha256"))) throw unavailable();
                Files.move(rebuilt.toPath(), game.toPath());
            }
            sync(game.getParentFile());
            long savedBytes = archive.length() + index(archive).length() - (resume ? 0 : game.length());
            Files.delete(archive.toPath());
            settings(c, g.titleId, game).delete();
            Files.deleteIfExists(index(archive).toPath());
            return savedBytes;
        }
    }

    // Only the launcher publishes or removes a game. The converter stages
    // verified output in its own directory and never removes either input.
    static long publish(Context c, Game g, Conversion mode, File scratch, String digest, String current)
            throws IOException {
        File game = new File(g.gameDir);
        boolean restore = mode == Conversion.RESTORE;
        boolean reuse = mode.reuse();
        boolean replace = mode.replace();
        File archive = restore || reuse ? currentArchive(c, g, mode) : new File(scratch, "game.nx");
        if ((restore || reuse) && !archive.getName().equals(current)) throw unavailable();
        if (restore) return restore(c, g, game, archive, new File(scratch, "game.nup"));
        File stagedIndex = index(new File(scratch, "game.nx"));
        JSONObject next = checkConverted(g, archive);
        if (mode != Conversion.USE_ORIGINAL) syncFile(archive);
        if (replace || mode == Conversion.VERIFY_EXTERNAL) syncFile(stagedIndex);
        File published = reuse ? archive : local(c, UUID.randomUUID() + ".nx");
        try {
            next.put("local", published.getName());
            if (replace || reuse) next.put("standalone", standaloneRules(c, g, next));
            if (replace) {
                next.put("indexSha256", SaveStore.sha256(stagedIndex));
                if (!ownCopy(AppStorage.root(c), game) || !SaveStore.sha256(game).equals(digest)) throw unavailable();
                next.put("nupSha256", digest).put("nupBytes", game.length());
            }
        } catch (JSONException e) { throw unavailable(); }
        synchronized (Game.class) {
            idle(c, g, null);
            JSONObject previous = read(c, g.titleId, game);
            if (reuse ? !archive.equals(currentArchive(c, g, mode)) : previous != null) throw unavailable();
            if (replace && !ownCopy(AppStorage.root(c), game)) throw unavailable();
            if (mode == Conversion.USE_ORIGINAL) {
                // The worker fully checked the reattached original against this archive.
                long freed = archive.length();
                Files.delete(archive.toPath());
                settings(c, g.titleId, game).delete();
                Files.deleteIfExists(index(archive).toPath());
                return freed;
            }
            long freed = replace ? game.length() - stagedIndex.length() - (reuse ? 0 : archive.length()) : 0;
            if (reuse) {
                // This archive is already visible. Its index must be in place before the card can say it stands alone. One left by a stopped try is used by nothing yet: the checked one replaces it.
                File ready = index(published);
                Files.move(stagedIndex.toPath(), ready.toPath(), StandardCopyOption.ATOMIC_MOVE);
                sync(ready.getParentFile());
            }
            try {
                // Save the final path first so a killed process cannot strand an unlisted archive.
                write(c, g.titleId, game, next);
                JSONObject saved = stored(c, g.titleId, game);
                if (saved == null || !saved.optBoolean("enabled")
                        || !published.getName().equals(saved.optString("local"))
                        || !next.optString("identity").equals(saved.optString("identity"))) throw unavailable();
                if (replace) {
                    if (!saved.has("standalone") || !saved.optString("standalone").equals(next.optString("standalone"))
                            || !digest.equals(saved.optString("nupSha256"))
                            || !next.optString("indexSha256").equals(saved.optString("indexSha256"))) throw unavailable();
                    if (!reuse) Files.move(stagedIndex.toPath(), index(published).toPath(), StandardCopyOption.ATOMIC_MOVE);
                }
                if (!reuse) Files.move(archive.toPath(), published.toPath(), StandardCopyOption.ATOMIC_MOVE);
                if (replace) {
                    if (!published.isFile() || !index(published).isFile()) throw unavailable();
                    if (!reuse) sync(published.getParentFile());
                    Files.delete(game.toPath());
                }
                return freed;
            } catch (IOException | SecurityException e) {
                if (previous == null) settings(c, g.titleId, game).delete();
                else write(c, g.titleId, game, previous);
                if (!reuse) discardLocal(c, next);
                throw e;
            }
        }
    }

    /** What else works on the games' files, null for nothing (StorageUi), and whether a game is the one being prepared (Ondevice): the parts above this one, set first in every process (NxApp) */
    public interface Busy { String why(Context c, java.util.List<Game> games, Game back); }
    public static Busy busy;
    public static java.util.function.Predicate<Game> preparing;

    private static void idle(Context c, Game g, Game back) throws IOException {
        java.util.List<Game> games = Game.load(c);
        String why = busy.why(c, games, back);
        if (why != null) throw new IOException(why);
        if (preparing.test(g) || games.stream().noneMatch(x -> x.titleId.equals(g.titleId)
                && x.gameDir.equals(g.gameDir) && x.packDir.equals(g.packDir))
                || games.stream().filter(x -> GameList.canon(x.gameDir).equals(GameList.canon(g.gameDir))).count() != 1)
            throw unavailable();
    }

    private static synchronized void remember(Context c, Game g, File game, Uri uri, JSONObject selection) throws IOException {
        if (Game.load(c).stream().noneMatch(x -> x.titleId.equals(g.titleId) && x.gameDir.equals(g.gameDir)))
            throw new IOException(Tx.s(R.string.nx_pick_again));
        JSONObject previous = read(c, g.titleId, game);
        if (only(previous)) throw new IOException(Tx.s(R.string.nx_only_unavailable));
        ContentResolver resolver = c.getContentResolver();
        boolean hadGrant = resolver.getPersistedUriPermissions().stream().anyMatch(p -> uri.equals(p.getUri()) && p.isReadPermission());
        try {
            selection.put("uri", uri.toString());
            resolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            write(c, g.titleId, game, selection);
        } catch (JSONException | SecurityException e) {
            if (!hadGrant) release(c, uri.toString());
            throw new IOException(Tx.s(R.string.nx_pick_again), e);
        } catch (IOException e) {
            if (!hadGrant) release(c, uri.toString());
            throw e;
        }
        if (previous != null && !uri.toString().equals(previous.optString("uri"))) discard(c, previous);
    }

    public static boolean forget(Context c, Game g) { return forget(c, g, false); }

    // Only Delete game can explicitly include the last playable archive.
    public static synchronized boolean forget(Context c, Game g, boolean deleteGame) {
        File game = new File(g.gameDir);
        try {
            JSONObject previous = read(c, g.titleId, game);
            if (checking() || !deleteGame && only(previous)) return false;
            if (previous != null) deleteLocal(c, previous);
            settings(c, g.titleId, game).delete();
            if (previous != null) release(c, previous.optString("uri"));
            return true;
        } catch (IOException e) {
            android.util.Log.w("nxnative", "Could not remove the NX setting for " + g.titleId, e);
            return false;
        }
    }

    private static void discard(Context c, JSONObject previous) {
        if (previous == null) return;
        discardLocal(c, previous);
        release(c, previous.optString("uri"));
    }

    public static long localBytes(Context c, Game g) {
        try {
            JSONObject data = read(c, g.titleId, new File(g.gameDir));
            if (data == null || !data.has("local")) return 0;
            File nx = local(c, data.optString("local"));
            return nx.length() + index(nx).length();
        } catch (IOException e) { return 0; }
    }

    private static void deleteLocal(Context c, JSONObject data) throws IOException {
        if (!data.has("local")) return;
        File archive = local(c, data.optString("local"));
        Files.deleteIfExists(archive.toPath());
        Files.deleteIfExists(index(archive).toPath());
    }

    private static void discardLocal(Context c, JSONObject data) {
        try {
            deleteLocal(c, data);
        } catch (IOException e) {
            android.util.Log.w("nxnative", "Could not remove the old converted NX archive", e);
        }
    }

    public static void release(Context c, String uri) {
        if (uri.isEmpty()) return;
        try {
            for (Game g : Game.load(c)) {
                File game = new File(g.gameDir);
                if (uri.equals(PickedNup.uriOf(c, game))) return;
                JSONObject other = read(c, g.titleId, game);
                if (other != null && uri.equals(other.optString("uri"))) return;
            }
            c.getContentResolver().releasePersistableUriPermission(Uri.parse(uri), Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (IOException | SecurityException e) {
            android.util.Log.w("nxnative", "Could not release an unused NX archive grant", e);
        }
    }

    // A different file appearing at a converted card’s path is never proof
    // that its original is back. Only a verified handoff clears this state.
    private static boolean only(JSONObject data) {
        return data != null && data.optBoolean("enabled") && data.has("local") && data.has("standalone");
    }

    public static boolean only(Context c, String title, File game) {
        try { return only(read(c, title, game)); }
        catch (IOException e) { return false; }
    }

    /**
     * Whether the app can bring a converted game's own file back from its NX archive (Conversion.RESTORE): the file was the app's copy. Also true when the app was
     * stopped after the file came back and before the archive went: RESTORE then checks that file once more and finishes
     */
    public static boolean restorable(Context c, String title, File game) {
        return CopyPlan.isCopy(AppStorage.root(c), game.getPath()) && only(c, title, game);
    }

    /** Whether Prepare can work on this game: its file is there, or can be made again from the NX archive first (MainActivity.backToOriginal) */
    public static boolean canPrepare(Context c, String title, File game) { return Pack.isDump(game) || restorable(c, title, game); }

    public static boolean appLocal(Context c, Game g) {
        File root = AppStorage.root(c);
        if (CopyPlan.inApp(root, g.gameDir)) return true;
        if (!only(c, g.titleId, new File(g.gameDir)) || !CopyPlan.inApp(root, g.packDir)) return false;
        File save = Folders.save(c, g);
        return save != null && CopyPlan.inApp(root, save.getPath());
    }

    public static boolean converted(Context c, Game g) {
        try {
            JSONObject data = read(c, g.titleId, new File(g.gameDir));
            return data != null && data.has("local") && data.optBoolean("enabled");
        } catch (IOException e) { return false; }
    }

    private static String checks(Pack pack) throws IOException {
        Profile profile = Profile.of(pack.titleId);
        if (profile == null || !pack.aoc.isEmpty() || !supports(pack))
            throw new IOException(Tx.s(R.string.nx_only_unavailable));
        for (String module : pack.modules)
            if (!new File(pack.dir, module + ".fixups.tsv").isFile())
                throw new IOException(Tx.s(R.string.nx_only_unavailable));
        return profile.romfsChecks;
    }

    /** Whether NX can take the original's place: it holds one program, so add-ons and packages in files beside it still need the original */
    public static boolean standsAlone(File game) {
        try {
            Nup nup = Nup.open(game);
            return nup.base() != null && nup.of(Nup.ADDON).isEmpty() && nup.of(Nup.PROGRAM).isEmpty() && Nup.companions(game).isEmpty();
        } catch (IOException e) {
            return false;
        }
    }

    /** What NX must meet to replace the original, all but the archive itself: asked before a conversion too, which can take many minutes */
    static String standaloneChecks(Context c, Game g) throws IOException {
        File game = new File(g.gameDir);
        Pack pack = Pack.read(new File(g.packDir));
        String rules = checks(pack);
        String why = PackCheck.blocking(c, pack, game);
        if (why == null) why = Pack.libraryBlock(pack.dir, g.titleId, Prefs.layerEnv(c, g.titleId));
        if (why != null) throw new IOException(why);
        if (CompanionFile.active(c, g.titleId) != null || !standsAlone(game)) throw unavailable();
        return rules;
    }

    static String standaloneRules(Context c, Game g, JSONObject verified) throws IOException {
        String rules = standaloneChecks(c, g);
        Pack pack = Pack.read(new File(g.packDir));
        if (!matches(pack, g.titleId, pack.version, verified)) throw new IOException(Tx.s(R.string.nx_build_ids));
        return rules;
    }

    static boolean ownCopy(File root, File game) throws IOException {
        return game.isFile() && ownPath(root, game);
    }

    private static boolean ownPath(File root, File game) throws IOException {
        return game.getName().endsWith(Nup.EXT) && CopyPlan.games(root).equals(game.getParentFile())
                && new File(root.getCanonicalFile(), "games/" + game.getName()).equals(game.getCanonicalFile());
    }

    private static boolean matches(Pack pack, String title, String version, JSONObject data) throws IOException {
        return data.optString("identity").matches("[0-9a-f]{64}") && pack.titleId.equals(title)
                && version.equals(data.optString("version"))
                && String.join("\n", buildRows(pack)).equals(data.optString("builds"));
    }

    public static BuildCheck.Result build(Context c, Pack pack, File game) {
        if (!only(c, pack.titleId, game)) return BuildCheck.build(pack, game);
        try (Selection nx = selection(c, pack.titleId, game, pack)) {
            if (nx == null) throw new IOException(Tx.s(R.string.nx_only_unavailable));
            return BuildCheck.supported(pack, BuildCheck.builds(pack));
        } catch (IOException e) {
            return new BuildCheck.Result(BuildCheck.Kind.UNREADABLE, e.getMessage(), game.getPath());
        }
    }

    public static Selection selection(Context c, String title, File game, Pack pack) throws IOException {
        JSONObject data = read(c, title, game);
        if (data == null || !data.optBoolean("enabled")) return null;
        String identity = data.optString("identity");
        boolean standalone = only(data);
        if (standalone && !checks(pack).equals(data.optString("standalone"))
                || !matches(pack, title, standalone ? pack.version : pack.gameVersion(game), data))
            throw new IOException(Tx.s(R.string.nx_pick_again));
        try {
            ParcelFileDescriptor fd = data.has("local")
                    ? ParcelFileDescriptor.open(local(c, data.getString("local")), ParcelFileDescriptor.MODE_READ_ONLY)
                    : open(c, Uri.parse(data.getString("uri")));
            return new Selection(fd, identity);
        } catch (IOException | JSONException | SecurityException e) {
            throw new IOException(Tx.s(R.string.nx_read_failed, e.getMessage()), e);
        }
    }

    private static ParcelFileDescriptor open(Context c, Uri uri) throws IOException {
        ParcelFileDescriptor fd = c.getContentResolver().openFileDescriptor(uri, "r");
        if (fd == null) throw new IOException(Tx.s(R.string.nx_file_missing));
        return fd;
    }

    public static final class Selection implements AutoCloseable {
        private final ParcelFileDescriptor fd;
        private final String identity;

        Selection(ParcelFileDescriptor fd, String identity) {
            this.fd = fd;
            this.identity = identity;
        }

        public String spec() {
            return "fd:" + fd.getFd() + "/game.nx:" + identity;
        }

        @Override public void close() throws IOException { fd.close(); }
    }

    private static native String validate(int fd, long title, long version, String[] builds, String[] paths,
                                          byte[][] prefixes) throws IOException;
}
