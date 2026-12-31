package dev.nxnative.android.settings;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.formats.DriverZip;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;

/** Mesa's OpenGL for the games that draw with OpenGL (platform/android/tools/mesa-gl, runtime/vulkan/vka_guestgl.c). The APK carries it packed (assets/gl/mesa-gl.zip); it is unpacked before
 *  the first start of such a game, so no other game loads it and a phone without one gives it no storage. Its folder carries the archive's SHA-256: an APK with another build unpacks that */
public final class MesaGl {
    static final String LIB = "libEGL_aw.so", ASSET = "gl/mesa-gl.zip";

    private static File root(Context c) { return new File(c.getFilesDir(), "mesa-gl"); }
    /** Where the host loads it from (DM_GL_LIB) */
    public static File lib(Context c) { return new File(new File(root(c), BuildConfig.NX_MESA_GL), LIB); }
    /** The game needs it, the APK has it, and it is not unpacked yet */
    public static boolean missing(Context c, Profile p) { return p != null && p.openGl && !BuildConfig.NX_MESA_GL.isEmpty() && !lib(c).isFile(); }

    public static void ensure(Context c, Profile p) throws IOException {
        if (missing(c, p)) try (InputStream in = c.getAssets().open(ASSET)) { DriverZip.installOnly(root(c), in, BuildConfig.NX_MESA_GL, LIB); }
    }
    private MesaGl() {}
}
