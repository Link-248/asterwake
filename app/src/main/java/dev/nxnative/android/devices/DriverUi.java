package dev.nxnative.android.devices;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.DriverZip;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.ThorProfile;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.Toast;
import java.io.File;
import java.util.ArrayList;
import java.util.List;

/** The GPU driver dialogs (GpuDriver): pick, install, remove */
public final class DriverUi {
    private DriverUi() {}

    interface Job { GpuDriver.Info run() throws Exception; }

    private static final Handler UI = new Handler(Looper.getMainLooper());

    /** A reason for the user, without a stack trace */
    static String why(Throwable e) {
        String m = e.getMessage();
        return m != null && !m.isEmpty() ? m : e.getClass().getSimpleName();
    }

    /** Runs an install off the UI thread behind a wait dialog; picks the driver only when it is installed, then says so (or why not) and runs after (on the UI
     *  thread, also after a failure; may be null). Nothing it throws reaches the app: a failed install is a message and changes no pick. */
    static void installInBackground(Activity a, String what, Job job, Runnable after) {
        Context app = a.getApplicationContext();
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.game_installing_what, what)).setCancelable(false).create();
        wait.show();
        new Thread(() -> {
            GpuDriver.Info got = null; String fail = null;
            try { got = job.run(); GpuDriver.select(app, got); }
            catch (Throwable e) { fail = why(e); }   // never let an install end the app (malformed zips throw unchecked exceptions; a huge one may run out of memory)
            final GpuDriver.Info i = got; final String f = fail;
            UI.post(() -> {
                if (!a.isFinishing() && !a.isDestroyed()) { try { wait.dismiss(); } catch (RuntimeException ignored) { /* its window is gone */ } }
                Toast.makeText(app, f != null ? Tx.s(R.string.game_gpu_driver_not_installed, f) : Tx.s(R.string.game_gpu_driver_installed_picked, i.label()), Toast.LENGTH_LONG).show();
                if (after != null) after.run();
            });
        }, "driver-install").start();
    }

    /** adb (platform/android/TESTING.md): am start … --es gpu_driver_zip <zip on the phone> installs and picks it (in the background); --es gpu_driver <folder name | system>
     *  picks an installed one (after the install when both are given) */
    public static void fromIntent(Activity a, Intent i) {
        String zip = i.getStringExtra("gpu_driver_zip"), pick = i.getStringExtra("gpu_driver");
        Runnable doPick = pick == null ? null : () -> {
            GpuDriver.Info sel = null;
            for (GpuDriver.Info d : GpuDriver.installed(a)) if (d.dir.getName().equals(pick)) sel = d;
            GpuDriver.select(a, sel);
            Toast.makeText(a, Tx.s(R.string.game_gpu_driver_colon, sel == null ? Tx.s(R.string.game_system_driver) : sel.label()), Toast.LENGTH_SHORT).show();
        };
        if (zip != null) installInBackground(a, new File(zip).getName(), () -> GpuDriver.install(a, new File(zip)), doPick);
        else if (doPick != null) doPick.run();
    }

    /** The main screen's "GPU driver…" dialog: System or an installed driver; install from a zip in the app's own folder, picked or downloaded (request = the picker's request code) */
    public static void dialog(Activity a, int request) {
        List<GpuDriver.Info> inst = new ArrayList<>();
        PadFocus.Builder builder = new PadFocus.Builder(a);
        ArrayAdapter<String> rows = new ArrayAdapter<>(builder.getContext(), android.R.layout.select_dialog_singlechoice);
        int checked = loadRows(a, inst, rows);
        AlertDialog picker = builder.setTitle(Tx.s(R.string.game_gpu_driver_takes_effect_at))
                .setSingleChoiceItems(rows, checked, (d, w) -> { GpuDriver.select(a, w == 0 ? null : inst.get(w - 1)); d.dismiss(); })
                .setPositiveButton(Tx.s(R.string.game_install), (d, w) -> installDialog(a, request))
                .setNeutralButton(inst.isEmpty() ? null : Tx.s(R.string.common_remove) + "…", null)
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        if (!inst.isEmpty()) picker.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(Ui.clickFeedback(v -> {
            int active = picker.getListView().getCheckedItemPosition() - 1;
            removeDialog(a, inst, active, () -> {
                int now = loadRows(a, inst, rows);
                picker.getListView().clearChoices();
                picker.getListView().setItemChecked(now, true);
                if (inst.isEmpty()) v.setVisibility(View.GONE);
            });
        }));
    }

    /** Row zero is always System. The remaining rows and the removal checklist share the same snapshot of installed drivers. */
    private static int loadRows(Activity a, List<GpuDriver.Info> inst, ArrayAdapter<String> rows) {
        inst.clear();
        inst.addAll(GpuDriver.installed(a));
        String selected = GpuDriver.selectedName(a);
        rows.setNotifyOnChange(false);
        rows.clear();
        rows.add(Tx.s(R.string.game_system_the_phone_s_own));
        int checked = 0;
        String recommended = ThorProfile.mainDefault();
        for (int k = 0; k < inst.size(); k++) {
            GpuDriver.Info driver = inst.get(k);
            rows.add(driver.dir.getName().equals(recommended) ? Tx.s(R.string.game_recommended_value, driver.label()) : driver.label());
            if (driver.dir.getName().equals(selected)) checked = k + 1;
        }
        rows.notifyDataSetChanged();
        return checked;
    }

    /** Keep the picker underneath. Checking a driver never picks it, and cancelling confirmation keeps the checks. */
    private static void removeDialog(Activity a, List<GpuDriver.Info> inst, int active, Runnable refresh) {
        String[] labels = new String[inst.size()];
        for (int k = 0; k < labels.length; k++) {
            GpuDriver.Info i = inst.get(k);
            labels[k] = k == active ? Tx.s(R.string.game_default_value, i.label()) : i.label();
        }
        AlertDialog list = new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_remove_drivers))
                .setMultiChoiceItems(labels, null, (d, w, on) -> {
                    AlertDialog dialog = (AlertDialog) d;
                    int count = dialog.getListView().getCheckedItemCount();
                    Button remove = dialog.getButton(AlertDialog.BUTTON_POSITIVE);
                    remove.setEnabled(count > 0);
                    remove.setText(Tx.s(R.string.game_remove_count, count));
                })
                .setPositiveButton(Tx.s(R.string.game_remove_count, 0), null)
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        Button remove = list.getButton(AlertDialog.BUTTON_POSITIVE);
        remove.setEnabled(false);
        remove.setOnClickListener(Ui.clickFeedback(v -> {
            List<GpuDriver.Info> checked = new ArrayList<>();
            List<String> names = new ArrayList<>();
            for (int k = 0; k < labels.length; k++) if (list.getListView().isItemChecked(k)) {
                checked.add(inst.get(k));
                names.add(labels[k]);
            }
            String message = String.join("\n", names) + "\n\n" + Tx.s(R.string.game_remove_driver_message);
            if (active >= 0 && list.getListView().isItemChecked(active)) message += "\n\n" + Tx.s(R.string.game_driver_reset);
            Ui.confirmDanger(a, Tx.s(R.string.game_remove_drivers_question), message, Tx.s(R.string.common_remove), () -> {
                list.dismiss();
                removeDrivers(a, checked, refresh);
            });
        }));
    }

    private static void removeDrivers(Activity a, List<GpuDriver.Info> checked, Runnable refresh) {
        Context app = a.getApplicationContext();
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.game_removing)).setCancelable(false).show();
        new Thread(() -> {
            File root = GpuDriver.root(app);
            List<File> dirs = new ArrayList<>();
            for (GpuDriver.Info i : checked) dirs.add(i.dir);
            List<File> removed = DriverZip.remove(root, dirs);
            if (removed.contains(new File(root, GpuDriver.selectedName(app)))) GpuDriver.select(app, null);
            List<String> failed = new ArrayList<>();
            for (GpuDriver.Info i : checked) if (!removed.contains(i.dir)) failed.add(i.label());
            UI.post(() -> {
                if (a.isFinishing() || a.isDestroyed()) return;
                wait.dismiss();
                refresh.run();
                if (!failed.isEmpty()) new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_not_everything_was_removed))
                        .setMessage(String.join("\n", failed)).setPositiveButton(android.R.string.ok, null).show();
            });
        }, "driver-remove").start();
    }

    private static void installDialog(Activity a, int request) {
        List<File> zips = GpuDriver.found(a);   // names only, in the app's own folder
        List<String> labels = new ArrayList<>();
        for (File f : zips) labels.add(f.getName() + Tx.s(R.string.game_the_app_s_gpu_drivers));
        labels.add(Tx.s(R.string.game_pick_a_zip));
        labels.add(Tx.s(R.string.game_download));   // DriverFetch: GitHub releases, only on a tap
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_install_a_driver_zip_with))
                .setItems(labels.toArray(new String[0]), (d, w) -> {
                    if (w == zips.size() + 1) { DriverFetch.dialog(a, request); return; }
                    if (w == zips.size()) {
                        a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")   // some providers label zips otherwise
                                .putExtra(Intent.EXTRA_MIME_TYPES, new String[] {"application/zip", "application/x-zip-compressed", "application/octet-stream"}), request);
                        return;
                    }
                    File z = zips.get(w);
                    installInBackground(a, z.getName(), () -> GpuDriver.install(a, z), null);
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The picker's result (MainActivity.onActivityResult) */
    public static void picked(Activity a, Uri uri) {
        String last = uri.getLastPathSegment();
        installInBackground(a, last == null ? Tx.s(R.string.game_the_driver) : last.replaceAll(".*[/:]", ""), () -> GpuDriver.install(a, uri), null);
    }
}
