package dev.nxnative.android.library;

import dev.nxnative.android.FrontendLaunch;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Profile;
import java.io.File;
import java.nio.file.*;
import java.util.List;
import static dev.nxnative.android.library.GameListProbe.*;

public class FrontendTest {
    public static File made(File dir, String id, String version, int sdk) throws Exception {
        pack(dir, id, version, "main=" + id(2), "sdk=" + id(sdk));
        write(new File(dir, "shaders/v-c0ffee000001/dmsh_vk.lib"), library(id, 3));
        for (String m : List.of("main", "sdk")) {
            write(new File(dir, m + ".android.key"), "ok");
            write(new File(dir, m + ".fixups.tsv"), "");
        }
        return dir;
    }

    public static void main(String[] args) throws Exception {
        Screen a = new Screen();
        profiles();
        File root = new File(".").getCanonicalFile();
        Profile.registry = new File(root, "registry");
        File plain = dump(new File(root, "plain"), 2), pair = dump(new File(root, "pair"), 2);
        File collection = dump(new File(root, "collection"), 2);
        String p1 = "0400000000AB0001";
        version(new File(pair, "base/program/1"), p1, 16, true);
        version(new File(collection, "base/program/1"), "0100000000AB0001", 17, true);
        File packDir = made(AppStorage.pack(a, FIX_TID), FIX_TID, "65536", 3);
        Game g = new Game(FIX_TID, "Fixture", pair.getPath(), packDir.getPath());
        Game.save(a, List.of(g));
        assert Edition.offered(g) && Game.key(g).equals(Game.key(plain.getPath(), FIX_TID));
        assert !Edition.chosen(a, FIX_TID);
        Edition.set(a, FIX_TID, true);
        assert Edition.forPlay(a, g) == null && Edition.settings(a, g).titleId.equals(p1);
        File second = made(AppStorage.pack(a, p1), p1, "0", 3);
        Files.writeString(new File(second, "pack.tsv").toPath(), "program\t1\napplication\t" + FIX_TID + "\n", StandardOpenOption.APPEND);
        assert Pack.read(second).saveId(p1).equals(FIX_TID);
        Game edition = Edition.forPlay(a, g);
        assert edition != null && edition.titleId.equals(p1);
        a.getSharedPreferences("play_time", 0).edit().putLong(p1, 53000L).putLong(FIX_TID, 29000L).apply();
        assert Edition.extraPlayedMs(a, g, edition) == 53000;
        assert Edition.extraPlayedMs(a, edition, edition) == 0;
        Edition.set(a, FIX_TID, false);
        assert Edition.settings(a, g) == g && Edition.extraPlayedMs(a, g, g) + Prefs.playedMs(a, FIX_TID) == 82000;
        for (File f : List.of(plain, collection)) {
            Game sibling = new Game(FIX_TID, "Other", f.getPath(), g.packDir);
            assert Edition.extraPlayedMs(a, sibling, sibling) == 0;
            Game ready = FrontendLaunch.ready(a, f, FIX_TID, true);
            assert ready != null && ready.gameDir.equals(f.getPath());
            assert Game.sameList(Game.load(a), List.of(g));
        }
        Game.touch(a, g);
        assert Game.load(a).get(0).used > 0;
        assert SaveWork.take(FIX_TID);
        assert FrontendLaunch.ready(a, pair, FIX_TID, true) == null;
        SaveWork.give(FIX_TID);
        assert FrontendLaunch.ready(a, pair, FIX_TID, true) != null;
        Files.delete(new File(packDir, "pack.tsv").toPath());
        assert FrontendLaunch.ready(a, pair, FIX_TID, false) == null;
        Game.save(a, List.of());
        String two = "0100000000AF0000";
        File old = new File(root, "old"), newer = new File(root, "newer");
        version(new File(old, "base"), two, 2, true);
        version(new File(newer, "updates/65536"), two, 2, true);
        write(new File(newer, "updates/65536/exefs/sdk"), nso(4, 4096));
        File pack = made(AppStorage.pack(a, two), two, "65536", 4);
        assert FrontendLaunch.ready(a, newer, two, true) != null;
        assert Game.ready(Game.load(a).get(0));
        made(pack, two, "0", 3);
        assert FrontendLaunch.ready(a, old, two, false) != null;
        List<Game> games = Game.load(a);
        assert games.size() == 1 && games.get(0).gameDir.equals(newer.getPath()) && games.get(0).used == 0;
    }
}
