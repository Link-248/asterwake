package dev.nxnative.android.play;

import android.app.Application;
import android.media.AudioManager;
import android.os.*;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.base.App;
import dev.nxnative.android.settings.Setting;
import java.util.ArrayDeque;
import java.util.concurrent.TimeUnit;

public class GameAudioTest extends GameActivity {
    final AudioManager audio = new AudioManager();
    final GameAudio sound = new GameAudio(this, new Handler(Looper.getMainLooper()));

    public Object getSystemService(String name) { return audio; }

    void background() {
        stopped = true;
        audio.focus.onAudioFocusChange(-1);
        assert Native.interrupted;
    }

    void show() {
        stopped = false;
        sound.resumeFocus();
    }

    void calls() {
        sound.start();
        background();
        audio.change(2);
        show();
        assert Native.interrupted && audio.requests == 2;
        audio.change(0);
        assert !Native.interrupted && audio.requests == 2 : "hang-up must not grab focus";
        audio.change(1);
        assert Native.interrupted;
        show();
        audio.change(2);
        var old = audio.listener;
        audio.focus.onAudioFocusChange(1);
        assert Native.interrupted : "stale gain during call";
        audio.change(0);
        show();
        assert audio.listener == null && audio.requests == 4;
        audio.focus.onAudioFocusChange(-2);
        old.onModeChanged(0);
        assert Native.interrupted : "stale mode callback";
        audio.focus.onAudioFocusChange(1);
        audio.focus.onAudioFocusChange(-1);
        assert !Native.interrupted : "on screen";
        background();
        audio.deny = true;
        show();
        assert Native.interrupted && audio.listener == null;
        audio.change(2);
        show();
        old = audio.listener;
        sound.release();
        old.onModeChanged(0);
        assert Native.interrupted && audio.listener == null && audio.focus == null;
    }

    void hangUp(boolean duringRequest) {
        if (duringRequest) {
            sound.start();
            background();
            audio.endDuringRequest = true;
            audio.change(2);
            show();
        } else {
            Native.interrupted = true;
            audio.change(2);
            audio.endDuringRegistration = true;
            sound.start();
        }
        assert !Native.interrupted;
        sound.release();
    }

    void ringing(boolean mix) {
        Setting.MIX_AUDIO.set(this, mix);
        audio.change(1);
        Native.interrupted = false;
        sound.start();
        assert Native.interrupted && audio.requests == (mix ? 0 : 1);
        audio.change(2);
        assert Native.interrupted;
        audio.change(0);
        assert !Native.interrupted;
        sound.release();
        assert audio.listener == null;
    }

    void route(boolean earlyRelease, boolean ready) throws Exception {
        ArrayDeque<Runnable> ui = new ArrayDeque<>();
        Looper.main = ui::add;
        Native.changes = 0;
        sound.start();
        sound.watchRoute();
        assert audio.registering.await(3, TimeUnit.SECONDS);
        if (earlyRelease) sound.release();
        audio.proceed.countDown();
        audio.worker.join();
        if (!earlyRelease) {
            var old = audio.route;
            old.onAudioDevicesAdded(null);
            assert Native.changes == 0;
            if (ready) {
                ui.remove().run();
                old.onAudioDevicesAdded(null);
                assert Native.changes == 1;
            }
            sound.release();
            ui.forEach(Runnable::run);
            old.onAudioDevicesRemoved(null);
            assert Native.changes == (ready ? 1 : 0);
        }
        assert audio.route == null && audio.removed == 1;
    }

    public static void main(String[] args) throws Exception {
        App.context = new Application();
        focus();
        new GameAudioTest().calls();
        for (boolean b : new boolean[]{true, false}) {
            new GameAudioTest().hangUp(b);
            new GameAudioTest().ringing(b);
            new GameAudioTest().route(false, b);
        }
        new GameAudioTest().route(true, false);
    }

    private static void check(boolean c, String what) { if (!c) throw new AssertionError(what); }

