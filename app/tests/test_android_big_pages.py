"""Phones with 16 KiB memory pages are told once per game that they are not supported yet, before a preparation and before the game's native code (BigPages.java, run here with a
page size of 16384 and 4096 and stand-ins for Android); a phone with 4 KiB pages is asked nothing and reads no setting for it"""
import shutil, subprocess, tempfile, unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
STUBS = {
    'app/Activity.java': 'package android.app; public class Activity extends android.content.Context {}',
    'android/content/Context.java': 'package android.content; public class Context {}',
    'android/system/Os.java': 'package android.system; public class Os { public static long sysconf(int n) { return 4096; } }',
    'android/system/OsConstants.java': 'package android.system; public class OsConstants { public static final int _SC_PAGESIZE = 39; }',
    'dev/nxnative/android/T.java': '''package dev.nxnative.android;
import java.util.*;
class R { static class string { static final int big_pages_title = 1, big_pages_text = 2, common_cancel = 3; } }
class Tx { static String s(int i) { return "" + i; } }
class Prefs { static int reads; static Set<String> kept = new HashSet<>();
    static boolean bigPages(android.content.Context c, String t) { reads++; return kept.contains(t); } static void markBigPages(android.content.Context c, String t) { kept.add(t); } }
class PadFocus { interface Click { void on(Object d, int w); } interface Gone { void on(Object d); }
    static class Builder { static Click yes, no; static Gone back; Builder(android.app.Activity a) {} Builder setTitle(String s) { return this; } Builder setMessage(String s) { return this; }
        Builder setPositiveButton(String s, Click c) { yes = c; return this; } Builder setNegativeButton(String s, Click c) { no = c; return this; } Builder setOnCancelListener(Gone g) { back = g; return this; } void show() {} } }
public class T {
    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }
    public static void main(String[] x) {
        android.app.Activity a = new android.app.Activity(); int[] n = {0, 0};
        BigPages.page = () -> 4096; check(!BigPages.asks(a, "A") && Prefs.reads == 0, "4 KiB: nothing asked, nothing read");
        BigPages.page = () -> 16384; check(BigPages.asks(a, "A"), "16 KiB asks");
        BigPages.ask(a, "A", 9, () -> n[0]++, () -> n[1]++); PadFocus.Builder.no.on(null, 0); PadFocus.Builder.back.on(null);
        check(n[0] == 0 && n[1] == 2 && BigPages.asks(a, "A"), "Cancel and Back start nothing, and it asks again");
        PadFocus.Builder.yes.on(null, 0); check(n[0] == 1 && !BigPages.asks(a, "A") && Prefs.kept.contains("A"), "once per game after Start anyway");
        check(BigPages.asks(a, "B"), "another game asks"); Prefs.kept.add("B"); check(!BigPages.asks(a, "B"), "and is remembered");
    }
}'''}


class BigPages(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac'), 'no JDK')
    def test_page_sizes(self):
        with tempfile.TemporaryDirectory() as d:
            files = [SRC / 'BigPages.java']
            for name, text in STUBS.items():
                f = Path(d, name); f.parent.mkdir(parents=True, exist_ok=True); f.write_text(text); files.append(f)
            r = subprocess.run(['javac', '-d', d + '/c', *map(str, files)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run(['java', '-cp', d + '/c', 'dev.nxnative.android.T'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    unittest.main()
