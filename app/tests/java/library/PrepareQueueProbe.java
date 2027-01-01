package dev.nxnative.android.library;

import java.io.File;
import java.util.List;

/** PrepareQueue on the JVM. Run by app/tests/test_android_packpolicy.py */
public final class PrepareQueueProbe {
    public static void main(String[] a) throws Exception {
        File f = new File(a[0], "queue");
        PrepareQueue.write(f, List.of("/b/job.json", "/ü/job.json"), "/a/job.json");
        check(PrepareQueue.read(f).equals(List.of("/a/job.json", "/b/job.json", "/ü/job.json")));
        PrepareQueue.write(f, List.of("/b/job.json"), null);
        check(PrepareQueue.read(f).equals(List.of("", "/b/job.json")));
        PrepareQueue.write(f, List.of(), null);
        check(PrepareQueue.read(f).equals(List.of("")));
        // a sudden restart left the file at its length with other content: no game waits, and the next write puts it right
        java.nio.file.Files.write(f.toPath(), new byte[398]);
        check(PrepareQueue.read(f).equals(List.of("")));
        java.nio.file.Files.write(f.toPath(), new byte[0]);
        check(PrepareQueue.read(f).equals(List.of("")));
        java.nio.file.Files.write(f.toPath(), new byte[] {(byte) 0xff, (byte) 0xfe, 7, '\n', '/', 'b', '\n', 0, '/', '\n'});
        check(PrepareQueue.read(f).equals(List.of("", "/b")));
        PrepareQueue.write(f, List.of(), null);
        // a reader at any moment sees a whole line of games, and never changes it
        Thread reader = new Thread(() -> {
            try { while (!Thread.interrupted()) { List<String> l = PrepareQueue.read(f); check(l.size() == 1 || l.size() == 3 && l.get(0).equals("/a")); } }
            catch (Exception e) { throw new RuntimeException(e); }
        });
        boolean[] failed = {false};
        reader.setUncaughtExceptionHandler((t, e) -> { e.printStackTrace(); failed[0] = true; });
        reader.start();
        for (int i = 0; i < 2000; i++) {
            PrepareQueue.write(f, List.of("/b", "/c"), "/a");
            PrepareQueue.write(f, List.of(), null);
            check(PrepareQueue.read(f).equals(List.of("")));
        }
        reader.interrupt(); reader.join();
        check(!failed[0]);
        List<String> line = new java.util.ArrayList<>(List.of("/a", "/b", "/c"));
        check(PrepareQueue.first(line, "/c") && line.equals(List.of("/c", "/a", "/b"))); // do this first
        check(!PrepareQueue.first(line, "/c") && !PrepareQueue.first(line, "/x") && line.equals(List.of("/c", "/a", "/b"))); // next already, or not waiting
        line = new java.util.ArrayList<>(List.of("/a", "/auto1", "/auto2"));
        PrepareQueue.add(line, "/b", p -> p.startsWith("/auto")); // what the player asks for goes before the updates
        PrepareQueue.add(line, "/b", p -> p.startsWith("/auto")); // another tap on the same game keeps its place
        check(line.equals(List.of("/a", "/b", "/auto1", "/auto2")));
        check(PrepareQueue.first(line, "/auto2"));
        List<String> wait = List.of("/shaders", "/code1", "/new", "/code2");
        check(PrepareQueue.quickFirst(wait, "/cut", p -> p.startsWith("/code")).equals(List.of("/code1", "/code2", "/cut", "/shaders", "/new"))); // new code before a long preparation that was cut off
        check(PrepareQueue.quickFirst(List.of("/shaders"), "/cut", p -> p.startsWith("/code")) == null && PrepareQueue.quickFirst(List.of(), "/cut", p -> true) == null);
        PrepareQueue.add(line, "/c", p -> p.equals("/auto1")); // (Do this first made auto2 the player's own)
        check(line.equals(List.of("/auto2", "/a", "/b", "/c", "/auto1")));
        File there = new File(a[0], "there.json"), gone = new File(a[0], "gone.json");
        java.nio.file.Files.write(there.toPath(), new byte[] {0});   // no job can be read from it now
        line = List.of("/active", there.getPath(), gone.getPath());
        List<String> repeated = List.of("/active", there.getPath(), "/active", gone.getPath(), there.getPath());
        check(PrepareQueue.waiting(repeated, p -> true).equals(line.subList(1, 3)));
        check(PrepareQueue.waiting(line, p -> false).equals(List.of(there.getPath())));   // Prepare makes the lost one's job anew
        check(PrepareQueue.waiting(line, p -> true).equals(List.of(there.getPath(), gone.getPath())));   // its storage is out
        // This job still has work to do even though the previous pack is intact.
        java.nio.file.Files.writeString(gone.toPath(), "update-v2");
        PrepareQueue.write(f, List.of(gone.getPath()), null, path -> "update-v2");
        java.nio.file.Files.delete(gone.toPath());
        check(PrepareQueue.waiting(PrepareQueue.read(f), p -> false).equals(List.of(gone.getPath())));
        // A second interruption, a reordering and a promotion preserve the original request.
        PrepareQueue.write(f, List.of(there.getPath(), gone.getPath()), null, path -> "other");
        PrepareQueue.write(f, List.of(there.getPath()), gone.getPath(), path -> "swapped");
        check("update-v2".equals(PrepareQueue.read(f).requests.get(gone.getPath())));
        check("other".equals(PrepareQueue.read(f).requests.get(there.getPath())));
        PrepareQueue.write(f, List.of(), null);
        check(PrepareQueue.read(f).requests.isEmpty());
        System.out.println("ok");
    }

    static void check(boolean ok) { if (!ok) throw new AssertionError(); }
}
