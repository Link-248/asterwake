package android.content.pm;

public class PackageManager {
    public static boolean installs = true;
    public static final PackageInstaller installer = new PackageInstaller();
    public PackageInstaller getPackageInstaller() { return installer; }
    public boolean canRequestPackageInstalls() { return installs; }
    public static final int MATCH_DEFAULT_ONLY = 0x10000;
    /** The device's home screen; any other package has an icon unless its name says "noicon" */
    public ResolveInfo resolveActivity(android.content.Intent i, int flags) { ResolveInfo r = new ResolveInfo(); r.activityInfo.packageName = "home.screen"; return r; }
    public android.content.Intent getLaunchIntentForPackage(String pkg) { return pkg.contains("noicon") ? null : new android.content.Intent().setPackage(pkg); }
    public static final PackageInfo info = new PackageInfo();
    public PackageInfo getPackageInfo(String name, int flags) { return info; }
}
