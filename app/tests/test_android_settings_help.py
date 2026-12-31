"""The Settings row before a tap, on a phone, a tablet and a wide window. No Android SDK needed."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'


def between(source, first, after):
    return source[source.index(first):source.index(after, source.index(first))]


# Keep the row and its node, line visibility, helper and warning bindings. The stand-ins
# have no rendering, so they test the view state, not whether the words fit on a device.
HARNESS = r"""
import java.util.*;
import java.util.function.*;
class Ui {
    static class Context {
        int screenWidthDp;
        Context getResources() { return this; } Context getConfiguration() { return this; }
    }
    static class AccessibilityNodeInfo {
        String description = ""; boolean checked, checkable, enabled = true;
        void setContentDescription(CharSequence s) { description = s.toString(); }
        void setClassName(CharSequence s) {} void setChecked(boolean x) { checked=x; }
        void setCheckable(boolean x) { checkable=x; } void setEnabled(boolean x) { enabled=x; }
        void setClickable(boolean x) {}
    }
    static class View {
        static final int VISIBLE=0, GONE=8, IMPORTANT_FOR_ACCESSIBILITY_NO=2, IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS=4;
        int visibility; boolean enabled = true;
        Context c; ViewGroup parent;
        View(Context c) { this.c=c; }
        Context getContext() { return c; } public ViewGroup getParent() { return parent; }
        void setVisibility(int v) { visibility=v; } int getVisibility() { return visibility; }
        void setImportantForAccessibility(int v) {} boolean isEnabled() { return enabled; }
        boolean hasOnClickListeners() { return true; } boolean performClick() { return true; }
        void onInitializeAccessibilityNodeInfo(AccessibilityNodeInfo n) {}
        protected void onAttachedToWindow() {}
    }
    interface ViewParent { ViewParent getParent(); }
    static class ViewGroup extends View implements ViewParent {
        ViewGroup(Context c) { super(c); }
        void removeView(View v) { v.parent=null; } void addView(View v, int i, Object p) { v.parent=this; }
        int indexOfChild(View v) { return 0; }
    }
    static class LinearLayout extends ViewGroup { LinearLayout(Context c) { super(c); } }
    static class TextView extends View {
        String s="";
        TextView(Context c) { super(c); }
        void setText(CharSequence x) { s=x==null ? "" : x.toString(); }
        String getText() { return s; } int length() { return s.length(); }
        void setTypeface(int v) {} void setTextSize(float v) {} void setMaxLines(int v) {}
        void setMaxWidth(int v) {} void setPaddingRelative(int a,int b,int d,int e) {}
    }
    static class Switch extends View {
        Switch(Context c) { super(c); } boolean checked; boolean isChecked() { return checked; }
    }
    static class Look { interface Inked { void ink(); } static boolean wideRows=true; }
    static class R { static class string {
        static final String game_on="On", game_off="Off", settings_online_details_note="Sends the title ID",
            game_skip_query_waits_note="May freeze the GPU";
    } }
    static class Tx { static String s(String key) { return key; } }
    static boolean groups() { return true; }
    static void feedback(View v, int pattern) {}
    static int dp(Context c,int n) { return n; } static int sp(int n) { return n; }
    static int face(int n) { return n; } static int wrap() { return 0; } static int fill() { return 0; }
    static final class Setting {
        FIELDS
        Setting(Context c, String name, String hint, boolean on) {
            view=new Row(c,this); col=new LinearLayout(c); col.parent=view;
            title=new TextView(c); title.setText(name); help=hint;
            tile=new TextView(c); value=new TextView(c); status=new TextView(c); tag=new TextView(c); badge=new TextView(c);
            tags=new LinearLayout(c); note=new TextView(c); note.parent=value.parent=col;
            toggle=new Switch(c); toggle.checked=on; togglesOnTap=true;
            if (hint!=null) line(note,hint);
        }
        void ink() {}
        LINES
        BIND
    }

