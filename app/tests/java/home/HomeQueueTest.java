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

    static void order() throws Exception {
        Screen screen = new Screen();
        var cards = new java.util.ArrayList<Item>();
        for (int i = 0; i < 7; i++) {
            String id = Integer.toString(i);
            var info = new GameGrid.TileInfo(id, null, null);
            File file = new File("game" + id);
            assert file.createNewFile() && file.setLastModified(i == 1 ? 90000 : 10000);
            info.g = new Game(id, "Game", file.getPath(), "pack" + id, 10 - i);
            info.editionMs = i;
            cards.add(new Item(null, info, i == 1 ? "A" : "B" + id, id));
        }
        Item queued = new Item(null, null, "File", "queue");
        for (int count : List.of(2, 6, 7)) {
            List<Item> all = cards.subList(0, count);
            for (int sort = 0; sort < 4; sort++) {
                List<Item> sorted = HomeCards.sorted(all, java.util.Comparator.comparing(i -> i.name), screen, sort);
                int first = sort == HomeCards.MOST_PLAYED ? count - 1 : sort == HomeCards.LAST_PLAYED ? 0 : 1;
                assert sorted.get(0).id.equals(Integer.toString(first));
                List<Item> yours = HomeCards.yours(all, sorted, List.of(queued), true);
                assert yours.get(0).id.equals(sorted.get(0).id) && yours.get(count).g == null;
                assert HomeCards.yours(all, sorted, List.of(queued), false).get(0).id.equals("0");
            }
        }
        Item i = cards.get(0);
        i.ti.prep = false;
        GroupsHome.asks(i.g, true);
        assert !HomeCards.waiting(i);
        i.ti.prep = null;
        i.turn = 1;
        assert !HomeCards.waiting(i);
        HomeCards.retain(cards.subList(1, cards.size()));
        assert HomeCards.waiting(i) && !GroupsHome.asks(i.g) && GroupsHome.needsPreparing(i.g);
        Job first = Jobs.create("left", "same"), second = Jobs.create("right", "same");
        assert !HomeCards.key(first).equals(HomeCards.key(second));
        for (Job j : List.of(first, second)) {
            Game g = HomeCards.game(j);
            assert g.gameDir.equals(j.dump().getPath()) && g.packDir.equals(j.pack().getPath()) && g.name.equals(j.name());
        }
    }

    static void progress() {
        android.os.SystemClock.freeze();
        int[] visits = new int[65];
        Screen screen = new Screen();
        CardUpdates<Integer> poll = new CardUpdates<>(new android.os.Handler(), batch -> {
            if (!screen.active || batch.isEmpty()) return false;
            for (int i : batch.keySet()) visits[i]++;
            return true;
        });
        Game g = new Game("01", "Game", "file", "pack");
        for (int i = 0; i < 64; i++) {
            poll.watch(i, g);
            android.os.SystemClock.advance(10);
        }
        for (int i = 0; i < 64; i++) assert visits[i] == 1;
        android.os.SystemClock.advance(1360);
        for (int i = 0; i < 64; i++) assert visits[i] == 2;
        screen.active = false;
        poll.tick();
        poll.watch(64, g);
        android.os.SystemClock.advance(4000);
        assert visits[64] == 0;
        screen.active = true;
        poll.tick();
        assert visits[64] == 1;
        poll.clear();
        android.os.SystemClock.advance(4000);
        assert visits[64] == 1 && !poll.contains(64);
    }

    public static void main(String[] args) throws Exception {
        App.context = new Application();
        assert NxConvertUi.nxReason(96L << 20).contains("One compressed file inside the game expands to 96 MiB");
        labels();
        order();
        progress();
        restore();
    }
}
