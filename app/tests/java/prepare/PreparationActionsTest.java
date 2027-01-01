package dev.nxnative.android.prepare;

import android.app.Application;
import dev.nxnative.android.base.App;
import dev.nxnative.android.library.*;
import java.nio.file.Files;
import java.util.List;

public class PreparationActionsTest {
    public static void main(String[] args) throws Exception {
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
        a.save();
        assert !PreparationActions.idle(c, shown);
        assert PreparationActions.idle(c, a);
        PrepareQueue.write(PrepareLine.queueFile(c), List.of(a.file.getPath()), b.file.getPath(), path -> a.json());
        assert !PreparationActions.idle(c, a) && !PreparationActions.idle(c, b);
        assert Ondevice.queuedTurn(c, a) == 0 && Ondevice.queuedTurn(c, b) == -1;
        Files.delete(a.file.toPath());
        assert Ondevice.queuedTurn(c, a) == 0;
        Job replacement = Jobs.publish("first", "B");
        assert Ondevice.queuedTurn(c, a) == -1 && Ondevice.queuedTurn(c, replacement) == -1;
        PrepareQueue.write(PrepareLine.queueFile(c), List.of(), null);
        assert !PreparationActions.idle(c, a) && PreparationActions.idle(c, replacement);
    }
}
