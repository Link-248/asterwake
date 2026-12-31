package dev.nxnative.android.settings;

import dev.nxnative.android.formats.DriverZip;

import android.content.Context;
import android.net.Uri;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;

/**
 * Custom GPU drivers (platform/android/README.md "Custom GPU drivers"): a Vulkan driver zip in the layout Eden and other Android emulators use (the driver .so, anything it loads, and a
 * meta.json whose "libraryName" names the .so) is unpacked into the app's private files, gpu_drivers/<name>/, the only place a library can be loaded from (DriverZip). The one
 * picked here goes to the host as DM_VK_DRIVER=<that folder> (vka_driver.c loads it through libadrenotools); "System" selects the phone. A DM_VK_DRIVER line in env.txt sets the first candidate.
 * The choice takes effect when the game starts. Driver binaries are never part of the APK or the repository. A zip comes from the system picker, Download… (DriverFetch),
 * the app's own Android/data/<app>/files/gpu_drivers/ or adb; the launcher never opens files in other folders (Download, …) by itself. Installs run off the UI thread
 * and a failed one is a message, never a crash.
 */
public final class GpuDriver {
    private GpuDriver() {}

    /** Whether a driver is a Mesa one (Turnip, Freedreno): its meta.json name, vendor or library says so. A display hint only (the warning below), never a choice of the host */
    static boolean isMesa(Info i) {
        String s = (i.name + " " + i.vendor + " " + i.library).toLowerCase(java.util.Locale.ROOT);
        return s.contains("turnip") || s.contains("mesa") || s.contains("freedreno");
    }

    public static final class Info {
        public final File dir; final String name, version, vendor, library, packageVersion;
        final boolean queryWaitSkip;
        Info(File dir, JSONObject m) {
            packageVersion = m.optString("packageVersion", "");
            queryWaitSkip = m.optBoolean("supportsQueryWaitSkip");
            this.dir = dir;
            name = m.optString("name", dir.getName()); version = m.optString("driverVersion", ""); vendor = m.optString("vendor", ""); library = m.optString("libraryName", "");
        }
        public String label() {
            String bundled = ThorProfile.label(dir.getName());
            return bundled != null ? bundled : name + (version.isEmpty() ? "" : " (" + version + ")");
        }
    }

    public static File root(Context c) { return new File(c.getFilesDir(), "gpu_drivers"); }

    /** The installed drivers, by folder name */
    public static List<Info> installed(Context c) {
        List<Info> out = new ArrayList<>();
        File[] l = DriverZip.installed(root(c));
        if (l == null) return out;
        Arrays.sort(l);
        for (File d : l) {
            JSONObject m = meta(new File(d, "meta.json"));
            if (m != null && new File(d, m.optString("libraryName", "-")).isFile()) out.add(new Info(d, m));
        }
        return out;
    }

    public static String selectedName(Context c) {
        String s = Setting.GPU_DRIVER.get(c);
        return s == null ? ThorProfile.mainDefault() : s;   // "" once the player picks the system's
    }

    /** Resolve the folder before looking it up. A GPU import may first need to install that bundled build. */
    public static String selectedName(Context c, String titleId) {
        String s = choice(c, titleId);
        if (s == null) s = Prefs.recommendedDriver(c, titleId);
        return s == null ? selectedName(c) : s;
    }

    private static Info find(Context c, String s) {
        if (s.isEmpty() || s.equals(SYSTEM)) return null;
        return find(installed(c), s);
    }

    static Info find(List<Info> drivers, String s) {
        for (Info i : drivers) if (i.dir.getName().equals(s)) return i;
        return null;
    }

    /** The picked driver, null = the system's (also when the picked one was removed) */
    public static Info selected(Context c) { return find(c, selectedName(c)); }

    public static void select(Context c, Info i) { Setting.GPU_DRIVER.set(c, i == null ? "" : i.dir.getName()); }   // commit: the game runs in its own process (:game), which reads the file at start

    /** A game's own pick (its Game settings), stored per title ID: absent = the default above, SYSTEM = the phone's own driver, else a driver's folder name
     *  (":" is never in one, DriverZip.safe()) */
    public static final String SYSTEM = Recommend.SYSTEM;
    public static String choice(Context c, String titleId) { return Setting.GPU_DRIVER.chosen(c, titleId); }
    /** null: back to the default */
    public static void choice(Context c, String titleId, String v) {
        Setting.GPU_DRIVER.set(c, titleId, v);
    }

    /** The driver a game starts with: its own pick, else the recommended one for this phone (Prefs.recommendedDriver: only one installed here), else the default; null = the
     *  system's (also when the picked one was removed) */
    public static Info selected(Context c, String titleId) {
        if (pinned(titleId)) return effective;
        return find(c, selectedName(c, titleId));
    }

    // Only the game and compiler processes pin a choice. The launcher's editing screens and saved settings are untouched.
    private static volatile String running;
    private static Info effective;
    private static String effectivePath;

