package dev.nxnative.android.library;

import android.app.Application;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.base.App;
import dev.nxnative.android.play.SaveChoice;
import dev.nxnative.android.settings.Prefs;
import java.io.*;
import java.nio.file.Files;

/** Each stop and each subsequent mount run in separate JVMs so no lock or static state survives. */
public class SaveProbe {
    static final String ID = "040074A01BF12000", USER = "0".repeat(31) + "2";
    static int at, count;

    public static void tick(String op) {
        if (at > 0 && ++count == at) {
            System.out.println(op);
            System.out.flush();
            Runtime.getRuntime().halt(73);
        }
    }

    public static boolean changed(boolean ok,String op) {
        if (ok) tick(op);
        return ok;
    }

    static File failSync, failList;
    static String fault;
    public static String[] list(File dir) {
        if (!dir.equals(failList)) return dir.list();
        failList = null;
        if (fault.equals("failVerify")) at = count + 1;  // stop at the next file change after readback failed
        return null;
    }

    public static void afterSync(File f) throws IOException {
        if (!f.equals(failSync) || !SaveMigrate.hasSave(f)) return;
        if (fault.equals("failVerify")) {
            failList = f;    // cannot read back the published main save
            return;
        }
        if (fault.equals("failParent")) failList = f.getParentFile();
        throw new IOException("storage error after move");
    }

    public static void main(String[] args) throws Exception {
        App.context = new Application();
        GameActivity c = new GameActivity() {
            public File getExternalFilesDir(String type) { return new File("files").getAbsoluteFile(); }
        };
        Game g = new Game(ID, "Game", new File("games/dump").getAbsolutePath(), "pack");
        File app = AppStorage.save(c,g.titleId);
        File dump = new File(g.gameDir);
        File bk = new File("bk");
        File from = new File("input");
        String mode = args[0];
        at = Integer.parseInt(args[1]);
        if (args.length > 2 && args[2].startsWith("fail")) {
            failSync = app;
            fault = args[2];
        }
        if ((args.length > 2 ? args[2] : mode).startsWith("user"))
            Prefs.of(c).edit().putString("users", Users.FIRST + "\tA\n" + USER + "\tB\n")
                    .putString("user_default", USER).apply();
        File done = new File("done");
        if (done.exists() && Prefs.migratedFrom(c, ID) == null)
            Prefs.migratedFrom(c, ID, Files.readString(done.toPath()));
        if (new File("initialized").isDirectory()) c.failCommits("launcher");
        c.afterCommit("launcher", () -> tick("preference"));

        if (mode.equals("moved")) {
            if (SaveMigrate.migrate(Prefs.oldSaveDefault(dump,g.titleId),app).state != SaveMigrate.State.COPIED)
                throw new AssertionError("move failed");
            return;  // last rename, before remembering the copy
        }
        if (mode.equals("boot") || mode.startsWith("copy") || mode.startsWith("recover")) {
            File base = new SaveChoice(c).saveDir(dump, ID, null);

            if (mode.equals("boot")) {
                File u = Users.saveDir(base,USER);

                // hle_fs.c mounts the selected user and shared device.
                // It keeps .new until the journal has been recovered.
                for (File p : new File[] {Users.activeSave(c,base), SaveStore.device(base)}) {
                    SaveStore.recoverLocked(p);
                    if (SaveStore.marker(p,1).exists() || SaveStore.marker(p,2).exists())
                        throw new AssertionError("unfinished mount");
                    SaveStore.deleteTree(new File(p+".work"));
                    SaveStore.deleteTree(new File(p+".new"));
                }

                if (SaveStore.pending(base) || SaveStore.pending(u)
                        || SaveStore.pending(AppStorage.firstSave(c,g.titleId)))
                    throw new AssertionError("pending journal");

                if (!Folders.save(c,g).equals(base))
                    throw new AssertionError("different folders");

                // A backup visible to the player must verify.
                int verified = 0;
                for (SaveStore.Backup b : SaveStore.list(bk)) {
                    SaveStore.source(b.dir);
                    verified++;
                }
                if (verified == 0 && (new File(bk,"manual").exists()
                        || new File(bk,"one-before-restore").exists()))
                    throw new AssertionError("unreadable backup");

                String owner = Prefs.migratedFrom(c, ID);
                if (owner != null) Files.writeString(done.toPath(), owner);
                System.out.println(base);
            }
        } else if (mode.equals("swap")) {
            try (SaveStore.Lock l = SaveStore.lock(app)) {
                File next = new File(app + ".new");
                SaveStore.copyTree(from,next);
                SaveStore.swap(next,app);
            }
        } else if (mode.startsWith("backup")) {
            if (!SaveMigrate.hasSave(Folders.userSave(c,g).main) && !SaveStore.pending(Folders.userSave(c,g)))
                throw new AssertionError("no save to back up");
            SaveStore.backup(Folders.userSave(c,g),bk,"manual");
        } else {
            SaveStore.restore(
                from,Folders.userSave(c,g),bk,"one");
        }
    }
}
