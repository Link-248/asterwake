package dev.nxnative.android.library;

import dev.nxnative.android.settings.Prefs;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.util.List;

/** The line of games to prepare as it is kept (PrepareQueue); the service is its only writer */
public final class PrepareLine {
    private PrepareLine() {}

    // The service's main thread is the only writer. Promote the next path and remove it from the waiting list in one step.
    public static File queueFile(Context c) { return new File(c.getNoBackupFilesDir(), "prepare_queue"); }

    public static PrepareQueue.Line queue(Context c) {
        PrepareQueue.Line lines = new PrepareQueue.Line();
        try {
            if (queueFile(c).isFile()) return PrepareQueue.read(queueFile(c));
            android.content.SharedPreferences old = Prefs.open(c, "prepare_queue");   // written by an app before 2026-12-22
            lines.add(old.getString("active", ""));
            org.json.JSONArray entries = new org.json.JSONArray(old.getString("waiting", "[]"));
            for (int i = 0; i < entries.length(); i++) lines.add(entries.getString(i));
        } catch (IOException | org.json.JSONException e) {
            Log.e("nxpack", "Could not read Prepare queue", e);
            if (lines.isEmpty()) lines.add("");
        }
        return lines;
    }

    public static String active(Context c) {
        String first = queue(c).get(0);
        return first.isEmpty() ? null : first;
    }

    public static boolean awaitingCharge(Context c) { return queue(c).charging; }

    /** After a game that does not end on Home, which does this itself (Ondevice's resumeCutOff): the preparation it paused goes on, also when its process is gone */
    public static void carryOn(Context c) {
        if (active(c) == null || awaitingCharge(c)) return;
        try { c.startForegroundService(new Intent("dev.nxnative.android.pack.RESUME_QUEUE").setComponent(new ComponentName(c, "dev.nxnative.android.PackService"))); }
        catch (IllegalStateException e) { Log.w("nxpack", "the paused preparation waits for Home: " + e); }
    }

    public static List<String> queued(Context c) {
        return PrepareQueue.waiting(queue(c), f -> AppStorage.away(c, f));
    }
}
