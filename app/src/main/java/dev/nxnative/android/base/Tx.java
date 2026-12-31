package dev.nxnative.android.base;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.R;

import android.content.res.Resources;

/** The launcher's text from resources (the strings.xml files of res; English is the fallback), for the places that have no Context at hand.
 *  The Application's resources follow the app's language (Languages.apply: LocaleManager.setApplicationLocales), in every process. */
public final class Tx {
    private Tx() {}

    private static Resources res() { return App.context.getResources(); }

    /** A string; with arguments it is a format string with positional %1$s / %2$d */
    public static String s(int id, Object... args) { return args.length == 0 ? res().getString(id) : res().getString(id, args); }

    /** A list of labels (a string-array resource) */
    public static String[] arr(int id) {
        String[] values = res().getStringArray(id);
        if (!BuildConfig.NX_FSR4 && (id == R.array.arr_upscaler_modes || id == R.array.arr_dlss_modes))
            return java.util.Arrays.copyOf(values, values.length - 1);
        return values;
    }

    /** A string that depends on a count (plurals; the language picks the form) */
    public static String n(int id, int count, Object... args) { return res().getQuantityString(id, count, args); }

    /** Empty below 0: how much there is to do is not known yet */
    public static String percent(float part) { return part < 0 ? "" : java.text.NumberFormat.getPercentInstance().format(Math.floor(part * 100 + .01) / 100); }
}
