package dev.nxnative.android.devices;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Build;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.function.Consumer;

/** Test the OS driver independently of a game. No model or manufacturer allowlist. */
public final class NpuDevice {
    private static final ExecutorService tests = Executors.newSingleThreadExecutor(r -> new Thread(r, "nx-npu-test"));
    private static native boolean canLoadFastRpc();
    private static native int graphArch();

    private static final class Graphs {
        static final int ARCH = bundledArch();
    }
    static int mlfgArch() { return Graphs.ARCH; }

    private static int bundledArch() {
        if (BuildConfig.NX_MLFG_ARCHES.length == 0) return 0;
        System.loadLibrary("nxaccelerator");
        int arch = graphArch();
        for (int bundled : BuildConfig.NX_MLFG_ARCHES) if (arch == bundled) return arch;
        return 0;
    }

    public static boolean fastRpc() {
        System.loadLibrary("nxaccelerator");
        return canLoadFastRpc();
    }

    private static native String[] testDrivers();

    public static String soc() {
        String maker = Build.SOC_MANUFACTURER, model = Build.SOC_MODEL;
        if (Build.UNKNOWN.equalsIgnoreCase(maker)) maker = "";
        if (Build.UNKNOWN.equalsIgnoreCase(model)) model = "";
        String soc = (maker + " " + model).trim();
        return soc.isEmpty() ? Build.HARDWARE : soc;
    }

    static void row(HomeScreen a, Consumer<Ui.Setting> add, Runnable again) {
        add.accept(new Ui.Setting(a, "⚡", Tx.s(R.string.npu_test), v -> test(a, again))
                .value(NpuHelper.label(a)).note(NpuHelper.note(a)).chevron(a));
    }

    private static final class Result {
        final String message;
        final int action;

        Result(String message, int action) {
            this.message = message;
            this.action = action;
        }
    }

    private static Result report(Activity a) {
        NpuPolicy.Access access = NpuHelper.access(a, NpuHelper.boot(a));
        if (access != NpuPolicy.Access.READY) return new Result(null, 0);
        boolean transport = fastRpc();
        String[] drivers = testDrivers();
        StringBuilder result = new StringBuilder();
        int total = 0, verified = 0;
        if (drivers != null) for (String row : drivers) {
            if (row == null || row.isEmpty()) continue;
            total++;
            boolean passed = row.charAt(0) == '+';
            if (passed) verified++;
            result.append(passed ? "\n✓ " : "\n× ").append(row.substring(1));
        }
        String summary = drivers == null ? Tx.s(R.string.npu_test_failed)
                : total == 0 ? Tx.s(R.string.npu_no_driver) : Tx.s(R.string.npu_result, verified, total);
        // An empty NNAPI inventory says nothing about the direct backends.
        // Loading FastRPC alone does not verify either graphics workload.
        boolean direct = transport && NpuSettings.AVAILABLE;
        String message = summary + result;
        if (direct) {
            String guide = Tx.s(R.string.npu_graphics) + "\n\n"
                    + Tx.s(R.string.game_performance) + " → " + Tx.s(R.string.npu_enable)
                    + "\n" + Tx.s(R.string.npu_picture_check, Tx.s(R.string.game_picture));
            message = total == 0 && drivers != null ? guide : guide + "\n\n" + message;
        } else if (verified == 0) {
            message += "\n\n" + Tx.s(R.string.npu_kit) + " · " + NpuHelper.label(a);
        }
        return new Result(message, verified > 0 || NpuHelper.GUARDED ? 0 : R.string.npu_test);
    }

    private static Result checkDevice(Activity a) {
        try {
            return report(a);
        } catch (UnsatisfiedLinkError | SecurityException e) {
            android.util.Log.w("nxlaunch", "Cannot check accelerator access", e);
            return new Result(Tx.s(R.string.npu_test_failed), 0);
        }
    }

    public static void home(HomeScreen a) {
        test(a, () -> home(a));
    }

    private static void test(HomeScreen a, Runnable changed) {
        AlertDialog dialog = new PadFocus.Builder(a).setTitle(Tx.s(R.string.npu_short) + " · " + soc())
                .setMessage(Tx.s(R.string.ready_checking))
                .setNeutralButton(Tx.s(R.string.npu_kit), (d, w) -> NpuHelper.pick(a, changed))
                .setNegativeButton(Tx.s(R.string.common_close), null)
                .setPositiveButton(Tx.s(R.string.npu_test), null).show();
        android.widget.Button action = dialog.getButton(AlertDialog.BUTTON_POSITIVE);
        action.setVisibility(android.view.View.GONE);
        Future<?> check = tests.submit(() -> {
            Result status = checkDevice(a);
            a.runOnUiThread(() -> {
                if (a.isFinishing() || a.isDestroyed() || !dialog.isShowing()) return;
                if (status.message == null) {
                    dialog.dismiss();
                    NpuSetup.open(a, false);
                    return;
                }
                dialog.setMessage(status.message);
                if (status.action == 0) return;
                action.setText(Tx.s(status.action));
                action.setOnClickListener(v -> {
                    Ui.feedback(v, android.view.HapticFeedbackConstants.VIRTUAL_KEY);
                    dialog.dismiss();
                    NpuSetup.open(a, false);
                });
                action.setVisibility(android.view.View.VISIBLE);
            });
        });
        dialog.setOnDismissListener(d -> check.cancel(false));
    }
}
