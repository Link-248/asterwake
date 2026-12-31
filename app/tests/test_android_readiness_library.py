"""ReadinessActivity's actual collection and report, with synthetic packs, profiles and phone facts."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

from app.tests import test_nsp as fx

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
PROFILES = [
    '0400AAAA00002000\tOne\t0\t\t0 main=' + '1' * 32 + '\trequired|extra|1|One feature: test;degraded|optional|1|Extra feature: test\tplayable',
    '0400AAAA00004000\tTwo\t0\t\t0 main=' + '1' * 32 + '\trequired|extra|2|Two feature: test\tplayable',
]

HARNESS = r"""
package dev.nxnative.android;
import java.io.*;
import java.nio.file.*;
import java.nio.charset.StandardCharsets;
import java.util.*;
class Library {
    static class Context { File getExternalFilesDir(Object ignored) { return new File("."); } }
    static class Build { static class VERSION { static int SDK_INT=34; } }
    static class DateUtils { static String getRelativeTimeSpanString(long time) { return "today"; } }
    static class Game {
        final String titleId, name, gameDir, packDir;
        static List<Game> games=new ArrayList<>();
        static List<Game> load(Context c) { return games; }
        Game(String name, String id) throws IOException {
            games.add(this);
            this.name=name; titleId=id; gameDir="game"+name; packDir="pack"+name;
            Path dir=Files.createDirectories(Path.of(packDir));
            String build="1".repeat(32);
            Files.writeString(dir.resolve("pack.tsv"), "format\t1\ntitle_id\t"+id+"\nname\tFixture\nversion\t0\ntarget\tandroid\n"
                +"modules\tmain\nromfs\tromfs\nbuild\tmain="+build+"\nsource_build\tmain="+build+"\n");
            Files.createFile(dir.resolve("main.patched.bin"));
            Files.createFile(Files.createDirectories(Path.of(gameDir,"exefs")).resolve("main.npdm"));
        }
    }
    static class GpuDriver {
        static class Info { File dir=new File("own"); String label() { return "own"; } }
        static boolean different;
        static String choice(Context c,String id) { return different ? "own" : null; }
        static Info selected(Context c) { return null; }
        static Info selected(Context c,String id) { return different ? new Info() : null; }
    }
    static class Prefs { static String recommendedDriver(Context c,String id) { return null; } }
    static class NxPlayback { static boolean only(Context c,String id,File f) { return false; } }
    static class PickedNup { static boolean is(Context c,String path) { return false; } static class Lost extends IOException {} }
    static class PackCheck { static String blocking(Context c,Pack p,File f) { return null; } }
    static class AppStorage { static File root(Context c) { return new File("."); } }
    static class Environment { static boolean isExternalStorageManager() { return true; } }
    static class GameFile {
        static boolean gone(boolean exists, boolean readable) { return !exists && readable; }
        static String goneText(String name) { return "gone"; }
    }
    static class Tx {
        static String s(String k, Object... args) { return k + (args.length==0 ? "" : Arrays.toString(args)); }
    }
    static double ramGib(Context c) { return 12; }
    static String header(Context c,String game) { return "report"; }
    static String advanced(Context c,String id,boolean own) { return ""; }
    static boolean broken;
    static List<Readiness.Check> phoneChecks(Context c) {
        return new ArrayList<>(List.of(new Readiness.Check("phone",broken ? Readiness.Status.FAIL : Readiness.Status.PASS,"",null)));
    }
    METHODS
    static void check(boolean v,String why) { if (!v) throw new AssertionError(why); }
    static int extra=1, optional=1;
    static Result run() { return run(false); }
    static Result run(boolean stale) {
        StringBuilder facts=new StringBuilder("gpu.name=device\nextra="+extra+"\noptional="+optional+"\n");
        for (Readiness.Req r:Readiness.HOST) facts.append(r.fact+"="+r.min+"\n");
        return collect(new Context(),facts.toString(),stale,null);
    }
    public static void main(String[] args) throws Exception {
        String one=Profile.all().get(0).titleId, two=Profile.all().get(1).titleId, generic="0400AAAA00006000";
        Profile.registry=new File("registry");
        Result r;
        switch (args[0]) {
        case "empty":
            r=run();
            check(r.sections.size()==2 && r.summary.contains("ready_no_games") && r.level==0,"empty library: "+r.summary);
            r=collect(new Context(),"error=driver",false,null);
            check(r.level==2 && r.summary.contains("ready_no_games"),"phone failure with no games");
            break;
        case "selected":
            new Game("Added",one);
            Files.writeString(Path.of("readiness-"+two+".txt"),"not mine");
            r=run();
            check(r.level==0 && r.sections.size()==3 && !r.report.contains(two) && !r.report.contains("not mine"),"unadded game counted");
            check(r.sections.get(2).heading.equals("Added") && r.report.contains("One feature"),"selected profile not checked");
            check(r.report.split("Vulkan 1.3 loader",-1).length==2,"host checks repeated");
            break;
        case "builds":
            new Game("Added",one);
            Game a=new Game("First",generic), b=new Game("Second",generic);
            Profile.register(new File(a.gameDir),generic,a.name,0,Map.of("main","1".repeat(32)));
            Path manifest=Path.of(b.packDir,"pack.tsv");
            Files.writeString(manifest,Files.readString(manifest).replace("1".repeat(32),"2".repeat(32)));
            check(Pack.profileFor(new File(a.packDir),generic)!=null && Pack.profileFor(new File(b.packDir),generic)==null,"fixture");
            Files.writeString(Path.of("readiness-"+generic+".txt"),"last probe");
            r=run();
            check(r.sections.size()==5 && r.sections.get(3).heading.equals("First") && r.sections.get(4).heading.equals("Second"),"missing build");
            check(r.report.split("last probe",-1).length==2 && r.report.split("home_game_files",-1).length==4,"each file and last start");
            check(!r.sections.get(3).checks.toString().contains("tatus"),"a game without a written profile marked as a problem");
            check(r.sections.get(4).checks.toString().contains("ready_unknown_build"),"unresolved build marked ready");
            check(r.level==1 && r.summary.contains("ready_game_counts[2, 0, 0, 1]"),"unknown games: "+r.summary);
            Files.move(Path.of(b.gameDir),Path.of("moved"));
            r=run();
            check(r.level==2 && r.summary.contains("ready_game_counts[2, 0, 1, 0]"),"file failure lost: "+r.summary);
            break;
        case "unprepared":
            Game fresh=new Game("New",generic);
            Files.delete(Path.of(fresh.packDir,"pack.tsv"));
            r=run();
            check(r.level==0 && r.summary.contains("ready_game_counts[1, 0, 0, 0]"),"a game not prepared yet counted as unknown: "+r.summary);
            break;
        case "driver":
            new Game("Other",two);
            check(run().level==2,"real failure");
            GpuDriver.different=true; r=run();
            check(r.level==1 && r.summary.contains("ready_game_counts[0, 0, 0, 1]"),"wrong driver judged");
            StringBuilder own=new StringBuilder("gpu.name=device\n");
            for (Readiness.Req row:Readiness.HOST) own.append(row.fact+"="+row.min+"\n");
            r=collect(new Context(),own.toString(),false,new GpuDriver.Info());
            check(r.level==2 && r.report.contains("own"),"evaluate the actual fallback driver");
            GpuDriver.different=false;
            check(run(true).level==1,"stale driver judged");
            r=collect(new Context(),"unchecked=timeout",false,null);
            check(r.level==1 && r.verdict.contains("ready_incomplete"),"unchecked driver judged");
            break;
        case "moved":
            extra=2;
            Game missing=new Game("Missing",generic);
            Files.move(Path.of(missing.gameDir),Path.of("moved"));
            r=run();
            check(r.level==2 && !r.summary.contains("ready_every_game"),"all clear with a missing game: "+r.summary);
            break;
        case "unrecognized":
            extra=2;
            Game odd=new Game("Different",one);
            Path p=Path.of(odd.packDir,"pack.tsv");
            Files.writeString(p,Files.readString(p).replace("1".repeat(32),"2".repeat(32)));
            r=run();
            check(r.level==1 && r.summary.contains("ready_game_counts[0, 0, 0, 1]"),"unknown build of known game: "+r.summary);
            break;
        case "limits":
            new Game("Less",one); optional=0; r=run();
            check(r.level==1 && r.summary.contains("ready_game_counts[0, 1, 0, 0]"),"warning lost: "+r.summary);
            break;
        case "localized":
            new Game("Broken",two); broken=true; r=run();
            check(!r.summary.contains("phone problem") && !r.summary.contains("game lacks"),"English sentence fragment: "+r.summary);
            check(r.summary.contains("ready_game_counts[0, 0, 1, 0]") && r.level==2,"failed game: "+r.summary);
        }
    }
}
"""


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Library(unittest.TestCase):
    def test_selected_builds(self):
        activity = (SRC / 'ReadinessActivity.java').read_text()
        methods = (activity[activity.index('    private static final class Section'):activity.index('    private void show(Result')]
                   + activity[activity.index('    static Readiness.Check gameFiles'):activity.index('    /** The report\'s first lines')]
                   + activity[activity.index('    private static String lastReports'):activity.index('    private static List<Readiness.Check> phoneChecks')])
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            compiler = fx.Launcher()
            compiler.dir = root
            table = '\\n'.join(p.replace('\t', '\\t') for p in PROFILES)
            compiler.STUB = re.sub(r'NX_PROFILES = "[^"]*"', lambda m: 'NX_PROFILES = "' + table + '"', compiler.STUB)
            compiler.compile_launcher()
            driver = root / 'Library.java'
            driver.write_text(HARNESS.replace('METHODS', re.sub(r'R.string\.(\w+)', r'"\1"', methods)))
            classes = str(root / 'classes')
            subprocess.run(['javac', '-cp', classes, '-d', classes, str(driver), str(SRC / 'Readiness.java')], check=True)
            for case in ('empty', 'selected', 'builds', 'unprepared', 'driver', 'moved', 'unrecognized', 'limits', 'localized'):
                with self.subTest(case=case):
                    here = root / case
                    here.mkdir()
                    p = subprocess.run(['java', '-cp', classes, 'dev.nxnative.android.Library', case], cwd=here, capture_output=True, text=True)
                    self.assertEqual(p.returncode, 0, p.stderr)


if __name__ == '__main__':
    unittest.main()
