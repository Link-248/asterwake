package dev.nxnative.android.settings;

import android.app.Application;
import android.content.*;
import dev.nxnative.android.base.App;
import java.util.*;
import static dev.nxnative.android.settings.Prefs.*;

public class TextureTest {
    static final Context c = App.context = new Application();
    static final SharedPreferences prefs = of(c);
    static final Error stop = new Error();

    /** Simulate process death immediately after the first write. */
    static void firstWrite(Runnable action, String on, String levels) {
        c.afterCommit("launcher", () -> { throw stop; });
        try { action.run(); throw new AssertionError("no commit"); }
        catch (Error e) { if (e != stop) throw e; }
        finally { c.afterCommit("launcher", () -> {}); }
        assert Objects.equals(on, AdvancedSettings.own(c, "DM_VK_TEX_SOFT", "g"));
        assert Objects.equals(levels, AdvancedSettings.own(c, "DM_VK_TEX_SOFT_LEVELS", "g"));
    }

    static void advice(int recommended, boolean saver, boolean detail, String... extra) {
        var before = prefs.getAll();
        MemoryDefaults tip = memoryDefaults(c, "g", recommended, List.of(extra));
        assert (tip != null) == (saver || detail) : before;
        assert tip == null || tip.saver == saver && tip.detail == detail;
        assert prefs.getAll().equals(before);
    }

    public static void main(String[] args) {
        ramSaverLevel(c, "g", 0);
        if (texDetail(c, "g") != 0) throw new AssertionError("automatic full");
        ramSaverLevel(c, "g", 2);
        if (texDetail(c, "g") != 2 || ownTexDetail(c, "g")) throw new AssertionError("automatic Strong");
        advice(2, false, false);
        if (texDetail("g", 2, "0", null) != 0 || texDetail("g", 2, null, "1") != 1 ||
                texDetail("g", 2, "1", null) != 2 || texDetail("g", 1, null, "2") != 0 ||
                texDetail("g", 1, "0.0", null) != 0 || texDetail("g", 2, null, "1.0") != 1 ||
                texDetail("g", textureNumber("2 # strong"), null, null) != 2 ||
                texDetail("g", 0, "", "") != 0 || texDetail("g", 2, "", "0") != 1)
            throw new AssertionError("run overrides");
        if (!softOfferBlocked("g", 1, List.of("DM_VK_TEX_SOFT=0")) ||
                !softOfferBlocked("g", 0, List.of("DM_VK_RAM_SAVER=2")) ||
                softOfferBlocked("g", 2, List.of("DM_VK_RAM_SAVER=2", "DM_VK_RAM_SAVER=1")))
            throw new AssertionError("next launch overrides");
        ramSaverLevel(c, "g", 1);
        if (texDetail(c, "g") != 0) throw new AssertionError("ordinary saver");
        advice(1, false, false);
        advice(2, true, false);
        advice(2, false, false, "DM_VK_RAM_SAVER=1");
        firstWrite(() -> texDetail(c, "g", 0), "0", null);
        advice(2, true, true);
        advice(1, false, false);
        advice(2, false, false, "DM_VK_TEX_SOFT=0");
        prefs.edit().putString("adv:DM_VK_TEX_SOFT", "0").commit();
        advice(2, false, false);
        prefs.edit().remove("adv:DM_VK_TEX_SOFT").commit();
        ramSaverLevel(c, "g", 2);
        advice(2, false, true);
        firstWrite(() -> texDetail(c, "g", 1), "1", "1");
        advice(2, false, true);
        ramSaverLevel(c, "g", 1);
        firstWrite(() -> texDetail(c, "g", 2), "1", "2");
        advice(2, true, false);
        firstWrite(() -> texDetail(c, "g", null), null, null);
        ramSaverLevel(c, "g", null);
        prefs.edit().putBoolean("ram_saver_strong@g", true).commit();
        firstWrite(() -> ramSaverLevel(c, "g"), "1", "2");
        if (prefs.contains("ram_saver_strong@g") || !prefs.getBoolean("ram_saver2@g", false)) throw new AssertionError("migration");
        advice(2, true, false);
        for (int hold : new int[]{0, 1}) {
            prefs.edit().putInt("scene_hold@g", hold).putInt("scene_hold@other", 1 - hold)
                    .putInt("op_mode@g", hold + 1).putInt("dlss_mode@g", 2).commit();
            firstWrite(() -> resetGame(c, "g"), null, null);
            if (prefs.contains("scene_hold@g") || prefs.contains("op_mode@g") || prefs.contains("dlss_mode@g") ||
                    !Objects.equals(prefs.getAll().get("scene_hold@other"), 1 - hold))
                throw new AssertionError("picture after reset " + prefs.getAll());
        }
        if (prefs.contains("ram_saver2@g")) throw new AssertionError("reset");
        firstWrite(() -> texDetail(c, "g", 0), "0", null);
        ramSaverLevel(c, "g", 2);
        if (texDetail(c, "g") != 0) throw new AssertionError("explicit full on Strong");
        prefs.edit().putBoolean("ram_saver_strong@g", true).commit();
        firstWrite(() -> ramSaverLevel(c, "g"), "0", null);
    }
}
