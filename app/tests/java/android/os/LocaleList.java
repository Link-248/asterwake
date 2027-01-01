package android.os;
import java.util.Locale;

public class LocaleList {
    public static Locale[] phone = {};
    public boolean isEmpty() { return phone.length == 0; }
    public Locale get(int i) { return phone[i]; }
}
