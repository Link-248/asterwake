package dev.nxnative.android.devices;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.PadFocus;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.pm.Signature;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** System activation, a verified device integration and explicit user integrations. */
public final class NpuHelper {
    private static final String TARGET = "npu_helper", CERT = "npu_signer", ROUTE = "npu_route";
    private static final String WHEN = "npu_when", AUTO = "npu_auto_kit";
    public static final boolean GUARDED = NpuPolicy.guarded(Build.MANUFACTURER);
    private static final boolean SUPPORTED = NpuPolicy.supportsKit(Build.MANUFACTURER, Build.MODEL);

    private static boolean automatic(SharedPreferences p) {
        return !p.contains(TARGET) && p.getBoolean(AUTO, true);
    }

    static boolean usesKit(Context c) {
        return SUPPORTED && automatic(Prefs.of(c));
    }

    static Intent selectedKit(Context c) {
        return usesKit(c) ? kit(c.getPackageManager()) : null;
    }

    // A missing launcher, wrong version or different signer is distinct from an absent package.
    static int kitIssue(Context c) {
        try {
            c.getPackageManager().getPackageInfo(NpuPolicy.KIT, 0);
            return R.string.npu_missing;
        } catch (PackageManager.NameNotFoundException e) {
            return R.string.npu_absent;
        } catch (SecurityException e) {
            return R.string.npu_missing;
        }
    }

    static Intent releases() {
        return new Intent(Intent.ACTION_VIEW, Uri.parse("https://github.com/daniel-h-0/thor-npu-kit/releases"));
    }

    private static final String ACTION = "dev.asterwake.action.REQUEST_NPU";
    private static final String LINK = "asterwake-npu://activate";
    private static final String[] TYPES = Tx.arr(R.array.npu_routes);

