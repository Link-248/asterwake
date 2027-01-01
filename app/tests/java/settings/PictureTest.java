package dev.nxnative.android.settings;

import dev.nxnative.android.base.*;
import dev.nxnative.android.R;
import android.content.Context;
import java.nio.file.*;

public class PictureTest {
    static void check(Context c, String id, int start, int selected, boolean room) {
        int choice = Prefs.sizeChoice(c, id);
        String[] labels = SettingLabels.pictureSizes(c, id);
        assert Prefs.sizeDefault(c, id) == start;
        assert SettingLabels.pictureSizeDefault(c, id).equals(Tx.s(R.string.game_default_value, labels[start]));
        assert (choice < 0 ? start : choice) == selected;
        assert SettingLabels.pictureSizeNote(c, id).equals(Tx.s(room ? R.string.game_size_room : R.string.game_size_note));
    }

    public static void main(String[] args) throws Exception {
        Context c = App.context = new android.app.Application();
        String id = "0400000000AB0000";
        Path note = Prefs.autoNote(c, id).toPath();
        check(c, id, 1, 1, false);
        Files.writeString(note, "7 1 0 0");
        check(c, id, 1, 1, false);
        Files.writeString(note, "7 1 1 1 0 518400 60 0 2 1");
        check(c, id, 2, 2, false);
        Prefs.sizeChoice(c, id, 1);
        check(c, id, 2, 1, false);
        Prefs.sizeChoice(c, id, 0);
        check(c, id, 2, 0, false);
        Prefs.sizeChoice(c, id, -1);
        Files.writeString(note, "7 1 1 1 3686400 2073600 60 0 2 2");
        check(c, id, 1, 1, true);
        check(c, "0100000000AB0000", 0, 0, false);
        for (int m : new int[]{0, 1, 2, 4}) {
            Setting.UPSCALER.set(c, id, m);
            assert GameUpscaler.screenDefaultLabel(c, id).equals(Tx.s(R.string.game_same_as_game));
        }
        for (int sc : new int[]{4, 1}) {
            Setting.SCREEN_SCALING.set(c, id, sc);
            assert GameUpscaler.screen(c, id) == sc && DlssTune.screenValid(Setting.SCREEN_SCALING.chosen(c, id));
        }
        Setting.SCREEN_SCALING.set(c, id, null);
        Setting.UPSCALER.set(c, id, 3);
        assert GameUpscaler.screenDefaultLabel(c, id).contains("Bilinear");
    }
}
