package dev.nxnative.android.library;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.ImportLine;
import dev.nxnative.android.formats.Nsp;
import dev.nxnative.android.formats.NspCrypto;
import dev.nxnative.android.formats.NspDump;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.formats.Streams;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.text.format.Formatter;
import android.view.WindowManager;
import android.widget.TextView;
import android.widget.Toast;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.LongConsumer;

/** Convert a picked dump to a standalone NUP in app storage. */
public final class NspImport {
    private static final AtomicBoolean busy = new AtomicBoolean();
    private volatile boolean stopped, givenUp;   // givenUp: by the player; else Home went away and the next one goes on
    /** The game version the DLC of a file made here asks for (Nup.Pkg.needs): a .nup does not carry it */
    public static final java.util.Map<String, Long> NEEDS = new java.util.concurrent.ConcurrentHashMap<>();

    public void stop() { stopped = true; }

    public static File keyFile(Context context) { return new File(context.getNoBackupFilesDir(), "prod.keys"); }

    public static synchronized void saveKeys(Context context, Uri uri) throws IOException {
        byte[] keys;
        try (InputStream in = context.getContentResolver().openInputStream(uri)) {
            if (in == null) throw new IOException("Could not open the selected key file.");
            keys = Streams.readUpTo(in, NspCrypto.MAX_KEY_FILE_SIZE + 1);
        }
        try {
            boolean title = "title.keys".equalsIgnoreCase(PickedNup.displayName(context.getContentResolver(), uri));
            if (title) NspCrypto.validateTitleKeys(new ByteArrayInputStream(keys));
            else NspCrypto.validateKeys(new ByteArrayInputStream(keys));
            Path target = title ? new File(context.getNoBackupFilesDir(), "title.keys").toPath() : keyFile(context).toPath();
            Path staged = target.resolveSibling(target.getFileName() + ".part");
            try {
                Streams.writeSynced(staged.toFile(), keys);
                Files.move(staged, target, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } finally {
                Files.deleteIfExists(staged);
            }
        } finally {
            Arrays.fill(keys, (byte) 0);
        }
    }

    private static List<File> rest = List.of();   // what waits while the player picks a file (askImportFile)
    private static boolean here;   // an import ran in this process: Home made again (a fold) is no failed try

    public static boolean running() { return busy.get(); }

    /** The player turned the question down (askImportFile): nothing waits any more */
    public static void forgetRest() { rest = List.of(); }

    /** Goes on with an import that the end of the app cut off, where it stopped; null when there is none */
    public static NspImport resume(HomeScreen a) {
        File games = CopyPlan.games(AppStorage.root(a));
        if (busy.get()) {   // Home was made again (a fold): the old one's import is still stopping
            a.getWindow().getDecorView().postDelayed(() -> { if (!a.isDestroyed()) a.resumeImport(); }, 1000);
            return null;
        }
        if (!ImportLine.work(games).exists()) return null;
        ImportLine line = new ImportLine(games);
        try {
            if (!line.load(f -> f.exists() || Nup.picked(f))) return null;
            File first = line.waiting.isEmpty() ? null : line.waiting.get(0);
            if (!here && !line.again()) a.error(Tx.s(R.string.home_import_keeps_stopping, first.getName()));
        } catch (IOException | RuntimeException e) {
            android.util.Log.w("nxnative", "[RED] Import: what was left of it cannot be read: " + e);
            line.forget();
            return null;
        }
        if (line.waiting.isEmpty()) {   // all of it was made, and Home did not get it any more
            List<File> made = List.copyOf(line.made);
            line.forget();
            if (!made.isEmpty()) a.imported(made);
            return null;
        }
        return start(a, line, List.of(), null);
    }

    public static NspImport start(HomeScreen a, File input) { return start(a, List.of(input), null); }

    public static NspImport start(HomeScreen a, List<File> inputs, Uri selectedBase) {
        LinkedHashSet<File> all = new LinkedHashSet<>();
        for (File f : inputs) all.add(PickedNup.real(a, f));   // by its own path, where the files beside it are
        all.addAll(rest);
        return start(a, new ImportLine(CopyPlan.games(AppStorage.root(a))), new ArrayList<>(all), selectedBase);
    }

    private static NspImport start(HomeScreen a, ImportLine line, List<File> inputs, Uri selectedBase) {
        if (!busy.compareAndSet(false, true)) {
            a.error(Tx.s(R.string.prepare_a_copy_is_already_running));
            return null;
        }
        if (!inputs.isEmpty()) try { line.load(f -> f.exists() || Nup.picked(f)); }   // what an import that was cut off still has to do is done with it
        catch (IOException | RuntimeException e) { android.util.Log.w("nxnative", "[RED] Import: what was left of it cannot be read: " + e); }
        here = true;
        rest = List.of();
        NspImport job = new NspImport();
        TextView progress = Ui.small(a, Tx.s(R.string.home_check_start));
        AlertDialog dialog = Ui.sheet(a, Tx.s(R.string.home_importing_dump, (inputs.isEmpty() ? line.waiting : inputs).get(0).getName()), progress)
                .setNegativeButton(R.string.common_stop, null).setCancelable(false).show();
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).setOnClickListener(v -> {
            job.givenUp = true;
            job.stop();
            v.setEnabled(false);
        });
        a.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        new Thread(() -> job.run(a, line, inputs, selectedBase, dialog, progress), "nsp-import").start();
        return job;
    }