    static void focus() {
        AudioFocus f = new AudioFocus();
        f.requested(true);
        check(!f.askAgain(), "granted at start: nothing to ask");
        // A call: transient, Android gives the focus back itself
        check(f.changed(AudioFocus.LOSS_TRANSIENT, true), "transient loss interrupts");
        check(!f.askAgain(), "transient loss: Android gives it back, no new request");
        check(!f.changed(AudioFocus.GAIN, true), "gain ends the interruption");
        check(f.changed(AudioFocus.LOSS_TRANSIENT_CAN_DUCK, true) && !f.askAgain(), "ducking: interrupted, given back by Android");
        check(!f.changed(AudioFocus.GAIN, true), "gain after ducking");
        // Another app plays music while the game is minimized: lost for good, asked again on the return
        check(f.changed(AudioFocus.LOSS, false), "permanent loss in the background interrupts");
        check(f.askAgain(), "permanent loss: ask again on the return");
        f.requested(false);
        check(f.askAgain(), "refused: ask again on the next return");
        f.requested(true);
        check(!f.askAgain(), "granted again: nothing more to ask");
        // A transient loss after a permanent one (the other app's prompt) does not forget that the request was dropped
        f.changed(AudioFocus.LOSS, false); f.changed(AudioFocus.LOSS_TRANSIENT, false);
        check(f.askAgain(), "still dropped");
        check(!f.changed(AudioFocus.GAIN, true) && !f.askAgain(), "a gain means it is held");
        // Refused at start: the first return asks
        AudioFocus g = new AudioFocus(); g.requested(false);
        check(g.askAgain(), "refused at start");
        check(!g.changed(0, true) && !g.changed(0, false), "an unknown change does not interrupt");
        // Another app plays while the game stays on screen (a second screen, split screen, a floating window): no return will ask again, so the sound goes on
        AudioFocus s = new AudioFocus(); s.requested(true);
        check(!s.changed(AudioFocus.LOSS, true), "permanent loss on screen does not interrupt");
        check(s.askAgain(), "permanent loss on screen: still asked again on the next return");
        check(!s.changed(AudioFocus.LOSS, true), "a second permanent loss on screen");
        check(s.changed(AudioFocus.LOSS_TRANSIENT, true) && !s.changed(AudioFocus.LOSS, true), "a permanent loss after a transient one ends the interruption while on screen");
        s.requested(true);
        check(!s.askAgain(), "granted on the return");
        // A call still interrupts on screen and in the background alike, and its end is Android's gain
        check(s.changed(AudioFocus.LOSS_TRANSIENT, true) && s.changed(AudioFocus.LOSS_TRANSIENT, false), "transient loss interrupts wherever the game is");
        check(s.changed(AudioFocus.LOSS_TRANSIENT_CAN_DUCK, false), "ducking in the background interrupts");
        check(!s.changed(AudioFocus.GAIN, false) && !s.askAgain(), "gain in the background");
        // Play with other apps' sound (no focus). Media, a video in picture-in-picture, a notification: the mode stays normal, the game plays beside them
        check(!AudioFocus.interrupts(AudioFocus.MODE_NORMAL), "normal: the game plays");
        // A phone call, from the ringing to the hang-up
        check(AudioFocus.interrupts(AudioFocus.MODE_RINGTONE), "ringing interrupts");
        check(AudioFocus.interrupts(AudioFocus.MODE_IN_CALL), "a call interrupts");
        check(AudioFocus.interrupts(AudioFocus.MODE_CALL_SCREENING), "a screened call interrupts");
        check(AudioFocus.interrupts(AudioFocus.MODE_CALL_REDIRECT), "a call on another device interrupts");
        // A voice chat plays beside the game, as media does
        check(!AudioFocus.interrupts(AudioFocus.MODE_IN_COMMUNICATION), "voice chat: the game plays");
        check(!AudioFocus.interrupts(AudioFocus.MODE_COMMUNICATION_REDIRECT), "redirected voice chat: the game plays");
        check(!AudioFocus.interrupts(-2) && !AudioFocus.interrupts(-1) && !AudioFocus.interrupts(7), "an unknown or invalid mode does not interrupt");
    }
}
