package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.Ui;

import android.content.Context;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.GridLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * Home's two scrolling layouts besides the sideways row (Settings › Appearance › Home layout, {@link Setting#HOME_LAYOUT}): a grid with the game's name under each
 * tile, and a list with one row per game (a small cover, the name, the version and state). The row itself stays in GameGrid.tileRow.
 *
 * A game's artwork tile (GameGrid.artTile: the picture, the state veil, the Prepare ring) is the same view in all three layouts. Here it sits in an {@link Item}
 * that takes the focus, the tap and the long press for it (so the focus ring, the controller and the reorder menu behave as on the row) and carries the caption.
 */
public final class HomeLayout {
    private HomeLayout() {}

    public static final int ROW = 0, GRID = 1, LIST = 2, GROUPS = 3;   // GROUPS: GroupsHome

    public static int mode(Context c) { return Setting.HOME_LAYOUT.get(c); }

    /** The layouts as Settings lists them: Overhaul (GROUPS) first, then the three older ones in the order of their numbers */
    public static String[] names() {
        String[] older = Tx.arr(R.array.arr_home_layout), all = new String[older.length + 1];
        all[0] = Tx.s(R.string.home_layout_groups);
        System.arraycopy(older, 0, all, 1, older.length);
        return all;
    }

    /** A layout's place in {@link #names}, and the layout at a place */
    public static int place(int layout) { return layout == GROUPS ? 0 : layout + 1; }
    public static int at(int place) { return place == 0 ? GROUPS : place - 1; }

    /** The shape of a game's card (Settings › Appearance › Card style, {@link Setting#CARD_STYLE}), in all three layouts: square, portrait 3:4 (a box's shape) or wide 16:9.
     *  The picture fills the card without stretching (Ui.tileIcon crops it to the card's shape) */
    static final int SQUARE = 0, PORTRAIT = 1, WIDE = 2;

    public static int style(Context c) { return Math.max(SQUARE, Math.min(WIDE, Setting.CARD_STYLE.get(c))); }

    /** A card's width and height for a square card of side s: portrait keeps the height and narrows, wide is a 16:9 card three quarters as high */
    public static int[] size(int style, int s) {
        return style == PORTRAIT ? new int[]{Math.round(s * 0.75f), s} : style == WIDE ? new int[]{Math.round(s * 4f / 3f), Math.round(s * 0.75f)} : new int[]{s, s};
    }

    /** One game in the grid or the list: takes every touch itself and passes a tap or a long press to its tile (a tile with something to do does it) */
    static final class Item extends LinearLayout {
        Item(Context c) { super(c); }
        @Override public boolean onInterceptTouchEvent(MotionEvent e) { return true; }
    }

