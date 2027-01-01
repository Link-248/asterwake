package android.media;

import java.util.concurrent.*;

public class AudioManager {
    public interface OnAudioFocusChangeListener { void onAudioFocusChange(int change); }
    public interface OnModeChangedListener { void onModeChanged(int mode); }
    public OnModeChangedListener listener;
    public OnAudioFocusChangeListener focus;
    public int mode, requests;
    public boolean deny, endDuringRequest, endDuringRegistration;

    public int requestAudioFocus(AudioFocusRequest request) {
        requests++;
        focus = request.listener;
        int result = deny || mode != 0 ? 0 : 1;
        if (endDuringRequest) mode = 0;
        return result;
    }
    public int abandonAudioFocusRequest(AudioFocusRequest request) { focus = null; return 1; }
    public int getMode() { return mode; }
    public void addOnModeChangedListener(Executor executor, OnModeChangedListener l) {
        assert listener == null;
        listener = l;
        if (endDuringRegistration) mode = 0;
    }
    public void removeOnModeChangedListener(OnModeChangedListener l) { assert l == listener; listener = null; }
    public void change(int m) { mode = m; if (listener != null) listener.onModeChanged(m); }

    public final CountDownLatch registering = new CountDownLatch(1), proceed = new CountDownLatch(1);
    public Thread worker;
    public AudioDeviceCallback route;
    public int removed;
    public void registerAudioDeviceCallback(AudioDeviceCallback cb, android.os.Handler handler) {
        worker = Thread.currentThread();
        registering.countDown();
        try { if (!proceed.await(4, TimeUnit.SECONDS)) throw new AssertionError(); }
        catch (InterruptedException e) { throw new AssertionError(e); }
        route = cb;
    }
    public void unregisterAudioDeviceCallback(AudioDeviceCallback cb) { assert cb == route; route = null; removed++; }
}
