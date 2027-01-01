package dev.nxnative.android.settings;

import android.app.Application;
import android.content.Context;
import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.Native;
import dev.nxnative.android.base.App;
import java.util.*;
import static dev.nxnative.android.settings.Setting.*;
import static dev.nxnative.android.settings.Prefs.*;

public class SettingsTest {
    static final Context c = App.context = new Application();

    static <T> void inherit(Setting<T> s, T global, T own) {
        s.set(c, global);
        assert s.get(c, "a").equals(global);
        s.set(c, "a", own);
        assert s.get(c, "a").equals(own) && s.get(c, "b").equals(global);
        s.set(c, "a", null);
        assert s.get(c, "a").equals(global);
    }

    static void editions(String manual) {
        CONSOLE_MODE.set(c, "a", 1);
        VOLUME.set(c, "a", 40);
        VOLUME.set(c, "e", 70);
        carry(c, "a", "e");
        assert CONSOLE_MODE.chosen(c, "e") == 1 && VOLUME.chosen(c, "e") == 70 && VOLUME.chosen(c, "a") == 40;
        CONSOLE_MODE.set(c, "e", null);
        carry(c, "a", "e");
        assert CONSOLE_MODE.chosen(c, "e") == null;
        CONSOLE_MODE.set(c, manual, 1);
        VOLUME.set(c, manual, 40);
        carry(c, manual, "edition");
        assert CONSOLE_MODE.chosen(c, "edition") == null && VOLUME.chosen(c, "edition") == 40;
        carried(c, "b");
        VOLUME.set(c, "b", 10);
        carry(c, "b", "f");
        assert VOLUME.chosen(c, "f") == null;
    }

    static void limits(Profile p) {
        String id = p.titleId;
        assert !FrameLimit.usesLimit(c, id, false);
        for (boolean own : new boolean[]{false, true}) {
            ownRate(c, id, own);
            for (int v : new int[]{45, 30, 40, 0}) {
                assert FrameLimit.usesLimit(c, id, true);
                assert Arrays.equals(FrameLimit.rates(c, id, true), new int[]{0, 45, 40, 30, 20});
                FrameLimit.select(c, id, v, true, false);
                assert Native.live == (v == 0 ? 60 : v) && FPS_CAP.chosen(c, id) == Native.live;
            }
        }
        assert FrameLimit.usesLimit(c, id, false);
        FrameLimit.select(c, id, 0, false, false);
        assert Native.live == 0 && FPS_CAP.chosen(c, id) == null;
        ownRate(c, id, false);
        p.decoupled = true;
        FrameLimit.select(c, id, 0, false, false);
        assert Native.live == 60 && FPS_CAP.chosen(c, id) == 0 && paceLabel(id, 0).equals("60 fps");
        p.decoupled = false;
        p.fpsProfileCaps = new int[]{30, 60};
        assert limited(id);
        assert FrameLimit.choice(1, true, p.fpsProfileCaps) == 30;
        assert Arrays.equals(FrameLimit.rates(c, id, false), p.fpsProfileCaps);
        fpsCap(c, id, FrameLimit.choice(3, true, p.fpsProfileCaps));
        assert paceCap(c, id) == 0 && paceLabel(id, 0).equals("The game's own");
        Native.live = 0;
        for (String status : List.of("0 0 0 0", "-1 0 0", "0 0 30 30")) {
            Native.status = status;
            boolean active = status.endsWith("30");
            for (int v : new int[]{60, 30}) {
                FrameLimit.select(c, id, v, false, false);
                assert paceCap(c, id) == v && Native.live == (active ? v : 0);
                assert FrameLimit.pending(c, id, paceCap(c, id), active ? 30 : 0) == !active;
            }
        }
        p.fpsLimit = 30;
        fpsCap(c, id, 0);
        assert paceCap(c, id) == 60;
        fpsCap(c, id, FrameLimit.choice(0, true, p.fpsProfileCaps));
        assert FPS_CAP.chosen(c, id) == null && paceCap(c, id) == 30;
        p.fpsProfileCaps = new int[0];
        assert limited(id) && paceLabel(id, 0).equals("Uncapped");
        p.fpsLimit = 0;
        assert !limited(id);
    }

    public static void main(String[] args) {
        BuildConfig.NX_PROFILES = "A".repeat(16) + "\tFixture\t0\tunknown\t0";
        inherit(ROTATION, true, false);
        inherit(TOUCH_CONTROLS, 1, 2);
        inherit(PANEL_BUTTON, 1, 3);
        inherit(BUTTON_MAP, "global", "local");
        inherit(XBOX_LABELS, 1, 2);
        Profile p = Profile.first();
        editions(p.titleId);
        limits(p);
    }
}
