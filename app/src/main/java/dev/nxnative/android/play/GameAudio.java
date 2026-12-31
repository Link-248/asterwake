package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.settings.Setting;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Handler;

public final class GameAudio {
    private final GameActivity act;
    private final Handler ui;

    public GameAudio(GameActivity act, Handler ui) {
        this.act = act;
        this.ui = ui;
    }

    private AudioManager audio;
    private AudioFocusRequest focus;
    private final AudioFocus focusState = new AudioFocus();
    /** The focus listener (AudioFocus): a loss for good while the game is on screen leaves the sound on, and the log says so once per loss */
    private void focusChanged(int f) {
        boolean intr = focusState.changed(f, !act.stopped());
        if (f == AudioManager.AUDIOFOCUS_LOSS && !intr) Native.note("audio focus lost for good with the game on screen: its sound goes on");
        Native.audioInterrupt(intr);
    }
    private boolean requestFocus() { boolean g = audio.requestAudioFocus(focus) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED; focusState.requested(g); return g; }
    private AudioManager.OnModeChangedListener audioMode;   // Play with other apps' sound: no focus, a phone call interrupts the sound through the audio mode (AudioFocus.interrupts)
    private volatile AudioDeviceCallback route;
    private boolean routeReady;

    public void start() {
        audio = (AudioManager) act.getSystemService(Context.AUDIO_SERVICE);
        // Settings › Play with other apps' sound (Setting.MIX_AUDIO, off by default). On: no audio focus, so the game plays beside a video in picture-in-picture or music,
        // and only a phone call interrupts it, through the audio mode (AudioFocus.interrupts), which also ends an interruption the screen that went saw once the call is
        // over. Off: the focus request
        if (Setting.MIX_AUDIO.get(act)) {
            audioMode = m -> Native.audioInterrupt(AudioFocus.interrupts(m));
            audio.addOnModeChangedListener(act.getMainExecutor(), audioMode);
            Native.audioInterrupt(AudioFocus.interrupts(audio.getMode()));
            Native.note("audio: playing with other apps' sound, no audio focus (Settings)");
        } else {
            focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                    .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).setContentType(AudioAttributes.CONTENT_TYPE_UNKNOWN).build())
                    .setOnAudioFocusChangeListener(this::focusChanged, ui)
                    .build();
            // Granted at once calls no listener: an interruption the screen that went saw (a call while in the background) is over for this one
            if (requestFocus()) Native.audioInterrupt(false);
            else Native.note("audio focus not granted at start");
        }
    }

    public void watchRoute() {
        // The callback first reports the devices already there: only later changes reopen the streams
        route = new AudioDeviceCallback() {
            @Override public void onAudioDevicesAdded(AudioDeviceInfo[] d) { if (routeReady) Native.audioRouteChanged(); }
            @Override public void onAudioDevicesRemoved(AudioDeviceInfo[] d) { if (routeReady) Native.audioRouteChanged(); }
        };
        // Off the UI thread: the call lists the audio ports in system_server and can take seconds (issue 251: ANR in AudioSystem.listAudioPatches)
        final AudioDeviceCallback cb = route;
        Thread rt = new Thread(() -> {
            audio.registerAudioDeviceCallback(cb, ui);
            if (route != cb) audio.unregisterAudioDeviceCallback(cb);   // the screen went meanwhile
            else ui.post(() -> routeReady = true);
        }, "audio-route");
        rt.start();
    }

    public void resumeFocus() {
        // Another app took the audio focus for good while the game was away (AudioFocus): no gain would come, and the game stayed silent. Asked for again here
        if (audio != null && focus != null && focusState.askAgain()) {
            if (requestFocus()) { Native.note("audio focus asked for again on the return: granted"); Native.audioInterrupt(false); }
            else Native.note("audio focus asked for again on the return: refused");
        }
        // Play with other apps' sound (no focus): the sound on the return follows the audio mode as it is now, only a call still going on keeps it interrupted
        if (audio != null && audioMode != null) Native.audioInterrupt(AudioFocus.interrupts(audio.getMode()));
    }

    public boolean ready() { return audio != null; }

    public void release() {
        if (audio != null) {
            if (focus != null) audio.abandonAudioFocusRequest(focus);
            if (audioMode != null) { audio.removeOnModeChangedListener(audioMode); audioMode = null; }
            if (route != null) { audio.unregisterAudioDeviceCallback(route); route = null; }
        }
    }
}
