package dev.nxnative.android.devices;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.NpuLink;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.provider.Settings;
import android.util.Log;
import android.widget.LinearLayout;

/** One foreground guide shared by Home and game launch. Only the caller may start a hardware test. */
public final class NpuSetup extends Activity {
    public static final int REQUEST = 7844, FEATURE = 7845, ENABLE = 7846;
    private boolean support, installingSupport;
    private static final String DEFERRED = "npu_support_deferred";
    private static final int SOURCES = 1, EXTERNAL = 2;
    private AlertDialog dialog;
    private NpuInstall install;
    private boolean game, resumed;
    private String opened;
    private int openedBoot = -1;

    public static void open(Activity caller, boolean game) {
        caller.startActivityForResult(new Intent(caller, NpuSetup.class).putExtra("game", game), REQUEST);
    }

    public static boolean missing(Activity a, NpuPolicy.Workloads work) {
        return work.needsSupport() && supportMissing(a);
    }

    private static boolean supportMissing(Activity a) {
        return !BuildConfig.NX_SUPPORT_SHA256.isEmpty() && NpuLink.state(a) != NpuLink.State.READY;
    }

    static boolean needed(Activity a, boolean support) {
        return support && supportMissing(a) || NpuHelper.access(a, NpuHelper.boot(a)) != NpuPolicy.Access.READY;
    }

    /** From a game's switch: every missing step in turn. RESULT_OK only once the NPU can be used. */
    static void enable(Activity a, boolean support) {
        a.startActivityForResult(new Intent(a, NpuSetup.class)
                .putExtra("support", support && supportMissing(a)), ENABLE);
    }

    public static boolean deferred(Activity a) {
        return BuildConfig.NX_SUPPORT_SHA256.equals(Prefs.of(a).getString(DEFERRED, ""));
    }

    public static void feature(Activity a, boolean inGame) {
        a.startActivityForResult(new Intent(a, NpuSetup.class).putExtra("game", inGame)
                .putExtra("support", true), inGame ? REQUEST : FEATURE);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        game = getIntent().getBooleanExtra("game", false);
        support = getIntent().getBooleanExtra("support", false);
        if (state != null) {
            installingSupport = state.getBoolean("installingSupport");
            opened = state.getString("opened");
            openedBoot = state.getInt("boot", -1);
        } else if (game && !support) {
            // Automatic requests are reserved for a single OS provider or a user-pinned app.
            NpuHelper.Plan auto = NpuHelper.prepare(this, null, false, true);
            if (auto.key != null) {
                launch(auto);
                return;
            }
        }
        install = (NpuInstall) getLastNonConfigurationInstance();
        if (install == null) refresh("");
        else {
            showProgress();
            install.attach(this);
        }
    }

    @Override public Object onRetainNonConfigurationInstance() {
        if (install != null) install.attach(null);
        return install;
    }

    private void decline() {
        Prefs.of(this).edit().putString(DEFERRED, BuildConfig.NX_SUPPORT_SHA256).commit();
        finish();
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        state.putBoolean("installingSupport", installingSupport);
        state.putString("opened", opened);
        state.putInt("boot", openedBoot);
        super.onSaveInstanceState(state);
    }

    private NpuPolicy.Step step(NpuHelper.Plan plan) {
        boolean kit = plan.helper == null && NpuHelper.usesKit(this);
        return NpuPolicy.step(plan.access, NpuHelper.GUARDED, plan.helper != null, kit,
                kit && NpuHelper.kitIssue(this) == R.string.npu_absent,
                !BuildConfig.NX_NPU_KIT_SHA256.isEmpty(), opened != null && opened.equals(plan.identity()),
                plan.boot, openedBoot);
    }

