package dev.nxnative.android.devices;

import dev.nxnative.android.BuildConfig;

import android.content.Context;
import android.content.res.AssetManager;
import android.os.Build;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;

/** Immutable packaged files and writable graph caches share a private, versioned directory. */
public final class Fsr4Payload {
    static String hash(byte[] bytes) {
        try {
            byte[] digest = MessageDigest.getInstance("SHA-256").digest(bytes);
            StringBuilder hex = new StringBuilder();
            for (byte b : digest) hex.append(Integer.toHexString(256 + (b & 255)).substring(1));
            return hex.toString();
        } catch (NoSuchAlgorithmException e) { throw new AssertionError(e); }
    }

    public static File ensure(Context c) throws IOException {
        int arch = NpuDevice.mlfgArch();
        String key = BuildConfig.NX_NPU_HASH + "|" + Build.FINGERPRINT + "|" + Build.SOC_MODEL + "|" + arch;
        File root = new File(c.getNoBackupFilesDir(), "hexagon-" + hash(key.getBytes(StandardCharsets.UTF_8)));
        File complete = new File(root, ".ready");
        if (complete.isFile()) return root;
        for (String folder : new String[]{"adsp", "fsr412_lite", "params", "v" + arch}) {
            if (folder.equals("v0")) continue;
            File dir = new File(root, folder);
            if (!dir.mkdirs() && !dir.isDirectory()) throw new IOException(dir.toString());
            String base = "fsr4/" + folder;
            String[] names = c.getAssets().list(base);
            if (names == null) continue;
            for (String name : names) {
                File tmp = File.createTempFile("npu", ".tmp", dir);
                try {
                    try (InputStream in = c.getAssets().open(base + "/" + name, AssetManager.ACCESS_STREAMING);
                         OutputStream out = new FileOutputStream(tmp)) { in.transferTo(out); }
                    if (!tmp.renameTo(new File(dir, name))) throw new IOException(name);
                } finally { tmp.delete(); }
            }
        }
        if (!complete.createNewFile() && !complete.isFile()) throw new IOException(complete.toString());
        return root;
    }
}
