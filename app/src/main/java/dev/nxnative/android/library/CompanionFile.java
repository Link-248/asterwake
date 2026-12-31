package dev.nxnative.android.library;

import dev.nxnative.android.settings.Mods;

import android.content.Context;
import org.json.JSONException;
import org.json.JSONObject;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Locale;
import java.util.HashSet;
import java.util.UUID;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** A version directory becomes visible to a game only after extraction and validation finish. */
public final class CompanionFile {
    public final File stage;
    public final String id, version, name;
    public final boolean nativeModule;
    static final int RUNTIME = 25;

    public static File root(Context c) { return new File(c.getNoBackupFilesDir(), "companions"); }
    public static File active(Context c, String id) {
        return active(root(c), id);
    }
    public static File active(File root, String id) {
        if (id == null || !id.matches("[0-9A-Fa-f]{16}")) return null;
        File title = new File(root, id.toUpperCase(Locale.ROOT));
        File pointer = new File(title, "current");
        if (!pointer.isFile() || pointer.length() > 69) return null;
        try {
            String[] selected = new String(Files.readAllBytes(pointer.toPath()), StandardCharsets.UTF_8).split("/", -1);
            if (selected.length != 2 || !validVersion(selected[0]) || !selected[1].matches("[0-9a-f-]{36}")) return null;
            File dir = new File(new File(title, "v-" + selected[0]), selected[1]);
            return new File(dir, "dualscreen/manifest.json").isFile() ? dir : null;
        } catch (IOException e) { return null; }
    }

