package dev.nxnative.android.library;

import dev.nxnative.android.settings.Profile;

import android.os.StatFs;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;

/**
 * Whether a picked folder is a dump this APK can prepare: a Switch 2 dump folder (prepare/formats/gamedump.py's layout: base/, updates/&lt;version&gt;/, dlc/) or a .nup
 * (NUP.md), with the base alone, an update alone or both (DumpLayout.find), of one of the APK's games (Profile) with one of its profile's builds (game.tsv build
 * rows, Profile.buildMap), checked by the NSO build IDs of the version's modules; then the free space beside it. Reads a few headers only; a refusal says why in
 * a sentence the user can act on.
 */
public final class DumpCheck {
    /** Free space the job needs beyond the dump (ONDEVICE.md "Storage": a peak of about 1.5 GB, with the library briefly twice) */
    public static final long NEED_BYTES = 2048L << 20;

    public static final class Result {
        public File dump, work;
        public boolean turned;   // this check took the game off its own host: undone when its job can't be written (Profile.back)
        public String buildKey;
        public String titleId, error;
        public long version;               // the update's version (updates/<version>)
        public long build = -1;            // the profile's build (its build row's version) the version's code is: another number when the dump keeps that build under another version
        public Map<String, String> buildIds = new LinkedHashMap<>();   // module → its NSO build ID (32 hex digits)
        public int dlc;
        public long free = Long.MAX_VALUE;
        public int program;                // the dump's program it prepares: 0 the game, n > 0 program n (a Switch 2 Edition's program 1 without a profile: DumpLayout.find, pack_android.py --program)
        public boolean otherBuild;   // refused only for its build (DumpLayout.Found.otherBuild): Try anyway can prepare it
        public boolean untested;     // checked with Try anyway: a build the profile does not list
        public String detail = "";   // the technical part of error, for Details

        public boolean ok() { return error == null; }
    }

    private DumpCheck() {}

    public static Result check(File dump, boolean needFree) { return check(dump, needFree, false); }

    /**
     * A path inside one version of a dump, as the tools take it: a folder's &lt;dump&gt;/updates/&lt;version&gt;/&lt;sub&gt; (base/ for 0), a .nup's
     * &lt;dump&gt;.nup:update/&lt;version&gt;/&lt;sub&gt; (base for 0; NUP.md "Naming a package"); the base's when the version has no such part of its own (DumpLayout)
     */
    public static String versionPath(File dump, long version, String sub) { return DumpLayout.path(dump, version, sub); }

    /** The work folder a dump's job uses: <dump>/../<title ID>-work (the pack goes to its android-pack) */
    public static File workOf(File dump, String titleId) {
        File parent = dump.getAbsoluteFile().getParentFile();
        File root = new File(parent != null ? parent : dump, titleId + "-work");
        String key = Profile.dumpKey(dump, titleId);
        return key == null ? root : new File(root, key);
    }

    /** needFree: check the free space too (the service rechecks every destination before the first step); anyBuild: Try anyway (DumpLayout.find) */
    public static Result check(File dump, boolean needFree, boolean anyBuild) { return check(dump, needFree, anyBuild, 0); }

    /** program n &gt; 0: program n of the dump instead of the game, on the generic host (DumpLayout.find); its title ID names the work and pack folders */
    public static Result check(File dump, boolean needFree, boolean anyBuild, int program) {
        Result r = new Result();
        r.dump = dump;
        r.program = program;
        r.error = check(r, needFree, anyBuild);
        return r;
    }

    /** The dump's layout and builds (DumpLayout.find: the base, an update, or both; the version whose modules are a profile build), then the free space */
    private static String check(Result r, boolean needFree, boolean anyBuild) {
        DumpLayout.Found f = DumpLayout.find(r.dump, anyBuild, r.program);
        r.titleId = f.titleId;
        r.otherBuild = f.otherBuild;
        r.untested = f.untested;
        r.detail = f.detail;
        if (f.error != null) return f.error;
        r.version = f.version;
        r.buildKey = f.profile == null ? null : f.profile.buildKey;
        r.build = f.build;
        for (Map.Entry<String, String> e : f.buildIds.entrySet()) r.buildIds.put(e.getKey(), e.getValue());
        r.dlc = f.dlc;
        r.work = f.turn ? new File(workOf(r.dump, r.titleId), r.buildKey) : workOf(r.dump, r.titleId);   // (what workOf gives once the game is off its own host)
        String no = space(r, needFree || f.turn);   // (an older job's folder says nothing about the room for this one)
        if (no != null || !f.turn) return no;
        // Off its own host only now that this version can be prepared: a full or read-only storage leaves the prepared one playable
        if (!Profile.general(f.titleId, anyBuild)) return "This version could not be noted as the one to prepare: the device's storage is full. Free some space and try again.";
        r.turned = true;
        return null;
    }

    /** The work folder beside the dump, its free space and its ondevice/ folder (a folder dump and a .nup alike) */
    private static String space(Result r, boolean needFree) {
        String why = room(r, needFree, r.work);
        if (why != null) return why;
        File od = new File(r.work, "ondevice");
        if (!od.isDirectory() && !od.mkdirs()) return "Cannot make " + od + ": the folder beside the dump is not writable.";
        return null;
    }

    /** The pack, work files and caches may be on different volumes. Show the least room available on the preparation sheet. */
    public static String room(Result r, boolean required, File... destinations) {
        for (File dir : destinations) {
            File probe = dir.getAbsoluteFile();
            long free;
            try {
                while (probe != null && !probe.exists()) probe = probe.getParentFile();
                if (probe == null) return "Cannot locate storage for " + dir;
                free = new StatFs(probe.getPath()).getAvailableBytes();
            } catch (IllegalArgumentException | SecurityException e) {
                return "Cannot read the free space of " + dir + ".";
            }
            if (r != null) r.free = Math.min(r.free, free);
            if (required && free < NEED_BYTES)
                return String.format(Locale.ROOT, "Preparing needs %.1f GiB free. %s has %.2f GiB free.", NEED_BYTES / 1073741824.0, dir, free / 1073741824.0);
        }
        return null;
    }

    /** An NSO's module (build) ID, 32 bytes at 0x40, as 64 lower-case hex digits */
    static String nsoBuildId(File nso) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(nso, "r")) {
            byte[] h = new byte[0x60];
            f.readFully(h);
            return nsoBuildId(h, nso.getName());
        }
    }

    /** The same, of an NSO's first 0x60 bytes (a .nup's file: Nup.read) */
    static String nsoBuildId(byte[] h, String name) throws IOException { return BuildCheck.nsoBuildId(h, name); }
}
