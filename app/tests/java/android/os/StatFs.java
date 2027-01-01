package android.os;

import java.util.HashMap;
import java.util.Map;

public class StatFs {
    public static final Map<String,Long> space = new HashMap<>();
    public static long free = 1L << 40;
    private final String path;
    public StatFs(String path) { this.path = path; }
    public long getAvailableBytes() { return space.getOrDefault(path, free); }
}