    private void refresh(String notice) {
        if (isFinishing() || isDestroyed()) return;
        if (dialog != null) dialog.dismiss();
        if (support) {
            NpuLink.State state = NpuLink.state(this);
            if (state != NpuLink.State.READY) {
                boolean trusted = state == NpuLink.State.INSTALL;
                String size = android.text.format.Formatter.formatShortFileSize(this, BuildConfig.NX_SUPPORT_SIZE);
                String detail = trusted ? Tx.s(R.string.npu_support_note, size) : Tx.s(R.string.npu_support_invalid);
                PadFocus.Builder prompt = new PadFocus.Builder(this);
                prompt.setTitle(Tx.s(R.string.npu_support)).setMessage(notice.isEmpty() ? detail : notice + "\n\n" + detail)
                        .setNegativeButton(Tx.s(R.string.game_not_now), (d, w) -> decline())
                        .setOnCancelListener(d -> decline());
                if (trusted) prompt.setPositiveButton(Tx.s(R.string.game_install), (d, w) -> requestInstall(true));
                dialog = prompt.show();
                return;
            }
            Prefs.of(this).edit().remove(DEFERRED).apply();
            if (NpuHelper.access(this, NpuHelper.boot(this)) == NpuPolicy.Access.READY) {
                setResult(RESULT_OK);
                finish();
                return;
            }
        }
        NpuHelper.Plan plan = NpuHelper.setup(this);
        NpuPolicy.Step current = step(plan);
        String kit = Tx.s(R.string.npu_thor);
        int action;
        String body;
        boolean warn = true;
        switch (current) {
            case READY:
                setResult(RESULT_OK);
                finish();
                return;
            case INSTALL:
                body = Tx.s(R.string.npu_included, kit) + "\n\n" + Tx.s(R.string.npu_risk);
                action = R.string.game_install;
                break;
            case RELEASES:
                body = Tx.s(NpuHelper.kitIssue(this), kit) + "\n\n" + Tx.s(R.string.npu_risk);
                action = R.string.npu_get;
                break;
            case OPEN:
                if (NpuPolicy.KIT.equals(plan.helper.getPackage())) {
                    body = Tx.s(R.string.npu_switch, kit) + "\n\n" + Tx.s(R.string.npu_risk);
                    action = R.string.npu_open;
                } else {
                    body = plan.helper.getPackage() + "\n\n" + Tx.s(R.string.npu_return);
                    action = R.string.npu_open_helper;
                }
                break;
            case CONFIRM:
                body = plan.helper.getPackage() + "\n\n" + Tx.s(R.string.npu_confirm);
                warn = false;
                action = R.string.npu_active;
                break;
            default:
                body = Tx.s(NpuHelper.GUARDED ? R.string.npu_test_guard : R.string.npu_builtin)
                        + "\n\n" + Tx.s(R.string.npu_kit) + " · " + NpuHelper.label(this);
                warn = false;
                action = R.string.prepare_retry;
                break;
        }
        if (plan.access == NpuPolicy.Access.BLOCKED) body = Tx.s(R.string.npu_stopped) + "\n\n" + body;
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        if (!notice.isEmpty()) Ui.add(box, Ui.heading(this, notice), 8);
        Ui.add(box, Ui.body(this, body), 8);
        if (warn) {
            LinearLayout caution = Ui.inner(this, R.color.bn_warn_tint);
            Ui.add(caution, Ui.body(this, Tx.s(R.string.npu_warning)), 0);
            Ui.add(box, caution, Ui.GAP);
        }
        if (current != NpuPolicy.Step.CONFIRM && NpuPolicy.manual(plan.access, plan.boot, plan.boot))
            Ui.add(box, Ui.button(this, Tx.s(R.string.npu_manual), Ui.Kind.TONAL, v -> manual(plan.boot)), Ui.GAP);
        dialog = Ui.sheet(this, Tx.s(R.string.npu_test) + " · " + NpuDevice.soc(), box)
                .setPositiveButton(Tx.s(action), (d, w) -> advance(current, plan.identity()))
                .setNegativeButton(Tx.s(game ? R.string.game_not_now : R.string.common_close), (d, w) -> finish())
                .setNeutralButton(Tx.s(R.string.npu_kit), null)
                .setOnCancelListener(d -> finish()).show();
        dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(Ui.clickFeedback(v -> NpuHelper.pick(this, () -> {
            opened = null;
            refresh("");
        })));
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).requestFocus();
    }

    private void manual(int shownBoot) {
        dialog.dismiss();
        dialog = new PadFocus.Builder(this)
                .setTitle(Tx.s(R.string.npu_manual)).setMessage(Tx.s(R.string.npu_confirm))
                .setPositiveButton(Tx.s(R.string.npu_active), (d, w) -> {
                    NpuHelper.Plan fresh = NpuHelper.setup(this);
                    if (NpuPolicy.manual(fresh.access, fresh.boot, shownBoot)) confirm(fresh);
                    else refresh("");
                })
                .setNegativeButton(Tx.s(R.string.common_cancel), (d, w) -> refresh(""))
                .setOnCancelListener(d -> refresh("")).show();
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).requestFocus();
    }

    private void confirm(NpuHelper.Plan plan) {
        plan.confirmed(this);
        // Re-read kernel state and the boot record before returning to the caller.
        refresh(Tx.s(R.string.npu_test_failed));
    }

    private void advance(NpuPolicy.Step expected, String identity) {
        // A helper can be removed or replaced while this dialog is visible.
        NpuHelper.Plan plan = NpuHelper.setup(this);
        if (expected != step(plan) || (identity != null && !identity.equals(plan.identity()))) {
            refresh("");
            return;
        }
        try {
            switch (expected) {
                case INSTALL:
                    requestInstall(false);
                    break;
                case RELEASES:
                    startActivityForResult(NpuHelper.releases(), EXTERNAL);
                    break;
                case OPEN:
                    launch(plan);
                    break;
                case CONFIRM:
                    confirm(plan);
                    break;
                default:
                    if (!NpuHelper.GUARDED) {
                        setResult(RESULT_OK);
                        finish();
                    } else refresh("");
            }
        } catch (ActivityNotFoundException | SecurityException e) {
            refresh(Tx.s(R.string.err_no_app_can_open, Tx.s(expected == NpuPolicy.Step.INSTALL
                    ? R.string.common_open_settings : R.string.npu_get)));
        }
    }

    private void launch(NpuHelper.Plan plan) {
        try {
            startActivityForResult(plan.helper, EXTERNAL);
            opened = plan.identity();
            openedBoot = plan.boot;
            plan.launched(this);
        } catch (ActivityNotFoundException | SecurityException e) {
            refresh(Tx.s(R.string.err_no_app_can_open, plan.helper.getPackage()));
        }
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (isFinishing()) return;
        if (request == SOURCES) {
            if (getPackageManager().canRequestPackageInstalls()) installPackage();
            else refresh(Tx.s(R.string.npu_install_failed));
        } else if (request == EXTERNAL) refresh("");
    }

    private void requestInstall(boolean worker) {
        installingSupport = worker;
        try {
            if (getPackageManager().canRequestPackageInstalls()) installPackage();
            else startActivityForResult(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                    Uri.parse("package:" + getPackageName())), SOURCES);
        } catch (ActivityNotFoundException | SecurityException e) {
            refresh(Tx.s(R.string.npu_install_failed));
        }
    }

    void progress(int percent) {
        if (dialog != null && dialog.isShowing()) dialog.setMessage(Tx.s(R.string.ready_checking) + " " + percent + "%");
    }

    private void installPackage() {
        if (install != null || isFinishing() || isDestroyed()) return;
        if (installingSupport ? NpuLink.state(this) != NpuLink.State.INSTALL
                : step(NpuHelper.setup(this)) != NpuPolicy.Step.INSTALL) {
            refresh("");
            return;
        }
        showProgress();
        install = new NpuInstall(this, installingSupport);
        install.start();
    }

    private void showProgress() {
        if (dialog != null) dialog.dismiss();
        dialog = new PadFocus.Builder(this).setTitle(installingSupport ? Tx.s(R.string.npu_support) : Tx.s(R.string.npu_thor)).setMessage(Tx.s(R.string.ready_checking))
                .setNegativeButton(Tx.s(R.string.common_cancel), (d, w) -> finish())
                .setOnCancelListener(d -> finish()).show();
    }

    boolean resumed() { return resumed; }

    void confirmInstall(Intent prompt) {
        if (isFinishing() || install == null) return;
        try { startActivity(prompt); }
        catch (ActivityNotFoundException | SecurityException e) {
            Log.w("nxlaunch", "Android installer unavailable", e);
            installed(false);
        }
    }

    void installed(boolean success) {
        if (install == null) return;
        install.close();
        install = null;
        refresh(success ? "" : Tx.s(R.string.npu_install_failed));
    }

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        if (install != null) install.resume();
    }

    @Override protected void onPause() {
        resumed = false;
        super.onPause();
    }

    @Override protected void onDestroy() {
        if (install != null && !isChangingConfigurations()) install.close();
        if (dialog != null) dialog.dismiss();
        super.onDestroy();
    }
}
