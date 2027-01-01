package android.os;

import java.util.concurrent.Executor;

/** Tests can queue callbacks to control when the main thread handles them. */
public class Looper {
    public static Executor main = Runnable::run;
    public static Looper getMainLooper() { return new Looper(); }
}