    private static boolean validVersion(String version) {
        return version.matches("[A-Za-z0-9][A-Za-z0-9.\\-]{0,31}") && !version.contains("..");
    }
    private static JSONObject json(File f) throws IOException, JSONException {
        if (!f.isFile() || f.length() > (16L << 20)) throw new IOException();
        return new JSONObject(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8));
    }
    public static String name(File dir, String fallback) {
        try { return json(new File(dir, "package.json")).optString("name", fallback); }
        catch (IOException | JSONException e) { return fallback; }
    }
    private CompanionFile(File stage, String filename) throws IOException, JSONException {
        this.stage = stage;
        JSONObject pkg = json(new File(stage, "package.json"));
        JSONObject manifest = json(new File(stage, "dualscreen/manifest.json"));
        String packageId = pkg.optString("title_id"), manifestId = manifest.optString("title_id").replaceFirst("^(?i:0x)", "");
        if (!packageId.isEmpty() && !manifestId.isEmpty() && !packageId.equalsIgnoreCase(manifestId)) throw new IOException();
        id = (manifestId.isEmpty() ? packageId : manifestId).toUpperCase(Locale.ROOT);
        if (!id.matches("[0-9A-F]{16}")) throw new IOException();
        java.util.regex.Matcher named = java.util.regex.Pattern.compile("(?i)^" + id + "-[a-z0-9]+-([0-9][a-z0-9.\\-]*)\\.dsmod\\.zip$").matcher(filename);
        version = pkg.optString("version", named.matches() ? named.group(1) : "");
        if (!validVersion(version)) throw new IOException();
        name = pkg.optString("name", id);
        if (Math.max(pkg.optInt("min_runtime"), manifest.optInt("min_runtime")) > RUNTIME) throw new NewerRuntime();
        nativeModule = manifest.has("module");
        if (nativeModule) {
            JSONObject entry = manifest.getJSONObject("module").getJSONObject("libraries").getJSONObject("android-arm64-v8a");
            String path = "modules/android-arm64-v8a/" + id + ".so";
            if (!path.equals(entry.getString("path"))) throw new IOException();
            MessageDigest digest;
            try { digest = MessageDigest.getInstance("SHA-256"); }
            catch (NoSuchAlgorithmException e) { throw new AssertionError(e); }
            try (InputStream in = new FileInputStream(new File(stage, "dualscreen/" + path))) {
                byte[] bytes = new byte[65536];
                for (int n; (n = in.read(bytes)) != -1;) digest.update(bytes, 0, n);
            }
            StringBuilder hex = new StringBuilder();
            for (byte value : digest.digest()) hex.append(String.format(Locale.ROOT, "%02x", value & 255));
            if (!hex.toString().equalsIgnoreCase(entry.getString("sha256"))) throw new IOException();
        } else if (manifest.optBoolean("requires_module")) throw new IOException();
    }
    public static final class NewerRuntime extends IOException { private static final long serialVersionUID = 1L; }

    public static CompanionFile read(File root, InputStream stream, String filename) throws IOException, JSONException {
        Files.createDirectories(root.toPath());
        File stage = Files.createTempDirectory(root.toPath(), ".import-").toFile();
        boolean complete = false;
        try (ZipInputStream zip = new ZipInputStream(stream)) {
            byte[] buffer = new byte[65536];
            long total = 0;
            HashSet<String> names = new HashSet<>();
            for (ZipEntry e; (e = zip.getNextEntry()) != null;) {
                String path = e.getName();
                if (e.isDirectory() && path.endsWith("/")) path = path.substring(0, path.length() - 1);
                if (path.length() > 1024 || path.indexOf('\\') >= 0 || !names.add(path) || names.size() > 16384) throw new IOException();
                for (String part : path.split("/", -1))
                    if (part.isEmpty() || part.equals("..") || part.equals(".")) throw new IOException();
                File file = new File(stage, path);
                if (e.isDirectory()) {
                    if (zip.read() != -1) throw new IOException();
                    Files.createDirectories(file.toPath());
                    continue;
                }
                Files.createDirectories(file.getParentFile().toPath());
                try (OutputStream out = Files.newOutputStream(file.toPath(), java.nio.file.StandardOpenOption.CREATE_NEW)) {
                    for (int n; (n = zip.read(buffer)) != -1;) {
                        if ((total += n) > (512L << 20)) throw new IOException();
                        out.write(buffer, 0, n);
                    }
                }
            }
            CompanionFile result = new CompanionFile(stage, filename);
            complete = true;
            return result;
        } finally { if (!complete) Mods.deleteTree(stage); }
    }

    public static String version(File active) { return active.getParentFile().getName().substring(2); }

    /** The packages this APK carries (assets/companions/, build.gradle nxCompanions): each is installed when its title has none or an
     * older version; one the player imported at the same or a newer version stays. Off the main thread: the first run unpacks them all. */
    public static void installBundled(Context c) {
        String[] names;
        try { names = c.getAssets().list("companions"); } catch (IOException e) { android.util.Log.w("companion", "bundled list: " + e); return; }
        if (names == null) return;
        File root = root(c);
        for (String name : names) {
            String bundled = bundledVersion(name);
            if (bundled == null) continue;
            File old = active(root, name.substring(0, 16));
            if (old != null && !newer(bundled, version(old))) continue;
            try (InputStream in = c.getAssets().open("companions/" + name)) {
                CompanionFile file = read(root, in, name);
                try { file.install(root); } finally { Mods.deleteTree(file.stage); }
            } catch (IOException | JSONException e) { android.util.Log.w("companion", "bundled " + name + ": " + e); }
        }
    }

    /** "<TITLE ID>-<name>-<version>.dsmod.zip" → its version, else null. */
    static String bundledVersion(String name) {
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("^[0-9A-Fa-f]{16}-[A-Za-z0-9]+-([0-9][A-Za-z0-9.\\-]*)\\.dsmod\\.zip$").matcher(name);
        return m.matches() && validVersion(m.group(1)) ? m.group(1) : null;
    }

    /** a later than b: dot or dash parts, numbers by value, anything else by text. */
    static boolean newer(String a, String b) {
        String[] x = a.split("[.\\-]"), y = b.split("[.\\-]");
        for (int i = 0; i < Math.max(x.length, y.length); i++) {
            String p = i < x.length ? x[i] : "0", q = i < y.length ? y[i] : "0";
            int d = p.matches("\\d{1,9}") && q.matches("\\d{1,9}") ? Integer.compare(Integer.parseInt(p), Integer.parseInt(q)) : p.compareTo(q);
            if (d != 0) return d > 0;
        }
        return false;
    }

    public void install(File root) throws IOException {
        File title = new File(root, id);
        File versions = new File(title, "v-" + version);
        Files.createDirectories(versions.toPath());
        // A running game can still be reading its original directory during an update or downgrade.
        String instance = UUID.randomUUID().toString();
        File installed = new File(versions, instance);
        File pointer = File.createTempFile(".current-", null, title);
        try {
            Files.move(stage.toPath(), installed.toPath(), StandardCopyOption.ATOMIC_MOVE);
            Files.write(pointer.toPath(), (version + "/" + instance).getBytes(StandardCharsets.UTF_8));
            Files.move(pointer.toPath(), new File(title, "current").toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) {
            Mods.deleteTree(installed);
            throw e;
        } finally { pointer.delete(); }
    }
}
