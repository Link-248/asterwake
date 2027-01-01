package android.content.pm;

public class PackageManager {
    public static boolean installs = true;
    public static final PackageInstaller installer = new PackageInstaller();
    public PackageInstaller getPackageInstaller() { return installer; }
    public boolean canRequestPackageInstalls() { return installs; }
    public static final PackageInfo info = new PackageInfo();
    public PackageInfo getPackageInfo(String name, int flags) { return info; }
}
