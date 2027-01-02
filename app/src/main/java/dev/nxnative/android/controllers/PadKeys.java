package dev.nxnative.android.controllers;

import dev.nxnative.android.settings.PadMap;

import android.os.Build;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

/** What a connected controller is, and its keys as every other pad names them */
public final class PadKeys {
    private PadKeys() {}

    public static boolean usesThorLabels(InputDevice d) {
        return d != null && PadMap.thorByLabel(android.os.Build.MODEL, d.getVendorId(), d.getProductId());
    }

    /** Gamepads and joysticks only: a keyboard with arrow keys (SOURCE_DPAD) gets a player from its first pad key, if it ever sends one (PadOrder.active) */
    public static boolean gamepadLike(InputDevice d) {
        return d != null && !d.isVirtual() && (d.supportsSource(InputDevice.SOURCE_GAMEPAD) || d.supportsSource(InputDevice.SOURCE_JOYSTICK));
    }

    /** JoyCons.LEFT or RIGHT for a Joy-Con with Android's Joy-Con driver or a driver app's that names its side, else -1 */
    public static int joySide(InputDevice d) {
        if (!gamepadLike(d)) return -1;
        if (!JoyCons.byNumber(d.getVendorId(), d.getProductId())) return JoyCons.sideOf(d.getVendorId(), d.getProductId(), d.getName());
        return JoyCons.sideOf(d.getVendorId(), d.getProductId(), d.getMotionRange(MotionEvent.AXIS_X) != null,
                d.getMotionRange(MotionEvent.AXIS_RX) != null || d.getMotionRange(MotionEvent.AXIS_Z) != null, d.getMotionRange(MotionEvent.AXIS_HAT_X) != null);
    }

    /** A Joy-Con's key as every other pad names it (JoyCons.keyCode); any other device's as it is */
    public static KeyEvent joyKey(KeyEvent e, boolean paired) {
        InputDevice d = e.getDevice();
        int side = e.getScanCode() == 0 || d == null || !JoyCons.byNumber(d.getVendorId(), d.getProductId()) ? -1 : joySide(d);
        int code = side < 0 ? e.getKeyCode() : JoyCons.keyCode(side, e.getScanCode(), e.getKeyCode(), paired);
        return code == e.getKeyCode() ? e
                : new KeyEvent(e.getDownTime(), e.getEventTime(), e.getAction(), code, e.getRepeatCount(), e.getMetaState(), e.getDeviceId(), e.getScanCode(), e.getFlags(), e.getSource());
    }
}
