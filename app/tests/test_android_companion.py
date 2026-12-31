"""Companion packages (app CompanionFile.java): CompanionFileJvmTest (an import is checked, never half installed, never outside its folder)
and CompanionBundleJvmTest (the APK's bundled packages: installed when none or an older one is, a newer imported one stays), plus the pinned list
third_party/eden-duo-mods/packages.tsv. javac compiles CompanionFile.java with stand-ins for Context, AssetManager, Log, Mods and a small
org.json (Android's own is not on the desktop). Skipped without a JDK."""
import shutil, subprocess, tempfile, unittest
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
APP = launcher_src.APP
PINNED = REPO / 'third_party/eden-duo-mods/packages.tsv'

STUBS = {
    'android/content/Context.java': 'package android.content;\nimport java.io.File;\npublic class Context {\n  private final File data, assets;\n'
        '  public Context(File data, File assets) { this.data = data; this.assets = assets; }\n  public File getNoBackupFilesDir() { return data; }\n'
        '  public android.content.res.AssetManager getAssets() { return new android.content.res.AssetManager(assets); }\n}\n',
    'android/content/res/AssetManager.java': 'package android.content.res;\nimport java.io.*;\npublic class AssetManager {\n  private final File dir;\n'
        '  public AssetManager(File dir) { this.dir = dir; }\n  public String[] list(String path) throws IOException { String[] n = new File(dir, path).list(); return n == null ? new String[0] : n; }\n'
        '  public InputStream open(String path) throws IOException { return new FileInputStream(new File(dir, path)); }\n}\n',
    'android/util/Log.java': 'package android.util;\npublic final class Log { public static int w(String t, String m) { System.err.println(t + ": " + m); return 0; } }\n',
    'dev/nxnative/android/Mods.java': 'package dev.nxnative.android;\nimport java.io.File;\nfinal class Mods {\n'
        '  static void deleteTree(File f) { File[] c = f.listFiles(); if (c != null) for (File x : c) deleteTree(x); f.delete(); }\n}\n',
    'org/json/JSONException.java': 'package org.json;\npublic class JSONException extends Exception {\n  private static final long serialVersionUID = 1L;\n'
        '  public JSONException(String m) { super(m); }\n}\n',
    'org/json/JSONObject.java': '''package org.json;
import java.util.*;
public class JSONObject {
  private final Map<String, Object> m;
  private JSONObject(Map<String, Object> m) { this.m = m; }
  public JSONObject(String s) throws JSONException {
    Object o;
    try { o = new P(s).value(); } catch (RuntimeException e) { throw new JSONException(String.valueOf(e)); }
    if (!(o instanceof Map)) throw new JSONException("not an object");
    m = map(o);
  }
  @SuppressWarnings("unchecked") private static Map<String, Object> map(Object o) { return (Map<String, Object>) o; }
  public boolean has(String k) { return m.containsKey(k); }
  public String optString(String k) { return optString(k, ""); }
  public String optString(String k, String d) { Object o = m.get(k); return o == null ? d : String.valueOf(o); }
  public int optInt(String k) { Object o = m.get(k); return o instanceof Number ? ((Number) o).intValue() : 0; }
  public boolean optBoolean(String k) { return Boolean.TRUE.equals(m.get(k)); }
  public String getString(String k) throws JSONException { Object o = m.get(k); if (o == null) throw new JSONException(k); return String.valueOf(o); }
  public JSONObject getJSONObject(String k) throws JSONException { Object o = m.get(k); if (!(o instanceof Map)) throw new JSONException(k); return new JSONObject(map(o)); }
  private static final class P {
    final String s; int i;
    P(String s) { this.s = s; }
    void ws() { while (i < s.length() && Character.isWhitespace(s.charAt(i))) i++; }
    void expect(char c) { ws(); if (s.charAt(i) != c) throw new IllegalStateException("expected " + c + " at " + i); i++; }
    Object value() {
      ws(); char c = s.charAt(i);
      if (c == '{') { i++; Map<String, Object> r = new LinkedHashMap<>(); ws(); if (s.charAt(i) == '}') { i++; return r; }
        while (true) { ws(); String k = str(); expect(':'); r.put(k, value()); ws(); if (s.charAt(i) == ',') { i++; continue; } expect('}'); return r; } }
      if (c == '[') { i++; List<Object> r = new ArrayList<>(); ws(); if (s.charAt(i) == ']') { i++; return r; }
        while (true) { r.add(value()); ws(); if (s.charAt(i) == ',') { i++; continue; } expect(']'); return r; } }
      if (c == '"') return str();
      for (String w : new String[]{"true", "false", "null"}) if (s.startsWith(w, i)) { i += w.length(); return w.equals("null") ? null : Boolean.valueOf(w); }
      int st = i; while (i < s.length() && "+-0123456789.eE".indexOf(s.charAt(i)) >= 0) i++;
      if (st == i) throw new IllegalStateException("bad value at " + i);
      return Double.valueOf(s.substring(st, i));
    }
    String str() {
      expect('"'); StringBuilder b = new StringBuilder();
      while (true) { char c = s.charAt(i++); if (c == '"') return b.toString();
        if (c != '\\\\') { b.append(c); continue; }
        char e = s.charAt(i++);
        if (e == 'u') { b.append((char) Integer.parseInt(s.substring(i, i + 4), 16)); i += 4; } else b.append(e == 'n' ? '\\n' : e == 't' ? '\\t' : e); }
    }
  }
}
''',
}


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class CompanionJvm(unittest.TestCase):
    def test_import_and_bundled_packages(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            for rel, text in STUBS.items():
                p = t / 'stub' / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)
            sources = [APP / 'main/java/dev/nxnative/android/CompanionFile.java', APP / 'jvmtest/java/dev/nxnative/android/CompanionFileJvmTest.java',
                       APP / 'jvmtest/java/dev/nxnative/android/CompanionBundleJvmTest.java', *(t / 'stub').rglob('*.java')]
            r = subprocess.run(['javac', '-encoding', 'UTF-8', '-d', str(t / 'classes'), *map(str, sources)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            for main, said in (('CompanionFileJvmTest', 'companion import: OK'), ('CompanionBundleJvmTest', 'ok')):
                r = subprocess.run(['java', '-ea', '-cp', str(t / 'classes'), 'dev.nxnative.android.' + main], capture_output=True, text=True, encoding='utf-8')
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual(r.stdout.strip(), said)


class PinnedPackages(unittest.TestCase):
    def test_each_row_is_a_pinned_package_of_a_profiled_game(self):
        rows = [l.split('\t') for l in PINNED.read_text().splitlines() if l and not l.startswith(('#', 'title\t'))]
        self.assertTrue(rows)
        self.assertEqual(len({r[0] for r in rows}), len(rows), 'one package per title')
        for title, tag, name, size, sha in rows:
            self.assertRegex(title, r'^[0-9A-F]{16}$'); self.assertRegex(sha, r'^[0-9a-f]{64}$'); self.assertTrue(size.isdigit())
            self.assertTrue(name.startswith(title + '-') and name.endswith('.dsmod.zip'), name)
            self.assertTrue((REPO / 'titles' / title / 'game.tsv').is_file(), f'{title}: no game profile')


if __name__ == '__main__':
    unittest.main()
