package dev.nxnative.android.formats;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.BooleanSupplier;
import java.util.function.Predicate;

import dev.nxnative.android.formats.NspCrypto.View;
import static dev.nxnative.android.formats.Nsp.need;

/** Container selection and the lifetime of the original and reconstructed NCAs of one import. */
public final class NspDump implements Closeable {
    public interface BaseSource { File find(long application) throws IOException; }

    private final List<Closeable> opened = new ArrayList<>();
    private final File directory;
    private final BooleanSupplier stopped;
    private final Nsp.Progress progress;
    private long restoredBytes, usable = -1;
    private File output;        // what is made
    private boolean goOn;       // what an earlier run left in the directory is taken over, and what this one leaves stays there

    private NspDump(File directory, BooleanSupplier stopped, Nsp.Progress progress) {
        this.directory = directory;
        this.stopped = stopped;
        this.progress = progress;
    }

    private View open(File file) throws IOException { return GameInput.open(file, opened); }

    private View restore(View compressed, Nsp.Ent entry) throws IOException {
        File kept = kept(entry);
        Path path = kept != null ? kept.toPath() : Files.createTempFile(directory.toPath(), ".ncz-", ".part");
        RandomAccessFile temp;
        try {
            temp = new RandomAccessFile(path.toFile(), "rw");
            opened.add(temp);
        } finally {
            if (kept == null) Files.deleteIfExists(path); // The open descriptor survives. Process death releases the scratch space.
        }
        boolean old = temp.length() > 0;
        long before = restoredBytes, size = restore(compressed, temp, entry);
        if (old && !entry.name.startsWith(Nsp.hex(entry.restoredHash, 0))) {   // the phone went off before all of the earlier run was on the storage
            temp.setLength(0);
            restoredBytes = before;
            size = restore(compressed, temp, entry);
        }
        Nup.Source restored = new Nup.Source(temp.getChannel(), size, "", null);
        return new View(size, restored::read);
    }

    private long restore(View compressed, RandomAccessFile temp, Nsp.Ent entry) throws IOException {
        MessageDigest hash = Nup.sha256();
        long size = Ncz.restore(compressed, temp, hash, directory.getUsableSpace(), stopped, progress, written -> {
            restoredBytes += written;
            progress.accept(restoredBytes);
        });
        entry.restoredHash = hash.digest();
        return size;
    }

    /** Where a compressed member is unpacked to when it is to outlive the process, null when it is not: its name is its content's hash */
    private File kept(Nsp.Ent e) { return goOn && e.name.matches("[0-9a-f]{32}\\.ncz") ? new File(directory, e.name) : null; }

    /** What may be written: the rest stays free for Prepare and the saves */
    private long room() { return (usable < 0 ? directory.getUsableSpace() : usable) - CopyPlan.RESERVE; }

    /** The archive's members as they lie in source */
    private static List<Nsp.Ent> raw(View source, String name) throws IOException {
        try {
            byte[] magic = Nsp.rd(source, 0, 4, name);
            if (Nup.u32(magic, 0) == 0x30534650L) return Nsp.pfs(source, 0, source.size, name);
            long card = GameInput.cardStart(source);
            need(card >= 0, "Expected an NSP or XCI header");
            byte[] header = Nsp.rd(source, card + 0x100, 0x40, "XCI header");
            long root = Nup.u64(header, 0x30);
            need(root >= 0x140 && root <= source.size - card, "Invalid XCI root partition offset");
            long headerSize = Nup.u64(header, 0x38);
            root += card;
            Nsp.Ent secure = null;
            for (Nsp.Ent e : Nsp.fs0(source, root, source.size - root, headerSize, "XCI root", true)) {
                if (e.name.equals("secure")) {
                    need(secure == null, "Duplicate XCI secure partition");
                    secure = e;
                }
            }
            need(secure != null, "XCI has no secure partition");
            return Nsp.fs0(source, secure.off, secure.size, secure.size, "XCI secure partition", true);
        } catch (IOException e) {
            throw e instanceof Nsp.Refused ? e : new Nsp.Refused(Nsp.CUT_OFF, String.valueOf(e.getMessage()), e);   // any way the tables are wrong; the detail stays in the message
        }
    }

