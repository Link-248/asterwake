package dev.nxnative.android.home;

import android.content.Context;
import dev.nxnative.android.home.GroupsHome.Item;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.settings.Prefs;
import java.io.File;
import java.util.*;

/** Ordering and remembered card state across Home rebuilds. */
final class HomeCards {
    private HomeCards() {}

    static final int NAME = 0, MOST_PLAYED = 1, LAST_PLAYED = 2, NEWEST = 3;
    static final Map<String, Boolean> PREP = new HashMap<>();
    static final Map<String, Boolean> ASKS = new HashMap<>();

    static void retain(List<Item> all) {
        Set<String> cards = new HashSet<>();
        for (Item i : all) cards.add(i.g.orderId());
        PREP.keySet().retainAll(cards);   // a game that is removed and added again has nothing to play yet
        ASKS.keySet().retainAll(cards);
    }

    /** A game that has to be prepared before it can be played. One that only gets an update stays where it is, and is listed as getting ready besides (updating). */
    static boolean waiting(Item i) {
        if (i.g == null) return true;
        if (i.ti.prep != null) PREP.put(i.g.orderId(), i.ti.prep);
        Boolean known = PREP.get(i.g.orderId());
        return known != null ? known : i.ti.work || i.turn >= 0;
    }

    static String key(Job j) { return j.file.getPath() + "@" + j.created(); }

    static Game game(Job job) { return new Game(job.titleId(), job.name(), job.dump().getPath(), job.pack().getPath()); }

    static long playedMs(Context a, Item i) { return Prefs.playedMs(a, i.g.titleId) + i.ti.editionMs; }

    private static Comparator<Item> by(Comparator<Item> name, Context a, int order) {
        return switch (order) {
            case MOST_PLAYED -> Comparator.comparingLong((Item i) -> playedMs(a, i)).reversed().thenComparing(name);
            case LAST_PLAYED -> Comparator.comparingLong((Item i) -> i.g.used).reversed().thenComparing(name);
            case NEWEST -> {
                Map<String, Long> since = new HashMap<>();   // read once: a file's date must not change while they are being sorted
                yield Comparator.comparingLong((Item i) -> since.computeIfAbsent(i.id, x -> new File(i.g.gameDir).lastModified())).reversed().thenComparing(name);
            }
            default -> name;
        };
    }

    static List<Item> sorted(List<Item> all, Comparator<Item> name, Context a, int order) {
        List<Item> every = new ArrayList<>();
        for (Item i : all) every.add(i.copy());
        every.sort(by(name, a, order));
        return every;
    }

    static List<Item> yours(List<Item> all, List<Item> every, List<Item> waiting, boolean ordered) {
        List<Item> yours = new ArrayList<>();
        for (Item i : ordered ? every : all) yours.add(i.copy());
        for (Item i : waiting) if (i.g == null) yours.add(i.copy());   // files still being added have no game to sort by
        return yours;
    }
}