    static class GroupsPage extends ViewGroup {
        boolean wide; GroupsPage s=this;
        GroupsPage(MainActivity a) {
            super(a); Context conf=a; int w=a.screenWidthDp, h=a.height;
            WIDE
            GroupsPage s=this;
            PANEL
        }
    }
    static class GroupsSettings {
        static int SECTIONS=6;
        SHOW
        }
    }
    static class MainActivity extends Context {
        MainActivity a=this, settings=this;
        GroupsPage groupsPage; int settingsGroup, height;
        void build() {} void page(boolean open) {}
        Setting ordinary, online, waits;
        void buildSettingsInto(LinearLayout built) {
            ordinary=new Setting(this,"Option","Description",true);
            online=new Setting(this,"Online details",null,true)ONLINE;
            waits=new Setting(this,"Skip waits","Can freeze the graphics chip",false)WAITS;
        }
        BUILD
        }
    }
    static AccessibilityNodeInfo read(Setting s) {
        AccessibilityNodeInfo info=new AccessibilityNodeInfo();
        s.view.onInitializeAccessibilityNodeInfo(info);
        return info;
    }
    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }
    public static void main(String[] args) {
        MainActivity a=new MainActivity(); a.screenWidthDp=Integer.parseInt(args[0]); a.height=Integer.parseInt(args[1]);
        a.buildSettings(new LinearLayout(a));
        Setting ordinary=a.ordinary, online=a.online, waits=a.waits;
        switch(args[2]) {
        case "layout":
            check(a.groupsPage.wide == (a.screenWidthDp>=600 && a.screenWidthDp>a.height), "wrong panel");
            check((ordinary.note.visibility==View.VISIBLE) != a.groupsPage.wide, "neither inline nor a panel, or both");
            break;
        case "resize":
            if (a.groupsPage.wide) {
                a.groupsPage.wide=false;
                ordinary.view.parent=a.groupsPage;
                ordinary.view.onAttachedToWindow();
                check(ordinary.note.visibility==View.VISIBLE, "panel went away on resize, help did not come back");
            }
            break;
        case "online":
            check(online.value.visibility==View.VISIBLE && online.value.s.contains("title ID"), "disclosure hidden");
            break;
        case "waits":
            check(waits.note.visibility==View.VISIBLE && waits.note.s.contains("freeze"), "warning hidden");
            break;
        case "reader":
            AccessibilityNodeInfo n=read(online);
            check(n.description.contains("Online details") && n.description.contains("title ID"), "missing disclosure");
            check(n.checked && n.checkable, "missing switch state");
            online.toggle.checked=false;
            check(!read(online).checked, "old state");
            online.togglesOnTap=false;  // the switch has its own action
            check(!read(online).checkable && read(online).description.contains("Off"), "separate switch");
            waits.status.setText("Unavailable"); waits.toggle.enabled=false;
            n=read(waits);
            check(n.description.contains("freeze") && n.description.contains("Unavailable") && !n.enabled, "disabled warning");
            ordinary.toggle=null; ordinary.togglesOnTap=false; ordinary.value("New value");
            n=read(ordinary);
            check(n.description.contains("New value") && n.description.contains("Description"), "missing value or help");
            Setting longRow=new Setting(a, "Options", null, false);
            longRow.toggle=null; longRow.togglesOnTap=false;
            longRow.value("A long value under the title"); longRow.line(longRow.note,"More help");
            n=read(longRow);
            check(n.description.contains("More help") && n.description.contains("long value"), "long value lost");
        }
    }
}
"""


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Help(unittest.TestCase):
    def test_rows_before_activation(self):
        ui, main, game, app, page, slab = ((SRC / (f + '.java')).read_text()
                                         for f in ('Ui', 'SettingsPage', 'GameSettings', 'GroupsSettings', 'GroupsPage', 'Slab'))
        self.assertIn('R.string.game_skip_query_waits).help(R.string.help_skip_waits)', (SRC / 'Setting.java').read_text())
        setting = ui[ui.index('    static final class Setting {'):]
        fields = between(setting, '        final LinearLayout view;', '        Setting(Context c,')
        lines = between(setting, '        private static final int SHORT', '        private void line()')
        bind = between(setting, '        Setting value(CharSequence s)', '        /** What the setting needs')
        show = between(app, '    static void show(MainActivity', '        LinearLayout card = null;')
        show = re.sub(r'List<GroupsPage.Part> parts = .*?a.groupsPage = page;', 'a.groupsPage = new GroupsPage(a);', show, flags=re.S)
        def binding(source, name):
            return re.search(r'\.\w+\(Tx.s\(R.string\.' + name + r'\)\)', source)[0]
        source = (HARNESS.replace('FIELDS', fields).replace('LINES', lines).replace('BIND', bind)
                  .replace('android.view.HapticFeedbackConstants.CLOCK_TICK', '1')
                  .replace('WIDE', between(slab, 'wide = conf.', 'unit ='))
                  .replace('PANEL', between(page, 'Ui.Setting.hush =', 'Look.wideRows'))
                  .replace('SHOW', show)
                  .replace('BUILD', between(main, '    void buildSettings(LinearLayout target)', '        boolean narrow ='))
                  .replace('ONLINE;', binding(main, 'settings_online_details_note') + ';')
                  .replace('WAITS;', binding(game, 'game_skip_query_waits_note') + ';'))
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'Ui.java'
            path.write_text(source)
            subprocess.run(['javac', '-d', d, str(path)], check=True)
            for w, h in ((390, 844), (800, 1280), (1280, 800), (600, 600)):
                for target in ('layout', 'online', 'waits', 'reader', 'resize'):
                    with self.subTest(w=w, h=h, target=target):
                        p = subprocess.run(['java', '-cp', d, 'Ui', str(w), str(h), target], capture_output=True, text=True)
                        self.assertEqual(p.returncode, 0, p.stderr)


if __name__ == '__main__':
    unittest.main()
