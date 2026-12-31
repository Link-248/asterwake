package dev.nxnative.android.library;

import dev.nxnative.android.Native;
import dev.nxnative.android.settings.Profile;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/** What the host (Native) gets of a game before it starts */
public final class GameHost {
    private static final int SETTINGS_LIMIT = 128 * 1024;

    private GameHost() {}

    /** Throws IllegalStateException with a sentence for the user when this APK can't run the game (Profile), or the host runs another one */
    public static void load(String titleId) {
        if (Profile.of(titleId) == null) throw new IllegalStateException(Profile.missing(titleId, null));
        Native.load(titleId);
    }

    /** Validates the pack against its selected title before GPU readiness or opening a save. The build's key, null for a game with a profile written by hand */
    public static String configure(Pack pack) throws IOException {
        String titleId = Native.loaded();
        pack.saveId(titleId);
        Profile profile = Profile.forBuild(titleId, pack.generatedKey());
        if (profile == null || profile.generated && profile.buildKey == null) throw new IOException("the pack does not match an imported build");
        configure(titleId, String.join(" ", pack.modules), "v" + pack.version + "\t" + String.join("\t", pack.builds), new File(pack.dir, "game.tsv"));
        return profile.buildKey;
    }

    /** surveyed: the game.tsv that the preparation made for a game without a profile of its own */
    public static void configure(String titleId, String modules, String build, File surveyed) throws IOException {
        Profile own = Profile.curated(titleId);
        String error = Native.configure(own != null ? own.hostSettings(modules, build) : read(surveyed), titleId, modules, build);
        if (error != null) throw new IOException(error);
    }

    private static String read(File surveyed) throws IOException {
        if (surveyed.length() > SETTINGS_LIMIT) throw new IOException("oversized " + surveyed.getName());
        return new String(Files.readAllBytes(surveyed.toPath()), StandardCharsets.UTF_8);
    }
}
