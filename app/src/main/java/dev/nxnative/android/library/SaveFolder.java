package dev.nxnative.android.library;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.PadFocus;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;

/** Select a new save folder after any requested copy has finished and verified. */
final class SaveFolder {
    private SaveFolder() {}

    static void pick(HomeScreen a, Game g, File old, File dir, Runnable refresh) {
        if (SaveStore.same(old, dir)) { refresh.run(); return; }
        boolean copy;
        try {
            copy = isEmpty(dir) && hasSave(old);
        } catch (IOException | RuntimeException e) {
            a.error(Tx.s(R.string.err_copy_failed_save_unchanged, e.getMessage()));
            return;
        }
        if (copy) {
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_copy_the_save))
                    .setMessage(Tx.s(R.string.prepare_copy_save_question, old.toString(), dir.toString()))
                    .setPositiveButton(Tx.s(R.string.prepare_copy_and_use), (x, w) -> copySave(a, g, () -> {
                        String err = null;
                        try {
                            copyTree(old, dir);
                        } catch (IOException | RuntimeException e) {
                            err = e.getMessage() == null ? e.toString() : e.getMessage();
                        }
                        String fe = err;
                        a.runOnUiThread(() -> {
                            SaveWork.give(g.saveId());
                            if (fe != null) { a.error(Tx.s(R.string.err_copy_failed_save_unchanged, fe)); return; }
                            use(a, g, dir, refresh);
                        });
                    }))
                    .setNeutralButton(Tx.s(R.string.prepare_use_it_empty), (x, w) -> use(a, g, dir, refresh))
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        use(a, g, dir, refresh);
    }

    static void use(HomeScreen a, Game g, File dir, Runnable refresh) {
        String id = g.currentSaveId();
        if (id == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return; }
        Prefs.folder(a, "save_" + id, dir == null ? null : dir.getPath());
        refresh.run();
    }

    private static void copySave(HomeScreen a, Game g, Runnable copy) {
        if (g.currentSaveId() == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return; }
        if (!SaveWork.take(g.saveId())) { a.error(Tx.s(R.string.err_save_still_working, g.name)); return; }
        new Thread(copy, "nx-save-copy").start();
    }

    private static boolean isEmpty(File d) throws IOException {
        String[] l = d.list();
        if (l == null || Files.isSymbolicLink(d.toPath())) throw new IOException("cannot list " + d);
        return l.length == 0;
    }

    private static boolean hasSave(File save) throws IOException {
        boolean any = SaveStore.pending(save);
        for (File p : SaveStore.parts(save).values()) if (!Files.notExists(p.toPath())) any |= !isEmpty(p);
        for (File u : SaveStore.users(save)) any |= SaveStore.pending(u) || !isEmpty(u);
        return any;
    }

    /** The same checked copy as at startup. Here the player owns the surrounding folder too. */
    private static void copyTree(File from, File to) throws IOException {
        if (!isEmpty(to) || hasSave(to)) throw new IOException("no longer empty: " + to);
        for (File p : SaveStore.parts(from).values()) if (SaveStore.inside(to, p)) throw new IOException("inside the save: " + to);
        for (File u : SaveStore.users(from)) {
            if (SaveStore.inside(to, u)) throw new IOException("inside the save: " + to);
            File target = new File(to.getPath() + u.getName().substring(from.getName().length()));
            if (!Files.notExists(target.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("already exists: " + target);
        }
        File stage = SaveMigrate.staging(to), record = new File(stage.getPath() + SaveStore.MANIFEST);
        for (File f : new File[] {SaveStore.device(to), stage, new File(record.getPath() + ".tmp")})
            if (!Files.notExists(f.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("already exists: " + f);
        // A check that failed before publication leaves the migration's own record for a retry.
        if (!Files.notExists(record.toPath(), LinkOption.NOFOLLOW_LINKS) && (!Files.isRegularFile(record.toPath(), LinkOption.NOFOLLOW_LINKS)
                || !from.getAbsolutePath().equals(SaveStore.readManifest(record).source))) throw new IOException("already exists: " + record);
        SaveMigrate.Result r = SaveMigrate.migrate(from, to);
        if (r.state != SaveMigrate.State.COPIED) throw new IOException(r.message != null ? r.message : "cannot copy " + from + " to " + to);
        try (SaveStore.Lock lock = SaveStore.lock(to)) { SaveMigrate.finish(to, path -> {}); }
    }
}