    private void run(HomeScreen a, ImportLine line, List<File> inputs, Uri selectedBase, AlertDialog dialog, TextView progress) {
        File games = CopyPlan.games(AppStorage.root(a));
        try {
            line.run(inputs, () -> stopped, (input, output, written) -> {
                a.runOnUiThread(() -> {
                    dialog.setTitle(Tx.s(R.string.home_importing_dump, input.getName()));
                    progress.setText(Tx.s(R.string.home_check_start));
                });
                return convert(a, input, selectedBase, output, progress, written);
            }, (e, input) -> e instanceof Nsp.BaseNeeded ? baseWanted(a, (Nsp.BaseNeeded) e, false) : say(e, input, games));
        } catch (IOException | RuntimeException e) {   // the line itself cannot be written
            if (!stopped) line.problems.add(say(e, inputs.isEmpty() ? games : inputs.get(0), games));
        } finally {
            if (givenUp) {
                line.waiting.clear();
                try { line.save(); } catch (IOException e) { android.util.Log.w("nxnative", "[RED] Import: " + e); }
            }
        }
        line.originals.forEach((f, from) -> { if (line.made.contains(f)) Originals.imported(a, f, from); });
        a.runOnUiThread(() -> {
            if (stopped && !givenUp || a.isDestroyed() || a.isFinishing()) { busy.set(false); return; }   // the next Home goes on with it (resume)
            if (line.asks != null) {   // the line goes on once the player has picked what is missing
                rest = new ArrayList<>(line.waiting);
                rest.remove(line.asks);
            }
            line.needs.forEach((f, version) -> NEEDS.put(f.getPath(), version));
            line.forget();
            busy.set(false);   // not before its folder is gone: another import would lose it
            dialog.dismiss();
            a.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            if (!line.made.isEmpty()) a.imported(List.copyOf(line.made));
            if (line.partial) Toast.makeText(a, Tx.s(R.string.home_import_parts_left_out), Toast.LENGTH_LONG).show();
            if (givenUp) return;
            if (line.why instanceof Nsp.BaseNeeded) a.askImportFile(line.asks, baseWanted(a, (Nsp.BaseNeeded) line.why, selectedBase != null), true);
            else if (line.why != null) a.askImportFile(line.asks, line.why.getMessage(), false);
            else if (!line.problems.isEmpty()) a.error(Tx.s(R.string.home_dump_failed, String.join("\n\n", line.problems)));
        });
    }

