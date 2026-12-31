package dev.nxnative.android;

import java.io.File;
import java.nio.file.Files;

/** CopyPlan on the JVM (app/tests/test_android_copyplan.py): where copies go, safe names, the space check. Prints "ok" or throws */
public final class CopyPlanJvmTest {
    private static void check(boolean c, String what) { if (!c) throw new AssertionError(what); }

    /** <source> <copy> <known size?> <same start of the phone?> <end the process after so many reports, -1: not> <the source drops after so many bytes, 0: not> */
    private static void copy(String[] a) throws java.io.IOException {
        File from = new File(a[1]);
        int[] left = {Integer.parseInt(a[5])};
        long drop = Long.parseLong(a[6]);
        new CopyPlan().copy(() -> new java.io.FilterInputStream(new java.io.FileInputStream(from)) {
            long given;
            @Override public long skip(long n) throws java.io.IOException { return super.skip(n); }
            @Override public int read(byte[] b, int off, int n) throws java.io.IOException {
                if (drop > 0 && given >= drop) return -1;
                int k = super.read(b, off, Math.min(n, 1000));
                given += Math.max(k, 0);
                return k;
            }
        }, new File(a[2]), a[3].equals("1") ? from.length() : 0, a[4].equals("1"), () -> false, n -> { if (left[0]-- == 0) Runtime.getRuntime().halt(9); });
    }

    private static void resumeFull(File out) throws java.io.IOException {
        try (jdk.jfr.Recording log = new jdk.jfr.Recording()) {
            log.enable("jdk.FileForce").withoutThreshold();
            log.start();
            long size = out.length();
            long copied = new CopyPlan().copy(() -> { throw new AssertionError("reopened the source"); }, out, size, true, () -> false, n -> {});
            log.stop();
            java.nio.file.Path events = out.toPath().resolveSibling("resume.jfr");
            log.dump(events);
            check(copied == size && jdk.jfr.consumer.RecordingFile.readAllEvents(events).stream().anyMatch(e ->
                    e.getEventType().getName().equals("jdk.FileForce") && out.getPath().equals(e.getString("path"))),
                    "full-length copy accepted without a flush");
        }
    }

