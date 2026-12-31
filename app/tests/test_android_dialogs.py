"""A dialog with a message shows no list: Android then never attaches the ListView (the Shaders dialog closed the app, its choices would have been invisible)."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP
LIST = re.compile(r'\.set(Items|SingleChoiceItems|MultiChoiceItems|Adapter)\(')


def own_calls(text, start):
    """The builder's own chain from start: what its arguments hold is left out"""
    out, depth = '', 0
    for c in text[start:]:
        if c in ')}':
            depth -= 1
        if depth < 0 or depth == 0 and c == ';':
            break
        if depth == 0:
            out += c
        if c in '({':
            depth += 1
    return out


class Dialogs(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_b_respects_set_cancelable(self):
        src = (SRC / 'main/java/dev/nxnative/android/PadFocus.java').read_text()
        back = next(line for line in src.splitlines() if 'static boolean isBack(' in line)
        builder = src[src.index('    static class Builder extends'):src.index('        private DialogInterface.OnClickListener')]
        create = src[src.index('        @Override public AlertDialog create()'):src.index('        @Override public AlertDialog show()')]
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'Check.java').write_text('''
class Check {
    record KeyEvent(int getAction) {
        static final int ACTION_DOWN = 0, ACTION_UP = 1, KEYCODE_DPAD_UP = 19, KEYCODE_DPAD_RIGHT = 22, KEYCODE_BUTTON_B = 97;
    }
    static class AlertDialog {
        static class Builder {
            Builder(Context c, int theme) {}
            Builder setCancelable(boolean value) { return this; }
            AlertDialog create() { return new AlertDialog(); }
        }
        interface Listener { boolean onKey(AlertDialog d, int key, KeyEvent event); }
        Listener listener;
        int cancels;
        void cancel() { cancels++; }
        void setOnKeyListener(Listener l) { listener = l; }
        boolean press(int action) { return listener.onKey(this, KeyEvent.KEYCODE_BUTTON_B, new KeyEvent(action)); }
    }
    static class Context {}
    static class R { static class style { static int Theme_Asterwake_GroupsDialog = 1; } }
    static class GroupsDialog { static int theme(Context c) { return 0; } static void prepare(Context c, AlertDialog d) {} }
    static class UiSound { static void back(Context c) {} static void tick(Context c) {} }
    %s
    %s
    %s
    }
    public static void main(String[] args) {
        for (boolean allowed : new boolean[]{false, true}) {
            AlertDialog d = new Builder(new Context()).setCancelable(allowed).create();
            if (!d.press(KeyEvent.ACTION_DOWN) || d.cancels != 0) throw new AssertionError("B down");
            if (!d.press(KeyEvent.ACTION_UP) || d.cancels != (allowed ? 1 : 0))
                throw new AssertionError("cancelable=" + allowed + ", cancellations=" + d.cancels);
        }
    }
}
''' % (back, builder, create))
            subprocess.run(['javac', 'Check.java'], cwd=tmp, check=True)
            subprocess.run(['java', '-cp', tmp, 'Check'], cwd=tmp, check=True)

    def test_no_dialog_has_a_message_and_a_list(self):
        seen, both = 0, []
        for f in SRC.glob('*/java/**/*.java'):
            text = f.read_text(encoding='utf-8')
            for m in re.finditer(r'new (?:PadFocus|AlertDialog)\.Builder(?=\()', text):
                calls = own_calls(text, m.end())
                seen += 1
                if '.setMessage(' in calls and LIST.search(calls):
                    both.append('%s:%d' % (f.name, text.count('\n', 0, m.start()) + 1))
        self.assertGreater(seen, 20)
        self.assertEqual(both, [])


if __name__ == '__main__':
    unittest.main()
