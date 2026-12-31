"""The launcher's list of settings (Setting.java): which value counts, what a reset takes, and that the documents' table is made from it."""
import re, shutil, subprocess, sys, tempfile, unittest
from pathlib import Path
import launcher_src
sys.path.insert(0, str(launcher_src.SOURCES.parents[1] / 'tools'))
import settings_table

CHECK = r"""
import java.util.*;
import java.util.function.BinaryOperator;
class Context { final Map<String, SharedPreferences> files = new HashMap<>(); }
class SharedPreferences {
    final Map<String, Object> disk = new HashMap<>(); int writes;
    boolean contains(String k) { return disk.containsKey(k); }
    boolean getBoolean(String k, boolean d) { return (Boolean) disk.getOrDefault(k, d); }
    int getInt(String k, int d) { return (Integer) disk.getOrDefault(k, d); }
    float getFloat(String k, float d) { return (Float) disk.getOrDefault(k, d); }
    String getString(String k, String d) { return (String) disk.getOrDefault(k, d); }
    Editor edit() { return new Editor(); }
    class Editor {
        final Map<String, Object> next = new HashMap<>();
        void remove(String k) { next.put(k, null); }
        void putBoolean(String k, boolean v) { next.put(k, v); } void putInt(String k, int v) { next.put(k, v); }
        void putFloat(String k, float v) { next.put(k, v); } void putString(String k, String v) { next.put(k, v); }
        void commit() { writes++; next.forEach((k, v) -> { if (v == null) disk.remove(k); else disk.put(k, v); }); }
    }
}
class Prefs {
    static String recommended;
    static String rec(Context c, String id, String name) { return recommended; }
    static String gameKey(String k, String id) { return k + "@" + id; }
    static SharedPreferences open(Context c, String file) { return c.files.computeIfAbsent(file, f -> new SharedPreferences()); }
}
class Recommend { static int index(String[] l, String v) { return Arrays.asList(l).indexOf(v); } }
final class Setting<T> {
    @definition@
    static final Setting<Integer> SIZE = both("size", 1).fit(oneOf(3)).recommend("size", "small", "middle", "large");
    static final Setting<Boolean> GRASS = game("grass", true).recommend("grass").passes(null, "GRASS=0");
    static final Setting<String> LINES = game("lines", "").kept();
    static final Setting<Integer> PAD = both("pad", 0).in("pads");
    static final Setting<Float> SHARP = app("sharp", 0.25f);
    @values@

    static void check(Object got, Object want) { if (!Objects.equals(got, want)) throw new AssertionError(got + " instead of " + want); }
    public static void main(String[] a) {
        Context c = new Context();
        check(SIZE.get(c, "g"), 1); check(SHARP.get(c), 0.25f);
        SIZE.set(c, 2); check(SIZE.get(c, "g"), 2);                                   // the app's value is every game's
        Prefs.recommended = "small"; check(SIZE.get(c, "g"), 0); check(SIZE.get(c), 2);   // a recommendation beats it, in that game
        Prefs.recommended = "unknown"; check(SIZE.get(c, "g"), 2);
        Prefs.recommended = "off"; check(GRASS.get(c, "g"), false);
        List<String> env = new ArrayList<>(); GRASS.env(c, "g", env); check(env, List.of("GRASS=0"));
        SIZE.set(c, "g", 1); GRASS.set(c, "g", true); check(GRASS.get(c, "g"), true);   // the player's own choice beats both
        env.clear(); GRASS.env(c, "g", env); check(env, List.of());
        check(SIZE.get(c, "g"), 1); check(SIZE.get(c, "other"), 2); check(SIZE.chosen(c, "other"), null); check(SIZE.own(c, "g"), true);
        Prefs.open(c, "launcher").disk.put("size@g", 9); check(SIZE.get(c, "g"), 2);   // a stored value out of range counts as none
        SIZE.set(c, "other", 0); LINES.set(c, "g", "A=1"); PAD.set(c, "g", 5); PAD.set(c, 4);
        SharedPreferences launcher = Prefs.open(c, "launcher"); int before = launcher.writes;
        SharedPreferences.Editor e = launcher.edit(); reset(c, "g", e); check(launcher.writes, before);   // the caller writes it, all at once
        e.commit();
        check(SIZE.own(c, "g"), false); check(GRASS.own(c, "g"), false); check(PAD.get(c, "g"), 4); check(LINES.get(c, "g"), "A=1"); check(SIZE.get(c, "other"), 0);
        SIZE.set(c, "other", null); check(SIZE.own(c, "other"), false);
    }
}
"""


class Settings(unittest.TestCase):
    source = settings_table.LIST.read_text(encoding='utf-8')

    @unittest.skipUnless(shutil.which('java'), 'no JDK')
    def test_which_value_counts(self):
        part = lambda first, after: self.source[self.source.index(first):self.source.index(after)]
        check = CHECK.replace('@definition@', part('    // ---- Definition', '    // ---- Picture')).replace('@values@', part('    // ---- Reading and writing', '    // ---- Its row'))
        with tempfile.TemporaryDirectory() as d:
            file = Path(d, 'Setting.java'); file.write_text(check, encoding='utf-8')
            subprocess.run(['javac', '-nowarn', '-d', d, file], check=True)
            subprocess.run(['java', '-cp', d, 'Setting'], check=True)

    def test_table_is_up_to_date(self):
        self.assertEqual(settings_table.TABLE.read_text(encoding='utf-8'), settings_table.table(), 'run tools/settings_table.py')

    def test_every_setting_is_in_it_once(self):
        keys = re.findall(r'^\| .* \| `(\w+)` \| [^|]*\|$', settings_table.table(), re.M)
        self.assertEqual(len(keys), len(re.findall(r'public static final Setting<', self.source)))
        self.assertEqual(len(keys), len(set(keys)))


if __name__ == '__main__': unittest.main()
