package dev.nxnative.android.library;

import java.io.*;
import java.nio.file.Files;
import android.system.Os;
import android.util.Log;
import static dev.nxnative.android.library.LauncherProbe.*;

public class SaveSyncTest {
    static void syncErrors(File t) throws Exception {
        SaveStore.FolderSync real = SaveStore.syncFolder;
        int[] calls = {0};
        int count = 0;
        for (int k = 0; k <= count; k++) {
            File dir = new File(t, "test" + k), s = new File(dir, "save"), d = SaveStore.device(s), from = new File(dir, "incoming");
            write(new File(s, "old"), "a"); write(new File(d, "old"), "b");
            write(new File(from, "sub/new"), "c"); write(new File(SaveStore.device(from), "new"), "d");
            int fail = k;
            calls[0] = 0;
            SaveStore.syncFolder = f -> {
                if (++calls[0] == fail) throw new IOException("storage failed");
                if (f.equals(s) && new File(s, "sub").exists() && !new File(s, "sub/new").exists())
                    check(new File(s + ".restore/sub/new").isFile(), "new subfolder synced before the move");
            };
            try {
                SaveStore.restore(from, s, new File(dir, "backups"), "copy");
                check(fail == 0, "folder error reached the caller at " + k);
            } catch (IOException e) {
                check(fail != 0 && e.getMessage().contains("storage failed"), "unexpected failure " + e);
            } finally { SaveStore.syncFolder = real; }
            if (k == 0) { count = calls[0]; check(count > 0, "no sync during restore"); }
            boolean pending = SaveStore.pending(s);
            SaveStore.recover(s);
            boolean old = new File(s, "old").exists();
            check(!SaveStore.pending(s) && (!old || !pending && k > 0)
                    && s.list().length == 1 && d.list().length == 1
                    && text(new File(s, old ? "old" : "sub/new")).equals(old ? "a" : "c")
                    && text(new File(d, old ? "old" : "new")).equals(old ? "b" : "d"), "both parts agree after error " + k);
        }
    }

    public static void main(String[] args) throws Exception {
        File f = new File(".", "missing/file");
        try { SaveStore.dirSync(f); throw new AssertionError("missing directory"); } catch (IOException expected) {}
        syncErrors(new File(".", "sync"));
        SaveStore.syncFolder = SaveSync.android();
        for (Os.fail = 1; Os.fail <= 2; Os.fail++) for (int e : new int[] {22,95,30,38,13,1,5,28}) {
            Os.error = e;
            boolean refused = false;
            try { SaveStore.dirSync(f); } catch (IOException ex) { refused = true; }
            if (refused != (e == 5 || e == 28) || Os.open != 0 || Log.warnings != 1) throw new AssertionError("errno " + e);
        }
    }
}
