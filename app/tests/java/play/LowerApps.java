package dev.nxnative.android.play;

class LowerApps extends android.widget.LinearLayout {
    final Runnable close;
    LowerApps(android.app.Activity a, Runnable close) { super(a); this.close = close; }
}
