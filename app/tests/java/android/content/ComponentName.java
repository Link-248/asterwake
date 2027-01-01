package android.content;

public class ComponentName {
    private final String name;
    public ComponentName(Context c, Class<?> service) { name = service.getName(); }
    public ComponentName(Context c, String cls) { name = cls; }
    public ComponentName(String pkg, String cls) { name = cls; }
    public String getClassName() { return name; }
}