    /** The members mapped for reading, compressed ones restored first */
    private List<Nsp.Ent> entries(View source, NspCrypto mapped, List<Nsp.Ent> entries) throws IOException {
        long unpacked = 0, largest = 0;
        for (Nsp.Ent e : entries) {
            long size = e.name.endsWith(".ncz") ? Ncz.size(source.slice(e.off, e.size)) : 0;
            File kept = kept(e);
            unpacked += Math.max(0, size - (kept == null ? 0 : kept.length()));
            largest = Math.max(largest, size);
        }
        long needed = unpacked + Math.max(0, largest - (goOn ? output.length() : 0));
        if (largest > 0 && needed > room()) throw new Nsp.NoSpace(needed);   // restored beside the game that is made from it
        Set<String> names = new HashSet<>();
        for (Nsp.Ent e : entries) {
            Nsp.checkStopped(stopped);
            e.progress = progress;
            View bytes = source.slice(e.off, e.size);
            if (e.name.endsWith(".ncz")) {
                bytes = restore(bytes, e);
                e.name = e.name.substring(0, e.name.length() - 1) + "a";
            }
            need(names.add(e.name), "Duplicate archive entry " + e.name);
            e.off = mapped.map(bytes);
            e.size = bytes.size;
            if (e.restoredHash != null)
                Nsp.whole(Nsp.matchesDigest(mapped, e, stopped, d -> e.name.startsWith(Nsp.hex(d, 0) + ".")),
                        e.name + ": reconstructed NCA content ID mismatch");
        }
        return entries;
    }

    /** One content meta of an archive: what it is, and the members it needs */
    private static final class Part {
        final Nsp.Ent meta;
        final int type;
        final long id, app, version;
        final Set<String> contents = new HashSet<>();

        Part(Nsp.Ent meta, byte[] c) {
            this.meta = meta;
            type = c[12] & 255;
            id = Nup.u64(c, 0);
            version = Nup.u32(c, 8);
            app = type == GAME || Nup.u16(c, 14) < 8 ? id : Nup.u64(c, 0x20);
            for (int j = 0, at = 0x20 + Nup.u16(c, 14); j < Nup.u16(c, 16); j++, at += 0x38) contents.add(Nsp.hex(c, at + 0x20));
        }
    }

    private static final int GAME = 0x80, PATCH = 0x81, DLC = 0x82;

    /** Only the content metas of an archive are read: they are never compressed */
    private static List<Part> parts(View source, List<Nsp.Ent> entries, NspCrypto crypto) throws IOException {
        List<Part> out = new ArrayList<>();
        for (Nsp.Ent e : entries) if (e.name.endsWith(".cnmt.nca")) {
            Nsp.Ent mapped = new Nsp.Ent();
            mapped.name = e.name;
            mapped.size = e.size;
            mapped.off = crypto.map(source.slice(e.off, e.size));
            out.add(new Part(e, Nsp.manifest(crypto, mapped, new NcaSections())));
        }
        return out;
    }

    /** Another file of the same game that this import takes along */
    private static final class Beside {
        File file;
        View source;
        List<Nsp.Ent> entries;
        Part part;
    }

