package android.util;

public class Log {
    public static int i(String tag, String message) { return 0; }
    public static int warnings;
    public static int w(String tag, String message, Throwable e) { warnings++; return 0; }
    public static java.util.function.Consumer<String> expectedError;
    public static int e(String tag, String message, Throwable e) {
        if (expectedError == null) throw new AssertionError(message, e);
        expectedError.accept(message);
        return 0;
    }
    public static int w(String tag, String message) { return 0; }
    public static int e(String tag, String message) { throw new AssertionError(message); }
}
