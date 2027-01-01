package dev.nxnative.android.play;

import android.graphics.*;
import android.view.*;
import android.widget.*;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.*;
import java.util.*;

/** Draw the actual editor toolbar and use its hit targets after a resize. */
public class ControlsTest extends Canvas {
    final Map<String,RectF> tools = new LinkedHashMap<>();
    final List<String> labels = Arrays.asList(Tx.arr(R.array.arr_touch_tool));
    RectF last;

    public void drawRoundRect(RectF rect, float x, float y, Paint p) { last = rect; }

    public void drawText(String label, float x, float y, Paint p) {
        if (!labels.contains(label)) return;
        assert last.centerX() == x && p.measureText(label) <= last.right - last.left : label;
        tools.put(label, last);
    }

    static void tap(TouchControls pad, float x, float y) {
        assert pad.onTouchEvent(new MotionEvent(MotionEvent.ACTION_DOWN, x, y));
        assert pad.onTouchEvent(new MotionEvent(MotionEvent.ACTION_UP, x, y));
    }

    static void toolbar(int width) {
        TouchControls pad = new TouchControls(App.context, true);
        pad.size(2048, 480);
        pad.setGamepad(true);
        pad.setClean(true);
        ControlsTest draw = new ControlsTest();
        int[] closes = {0};
        pad.onEditEnd = () -> closes[0]++;
        pad.onDraw(draw);
        assert draw.tools.isEmpty();
        pad.startEditLayout();
        pad.onDraw(draw);
        pad.size(width * 2, 480);
        draw.tools.clear();
        pad.onDraw(draw);
        assert draw.tools.size() == 5;
        float edge = 0;
        for (RectF b : draw.tools.values()) {
            assert b.left >= edge && b.right <= pad.getWidth() && b.left < b.right;
            edge = b.right;
            tap(pad, b.centerX(), b.centerY());
        }
        assert !pad.editing() && closes[0] == 1;
        draw.tools.clear();
        pad.onDraw(draw);
        assert draw.tools.isEmpty();
    }

    static void hidden() {
        TouchControls pad = new TouchControls(App.context, true);
        pad.size(1600, 900);
        float[] all = Native.controls;
        pad.startEditLayout();
        tap(pad, all[3] * 1600, all[4] * 900);
        assert Native.controls.length == all.length;
        pad.endEditLayout();
        assert Native.controls.length == all.length - 6;
        pad = new TouchControls(App.context, true);
        pad.size(1800, 900);
        assert Native.controls.length == all.length;
        pad.size(1600, 900);
        assert Native.controls.length == all.length - 6;
        pad.startEditLayout();
        ControlsTest draw = new ControlsTest();
        pad.onDraw(draw);
        RectF reset = draw.tools.get(draw.labels.get(3));
        tap(pad, reset.centerX(), reset.centerY());
        pad.endEditLayout();
        assert Arrays.equals(all, Native.controls);
    }

    static LinearLayout row(LinearLayout box, int i) {
        HorizontalScrollView scroll = (HorizontalScrollView)box.getChildAt(i);
        assert scroll.fill;
        return (LinearLayout)scroll.getChildAt(0);
    }

    static void controllers() {
        GameActivity game = new GameActivity();
        Native.controller = "open\t1\t3\t0\t1\t1\n1\t7\tPad\t-\t\tB\tA\n2\t1\tPad\t-\t\tA\t\n3\t-2\tTouch\t-\t\t\t";
        CtrlScreen.screen(game);
        LinearLayout box = (LinearLayout)game.rootView().getChildAt(0);
        LinearLayout cards = row(box, 2), buttons = row(box, 3);
        String[] labels = {"OK (B)  ·  Cancel (A)", "OK (A)", ""};
        for (int i = 0; i < 3; ++i) {
            TextView keys = (TextView)((LinearLayout)cards.getChildAt(i)).getChildAt(2);
            assert labels[i].equals(keys.label) : keys.label;
            assert (keys.visibility == 0) == (i != 2);
        }
        for (int i : new int[]{1, 2, 0}) {
            buttons.getChildAt(i).click();
            assert Native.action == new int[]{0, 2, 1}[i];
        }
        Native.action = -1;
        assert CtrlScreen.back() && Native.action == 0;
    }

    public static void main(String[] args) {
        App.context = new android.app.Application();
        for (int width : new int[]{240, 320, 360, 820}) toolbar(width);
        hidden();
        controllers();
    }
}
