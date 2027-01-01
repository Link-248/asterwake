package dev.nxnative.android.settings;

import dev.nxnative.android.base.Words;

import java.util.Locale;

/**
 * The game's language (Game settings › Game language): one of the console's language codes (nn::settings::LanguageCode), passed to the host as DM_LANG, or the
 * phone's language (the default), mapped to the console's code as the host maps DM_LANG (hle_oe.c dm_lang_code: fr-FR is fr, pl-PL is pl, th-TH is th, es-MX is es-419, zh-TW is zh-Hant).
 * A phone language the console has no code for sets nothing: the host's default, en-US. A DM_LANG line of env.txt or the game's extra environment comes later and
 * wins. Whether the game has that language is the game's own matter (it falls back to one it has). No Android classes: GameLanguageJvmTest runs it.
 */
public final class GameLanguage {
    private GameLanguage() {}

    /** The console's language codes, in the order the picker lists them */
    public static final String[] CODES = {"en-US", "en-GB", "ja", "fr", "fr-CA", "de", "it", "es", "es-419", "nl", "pt", "pt-BR", "ru", "ko", "zh-Hans", "zh-Hant", "pl", "th"};

    /** The console's code for a BCP-47 language tag (Locale.toLanguageTag: "fr-FR", "zh-Hant-TW"), null when the console has no such language */
    static String code(String tag) {
        if (tag == null) return null;
        String[] p = tag.replace('_', '-').split("-");
        String lang = p[0].toLowerCase(Locale.ROOT), script = "", region = "";
        for (int i = 1; i < p.length; i++) {
            if (p[i].length() == 4 && script.isEmpty() && region.isEmpty()) script = p[i].toLowerCase(Locale.ROOT);
            else if ((p[i].length() == 2 || p[i].length() == 3) && region.isEmpty()) region = p[i].toLowerCase(Locale.ROOT);
        }
        switch (lang) {
            case "ja": return "ja";
            case "en": return region.isEmpty() || region.equals("us") || region.equals("ca") || region.equals("ph") ? "en-US" : "en-GB";
            case "fr": return region.equals("ca") ? "fr-CA" : "fr";
            case "de": return "de";
            case "it": return "it";
            case "es": return region.isEmpty() || region.equals("es") ? "es" : "es-419";
            case "nl": return "nl";
            case "pt": return region.equals("br") ? "pt-BR" : "pt";
            case "ru": return "ru";
            case "ko": return "ko";
            case "pl": return "pl";
            case "th": return "th";
            case "zh": return script.equals("hant") || script.isEmpty() && (region.equals("tw") || region.equals("hk") || region.equals("mo")) ? "zh-Hant" : "zh-Hans";
            default: return null;
        }
    }

    public static String name(String code) {
        return switch (code) {
            case "en-US" -> Words.s("game_lang_en_us", "English (US)");
            case "en-GB" -> Words.s("game_lang_en_gb", "English (UK)");
            case "ja" -> Words.s("game_lang_ja", "Japanese");
            case "fr" -> Words.s("game_lang_fr", "French");
            case "fr-CA" -> Words.s("game_lang_fr_ca", "French (Canada)");
            case "de" -> Words.s("game_lang_de", "German");
            case "it" -> Words.s("game_lang_it", "Italian");
            case "es" -> Words.s("game_lang_es", "Spanish (Spain)");
            case "es-419" -> Words.s("game_lang_es_419", "Spanish (Latin America)");
            case "nl" -> Words.s("game_lang_nl", "Dutch");
            case "pt" -> Words.s("game_lang_pt", "Portuguese");
            case "pt-BR" -> Words.s("game_lang_pt_br", "Portuguese (Brazil)");
            case "ru" -> Words.s("game_lang_ru", "Russian");
            case "ko" -> Words.s("game_lang_ko", "Korean");
            case "zh-Hans" -> Words.s("game_lang_zh_hans", "Chinese (Simplified)");
            case "zh-Hant" -> Words.s("game_lang_zh_hant", "Chinese (Traditional)");
            case "pl" -> Words.s("game_lang_pl", "Polish");
            case "th" -> Words.s("game_lang_th", "Thai");
            default -> code;
        };
    }

    /** The DM_LANG line for a choice (null: the phone's language; else a code of CODES), null when nothing is set (the phone's language has no console code) */
    public static String env(String choice, String phoneTag) {
        String c = choice != null ? choice : code(phoneTag);
        return c == null ? null : "DM_LANG=" + c;
    }

    /** First row follows the phone. The remaining rows follow the console codes in order. */
    public static String[] labels(String phoneTag) {
        String[] labels = new String[CODES.length + 1];
        labels[0] = label(null, phoneTag);
        for (int i = 0; i < CODES.length; i++) labels[i + 1] = name(CODES[i]);
        return labels;
    }

    /** The setting's value line: "Phone's language · French", "Phone's language · none, English (US)", or the chosen language */
    public static String label(String choice, String phoneTag) {
        if (choice != null) return name(choice);
        String c = code(phoneTag);
        return c != null ? Words.s("game_lang_phone", "Phone's language · %1$s", name(c))
                : Words.s("game_lang_fallback", "Phone's language · not a console language, so English (US)");
    }
}
