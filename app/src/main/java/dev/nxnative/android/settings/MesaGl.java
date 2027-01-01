package dev.nxnative.android.settings;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.formats.DriverZip;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;

/** Mesa's OpenGL for the games that draw with OpenGL (platform/android/tools/mesa-gl, runtime/vulkan/vka_guestgl.c). The APK carries it packed (assets/gl/mesa-gl.zip); it is unpacked before
 *  the first start of any game (14 MB, once for each build), because the preparation does not recognise every game that asks for OpenGL, and one that gets none stops. The host loads it only when
 *  the game asks. Its folder carries the archive's SHA-256: an APK with another build unpacks that */
public final class MesaGl {
    static final String LIB = "libEGL_aw.so", ASSET = "gl/mesa-gl.zip";

    private static File root(Context c) { return new File(c.getFilesDir(), "mesa-gl"); }
    /** Where the host loads it from (DM_GL_LIB) */
    public static File lib(Context c) { return new File(new File(root(c), BuildConfig.NX_MESA_GL), LIB); }
    /** The APK has it, and it is not unpacked yet */
    public static boolean missing(Context c) { return !BuildConfig.NX_MESA_GL.isEmpty() && !lib(c).isFile(); }

    /** A failure (no storage left) is only logged: most games never ask for OpenGL */
    public static void ensure(Context c) {
        if (missing(c)) try (InputStream in = c.getAssets().open(ASSET)) { DriverZip.installOnly(root(c), in, BuildConfig.NX_MESA_GL, LIB); }
        catch (IOException e) { android.util.Log.e("nxnative", "OpenGL library not unpacked", e); }
    }
    private MesaGl() {}
}