    public static void main(String[] args) throws java.io.IOException {
        if (args.length == 2 && args[0].equals("full")) { resumeFull(new File(args[1])); return; }
        if (args.length > 0) { copy(args); return; }
        check(Pace.pause(0) == 200 && Pace.pause(300) == 100 && Pace.pause(400) == 0 && Pace.pause(5000) == 0, "a pause only after fast work");
        long t = System.nanoTime();
        Pace pace = new Pace();
        for (int i = 0; i < 127; i++) pace.did(1 << 20);   // one pause in 127 MB
        long ms = (System.nanoTime() - t) / 1_000_000;
        check(ms >= 200 && ms < 390, "one pause, not " + ms + " ms");
        File root = new File("/storage/emulated/0/Android/data/dev.nxnative.android/files");
        check(CopyPlan.games(root).getPath().equals(root.getPath() + "/games"), "games folder");
        check(CopyPlan.isCopy(root, root + "/games/DKB"), "a copy");
        check(CopyPlan.isCopy(root, root + "/games/game.nup"), "a copied .nup");
        check(!CopyPlan.isCopy(root, root + "/games"), "the games folder itself is no copy");
        check(!CopyPlan.isCopy(root, root + "/gamesX/a"), "a sibling with the same prefix is no copy");
        check(!CopyPlan.isCopy(root, "/storage/emulated/0/Switch2/DKB"), "shared storage is no copy");
        check(!CopyPlan.isCopy(root, null), "null");
        String own = "dev.x.two", data = "/storage/emulated/0/Android/data/";
        for (String p : new String[] {data + "dev.x.two/files/packs/A", data + "dev.x.two", "/data/user/0/dev.x.two/files", "/storage/emulated/0/Download/A-work/ondevice/job.json", "/storage/1A2B-3C4D/Games/a.nup",
                "/storage/emulated/0/Download/Android/data/dev.x.one/files", null, ""})
            check(CopyPlan.otherApp(p, own) == null, "not another app's: " + p);
        for (String p : new String[] {data + "dev.x.one/files/packs/A", data + "dev.x.one", "/sdcard/android/data/dev.x.one/files", "/storage/1A2B-3C4D/Android/data/dev.x.one/files", "/data/user/0/dev.x.one/files",
                "/data/data/dev.x.one/files"})
            check("dev.x.one".equals(CopyPlan.otherApp(p, own)), "another app's: " + p + ": " + CopyPlan.otherApp(p, own));
        check("dev.x.one".equals(CopyPlan.otherApp("/storage/emulated/0/Download/../Android/data/dev.x.one/files/packs/A", own)), "another app's, by a path with ..");
        check(CopyPlan.unseen(new File("/storage/1A2B-3C4D/packs/A"), true), "a card that is not there says nothing about its pack");
        check(CopyPlan.ownHidden(data + own + "/files/packs/A", own) && !CopyPlan.ownHidden(data + "dev.x.one/files/packs/A", own) && !CopyPlan.ownHidden("/storage/emulated/0/Download/A", own),
                "the app's own folder can't be seen: nothing is known of a pack in it");
        File here = new File(System.getProperty("java.io.tmpdir"));
        check(!CopyPlan.unseen(new File(here, "no-such-pack/x"), true) && CopyPlan.unseen(here, false), "a deleted pack is gone; a folder the app may not look into is not");
        check(CopyPlan.inApp(root, root + "/packs/x") && !CopyPlan.inApp(root, root + "x/y") && !CopyPlan.inApp(root, "/sdcard/x"), "inApp");
        check("base".equals(CopyPlan.safeName(" base ")) && "a b.nup".equals(CopyPlan.safeName("a b.nup")), "plain names");
        for (String bad : new String[] {null, "", " ", ".", "..", "a/b", "a\\b", "a\0b"}) check(CopyPlan.safeName(bad) == null, "refused: " + bad);
        check(CopyPlan.shortBy(100, 100, "x") == null && CopyPlan.shortBy(0, 5, "x") == null && CopyPlan.shortBy(-1, 5, "x") == null, "a full copy, or a provider that gave no size, passes");
        check(CopyPlan.shortBy(100, 60, "g.nup").contains("40 bytes short") && CopyPlan.shortBy(100, 130, "g.nup").contains("30 bytes long"), "a short or long copy is named");
        check(CopyPlan.partOf(new File("/x/games/DKB")).getPath().equals("/x/games/DKB.part"), "part");
        File games = Files.createTempDirectory("games").toFile(), dest = new File(games, "Dump"), mine = new File(games, "Dump.part");
        check(mine.mkdir(), "user's folder");
        File slot = new File(mine, "slot");
        Files.writeString(slot.toPath(), "mine");
        File next = CopyPlan.partOf(dest);
        check(!next.exists() && games.equals(next.getParentFile()) && next.getName().endsWith(".part"), "a new copy cannot take a player's Dump.part");
        check(next.createNewFile() && !CopyPlan.partOf(dest).exists(), "two collisions");
        check(next.equals(CopyPlan.recordedPart(games, next.getPath())), "resume the recorded alternate name");
        for (String path : new String[] {null, games.getPath(), games + "/.import.part", games + "/Dump", games + "/../outside.part", games + "/Dump.part/a.part"})
            check(CopyPlan.recordedPart(games, path) == null, "not a copy record: " + path);
        File link = new File(games, "alias.part");
        Files.createSymbolicLink(link.toPath(), mine.toPath());
        check(CopyPlan.recordedPart(games, link.getPath()) == null && link.delete(), "a link cannot own its target");
        File alias = new File(mine, "link");
        Files.createSymbolicLink(alias.toPath(), slot.toPath());
        try {
            new CopyPlan().copy(() -> new java.io.ByteArrayInputStream(new byte[4]), alias, 4, false, () -> false, n -> {});
            check(false, "resuming a file cannot write through a link");
        } catch (java.io.IOException expected) { check(alias.delete(), "the link was left alone"); }
        check(Files.readString(slot.toPath()).equals("mine"), "neither taken nor cleared");
        check(next.delete() && slot.delete() && mine.delete() && games.delete(), "test cleanup");
        long g = 1L << 30;
        check(CopyPlan.fits(10 * g, 13 * g) == null, "fits");
        check(CopyPlan.fits(10 * g, 11 * g) != null && CopyPlan.fits(10 * g, 11 * g).contains("10.0 GiB"), "does not fit with the reserve: " + CopyPlan.fits(10 * g, 11 * g));
        System.out.println("ok");
    }
}
