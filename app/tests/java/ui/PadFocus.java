package dev.nxnative.android.ui;

public class PadFocus {
    public static class Builder extends android.app.AlertDialog.Builder {
        public Builder(android.content.Context context) { super(context); }
        public Builder setPositiveButton(CharSequence text, android.content.DialogInterface.OnClickListener listener) {
            super.setPositiveButton(text, listener);
            return this;
        }
    }
}
