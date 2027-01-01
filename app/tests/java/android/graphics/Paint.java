package android.graphics;

public class Paint {
    public enum Style { STROKE }
    public enum Align { CENTER }
    private float size;
    public Paint(int flags) {}
    public void setStyle(Style s) {}
    public void setTextAlign(Align a) {}
    public void setFakeBoldText(boolean bold) {}
    public void setStrokeWidth(float w) {}
    public void setColor(int c) {}
    public void setTextSize(float s) { size = s; }
    public float measureText(String text) { return size * text.length() * .6f; }
    public float descent() { return 0; }
    public float ascent() { return 0; }
    public Typeface getTypeface() { return null; }
    public Typeface setTypeface(Typeface face) { return null; }
}
