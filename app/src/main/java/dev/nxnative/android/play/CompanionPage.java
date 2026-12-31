package dev.nxnative.android.play;

import android.graphics.Bitmap;
import android.graphics.Color;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.widget.ImageView;
import java.nio.ByteBuffer;

/** The existing lower-screen activity owns this view. Its non-focusable window accepts touch. */
final class CompanionPage extends ImageView implements Runnable {
    private final ThorLowerScreen owner;
    private Companion shown;
    private long nextBattery;
    private Bitmap bitmap;
    private ByteBuffer pixels;
    private boolean started, refresh;

    CompanionPage(ThorLowerScreen owner) {
        super(owner);
        this.owner = owner;
        setScaleType(ScaleType.FIT_CENTER);
        setBackgroundColor(Color.BLACK);
        setFocusable(false);
    }

    void start() { if (!started) { started = true; post(this); } }
    void stop() {
        started = false;
        removeCallbacks(this);
        if (shown != null) { shown.hide(); shown = null; }
    }
    @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
        super.onSizeChanged(w, h, oldW, oldH);
        if (shown != null) shown.show(w, h);
    }
    @Override public void run() {
        if (!started) return;
        Companion session = Companion.current();
        if (session == null || getWidth() == 0 || getHeight() == 0) { postDelayed(this, 100); return; }
        if (session.refused()) { stop(); owner.companionUnavailable(); return; }
        if (shown != session) {
            shown = session;
            shown.show(getWidth(), getHeight());
            refresh = true;
        }
        long now = android.os.SystemClock.uptimeMillis();
        if (now >= nextBattery) {
            nextBattery = now + 5000;
            android.os.BatteryManager battery = owner.getSystemService(android.os.BatteryManager.class);
            if (battery != null) Companion.battery(battery.getIntProperty(android.os.BatteryManager.BATTERY_PROPERTY_CAPACITY), battery.isCharging());
        }
        long size = Companion.size();
        int w = (int)(size >>> 32), h = (int)size;
        if (w > 0 && h > 0) {
            if (bitmap == null || bitmap.getWidth() != w || bitmap.getHeight() != h) {
                bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
                pixels = ByteBuffer.allocateDirect(bitmap.getByteCount());
                refresh = true;
            }
            if (Companion.frame(pixels, w, h, refresh)) {
                pixels.rewind();
                bitmap.copyPixelsFromBuffer(pixels);
                setImageBitmap(bitmap);
                refresh = false;
            }
        } else if (bitmap != null) {
            setImageDrawable(null); bitmap = null; pixels = null;
        }
        int pulse = Companion.haptic();
        if (pulse != 0) {
            int kind = (pulse & 15) - 1;
            int effect = kind == 6 ? HapticFeedbackConstants.REJECT : kind == 7
                    ? HapticFeedbackConstants.LONG_PRESS : HapticFeedbackConstants.VIRTUAL_KEY;
            performHapticFeedback(effect, (pulse & 16) == 0 ? HapticFeedbackConstants.FLAG_IGNORE_GLOBAL_SETTING : 0);
        }
        postDelayed(this, 33);
    }
    @Override public boolean onTouchEvent(MotionEvent e) {
        if (shown == null) return false;
        int action = e.getActionMasked();
        boolean down = action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN || action == MotionEvent.ACTION_MOVE;
        if (!down && action != MotionEvent.ACTION_CANCEL && action != MotionEvent.ACTION_UP && action != MotionEvent.ACTION_POINTER_UP) return false;
        for (int i = 0; i < e.getPointerCount(); i++) {
            if ((action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_POINTER_DOWN) && i != e.getActionIndex()) continue;
            shown.finger(e.getPointerId(i), (int)e.getX(i), (int)e.getY(i), down);
        }
        return true;
    }
}
