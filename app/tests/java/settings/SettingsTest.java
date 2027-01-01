package dev.nxnative.android.settings;

import android.app.Application;
import android.content.Context;
import android.content.SharedPreferences;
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

    static void textures() {
        ramSaverLevel(c, "g", 0);
        if (texDetail(c, "g") != 0) throw new AssertionError("automatic full");
        ramSaverLevel(c, "g", 2);
        if (texDetail(c, "g") != 2 || ownTexDetail(c, "g")) throw new AssertionError("automatic Strong");
        advice(2, false, false);
        if (texDetail("g", 2, "0", null) != 0 || texDetail("g", 2, null, "1") != 1 ||
                texDetail("g", 2, "1", null) != 2 || texDetail("g", 1, null, "2") != 2 || texDetail("g", 1, null, null) != 1 ||
                texDetail("g", 1, "0.0", null) != 0 || texDetail("g", 2, null, "1.0") != 1 ||
                texDetail("g", textureNumber("2 # strong"), null, null) != 2 ||
                texDetail("g", 0, "", "") != 0 || texDetail("g", 2, "", "0") != 1)
            throw new AssertionError("run overrides");
        if (!softOfferBlocked("g", 1, List.of("DM_VK_TEX_SOFT=0")) ||
                !softOfferBlocked("g", 0, List.of("DM_VK_RAM_SAVER=2")) ||
                !softOfferBlocked("g", 0, List.of("DM_VK_RAM_SAVER=1")) ||
                softOfferBlocked("g", 2, List.of("DM_VK_RAM_SAVER=2", "DM_VK_RAM_SAVER=0")))
            throw new AssertionError("next launch overrides");
        ramSaverLevel(c, "g", 1);
        if (texDetail(c, "g") != 1 || ownTexDetail(c, "g")) throw new AssertionError("ordinary saver");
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

    /** Android closes a game for memory: RAM saver comes on, and Strong if it was on. One run told of twice counts once. */
    static void memoryKills() {
        c.processes.totalMem = 15L << 30;
        int[] levels = {1, 1, 2, 2};
        String[] runs = {"1.1", "1.1", "2.9", "3.9"};
        assert ramSaverLevel(c, "k") == 0;
        for (int i = 0; i < runs.length; i++) {
            memoryKilled(c, "k", runs[i]);
            assert ramSaverLevel(c, "k") == levels[i] : runs[i];
        }
        resetGame(c, "k");
        assert ramSaverLevel(c, "k") == 0;
        memoryKilled(c, null, "4.9");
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
        textures();
        memoryKills();
    }
}
