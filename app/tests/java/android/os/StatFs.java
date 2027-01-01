package android.os;

import java.util.HashMap;
import java.util.Map;

public class StatFs {
    public static final Map<String,Long> space = new HashMap<>();
    private final String path;
    public StatFs(String path) { this.path = path; }
    public long getAvailableBytes() { return space.getOrDefault(path, 1L << 40); }
}
