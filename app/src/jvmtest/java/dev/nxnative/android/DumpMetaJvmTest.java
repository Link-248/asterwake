package dev.nxnative.android;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.library.Pack;
import java.io.File;

/**
 * A folder dump's control data and other programs on the JVM (app/tests/test_android_dumpmeta.py): Nacp.read, DumpLayout.controlDir and
 * DumpLayout.programDir. Commands, each printing one line: "nacp &lt;control folder&gt; &lt;language tag&gt;" → title|publisher|version|icon size;
 * "details &lt;dump&gt; &lt;language tag&gt;" → the same of a whole dump (DumpLayout.details), and "key &lt;dump&gt;" its detailsKey, "languages &lt;dump&gt;" its language codes; "label &lt;dump&gt;" → the name an
 * import registers and the one a card with only the title ID gets (Profile.shownName); "control &lt;dump&gt;" and "program &lt;dump&gt; &lt;n&gt;" → the folder found, relative to the dump ("-" for none); "playable &lt;dump&gt;" → the title its card is for
 * (Pack.playableIdOf); "missing &lt;title ID&gt;" → Profile.missing's sentence ("null" for none); "find &lt;dump&gt;" → why Prepare cannot start (DumpLayout.find, "null")
 */
public final class DumpMetaJvmTest {
    private static String rel(File dump, File f) {
        if (f == null) return "-";
        String d = dump.getAbsolutePath(), p = f.getAbsolutePath();
        return (p.startsWith(d) ? p.substring(d.length() + 1) : p).replace(File.separatorChar, '/');
    }

    private static String line(Nacp.Control c) {
        return c == null ? "null" : c.title + "|" + c.publisher + "|" + c.version + "|" + (c.icon == null ? -1 : c.icon.length);
    }

    public static void main(String[] a) throws java.io.IOException {
        Nup.records = game -> { File index = new File(game.getPath() + ".index"); return index.isFile() ? index : null; };   // a converted game's (NxPlayback.records)
        switch (a[0]) {
            case "nacp": {
                System.out.println(line(Nacp.read(new File(a[1]), a[2])));
                break;
            }
            case "contents": for (DumpLayout.Item i : DumpLayout.contents(new File(a[1]), null)) System.out.println(i); break;
            case "details": System.out.println(line(DumpLayout.details(new File(a[1]), a[2]))); break;
            case "version": System.out.println(DumpLayout.displayVersion(new File(a[1]), 0, Long.parseLong(a[2]))); break;
            case "languages": System.out.println(DumpLayout.languages(new File(a[1]))); break;
            case "key": System.out.println(DumpLayout.detailsKey(new File(a[1]), "en-US")); break;
            case "label": {
                Profile.registry = new File(a[2]);
                DumpLayout.Found f = DumpLayout.find(new File(a[1]), false);
                if (f.error != null) { System.out.println("error: " + f.error); break; }
                System.out.println(f.profile.name + "|" + Profile.shownName(f.titleId, f.titleId));
                Profile.retitle(f.titleId, "New name");
                System.out.println(Profile.shownName(f.titleId, f.titleId));
                break;
            }
            case "control": System.out.println(rel(new File(a[1]), DumpLayout.controlDir(new File(a[1])))); break;
            case "program": System.out.println(rel(new File(a[1]), DumpLayout.programDir(new File(a[1]), Integer.parseInt(a[2])))); break;
            case "playable": {   // the title a dump's card is for (Pack.playableIdOf), with the stub's profiles
                try { System.out.println(Pack.playableIdOf(new File(a[1]))); } catch (java.io.IOException e) { System.out.println("error: " + e.getMessage()); }
                break;
            }
            case "missing": System.out.println(String.valueOf(Profile.missing(a[1], null))); break;
            case "find": System.out.println(String.valueOf(DumpLayout.find(new File(a[1]), false).error)); break;
            default: throw new IllegalArgumentException(a[0]);
        }
    }
}
