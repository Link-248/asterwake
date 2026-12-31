package dev.nxnative.android.play;

import dev.nxnative.android.R;
import dev.nxnative.android.library.CompanionFile;
import dev.nxnative.android.settings.Mods;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.widget.Toast;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Arrays;

/** Settings for locally installed companion packages. Game identity comes from the package. */
public final class CompanionImport extends Activity {
    private static final int PICK = 1;
    private boolean picking;
    private CompanionFile pending;

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        setContentView(new android.widget.ProgressBar(this));
        getWindow().setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(Ui.col(this, R.color.bn_bg)));
        picking = saved != null && saved.getBoolean("picking");
        if (!picking) menu();
    }
    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putBoolean("picking", picking);
    }
    private void menu() {
        File[] titles = CompanionFile.root(this).listFiles(File::isDirectory);
        ArrayList<String> labels = new ArrayList<>(), ids = new ArrayList<>();
        labels.add(getString(R.string.companion_import));
        if (titles != null) {
            Arrays.sort(titles);
            for (File title : titles) {
                String id = title.getName();
                File dir = CompanionFile.active(this, id);
                if (dir != null) { ids.add(id); labels.add(CompanionFile.name(dir, id) + " · " + id); }
            }
        }
        new PadFocus.Builder(this).setTitle(R.string.companion_title)
                .setItems(labels.toArray(new String[0]), (d, which) -> {
                    if (which != 0) { choose(ids.get(which - 1), labels.get(which)); return; }
                    picking = true;
                    startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")
                            .addCategory(Intent.CATEGORY_OPENABLE), PICK);
                }).setNegativeButton(R.string.common_done, (d, w) -> finish()).setOnCancelListener(d -> finish()).show();
    }
    private void choose(String id, String title) {
        String[] choices = Arrays.copyOf(getResources().getStringArray(R.array.arr_lower_screen), 4);
        choices[Prefs.LOWER_COMPANION] = getString(R.string.companion_title);
        new PadFocus.Builder(this).setTitle(title).setSingleChoiceItems(choices, Setting.COMPANION.get(this, id), (d, mode) -> {
            Setting.COMPANION.set(this, id, mode); d.dismiss(); menu();
        }).setNegativeButton(R.string.common_back, (d, w) -> menu()).setOnCancelListener(d -> menu()).show();
    }
    private String filename(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            return c != null && c.moveToFirst() && !c.isNull(0) ? c.getString(0) : "";
        }
    }
    @Override protected void onActivityResult(int request, int result, Intent intent) {
        super.onActivityResult(request, result, intent);
        if (request != PICK) return;
        picking = false;
        if (result != RESULT_OK || intent == null || intent.getData() == null) { menu(); return; }
        Uri uri = intent.getData();
        new Thread(() -> {
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new IOException();
                CompanionFile file = CompanionFile.read(CompanionFile.root(this), in, filename(uri));
                runOnUiThread(() -> confirm(file));
            } catch (Exception e) {
                int msg = e instanceof CompanionFile.NewerRuntime ? R.string.companion_newer : R.string.companion_invalid;
                runOnUiThread(() -> { if (alive()) { Toast.makeText(this, msg, Toast.LENGTH_LONG).show(); menu(); } });
            }
        }, "companion-import").start();
    }
    private boolean alive() { return !isDestroyed() && !isFinishing(); }
    private void confirm(CompanionFile file) {
        if (!alive()) { discard(file); return; }
        File old = CompanionFile.active(this, file.id);
        if (old != null && CompanionFile.version(old).equals(file.version)) {
            discard(file); choose(file.id, file.name); return;
        }
        pending = file;
        String message = getString(R.string.companion_package, file.name, file.version, file.id);
        if (old != null) message += "\n" + getString(R.string.companion_current, CompanionFile.version(old));
        if (file.nativeModule) message += "\n\n" + getString(R.string.companion_trust);
        new PadFocus.Builder(this).setTitle(R.string.companion_import).setMessage(message)
                .setPositiveButton(R.string.game_install, (d, w) -> {
                    pending = null;
                    new Thread(() -> {
                        boolean ok;
                        try { file.install(CompanionFile.root(this)); ok = true; } catch (IOException e) { ok = false; }
                        finally { Mods.deleteTree(file.stage); }
                        final boolean installed = ok;
                        runOnUiThread(() -> {
                            if (!alive()) return;
                            if (installed) choose(file.id, file.name);
                            else { Toast.makeText(this, R.string.companion_invalid, Toast.LENGTH_LONG).show(); menu(); }
                        });
                    }, "companion-install").start();
                }).setNegativeButton(R.string.common_cancel, (d, w) -> cancel()).setOnCancelListener(d -> cancel()).show();
    }
    private static void discard(CompanionFile file) { new Thread(() -> Mods.deleteTree(file.stage), "companion-discard").start(); }
    private void cancel() { discard(pending); pending = null; menu(); }
    @Override protected void onDestroy() {
        if (pending != null) discard(pending);
        super.onDestroy();
    }
}
