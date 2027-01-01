package dev.nxnative.android.prepare;

import android.app.Application;
import dev.nxnative.android.base.App;
import dev.nxnative.android.library.*;
import java.nio.file.Files;
import java.util.List;
import java.io.File;
import static dev.nxnative.android.library.GameListProbe.*;

public class PreparationActionsTest {
    static void relink() throws Exception {
        Screen screen = new Screen();
        profiles();
        File moved = dump(new File("moved"), 2);
        File pack = FrontendTest.made(new File("pack"), FIX_TID, "65536", 3);
        Game card = new Game(FIX_TID, "Game", moved.getPath(), pack.getPath());
        Game.save(screen, List.of(card));
        var fields = new org.json.JSONObject().put("title_id", FIX_TID).put("version", 65536)
                .put("state", "done").put("pack", pack.getPath()).put("dump", "gone");
        File file = new File("job");
        Job finished = Job.of(file, fields.toString());
        assert PreparationActions.onGameCard(screen, finished, true, false);
        assert !PreparationActions.onGameCard(screen, finished, false, false);
        for (String state : List.of("running", "paused", "failed")) {
            fields.put("state", state);
            assert !PreparationActions.onGameCard(screen, Job.of(file, fields.toString()), true, true);
        }
        fields.put("state", "done").put("program", 1);
        assert !PreparationActions.onGameCard(screen, Job.of(file, fields.toString()), true, false);
        fields.put("dump", moved.getPath()).put("pack", "different");
        assert PreparationActions.onGameCard(screen, Job.of(file, fields.toString()), true, false);
        fields.put("program", 0);
        assert !PreparationActions.onGameCard(screen, Job.of(file, fields.toString()), true, false);
        for (Game other : List.of(new Game("other", "Other", moved.getPath(), pack.getPath()),
                new Game(FIX_TID, "Gone", "detached", pack.getPath()),
                new Game(FIX_TID, "Other", moved.getPath(), "other-pack"))) {
            Game.save(screen, List.of(other));
            assert !PreparationActions.onGameCard(screen, finished, true, false);
        }
    }

    public static void main(String[] args) throws Exception {
        relink();
        var c = App.context = new Application();
        var actions = new PreparationActions();
        Job a = Jobs.publish("first", "A"), b = Jobs.publish("second", "A");
        Job shown = Job.read(a.file);
        assert actions.accept(a, 1000);
        assert !actions.accept(shown, 1499) && actions.accept(shown, 1500);
        assert actions.accept(b, 1501);
        assert PreparationActions.idle(c, shown);
        assert PreparationActions.pausable(a, true) && !PreparationActions.pausable(a, false);
        for (String reason : List.of("user", "storage", "timeout", "battery", "charger", "game")) {
            a.state("paused", reason, null);
            assert PreparationActions.pausable(a, true) == !List.of("user", "storage", "timeout").contains(reason);
        }
        a.state("paused", "user", null);
        a.save();
        assert PreparationActions.resume(a, a.file, a.version(), a.titleId()).sameRequest(a);
        assert PreparationActions.resume(a, a.file, a.version() + 1, a.titleId()) == null;
        assert PreparationActions.resume(a, a.file, a.version(), "other") == null;
        assert PreparationActions.resume(a, b.file, a.version(), a.titleId()) == null;
        Job changed = Job.read(a.file);
        changed.state("paused", "storage", null);
        changed.save();
        assert PreparationActions.resume(a, a.file, a.version(), a.titleId()) == null;
        a.save();
        assert !PreparationActions.idle(c, shown);
        assert PreparationActions.idle(c, a);
        PrepareQueue.write(PrepareLine.queueFile(c), List.of(a.file.getPath()), b.file.getPath(), path -> a.json());
        assert !PreparationActions.idle(c, a) && !PreparationActions.idle(c, b);
        assert Ondevice.queuedTurn(c, a) == 0 && Ondevice.queuedTurn(c, b) == -1;
        Files.delete(a.file.toPath());
        assert Ondevice.queuedTurn(c, a) == 0;
        Job replacement = Jobs.publish("first", "B");
        assert PreparationActions.resume(a, a.file, a.version(), a.titleId()) == null;
        assert Ondevice.queuedTurn(c, a) == -1 && Ondevice.queuedTurn(c, replacement) == -1;
        PrepareQueue.write(PrepareLine.queueFile(c), List.of(), null);
        assert !PreparationActions.idle(c, a) && PreparationActions.idle(c, replacement);
    }
}
