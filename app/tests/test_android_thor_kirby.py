"""Thor title defaults, explicit choices, and first-import driver installation."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

JAVA = launcher_src.APP / 'main/java/dev/nxnative/android'


@unittest.skipUnless(shutil.which('java') and shutil.which('javac'), 'JDK required')
class KirbyDefaults(unittest.TestCase):
    def test_driver_scope_and_user_choices(self):
        thor = (JAVA / 'ThorProfile.java').read_text()
        driver = (JAVA / 'GpuDriver.java').read_text()
        selection = driver[driver.index('    static String selectedName('):driver.index('    private static Info find(')]
        up = (JAVA / 'GameUpscaler.java').read_text()
        mode = up[up.index('    static int mode(Context c, String titleId)'):up.index('    static void mode(Context c, String titleId')]
        src = thor[thor.index('import java.io.File;'):] + '''
class Log { static void w(String t, String m, Throwable e) {} static void w(String t, String m) {} }
class Context {
    File dir = new File(".");
    File getFilesDir() { return dir; }
    Context getAssets() { return this; }
    InputStream open(String ignored) { return new java.io.ByteArrayInputStream(new byte[0]); }
}
class R { static class string { static final int thor_driver_default = 1, thor_driver_oq = 2; } }
class Tx { static String s(int id) { return "label" + id; } }
class BuildConfig { static boolean NX_FSR4 = false, NX_THOR_DRIVER = true, NX_THOR_DRIVER_OQ = true, NX_THOR_DRIVER_R3 = true; static int VERSION_CODE = 391; }
class DriverZip { static void deleteTree(File f) { File[] l = f.listFiles(); if (l != null) for (File x : l) deleteTree(x); f.delete(); } }
class Prefs extends java.util.HashMap<String,Object> {
    static Prefs in = new Prefs();
    static Prefs of(Context c) { return in; }
    boolean contains(String s) { return containsKey(s); }
    String getString(String k, String d) { return (String) getOrDefault(k,d); }
    int getInt(String k, int d) { return (Integer) getOrDefault(k,d); }
    java.util.Map<String,?> getAll() { return this; }
    static String gameKey(String k,String title) { return k+title; }
    static String driverChoice(Context c, String id) { return GpuDriver.driver; }
    static String recommendedDriver(Context c, String id) {
        return ThorProfile.bundledSelected(c, id) ? ThorProfile.DRIVER : ThorProfile.defaultRecommendation(c);
    }
    static String rec(Context c,String id,String k) { return "040077201BE50000".equals(id) ? "bilinear" : null; }   // game.tsv recommend row on the Adreno 740
    static boolean dlssGame(String id) { return false; }
}
class Setting<T> {   // the list of settings: the app's value or null, a game's own or null
    static final Setting<String> GPU_DRIVER = new Setting<>("gpu_driver");
    static final Setting<Integer> UPSCALER = new Setting<>("ndsr_choice2");
    final String key; Setting(String key) { this.key = key; }
    @SuppressWarnings("unchecked") T get(Context c) { return (T) Prefs.in.get(key); }
    @SuppressWarnings("unchecked") T chosen(Context c, String id) { return (T) Prefs.in.get(Prefs.gameKey(key, id)); }
}
class GpuDriver {
    static String driver = ThorProfile.DRIVER, selected = null;
    static int installs; static boolean full, noStamp;
    static File root(Context c) { return c.dir; }
    static String choice(Context c,String id) { return selected; }
''' + selection + '''
    static void install(Context c, InputStream in, String name) throws IOException {
        if (full) throw new IOException("write failed: ENOSPC (No space left on device)");
        installs++;
        File d = new File(root(c),name); d.mkdir();
        new File(d, "meta.json").createNewFile();
        new File(d, "libvulkan_freedreno.so").createNewFile();
        if (noStamp) { new File(d, ".bundled").delete(); new File(d, ".bundled").mkdir(); }   // a folder in its place: it can't be written
    }
}
class Recommend {
    static final String[] UPSCALERS = {"off","bilinear"};
    static final String UPSCALER = "";
    static int index(String[] l,String v) { return java.util.Arrays.asList(l).indexOf(v); }
}
class Fixture {
    static final int MODE_BILINEAR = 1;
    static final String[] MODES = new String[5];
    static final int[] NDSR = {3, 1, 2, 0, 4, 5};
    static int mode(Context c) { return Prefs.of(c).getInt("ndsr_choice2",4); }
''' + mode + '''
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    // A resumed import in its own process can reach the GPU before the launcher refreshes the bundled drivers.
    static void resumeBeforeLauncher(Context c) throws IOException {
        String title = "generic";
        int old = GpuDriver.installs;
        BuildConfig.VERSION_CODE++;
        for (String pick : new String[] {":system", "by_hand"}) {
            GpuDriver.selected = pick;
            ThorProfile.ensureForPrepare(c, title);
            check(GpuDriver.installs == old);
        }
        GpuDriver.selected = null;
        for (String fallback : new String[] {"", "by_hand"}) {
            Prefs.in.put("gpu_driver", fallback);
            ThorProfile.ensureForPrepare(c, title);
            check(GpuDriver.installs == old);
        }
        Prefs.in.remove("gpu_driver");
        ThorProfile.ensureForPrepare(c, title);
        if (!ThorProfile.bundledV3(c, ThorProfile.DRIVER, "3"))
            throw new AssertionError("GPU import still uses the previous APK's driver");
        ThorProfile.ensureForPrepare(c, title);
        check(GpuDriver.installs == old + 1);
        GpuDriver.selected = ThorProfile.OQ;
        GpuDriver.full = true;
        try { ThorProfile.ensureForPrepare(c, title); throw new AssertionError("storage failure lost"); }
        catch (IOException expected) { check(expected.getMessage().contains("ENOSPC")); }
        GpuDriver.full = false;
        ThorProfile.ensureForPrepare(c, title);
        check(GpuDriver.installs == old + 2);
        File stamp = new File(new File(c.dir, ThorProfile.OQ), ".bundled");
        check(java.nio.file.Files.readString(stamp.toPath()).equals(String.valueOf(BuildConfig.VERSION_CODE)));
        GpuDriver.selected = null;
    }
    public static void main(String[] args) throws Exception {
        Context c = new Context();
        String k = "040077201BE50000", o = "0400486024DEC000";
        File kgsl = new File(c.dir, "kgsl-3d0"); kgsl.createNewFile(); ThorProfile.kgsl = kgsl.getPath();   // an Adreno phone
        GpuDriver.selected = "system"; ThorProfile.ensureForPrepare(c,k); check(GpuDriver.installs==0);
        GpuDriver.selected = null; Prefs.in.put("gpu_driver",0); ThorProfile.ensureForPrepare(c,k); check(GpuDriver.installs==1);   // a main-screen pick (a driver install sets one) keeps the game's default
        Prefs.in.clear();
        ThorProfile.ensureForPrepare(c,k); check(GpuDriver.installs==1);
        check(new File(c.dir, ThorProfile.DRIVER).isDirectory() && !new File(c.dir, ThorProfile.R3).exists());   // Kirby starts on the same driver as every game
        for (String old : new String[] {"old_bundled", "old_picked", "by_hand"}) {   // builds of an older APK (our stamp), one of them picked, and one the player installed
            new File(c.dir, old).mkdir(); if (!old.equals("by_hand")) new File(new File(c.dir, old), ".bundled").createNewFile();
        }
        Prefs.in.put("gpu_driver0100", "old_picked");
        ThorProfile.ensureBundled(c); ThorProfile.ensureBundled(c); check(GpuDriver.installs==3 && new File(c.dir, ThorProfile.DRIVER).isDirectory() && new File(c.dir, ThorProfile.OQ).isDirectory());   // the other builds beside it, once
        check(!new File(c.dir, "old_bundled").exists() && new File(c.dir, "old_picked").isDirectory() && new File(c.dir, "by_hand").isDirectory()); Prefs.in.clear();   // only the retired build nobody picked goes
        check(ThorProfile.bundledSelected(c,k) && ThorProfile.bundledSelected(c,o));
        Prefs.in.put("gpu_driver",0); check(ThorProfile.bundledSelected(c,k) && ThorProfile.bundledSelected(c,o)); Prefs.in.clear();
        check(mode(c,k)==1 && mode(c,o)==4);   // Kirby's recommended upscaler, Ocarina the global default
        Prefs.in.put("ndsr_choice2",2); check(mode(c,k)==1 && mode(c,o)==2);   // a recommendation beats the global pick
        Prefs.in.put("ndsr_choice2"+k,3); check(mode(c,k)==3);
        check("label1".equals(ThorProfile.label(ThorProfile.DRIVER)) && "label2".equals(ThorProfile.label(ThorProfile.OQ)) && ThorProfile.label(ThorProfile.R3) == null);   // r3 keeps its own name
        check(ThorProfile.bundledV3(c, ThorProfile.DRIVER, "3") && !ThorProfile.bundledV3(c, ThorProfile.DRIVER, "2"));
        check(!ThorProfile.bundledV3(c, ThorProfile.OQ, "3"));
        check(!ThorProfile.staleBundled(c)); BuildConfig.VERSION_CODE = 392; check(ThorProfile.staleBundled(c));   // an update: the bundled builds are an older APK's
        check(!ThorProfile.bundledV3(c, ThorProfile.DRIVER, "3"));
        check(ThorProfile.defaultRecommendation(c)==null);
        GpuDriver.full = true; ThorProfile.ensureForStart(c,k); GpuDriver.full = false;   // full storage: the start goes on with the drivers as they are
        check(!ThorProfile.staleBundled(c) && GpuDriver.installs==3);
        java.lang.reflect.Field f = ThorProfile.class.getDeclaredField("refreshFailed"); f.setAccessible(true); f.set(null, false);   // the next process tries again
        check(ThorProfile.staleBundled(c));
        GpuDriver.noStamp = true; ThorProfile.ensureForStart(c,k); GpuDriver.noStamp = false;   // only the stamp can't be written: no circle either
        check(!ThorProfile.staleBundled(c) && GpuDriver.installs==6); f.set(null, false); check(ThorProfile.staleBundled(c));
        for (File d : GpuDriver.root(c).listFiles()) new File(d, ".bundled").delete();
        GpuDriver.installs = 3;
        ThorProfile.ensureBundled(c); check(GpuDriver.installs==6 && !ThorProfile.staleBundled(c));   // all three installed again, once
        check(ThorProfile.bundledV3(c, ThorProfile.DRIVER, "3"));
        check(ThorProfile.mainDefault().equals(ThorProfile.DRIVER));   // every other game's, until the main screen has a pick (no gpu_model file: unreadable counts)
        check(ThorProfile.DRIVER.equals(ThorProfile.defaultRecommendation(c)));
        for (String choice : new String[] {"", "by_hand", ThorProfile.OQ}) {
            Prefs.in.put("gpu_driver",choice); check(ThorProfile.defaultRecommendation(c)==null);
        }
        Prefs.in.put("gpu_driver",ThorProfile.DRIVER); check(ThorProfile.DRIVER.equals(ThorProfile.defaultRecommendation(c)));
        Prefs.in.remove("gpu_driver");
        BuildConfig.NX_THOR_DRIVER = false; check(ThorProfile.defaultRecommendation(c)==null); BuildConfig.NX_THOR_DRIVER = true;
        File model = new File(c.dir, "gpu_model"); ThorProfile.gpuModel = model.getPath();
        for (String g : new String[] {"Adreno740v2", "Adreno610v1", "Adreno830v2", "Adreno 650"}) {   // any Adreno 6xx-8xx phone, whatever its model name: the same defaults
            java.nio.file.Files.write(model.toPath(), g.getBytes()); check(ThorProfile.bundledSelected(c,o) && ThorProfile.mainDefault().equals(ThorProfile.DRIVER));
            check(ThorProfile.DRIVER.equals(ThorProfile.defaultRecommendation(c)));
        }
        java.nio.file.Files.write(model.toPath(), "Adreno506v1".getBytes()); check(!ThorProfile.bundledSelected(c,o) && ThorProfile.mainDefault().isEmpty());   // no Turnip for a 5xx: the phone's own
        check(ThorProfile.defaultRecommendation(c)==null);
        java.nio.file.Files.write(model.toPath(), "garbage".getBytes()); check(ThorProfile.mainDefault().equals(ThorProfile.DRIVER)); model.delete();   // a name it cannot read counts
        File meta = new File(new File(c.dir, ThorProfile.OQ), "meta.json");
        File backup = new File(c.dir, ".replaced-Selected");
        check(backup.mkdir() && new File(backup, ".bundled").createNewFile());
        meta.delete(); ThorProfile.ensureBundled(c); check(GpuDriver.installs==7);   // but the picker's builds, a removed one back
        check(backup.isDirectory());   // a stamped backup is still recoverable
        resumeBeforeLauncher(c);
        new File(new File(c.dir, ThorProfile.DRIVER), "meta.json").delete();
        check(ThorProfile.defaultRecommendation(c)==null);
        int before = GpuDriver.installs;
        kgsl.delete(); meta.delete(); ThorProfile.ensureForPrepare(c, k); ThorProfile.ensureBundled(c);
        check(GpuDriver.installs==before && !ThorProfile.staleBundled(c));   // phones without an Adreno get none
    }
}'''
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / 'Fixture.java'
            file.write_text(src)
            subprocess.run(['javac', file], cwd=tmp, check=True)
            subprocess.run(['java', '-cp', tmp, 'Fixture'], cwd=tmp, check=True)

    def test_only_the_thor_lower_screen_moves_to_the_top(self):
        device = (JAVA / 'LowerScreenDevice.java').read_text()
        src = device + '''
class Lower {
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    public static void main(String[] args) {
        check(LowerScreenDevice.lowerScreen("AYN Thor", "thor", 4, "Screen-2", "Screen-1"));
        check(!LowerScreenDevice.lowerScreen("AYN Thor", "thor", 0, "Screen-2", "Screen-1"));
        check(!LowerScreenDevice.lowerScreen("AYN Thor", "thor", 5, "HDMI Screen", "Screen-1"));
        check(!LowerScreenDevice.lowerScreen("Pixel 8", "husky", 4, "Screen-2", "Screen-1"));
    }
}'''
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / 'Lower.java'
            file.write_text(src)
            subprocess.run(['javac', '-d', tmp, file], cwd=tmp, check=True)
            subprocess.run(['java', '-cp', tmp, 'dev.nxnative.android.Lower'], cwd=tmp, check=True)
