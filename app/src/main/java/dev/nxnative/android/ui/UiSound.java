package dev.nxnative.android.ui;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.SoundPool;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * The launcher's UI sounds: a soft tick when the focus moves, two rising notes on a confirm and two falling ones on the way back. All are made in code (16-bit PCM
 * written to the cache), so the app carries no sound file. A sound the user picked (Settings › Appearance) replaces them. Off with Setting.UI_SOUNDS; the game's process
 * never plays them. They follow the media volume, as the games do: as system sounds (up to Dev 776) a silent or vibrating device muted them, and nothing said so.
 */
public final class UiSound {
    private UiSound() {}

    private static SoundPool pool;
    private static int tick, select, back;
    private static final java.util.Set<Integer> loaded = new java.util.HashSet<>();
    private static int due;   // a sound asked for while it was still loading, played when it is there
    private static float dueGain;
    private static long dueAt, lastTick;
    private static final int LATE_MS = 300, QUIET_MS = 190;

    /** The user's own sound, where it is kept */
    public static File custom(Context c) { return new File(c.getFilesDir(), "ui_sound"); }

    public static synchronized void init(Context c) {
        if (pool != null) return;
        pool = new SoundPool.Builder().setMaxStreams(3)
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build()).build();
        pool.setOnLoadCompleteListener((p, id, status) -> {
            if (status != 0) { android.util.Log.w("nxnative", "ui sound: load " + status); return; }
            synchronized (UiSound.class) {
                if (p != pool) return;
                loaded.add(id);
                if (id == due && android.os.SystemClock.uptimeMillis() - dueAt < LATE_MS) p.play(id, dueGain, dueGain, 1, 0, 1f);
                if (id == due) due = 0;
            }
        });
        try {
            File cu = custom(c);
            if (cu.isFile()) { tick = select = back = pool.load(cu.getPath(), 1); return; }
            tick = pool.load(wav(c, "ui2_tick.wav", new int[]{880}, new int[]{45}, 0.30f), 1);
            select = pool.load(wav(c, "ui2_select.wav", new int[]{659, 988}, new int[]{50, 130}, 0.35f), 1);
            back = pool.load(wav(c, "ui2_back.wav", new int[]{659, 440}, new int[]{50, 130}, 0.30f), 1);
        } catch (IOException e) {
            android.util.Log.w("nxnative", "ui sound: " + e.getMessage());
        }
    }

    /** The sounds again after the user picked or cleared their own */
    static synchronized void reload(Context c) {
        if (pool != null) { pool.release(); pool = null; loaded.clear(); due = 0; }
        init(c);
    }

    /** Whether the player has the sounds on, and how loud (Settings › Volume, 0..1) (NxApp) */
    public static java.util.function.Predicate<Context> on = c -> false;
    public static java.util.function.ToDoubleFunction<Context> volume = c -> 1;

    /** The focus moved (at most one tick every 60 ms) */
    public static void tick(Context c) {
        if (!on.test(c)) return;
        long now = android.os.SystemClock.uptimeMillis();
        if (now - lastTick < 60) return;
        lastTick = now;
        play(c, 0, 0.7f);
    }

    /** A tap or confirm */
    public static void select(Context c) { if (on.test(c)) play(c, 1, 1f); }

    /** One level back */
    public static void back(Context c) { if (on.test(c)) play(c, 2, 1f); }

    /** v is about to be pressed: a back button sounds like going back, everything else like a confirm */
    public static void press(android.view.View v) {
        if (v != null && Tx.s(R.string.common_back).contentEquals(v.getContentDescription() == null ? "" : v.getContentDescription())) back(v.getContext()); else if (v != null) select(v.getContext());
    }

    private static synchronized void play(Context c, int which, float vol) {
        if (!c.getPackageName().equals(android.app.Application.getProcessName())) return;   // a dialog over a running game
        float g = vol * (float) volume.applyAsDouble(c);   // Settings › Volume
        if (g <= 0f) return;
        init(c);
        int id = which == 0 ? tick : which == 1 ? select : back;
        if (which != 0) lastTick = android.os.SystemClock.uptimeMillis() + QUIET_MS;   // the new page's first focus is not a move
        if (id == 0) return;
        if (loaded.contains(id)) { pool.play(id, g, g, 1, 0, 1f); return; }
        due = id;
        dueGain = g;
        dueAt = android.os.SystemClock.uptimeMillis();
    }

    /** Copies the sound the user picked; false when it cannot be read as audio */
    public static boolean pick(Context c, android.net.Uri uri) {
        File tmp = new File(c.getFilesDir(), "ui_sound.tmp");
        try (InputStream in = c.getContentResolver().openInputStream(uri); FileOutputStream out = new FileOutputStream(tmp)) {
            byte[] b = new byte[16384];
            long n = 0;
            for (int r; (r = in.read(b)) > 0 && (n += r) <= 2_000_000; ) out.write(b, 0, r);   // a UI sound is short: 2 MB at most
            if (n > 2_000_000) { tmp.delete(); return false; }
        } catch (IOException | RuntimeException e) {
            tmp.delete();
            return false;
        }
        File f = custom(c);
        if (f.exists()) f.delete();
        boolean ok = tmp.renameTo(f);
        if (ok) reload(c);
        return ok;
    }

    public static void clearCustom(Context c) { custom(c).delete(); reload(c); }

    /** A WAV of soft notes (Hz, ms: a sine with a little of its octave, a short rise and a long fade), written once to the cache */
    private static String wav(Context c, String name, int[] hz, int[] ms, float amp) throws IOException {
        File f = new File(c.getCacheDir(), name);
        if (f.isFile()) return f.getPath();
        final int rate = 44100, rise = rate * 3 / 1000;
        ByteArrayOutputStream pcm = new ByteArrayOutputStream();
        for (int k = 0; k < hz.length; k++) {
            int n = rate * ms[k] / 1000;
            for (int i = 0; i < n; i++) {
                double env = Math.pow(1.0 - (double) i / n, 2) * Math.min(1.0, i / (double) rise);
                short v = (short) ((Math.sin(2 * Math.PI * hz[k] * i / rate) * 0.85 + Math.sin(4 * Math.PI * hz[k] * i / rate) * 0.15) * env * amp * 32767);
                pcm.write(v & 0xFF);
                pcm.write((v >> 8) & 0xFF);
            }
        }
        byte[] d = pcm.toByteArray();
        try (FileOutputStream o = new FileOutputStream(f)) {
            java.nio.ByteBuffer h = java.nio.ByteBuffer.allocate(44).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            h.put("RIFF".getBytes()).putInt(36 + d.length).put("WAVEfmt ".getBytes()).putInt(16).putShort((short) 1).putShort((short) 1)
                    .putInt(rate).putInt(rate * 2).putShort((short) 2).putShort((short) 16).put("data".getBytes()).putInt(d.length);
            o.write(h.array());
            o.write(d);
        }
        return f.getPath();
    }
}
