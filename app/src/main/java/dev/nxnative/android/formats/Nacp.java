package dev.nxnative.android.formats;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Locale;
import java.util.zip.DataFormatException;
import java.util.zip.Inflater;

/**
 * A game's control data in a dump folder (a version's control/ folder: control.nacp and icon_&lt;Language&gt;.dat, as OunceCake serves the Control content;
 * prepare/formats/nacp.py reads the same): its title, publisher and display version, and its icon (a JPEG per language). No Android classes: DumpMetaJvmTest runs it.
 */
public final class Nacp {
    private Nacp() {}

    /** The NACP's languages in its own order (its title entries and SupportedLanguageFlag bits): the language tag and the icon file's name for each */
    static final String[][] LANGUAGES = {
        {"en-US", "AmericanEnglish"}, {"en-GB", "BritishEnglish"}, {"ja", "Japanese"}, {"fr", "French"}, {"de", "German"}, {"es-419", "LatinAmericanSpanish"},
        {"es", "Spanish"}, {"it", "Italian"}, {"nl", "Dutch"}, {"fr-CA", "CanadianFrench"}, {"pt", "Portuguese"}, {"ru", "Russian"}, {"ko", "Korean"},
        {"zh-Hant", "TraditionalChinese"}, {"zh-Hans", "SimplifiedChinese"}, {"pt-BR", "BrazilianPortuguese"},
    };

    public static final class Control {
        public final String title, publisher, version;   // null when the NACP has none
        public final byte[] icon;                         // a JPEG, null when the folder has none
        public final String languages;                    // the codes the game says it has, separated by spaces; null when unknown
        public Control(String title, String publisher, String version, byte[] icon) { this(title, publisher, version, icon, null); }
        public Control(String title, String publisher, String version, byte[] icon, String languages) {
            this.title = title; this.publisher = publisher; this.version = version; this.icon = icon; this.languages = languages;
        }

        /** This with another version (null: not known) */
        public Control version(String v) { return new Control(title, publisher, v, icon, languages); }

        /** This, with what it lacks taken from an older version's (null: none) */
        public Control or(Control older) {
            return older == null ? this : new Control(title != null ? title : older.title, publisher != null ? publisher : older.publisher,
                    version != null ? version : older.version, icon != null ? icon : older.icon, languages != null ? languages : older.languages);
        }
    }

    /** Whether the bytes begin as a JPEG or PNG does */
    public static boolean isImage(byte[] b, int at, int len) {
        return len > 4 && (b[at] & 0xff) == 0xFF && (b[at + 1] & 0xff) == 0xD8 || len > 8 && (b[at] & 0xff) == 0x89 && b[at + 1] == 'P';
    }

    /** The NACP language index for a language tag: the exact tag, else its language (fr-CA → fr, pt-PT → pt), else American English */
    public static int language(String tag) {
        for (int i = 0; i < LANGUAGES.length; i++) if (LANGUAGES[i][0].equalsIgnoreCase(tag)) return i;
        String lang = tag.split("-", 2)[0];
        if (lang.equals("zh")) return tag.contains("Hant") || tag.endsWith("TW") || tag.endsWith("HK") ? 13 : 14;
        for (int i = 0; i < LANGUAGES.length; i++) if (LANGUAGES[i][0].equalsIgnoreCase(lang)) return i;
        return 0;
    }

    /** The title area: 0x300 bytes per language (name 0x200, publisher 0x100). Newer SDKs compress it (a u16 size, then raw deflate to 32 languages × 0x300) */
    static byte[] titles(byte[] nacp) {
        if (nacp.length >= 2) {
            int size = (nacp[0] & 0xff) | (nacp[1] & 0xff) << 8;
            if (size > 0 && 2 + size <= nacp.length) {
                Inflater inf = new Inflater(true);
                try {
                    inf.setInput(nacp, 2, size);
                    byte[] out = new byte[0x6000 + 1];   // no further than 32 languages: a crafted size could inflate much more
                    int n = 0, k;
                    while (n < out.length && (k = inf.inflate(out, n, out.length - n)) > 0) n += k;
                    if (inf.finished() && n == 0x6000) return java.util.Arrays.copyOf(out, n);
                } catch (DataFormatException e) {
                    // not compressed
                } finally { inf.end(); }
            }
        }
        return java.util.Arrays.copyOf(nacp, Math.min(nacp.length, 0x3000));
    }