    static boolean pinned(String id) { return id != null && id.equals(running); }

    static void pin(String titleId, Info info, String path) {
        effective = info;
        effectivePath = path;
        running = titleId;
    }

    /** An override participates in selection, then the accepted library wins in the final environment too. */
    public static void applyChecked(String id, List<String> env) {
        if (pinned(id)) DriverChoice.apply(env, effectivePath);
    }

    public static boolean turnip8xx(Context c, Info driver) {
        String folder = driver == null ? SYSTEM : driver.dir.getName();
        java.util.Map<String, String> facts = Prefs.facts(c, folder);
        int model = ThorProfile.DRIVER.equals(folder) && !facts.containsKey("gpu.device") ? ThorProfile.adrenoModel() : 0;
        return Readiness.turnip8xx(facts, model);
    }

    public static boolean queryWaitSupported(Context c, Info driver) {
        if (driver == null || !driver.queryWaitSkip) return false;
        String folder = driver.dir.getName();
        java.util.Map<String, String> facts = Prefs.facts(c, folder);
        int model = ThorProfile.DRIVER.equals(folder) && !facts.containsKey("feature.tu_query_wait_skip")
                ? ThorProfile.adrenoModel() : 0;
        return Readiness.queryWaitSupported(driver.queryWaitSkip, facts, ThorProfile.DRIVER.equals(folder), model);
    }

    public static void queryWaitEnv(Context c, String titleId, List<String> env) {
        if (!Setting.SKIP_QUERY_WAITS.get(c, titleId)) return;
        Info driver = selected(c, titleId);
        if (queryWaitSupported(c, driver)) Readiness.addQueryWaitSkip(env, driver.dir.getPath());
    }

    /** The host's switch for a run of a game (before env.txt, whose lines win) and a line for the log */
    public static String env(Context c, String titleId, List<String> env) {
        Info i = selected(c, titleId);
        if (i != null) env.add("DM_VK_DRIVER=" + i.dir.getPath());
        // The log uses the same marker in every locale, even if the driver never reaches device creation.
        return "GPU driver: " + (i == null ? "system" : i.label() + " (" + i.dir + ")");
    }

    private static JSONObject meta(File f) {
        byte[] b = DriverZip.readMeta(f);
        if (b == null) return null;
        try { return new JSONObject(new String(b, StandardCharsets.UTF_8)); } catch (JSONException e) { return null; }
    }

    /** meta.json's { name, libraryName } for DriverZip, null when it is not a JSON object */
    private static String[] metaFields(byte[] json) {
        try { JSONObject m = new JSONObject(new String(json, StandardCharsets.UTF_8)); return new String[] {m.optString("name", ""), m.optString("libraryName", "")}; }
        catch (JSONException e) { return null; }
    }

    /** Unpacks a driver zip into gpu_drivers/<name from its meta.json>/ (replacing an earlier one of that name only once the new one is checked; DriverZip). Returns the
     *  driver, or throws with the reason, leaving the installed drivers and the pick as they were. Reads files: call off the UI thread. */
    public static Info install(Context c, InputStream zin, String fallbackName) throws IOException {
        File dir = DriverZip.install(root(c), zin, fallbackName, GpuDriver::metaFields);
        JSONObject m = meta(new File(dir, "meta.json"));
        if (m == null) throw new IOException("cannot read the installed " + dir + "/meta.json");
        return new Info(dir, m);
    }

    public static Info install(Context c, Uri uri) throws IOException {
        try (InputStream in = c.getContentResolver().openInputStream(uri)) {
            if (in == null) throw new IOException("cannot open " + uri);
            String last = uri.getLastPathSegment();
            return install(c, in, last == null ? "driver" : last.replaceAll(".*[/:]", "").replaceAll("\\.zip$", ""));
        }
    }

    public static Info install(Context c, File zip) throws IOException {
        try (InputStream in = new FileInputStream(zip)) { return install(c, in, zip.getName().replaceAll("\\.zip$", "")); }
    }

    /** This app's own folder for driver zips, Android/data/<app>/files/gpu_drivers/ (null without external storage). The launcher never looks into other folders
     *  (Download, …): a zip from elsewhere comes through the system picker, which the user points at it. */
    static File zipFolder(Context c) {
        File ext = c.getExternalFilesDir(null);
        return ext == null ? null : new File(ext, "gpu_drivers");
    }

    /** The .zip files in zipFolder, by name only: none is opened here (install checks the one tapped) */
    public static List<File> found(Context c) {
        List<File> out = new ArrayList<>();
        File d = zipFolder(c);
        File[] l = d == null ? null : d.listFiles((x, n) -> n.toLowerCase(Locale.ROOT).endsWith(".zip"));
        if (l == null) return out;
        Arrays.sort(l);
        for (File f : l) if (f.isFile()) out.add(f);
        return out;
    }

}
