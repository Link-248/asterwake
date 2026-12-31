package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.base.BuildKind;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.devices.NpuDevice;
import dev.nxnative.android.devices.NpuSettings;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.saves.UsersUi;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.updates.UpdateCheck;
import dev.nxnative.android.updates.Updater;

import android.os.Environment;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Home's header and buttons, the access prompt and the space for the game list. */
public final class HomeDock {
    private final MainActivity a;

    public HomeDock(MainActivity a) { this.a = a; }

    /** The update dot on the dock's Settings button (Updater.dot) */
    private View updateDot; private View settingsButton;
    private View accessCard;
    private LinearLayout dockRow;
    private TextView userButton;

    public void buildHome(LinearLayout content) {
        Ondevice.closeSheet();   // its card goes back to the page being built
        a.settings.hide();
        a.grid.selectedTile = null;
        if (HomeLayout.mode(a) == HomeLayout.GROUPS) { buildGroups(content); return; }
        LinearLayout top = Ui.row(a);   // the logo at the left and the dock in the top right corner
        ImageView logo = Ui.drone(a, 36);   // about as tall as the dock's buttons
        logo.setContentDescription(a.getString(R.string.app_name));
        logo.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_YES);
        top.addView(logo);
        LinearLayout brand = Ui.row(a);
        TextView kindChip = buildKindChip();   // Preview or Hotfix: this build is not a weekly release
        if (a.getResources().getConfiguration().screenWidthDp >= (kindChip == null ? 440 : 520)) {
            LinearLayout.LayoutParams wl = Ui.wrap();
            wl.setMarginStart(a.dp(8));
            brand.addView(Ui.wordmark(a, 20), wl);
        }
        if (kindChip != null) { LinearLayout.LayoutParams kl = Ui.wrap(); kl.setMarginStart(a.dp(10)); brand.addView(kindChip, kl); }
        top.addView(brand, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        top.addView(dock(), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, a.dp(48)));
        content.addView(top, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(52)));
        accessCard = accessCard();
        Ui.add(content, accessCard, 8);
        Ondevice.attach(a);   // a game being prepared: its tile carries the ring, the card is only in the job's sheet (never added to Home)
        content.addView(Ondevice.queueButton());
        fixGap(content, Ui.GAP);
        a.grid.gameBox = new LinearLayout(a);
        a.grid.gameBox.setOrientation(LinearLayout.VERTICAL);
        FrameLayout holder = new FrameLayout(a);   // the games take all the height under the top row; Add game floats at its bottom right
        holder.setClipChildren(false);
        holder.addView(a.grid.gameBox, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        a.grid.addFab = a.grid.addButton();
        FrameLayout.LayoutParams fl = new FrameLayout.LayoutParams(a.dp(52), a.dp(52), Gravity.END | Gravity.BOTTOM);
        fl.setMarginEnd(a.dp(4));
        fl.bottomMargin = a.dp(10);
        holder.addView(a.grid.addFab, fl);
        content.addView(holder, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        a.refresh();
    }

    /** Home sorted into groups: GroupsHome has its own buttons for adding a game and Settings, so there is no top row and no dock */
    private void buildGroups(LinearLayout content) {
        userButton = null;
        updateDot = null;
        settingsButton = null;
        dockRow = null;
        a.grid.addFab = null;
        accessCard = null;   // a game that cannot be read says so itself, and its button asks for the access
        Ondevice.attach(a);
        a.grid.gameBox = new LinearLayout(a);
        a.grid.gameBox.setOrientation(LinearLayout.VERTICAL);
        content.addView(a.grid.gameBox, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        a.refresh();
    }

    /** A small chip beside the logo for a preview ("Preview", the warning tint) or a hotfix or critical build ("Hotfix"); null for a weekly release and a test build (BuildKind) */
    TextView buildKindChip() {
        String kind = Prefs.buildKind();
        boolean preview = "preview".equals(kind);
        if (!preview && !BuildKind.isHotfix(kind)) return null;
        TextView t = Ui.chip(a, Tx.s(preview ? R.string.settings_channel_preview : R.string.settings_channel_hotfix));
        if (preview) {
            t.setBackground(Ui.round(Ui.col(a, R.color.bn_warn_tint), a.dp(999), 0, 0));
            t.setTextColor(Ui.col(a, R.color.bn_text));
        }
        return t;
    }

    /** The dock: round buttons in a pill. The first is the user (the console's users, what games start with): its letter is the current user's, as the profile icon of a console's home */
    private View dock() {
        dockRow = new LinearLayout(a);
        dockRow.setOrientation(LinearLayout.HORIZONTAL);
        dockRow.setGravity(Gravity.CENTER_VERTICAL);
        // Light glass: the card colour a little see-through, a soft highlight at its top and a light edge, so the bananas or the picture show faintly through
        android.graphics.drawable.GradientDrawable fill = new android.graphics.drawable.GradientDrawable();
        fill.setColor((Ui.col(a, R.color.bn_card) & 0x00FFFFFF) | 0xC8000000);
        fill.setCornerRadius(a.dp(999));
        android.graphics.drawable.GradientDrawable gloss = new android.graphics.drawable.GradientDrawable(android.graphics.drawable.GradientDrawable.Orientation.TOP_BOTTOM, new int[]{0x30FFFFFF, 0x00FFFFFF});
        gloss.setCornerRadius(a.dp(999));
        gloss.setStroke(a.dp(1), 0x40FFFFFF);
        dockRow.setBackground(new android.graphics.drawable.LayerDrawable(new android.graphics.drawable.Drawable[]{fill, gloss}));
        dockRow.setPadding(a.dp(6), a.dp(4), a.dp(6), a.dp(4));
        userButton = Ui.text(a, "", 16, R.color.bn_on_leaf, 800);
        userButton.setGravity(Gravity.CENTER);
        userButton.setIncludeFontPadding(false);
        styleUserButton();
        userButton.setForeground(a.ring(999, false));
        userButton.setContentDescription(Tx.s(R.string.common_users));
        userButton.setTooltipText(Tx.s(R.string.common_users));
        userButton.setFocusable(true);
        userButton.setClickable(true);
        userButton.setOnClickListener(v -> a.openUsers());
        LinearLayout.LayoutParams up = new LinearLayout.LayoutParams(a.dp(36), a.dp(36));
        up.leftMargin = up.rightMargin = a.dp(3);
        dockRow.addView(userButton, up);
        dockRow.addView(dockButton(R.drawable.ic_key, Tx.s(R.string.home_import_keys_file), false, v -> a.addGames.pickNspKeys(null)));
        dockRow.addView(dockButton(R.drawable.ic_wiki, Tx.s(R.string.settings_project_page), false, v -> a.openLink(SettingsPage.PROJECT_URL)));
        if (NpuSettings.AVAILABLE) {
            boolean wide = a.getResources().getConfiguration().screenWidthDp >= 600;
            String chip = NpuDevice.soc();
            String label = Tx.s(R.string.npu_short) + (wide ? " · " + chip : "");
            TextView npu = Ui.text(a, label, 12, R.color.bn_on_banana, 800);
            npu.setIncludeFontPadding(false);
            npu.setSingleLine(true);
            npu.setEllipsize(android.text.TextUtils.TruncateAt.END);
            npu.setMaxWidth(a.dp(wide ? 158 : 56));
            npu.setGravity(Gravity.CENTER);
            npu.setPadding(a.dp(10), 0, a.dp(10), 0);
            npu.setBackground(Ui.round(Ui.col(a, R.color.bn_banana), a.dp(999), 0, 0));
            npu.setForeground(a.ring(999, false));
            String hint = Tx.s(R.string.npu_test) + " · " + chip;
            npu.setContentDescription(hint);
            npu.setTooltipText(hint);
            npu.setFocusable(true);
            npu.setOnClickListener(v -> NpuDevice.home(a));
            LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, a.dp(36));
            np.leftMargin = np.rightMargin = a.dp(3);
            dockRow.addView(npu, np);
        }
        settingsButton = dockButton(R.drawable.ic_settings, Tx.s(R.string.home_settings), false, v -> a.page(true));
        FrameLayout sb = new FrameLayout(a);   // the button with the update dot in its corner
        sb.setLayoutParams(settingsButton.getLayoutParams());
        settingsButton.setLayoutParams(new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        sb.addView(settingsButton);
        updateDot = new View(a);
        updateDot.setBackground(Ui.round(Ui.col(a, R.color.bn_banana_deep), a.dp(999), Ui.col(a, R.color.bn_bg), a.dp(2)));
        FrameLayout.LayoutParams dl = new FrameLayout.LayoutParams(a.dp(11), a.dp(11), android.view.Gravity.TOP | android.view.Gravity.END);
        sb.addView(updateDot, dl);
        dockRow.addView(sb);
        refreshUpdateDot();
        return dockRow;
    }

    /** The first letter of the user games start with */

    /** The dock's user button: the picture of the user games start with (an emoji on its colour) */
    public void styleUserButton() {
        if (userButton != null) UsersUi.styleButton(a, userButton);
    }

    /** The dock's update dot: shown while Updater.dot says so; the button then also says it to TalkBack */
    public void refreshUpdateDot() {
        if (a.grid.groups != null) a.grid.groups.updateDot(Updater.dot(a));
        if (updateDot == null) return;
        boolean on = Updater.dot(a);
        updateDot.setVisibility(on ? View.VISIBLE : View.GONE);
        UpdateCheck.Update p = Updater.waiting;
        settingsButton.setContentDescription(Tx.s(R.string.home_settings) + (on && p != null ? ", " + Tx.s(R.string.settings_update_ready, p.label()) : ""));
    }

    private View dockButton(int drawable, String name, boolean accent, View.OnClickListener l) {
        ImageView b = new ImageView(a);
        b.setImageDrawable(Ui.icon(a, drawable, accent ? R.color.bn_on_banana : R.color.bn_text));
        b.setPadding(a.dp(8), a.dp(8), a.dp(8), a.dp(8));
        b.setBackground(Ui.round(accent ? Ui.col(a, R.color.bn_banana) : Ui.col(a, R.color.bn_tint), a.dp(999), 0, 0));
        b.setForeground(a.ring(999, false));
        b.setContentDescription(name);
        b.setTooltipText(name);
        b.setTag(name);
        b.setFocusable(true);
        b.setClickable(true);
        b.setOnClickListener(l);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(a.dp(36), a.dp(36));
        lp.leftMargin = lp.rightMargin = a.dp(3);
        b.setLayoutParams(lp);
        return b;
    }

    /** The Ondevice card is added without a margin: give it the cards' gap */
    private void fixGap(LinearLayout col, int gapDp) {
        for (int k = 1; k < col.getChildCount(); k++) {
            View v = col.getChildAt(k);
            ViewGroup.LayoutParams p = v.getLayoutParams();
            if (p instanceof LinearLayout.LayoutParams && ((LinearLayout.LayoutParams) p).topMargin == 0) ((LinearLayout.LayoutParams) p).topMargin = a.dp(gapDp);
        }
    }

    private View accessCard() {
        LinearLayout c = Ui.card(a);
        c.setBackground(Ui.round(Ui.col(a, R.color.bn_warn_tint), a.dp(20), Ui.col(a, R.color.bn_banana_deep), a.dp(1)));
        c.addView(Ui.heading(a, Tx.s(R.string.home_allow_file_access)));
        Ui.add(c, Ui.body(a, Tx.s(R.string.home_needed_to_read_a_dump)), 4);
        Ui.add(c, Ui.button(a, Tx.s(R.string.home_allow), Ui.Kind.PRIMARY, v -> a.addGames.openAccessSettings()), 14, Ui.wrap());
        return c;
    }

    public void clear() { accessCard = null; }

    public void resume() {
        if (accessCard != null) accessCard.setVisibility(Environment.isExternalStorageManager() || !a.addGames.listNeedsAccess() ? View.GONE : View.VISIBLE);
    }
}
