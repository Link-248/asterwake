package dev.nxnative.android.home;

import android.os.Handler;
import dev.nxnative.android.library.Game;
import java.util.HashMap;
import java.util.Map;
import java.util.function.Predicate;

/** Poll all progress cards together. A new card gets its first reading immediately. */
final class CardUpdates<T> {
    private final Handler handler;
    private final Predicate<Map<T, Game>> refresh;
    private final Map<T, Game> cards = new HashMap<>();
    private final Runnable run = this::tick;

    CardUpdates(Handler handler, Predicate<Map<T, Game>> refresh) {
        this.handler = handler;
        this.refresh = refresh;
    }

    boolean contains(T tile) { return cards.containsKey(tile); }

    void clear() {
        handler.removeCallbacks(run);
        cards.clear();
    }

    void watch(T tile, Game game) {
        cards.put(tile, game);
        poll(Map.of(tile, game));
    }

    void tick() {
        handler.removeCallbacks(run);
        poll(cards);
    }

    private void poll(Map<T, Game> batch) {
        if (refresh.test(batch) && !handler.hasCallbacks(run)) handler.postDelayed(run, 2000);
    }
}
