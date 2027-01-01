package dev.nxnative.android.prepare;

import java.util.Arrays;
import static dev.nxnative.android.prepare.PrepareScreen.*;

public class PrepareScreenTest {
    static void show(String status, String expected) {
        int[] st = parse(status);
        String text = count(st) + "|" + percent(st) + "|" + left(st) + "|" + String.format("%.3f", fraction(st));
        assert text.equals(expected) : text;
    }

    public static void main(String[] args) {
        assert Arrays.equals(parse("812 1875 41"), new int[]{812, 1875, 41, 0, 0});
        assert Arrays.equals(parse("1900 1875 0"), new int[]{1875, 1875, 0, 0, 0});
        assert Arrays.equals(parse("900 1875 30 7 4"), new int[]{900, 1875, 30, 1, 4});
        for (String bad : new String[]{null, "", "812 1875", "a b c", "5 0 3", "1 2 3 4", "1 2 3 4 5 6"})
            assert parse(bad) == null : bad;

        show("812 1875 41", "812 of 1,875|43%|About 45 s left|0.433");
        show("12 1875 -1", "12 of 1,875|0%|Estimating time left|0.006");
        show("1800 1875 4", "1,800 of 1,875|96%|Almost done|0.960");
        show("100 1875 150", "100 of 1,875|5%|About 3 min left|0.053");
        show("100 1875 89", "100 of 1,875|5%|About 1 min left|0.053");
        show("900 1875 30 1 4", "900 of 1,875|48%|Finishing work in progress|0.480");
        assert title().equals("Preparing graphics");
        for (String suffix : new String[]{"", " 0 0", " 1 0", " 1 4"}) {
            int[] st = parse("900 1875 30" + suffix);
            assert step(st).equals(suffix.startsWith(" 1") ? "Graphics calculations" : "Graphics used before");
            assert skip(st).equals(suffix.endsWith("4") ? "Start now" : "Skip");
        }
    }
}