    /** The box the tiles go into: a scrolling grid or list in gameBox (Home never scrolls as a page; this layout scrolls up and down by itself) */
    public static ViewGroup container(MainActivity a, LinearLayout gameBox, int mode) {
        gameBox.setGravity(Gravity.TOP);
        gameBox.setPadding(0, 0, 0, 0);
        ScrollView sv = new ScrollView(a);
        sv.setVerticalScrollBarEnabled(false);
        sv.setOverScrollMode(View.OVER_SCROLL_NEVER);
        sv.setClipToPadding(false);
        sv.setVerticalFadingEdgeEnabled(true);
        sv.setFadingEdgeLength(Ui.dp(a, 32));
        gameBox.addView(sv, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        final int gap = Ui.dp(a, 12), bottom = Ui.dp(a, 90);   // room under the last game for the floating Add game button
        if (mode == GRID) {
            GridLayout g = new GridLayout(a);
            g.setColumnCount(2);
            g.setClipChildren(false);
            g.setPadding(Ui.dp(a, 8), Ui.dp(a, 4), Ui.dp(a, 8), bottom);
            sv.addView(g, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL | Gravity.TOP));
            final int style = style(a), aim = Ui.dp(a, style == WIDE ? 220 : style == PORTRAIT ? 120 : 150), most = Ui.dp(a, style == WIDE ? 280 : style == PORTRAIT ? 160 : 190);
            sv.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
                int avail = (r - l) - g.getPaddingLeft() - g.getPaddingRight();
                int cols = Math.max(2, (avail + gap) / (aim + gap));   // cards about 150 dp wide (120 portrait, 220 wide): two across upright, more on a wide window
                int side = Math.min(most, (avail - gap * cols) / cols);
                int high = style == PORTRAIT ? Math.round(side * 4f / 3f) : style == WIDE ? Math.round(side * 9f / 16f) : side;
                if (g.getColumnCount() != cols) g.setColumnCount(cols);
                for (int k = 0; k < g.getChildCount(); k++) {
                    View it = g.getChildAt(k);
                    GridLayout.LayoutParams p = (GridLayout.LayoutParams) it.getLayoutParams();
                    View tile = ((ViewGroup) it).getChildAt(0);
                    ViewGroup.LayoutParams tp = tile.getLayoutParams();
                    if (p.width != side || tp.height != high) {
                        p.width = side;
                        p.setMargins(gap / 2, gap / 2, gap / 2, gap / 2);
                        it.setLayoutParams(p);
                        tp.height = high;
                        tile.setLayoutParams(tp);
                    }
                }
            });
            return g;
        }
        LinearLayout list = new LinearLayout(a);
        list.setOrientation(LinearLayout.VERTICAL);
        list.setClipChildren(false);
        list.setPadding(Ui.dp(a, 12), Ui.dp(a, 4), Ui.dp(a, 12), bottom);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL | Gravity.TOP);
        sv.addView(list, lp);
        sv.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {   // a wide window: rows no wider than they read well
            int w = Math.min(r - l, Ui.dp(a, 640));
            if (lp.width != w) { lp.width = w; list.setLayoutParams(lp); }
        });
        return list;
    }

    /** Puts a game's artwork tile (GameGrid.artTile) into the grid or the list, with its name, version and state */
    public static void add(MainActivity a, ViewGroup box, int mode, FrameLayout tile) {
        GameGrid.TileInfo ti = (GameGrid.TileInfo) tile.getTag();
        boolean list = mode == LIST;
        Item it = new Item(a);
        it.setOrientation(list ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        it.setTag(ti);   // the focus and the Y button look for the tile's info on the focused view
        it.setFocusable(true);
        it.setClickable(true);
        it.setLongClickable(true);
        it.setContentDescription(ti.name);
        it.setForeground(a.ring(18, true));
        if (list) {
            it.setBackground(Ui.round(Ui.col(a, R.color.bn_card), Ui.dp(a, 18), 0, 0));
            it.setGravity(Gravity.CENTER_VERTICAL);
            it.setPadding(Ui.dp(a, 8), Ui.dp(a, 8), Ui.dp(a, 12), Ui.dp(a, 8));
        } else it.setPadding(0, 0, 0, Ui.dp(a, 6));
        it.setOnClickListener(v -> tile.performClick());
        it.setOnLongClickListener(v -> tile.performLongClick());
        it.setOnTouchListener((v, e) -> { if (e.getActionMasked() == MotionEvent.ACTION_DOWN) a.grid.selectTile(it, false); return false; });
        tile.setForeground(null);   // the item draws the ring
        tile.setFocusable(false);
        tile.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        if (list) {
            compact(a, ti);
            int[] cover = size(style(a), Ui.dp(a, 56));   // the row's cover in the card's shape: 56 dp square, 42 x 56 portrait, 75 x 42 wide
            ((TextView) tile.getChildAt(0)).setTextSize(24);   // a game with no picture: its letter fits the narrowest cover (42 dp)
            it.addView(tile, new LinearLayout.LayoutParams(cover[0], cover[1]));
        } else it.addView(tile, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Ui.dp(a, 140)));
        LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        TextView name = Ui.text(a, ti.name, list ? 16 : 14, R.color.bn_text, 700);
        name.setMaxLines(list ? 1 : 2);
        name.setEllipsize(android.text.TextUtils.TruncateAt.END);
        TextView sub = Ui.text(a, "", 12, R.color.bn_text_2, 500);
        if (!list) { name.setGravity(Gravity.CENTER); sub.setGravity(Gravity.CENTER); words.setPadding(Ui.dp(a, 4), Ui.dp(a, 6), Ui.dp(a, 4), 0); }
        words.addView(name, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        words.addView(sub, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams wp = list ? new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f) : new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        if (list) wp.setMarginStart(Ui.dp(a, 14));
        it.addView(words, wp);
        ti.sub = sub;
        ti.st.addTextChangedListener(new android.text.TextWatcher() {   // the state words change as the check goes on: the caption follows
            @Override public void beforeTextChanged(CharSequence s, int b, int c, int d) { }
            @Override public void onTextChanged(CharSequence s, int b, int c, int d) { }
            @Override public void afterTextChanged(android.text.Editable e) { it.post(() -> caption(ti)); }
        });
        caption(ti);
        if (box instanceof GridLayout) box.addView(it, new GridLayout.LayoutParams());
        else box.addView(it, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        if (!list) return;
        ((LinearLayout.LayoutParams) it.getLayoutParams()).topMargin = box.getChildCount() > 1 ? Ui.dp(a, 8) : 0;
    }

    /** A list cover (56 dp high at most) has no room for the veil's words or the bar: the ring and the small corner ring only; the state is in the row's second line */
    private static void compact(MainActivity a, GameGrid.TileInfo ti) {
        if (ti.ot.getParent() == ti.ov) ((ViewGroup) ti.ov).removeView(ti.ot);
        if (ti.pb.getParent() == ti.ov) ((ViewGroup) ti.ov).removeView(ti.pb);
        ViewGroup.LayoutParams rp = ti.ring.getLayoutParams();
        rp.width = rp.height = Ui.dp(a, 34);
        ti.ring.setLayoutParams(rp);
        ViewGroup.MarginLayoutParams bp = (ViewGroup.MarginLayoutParams) ti.badge.getLayoutParams();
        bp.width = bp.height = Ui.dp(a, 22);
        bp.setMargins(0, Ui.dp(a, 2), Ui.dp(a, 2), 0);
        ti.badge.setLayoutParams(bp);
        ti.badge.setPadding(Ui.dp(a, 2), Ui.dp(a, 2), Ui.dp(a, 2), Ui.dp(a, 2));
    }

    /** The caption's second line: the version, then the state when there is one to tell (Ready says nothing); while a game is prepared, the step */
    public static void caption(GameGrid.TileInfo ti) {
        if (ti.changed != null) ti.changed.run();
        if (ti.sub == null) return;
        StringBuilder sb = new StringBuilder();
        if (ti.version != null && !ti.version.isEmpty()) sb.append(ti.version);
        String s = ti.work && ti.workLine != null ? ti.workLine : ti.st.getText().toString().replaceFirst("^[\\u25CF\\u2022\\s]+", "").trim();
        boolean hidden = !ti.work && (GameGrid.kindOf(ti.st) & GameGrid.ST_HIDDEN) != 0;
        if (!s.isEmpty() && !hidden) { if (sb.length() > 0) sb.append(" · "); sb.append(s); }
        ti.sub.setText(sb);
        ti.sub.setVisibility(sb.length() == 0 ? View.GONE : View.VISIBLE);
    }

    /** How many tiles are in a line of the grid (a step down is this many places); 1 in the row and the list */
    public static int columns(LinearLayout gameBox) {
        if (gameBox == null || gameBox.getChildCount() == 0 || !(gameBox.getChildAt(0) instanceof ScrollView)) return 1;
        View in = ((ScrollView) gameBox.getChildAt(0)).getChildAt(0);
        return in instanceof GridLayout ? ((GridLayout) in).getColumnCount() : 1;
    }
}
