"""The game takes the phone's locale, its picker takes the app's, and the panel opens from the edge the hint names."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
import launcher_src

MAIN = launcher_src.APP / 'main'
SRC = MAIN / 'java/dev/nxnative/android'
RES = MAIN / 'res'


def between(s, start, stop):
    a = s.index(start)
    return s[a:s.index(stop, a)]


def strings(path):
    return {s.get('name'): s.text.replace("\\'", "'") for s in ET.parse(path).findall('string') if s.text}


# Compile the listener and picker body, keeping Android's system locale list independent of the process default.
HARNESS = r'''
package dev.nxnative.android;
import java.util.*;
class Controls {
    static class LocaleList extends ArrayList<Locale> {}
    static class android {
        static class content { static class res { static class Resources {
            static LocaleList locales = new LocaleList();
            static Resources getSystem() { return new Resources(); }
            Resources getConfiguration() { return this; }
            LocaleList getLocales() { return locales; }
        } } }
    }
    static class Languages {
        SYSTEM
    }
    PHONE
    static String[] picker() {
        LABELS
        return labels;
    }

    static boolean rtl;
    static class Ui { static boolean rtl(Controls c) { return rtl; } }
    static class R { static class string { static int game_open_the_in_game_panel; } }
    static class Tx { static String s(int id) { return ""; } }
    record MotionEvent(int getActionMasked, float getRawX) {
        static final int ACTION_DOWN=0, ACTION_MOVE=2, ACTION_UP=1, ACTION_CANCEL=3;
    }
    static class View {
        interface Listener { boolean touch(View v, MotionEvent e); }
        Listener l;
        View(Controls c) {}
        void setOnTouchListener(Listener t) { l=t; }
        void setContentDescription(String s) {}
        void setOnClickListener(java.util.function.Consumer<View> f) {}
        void send(int a,float x) { l.touch(this,new MotionEvent(a,x)); }
    }
    static class Gravity { static int TOP=0, END=1, RIGHT=2; }
    static class FrameLayout {
        record LayoutParams(int w,int h,int gravity) {}
        int indexOfChild(Panel p) { return 1; }
        int edge;
        void addView(View v,int i,LayoutParams p) { edge = p.gravity == Gravity.END && rtl ? 0 : 800; }
    }
    static class Panel { int opens; void open() { opens++; } }
    View handle;
    void swipe() {
        float dp=1;
        FrameLayout root=new FrameLayout();
        Panel panel=new Panel();
        HANDLE
        int x=root.edge, dx=x==0 ? 1 : -1;
        handle.send(0,x); handle.send(2,x+25*dx); handle.send(2,x+60*dx); handle.send(1,x);
        if (panel.opens!=1) throw new AssertionError("inward swipe opened " + panel.opens + " times at " + x);
        panel.opens=0;
        handle.send(0,x); handle.send(2,x-50*dx); handle.send(1,x);
        handle.send(0,x); handle.send(2,x+24*dx); handle.send(3,x); handle.send(2,x+60*dx);
        if (panel.opens!=0) throw new AssertionError("outward, short or cancelled swipe");
    }
    public static void main(String[] args) {
        if (args[0].equals("swipe")) { rtl=Boolean.parseBoolean(args[1]); new Controls().swipe(); return; }
        Locale.setDefault(Locale.JAPANESE);
        for (String tag:args[0].split(",")) android.content.res.Resources.locales.add(Locale.forLanguageTag(tag));
        Map<String,String> text = new HashMap<>();
        for (int n=1; n<args.length; n+=2) text.put(args[n],args[n+1]);
        Words.source = new Words.Source() {
            public String string(String s) { return text.get(s); }
            public String plural(String s,int n) { return null; }
        };
        if (args[0].equals("ready")) {
            Readiness.Req r = new Readiness.Req(true, "vk.api", "3", "test");
            for (Map<String,String> f : List.of(Map.of("vk.api","4"),Map.of("vk.api","2"),Map.of("unchecked","timeout")))
                System.out.println(Readiness.evaluate(f, List.of(r)).stream().filter(c -> c.title.equals("test") || c.title.equals("GPU features")).findFirst().orElseThrow().message);
            System.out.println(Readiness.gpu(Map.of("gpu.name","phone","driver.name","system")));
            return;
        }
        System.out.println(GameLanguage.env(null, TAG));
        System.out.println(GameLanguage.env("de", TAG));
        for (String label : picker()) System.out.println(label);
        System.out.println(GameLanguage.label("de", TAG));
    }
}
'''


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Controls(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.tmp = Path(tmp.name)
        act = (SRC / 'GameActivity.java').read_text()
        gs = (SRC / 'GameSettings.java').read_text()
        lang = (SRC / 'Languages.java').read_text()
        body = HARNESS.replace('HANDLE', between(act, 'handle = new View(this);', '// Auto with a gamepad'))
        body = body.replace('LABELS', between(gs, 'String[] labels = new String[GameLanguage.', 'String m = Setting.LANGUAGE'))
        body = body.replace('PHONE', between(gs, 'static String phoneTag()', '/** Game language') if 'static String phoneTag()' in gs else '')
        body = body.replace('SYSTEM', between(lang, 'private static LocaleList phoneLocales()', '/** The language "System default"') if 'phoneLocales()' in lang else '')
        settings = (SRC / 'GameEnv.java').read_text()
        tag = re.search(r'GameLanguage.env\(Setting.LANGUAGE.get\(act, id\), ([\w.]+\(\))\)', settings)[1]
        file = cls.tmp / 'Controls.java'
        file.write_text(body.replace('TAG', tag.replace('GameSettings.', '')))
        subprocess.run(['javac', '-d', cls.tmp, file, SRC / 'Words.java', SRC / 'GameLanguage.java', SRC / 'Readiness.java'], check=True)

    def run_case(self, *args):
        r = subprocess.run(['java', '-cp', self.tmp, 'dev.nxnative.android.Controls', *args], text=True, capture_output=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.splitlines()

    def test_phone_before_app_or_supported_launcher_locale(self):
        for tags, code in [('nl-NL,fr-FR', 'DM_LANG=nl'), ('es-MX', 'DM_LANG=es-419'),
                           ('zh-Hant-TW', 'DM_LANG=zh-Hant'), ('tr-TR,en-US', 'null')]:
            with self.subTest(tags=tags):
                self.assertEqual(self.run_case(tags)[:2], [code, 'DM_LANG=de'])

    def test_translated_picker_and_row(self):
        t = self.run_case('fr-CA', 'game_lang_phone', 'telephone %1$s', 'game_lang_fr_ca', 'canadien', 'game_lang_de', 'allemand')
        self.assertEqual(t[2], 'telephone canadien')
        self.assertEqual(t[3+5], 'allemand')
        self.assertEqual(t[-1], t[3+5])
        self.assertEqual(self.run_case('tr', 'game_lang_fallback', 'English fallback explained')[2], 'English fallback explained')

    def test_all_console_languages_in_each_picker(self):
        codes = re.findall(r'"([^"]+)"', between((SRC / 'GameLanguage.java').read_text(), 'CODES = {', '};'))
        keys = ['game_lang_' + c.lower().replace('-', '_') for c in codes]
        self.assertEqual(len(keys), 18)
        for path in sorted(RES.glob('values*/strings.xml')):
            w = strings(path)
            self.assertFalse(set(keys + ['game_lang_phone', 'game_lang_fallback']) - w.keys(), path)
            args = [v for k in keys + ['game_lang_phone', 'game_lang_fallback'] for v in (k, w[k])]
            labels = self.run_case('fr-CA', *args)
            self.assertEqual(labels[2], w['game_lang_phone'].replace('%1$s', w['game_lang_fr_ca']), path)
            self.assertEqual(labels[3:-1], [w[k] for k in keys], path)
            self.assertEqual(len(set(labels[3:-1])), len(keys), path)
            self.assertEqual(self.run_case('tr', *args)[2], w['game_lang_fallback'], path)

    def test_driver_details_use_translated_phrases(self):
        t = self.run_case('ready', 'ready_value_pass', 'pass %1$s %2$s %3$s', 'ready_value_fail', 'fail %1$s %2$s %3$s',
                          'ready_unchecked', 'unknown %1$s', 'ready_driver_info', 'info %1$s %2$s %3$s %4$s %5$s')
        self.assertIn('pass vk.api: 4 3', t[0])
        self.assertIn('fail vk.api: 2 3', t[1])
        self.assertEqual(t[2], 'unknown timeout')
        self.assertIn('info phone ? system ? ?', t[3])

    def test_inward_swipe(self):
        for rtl in ('false', 'true'):
            with self.subTest(rtl=rtl):
                self.run_case('swipe', rtl)

    def test_hints_and_handle_agree(self):
        act = (SRC / 'GameActivity.java').read_text()
        self.assertRegex(act, r'root.addView\(handle, .*Gravity.END')
        for folder, edge in [('values', 'right edge'), ('values-ar', 'اليسرى')]:
            w = strings(RES / folder / 'strings.xml')
            for k in ('game_menu_hint', 'game_by_touch_swipe_or_back'):
                with self.subTest(folder=folder, key=k):
                    self.assertIn(edge, w[k])
        self.assertIn('lp.setMarginEnd(', between(act, 'private void panelHint(', '/** The in-game menu\'s Pause'))


class ReadinessText(unittest.TestCase):
    def test_detail_values_in_every_language(self):
        # Include precision specifiers, which the general string check skips.
        keys = {'ready_ram_now': ['%1$.1f', '%2$.1f'], 'ready_space_left': ['%1$.1f'],
                'ready_stopped_for_memory_in_the': ['%1$d', '%2$s'], 'ready_exit_reason': ['%1$d'],
                'ready_driver_info': ['%%%d$s' % n for n in range(1, 7)]}
        for path in RES.glob('values*/strings.xml'):
            text = strings(path)
            for key, values in keys.items():
                self.assertIn(key, text, path)
                self.assertEqual(sorted(re.findall(r'%[0-9]+\$(?:\.\d+)?[sdf]', text[key])), values, (key, path))

    def test_phone_details_are_translatable(self):
        activity = (SRC / 'ReadinessActivity.java').read_text()
        for fragment in ('"Pick a GPU driver"', '"Allow file access"', 'GiB as Android reports it', '"Granted."',
                         'GB free%', '"crashed"', '"ended ("', '"reason "', '" game was"', '" games were"', 'Close other apps before playing.'):
            with self.subTest(fragment=fragment):
                self.assertFalse(fragment in activity, fragment)

    def test_requirement_details_are_translatable(self):
        ready = (SRC / 'Readiness.java').read_text()
        for literal in ('"Not checked (" +', '"reports " +', '"Present (" +', '", needs " +', 'append("; driver ")'):
            with self.subTest(literal=literal):
                self.assertFalse(literal in ready, literal)


if __name__ == '__main__':
    unittest.main()
