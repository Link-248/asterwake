package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;

import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;

/**
 * Keeps the suspended game while its screen is away, as a console keeps the game behind its HOME menu. Without a service Android counts the game's process as cached the moment
 * its screen is gone, and a process of several GB is the first it ends when another app wants memory: the player came back to a game that started over, without what was not
 * saved. A foreground service in the same process puts it above the cached ones; Android can still end it when the phone runs out of memory. The game stays suspended (Native.lifecycle(1)): this does no
 * work of its own and holds no wake lock. The notification goes back to the game; without the notification permission the service runs all the same, listed in the system's active apps
 */
public final class GameHold extends Service {
    private static final String CHANNEL = "game_hold";
    private static final int NOTE = 71;
    private static GameHold running;   // main thread of :game
    private static boolean wanted;     // a stop can come before Android has made the service: it then stops itself, after the startForeground Android insists on

    /** The game's screen went (onStop, the game suspended): Android allows the start at a screen's way out */
    public static void start(Activity game) {
        if (wanted) return;
        Intent i = new Intent(game, GameHold.class).putExtra("name", game.getIntent().getStringExtra("name"))
                .putExtra("back", new Intent(game, GameActivity.class).putExtras(game.getIntent()));
        try {
            game.startForegroundService(i);
            wanted = true;
        } catch (RuntimeException e) {   // ForegroundServiceStartNotAllowedException: the game waits as before, a cached process
            Native.note("[RED] background: Android refused to hold the game: " + e);
        }
    }

    /** The screen is back, or the game ends */
    public static void stop() {
        wanted = false;
        if (running != null) running.end();
    }

    private void end() { running = null; stopForeground(STOP_FOREGROUND_REMOVE); stopSelf(); }

    @SuppressWarnings("deprecation")   // getParcelableExtra(String): the typed one needs Android 13
    @Override public int onStartCommand(Intent i, int flags, int startId) {
        running = this;
        try {
            getSystemService(NotificationManager.class).createNotificationChannel(
                    new NotificationChannel(CHANNEL, Tx.s(R.string.game_hold_channel), NotificationManager.IMPORTANCE_LOW));
            Notification.Builder b = new Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_banana_mono).setOngoing(true).setCategory(Notification.CATEGORY_STATUS)
                    .setContentTitle(i == null ? null : i.getStringExtra("name")).setContentText(Tx.s(R.string.game_hold_waiting));
            Intent back = i == null ? null : (Intent) i.getParcelableExtra("back");
            if (back != null) b.setContentIntent(PendingIntent.getActivity(this, 0, back, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT));
            if (Build.VERSION.SDK_INT >= 34) startForeground(NOTE, b.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            else startForeground(NOTE, b.build());
        } catch (RuntimeException e) {
            Native.note("[RED] background: Android refused to hold the game: " + e);
            wanted = false; end();
            return START_NOT_STICKY;
        }
        if (!wanted) end();
        return START_NOT_STICKY;   // a game that ended is not started again
    }

    @Override public IBinder onBind(Intent i) { return null; }
}
