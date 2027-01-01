package dev.nxnative.android.library;

import java.io.File;
import org.json.JSONObject;
import dev.nxnative.android.BuildConfig;

/** Resume a real job against the pack and sample verdict written by the library tests. */
public class KeptProbe {
    public static void main(String[] args) throws Exception {
        String id = "040074A01BF12000";
        BuildConfig.NX_PROFILES = id + "\tFixture\t1\t5dd843bed8d1\t1";
        File pack = new File(args[0]);
        boolean reset = args.length > 4;
        String reason = args.length > 6 ? args[6] : "";
        JSONObject fields = new JSONObject().put("format", 2).put("state", "paused").put("title_id", id)
                .put("pack", pack.getPath()).put("created", reset ? Long.parseLong(args[4]) : 0)
                .put("apk", Job.apk().put("dmsh_vk_chain", args[1]).put("engine", args[2]));
        if (reason.equals("generated_build") || reason.equals("search")) fields.put("generated_build", "scan");
        else if (!reason.isEmpty()) fields.put("adopted", pack.getPath());
        if (reason.startsWith("redo_")) fields.put(reason, true);
        Job j = Job.of(new File(pack, "ondevice/job.json"), fields.toString());
        int next = Integer.parseInt(args[3]);
        for (int i = 0; i < Job.STEPS.length; i++) j.stepState(Job.STEPS[i], next >= 0 && i >= next ? "pending" : "done");
        if (!reset) {
            boolean before = j.apkChanged();
            String old = j.settleKeptChain();
            System.out.println(before + " " + old + " " + j.apkChanged() + " " + new JSONObject(j.json()).optString("kept_from", "-"));
            return;
        }
        File key = new File(pack, "main.android.key");
        if (args[5].equals("0")) key.delete();
        else key.createNewFile();
        if (reason.equals("retry")) {
            j.retryRewrite(true);
            j.stepState("rewrite", "done");
        } else if (reason.equals("search")) {
            j.codeOnly(true);
            j.needsSearch();
            if (j.codeOnly()) throw new AssertionError("still a code update");
        } else if (reason.startsWith("redo_")) j.stepState("shaders", "done");
        else if (reason.equals("code")) j.codeOnly(true);
        if (!reason.isEmpty() && j.apkChanged()) j.resetChainSteps();
        boolean ends = j.keptLibraryEndsReset();
        if (ends) j.endWithKeptLibrary();
        System.out.println(ends + " " + j.next());
    }
}
