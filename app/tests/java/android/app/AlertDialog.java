package android.app;

import android.content.*;

public class AlertDialog implements DialogInterface {
    public static AlertDialog last;
    public CharSequence title, message;
    public CharSequence[] items;
    private OnClickListener choose, yes, no, middle;
    private OnDismissListener dismissed;
    public void setOnDismissListener(OnDismissListener listener) { dismissed = listener; }
    private boolean showing = true;
    public boolean isShowing() { return showing; }
    public void neutral() { if (middle != null) middle.onClick(this, -3); dismiss(); }
    public void dismiss() { showing = false; if (dismissed != null) dismissed.onDismiss(this); }
    public void cancel() { dismiss(); }
    public void accept() { if (yes != null) yes.onClick(this, -1); dismiss(); }
    public void decline() { if (no != null) no.onClick(this, -2); dismiss(); }
    public void select(int i) { choose.onClick(this, i); dismiss(); }
    public static class Builder {
        final AlertDialog d = new AlertDialog();
        public Builder(Context context) {}
        public Builder setMessage(CharSequence message) { d.message = message; return this; }
        public Builder setTitle(CharSequence title) { d.title = title; return this; }
        public Builder setItems(CharSequence[] items, OnClickListener listener) { d.items = items; d.choose = listener; return this; }
        public Builder setNeutralButton(CharSequence text, OnClickListener listener) { d.middle = listener; return this; }
        public Builder setCancelable(boolean cancel) { return this; }
        public Builder setPositiveButton(int id, OnClickListener yes) { d.yes = yes; return this; }
        public Builder setPositiveButton(CharSequence text, OnClickListener yes) { d.yes = yes; return this; }
        public Builder setNegativeButton(CharSequence text, OnClickListener no) { d.no = no; return this; }
        public AlertDialog show() { return last = d; }
    }
}
