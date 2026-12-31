package dev.nxnative.android;

import java.io.File;
import java.util.List;

/**
 * ShaderResults.dropFailed on the JVM: {@code <xlate folder>} removes the results whose status is not "ok" and prints one "dropped <key>\t<status>\t<reason>" line per
 * removed result. Run by app/tests/test_android_shader_results.py, which writes the folder in vk_android_build.py's result format.
 */
public final class ShaderResultsJvmTest {
    public static void main(String[] a) throws Exception {
        if (a[0].equals("seed")) { System.out.println("seed " + ShaderResults.seed(new File(a[1]), a[2], a[3])); return; }   // seed <cache folder> <title ID> <step>
        List<ShaderResults.Failed> l = ShaderResults.dropFailed(new File(a[0]));
        for (ShaderResults.Failed f : l) System.out.println("dropped " + f.key + "\t" + f.status + "\t" + f.reason);
    }
}
