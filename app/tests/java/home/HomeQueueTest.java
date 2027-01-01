package dev.nxnative.android.home;

import android.app.ActivityManager;
import android.app.Application;
import android.content.Context;
import dev.nxnative.android.base.App;
import dev.nxnative.android.library.*;
import dev.nxnative.android.home.GroupsHome.Item;
import java.io.File;
import java.nio.file.Files;
import java.util.List;

public class HomeQueueTest {
    static void restore() throws Exception {
        ActivityManager am = new ActivityManager();
        am.process.processName = "test:pack";
        am.process.importance = 100;
        Context c = new Context() {
            public Object getSystemService(String name) { return am; }
        };
        Game g = new Game("base", "Test", "game.nup", "pack");
        List<Game> cards = List.of(g);
        File job = new File("job.json").getAbsoluteFile();
        PrepareQueue.write(PrepareLine.queueFile(c), List.of(), job.getPath());
        assert StorageUi.busy(c, cards, g) != null : "missing job";
        Files.writeString(job.toPath(), "{\"format\":2,\"dump\":\"other.nup\"}");
        assert StorageUi.busy(c, cards, g) == null;
        assert StorageUi.busy(c, cards, null) != null;
        Files.writeString(job.toPath(), "{\"format\":2,\"dump\":\"game.nup\"}");
        assert StorageUi.busy(c, cards, g) != null;
    }

    static Job job(String title) {
        return Job.of(new File("job.json"), "{\"title_id\":\"" + title + "\"}");
    }

    static void labels() throws Exception {
        var distinguish = GroupsHome.class.getDeclaredMethod("distinguish", List.class);
        distinguish.setAccessible(true);
        var card = new GameGrid.TileInfo("Name", null, null);
        card.g = new Game("01F2000", "Name", "game", "a");
        Item a = new Item(null, card, "Name", "a");
        var preparing = new GameGrid.TileInfo("Name", null, null);
        Item b = new Item(null, preparing, "Name", "b");
        b.queued = job("04F2001");
        Item other = new Item(null, null, "Other", "c");
        List<Item> rows = List.of(b, other, a);
        distinguish.invoke(null, rows);
        assert a.displayName().equals("Name · Switch") && b.displayName().equals("Name · Switch 2");
        assert other.displayName().equals("Other");
        b.queued = job("01A2000");
        distinguish.invoke(null, rows);
        assert a.suffix.equals(" · F2000") && b.suffix.equals(" · A2000");
        b.queued = null;
        preparing.workJob = job("01F2001");
        distinguish.invoke(null, rows);
        assert a.suffix.equals(" · 2000") && b.suffix.equals(" · 2001");
        preparing.workJob = job(a.g.titleId);
        for (List<Item> order : List.of(rows, List.of(a, b))) {
            distinguish.invoke(null, order);
            assert a.suffix.equals(" · #1") && b.suffix.equals(" · #2");
        }
    }

    public static void main(String[] args) throws Exception {
        App.context = new Application();
        assert NxConvertUi.nxReason(96L << 20).contains("One compressed file inside the game expands to 96 MiB");
        labels();
        restore();
    }
}
