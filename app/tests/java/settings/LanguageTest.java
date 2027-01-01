package dev.nxnative.android.settings;

import android.os.LocaleList;
import dev.nxnative.android.base.Words;
import java.io.File;
import java.util.*;
import javax.xml.parsers.DocumentBuilderFactory;
import org.w3c.dom.Element;

public class LanguageTest {
    static void use(Map<String,String> text) {
        Words.source = new Words.Source() {
            public String string(String s) { return text.get(s); }
            public String plural(String s, int n) { return null; }
        };
    }

    static void picker(File file) throws Exception {
        Map<String,String> words = new HashMap<>();
        var strings = DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(file).getElementsByTagName("string");
        for (int i = 0; i < strings.getLength(); i++) {
            Element e = (Element) strings.item(i);
            words.put(e.getAttribute("name"), e.getTextContent().replace("\\'", "'"));
        }
        use(words);
        String[] labels = GameLanguage.labels("fr-CA");
        assert labels.length == 19 && new HashSet<>(Arrays.asList(labels)).size() == 19 : file;
        assert labels[0].equals(words.get("game_lang_phone").replace("%1$s", words.get("game_lang_fr_ca"))) : file;
        for (int i = 0; i < GameLanguage.CODES.length; i++) {
            String code = GameLanguage.CODES[i];
            assert labels[i + 1].equals(words.get("game_lang_" + code.toLowerCase(Locale.ROOT).replace('-', '_'))) : file;
            assert labels[i + 1].equals(GameLanguage.label(code, "fr-CA"));
        }
        assert GameLanguage.labels("tr")[0].equals(words.get("game_lang_fallback")) : file;
    }

    static String detail(String key, String value) {
        var req = new Readiness.Req(true, "vk.api", "3", "test");
        return Readiness.evaluate(Map.of(key, value), List.of(req)).stream()
                .filter(c -> c.title.equals("test") || c.title.equals("GPU features")).findFirst().orElseThrow().message;
    }

    public static void main(String[] args) throws Exception {
        Locale.setDefault(Locale.JAPANESE);
        for (String tag : List.of("nl-NL", "es-MX", "zh-Hant-TW", "tr-TR")) {
            LocaleList.phone = new Locale[]{Locale.forLanguageTag(tag), Locale.FRENCH};
            String phone = Languages.phoneTag();
            assert phone.equals(tag);
            assert GameLanguage.env("de", phone).equals("DM_LANG=de");
            assert Objects.equals(GameLanguage.env(null, phone),
                    Map.of("nl-NL", "DM_LANG=nl", "es-MX", "DM_LANG=es-419", "zh-Hant-TW", "DM_LANG=zh-Hant").get(tag));
        }
        File[] folders = new File(System.getProperty("launcher.res")).listFiles(f -> f.getName().startsWith("values"));
        assert folders.length > 0;
        for (File folder : folders) {
            File file = new File(folder, "strings.xml");
            if (file.isFile()) picker(file);
        }
        use(Map.of("ready_value_pass", "pass %1$s %2$s %3$s", "ready_value_fail", "fail %1$s %2$s %3$s",
                "ready_unchecked", "unknown %1$s", "ready_driver_info", "info %1$s %2$s %3$s %4$s %5$s"));
        assert detail("vk.api", "4").contains("pass vk.api: 4 3");
        assert detail("vk.api", "2").contains("fail vk.api: 2 3");
        assert detail("unchecked", "timeout").equals("unknown timeout");
        assert Readiness.gpu(Map.of("gpu.name", "phone", "driver.name", "system")).contains("info phone ? system ? ?");
    }
}
