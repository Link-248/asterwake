package dev.nxnative.android;

/**
 * PrepareScreen on the JVM, driven by app/tests/test_android_preparescreen.py. Commands, one per run:
 * <pre>
 * parse &lt;status or -&gt;     → "parse &lt;taken&gt; &lt;total&gt; &lt;left&gt;" or "parse null"
 * show &lt;status&gt;           → "show &lt;count&gt;|&lt;percent&gt;|&lt;left&gt;|&lt;fraction to 3 places&gt;"
 * words &lt;status&gt;          → "words &lt;title&gt;|&lt;step&gt;|&lt;skip&gt;"
 * </pre>
 */
public final class PrepareScreenJvmTest {
    public static void main(String[] a) {
        java.util.Locale.setDefault(java.util.Locale.US);
        String s = a.length > 1 && !a[1].equals("-") ? a[1] : null;
        switch (a[0]) {
            case "parse": { int[] st = PrepareScreen.parse(s); System.out.println("parse " + (st == null ? "null" : st[0] + " " + st[1] + " " + st[2] + " " + st[3] + " " + st[4])); break; }
            case "show": { int[] st = PrepareScreen.parse(s);
                System.out.println("show " + PrepareScreen.count(st) + "|" + PrepareScreen.percent(st) + "|" + PrepareScreen.left(st) + "|" + String.format(java.util.Locale.US, "%.3f", PrepareScreen.fraction(st))); break; }
            case "words": { int[] st = PrepareScreen.parse(s); System.out.println("words " + PrepareScreen.title() + "|" + PrepareScreen.step(st) + "|" + PrepareScreen.skip(st)); break; }
            default: throw new IllegalArgumentException(a[0]);
        }
    }
}
