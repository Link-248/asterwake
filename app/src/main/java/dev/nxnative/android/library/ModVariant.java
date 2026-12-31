package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.base.Verdict;
import dev.nxnative.android.settings.Mods;
import dev.nxnative.android.settings.Prefs;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/** The selected code inputs and the identity of the variant built from them. */
public final class ModVariant {
    public final ArrayList<String> args = new ArrayList<>();
    public final File pack;
    public final String selection;

    public static List<File> enabled(Context c, Game game) {
        List<File> mods = new ArrayList<>();
        Set<String> off = Prefs.modsOff(c, game.titleId);
        for (File mod : Mods.list(Mods.root(c.getFilesDir(), game.titleId)))
            if (!off.contains(mod.getName()) && Mods.codeMod(mod)) mods.add(mod);
        return mods;
    }

    public ModVariant(Context c, Game game, Pack normal, List<File> mods) throws IOException {
        pack = AppStorage.moddedPack(c, game);
        Map<String, String> builds = BuildCheck.builds(normal);
        StringBuilder id = new StringBuilder(normal.dir.getPath()).append('\n').append(normal.version).append(normal.builds);
        args.add("--modules");
        args.add(String.join(",", normal.modules));
        for (File mod : mods) {
            File installed = new File(mod, ".installation");
            id.append('\n').append(mod.getName());
            if (installed.isFile()) id.append(':').append(new String(Files.readAllBytes(installed.toPath()), StandardCharsets.US_ASCII));
            List<File> payloads = new ArrayList<>(Mods.children(new File(mod, "exefs")));
            for (File entry : Mods.children(new File(mod, "exefs_patches"))) {
                if (entry.isDirectory()) payloads.addAll(Mods.children(entry));
                else payloads.add(entry);
            }
            int before = args.size();
            for (File file : payloads) {
                String module = file.getName();
                if (Mods.patchFile(file)) {
                    module = target(file, builds);
                    if (module == null) continue;   // a mod brings a patch for each version of the game
                    args.add("--mod-patches");
                } else if (Mods.moduleName(module) && file.getParentFile().getName().equals("exefs") && file.isFile()) {
                    args.add("--mod-exefs");
                } else continue;
                String arg = module + "=" + file.getPath();
                args.add(arg);
                File sidecar = new File(file.getPath() + ".sha256");
                id.append('\n').append(arg).append(':').append(file.length()).append(':').append(file.lastModified())
                        .append(':').append(sidecar.length()).append(':').append(sidecar.lastModified());
            }
            if (args.size() == before) throw new IOException(Tx.s(R.string.mods_no_target, mod.getName()));
        }
        selection = Verdict.stamp(id.toString(), BuildConfig.NX_COMMIT + "/" + BuildConfig.NX_DMSH_VK_CHAIN);
    }

    /** The module a patch is for: its folder's name, or the one with the build ID the file is named by. null when this game has no such build */
    private static String target(File file, Map<String, String> builds) throws IOException {
        String dir = file.getParentFile().getName();
        if (Mods.moduleName(dir)) return dir;
        String name = file.getName().toLowerCase(Locale.ROOT);
        String stem = name.substring(0, name.lastIndexOf('.'));
        String found = null;
        if (!stem.matches("(?:[0-9a-f]{2}){8,32}")) throw new IOException(Tx.s(R.string.mods_no_target, file.getName()));
        String full = stem + "0".repeat(64 - stem.length());
        for (Map.Entry<String, String> entry : builds.entrySet()) {
            if (!full.startsWith(entry.getValue())) continue;
            if (found != null) throw new IOException(Tx.s(R.string.mods_no_target, file.getName()));
            found = entry.getKey();
        }
        return found;
    }

    public boolean ready() {
        File file = new File(pack, "selection");
        try {
            return new File(pack, "pack.tsv").isFile() && file.length() == selection.length()
                    && Arrays.equals(Files.readAllBytes(file.toPath()), selection.getBytes(StandardCharsets.US_ASCII));
        } catch (IOException e) { return false; }
    }
}
