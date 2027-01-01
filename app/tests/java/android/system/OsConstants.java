package android.system;

public class OsConstants {
    public static boolean S_ISREG(int mode) { return (mode & 0170000) == 0100000; }
    public static int O_RDONLY, O_DIRECTORY, O_CLOEXEC;
    public static int EINVAL=22, EOPNOTSUPP=95, EROFS=30, ENOSYS=38, EACCES=13, EPERM=1;
}
