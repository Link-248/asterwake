package dev.nxnative.android.home;

import android.os.Environment;
import dev.nxnative.android.MainActivity;
import dev.nxnative.android.base.App;
import dev.nxnative.android.library.Game;

public class RelinkTest {
    public static void main(String[] args) {
        App.context = new android.app.Application();
        MainActivity screen = new MainActivity();
        AddGames add = new AddGames(screen);
        Game first = new Game("040074A01BF12000", "One", "first.nup", "first");
        Game next = new Game("040074A01BF12000", "Two", "folder", "next");
        for (boolean all : new boolean[]{false, true}) {
            Environment.manager = all;
            add.relink(first);
            assert screen.request == (all ? MainActivity.RELINK_NUP : MainActivity.RELINK_NUP_HERE);
            Game opening = add.takeRelink();
            assert add.takeRelink() == null;
            add.relink(next);
            assert opening == first;
            assert add.takeRelink() == (all ? next : null);
            assert add.takeRelink() == null;
        }
    }
}
