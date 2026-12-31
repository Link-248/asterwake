package dev.nxnative.android;

import java.util.List;

/** HomeWork on the JVM (app/tests/test_android_homework.py) */
public final class HomeWorkJvmTest {
    private static int checks;

    private static void check(boolean ok, String what) {
        checks++;
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        int[] active = {Ondevice.TILE_RUNNING, Ondevice.TILE_PAUSED, Ondevice.TILE_QUEUED, Ondevice.TILE_FAILED};
        for (boolean plays : new boolean[] {false, true}) for (int state : active) {
            check(HomeWork.lists(plays, true, -1, false), "a game whose job Home tells of is on the page: state " + state + ", plays " + plays);
            for (boolean asks : new boolean[] {false, true}) {
                boolean promises = HomeWork.says(state, plays, asks).name().endsWith("_PLAY");
                check(promises == (plays && !asks && state != Ondevice.TILE_FAILED), "\"You can play now\" exactly when Play starts it: state " + state + ", plays " + plays + ", asks " + asks);
            }
        }
        check(SkyPace.step(true, true, false, false) > 0, "the sky moves with nothing to prepare");
        check(SkyPace.step(true, true, false, true) > SkyPace.step(true, true, false, false), "it moves in fewer steps while a game is prepared");
        check(SkyPace.step(false, true, false, false) == 0 && SkyPace.step(true, false, false, false) == 0 && SkyPace.step(true, true, true, false) == 0, "it stands still unseen, without animations and in power saving");
        check(HomeWork.says(Ondevice.TILE_RUNNING, true, true) == HomeWork.Says.UPDATING, "an update that Play would ask about");
        check(HomeWork.says(Ondevice.TILE_RUNNING, false, true) == HomeWork.Says.GETTING_READY, "a first preparation");
        check(HomeWork.lists(true, false, 0, false), "an update that waits in the queue");
        check(HomeWork.lists(true, false, -1, true), "an update that waits for another game's job");
        check(HomeWork.lists(false, false, -1, false), "a game that needs preparing");
        check(!HomeWork.lists(true, false, -1, false), "a finished game");
        List<String> yours = List.of("yours"), work = List.of("yours", "ready");
        check(HomeWork.pages(6, 6, 2, 4, 0).equals(yours), "few games and nothing to do: no \"Getting ready\"");
        check(HomeWork.pages(6, 6, 2, 3, 1).equals(work), "few games, one waits");
        check(HomeWork.pages(0, 1, 0, 0, 1).equals(work), "the first game is being added");
        check(HomeWork.pages(0, 0, 0, 0, 0).isEmpty(), "no games");
        // "Recent" leaves the card in view: beside the last cover, or in a row of its own
        check(HomeWork.recent(3, 2, 150, 110, 300) == 4 && HomeWork.recent(4, 2, 150, 110, 300) == 6 && HomeWork.recent(2, 2, 200, 100, 520) == 4, "recent games beside the card");
        check(HomeWork.recent(3, 2, 200, 130, 300) == 1 && HomeWork.recent(2, 2, 200, 100, 9999) == 6 && HomeWork.recent(2, 2, 200, 100, 50) == 1, "one row, all, and no room at all");
        check(HomeWork.at(4, 3, 2) == 4 && HomeWork.at(5, 3, 2) == 6 && HomeWork.at(3, 2, 2) == 4 && HomeWork.at(4, 2, 2) == 4, "the card's place");
        check(HomeWork.pages(7, 7, 2, 4, 1).equals(List.of("recent", "new", "ready", "all")), "many games");
        check(HomeWork.comes(List.of("a", "b"), "b") == 1, "a game just added, under its own id");
        check(HomeWork.comes(List.of("adding", "queueb"), "b") == 1, "it waits behind another game that is being added");
        check(HomeWork.comes(List.of("a", "adding"), "b") == 1, "its entry before it has a card");
        check(HomeWork.comes(List.of("a"), "b") == -1, "not there yet: the page stays");
        check(HomeWork.opens(work, "ready", i -> true) == 1, "stays on \"Getting ready\"");
        List<String> busy = HomeWork.pages(8, 8, 2, 4, 2);
        check(HomeWork.opens(busy, "ready", i -> busy.get(i).equals("all")) == 2, "promoted game finished, two rows remain");
        check(HomeWork.opens(work, "ready", i -> i == 0) == 1, "small library with another update still waiting");
        check(HomeWork.opens(busy, "all", i -> i == 3) == 3, "the player left Getting ready");
        check(HomeWork.opens(busy, "new", i -> i == 0 || i == 3) == 0, "a newly played game moves to Recent");
        List<String> done = HomeWork.pages(8, 8, 2, 6, 0);
        check(HomeWork.opens(done, "ready", i -> done.get(i).equals("all")) == 2, "last job finished, follow its game");
        check(HomeWork.opens(yours, "ready", i -> true) == 0, "the last one finished: back to \"Your games\"");
        check(HomeWork.opens(yours, "ready", i -> false) == 0, "the same, its entry has another name now");
        check(HomeWork.opens(work, "yours", i -> true) == 0, "a preparation that starts does not change the page");
        System.out.println("ok " + checks);
    }
}