    /**
     * What lies beside the input and belongs to the same game, told by what the files hold: the game itself when the input is its update or DLC, its newest update, and
     * each DLC. A player has them as files of their own and picks any one of them. Nothing for an archive of several games
     */
    private List<Beside> beside(File input, List<Part> own, NspCrypto crypto) {
        Set<Long> apps = new HashSet<>();
        for (Part p : own) apps.add(p.app);
        File parent = input.getAbsoluteFile().getParentFile();
        File[] files = apps.size() != 1 || parent == null ? null : parent.listFiles();
        List<Beside> out = new ArrayList<>();
        if (files == null) return out;
        Arrays.sort(files);
        long app = apps.iterator().next();
        Set<String> mine = new HashSet<>();
        try { for (File f : GameInput.parts(input)) mine.add(f.getAbsolutePath()); } catch (IOException e) { return out; }
        mine.add(input.getAbsolutePath());
        Map<Long, Beside> best = new java.util.TreeMap<>();   // by title ID: the newest of each
        for (File f : files) {
            if (stopped.getAsBoolean()) return out;
            if (f.getName().startsWith(".") || mine.contains(f.getAbsolutePath()) || !(GameInput.imports(f) && (f.isDirectory() || !GameInput.isPart(f) || GameInput.split(f)) || GameInput.kind(f) == GameInput.Kind.NSP)) continue;
            try {
                View source = open(f);
                List<Nsp.Ent> entries = raw(source, f.getName());
                for (Part p : parts(source, entries, crypto)) {
                    if (p.app != app || p.type != GAME && p.type != PATCH && p.type != DLC || p.type == GAME && p.version != 0) continue;
                    if (own.stream().anyMatch(o -> o.id == p.id && o.version >= p.version)) continue;
                    Beside had = best.get(p.id);
                    if (had != null && had.part.version >= p.version) continue;
                    Beside b = new Beside();
                    b.file = f;
                    b.source = source;
                    b.entries = entries;
                    b.part = p;
                    best.put(p.id, b);
                }
            } catch (IOException | RuntimeException e) {
                // not a file of this game, as far as anyone can tell
            }
        }
        out.addAll(best.values());
        return out;
    }

    /** The members of b's content meta (and the archive's tickets), as copies: an archive can hold several of the metas taken */
    private static List<Nsp.Ent> members(Beside b) {
        List<Nsp.Ent> out = new ArrayList<>();
        for (Nsp.Ent e : b.entries) {
            if (e != b.part.meta && !e.name.endsWith(".tik") && !(e.name.matches("[0-9a-f]{32}\\.nc[az]") && b.part.contents.contains(e.name.substring(0, 32)))) continue;
            Nsp.Ent c = new Nsp.Ent();
            c.name = e.name;
            c.off = e.off;
            c.size = e.size;
            out.add(c);
        }
        return out;
    }

    /** Adds more to entries. Each archive has its own names. A shared content ID must identify identical bytes */
    private void join(List<Nsp.Ent> entries, List<Nsp.Ent> more, NspCrypto crypto) throws IOException {
        Map<String, Nsp.Ent> names = new HashMap<>();
        for (Nsp.Ent e : entries) names.put(e.name, e);
        List<Nsp.Ent> added = new ArrayList<>();
        for (Nsp.Ent e : more) {
            Nsp.Ent other = names.get(e.name);
            if (other == null) added.add(e);
            else if (e.name.endsWith(".nca") || e.name.endsWith(".tik"))
                need(e.size == other.size && Arrays.equals(Nsp.digest(crypto, e, stopped),
                        Nsp.digest(crypto, other, stopped)), "Conflicting base and update contents");
        }
        entries.addAll(added);
    }

    public static Nsp.Built convert(File input, InputStream prod, InputStream titles, BaseSource bases,
                             File output, BooleanSupplier cancelled, Nsp.Progress progress) throws IOException {
        return convert(input, prod, titles, bases, app -> true, output, cancelled, progress);
    }

    /**
     * input as a standalone NUP. The files of the same game beside it are joined into it, unless the game is on the list already (alone answers true for its application):
     * then an update or DLC becomes a file of its own beside that game. What is damaged and not the game itself is left out and named in Built.skipped
     */
    public static Nsp.Built convert(File input, InputStream prod, InputStream titles, BaseSource bases, Predicate<Long> alone,
                             File output, BooleanSupplier cancelled, Nsp.Progress progress) throws IOException {
        return convert(input, prod, titles, bases, alone, output, cancelled, progress, -1, false);
    }