    private Nsp.Built convert(HomeScreen a, File input, Uri selectedBase, File output, TextView progress, LongConsumer line) throws IOException {
        File prod = keyFile(a), titles = new File(a.getNoBackupFilesDir(), "title.keys");
        SharedPreferences originals = Prefs.open(a, "import_sources");
        Nsp.Built built;
        java.util.Map<String, String> before = new java.util.HashMap<>();
        try (InputStream in = prod.isFile() ? Files.newInputStream(prod.toPath()) : null;
             InputStream title = titles.isFile() ? Files.newInputStream(titles.toPath()) : null) {
            built = NspDump.convert(input, in, title, app -> {
                String id = String.format(Locale.ROOT, "%016X", app);
                if (selectedBase != null) {
                    File file = PickedNup.picked(a, selectedBase);
                    before.putIfAbsent(id, originals.getString(id, null));
                    originals.edit().putString(id, file.getPath()).apply();   // an import that goes on after a restart does not ask again
                    return file;
                }
                String path = originals.getString(id, null);
                if (path != null) {
                    File file = new File(path);
                    if (readableBase(file)) return file;
                }
                for (Game g : Game.load(a)) if (id.equalsIgnoreCase(g.titleId) && g.gameDir.endsWith(".nsp")) {
                    File file = PickedNup.real(a, new File(g.gameDir));
                    if (readableBase(file)) return file;
                }
                return null;
            }, app -> listed(a, app), output, a.heldForPlay(() -> stopped), new Nsp.Progress() {
                long checked, written, unpacked, shown;
                int phase;

                @Override public void accept(long saved) { line.accept(saved); }
                @Override public void checked(int n) { show(R.string.home_check_progress, checked += n); }
                @Override public void unpacked(int n) { show(R.string.home_unpack_progress, unpacked += n); }
                @Override public void written(int n) { show(R.string.home_decrypted_progress, written += n); }

                private void show(int label, long bytes) {
                    if (label == phase && bytes - shown < (shown < (8L << 20) ? 1L << 20 : 8L << 20)) return;
                    phase = label;
                    shown = bytes;
                    a.runOnUiThread(() -> progress.setText(Tx.s(label, Formatter.formatFileSize(a, bytes))));
                }
            }, -1, true);
        } catch (IOException | RuntimeException e) {
            if (!stopped) before.forEach((id, path) -> originals.edit().putString(id, path).apply());   // a wrong file picked as the game is not asked for its update again
            throw e;
        }
        SharedPreferences.Editor edit = originals.edit();
        for (long id : built.applications) edit.putString(String.format(Locale.ROOT, "%016X", id),
                (id == built.externalApplication && built.baseSource != null ? built.baseSource : input).getPath());
        edit.apply();
        return built;
    }

    /** A picker entry survives a move or loss of permission. Let the importer try the next base in that case. */
    private static boolean readableBase(File file) {
        if (!Nup.picked(file)) return file.canRead();
        try (Nup.Source source = Nup.source(file)) { return source.size > 0; }
        catch (IOException e) { return false; }
    }

    /** Whether the game of an application has a card: its update or DLC is then made as a file of its own, which the game finds (Nup.companions) */
    private static boolean listed(Context c, long app) {
        for (Game g : Game.load(c)) try {
            if ((Long.parseUnsignedLong(g.titleId, 16) & ~0xffL) == (app & ~0xffL)) return true;
        } catch (NumberFormatException e) { /* no title ID */ }
        return false;
    }

    private static String baseWanted(Context c, Nsp.BaseNeeded e, boolean wrong) {
        String id = String.format(Locale.ROOT, "%016X", e.application), name = null;
        for (Game g : Game.load(c)) if (id.equalsIgnoreCase(g.titleId)) name = g.name;
        if (name == null) name = Tx.s(R.string.game_with_id, id);
        return Tx.s(wrong ? R.string.update_wrong_game : R.string.home_update_needs_base, name);
    }

    /** What to tell the player about a file that could not be made */
    private static String say(Exception e, File input, File games) {
        if (e instanceof Nsp.Refused) return Nsp.say(((Nsp.Refused) e).plain);
        String m = String.valueOf(e.getMessage()), full = null;
        if (e instanceof Nsp.NoSpace) full = CopyPlan.fits(((Nsp.NoSpace) e).needed, games.getUsableSpace());
        else if (m.contains("ENOSPC") || m.contains("No space left")) full = CopyPlan.fits(input.length(), games.getUsableSpace());   // something else filled the storage meanwhile
        return full != null ? full : m;
    }
}
