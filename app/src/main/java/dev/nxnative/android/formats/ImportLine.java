package dev.nxnative.android.formats;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Collection;
import java.util.List;
import java.util.UUID;
import java.util.function.BiFunction;
import java.util.function.BooleanSupplier;
import java.util.function.LongConsumer;
import java.util.function.Predicate;

/**
 * The files Import was asked for, one after the other, and what is made of them. All of it lies in one folder of the games folder until Home has the games, so that the
 * end of the app at any moment loses nothing: the next start goes on with the same file where it stopped (NspDump.convert, goOn). No Android classes
 */
public class ImportLine {
    /** Makes output from input in output's folder, going on with what an earlier run left there */
    public interface Make { Nsp.Built make(File input, File output, LongConsumer written) throws IOException; }

    private static final int MAX_TRIES = 3;   // starts in a row that got no further: an import that ends the app is not started for ever
    long further = 256L << 20;   // this much more than any run before is further
    private final File games, work, queue, output;
    private long best;
    private int tries;
    public final List<File> waiting = new ArrayList<>(), made = new ArrayList<>();
    /** The file that needs the player, and what for (Nsp.BaseNeeded, NspCrypto.MissingKey) */
    public File asks;
    public IOException why;
    public final java.util.Map<File, Long> needs = new java.util.HashMap<>();   // the game version the DLC in a made file asks for
    public final java.util.Map<File, List<File>> originals = new java.util.HashMap<>();   // the files a made file holds all of; none when something was left out
    public final List<String> problems = new ArrayList<>();
    public boolean partial;

    public ImportLine(File games) {
        this.games = games;
        work = work(games);
        queue = new File(work, "queue");
        output = new File(work, "game");
    }

    /** Named as an unfinished copy is, which Settings › Storage offers to delete */
    public static File work(File games) { return new File(games, ".import.part"); }

    /** Reads what an earlier run of the app left; false when there is nothing to do */
    public boolean load(Predicate<File> there) throws IOException {
        if (!queue.isFile()) { forget(); return false; }
        for (String l : new String(Files.readAllBytes(queue.toPath()), StandardCharsets.UTF_8).split("\n")) {
            if (l.length() < 2) continue;
            String v = l.substring(1);
            if (l.charAt(0) == 't') tries = Integer.parseInt(v);
            else if (l.charAt(0) == 'b') best = Long.parseLong(v);
            else if (l.charAt(0) == 'w') { if (there.test(new File(v))) waiting.add(new File(v)); }
            else if (l.charAt(0) == 'm') {
                File f = new File(v);
                if (!f.exists() && whole(output)) {   // the app ended between the two
                    Files.move(output.toPath(), f.toPath(), StandardCopyOption.ATOMIC_MOVE);
                    clean();   // what this game was unpacked to takes the next one's space
                }
                if (f.exists()) made.add(f);
            }
        }
        if (waiting.isEmpty() && made.isEmpty()) { forget(); return false; }
        return true;
    }

    private static boolean whole(File f) {
        try { Nup.open(f); return true; } catch (IOException | RuntimeException e) { return false; }
    }

    /** One more start of the app in the middle of it; false when it has been started too often without getting further, and the first file is given up */
    public boolean again() throws IOException {
        if (waiting.isEmpty()) return true;
        if (++tries <= MAX_TRIES) { save(); return true; }
        waiting.remove(0);
        best = tries = 0;
        clean();
        save();
        return false;
    }

    public void save() throws IOException {
        StringBuilder s = new StringBuilder("t" + tries + "\nb" + best + "\n");
        for (File f : waiting) s.append('w').append(f.getPath()).append('\n');
        for (File f : made) s.append('m').append(f.getPath()).append('\n');
        Files.createDirectories(work.toPath());
        File next = new File(work, "queue.next");
        Streams.writeSynced(next, s.toString().getBytes(StandardCharsets.UTF_8));
        Files.move(next.toPath(), queue.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
    }

    public void forget() { clean(); delete(queue); delete(work); }

    /** Everything but the line itself */
    private void clean() {
        File[] l = work.listFiles();
        if (l != null) for (File f : l) if (!f.equals(queue)) delete(f);
    }

    private static void delete(File f) { if (f.exists() && !f.delete()) System.err.println("[RED] Import could not delete " + f); }

    private void written(long n) {
        if (n < best + further) return;
        best = n;
        tries = 0;
        try { save(); } catch (IOException e) { /* the next one, or the import itself, says it */ }
    }

    /** What went in with an earlier file is not made again, and an update whose game comes later in the line waits for it */
    public void run(Collection<File> inputs, BooleanSupplier stopped, Make make, BiFunction<Exception, File, String> say) throws IOException {
        for (File f : inputs) if (!waiting.contains(f)) waiting.add(f);
        save();
        boolean several = waiting.size() > 1;
        List<File> later = new ArrayList<>();
        while (!waiting.isEmpty() && !stopped.getAsBoolean()) {
            File input = waiting.get(0), dest = null;
            boolean again = false;
            List<File> done = new ArrayList<>(List.of(input));
            try {
                Nsp.Built built = make.make(input, output, this::written);
                Nsp.checkStopped(stopped);
                for (File f : waiting) for (File j : built.joined) if (f.getAbsoluteFile().equals(j.getAbsoluteFile())) done.add(f);
                for (String s : built.skipped) System.err.println("[RED] Import left out " + s);
                partial |= !built.skipped.isEmpty();
                dest = new File(games, UUID.randomUUID() + ".nup");
                if (built.skipped.isEmpty()) {
                    List<File> all = new ArrayList<>(List.of(input));
                    all.addAll(built.joined);
                    originals.put(dest, all);
                }
                for (Nup.Pkg p : built.packages) if (p.needs > 0) needs.merge(dest, p.needs, Math::max);
            } catch (IOException | RuntimeException e) {
                if (stopped.getAsBoolean()) return;   // what there is of it stays: the next start goes on with it, or forget() deletes it
                boolean base = e instanceof Nsp.BaseNeeded;
                if (base && several && !later.contains(input)) { later.add(input); again = true; }
                else if (e instanceof NspCrypto.MissingKey || base && !several) { asks = input; why = (IOException) e; }
                else {
                    System.err.println("[RED] Import: " + input.getName() + ": " + e);
                    problems.add((several ? input.getName() + ": " : "") + say.apply(e, input));
                }
            }
            waiting.removeAll(done);
            if (again) waiting.add(input);
            best = tries = 0;
            if (dest != null) made.add(dest);
            try { save(); }   // before the game gets its name: load() gives it the name when the app ends here
            finally {   // also when the line cannot be written (a full storage): the game is whole
                if (dest != null) try { Files.move(output.toPath(), dest.toPath(), StandardCopyOption.ATOMIC_MOVE); }
                catch (IOException e) { made.remove(dest); throw e; }
            }
            clean();
            if (asks != null) return;
        }
    }
}
