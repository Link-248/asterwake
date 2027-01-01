package dev.nxnative.android.play;

class LowerStats extends android.widget.LinearLayout {
    int updates, status, clears, reads;
    boolean showCpu, showCap, showSoc, showTemp, showCharge;
    LowerStats(android.content.Context c, String name) { super(c); }
    void unavailable(int id) { status = id; clears++; }
    void frames(long now, float[] rate, String driver) {
        assert now == android.os.SystemClock.elapsedRealtime();
        updates++;
    }
    boolean needsDevice() { return true; }
    void device(int temp, String load, String cap, String charge, String degrees, boolean warning) { reads++; }
}
