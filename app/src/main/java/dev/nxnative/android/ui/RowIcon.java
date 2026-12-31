package dev.nxnative.android.ui;

import dev.nxnative.android.R;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.PixelFormat;
import android.graphics.drawable.Drawable;

import java.util.HashMap;
import java.util.Map;

/** The line drawing before a setting in the Groups look, on its small leaning box. The other looks show the emoji it is found by. */
final class RowIcon extends Drawable {
    private static final Map<String, Integer> OF = new HashMap<>();

    private static void put(int drawable, String... emoji) { for (String e : emoji) OF.put(e, drawable); }

    static {
        put(R.drawable.line_language, "🌐");
        put(R.drawable.line_clock, "🕒", "⏲️", "⏱", "⏳", "⏸️");
        put(R.drawable.line_name, "✏️", "🆔");
        put(R.drawable.line_gamepad, "🎮", "🕹️", "🅰️", "🔘");
        put(R.drawable.line_grid, "\uD83D\uDDC2\uFE0F", "🧶", "\uD83C\uDCCF", "🧱");
        put(R.drawable.line_sound, "🔊", "🔉", "🎧", "🎵");
        put(R.drawable.line_rumble, "📳");
        put(R.drawable.line_screen, "🖥️", "📺", "🪟", "🔒", "🔆", "▣");
        put(R.drawable.line_resize, "📐", "📏", "🔳");
        put(R.drawable.line_rate, "⏱️", "🎯", "🏃", "🌡️");
        put(R.drawable.line_spark, "✨", "🔍", "🌿", "🌀", "🔮", "🌗", "🎨");
        put(R.drawable.line_layers, "🎬", "🧵");
        put(R.drawable.line_chip, "⚡", "🚀", "⚙️", "\uD83E\uDDE0", "🔨");
        put(R.drawable.line_charging, "🔌");
        put(R.drawable.line_again, "🔄", "🔁", "↩️", "♻️");
        put(R.drawable.line_panel, "🎛️");
        put(R.drawable.line_eye, "👀", "🔎");
        put(R.drawable.line_person, "\uD83D\uDC64");
        put(R.drawable.line_shield, "💾", "\uD83D\uDD11");
        put(R.drawable.line_folder, "📁", "📂", "📦");
        put(R.drawable.line_trash, "🧹", "🗑️");
        put(R.drawable.line_check, "📋");
        put(R.drawable.line_pulse, "🧪", "🐞");
        put(R.drawable.line_file, "📨", "📜", "📖");
        put(R.drawable.line_tag, "🩹");
        put(R.drawable.line_import, "📥", "📲");
        put(R.drawable.line_puzzle, "🧩", "🔗");
        put(R.drawable.line_picture, "🖼️", "🏠");
        put(R.drawable.line_code, "🛠️", "🛠", "🧰", "📝");
        put(R.drawable.line_plus, "➕");
        put(R.drawable.line_newest, "💿");
    }

    private final Drawable icon;
    private final Skin box;

    RowIcon(Context c, CharSequence emoji) {
        icon = c.getDrawable(OF.getOrDefault(emoji.toString(), R.drawable.line_sliders)).mutate();
        box = new Skin(c.getResources().getDisplayMetrics().density, Ui.rtl(c), Skin.Kind.CHIP, 8);
    }

    @Override public void draw(Canvas k) {
        int in = Math.round(getBounds().width() * .2f);
        box.setBounds(getBounds());
        box.draw(k);
        icon.setBounds(getBounds().left + in, getBounds().top + in, getBounds().right - in, getBounds().bottom - in);
        icon.setTint(Look.hi());
        icon.draw(k);
    }

    @Override public void setAlpha(int a) { }
    @Override public void setColorFilter(ColorFilter f) { }
    @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
}
