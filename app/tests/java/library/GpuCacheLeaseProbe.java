package dev.nxnative.android.library;

import java.io.BufferedReader;
import java.io.File;
import java.io.InputStreamReader;

/** A real process with its own OS lock owner. The test controls process death and the next acquisition attempt. */
public final class GpuCacheLeaseProbe {
    public static void main(String[] args) throws Exception {
        String build = args[1].isEmpty() ? null : args[1];
        File base = new File(args[0]), cache = GpuCacheLease.cacheDirectory(base, "0400000000000000", build);
        File expected = new File(base, "temp/0400000000000000" + (build == null ? "" : "/" + build));
        if (!cache.equals(expected)) throw new AssertionError(cache);
        File scope = GpuCacheLease.scope(base, "0400000000000000", build);
        GpuCacheLease game = new GpuCacheLease(scope);
        SaveStore.Lock compiler = null;
        System.out.println("ready");
        try (BufferedReader lines = new BufferedReader(new InputStreamReader(System.in))) {
            String command;
            while ((command = lines.readLine()) != null) {
                switch (command) {
                    case "play":
                        System.out.println(game.tryPlay() ? "acquired" : "waiting");
                        break;
                    case "compile":
                        if (compiler != null) throw new AssertionError("compiler already holds the writer lock");
                        compiler = GpuCacheLease.tryCompiler(scope);
                        System.out.println(compiler != null ? "acquired" : "waiting");
                        break;
                    case "priority":
                        System.out.println(GpuCacheLease.playRequested(scope) ? "play" : "none");
                        break;
                    default: throw new AssertionError(command);
                }
            }
        }
    }
}
