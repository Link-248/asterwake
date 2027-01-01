package dev.nxnative.android.library;

import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Bundle;
import java.io.File;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Supplier;

/** The launcher's one screen as the features below it see it (MainActivity). They know nothing else of it, so what they need from Home is named here */
public abstract class HomeScreen extends Activity {
    // What a feature keeps with the screen, also while the system's picker is open (MainActivity saves the picks: they can outlive this process)
    public final List<AlertDialog> saveDialogs = new ArrayList<>();
    public Bundle pendingSave, pendingMod;
    public Ui.Setting modsRow;

    public void restorePicks(Bundle saved) {
        pendingSave = saved.getBundle("save_pick");
        pendingMod = saved.getBundle("mod_pick");
    }

    public void savePicks(Bundle out) {
        if (pendingSave != null) out.putBundle("save_pick", pendingSave);
        if (pendingMod != null) out.putBundle("mod_pick", pendingMod);
    }

    private final Map<Class<?>, Object> parts = new HashMap<>();
    /** One object of a feature for as long as this screen lives */
    public <T> T part(Class<T> type, Supplier<T> make) { return type.cast(parts.computeIfAbsent(type, t -> make.get())); }

    public abstract void error(String message);
    public abstract void refresh();
    public abstract void openLink(String url);
    public abstract void shareLog(File log, File digest);

    // The pages
    /** The Advanced page in place of the current one (AdvancedPage); Back returns to it */
    public abstract void openAdvanced(String titleId, String name);
    /** The game's page at its top (another tab) */
    public abstract void gameSettingsTop();
    /** The large page of a game that is getting ready */
    public abstract void openWork(Game g);
    public abstract void manageGame(Game g);
    public abstract void leaveUsers();
    public abstract void usersEdit(String uid);
    public abstract void usersBack();
    public abstract void userChanged();
    public abstract void rebuildUsers();

    // Games
    public abstract void launch(Game card);
    public abstract void addGame();
    public abstract Game cardFor(File game, String id);
    public abstract void pickPackFor(File game, String id);
    public abstract void pickFolder(int request, String title);
    /** Asks for All files access where the game (null: any) can't be read without it. → whether it asked */
    public abstract boolean needAccess(File game);
    public abstract void resumeImport();
    public abstract boolean gameRunning();

    /** For the loop of an import or a copy: holds it where it is while a game runs, then says whether it was stopped */
    public java.util.function.BooleanSupplier heldForPlay(java.util.function.BooleanSupplier stopped) {
        long[] next = {0};
        return () -> {
            while (!stopped.getAsBoolean() && android.os.SystemClock.uptimeMillis() >= next[0]) {
                if (!gameRunning()) next[0] = android.os.SystemClock.uptimeMillis() + 500;
                else android.os.SystemClock.sleep(500);
            }
            return stopped.getAsBoolean();
        };
    }
    public abstract void imported(List<File> made);
    public abstract void copied(File game);
    public abstract void askImportFile(File input, String why, boolean base);
    public abstract boolean backToOriginal(File game, boolean ask);

    // What runs
    /** The line of games that wait changed */
    public abstract void lineChanged();
    public abstract void verifyTick();
    public abstract void modTick();
    /** Whether Home still looks at its games */
    public abstract boolean checking();
    /** Whether a game is being prepared, or a pack exported or imported */
    public abstract boolean preparing();
    /** Whether an update may be handed to the installer: not while a game is about to take the screen or Home is in the background */
    public abstract boolean canInstall();
    public abstract boolean homeForeground();
}