    private static Intent intent(int route) {
        switch (route) {
            case 0: return new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER);
            case 1: return new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LEANBACK_LAUNCHER);
            case 2: return new Intent(ACTION).addCategory(Intent.CATEGORY_DEFAULT);
            case 3: return new Intent(Intent.ACTION_VIEW, Uri.parse(LINK)).addCategory(Intent.CATEGORY_BROWSABLE);
            default: throw new IllegalArgumentException();
        }
    }

    private static String signer(PackageManager pm, ComponentName name) {
        try {
            String pkg = name.getPackageName();
            PackageInfo info = pm.getPackageInfo(pkg, PackageManager.GET_SIGNING_CERTIFICATES);
            if (info.signingInfo == null) return null;
            Signature[] certs = info.signingInfo.getApkContentsSigners();
            if (certs == null || certs.length != 1) return null;
            String sha = Fsr4Payload.hash(certs[0].toByteArray());
            if (NpuPolicy.KIT.equals(pkg) && !(SUPPORTED && NpuPolicy.KIT_LAUNCHER.equals(name.getClassName())
                    && NpuPolicy.verifiedKit(pkg, info.getLongVersionCode(), sha)))
                return null;
            return sha;
        } catch (PackageManager.NameNotFoundException | SecurityException ignored) {}
        return null;
    }

    private static class Target {
        final ComponentName name;
        final int route;
        final String label;
        Target(PackageManager pm, ResolveInfo app, int type) {
            name = new ComponentName(app.activityInfo.packageName, app.activityInfo.name);
            route = type;
            label = app.loadLabel(pm) + " · " + TYPES[type] + "\n" + name.flattenToShortString();
        }
    }

    static void pick(Context c, Runnable again) {
        SharedPreferences p = Prefs.of(c);
        ComponentName current = ComponentName.unflattenFromString(p.getString(TARGET, ""));
        List<String> options = new ArrayList<>();
        options.add(Tx.s(R.string.npu_local));
        options.add(automaticLabel());
        if (current != null) options.add(current.getPackageName());
        int checked = automatic(p) ? 1 : current == null ? 0 : options.size() - 1;
        new PadFocus.Builder(c).setTitle(Tx.s(R.string.npu_kit))
                .setSingleChoiceItems(options.toArray(new String[0]), checked, (d, index) -> {
                    d.dismiss();
                    if (index != checked) {
                        p.edit().putBoolean(AUTO, index == 1).remove(TARGET).remove(CERT)
                                .remove(ROUTE).remove(WHEN).commit();
                    }
                    again.run();
                })
                .setNeutralButton(Tx.s(R.string.npu_other), (d, w) -> custom(c, again))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    // Only list installed apps after an explicit request. Prefer declared NPU integrations.
    private static void custom(Context c, Runnable again) {
        PackageManager pm = c.getPackageManager();
        List<Target> options = new ArrayList<>();
        for (int type = 0; type < TYPES.length; type++) {
            for (ResolveInfo app : pm.queryIntentActivities(intent(type), 0)) {
                if (app.activityInfo != null && app.activityInfo.exported && app.activityInfo.enabled &&
                        !c.getPackageName().equals(app.activityInfo.packageName) &&
                        !NpuPolicy.KIT.equals(app.activityInfo.packageName))
                    options.add(new Target(pm, app, type));
            }
        }
        options.sort((a,b) -> (a.route >= 2) == (b.route >= 2)
                ? a.label.compareToIgnoreCase(b.label) : a.route >= 2 ? -1 : 1);
        String[] labels = new String[options.size()];
        for (int i = 0; i < options.size(); i++) labels[i] = options.get(i).label;
        new PadFocus.Builder(c).setTitle(Tx.s(R.string.npu_trusted))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).setItems(labels, (d, index) -> {
            Target selected = options.get(index);
            String cert = signer(pm, selected.name);
            if (cert == null) {
                new PadFocus.Builder(c).setMessage(Tx.s(R.string.err_no_app_can_open, selected.label))
                        .setPositiveButton(Tx.s(R.string.common_close), null).show();
                return;
            }
            String[] choices = GUARDED ? new String[]{Tx.s(R.string.npu_first)}
                    : new String[]{Tx.s(R.string.npu_refused), Tx.s(R.string.npu_first)};
            new PadFocus.Builder(c).setTitle(selected.label).setNegativeButton(Tx.s(R.string.common_cancel), null)
                    .setItems(choices, (dialog, when) -> {
                Prefs.of(c).edit().putBoolean(AUTO, false).putString(TARGET, selected.name.flattenToString())
                        .putInt(ROUTE, selected.route).putString(CERT, cert).putInt(WHEN, GUARDED ? 1 : when).commit();
                again.run();
            }).show();
        }).show();
    }

    private static String automaticLabel() {
        return Tx.s(R.string.game_automatic) + " · " + Tx.s(SUPPORTED ? R.string.npu_thor : R.string.npu_short);
    }

    static String label(Context c) {
        SharedPreferences p = Prefs.of(c);
        if (automatic(p)) return automaticLabel();
        ComponentName target = ComponentName.unflattenFromString(p.getString(TARGET, ""));
        return target == null ? Tx.s(R.string.npu_local) : target.getPackageName();
    }

    static String note(Context c) {
        SharedPreferences p = Prefs.of(c);
        ComponentName target = ComponentName.unflattenFromString(p.getString(TARGET, ""));
        String note = Tx.s(R.string.npu_builtin);
        if (usesKit(c)) {
            note = Tx.s(R.string.npu_kit_auto);
        } else if (target != null) {
            note = Tx.s(GUARDED || p.getInt(WHEN, 0) == 1 ? R.string.npu_first : R.string.npu_refused) + "\n" + Tx.s(R.string.npu_kit_note);
        }
        return note;
    }

    private static SharedPreferences records(Context c) {
        return Prefs.open(c, "npu_activation");
    }

    private static File confirmation(Context c) {
        return new File(c.getNoBackupFilesDir(), "npu-confirmed-boot");
    }

    public static final class Plan {
        public final NpuPolicy.Access access;
        final int boot;
        public Intent helper;
        String key;
        int session = -1;

        Plan(NpuPolicy.Access access, int boot) {
            this.access = access;
            this.boot = boot;
        }

        public void launched(Context c) {
            if (key != null) records(c).edit().putInt(key, boot).commit();
        }

        String identity() {
            if (helper == null) return null;
            return key != null ? key : helper.getComponent().flattenToString();
        }

        void confirmed(Context c) {
            if (access != NpuPolicy.Access.CONFIRM) return;
            try { NpuPolicy.confirm(confirmation(c), boot); }
            catch (IOException e) { android.util.Log.w("nxlaunch", "Cannot remember NPU confirmation", e); }
        }
    }

    private static Intent kit(PackageManager pm) {
        Intent request = intent(0).setPackage(NpuPolicy.KIT);
        for (ResolveInfo app : pm.queryIntentActivities(request, 0)) {
            if (app.activityInfo == null || !app.activityInfo.exported || !app.activityInfo.enabled ||
                    !NpuPolicy.KIT.equals(app.activityInfo.packageName)) continue;
            ComponentName name = new ComponentName(NpuPolicy.KIT, app.activityInfo.name);
            if (signer(pm, name) != null) return request.setComponent(name);
        }
        return null;
    }

    // An intent filter alone grants no trust. Only a unique, preinstalled,
    // platform-signed activity can opt into automatic activation on any device.
    static ComponentName systemProvider(PackageManager pm) {
        ComponentName result = null;
        try {
            for (ResolveInfo r : pm.queryIntentActivities(intent(2), 0)) {
                android.content.pm.ActivityInfo a = r.activityInfo;
                if (a == null || !a.enabled || !a.exported || a.applicationInfo == null ||
                        (a.applicationInfo.flags & ApplicationInfo.FLAG_SYSTEM) == 0 ||
                        NpuPolicy.KIT.equals(a.packageName) ||
                        pm.checkSignatures("android", a.packageName) != PackageManager.SIGNATURE_MATCH) continue;
                if (result != null) return null;
                result = new ComponentName(a.packageName, a.name);
            }
        } catch (SecurityException e) { return null; }
        return result;
    }

    static int boot(Context c) {
        try { return Settings.Global.getInt(c.getContentResolver(), Settings.Global.BOOT_COUNT, -1); }
        catch (SecurityException denied) { return -1; }
    }

    static NpuPolicy.Access access(Context c, int boot) {
        if (!GUARDED) return NpuPolicy.Access.READY;
        NpuPolicy.State state = NpuPolicy.readState(new File("/sys/class/remoteproc"));
        return NpuPolicy.check(state, boot, confirmation(c));
    }

    // On return, check the actual state again. An Android activity result proves nothing about the DSP.
    public static Plan prepare(Context c, File root, boolean graphics, boolean allowHelper) {
        return resolve(c, root, graphics, allowHelper, false);
    }

    // An explicit tap in setup may reopen a previously used helper. It still has
    // to match the saved signer, route and component. Setup never probes a DSP.
    static Plan setup(Context c) {
        return resolve(c, null, false, true, true);
    }

    private static Plan resolve(Context c, File root, boolean graphics, boolean allowHelper, boolean manual) {
        SharedPreferences p = Prefs.of(c), used = records(c);
        int boot = boot(c);
        NpuPolicy.Access access = access(c, boot);
        Plan plan = new Plan(access, boot);
        if (!allowHelper || (GUARDED && access == NpuPolicy.Access.READY)) return plan;
        PackageManager pm = c.getPackageManager();
        if (automatic(p)) {
            ComponentName system = boot >= 0 ? systemProvider(pm) : null;
            if (system != null) {
                String key = "system|" + system.flattenToString();
                if (manual || used.getInt(key, -1) != boot) {
                    plan.helper = intent(2).setPackage(system.getPackageName()).setComponent(system);
                    plan.key = key;
                    return plan;
                }
            }
            if (SUPPORTED) {
                plan.helper = selectedKit(c);
            }
            return plan;
        }
        ComponentName target = ComponentName.unflattenFromString(p.getString(TARGET, ""));
        if (target == null) return plan;
        int route = p.getInt(ROUTE, -1);
        if (route < 0 || route >= TYPES.length) return plan;
        String cert = p.getString(CERT, "");
        String key = target.flattenToString() + "|" + route + "|" + cert;
        int previous = used.getInt(key, -1);
        if ((!manual && (boot < 0 || previous == boot)) || !cert.equals(signer(pm, target))) return plan;
        boolean first = GUARDED || p.getInt(WHEN, 0) == 1;
        plan.session = !first && graphics && root != null && BuildConfig.NX_HEXAGON
                ? Native.npuProbe(new File(root, "adsp").getPath()) : -1;
        if (!manual && !NpuPolicy.request(first, plan.session, boot, previous)) return plan;
        Intent request = intent(route).setPackage(target.getPackageName());
        for (ResolveInfo app : pm.queryIntentActivities(request, 0)) {
            if (app.activityInfo != null && app.activityInfo.exported && app.activityInfo.enabled && target.getClassName().equals(app.activityInfo.name)) {
                plan.helper = request.setComponent(target);
                plan.key = key;
                break;
            }
        }
        return plan;
    }

    // Only optical flow needs the unsigned session. QNN can still work if the
    // motion library cannot load. Never probe guarded hardware.
    public static int motionSession(Plan plan, File root, boolean requested) {
        if (!requested || !BuildConfig.NX_HEXAGON || root == null || GUARDED ||
                plan == null || plan.access != NpuPolicy.Access.READY || plan.helper != null) return -1;
        if (plan.session == -1) plan.session = Native.npuProbe(new File(root, "adsp").getPath());
        return plan.session;
    }
}
