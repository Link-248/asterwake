"""Hiding single on-screen controls in the layout editor (#539): TouchHidden on the JVM (app/src/jvmtest's TouchHiddenJvmTest) and that TouchControls is wired to it:
a tap in the editor toggles, the hidden set is kept with the layout of the screen shape, Reset clears it, play leaves the hidden controls out of the host's layout. Nothing
hidden is the default. Skipped without a JDK (the JVM part)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/TouchHiddenJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class TouchHiddenJvm(unittest.TestCase):
    def run_ui(self, src):
        with tempfile.TemporaryDirectory() as d:
            test = Path(d) / 'Screen.java'
            test.write_text(src)
            r = subprocess.run(['java', '-ea', str(test)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_editor_over_clean_picture(self):
        t = (SRC / 'TouchControls.java').read_text()
        a = (SRC / 'GameActivity.java').read_text()

        def part(start, end):
            i = t.index(start)
            return t[i:t.index(end, i)]

        buttons = part('c.drawRoundRect(rect, 8 * u, 8 * u, line);', 'text.setTextSize(13 * u);').split('\n        }\n', 1)[1]
        self.run_ui('''
import java.util.*;
class Screen {
    static class Native { static void note(String s) {} }
    static class CtrlScreen { static boolean back() { return false; } }
    static class RectF {
        float left, right, top, bottom;
        void set(float l, float t, float r, float b) { left = l; top = t; right = r; bottom = b; }
        float centerX() { return (left + right) / 2; } float centerY() { return (top + bottom) / 2; }
        boolean contains(float x, float y) { return x >= left && x < right && y >= top && y < bottom; }
    }
    static class Color { static int BLACK, WHITE; static int argb(int... c) { return 0; } }
    static class Look { static int part(int c, float a) { return 0; } static int panel() { return 0; } }
    static class Tx { static String[] arr(int id) { return new String[]{"Top","Centre","Longer label","Reset","Done"}; } }
    static class HapticFeedbackConstants { static int KEYBOARD_TAP; }
    static class R { static class array { static int arr_touch_tool; } }
    boolean clean, available = true, editing, gamepad = true, shown, haptics;
    int dragG, dragId, pinchId, saves, opens, closes, draws, width;
    float placeY, density = 2, size;
    String prof = "test";
    Screen line = this, text = this, fill = this, panel = this, controls = this;
    Runnable onEditStart = () -> {}, onEditEnd = () -> closes++;
    Screen getResources() { return this; } Screen getDisplayMetrics() { return this; }
    boolean isOpen() { return false; } void back() { opens++; } void end() { throw new AssertionError(); }
    boolean visible() { return available && !gamepad; } boolean custom() { return true; }
    void saveLayout() { saves++; } void relayout() {} void apply() {} void invalidate() {} void resetLayout() {}
    void performHapticFeedback(int n) {} void setStrokeWidth(float w) {} void setColor(int c) {}
    void setTextSize(float s) { size = s; } float measureText(String s) { return size * s.length() * 0.6f; }
    float descent() { return 0; } float ascent() { return 0; }
    void drawRoundRect(RectF r, float x, float y, Screen p) {}
    void drawText(String s, float x, float y, Screen p) {
        RectF b = tool[draws++];
        if (x != b.centerX() || measureText(s) > b.right - b.left) errors.add("label " + s);
    }
    void drawControls(Screen c) {}
    static List<String> errors = new ArrayList<>();
    ''' + part('private final RectF[] tool', 'private static final String[] TOOL').split('\n')[0] + '''
    ''' + part('private static final String[] TOOL', ';') + ';' + part('boolean editing()', 'private void resetLayout(') + '''
    ''' + part('private void toolTap(', '// ---- Touches:') + '''
    ''' + a[a.index('public void onBackPressed()'):a.index('// For CtrlScreen:')] + '''
    void tap(float x, float y) {
        ''' + part('for (int k = 0; k < tool.length;', 'dragG = -1;').replace('return true;', 'return;') + '''
    }
    void draw(Screen c) {
        ''' + part('protected void onDraw(Canvas c) {', '// The show / hide button').split('{', 1)[1] + '''
    }
    void drawEditor(Screen c, float dp) {
        int w = width, h = 480, bright = 0;
        float u = density; boolean look = true;
        ''' + buttons.replace('dev.nxnative.android.R', 'R') + '''
    }
    public static void main(String[] args) {
        Screen s = new Screen();
        s.width = 640; s.clean = true; s.draw(s); assert s.draws == 0;
        s.startEditLayout(); s.draw(s);
        if (s.draws != 5) errors.add("clean editor drew " + s.draws);
        s.onBackPressed();
        if (s.editing || s.opens != 0 || s.saves != 1 || s.closes != 1) errors.add("Back opened panel");
        if (!s.clean || s.shown || !s.gamepad) errors.add("changed play controls");
        s.onBackPressed();
        if (s.opens != 1) errors.add("ordinary Back");
        for (int w : new int[]{240, 320, 360, 820}) {
            s = new Screen(); s.width = 2048;
            s.startEditLayout(); s.draw(s);
            s.draws = 0; s.width = w * 2; s.draw(s);
            assert s.draws == 5;
            float edge = 0;
            for (RectF b : s.tool) {
                if (b.left < edge || b.right > s.width || b.left >= b.right) errors.add(w + "dp: " + b.left + ".." + b.right);
                edge = b.right;
                s.tap(b.centerX(), b.centerY());
            }
            assert !s.editing && s.closes == 1;
        }
        assert errors.isEmpty() : errors;
    }
}
''')

    def test_controller_positions(self):
        """Build the real two horizontal rows. A row wider than the viewport must have a scroll parent."""
        s = (SRC / 'CtrlScreen.java').read_text()
        rows = s[s.index('cards = new LinearLayout'):s.index('FrameLayout root =')]
        labels = s[s.index('    private static String buttons('):s.index('    private static int num(')]
        card = s[s.index('LinearLayout.LayoutParams l ='):s.index('c.setLayoutParams(l);')]
        self.run_ui('''
import java.util.*;
class Screen {
    static float dp = 1;
    static class GameActivity {}
    static class View { interface OnClickListener { void click(View v); } }
    static class LinearLayout extends View {
        static final int HORIZONTAL = 0;
        LinearLayout(GameActivity a) {}
        void setGravity(int n) {} void setOrientation(int n) {} void setFocusable(boolean b) {}
        void addView(LinearLayout row) {}
        void addView(LinearLayout row, LayoutParams p) { if (row instanceof HorizontalScrollView) scrollable.add(((HorizontalScrollView)row).child); }
        static class LayoutParams {
            static int MATCH_PARENT = -1, WRAP_CONTENT = -2;
            int width, topMargin;
            LayoutParams(int w, int h) { width = w; }
            void setMargins(int l, int t, int r, int b) { width += l + r; }
        }
    }
    static class HorizontalScrollView extends LinearLayout {
        LinearLayout child;
        HorizontalScrollView(GameActivity a) { super(a); }
        void setFillViewport(boolean b) { assert b; }
        void addView(LinearLayout v) { child = v; }
    }
    static class Native { static int action = -1; static void ctrlButton(int key) { action = key; } }
    static class Gravity { static int CENTER; }
    static class Tx { static String s(String key) { return key; } }
    static class R { static class string { static String common_cancel="Cancel", game_join_with_on_screen_controls="Join", game_ok="OK"; } }
    static class Button extends LinearLayout { View.OnClickListener action; Button(GameActivity a) { super(a); } }
    static Button button(GameActivity a, String s, View.OnClickListener l) { Button b = new Button(a); b.action = l; return b; }
    static Set<LinearLayout> scrollable = new HashSet<>();
    ''' + labels + s[s.index('    private static LinearLayout.LayoutParams lp('):s.rindex('}')] + '''
    public static void main(String[] args) {
        GameActivity a = new GameActivity();
        Button touchJoin, ok;
        LinearLayout box = new LinearLayout(a), cards;
        ''' + rows + card + '''
        ''' + next(line for line in s.splitlines() if 'int pad = Math.round' in line) + '''
        assert buttons(new String[]{"1","7","Pad","-","","B","A"}).equals("OK (B)  ·  Cancel (A)");
        assert buttons(new String[]{"2","1","Pad","-","","A",""}).equals("OK (A)");
        assert buttons(new String[]{"1","-2","Touch","-","","",""}).isEmpty();
        touchJoin.action.click(touchJoin); assert Native.action == 2;
        ok.action.click(ok); assert Native.action == 1;
        cancel.action.click(cancel); assert Native.action == 0;
        List<Integer> hidden = new ArrayList<>();
        for (int n : new int[]{4, 8}) if (n * l.width + 2 * pad > 320 && !scrollable.contains(cards)) hidden.add(n * l.width + 2 * pad);
        assert hidden.isEmpty() && scrollable.contains(buttons) : "unreachable rows at 320dp: " + hidden;
    }
}
''')

    def test_hidden_set(self):
        tmp = Path(tempfile.mkdtemp(prefix='touchhidden_'))
        try:
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', str(tmp), str(SRC / 'TouchHidden.java'), str(TEST)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', str(tmp), 'dev.nxnative.android.TouchHiddenJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


class TouchHiddenWiring(unittest.TestCase):
    tc = (SRC / 'TouchControls.java').read_text(encoding='utf-8')

    def test_kept_per_screen_shape_and_reset(self):
        self.assertIn('prefs().getString("hidden@" + prof, "")', self.tc)
        self.assertIn('e.putString("hidden@" + prof, TouchHidden.encode(hidden));', self.tc)
        self.assertIn('hidden = new java.util.LinkedHashSet<>();\n        relayout(); saveLayout();', self.tc, 'Reset the controls shows every control again')

    def test_editor_taps_toggle_and_play_leaves_them_out(self):
        self.assertIn('if (act == MotionEvent.ACTION_UP && !moved && tapI >= 0) toggleHidden(tapI);', self.tc)
        self.assertIn('if (!editing) hideFromLayout();', self.tc)
        self.assertIn('relayout();   // every control, the hidden ones too', self.tc, 'the editor opens with all of them')

    def test_every_control_has_a_key_and_the_default_hides_none(self):
        keys = {'zl', 'l', 'zr', 'r', 'minus', 'plus', 'stick0', 'dpad', 'l3', 'a', 'b', 'x', 'y', 'stick1', 'r3'}
        for k in keys: self.assertIn(f'"{k}"', self.tc)
        self.assertIn('private java.util.Set<String> hidden = new java.util.LinkedHashSet<>();', self.tc)


if __name__ == '__main__':
    unittest.main()
