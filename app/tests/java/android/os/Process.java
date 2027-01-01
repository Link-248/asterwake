package android.os;

import java.util.function.IntConsumer;

public class Process {
    public static IntConsumer kill = pid -> { throw new AssertionError(pid); };
    public static int myPid() { return 1; }
    public static int myUid() { return 7; }
    public static void killProcess(int pid) { kill.accept(pid); }
}