    /**
     * usable: the free bytes a test pretends there are, -1 for the real ones. goOn: output's folder is this import's own; what an earlier run that was ended left there
     * is taken over, and a run that ends early leaves what it has there (the caller empties the folder when the import is given up)
     */
    public static Nsp.Built convert(File input, InputStream prod, InputStream titles, BaseSource bases, Predicate<Long> alone,
                             File output, BooleanSupplier cancelled, Nsp.Progress progress, long usable, boolean goOn) throws IOException {
        try (NspDump dump = new NspDump(output.getAbsoluteFile().getParentFile(), cancelled, progress)) {
            dump.usable = usable;
            dump.output = output;
            dump.goOn = goOn;
            View source = dump.open(input);
            List<Nsp.Ent> found = raw(source, input.getName());
            try (NspCrypto crypto = new NspCrypto(prod)) {
                if (titles != null) crypto.titleKeys(titles);
                List<Beside> near = List.of();
                Set<Long> applications = new HashSet<>();
                try {
                    List<Part> own = parts(source, found, crypto);
                    for (Part p : own) applications.add(p.app);
                    near = dump.beside(input, own, crypto);
                } catch (IOException | RuntimeException e) {
                    // build0 reads the same metas and says what is wrong with them
                }
                boolean together = applications.stream().noneMatch(alone);
                List<Nsp.Ent> entries = dump.entries(source, crypto, found), all = new ArrayList<>(entries);
                List<String> left = new ArrayList<>();
                List<File> taken = new ArrayList<>();
                if (together) for (Beside b : near) {
                    try {
                        dump.join(all, dump.entries(b.source, crypto, members(b)), crypto);
                        taken.add(b.file);
                    } catch (IOException | RuntimeException e) {
                        Nsp.checkStopped(cancelled);
                        if (e instanceof Nsp.NoSpace) throw e;
                        left.add(b.file.getName() + ": " + e.getMessage());
                    }
                }
                Nsp.Built built;
                try {
                    built = dump.build(all, input, near, bases, crypto);
                } catch (IOException | RuntimeException e) {
                    Nsp.checkStopped(cancelled);
                    if (taken.isEmpty()) throw e;
                    built = dump.build(entries, input, near, bases, crypto);   // without the files beside it, the last of which spoiled it
                    for (File f : taken) left.add(f.getName() + ": " + e.getMessage());
                    taken.clear();
                }
                built.skipped.addAll(left);
                built.joined.addAll(taken);
                Nsp.finish(crypto, built, output, dump.room(), goOn, cancelled, progress, dump.restoredBytes);
                return built;
            }
        }
    }

    /** The package tables of entries. An update that needs its game takes it from bases, else from the files beside the input */
    private Nsp.Built build(List<Nsp.Ent> entries, File input, List<Beside> near, BaseSource bases, NspCrypto crypto) throws IOException {
        try {
            return Nsp.build0(crypto, input.getName(), entries, new NcaSections(), stopped);
        } catch (Nsp.BaseNeeded missing) {
            File file = bases.find(missing.application);
            if (file == null) for (Beside b : near) if (b.part.type == GAME && b.part.id == missing.application) file = b.file;
            if (file == null) throw missing;
            View original;
            try { original = open(file); }
            catch (IOException e) {
                missing.initCause(e);
                throw missing;
            }
            List<Nsp.Ent> base = entries(original, crypto, raw(original, file.getName()));
            for (Nsp.Ent e : base) e.requestedBase = missing.application;
            List<Nsp.Ent> all = new ArrayList<>(entries);
            join(all, base, crypto);
            Nsp.Built built = Nsp.build0(crypto, input.getName(), all, new NcaSections(), stopped);
            built.baseSource = file;
            built.externalApplication = missing.application;
            return built;
        }
    }

    @Override public void close() throws IOException {
        IOException last = null;
        for (Closeable c : opened) {
            try { c.close(); } catch (IOException e) { last = e; }
        }
        if (last != null) throw last;
    }
}
