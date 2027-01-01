package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.PackService;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Profile;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.zip.*;
import static dev.nxnative.android.library.GameListProbe.*;

public class ProgramsTest {
    static final String app = "0100000000CB0000";
    static final File dump = new File("dump").getAbsoluteFile();

    static String title(int n) { return (n == 7 ? "04" : "01") + "00000000CB000" + n; }

    static List<Integer> programs(Screen c, Job parent) {
        return PackService.otherPrograms(c, dump, parent).stream().map(Job::program).toList();
    }

    public static void main(String[] args) throws Exception {
        Screen c = new Screen();
        Profile.registry = new File("registry");
        File tools = new File("assets/pack/tools.zip");
        tools.getParentFile().mkdirs();
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(tools))) {
            for (int n = 0; n <= 8; n++) {
                BuildConfig.NX_PROFILES += title(n) + "\tFixture\t0\tunknown\t0 main=" + id(n) + " sdk=" + id(3) + "\n";
                if (n == 4) continue;
                z.putNextEntry(new ZipEntry("titles/" + title(n) + "/game.tsv"));
                z.closeEntry();
            }
        }
        version(new File(dump, "base"), app, 0, true);
        List<Job> saved = new ArrayList<>();
        for (int n = 1; n <= 8; n++) {
            String id = title(n);
            File dir = new File(dump, "base/program/" + n);
            version(dir, id, n, true);
            byte[] meta = npdm(id);
            meta[12] = 1;
            write(new File(dir, "exefs/main.npdm"), meta);
            if (n >= 7) continue;
            DumpCheck.Result r = DumpCheck.check(dump, true, false, n);
            assert r.ok() : r.error;
            File pd = AppStorage.pack(c, id);
            pack(pd, id, "0", "main=" + id(n), "sdk=" + id(3));
            Files.writeString(new File(pd, "pack.tsv").toPath(), "program\t" + n + "\napplication\t" + app
                    + "\nsource_build\tmain=" + id(n) + "\nsource_build\tsdk=" + id(3) + (n == 6 ? "\n" : "\nmade_by\tapp old\n"), StandardOpenOption.APPEND);
            write(new File(pd, "shaders/v-" + BuildConfig.NX_DMSH_VK_CHAIN + "/dmsh_vk.lib"), library(id, 3));
            if (n == 3) {   // its finished shaders are recognised, so a new search may run over them (LayerGuard.keepsGood)
                write(new File(Pack.libraryOf(pd).getParentFile(), "inputs.tsv"), "# 1 (prepare/shaders/dmsh_chain.py inputs)\n");
                write(new File(c.getNoBackupFilesDir(), "shader-index/" + id + "/a.tsv"), "x\n");
            }
            for (String module : List.of("main", "sdk")) {
                write(new File(pd, module + ".android.key"), "stale");
                write(new File(pd, module + ".fixups.tsv"), "");
            }
            Profile profile = Pack.profileFor(pd, id);
            assert profile != null : id;
            if (profile.generated) {
                File title = new File(profile.gamesDir, id);
                write(new File(title, "split.tsv"), "game\t" + id + "\ninputs\t123456abcdef\ncount\t3\nsearch\t" + (n == 3 ? "old" : BuildConfig.NX_SEARCH_VERSION) + "\n");
                if (n != 2) write(new File(Pack.libraryOf(pd).getParent(), "source-programs.rule"), "5");
                write(new File(title, "game.tsv"), "fixture");
                if (n >= 2 && n <= 5) for (String module : List.of("main", "sdk")) {
                    String folder = "titles/" + id + "/";
                    String key = RewriteKey.key(Map.of(folder + "game.tsv", "fixture".getBytes()), BuildConfig.NX_CODE_VERSION,
                            folder, module, digest -> digest.update(Files.readAllBytes(new File(dir, "exefs/" + module).toPath())));
                    write(new File(pd, module + ".android.key"), key);
                }
            }
            if (n == 6) continue;
            Job j = Job.create(r, pd);
            j.state("done", "", "");
            j.save();
            saved.add(j);
        }
        Job parent = Jobs.create("main", app);
        Prefs.gameEnv(c, title(2), "DM_VK_PARTS=1");
        List<Integer> home = programs(c, null);
        assert home.equals(List.of(1, 2, 3)) : home;
        for (Job j : saved) assert Job.read(j.file).state().equals("done");
        android.os.StatFs.free = 0;
        assert programs(c, null).isEmpty();
        android.os.StatFs.free = 1L << 40;
        String key = Prefs.gameKey("shader_update_dismissed", title(1));
        Prefs.of(c).edit().putString(key, BuildConfig.NX_DMSH_VK_CHAIN).apply();
        assert programs(c, null).isEmpty();
        Prefs.of(c).edit().remove(key).apply();
        for (String state : List.of("failed", "paused", "done")) {
            for (Job j : saved) {
                j.state(state, "", "");
                j.save();
            }
            if (!state.equals("done")) assert programs(c, null).isEmpty() : state;
        }
        assert programs(c, parent).equals(List.of(1, 2, 3, 8));
        for (int n : home) {
            Job j = Job.read(saved.get(n - 1).file);
            assert j.automatic() && j.renewsCode() == (n == 1) && j.keepsShaders() == (n != 3);
            assert j.stepState("identify").equals("done") && j.stepState("rewrite").equals(n == 1 ? "pending" : "done");
            assert j.stepState("split").equals(n == 1 ? "done" : "pending");
            assert j.stepState("shaders").equals(n == 3 ? "pending" : "done");
        }
    }
}
