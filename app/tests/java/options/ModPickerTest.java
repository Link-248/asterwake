package dev.nxnative.android.options;

import android.content.*;
import android.net.Uri;
import android.os.Bundle;
import android.widget.Toast;
import dev.nxnative.android.library.*;
import dev.nxnative.android.settings.Mods;
import dev.nxnative.android.ui.Ui;
import java.io.*;
import java.nio.file.Files;
import java.util.concurrent.*;
import java.util.zip.*;

public class ModPickerTest extends Screen {
    static final Game one = new Game("0100000000000000", "Game ONE", "one", "a");
    static final Game two = new Game("0100000000001000", "Game TWO", "two", "b");
    static final Intent result = new Intent().setData(Uri.parse("content://provider/Example.zip"));
    int picks;
    Game page = one;
    public void startActivityForResult(Intent i, int code) { picks++; super.startActivityForResult(i, code); }
    public void modTick() { if (active && !finished) ModsUi.tick(this, page); }

    static class Provider extends ContentResolver {
        final CountDownLatch reading = new CountDownLatch(1), release = new CountDownLatch(1);
        int opens;
        byte[] zip;
        public InputStream openInputStream(Uri uri) {
            opens++;
            if (zip == null) return null;
            return new ByteArrayInputStream(zip) {
                public void close() throws IOException {
                    reading.countDown();
                    try { assert release.await(5, TimeUnit.SECONDS); }
                    catch (InterruptedException e) { throw new IOException(e); }
                }
            };
        }
    }

    ModPickerTest(Provider provider) { resolver = provider; modsRow = new Ui.Setting(); }

    ModPickerTest rotate() {
        active = false;
        Bundle state = new Bundle();
        savePicks(state);
        var screen = new ModPickerTest((Provider)resolver);
        screen.restorePicks(state);
        return screen;
    }

    void pick(Game game) throws Exception {
        var pick = ModsUi.class.getDeclaredMethod("pick", HomeScreen.class, Game.class, boolean.class);
        pick.setAccessible(true);
        pick.invoke(null, this, game, false);
    }

    static byte[] zip(String... names) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ZipOutputStream out = new ZipOutputStream(bytes)) {
            for (String name : names) {
                out.putNextEntry(new ZipEntry(name));
                out.write(new byte[100000]);
                out.closeEntry();
            }
        }
        return bytes.toByteArray();
    }

    void finishImport() {
        long end = System.nanoTime() + 5_000_000_000L;
        while (ModsUi.tick(this, page)) {
            assert System.nanoTime() < end;
            Thread.yield();
        }
    }

    public static void main(String[] args) throws Exception {
        Provider p = new Provider();
        var first = new ModPickerTest(p);
        File root = Mods.root(first.getFilesDir(), one.titleId);
        File old = new File(root, "Example/old");
        Files.createDirectories(old.getParentFile().toPath());
        Files.writeString(old.toPath(), "keep");
        first.pick(one);
        first.pick(two);
        assert first.picks == 1;
        int request = first.request;
        assert ModsUi.documentResult(first, request, 0, null);
        assert ModsUi.documentResult(first, request, -1, result);
        assert p.opens == 0 && first.pendingMod == null;
        first.pick(one);
        var a = first.rotate();
        p.zip = zip("romfs/new");
        for (int i = 0; i < 2; i++) assert ModsUi.documentResult(a, request, -1, result);
        assert p.reading.await(5, TimeUnit.SECONDS) && p.opens == 1;
        a.modTick();
        assert a.modsRow.progress != null;
        a.pick(two);
        assert a.picks == 0 && Toast.last.toString().contains(one.name);
        var rotated = a.rotate();
        rotated.modTick();
        assert rotated.modsRow.progress.equals(a.modsRow.progress);
        p.release.countDown();
        var next = rotated.rotate();
        next.page = two;
        next.finishImport();
        assert Toast.last.toString().contains(one.name) && Toast.last.toString().contains("Example 2");
        assert next.modsRow.value == null && next.modsRow.progress == null;
        assert new File(root, "Example 2/new").isFile() && !Mods.root(next.getFilesDir(), two.titleId).exists();
        next.page = one;
        for (byte[] input : new byte[][] {null, zip("romfs/start", "../outside"), zip("exefs/main")}) {
            next.error = null;
            p.zip = input;
            next.pick(one);
            assert ModsUi.documentResult(next, request, -1, result);
            next.finishImport();
            assert (next.error == null) == (p.opens == 4) : next.error;
            assert next.modsRow.progress == null && Files.readString(old.toPath()).equals("keep");
        }
        assert Mods.list(root).size() == 3 && next.modsRow.value != null && p.opens == 4;
    }
}