    /** The text at at, up to a NUL or max bytes; null when it is empty, not UTF-8 or has control characters */
    static String text(byte[] b, int at, int max) {
        int end = at;
        while (end < at + max && end < b.length && b[end] != 0) end++;
        if (end == at) return null;
        String s = new String(b, at, end - at, StandardCharsets.UTF_8).trim();
        for (int i = 0; i < s.length(); i++) if (Character.isISOControl(s.charAt(i)) || s.charAt(i) == '�') return null;
        return s.isEmpty() ? null : s;
    }

    /** The entry of language index lang when it has a name, else the first that has one (the console's own fallback order); -1 when none has */
    private static int entry(byte[] t, int lang) {
        if (lang * 0x300 + 0x300 <= t.length && text(t, lang * 0x300, 0x200) != null) return lang;
        for (int i = 0; i * 0x300 + 0x300 <= t.length; i++) if (text(t, i * 0x300, 0x200) != null) return i;
        return -1;
    }

    /** A control folder's details in a language (a tag: the phone's, or the game's language setting); null when it has no control.nacp or it cannot be read */
    public static Control read(File control, String langTag) {
        File f = new File(control, "control.nacp");
        if (!f.isFile()) return null;
        try {
            int lang = language(langTag);
            return decode(Files.readAllBytes(f.toPath()), lang, icon(control, lang));
        } catch (IOException e) {
            return null;
        }
    }

    public static Control decode(byte[] b, int lang, byte[] icon) {
        byte[] titles = titles(b);
        int entry = entry(titles, lang);
        String title = entry < 0 ? null : text(titles, entry * 0x300, 0x200);
        String publisher = entry < 0 ? null : text(titles, entry * 0x300 + 0x200, 0x100);
        String version = b.length >= 0x3070 ? text(b, 0x3060, 0x10) : null;
        return new Control(title, publisher, version, icon, languages(b));
    }

    /**
     * The languages of SupportedLanguageFlag (a u32 at 0x302C, one bit per language), null when the NACP is short or the flag is 0. Bits 16 and 17 are taken as
     * Polish and Thai, the two SDK 21 added after the 16 (their order in its settings table; not seen in a NACP yet)
     */
    static String languages(byte[] b) {
        if (b.length < 0x3030) return null;
        int flag = java.nio.ByteBuffer.wrap(b).order(java.nio.ByteOrder.LITTLE_ENDIAN).getInt(0x302C);
        StringBuilder out = new StringBuilder();
        for (int i = 0; i < LANGUAGES.length + 2; i++)
            if ((flag >> i & 1) != 0) out.append(out.length() == 0 ? "" : " ").append(i < LANGUAGES.length ? LANGUAGES[i][0] : i == LANGUAGES.length ? "pl" : "th");
        return out.length() == 0 ? null : out.toString();
    }

    /** The save and cache sizes of the control data as the host takes them (hle_fs.c save_sizes_init): DM_NACP_SIZES, null when the NACP is short or gives none */
    public static String sizesEnv(byte[] b) {
        if (b == null || b.length < 0x318A) return null;
        java.nio.ByteBuffer n = java.nio.ByteBuffer.wrap(b).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        StringBuilder out = new StringBuilder("DM_NACP_SIZES=");
        long any = 0;
        // user, device (size, journal), their largest, cache (size, journal), cache data and journal together
        for (int at : new int[] {0x3080, 0x3088, 0x3090, 0x3098, 0x3148, 0x3150, 0x3158, 0x3160, 0x3170, 0x3178, 0x3180}) {
            long v = n.getLong(at);
            if (v < 0 || v > 1L << 40) return null;   // not a size
            any |= v;
            out.append(v).append(',');
        }
        return any == 0 ? null : out.append(n.getShort(0x3188) & 0xffff).toString();
    }

    public static final long MAX_ICON = 1 << 20;

    /** The icon for language index lang: icon_&lt;Language&gt;.dat, else American English's, else the first icon_*.dat there; one that is not a picture is passed over */
    static byte[] icon(File control, int lang) throws IOException {
        java.util.List<File> l = new java.util.ArrayList<>();
        for (String n : new String[] {LANGUAGES[lang][1], LANGUAGES[0][1]}) l.add(new File(control, "icon_" + n + ".dat"));
        File[] any = control.listFiles((d, n) -> n.startsWith("icon_") && n.endsWith(".dat"));
        if (any != null) { java.util.Arrays.sort(any); l.addAll(java.util.Arrays.asList(any)); }
        for (File f : l) {
            if (!f.isFile() || f.length() > MAX_ICON) continue;
            byte[] b = Files.readAllBytes(f.toPath());
            if (isImage(b, 0, b.length)) return b;
        }
        return null;
    }

    /** The phone's language as a tag (Locale.toLanguageTag: en-US, zh-Hant-TW) */
    public static String phoneLanguage() { return Locale.getDefault().toLanguageTag(); }
}
