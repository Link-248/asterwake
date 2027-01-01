package dev.nxnative.android.library;

import java.io.File;
import java.util.List;

public class Screen extends HomeScreen {
    public Screen() { dev.nxnative.android.base.App.context = new android.app.Application(); }
    public String error;
    public boolean running, active = true;
    public void error(String message) { error = message; }
    public void refresh() { throw new AssertionError(); }
    public void openLink(String url) { throw new AssertionError(); }
    public void shareLog(File log, File digest) { throw new AssertionError(); }
    public void openAdvanced(String titleId, String name) { throw new AssertionError(); }
    public void gameSettingsTop() { throw new AssertionError(); }
    public void openWork(Game g) { throw new AssertionError(); }
    public void manageGame(Game g) { throw new AssertionError(); }
    public void leaveUsers() { throw new AssertionError(); }
    public void usersEdit(String uid) { throw new AssertionError(); }
    public void usersBack() { throw new AssertionError(); }
    public void userChanged() { throw new AssertionError(); }
    public void rebuildUsers() { throw new AssertionError(); }
    public void launch(Game card) { throw new AssertionError(); }
    public void addGame() { throw new AssertionError(); }
    public Game cardFor(File game, String id) { throw new AssertionError(); }
    public void pickPackFor(File game, String id) { throw new AssertionError(); }
    public void pickFolder(int request, String title) { throw new AssertionError(); }
    public boolean needAccess(File game) { return false; }
    public void resumeImport() { throw new AssertionError(); }
    public boolean gameRunning() { return running; }
    public void imported(List<File> made) { throw new AssertionError(); }
    public void copied(File game) { throw new AssertionError(); }
    public void askImportFile(File input, String why, boolean base) { throw new AssertionError(); }
    public boolean backToOriginal(File game, boolean ask) { throw new AssertionError(); }
    public void lineChanged() { throw new AssertionError(); }
    public void verifyTick() { throw new AssertionError(); }
    public void modTick() { throw new AssertionError(); }
    public boolean checking() { throw new AssertionError(); }
    public boolean preparing() { throw new AssertionError(); }
    public boolean canInstall() { throw new AssertionError(); }
    public boolean homeForeground() { return active; }
}
