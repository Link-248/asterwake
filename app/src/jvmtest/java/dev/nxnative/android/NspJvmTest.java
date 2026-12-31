package dev.nxnative.android;

import dev.nxnative.android.library.Pack;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.List;

/**
 * The launcher's reading of a plaintext NSP (Nsp, Nup) on the JVM: {@code <file.nsp> <selector> <folder> <program ID>}: the NSP, the package it holds
 * (update/&lt;version&gt;, base or addon/&lt;title ID&gt;), the folder prepare nsp_extract.py unpacked that package to (its exefs/ and romfs/), and the program ID
 * its main.npdm names (none for a DLC: "-"). Every file of the folder is read through the NSP and compared; the NSP holds no file the folder lacks; the names
 * parse as NUP names do. Prints "ok &lt;n&gt;" and exits 0, or the first failure and exits 1. Compiled by app/tests/test_nsp.py with Nup, Nsp, Zstd and Pack.
 */
public final class NspJvmTest {
    private static int n;

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        n++;
    }

    static int compare(Nup nup, Nup.Pkg p, Nup.Node dir, File folder, String path) throws IOException {
        int files = 0;
        File[] here = folder.listFiles();
        List<Nup.Node> kids = nup.children(dir);
        check(here != null && here.length == kids.size(), path + ": " + kids.size() + " entries in the NSP, " + (here == null ? -1 : here.length) + " in the folder");
        for (File f : here) {
            Nup.Node k = null;
            for (Nup.Node c : kids) if (c.name.equals(f.getName())) k = c;
            check(k != null, path + "/" + f.getName() + " is not in the NSP");
            if (f.isDirectory()) { check(k.dir, path + "/" + f.getName() + " is not a directory in the NSP"); files += compare(nup, p, k, f, path + "/" + f.getName()); }
            else {
                check(!k.dir, path + "/" + f.getName() + " is a directory in the NSP");
                check(Arrays.equals(nup.read(k, -1), Files.readAllBytes(f.toPath())), path + "/" + f.getName() + " differs");
                check(k.size == f.length(), path + "/" + f.getName() + " has another size");
                files++;
            }
        }
        return files;
    }

    /** {@code beside <folder> <newer.nsp> <older.nsp> <dlc.nsp>}: the NSPs of one game in a folder, each of its own: Add game lists the newest game NSP only, the versions, DLC and holders are found beside it */
    static void beside(String[] a) throws Exception {
        File dir = new File(a[1]), newer = new File(dir, a[2]), older = new File(dir, a[3]), dlc = new File(dir, a[4]);
        java.util.List<File> games = PackFind.gamesIn(dir);
        check(games.size() == 1 && games.get(0).equals(newer), "Add game lists " + games + ", not " + newer + " alone");
        check(Nup.companions(newer).size() == 2, "companions of the newest: " + Nup.companions(newer).size());
        check(Nup.companions(dlc).isEmpty(), "companions of a DLC: " + Nup.companions(dlc).size());
        java.util.List<Long> v = DumpLayout.versions(newer);
        check(v.size() == 2 && v.get(0) < v.get(1), "versions " + v);
        Nup.Pkg po = Nup.open(older).newest();
        check(Nup.holder(newer, po.selector()).equals(older), "the holder of " + po.selector());
        check(DumpLayout.path(newer, po.version, "romfs").startsWith(older.getPath() + ":" + po.selector()), "the path of the older version: " + DumpLayout.path(newer, po.version, "romfs"));
        check(DumpLayout.exists(newer, po.version, "exefs/main"), "the older version's exefs/main");
        check(DumpLayout.npdmTitle(newer, po.version).equals(DumpLayout.npdmTitle(older, po.version)), "the program ID from the file that holds the version");
        check(DumpLayout.hasRomfs(newer, po.version), "the older version's RomFS");
        java.util.List<DumpLayout.Item> items = DumpLayout.contents(newer, null);
        check(items.stream().anyMatch(i -> i.kind.equals("dlc") && i.title.startsWith("DLC ")), "contents has a DLC: " + items);
        check(items.stream().filter(i -> i.kind.equals("update") || i.kind.equals("base")).count() == 2, "contents has two versions: " + items);
        System.out.println("ok " + n + " (beside)");
    }

    /** {@code nupbeside <folder> <game.nup> <update.nsp> <dlc.nsp>}: a .nup game with an update NSP and a DLC NSP beside it: it finds both, Add game lists the .nup alone */
    static void nupBeside(String[] a) throws Exception {
        File dir = new File(a[1]), game = new File(dir, a[2]), upd = new File(dir, a[3]), dlc = new File(dir, a[4]);
        java.util.List<File> games = PackFind.gamesIn(dir);
        check(games.size() == 1 && games.get(0).equals(game), "Add game lists " + games + ", not " + game + " alone");
        check(Nup.companions(game).size() == 2, "companions of the .nup: " + Nup.companions(game).size());
        java.util.List<Long> v = DumpLayout.versions(game);
        check(v.size() == 2 && v.get(0) == 0L, "versions " + v);
        Nup.Pkg pu = Nup.open(upd).newest();
        check(Nup.holder(game, pu.selector()).equals(upd), "the holder of " + pu.selector());
        check(Nup.holder(game, "base").equals(game), "the holder of the base");
        check(Nup.open(dlc).of(Nup.ADDON).get(0).needs == (a[4].endsWith(".nsp") ? 131072 : 0) && pu.needs == 0, "the game version the DLC asks for: " + Nup.open(dlc).of(Nup.ADDON).get(0).needs);
        check(DumpLayout.exists(game, pu.version, "exefs/main"), "the update's exefs/main");
        check(DumpLayout.npdmTitle(game, pu.version).equals(DumpLayout.npdmTitle(upd, pu.version)), "the program ID from the update's own file");
        check(DumpLayout.hasRomfs(game, pu.version), "the update's RomFS");
        java.util.List<DumpLayout.Item> items = DumpLayout.contents(game, null);
        check(items.stream().anyMatch(i -> i.kind.equals("dlc")), "contents has a DLC: " + items);
        check(items.stream().anyMatch(i -> i.kind.equals("update")), "contents has the update: " + items);
        System.out.println("ok " + n + " (nupbeside)");
    }

    /** Pack.titleIdOf on an NSP the app does not read: a Refused with the sentence for the player, and the file's name in the detail */
    static void refused(String[] a) throws Exception {
        String[] plain = {Nsp.ENCRYPTED, Nsp.CUT_OFF, Nsp.NOT_NSP, Nsp.NOT_PACKAGE, Nsp.DLC_ONLY};
        for (int i = 0; i < plain.length; i++) {
            File f = new File(a[1 + i]);
            try {
                Pack.titleIdOf(f);
                check(false, f.getName() + " was read");
            } catch (Nsp.Refused e) {
                check(e.plain.equals(plain[i]), f.getName() + ": " + e.plain);
                check(e.getMessage().startsWith(f.getName() + " cannot be used: "), f.getName() + ": detail " + e.getMessage());
            }
        }
        System.out.println("ok " + n + " (refused)");
    }

    // The script that goes into every page, run as it is: a browser window of its own ignores close()
    private static void pageScript() throws Exception {
        String test = """
                const assert = require('node:assert/strict'), vm = require('node:vm');
                for (const [code, reason] of [['close()', '4'], ['window.close()', '4'], ['nx.endApplet()', '0']]) {
                    const calls = [];
                    const w = {prompt: (...args) => { calls.push(args) }, close() {}, console, addEventListener() {},
                               document: {querySelectorAll: () => [], addEventListener() {}}};
                    w.window = w;
                    vm.runInNewContext(process.argv[1], w);
                    vm.runInNewContext('nx.other.name(1);' + code + ';close();nx.endApplet()', w);
                    assert.deepEqual(calls, [['nx.end', reason]]);
                }
                """;
        check(new ProcessBuilder("node", "-e", test, PageFiles.SHIM).inheritIO().start().waitFor() == 0, "a page ends itself once, with its reason");
    }

    public static void main(String[] a) throws Exception {
        if (a[0].equals("page-script")) { pageScript(); return; }
        if (a[0].equals("installed-update")) {
            File base = new File(a[1]), update = new File(a[2]), installed = new File(a[4]);
            Nsp.Built index;
            try (java.io.InputStream keys = Files.newInputStream(new File(a[3]).toPath())) {
                index = NspDump.convert(base, keys, null, id -> null, installed, () -> false, count -> {});
            }
            check(Nup.open(installed).resolve("base") != null, "base was not imported");
            try (java.io.InputStream keys = Files.newInputStream(new File(a[3]).toPath())) {
                NspDump.convert(update, keys, null, id -> index.applications.contains(id) ? base : null,
                        new File(a[5]), () -> false, count -> {});
            }
            return;
        }
        if (a[0].equals("page")) {   // <RomFS spec as the host gets it> <kind> <path the game gives> <address in the page>: the file as the page gets it, or "none"
            PageFiles t = PageFiles.of(a[1], Integer.parseInt(a[2]), a[3]);
            Nup.Node f = t == null ? null : t.file(a[4]);
            System.out.print(f == null ? "none" : new String(f.name.endsWith(".html") ? PageFiles.withShim(t.read(f)) : t.read(f), java.nio.charset.StandardCharsets.UTF_8));
            return;
        }
        if (a[0].equals("import")) {
            try (java.io.InputStream prod = a[2].equals("-") ? null : Files.newInputStream(new File(a[2]).toPath());
                 java.io.InputStream title = a[3].equals("-") ? null : Files.newInputStream(new File(a[3]).toPath())) {
                NspDump.convert(new File(a[1]), prod, title, app -> a[4].equals("-") ? null : new File(a[4]),
                        new File(a[5]), () -> false, count -> {});
            }
            return;
        }
        if (a[0].equals("game")) {   // <input> <keys> <output>: an import of a game that is not on the list: what is beside it goes in; prints what was joined and left out
            try (java.io.InputStream keys = Files.newInputStream(new File(a[2]).toPath())) {
                Nsp.Built b = NspDump.convert(new File(a[1]), keys, null, app -> null, app -> false, new File(a[3]), () -> false, count -> {}, a.length > 4 ? Long.parseLong(a[4]) : -1, false);
                for (File f : b.joined) System.out.println("joined " + f.getName());
                for (String s : b.skipped) System.out.println("left out " + s);
            } catch (Nsp.Refused e) {
                System.out.println("said " + e.plain);
                throw e;
            } catch (Nsp.NoSpace e) {
                System.out.println("needs " + e.needed);
                throw e;
            }
            return;
        }
        if (a[0].equals("line")) {   // <games folder> <keys> <base or "-"> <end the process at this step, -1: not> <inputs, or a folder as Add game takes it>...: Import, started again when it left something
            int[] left = {Integer.parseInt(a[4])};
            Runnable step = () -> { if (left[0]-- == 0) Runtime.getRuntime().halt(9); };
            Nsp.markEvery = 20000;
            boolean full = a.length > 5 && a[5].equals("full");   // the storage is full once a game is made
            ImportLine line = new ImportLine(new File(a[1])) {
                @Override void save() throws IOException {
                    if (full && !made.isEmpty()) throw new IOException("No space left on device");
                    super.save();
                    step.run();
                }
            };
            line.further = 1;
            java.util.List<File> inputs = new java.util.ArrayList<>();
            if (line.load(File::exists)) { if (!line.again()) System.out.println("given up"); }
            else for (int i = full ? 6 : 5; i < a.length; i++) {
                if (!new File(a[i]).isDirectory()) { inputs.add(new File(a[i])); continue; }
                for (File f : PackFind.gamesIn(new File(a[i]))) {
                    boolean imports = GameInput.imports(f);
                    if (!imports) try { Pack.playableIdOf(f); } catch (Nsp.Refused e) { imports = Nsp.imported(e.plain); }
                    if (imports) inputs.add(f); else System.out.println("as it is " + f.getName());
                }
            }
            if (!inputs.isEmpty() || !line.waiting.isEmpty()) try { line.run(inputs, () -> false, (input, output, written) -> {
                System.out.println("makes " + input.getName());
                try (java.io.InputStream keys = Files.newInputStream(new File(a[2]).toPath())) {
                    return NspDump.convert(input, keys, null, app -> a[3].equals("-") ? null : new File(a[3]), app -> false, output, () -> false, n -> { written.accept(n); step.run(); }, -1, true);
                }
            }, (e, f) -> e.getMessage()); } catch (IOException e) { if (!full) throw e; }
            for (File f : line.made) if (line.originals.containsKey(f)) System.out.println("instead of " + line.originals.get(f).stream().map(File::getName).sorted().collect(java.util.stream.Collectors.joining(" + ")));
            for (File f : line.made) System.out.println("made " + f.getName());
            for (String s : line.problems) System.out.println("problem " + s);
            if (line.asks != null) System.out.println("asks for " + line.asks.getName());
            line.forget();
            return;
        }
        if (a[0].equals("inputs")) {   // <folder>: what each file is, and what Add game lists of the folder
            File[] all = new File(a[1]).listFiles();
            Arrays.sort(all);
            for (File f : all) System.out.println(f.getName() + " " + GameInput.kind(f) + (GameInput.imports(f) ? " import" : "") + " as " + GameInput.nameFor(f.getName(), GameInput.kind(f)));
            for (File f : PackFind.gamesIn(new File(a[1]))) System.out.println("lists " + f.getName());
            return;
        }
        if (a[0].equals("validate-keys")) {
            try (java.io.InputStream keys = Files.newInputStream(new File(a[1]).toPath())) {
                NspCrypto.validateKeys(keys);
            }
            return;
        }
        if (a[0].equals("sizes")) {
            File game = new File(a[1]);
            long v = Long.parseLong(a[2]);
            System.out.println(DumpLayout.sizesEnv(game, 0, v) + "|" + Nup.displayVersion(game, v == 0 ? "base" : "update/" + v));
            return;
        }
        if (a[0].equals("metadata")) {
            Nup.Meta meta = Nup.open(new File(a[1])).gameMeta();
            check("Example Game".equals(meta.title), "converted title: " + meta.title);
            check("Example Publisher".equals(meta.publisher), "converted publisher: " + meta.publisher);
            check("2.0.7".equals(meta.version), "converted version: " + meta.version);
            check("en-US ja pl".equals(meta.languages), "converted languages: " + meta.languages);
            check(Arrays.equals(meta.icon, Files.readAllBytes(new File(a[2]).toPath())), "converted icon differs");
            return;
        }
        if (a[0].equals("decrypt")) {
            try (java.io.InputStream keys = Files.newInputStream(new File(a[2]).toPath())) {
                java.util.concurrent.atomic.AtomicLong written = new java.util.concurrent.atomic.AtomicLong();
                boolean stop = a[4].equals("stop");
                NspDump.convert(new File(a[1]), keys, null, app -> null, new File(a[3]), () -> stop && written.get() > 0,
                        count -> written.addAndGet(count));
            }
            return;
        }
        if (a[0].equals("beside")) { beside(a); return; }
        if (a[0].equals("nupbeside")) { nupBeside(a); return; }
        if (a[0].equals("refused")) { refused(a); return; }
        File nsp = new File(a[0]), folder = new File(a[2]);
        check(Nup.isNup(nsp), "isNup on a .nsp");
        check(Nup.wrongCase(new File(nsp.getParentFile(), "X.NSP")) == false, "wrongCase on a missing file");
        Nup.Ref ref = Nup.parse(nsp.getPath() + ":" + a[1] + "/romfs/a.bin");
        check(ref != null && ref.path.equals(nsp.getPath()) && ref.selector.equals(a[1]) && ref.sub.equals("romfs/a.bin"), "parse of an .nsp: name");
        check(Nup.parse(nsp.getPath()).selector == null, "parse of a bare .nsp");
        Nup nup = Nup.open(nsp);
        Nup.Pkg p = nup.resolve(a[1]);
        check(p != null, "package " + a[1]);
        if (!a[3].equals("-")) check(nup.programId().equals(a[3]), "program ID " + nup.programId());
        int files = 0;
        for (String part : new String[] {"exefs", "romfs"}) {
            File f = new File(folder, part);
            Nup.Node d = nup.lookup(p, part);
            if (!f.isDirectory()) { check(d == null || nup.children(d).isEmpty(), part + " in the NSP, not in the folder"); continue; }
            check(d != null && d.dir, part + " is not in the NSP");
            files += compare(nup, p, d, f, part);
        }
        check(files > 0, "no file compared");
        check(Nup.open(nsp) == nup, "a second open is the cached one");
        System.out.println("ok " + n + " (" + files + " files)");
    }
}
