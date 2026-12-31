package dev.nxnative.android;

import dev.nxnative.android.ReportEvidence.Source;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.Map;
import java.util.Random;
import java.util.zip.GZIPInputStream;

/** All inputs are synthetic. No Android device, network or player data. */
public final class ReportJvmTest {
    private static final String TITLE = "0100AAAA0000B000";
    private static final String RUN = TITLE + "-20260101-000000.log";

    public static void main(String[] args) throws IOException {
        Path dir = Path.of(args[1]).toRealPath();
        switch (args[0]) {
            case "redact": redact(); break;
            case "trace": trace(); break;
            case "scope": scope(dir); break;
            case "prepare": prepare(dir); break;
            case "large": large(dir); break;
            case "evidence": evidence(Path.of(args[2])); break;
            case "queue": acknowledgements(); queue(dir); break;
            default: throw new AssertionError(args[0]);
        }
    }

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private interface Operation { void run() throws IOException; }
    private static void reject(Operation op) {
        try { op.run(); throw new AssertionError("expected failure"); } catch (IOException expected) { }
    }

    private static void redact() {
        ReportLog f = new ReportLog();
        f.hide("Test Player");
        f.hide("Test%20Player");
        f.hide("Ax");
        String address = String.join(".", "192", "0", "2", "20");
        for (String sensitive : new String[]{"TEST PLAYER", "Test%20Player", "Ax", "username=Named Player",
                "DM_NICK=Alias", "DM_USERS=Alias", "DM_COOP_ROOM=room", "/storage/emulated/0/My Title",
                "/mnt/media_rw/AAAA-2222/My Title", "\\/storage\\/My Title", "content://test/abc",
                "content%3A%2F%2Ftest", "C:\\private\\My Title", "primary:Documents/My Title", "fd:45/My Title.nup", "abcd-1234",
                "note@example.invalid", address, "::ffff:" + address, "2001:db8::1", "fe80::4%wlan0", "::1",
                "2001:db8:a:b:c:d:e:f", "password=example", "session_token=test", "client_secret:test", "AUTHORIZATION: test", "api_key = hidden",
                "key_area_key_application_00 = hidden", "01234567".repeat(4), "01 ".repeat(16).trim(),
                "[env.txt] PIN=9876"}) {
            String clean = f.clean(sensitive);
            check(clean.matches("\\[[a-z ]+\\]"), sensitive + " => " + clean);
        }
        check(f.clean("12:34:56 write /storage/ABCD-1234/My Game: No space left on device").equals(
                "12:34:56 write [path]: No space left on device"), "storage cause lost");
        String fs = "[dm] [RED] fs content:/Private Game/folder/item";
        String hidden = "[dm] [RED] fs [path]";
        check(f.clean(fs + " is not a zstd stream (begins 00 00 00 00; damaged): served as Private File (romfs_substitute)")
                .equals(hidden + ": invalid zstd stream"), "keep the format failure without paths or bytes");
        check(f.clean(fs + " is marked damaged in its image (it failed a hash check when the image was made); its bytes may be wrong")
                .equals(hidden + ": failed image hash check"), "damage marker lost");
        check(f.clean(fs + ": cannot decompress it from Private File: detail").equals(hidden + ": decompression failed"),
                "keep only the decompression category");
        check(f.clean("[RED] fs Private Name is a known damaged file: served as Another Name (romfs_substitute)")
                .equals("[RED] fs [path]: substitute for damaged file"), "substitute path exposed");
        check(f.clean(fs + " trailing text").equals(hidden) && f.clean("open addOn2:/Private File").equals("open [path]"),
                "unknown mount suffix exposed");
        check(f.clean(fs + ": cannot decompress it from token=abc").equals("[sensitive line removed]"), "private lines take priority");
        String driver = "[vk] driver: test, conformance 1.3.7 patch 2, host ";
        check(f.clean(driver + address).equals(driver + "[address]"), "driver version and host address");
        check(f.clean("VK_ERROR_DEVICE_LOST\nMax FPS\n[dm] bt: main+0x8109d0\n" + TITLE).equals(
                "VK_ERROR_DEVICE_LOST\nMax FPS\n[dm] bt: main+0x8109d0\n" + TITLE), "diagnostic lost");
        check(f.field("x\ud83d\ude00xy", 3).equals("x…"), "split surrogate");
        String crash = f.clean("[dm] *x11: 0x454d414e 0x6f666e69\n[dm] fp=0x1  0x100 bytes below sp:\n"
                + "[dm]   4161 5252 1313144 0\nx1=0xcafe\n[dm] stack scan sp=0xb: [+4]main+0x01\n[dm] bt: main+0x88");
        check(!crash.contains("454d") && !crash.contains("1313144") && !crash.contains("below sp")
                && crash.contains("x1=0xcafe") && crash.contains("main+0x01") && crash.contains("main+0x88"), "stack privacy");
        String trace = "[dm] bt: main+0x123[nxlaunch] memory: t=15ms\n 0x123 (libhost.so+0x123)";
        String interrupted = f.clean("[dm] *x2: 0xface[nxlaunch] memory: t=10ms\n 0x1234 0x5678\n"
                + trace + "\n[dm]   cafe[nxlaunch] memory: t=20ms\n abcd 1234 5678\n"
                + "[dm]   1122334455667788 aabbccdd");
        check(interrupted.replace("[memory omitted]", "").trim().equals(trace), "interrupted raw memory dump");
        check(!f.clean("z".repeat(4097)).contains("zzz"), "overlong line");
    }

    /** One protobuf field: a number or a nested message */
    private static byte[] field(int number, Object value) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] body = value instanceof byte[] b ? b : value instanceof String s ? s.getBytes(StandardCharsets.UTF_8) : null;
        varint(out, (long) number << 3 | (body == null ? 0 : 2));
        varint(out, body == null ? ((Number) value).longValue() : body.length);
        if (body != null) out.writeBytes(body);
        return out.toByteArray();
    }

    private static void varint(ByteArrayOutputStream out, long v) {
        for (; (v & ~127L) != 0; v >>>= 7) out.write((int) (v & 127 | 128));
        out.write((int) v);
    }

    private static byte[] join(byte[]... parts) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        for (byte[] part : parts) out.writeBytes(part);
        return out.toByteArray();
    }

    private static void trace() {
        ReportLog f = new ReportLog();
        String build = "0123456789abcdef".repeat(2) + "01234567";
        byte[] frame = join(field(1, 0x3872f4), field(2, 1L << 60), field(4, "vkQueueSubmit"), field(5, 28),
                field(6, "/data/app/~~private==/dev.asterwake.android-x==/lib/arm64/libnxhost.so"), field(8, build));
        byte[] dump = join(field(5, 10), field(6, 77), field(9, "private command"), field(10, join(field(1, 11), field(2, "SIGSEGV"), field(4, "SEGV_MAPERR"))),
                field(14, "assert failed"), field(16, join(field(1, 76), field(2, join(field(2, "other"), field(4, frame))))),
                field(16, join(field(1, 77), field(2, join(field(1, 77), field(2, "vk-replay"), field(3, "x0"), field(4, frame))))));
        String crash = f.clean(ExitTrace.nativeCrash(dump));
        check(crash.equals("[android] signal SIGSEGV SEGV_MAPERR\n[android] abort message: assert failed\n[android] thread vk-replay\n"
                + "[android] #0 libnxhost.so+0x3872f4 (vkQueueSubmit+28) (BuildId: 0123456789abcdef)"), "native trace: " + crash);
        for (int n = 0; n < dump.length; n++) ExitTrace.nativeCrash(Arrays.copyOf(dump, n));   // a cut trace ends early and never throws
        String anr = "Subject: Input dispatching timed out (dev.asterwake.android/x is not responding, com.other.private.app waits)\n\n"
                + "\"main\" prio=5 tid=1 Blocked\n  | group=\"main\"\n  at dev.nxnative.android.GameActivity.end(GameActivity.java:510)\n"
                + "  - waiting to lock <0x1> (a java.lang.Object) held by thread 12\n\n\"idle\" prio=5 tid=3 Waiting\n  at idle\n\n"
                + "\"saver\" prio=5 tid=12 Native\n  native: #00 pc 00000000000a1b2c  /apex/com.android.runtime/lib64/bionic/libc.so (syscall+28) (BuildId: " + build + ")\n\n";
        String wait = f.clean(ExitTrace.notResponding(anr));
        check(wait.contains("GameActivity.java:510") && wait.contains("held by thread 12") && wait.contains("\"saver\"") && wait.contains("libc.so (syscall+28)")
                && !wait.contains("idle") && !wait.contains("group") && !wait.contains("com.other") && !wait.contains("[sensitive") && !wait.contains("[path]"), "ANR trace: " + wait);
        check(ExitTrace.notResponding("").isEmpty() && ExitTrace.nativeCrash(new byte[0]).isEmpty(), "no trace");
        check(f.clean("[dm] *x19: 0x4142434445464748 main+0x1234 0x7c1c (libnxhost.so+0x38) 0x0").equals("[memory] *x19: ? main+0x1234 ? libnxhost.so+0x38 0"), "code pointers in memory");
        String frozen = f.clean("[dm]   0x1054 stack sp+0x000: 4142434445464748 0000007c1c075a84\n[dm]   0x1054 stack sp+0x040: 4142434445464748\n"
                + "[dm]   0x1054 x19 \u2192 128 bytes from 0x4059608860 (first 8 bytes = main+0x88): 41424344 45464748\n[dm]   0x1054 backtrace: main+0x99");
        check(frozen.contains("main+0x88") && frozen.endsWith("backtrace: main+0x99") && !frozen.contains("4142") && frozen.lines().count() == 3, "frozen thread: " + frozen);
        check(f.clean("[nxlaunch] kept beside the game: com.other.app held by com.other.app.x").endsWith(": [app]"), "another app's name");
        check(ReportEvidence.asks("game", "in-game snapshot") && !ReportEvidence.asks("game", "crash")
                && ReportEvidence.asks("prepare", "split running") && !ReportEvidence.asks("prepare", "split failed"), "the question");
    }

    private static final LogWindow LEGACY = new LogWindow(1, 0, 0);

    private static void scope(Path dir) throws IOException {
        ReportLog f = new ReportLog();
        File root = dir.toFile();
        File file = Files.writeString(dir.resolve(RUN), "run log\n").toFile();
        File stray = Files.writeString(dir.resolve("save.dat"), "never sent").toFile();
        check(file.equals(ReportLog.newest(root, TITLE)), "newest");
        long start = file.lastModified();
        Map<String, String> record = Map.of("title", TITLE, "log", RUN, "pid", "1", "start", Long.toString(start));
        check(ReportEvidence.matches(record, file), "same run");
        String saved = ExitNotice.runKey("1", Long.toString(start));
        check(ReportEvidence.matches(ExitNotice.restored(record, TITLE, saved), file), "restored task kept its run log");
        for (String key : new String[]{null, ExitNotice.runKey("2", Long.toString(start)), ExitNotice.runKey("1", Long.toString(start - 1))})
            check(ExitNotice.restored(record, TITLE, key).equals(Map.of("title", TITLE)), "restored task borrowed another run");
        String otherTitle = "1111111111111111";
        check(ExitNotice.restored(record, otherTitle, saved).equals(Map.of("title", otherTitle)), "restored task borrowed another game");
        check(!ReportEvidence.matches(record, null) && !ReportEvidence.matches(record, stray)
                && !ReportEvidence.matches(Map.of("title", TITLE, "log", RUN, "pid", "1", "start", Long.toString(start + 1)), file)
                && !ReportEvidence.matches(Map.of("title", "1111111111111111", "log", RUN, "pid", "1", "start", "1"), file)
                && !ReportEvidence.matches(Map.of("title", TITLE, "log", RUN, "pid", "0", "start", "1"), file)
                && !ReportEvidence.matches(Map.of("title", TITLE, "log", RUN, "pid", "1"), file), "missing or stale run");
        check(ReportLog.newest(root, "1111111111111111") == null, "wrong title");
        check(f.game(root, file, TITLE).equals("run log"), "run log");
        reject(() -> f.game(root, stray, TITLE));
        reject(() -> f.game(root, file, "1111111111111111"));
        Path logs = Files.createDirectory(dir.resolve("logs"));
        File other = Files.writeString(logs.resolve(RUN), "not this run").toFile();
        reject(() -> f.game(root, other, TITLE));
        Path stage = Files.writeString(logs.resolve("shaders.log"), "failed translating\n");
        check(f.prepareLogs(root, "shaders", LEGACY, false).contains("failed translating"), "stage");
        check(f.prepareLogs(root, "shaders", new LogWindow(stage.toFile().lastModified() + 5000, 0, 0), false).isEmpty(), "stale stage");
        check(f.prepareLogs(root, "pack", LEGACY, false).isEmpty(), "missing stage");
        Path pack = Files.writeString(logs.resolve("pack.log"),
                "[pack] earlier attempt\nold tool output\n[pack] GPU service failed to bind\n/storage/card/path\n");
        String bind = f.prepareLogs(root, "gpu", LEGACY, false);
        check(bind.contains("pack.log") && bind.contains("failed to bind") && !bind.contains("earlier")
                && !bind.contains("storage") && !bind.contains("old tool"), "GPU failed before log");
        check(f.prepareLogs(root, "gpu", new LogWindow(pack.toFile().lastModified() + 5000, 0, 0), false).isEmpty(), "stale GPU status");
        Files.writeString(logs.resolve("gpu.log"), "compiler failed\n");
        check(f.prepareLogs(root, "gpu", LEGACY, true).contains("compiler failed"), "GPU log");
        Files.writeString(logs.resolve("glslc.log"), "compiler message\n");
        String shader = f.prepareLogs(root, "shaders", LEGACY, false);
        check(shader.contains("translating") && !shader.contains("compiler message") && !shader.contains("bind"), "unrelated capture");
        Path split = Files.writeString(logs.resolve("split.log"), "splitting\n");
        String capture = f.prepareLogs(root, "split", LEGACY, false);
        check(capture.contains("splitting") && capture.contains("compiler message"), "capture failed during split");
        // A new attempt can fail without opening a tool or compiler log. An append updates
        // the timestamp of the old file, even if the last tool was killed midway through a line.
        Files.writeString(split, "[RED] OSError: [Errno 28] No space left on device");
        long from = Files.size(split);
        long previousCompiler = logs.resolve("glslc.log").toFile().lastModified();
        Files.writeString(split, "\n[pack] preflight failed\n", java.nio.file.StandardOpenOption.APPEND);
        String preflight = f.prepareLogs(root, "split", new LogWindow(1, from, previousCompiler), false);
        check(preflight.contains("preflight failed") && !preflight.contains("ENOSPC")
                && !preflight.contains("compiler message"), "reused old tool and compiler failure");
        long previousGpu = logs.resolve("gpu.log").toFile().lastModified();
        long gpuFrom = Files.size(pack);
        Files.writeString(pack, "\n[pack] bind error\n", java.nio.file.StandardOpenOption.APPEND);
        String failedBind = f.prepareLogs(root, "gpu", new LogWindow(1, gpuFrom, previousGpu), false);
        check(failedBind.contains("bind error") && !failedBind.contains("compiler failed"), "reused earlier GPU attempt");
        Files.writeString(pack, "[pack] GPU import preparation returned -4\nOSError: [Errno 28] old\n"
                + "[pack] 2026-05-01 12:34:56 GPU import preparation returned -28, log /storage/" + "deadcafe".repeat(8) + "\n");
        String outcome = f.prepareLogs(root, "gpu", LEGACY, false);
        check(outcome.contains("status=-28") && !outcome.contains("ENOSPC") && !outcome.contains("deadcafe")
                && !outcome.contains("old") && !outcome.contains("-4"), "GPU outcome redacted or mixed across passes");
        Files.writeString(pack, "old tool output\n");
        check(f.prepareLogs(root, "gpu", new LogWindow(1, 0, previousGpu), false).isEmpty(), "unrelated pack log");
        Files.writeString(stage, "token=private-fragment\ncurrent failure\n");
        String changed = f.prepareLogs(root, "shaders", new LogWindow(1, 6, 0), false);
        check(!changed.contains("private-fragment") && changed.contains("current failure"), "partial line at checkpoint");
        String retry = "== 2026-04-16 01:02:03 test, engine native: tool ";
        Files.writeString(stage, retry + "old\nold error\n" + "~".repeat(1024 * 1024 - 88)
                + "\n" + retry + "next\nnew failure\n" + retry + "current\nlatest cause\n");
        String attempt = f.prepareLogs(root, "shaders", LEGACY, false);
        check(attempt.contains("latest cause") && !attempt.contains("old") && !attempt.contains("new failure"), "old retry");
        reject(() -> f.prepareLogs(root, "../shaders", LEGACY, false));
        Path alias = Files.createSymbolicLink(dir.resolve("alias"), dir);
        reject(() -> f.prepareLogs(alias.toFile(), "shaders", LEGACY, false));
        Files.createSymbolicLink(logs.resolve("rewrite.log"), stray.toPath());
        reject(() -> f.prepareLogs(root, "rewrite", LEGACY, false));
        Files.write(file.toPath(), new byte[]{1, 0, 3});
        reject(() -> f.game(root, file, TITLE));
    }

    private static void prepare(Path dir) throws IOException {
        ReportLog f = new ReportLog();
        File root = dir.toFile();
        Path logs = Files.createDirectory(dir.resolve("logs"));
        String header = "== 2026-04-16 01:02:03 test, engine native: prepare/pack/";
        String secret = "deadcafe".repeat(8);
        String noise = "checking input\n".repeat(1000);
        Files.writeString(logs.resolve("split.log"), header + "pack_android.py old\n[RED] MemoryError\n"
                + header + "split_android.py /storage/card/" + secret + "\n" + noise
                + "[RED] key " + secret + " is the same but the control section or code area differs (private)\n"
                + noise + "dump check: no SHA-256 mismatch in the .nup files checked\n");
        String split = ReportLog.snapshot(f.prepareText("Prepare split failed\nSplitting: exit code 1\n" + noise)
                + f.prepareLogs(root, "split", LEGACY, false));
        for (String text : new String[]{split, ReportEvidence.prepare(split)}) {
            check(text.contains("exit=1") && text.contains("tool=split_android.py") && text.contains("category=shader-conflict")
                    && text.contains("dumpCheck=no-mismatch"), "split reason lost");
            check(!text.contains(secret) && !text.contains("private") && !text.contains("MemoryError")
                    && !text.contains("pack_android"), "split data or previous attempt leaked");
        }
        Path pack = logs.resolve("pack.log");
        Files.writeString(pack, header + "pack_android.py " + secret + "\nstage: checking the rewritten code\n"
                + "[RED] patch_nso.py exit code 1 on /storage/card/" + secret + "\n"
                + "OSError: [Errno 28] No space left on device: /storage/card/" + secret + "\n");
        String code = f.prepareLogs(root, "pack", LEGACY, false);
        check(code.contains("operation=check-code") && code.contains("exit=1") && code.contains("errno=ENOSPC")
                && !code.contains(secret), "code-only failure");
        // The checkpoint keeps the last tool reason without its [RED] prefix.
        String stale = f.prepareText("Packing: exit code 1\n" + secret + ": rewritten code differs from this dump or provisional profile");
        check(stale.contains("category=code-mismatch") && !stale.contains(secret), "code-only mismatch");
        check(f.prepareText("[RED] 3 result files are still cut short after translating them again (from /storage/card/private)")
                .contains("category=truncated-results"), "lost persistent truncation");
        check(!f.prepareText("[RED] 3 result files are cut short (from /storage/card/private): translated again")
                .contains("category=truncated-results"), "recovered truncation reported as failure");
        String missing = "3 shaders have no result (the translator wrote neither a module nor a reason for them, from ";
        String unsupported = "vk: device " + secret + " is Vulkan 1.1: the replay needs 1.3";
        String decode = "[RED] /storage/card/private: ZstdError: decompress failed: Data corruption detected";
        for (String[] example : new String[][] {
                {"[RED] " + missing + secret + "): run again", "category=missing-results missingResults=3"},
                {missing + secret + "): run again", "category=missing-results missingResults=3"},
                {"[dm] [RED] " + unsupported, "category=vulkan-unsupported vulkan=1.1 required=1.3"},
                {decode, "decoderError=zstd-corruption"}}) {
            String text = f.prepareText(noise + example[0] + "\n" + noise);
            for (String report : new String[]{text, ReportEvidence.prepare(text)})
                check(report.contains(example[1]) && !report.contains(secret) && !report.contains("private"),
                        "lost Prepare fact " + example[1]);
        }
        check(!f.prepareText("/storage/card/" + missing).contains("missingResults=")
                && !f.prepareText("1234567890" + missing).contains("missingResults="), "untrusted missing count");
        check(!f.prepareText("Data corruption detected").contains("decoderError="), "unknown decoder");
        String combined = f.prepareText(decode + "\n[RED] The .nup is damaged");
        check(combined.contains("decoderError=zstd-corruption") && combined.contains("category=damaged-package"),
                "a decoder warning displaced the package diagnosis");
        String denied = f.prepareText("[RED] open failed, errno 13, token=private");
        check(denied.contains("errno=EACCES") && !denied.contains("private"), "native errno");
        String path = f.prepareText("PermissionError: [Errno 13] Permission denied: /storage/card/ENOSPC.nup");
        check(path.contains("errno=EACCES") && !path.contains("ENOSPC"), "name overrode numeric errno");
        check(!f.prepareText("[RED] cannot open /storage/card/My ENOSPC game").contains("errno="), "path became errno");
        check(!f.prepareText("[pack] thread placement: sched_setaffinity failed, errno 1").contains("errno="), "advisory errno");
        check(f.prepareText("write failed: /storage/card/a file: No space left on device").contains("errno=ENOSPC")
                && f.prepareText("open failed (EIO)").contains("errno=EIO"), "OS reason not captured");
        String override = "[env.txt] PIN=9876\n[env.txt] LABEL=OSError: [Errno 28] No space left on device\n";
        check(!f.prepareText(override).contains("9876") && !f.prepareText(override).contains("[prepare]"), "raw override");
        Files.writeString(pack, override + "unrelated error\n");
        check(f.prepareLogs(root, "pack", LEGACY, false).trim().equals("[report] pack.log\nunrelated error"),
                "override affected summary or log");
        Files.writeString(pack, "nup.Error: /storage/card/private: zstd extent at 0xcafe: the extent holds "
                + "zeros, not a zstd frame. The .nup is damaged: /storage/card/private\n");
        String damaged = f.prepareLogs(root, "pack", LEGACY, false);
        check(damaged.contains("category=zstd-zeroes") && !damaged.contains("private"), "zstd diagnosis");
        String early = f.prepareText("nup.Error: /storage/card/private: the extent holds a zstd frame damaged after its start. "
                + "The .nup is damaged: " + secret + "\nValueError: read failed\n");
        check(early.contains("category=zstd-damaged") && !early.contains("private") && !early.contains(secret),
                "failure before job");
        check(!f.prepareText("token=private status 123 signal 12 exit code 45").contains("[prepare]"), "unrelated numbers");
        Files.writeString(pack, "[pack] pack process 123 ended (native crash, status 11, token=private)\n"
                + "Fatal signal 11 (SIGSEGV) token=private\n[RED] token=private exit code 12345678\n");
        String crash = f.prepareLogs(root, "pack", LEGACY, false);
        check(crash.contains("processExit=native") && crash.contains("status=11") && crash.contains("signal=11")
                && !crash.contains("private") && !crash.contains("exit="), "process exit");
        Files.writeString(pack, "[pack] GPU preparation cancelled\n");
        Files.writeString(logs.resolve("gpu.log"), "[vk] driver: test\n"
                + ("libc: Access denied finding property \"vendor.mesa.private\"\n").repeat(20000)
                + "[vk] prepare limit: memory\ncompiler stopped\n");
        String gpu = f.prepareLogs(root, "gpu", LEGACY, true);
        check(gpu.contains("propertyWarnings=20000") && !gpu.contains("private") && !gpu.contains("cancelled") && gpu.length() < 512
                && gpu.contains("driver: test") && gpu.contains("prepare limit: memory")
                && gpu.contains("compiler stopped"), "property warnings displaced evidence");
        String large = "[report] Prepare gpu failed\n" + noise + "[vk] driver: " + "driver ".repeat(25) + "\n"
                + "[vk] prepare limit: memory " + "stat=123 ".repeat(10) + "\n" + noise + "compiler stopped\n";
        String digest = ReportEvidence.prepare(ReportLog.snapshot(large));
        check(digest.contains("driver: driver") && digest.contains("prepare limit: memory")
                && digest.contains("compiler stopped") && digest.length() <= 4096, "GPU evidence missing from digest");
        String assumed = "[dm] vm.max_map_count: /proc/sys/vm/max_map_count could not be read "
                + "(open, errno 13): 65530, the kernel's default, assumed\n";
        String stop = "prepare limit: phase=parts reason=memory-reserve workerLimit=4 availableMiB=1701 "
                + "reserveMiB=2048 maps=1990 stopMaps=32765 maxMaps=65530";
        Files.writeString(logs.resolve("gpu.log"), assumed + noise + "[dm] [vk] " + stop + "\n"
                + "GPU import preparation returned 1; log: /storage/card/private/" + "a".repeat(64) + "\n");
        String attempt = f.prepareText("[report] Prepare gpu failed gpuRetries=24 gpuNoProgress=25 skipped=1\n")
                + f.prepareLogs(root, "gpu", LEGACY, true);
        for (String text : new String[]{attempt, ReportEvidence.prepare(ReportLog.snapshot(attempt))}) {
            check(!text.contains("errno=EACCES"), "handled map limit reported as a permission failure");
            check(text.contains(stop) && text.contains("status=1") && text.contains("gpuNoProgress=25")
                    && !text.contains("private") && !text.contains("a".repeat(64)), "lost GPU stop evidence");
        }
        check(f.prepareText("write failed, errno 28\n" + assumed).contains("errno=ENOSPC")
                && f.prepareText(assumed + "open failed, errno 13").contains("errno=EACCES"), "lost real OS errors");
        // The GPU process truncates its own log. Its driver line can precede more than a scan window of warnings.
        try (var out = Files.newBufferedWriter(logs.resolve("gpu.log"))) {
            out.write("[vk] driver: active\n");
            String warnings = "libc: Access denied finding property \"ro.vendor.mesa.private\"\n".repeat(1024);
            for (int i = 0; i < 600; i++) out.write(warnings);
            out.write("[vk] prepare limit: memory\n");
        }
        String longGpu = f.prepareLogs(root, "gpu", LEGACY, true);
        check(longGpu.contains("driver: active") && longGpu.contains("prepare limit: memory")
                && !longGpu.contains("private") && longGpu.length() < 512, "early GPU driver displaced");
    }

    private static final String SAVER = "[dm] [vk] RAM saver: budget 7680 MiB, total 8000.5 MiB "
            + "(anon 900.5, swap 3200.0, GPU 2400.0 MiB via KGSL), allocated cache 1500.5 MiB, "
            + "cap 1180.0 MiB, bound no, sample frame 9180, base limit 1024 MiB, keep 1180 MiB (300 frames), "
            + "MemAvailable 461 MiB, PSI some10 4.25%, total evicted 432.0 MiB, "
            + "working set 1100 MiB, soft threshold yes, 6 soft textures (15.0 MiB omitted), "
            + "30.0 MiB free in blocks, 299.0 MiB spare, 72.0 MiB scratch, drain freed 0.0 MiB of live images, saver evicted 7 images (11.0 MiB), "
            + "2 (3.0 MiB) made again within 1800 frames, 1500.0 MiB of placed pools";

    private static void large(Path dir) throws IOException {
        // The fault is more than 4 MiB from either end. Make a credential straddle a read boundary.
        Path file = dir.resolve(RUN);
        String noise = "-".repeat(127) + "\n";
        try (var out = Files.newBufferedWriter(file)) {
            out.write("[nxlaunch] run version=65536\n");
            out.write(noise.repeat(40960));
            out.write("[dm] [vk] driver: actual\nlast successful draw\n[RED] VK_ERROR_DEVICE_LOST\nfirst cause\n");
            out.write(noise.repeat(4096));
            out.write("[dm] [vk] fps: 20.0\n[dm] [vk] fps: 30.0\n" + noise.repeat(4096));
            out.write(SAVER + "\n" + noise.repeat(4096));
            for (int i = 1; i <= 6; i++) out.write("[nxlaunch] memory: t=" + i + "ms rss=800MiB\n" + noise.repeat(2048));
            out.write("[dm] CRASH sig=11 pc=main+0x100\n[dm] bt: main+0x2 sdk+0x1\n");
            for (int i = 7; i <= 10; i++) out.write("[nxlaunch] memory: t=" + i + "ms rss=400MiB\n");
            out.write(noise.repeat(40960));
            out.write("password=" + "hidden".repeat(33) + "\nfinal state\n");
        }
        ReportLog f = new ReportLog();
        // Dismissing a preview cancels its scan. Reopening it still reads the entire log.
        Thread.currentThread().interrupt();
        try { reject(() -> f.game(dir.toFile(), file.toFile(), TITLE)); }
        finally { Thread.interrupted(); }
        String log = ReportLog.snapshot(f.game(dir.toFile(), file.toFile(), TITLE));
        for (String marker : new String[]{"version=65536", "driver: actual", "last successful draw",
                "VK_ERROR_DEVICE_LOST", "first cause", "fps: 30.0", SAVER, "CRASH sig=11", "bt: main+0x2", "final state"})
            check(log.contains(marker), "missing " + marker);
        check(!log.contains("hidden"), "credential");
        for (int i = 3; i <= 6; i++) check(log.contains("t=" + i + "ms rss=800MiB"), "pre-crash sample " + i);
        int boundary = 1024 * 1024;
        Files.writeString(file, noise.repeat(boundary / noise.length() - 1)
                + " ".repeat(116) + "password=abc" + "private-value\n[RED] actual exception\n");
        String cut = f.game(dir.toFile(), file.toFile(), TITLE);
        check(!cut.contains("private-value") && cut.contains("actual exception"), "boundary");
        StringBuilder random = new StringBuilder();
        Random r = new Random(0);
        for (int i = 0; i < 300000; i++) random.append(i % 80 == 0 ? '\n' : (char) (0x4e00 + r.nextInt(19000)));
        String snapshot = ReportLog.snapshot(random.toString());
        byte[] gz = ReportLog.gzip(snapshot);
        check(gz.length <= 192 * 1024 && snapshot.getBytes(StandardCharsets.UTF_8).length <= 512 * 1024, "bounds");
        try (GZIPInputStream in = new GZIPInputStream(new ByteArrayInputStream(gz))) {
            check(snapshot.equals(new String(in.readAllBytes(), StandardCharsets.UTF_8)), "gzip round trip");
        }
    }

    private static void evidence(Path tools) throws IOException {
        String opts = ReportEvidence.options(java.util.List.of("DM_VK_DRIVER=/private/location", "DM_USER=Test Player",
                "DM_FPS_LIMIT=60", "DM_FPS_LIMIT=30", "DM_AUTO_MODE=fast", "DM_OPMODE=personal", "DM_SAVE=personal"));
        check(opts.equals(" VK_DRIVER=set FPS_LIMIT=30 AUTO_MODE=fast OPMODE=custom"), "launch choices " + opts);
        String ram = ReportEvidence.options(java.util.List.of("DM_VK_RAM_SAVER=1", "DM_VK_TEX_SOFT=0",
                "DM_VK_TEX_SOFT_AUTO=0", "DM_VK_RAM_BUDGET_MB=4951"));
        check(ram.equals(" VK_RAM_SAVER=1 VK_TEX_SOFT=0 VK_TEX_SOFT_AUTO=0 VK_RAM_BUDGET_MB=4951"),
                "explicit RAM and texture overrides " + ram);
        check(ReportEvidence.options(java.util.List.of("DM_VK_RAM_BUDGET_MB=path/private"))
                .equals(" VK_RAM_BUDGET_MB=custom"), "non-numeric RAM override");
        String choice = "[nxlaunch] GPU driver: first (picked in the launcher)\n";
        String actual = "[dm] [vk] driver: actual driver ID 18\n";
        check(ReportEvidence.driver(choice).equals("Selected at launch: first"), "selection");
        check(ReportEvidence.driver(choice + actual).equals("actual driver ID 18"), "runtime");
        check(ReportEvidence.driver("[nxlaunch] GPU driver: test ([path]").equals("Selected at launch: test"),
                "driver at compiler startup");
        String killed = ReportEvidence.gpuExit(ExitNotice.SIGNALED, 11, 512 * 1024);
        check(killed.contains("signal=11") && killed.contains("androidSampleRssMiB=512"), "compiler signal and RSS");
        String low = ReportEvidence.gpuExit(ExitNotice.LOW_MEMORY, 9, 0);
        check(low.contains("low-memory") && !low.contains("signal=") && !low.contains("Rss"), "compiler memory exit");
        check(!ReportEvidence.gpuExit(ExitNotice.CRASH_NATIVE, 11, 0).contains("signal="), "ambiguous status is not a signal");
        check(ReportEvidence.gpuExit(ExitNotice.NONE, 0, 0).contains("unavailable"), "missing compiler record");
        check(ReportEvidence.exitDetails(Map.of("state", "native", "sig", "11", "addr", "0x000a",
                "pc", "0xabcd", "extra", "private")).equals(" sig=11 addr=0x000a pc=0xabcd"), "early native failure");
        check(ReportEvidence.exitDetails(Map.of("state", "java", "exception", "java.io.IOException: private"))
                .equals(" exception=java.io.IOException"), "Java exception details");
        LogDigest d = new LogDigest(LogDigest.rules(Files.readString(tools.resolve("log_rules.tsv"))),
                LogDigest.noise(Files.readString(tools.resolve("log_noise.tsv"))));
        String text = "[nxlaunch] run version=65536 main=1234 program=0\n" + choice + actual
                + "[dm] [vk] fps: 55.0 game frames a second\n[dm] [nvn] on-screen up to frame 300: footprint 2000 MiB\n"
                + "[dm] CRASH sig=11 addr=0x100 pc=main+0x8109d8 lr=main+0x8109d0 sp=0x7a8d5de3b0\n[dm] bt: main+0x100\n";
        verdicts(d, text);
        String digest = ReportEvidence.game(d, TITLE, text, Map.of("state", "native"), ExitNotice.NONE, 0, "", false, Source.EXIT_PROMPT).digest;
        for (String fact : new String[]{"version=65536", "-- verdict", "main+0x8109d8", "55.0", "footprint 2000 MiB"})
            check(digest.contains(fact), "missing " + fact + " in " + digest);
        check(digest.contains("Native frames: main+0x8109d8 main+0x8109d0 main+0x100"), "game frames");
        String host = "[dm] CRASH sig=6 addr=main+0xbeef pc=abort+0x30 lr=0x1 (libdriver.so+0x1a)\n"
                + "[dm] bt: 0x1 (libdriver.so+0x1a) 0x2 0x3 0x4 0x5 0x6 0x7 0x8 (libnxhost.so+0x8109d0)\n"
                + "[dm] stack scan sp=0x1: [-4]sdk+0x900";
        String nativeDigest = ReportEvidence.game(new LogDigest(d.rules, d.noise), TITLE, host,
                Map.of("state", "native"), ExitNotice.NONE, 0, "", false, Source.PREVIOUS).digest;
        check(nativeDigest.contains("Native frames: libdriver.so+0x1a libnxhost.so+0x8109d0\n"),
                "stripped driver and host frames");
        String stage = ReportEvidence.prepare("Prepare rewrite failed\n" + "line\n".repeat(1500)
                + "Error: cause here\n" + "line\n".repeat(1500) + "terminal error\n");
        check(stage.length() <= 4096 && stage.contains("rewrite failed") && stage.contains("cause here")
                && stage.contains("terminal error"), "Prepare");
    }

    private static ReportEvidence.Game game(LogDigest rules, Source source, String log, String state, int reason, int status) throws IOException {
        return ReportEvidence.game(new LogDigest(rules.rules, rules.noise), TITLE, log,
                Map.of("state", state, "title", TITLE, "log", RUN, "rc", "0"), reason, status, "", false, source);
    }

    private static void gpuReset(LogDigest rules) throws IOException {
        String noise = "line\n".repeat(4096);
        String priority = "[dm] [vk] GPU priority: request 1 accepted for kernel context 39 (DM_VK_KGSL_PRIO)\n";
        String job = "[dm] [RED] vk: GPU fault 2: a job of Android's own drawing in this app "
                + "(kernel context 28, thread RenderThread) failed and the kernel reset the GPU; the kernel gave the context up.\n";
        String state = "[dm] [vk] GPU state TU_OQ_WFI=0 done=597 queued=597 last_recorded=597\n";
        String loss = "VK_ERROR_DEVICE_LOST (RenderThread, 56 bytes binary):\n";
        // A page diagnostic shares the fault number. It must not displace the job that failed.
        String raw = noise + "[dm] [RED] unrelated request failed\n" + noise + priority + noise
                + job + "[dm] [RED] vk: GPU fault 2: read of address 0x1200 (type 1)\n" + noise
                + loss + state + noise + "[dm] CRASH sig=6 pc=abort+0x30\n"
                + state.replace("done=597", "done=999") + noise.repeat(2);
        for (int limit : new int[]{96, 60}) {
            raw = ReportLog.compact(raw, limit * 1024);
            check(raw.length() <= limit * 1024 && raw.contains(job) && raw.contains(loss), "lost GPU reset job");
            check(raw.contains(state) && raw.contains(priority), "lost queue progress or priority");
        }
        var g = game(rules, Source.PREVIOUS, raw, "native", ExitNotice.CRASH_NATIVE, 0);
        String digest = ReportLog.limit(g.digest, 4096);
        check(g.end.equals("GPU loss") && digest.contains("RenderThread") && digest.contains("done=597 queued=597")
                && !digest.contains("done=999"), "GPU reset before abort");

        String lost = "[dm] [RED] vk: GPU fault 18: Android driver reported a GPU reset on wait "
                + "(kernel context 28, thread RenderThread); the kernel gave the context up.\n";
        String recovered = job.replace("the kernel gave the context up", "the context lives, the game goes on");
        String busy = noise + recovered + noise + lost + noise + recovered + noise + loss + state
                + noise + "[dm] CRASH sig=6 pc=abort+0x30\n" + noise.repeat(2);
        String packed = ReportLog.compact(ReportLog.compact(busy, 96 * 1024), 60 * 1024);
        check(packed.contains(lost) && packed.contains(loss), "later recovery displaced the abandoned context");
        String shortReport = game(rules, Source.PREVIOUS, packed, "native", ExitNotice.CRASH_NATIVE, 0).digest;
        check(ReportLog.limit(shortReport, 4096).contains("Android driver reported a GPU reset on wait"),
                "abandoned context missing from digest");
    }

    private static void verdicts(LogDigest rules, String nativeCrash) throws IOException {
        gpuReset(rules);
        String javaCrash = ExitNotice.crashBlock("main", "java.lang.IllegalStateException\n", 1);
        String ordinary = "[dm] [vk] fps: 30.0\n";
        String gpu = "[dm] [RED] vk: wait failed (-4: the device is lost)\n[dm] graceful exit done\n";
        ReportEvidence.Game automatic = game(rules, Source.AUTOMATIC, nativeCrash, "running", ExitNotice.SIGNALED, 11);
        check(automatic.end.equals("crash") && automatic.digest.contains("crash-segv")
                && automatic.digest.contains("[report] source automatic crash"), "matching signal and crash block");
        check(game(rules, Source.AUTOMATIC, nativeCrash, "running", ExitNotice.NONE, 0).end.equals("crash"), "native block");
        check(game(rules, Source.AUTOMATIC, nativeCrash, "running", ExitNotice.EXIT_SELF, 139).end.equals("crash"), "signal exit");
        check(game(rules, Source.AUTOMATIC, javaCrash, "running", ExitNotice.NONE, 0).digest.contains("java-crash"), "Java block");
        String delay = "[dm] [RED] vk: GPU: fence 1 not reached after 2.0 s\n" + ordinary;
        check(game(rules, Source.AUTOMATIC, delay + javaCrash, "running", ExitNotice.CRASH, 0)
                .digest.contains("java-crash"), "recovered fence hid Java crash");
        check(game(rules, Source.AUTOMATIC, "[dm] CRASH sig=11 pc=0x71b3\n", "running", ExitNotice.NONE, 0)
                .end.equals("crash"), "absolute fault PC");
        check(game(rules, Source.AUTOMATIC, "[dm] CRASH sig=6\n[dm] bt: abort+0x30\n", "running", ExitNotice.NONE, 0)
                .end.equals("crash"), "symbolicated backtrace");
        check(game(rules, Source.AUTOMATIC, ordinary, "java", ExitNotice.NONE, 0).end.equals("crash"), "Java record");
        check(game(rules, Source.AUTOMATIC, ordinary, "native", ExitNotice.NONE, 0).end.equals("crash"), "native record");
        check(game(rules, Source.AUTOMATIC, ordinary, "running", ExitNotice.CRASH_NATIVE, 11).end.equals("crash"), "Android crash");
        String fatal = "[dm] FATAL open required file\n";
        String abort = fatal + "[dm] CRASH sig=6 pc=abort+0x30\n";
        for (Source source : new Source[]{Source.EXIT_PROMPT, Source.PREVIOUS, Source.AUTOMATIC}) {
            ReportEvidence.Game host = game(rules, source, abort, "running", ExitNotice.CRASH_NATIVE, 0);
            check(host.end.equals("crash") && host.digest.contains("fatal-open"), "native abort lost its cause or crash label");
        }
        check(game(rules, Source.PREVIOUS, fatal, "running", ExitNotice.NONE, 0).end.equals("host fatal"), "fatal line alone");
        reject(() -> game(rules, Source.AUTOMATIC, fatal, "running", ExitNotice.NONE, 0));
        ReportEvidence.Game prompt = game(rules, Source.EXIT_PROMPT, gpu, "running", ExitNotice.EXIT_SELF, 0);
        check(prompt.end.equals("GPU loss") && prompt.digest.contains("device-lost")
                && prompt.digest.contains("[report] source exit prompt"), "GPU loss before graceful exit");
        Map<String, String> shown = ExitNotice.parse("title=" + TITLE + "\npid=1\nstart=2\nstate=native\nshown.1.2=1\n");
        Map<String, String> restored = ExitNotice.restored(shown, TITLE, ExitNotice.runKey("1", "2"));
        ReportEvidence.Game previous = ReportEvidence.game(new LogDigest(rules.rules, rules.noise), TITLE, ordinary, restored,
                ExitNotice.NONE, 0, "", false, Source.EXIT_PROMPT);
        check(!ExitNotice.pending(restored) && previous.end.equals("crash") && previous.digest.contains("[report] source exit prompt"),
                "a restored task can still report an exit that was already shown");
        Map<String, String> running = Map.of("state", "running");
        check(ReportEvidence.automaticCandidate(running, ExitNotice.NONE, 0, null), "a missing exit may still have a crash log");
        check(ReportEvidence.automaticCandidate(running, ExitNotice.CRASH, 0, "java.lang.IllegalStateException: boom"),
                "an exception message containing oom is not a low-memory kill");
        check(ReportEvidence.automaticCandidate(running, ExitNotice.CRASH, 0, "java.lang.OutOfMemoryError: out of memory")
                && ReportEvidence.automaticCandidate(running, ExitNotice.CRASH_NATIVE, 0, "Scudo OOM"),
                "a recorded allocator crash needs a trace even when its message names memory");
        check(ReportEvidence.automaticCandidate(running, ExitNotice.SIGNALED, 6, "Scudo OOM")
                && ReportEvidence.automaticCandidate(running, ExitNotice.EXIT_SELF, 134, "allocation: out of memory"),
                "an allocator abort with a fault signal still needs its trace");
        check(!ReportEvidence.automaticCandidate(running, ExitNotice.SIGNALED, 9, null)
                && !ReportEvidence.automaticCandidate(running, ExitNotice.UNKNOWN, 0, "lmkd"),
                "a killed process should not start an automatic log scan");
        for (int reason : new int[]{ExitNotice.LOW_MEMORY, ExitNotice.ANR, ExitNotice.USER_REQUESTED, ExitNotice.PACKAGE_UPDATED}) {
            check(!ReportEvidence.automaticCandidate(running, reason, 0, null), "non-crash exit started a scan");
            reject(() -> game(rules, Source.AUTOMATIC, nativeCrash, "running", reason, 0));
        }
        for (String state : new String[]{"host_exit", "stopped"})
            reject(() -> game(rules, Source.AUTOMATIC, nativeCrash, state, ExitNotice.CRASH_NATIVE, 11));
        // A teardown fault is useful in a manual report, but Stop disallows automatic delivery.
        for (String state : new String[]{"native", "java"}) {
            Map<String, String> late = ExitNotice.parse("state=running\nstate=stopped\nstate=" + state + "\n");
            String log = state.equals("native") ? nativeCrash : javaCrash;
            check(!ReportEvidence.automaticCandidate(late, ExitNotice.NONE, 0, ""), "scanning after Stop");
            reject(() -> ReportEvidence.game(new LogDigest(rules.rules, rules.noise), TITLE, log, late,
                    ExitNotice.NONE, 0, "", false, Source.AUTOMATIC));
            check(ReportEvidence.exitDetails(late).contains("stopRequested=true") && state.equals(late.get("state")),
                    "teardown crash lost Stop context");
        }
        for (int status : new int[]{6, 9, 15}) reject(() -> game(rules, Source.AUTOMATIC, nativeCrash, "running", ExitNotice.SIGNALED, status));
        reject(() -> game(rules, Source.AUTOMATIC, ordinary, "running", ExitNotice.SIGNALED, 11));
        reject(() -> game(rules, Source.AUTOMATIC, gpu, "running", ExitNotice.EXIT_SELF, 0));
        reject(() -> game(rules, Source.AUTOMATIC, "quoted CRASH sig=11", "running", ExitNotice.SIGNALED, 11));
        reject(() -> game(rules, Source.AUTOMATIC, "[dm] CRASH sig=11xyz", "running", ExitNotice.SIGNALED, 11));
        reject(() -> game(rules, Source.AUTOMATIC, "[dm] CRASH sig=11", "running", ExitNotice.NONE, 0));
        reject(() -> game(rules, Source.AUTOMATIC, "[dm] CRASH sig=11 pc=?", "running", ExitNotice.NONE, 0));
        reject(() -> game(rules, Source.AUTOMATIC, "[dm] CRASH sig=11\n[dm] bt: unavailable", "running", ExitNotice.NONE, 0));
        reject(() -> game(rules, Source.AUTOMATIC, "quoted " + javaCrash, "running", ExitNotice.NONE, 0));
        reject(() -> game(rules, Source.AUTOMATIC, ExitNotice.crashBlock("main", "", 1), "running", ExitNotice.NONE, 0));
        check(game(rules, Source.PREVIOUS, ordinary, "host_exit", ExitNotice.NONE, 0).end.equals("normal exit"), "normal");
        check(game(rules, Source.PREVIOUS, ordinary, "stopped", ExitNotice.NONE, 0).end.equals("stopped"), "player stop");
        check(game(rules, Source.PREVIOUS, ordinary, "running", ExitNotice.LOW_MEMORY, 0).end.equals("low memory"), "low memory");
        check(game(rules, Source.PREVIOUS, ordinary, "running", ExitNotice.ANR, 0).end.equals("ANR"), "ANR");
        check(game(rules, Source.PREVIOUS, ordinary, "running", ExitNotice.SIGNALED, 9).end.equals("killed"), "signal kill");
        ReportEvidence.Game live = game(rules, Source.IN_GAME, ordinary, "running", ExitNotice.NONE, 0);
        ReportEvidence.Game past = game(rules, Source.PREVIOUS, ordinary, "running", ExitNotice.NONE, 0);
        ReportEvidence.Game start = game(rules, Source.START_ERROR, "[report] Start failed: missing file", "running", ExitNotice.NONE, 0);
        check(live.end.equals("in-game snapshot") && live.digest.contains("[report] source in-game snapshot"), "snapshot");
        check(past.end.equals("unknown") && past.digest.contains("[report] source previous run"), "unknown");
        check(start.end.equals("start failed") && start.digest.contains("[report] source startup error"), "start failed");
        for (ReportEvidence.Game g : new ReportEvidence.Game[]{live, past, start})
            check(!g.digest.contains("closed") && !g.digest.contains("log cut short"), "assumed exit");
        check(ReportEvidence.needsContext(live.end) && ReportEvidence.needsContext(past.end)
                && !ReportEvidence.needsContext(prompt.end) && !ReportEvidence.needsContext(automatic.end), "report hint");
        String samples = "";
        for (int i = 1; i <= 5; i++) samples += "[nxlaunch] memory: t=" + i + "000000ms rss=3000MiB peak=10496MiB avail=1024MiB "
                + "vkAlloc=10400MiB vkAnon=2048MiB anon=1200MiB swap=2400MiB swapFree=15000MiB minAvail=1024MiB minAt=123400ms "
                + "vkMiB placed=3072 scratch=512 tiles=1280 cache=5120 holes=256 spare=128\n";
        String digest = game(rules, Source.PREVIOUS, samples + nativeCrash + "[nxlaunch] memory: t=6ms\n",
                "running", ExitNotice.SIGNALED, 11).digest;
        check(digest.contains(samples.substring(samples.indexOf('\n') + 1)) && !digest.contains("t=1000000ms")
                && !digest.contains("t=6ms"), "last four pre-crash samples");
        String saver = SAVER.replace("8000.5", "1000.5") + "\n" + SAVER + "\n";
        String low = game(rules, Source.PREVIOUS, saver, "running", ExitNotice.LOW_MEMORY, 0).digest;
        check(low.contains(SAVER) && !low.contains("1000.5"), "latest RAM saver reading");
        String after = SAVER.replace("8000.5", "2000.5") + "\n";
        String saved = game(rules, Source.PREVIOUS, saver + nativeCrash + after, "running", ExitNotice.SIGNALED, 11).digest;
        check(saved.contains(SAVER) && !saved.contains("2000.5"), "pre-crash RAM saver reading");
        String noise = "line\n".repeat(4096);
        String warned = noise + "[dm] [RED] unrelated request failed\n" + noise;
        for (String driver : new String[]{gpu, "[dm] GPU hang: fence\n"}) {
            String crowded = ReportLog.compact(warned + driver + noise.repeat(2), 60 * 1024);
            check(game(rules, Source.EXIT_PROMPT, crowded, "running", ExitNotice.EXIT_SELF, 0).end.equals("GPU loss"),
                    "earlier warning displaced GPU loss");
        }
        String oom = "[dm] Scudo ERROR: Out of memory\n";
        for (String memory : new String[]{oom, "[dm] bt: scudo::reportMapError+0x18\n",
                "terminating due to uncaught exception of type std::bad_alloc\n"}) {
            String pressure = ReportLog.compact(warned + memory + noise + abort + noise.repeat(2), 60 * 1024);
            String rule = memory.contains("bad_alloc") ? "bad-alloc" : "scudo-oom";
            check(pressure.contains(memory) && pressure.contains(abort)
                    && game(rules, Source.PREVIOUS, pressure, "running", ExitNotice.CRASH_NATIVE, 0).digest.contains(rule),
                    "earlier warning displaced " + rule + " or crash");
        }
        String counters = "[dm] [vk] fps: 29.7\n[dm] [vk] memory: " + "x".repeat(128)
                + "\n[dm] [nvn] timing up to frame " + "x".repeat(285)
                + "\n[dm] [nvn] retained at frame 9200: 18000 program copies, 16500 compact keys (3.71 MiB together), dirty tables 51.32 MiB (2.56 replaced)"
                + "\n[dm] [nvn] on-screen up to frame " + "x".repeat(142) + "\n" + SAVER + "\n";
        String fault = nativeCrash.substring(nativeCrash.indexOf("[dm] CRASH"));
        String play = "[nxlaunch] foreground this run 305 s\n";
        String timed = noise + "[nxlaunch] foreground this run 15 s\n" + noise + play + counters
                + samples + noise + fault + "[nxlaunch] foreground this run 320 s\n" + noise.repeat(2);
        for (int limit : new int[]{96, 60}) timed = ReportLog.compact(timed, limit * 1024);
        String timing = game(rules, Source.PREVIOUS, timed, "running", ExitNotice.SIGNALED, 11).digest;
        String detail = ReportLog.limit(new ReportLog().clean(timing), 4096);
        check(detail.contains(play) && !detail.contains("this run 15 s") && !detail.contains("this run 320 s")
                && detail.contains("sample frame 9180"), "foreground and budget before the crash");
        String warm = "[dm] [vk] prepare: the game goes on (memory reserve reached) after 0.4 s: "
                + "0 of 4500 pipeline keys checked, 0 ready (read from the saved cache or compiled now)\n";
        String cacheLimit = "[dm] [vk] image cache limit 1194 MiB: images 1216 MiB, MemTotal 11000 MiB, "
                + "MemAvailable 434 MiB (reserve 512), image heap 9000 MiB, budget 3466 MiB, usage 3074 MiB\n";
        String later = "[dm] [vk] fps: 0.0\n[dm] [nvn] retained at frame 9300: after exit\n"
                + cacheLimit.replace("1194", "9000") + warm.replace("0 ready", "4500 ready");
        String metrics = game(rules, Source.PREVIOUS, warm + cacheLimit + counters + fault + later, "running", ExitNotice.SIGNALED, 11).digest;
        check(metrics.contains("[vk] fps: 29.7") && metrics.contains("[nvn] retained at frame 9200:")
                && !metrics.contains("after exit") && !metrics.contains("[vk] fps: 0.0"), "pre-crash frame metrics");
        check(metrics.contains("memory reserve reached") && metrics.contains("0 of 4500 pipeline keys checked, 0 ready")
                && metrics.contains("image cache limit 1194 MiB") && !metrics.contains("4500 ready")
                && !metrics.contains("image cache limit 9000 MiB"), "pre-crash shader and heap measurements");
        String launch = "[nxlaunch] run version=65536 texture=0 VK_RAM_SAVER=1 VK_TEX_SOFT=0\n"
                + "[report] exit state=running androidReason=3 background=false loggedSeconds=37\n";
        String reclaimed = game(rules, Source.PREVIOUS, launch + warm + cacheLimit + counters + samples,
                "running", ExitNotice.LOW_MEMORY, 0).digest;
        String issue = ReportLog.limit(new ReportLog().clean(reclaimed), 4096);
        check(issue.contains("0 of 4500 pipeline keys checked, 0 ready") && issue.contains("budget 3466 MiB, usage 3074 MiB"),
                "shader completion or heap budget missing from low-memory issue");
        check(ReportEvidence.textureDetail(0, "0", 0).equals("texture detail Full (override at launch), RAM saver off (DM_VK_RAM_SAVER=0)"),
                "explicit Full with RAM saver off");
        check(ReportEvidence.textureDetail(2, "", 2).equals("texture detail Softest (automatic at launch), RAM saver strong (DM_VK_RAM_SAVER=2)"),
                "Strong without an override");
        check(ReportEvidence.textureDetail(1, "1", 1).contains("Softer (override at launch)"), "explicit Softer");
        String textureStart = "[nxlaunch] " + ReportEvidence.textureDetail(0, null, 1) + "\n";
        String reduced = "[dm] [vk] texture detail: first reduced texture at frame 410, first mip level 1\n";
        String changed = noise + textureStart + noise + reduced + noise + counters + samples + noise.repeat(2);
        for (int limit : new int[]{96, 60}) changed = ReportLog.compact(changed, limit * 1024);
        check(changed.contains(textureStart) && changed.contains(reduced), "lost texture change after launch");
        String summary = game(rules, Source.PREVIOUS, changed, "running", ExitNotice.LOW_MEMORY, 0).digest;
        String texture = ReportLog.limit(new ReportLog().clean(summary), 4096);
        check(texture.contains("Full (automatic at launch)") && texture.contains("first reduced texture at frame 410")
                && texture.contains("6 soft textures (15.0 MiB omitted)"),
                "the starting detail alone cannot explain texture memory");
        String compact = ReportLog.compact(noise + counters + samples + fault + noise.repeat(2), 60 * 1024);
        check(compact.contains(counters) && compact.contains(samples.substring(samples.indexOf('\n') + 1))
                && compact.contains(fault), "lost memory or timing evidence in smallest upload");
        String longWarning = "[dm] request failed " + "x".repeat(3800) + "\n";
        String dense = noise + warm + noise + longWarning + counters + noise + gpu + noise + oom + noise
                + cacheLimit + noise + samples + fault + later + noise.repeat(2);
        for (int limit : new int[]{96, 60}) {
            dense = ReportLog.compact(dense, limit * 1024);
            check(dense.length() <= limit * 1024 && dense.contains(longWarning) && dense.contains(counters)
                    && dense.contains(warm) && dense.contains(cacheLimit)
                    && dense.contains("the device is lost") && dense.contains(oom) && dense.contains(fault)
                    && dense.contains(samples.substring(samples.indexOf('\n') + 1)), "repeated compaction lost evidence");
        }
        for (String crash : new String[]{"[dm] CRASH sig=11 pc=main+0x123\n", javaCrash.replace("\n", "\r\n")}) {
            String raw = noise + "[dm] CRASH sig=0\n" + ExitNotice.JAVA_CRASH + "truncated\n" + noise
                    + samples + noise + crash + noise + "[nxlaunch] memory: t=6ms\n" + noise;
            String kept = ReportLog.compact(raw, 16384);
            check(kept.contains(samples.substring(samples.indexOf('\n') + 1)) && kept.contains(crash)
                    && !kept.contains("t=6ms"), "malformed header displaced crash evidence");
        }
    }

    private static void acknowledgements() {
        String first = "state=native\npid=42\nstart=100\n";
        String shown = ExitNotice.shownKey(ExitNotice.parse(first)) + "=1\n";
        check(!ExitNotice.pending(ExitNotice.parse(first + shown)), "same exit acknowledged");
        check(!ExitNotice.pending(ExitNotice.parse(first + "shown=1\n")), "legacy acknowledgement");
        String next = first + "start=200\n";
        check(ExitNotice.pending(ExitNotice.parse(next + shown)), "late digest with reused PID");
        check(ExitNotice.pending(ExitNotice.parse(first + "pid=43\n" + shown)), "different PID");
        String latest = ExitNotice.shownKey(ExitNotice.parse(next)) + "=1\n";
        check(!ExitNotice.pending(ExitNotice.parse(next + latest + shown)), "late digest cannot undo acknowledgement");
    }

    private static void queue(Path dir) throws IOException {
        ReportQueue q = new ReportQueue(dir.toFile());
        String manual = "ABCD-EFGH", auto = "JKLM-NPQR";
        byte[] bytes = "reviewed".getBytes(StandardCharsets.UTF_8);
        check(!q.optedIn(Long.MAX_VALUE), "default consent");
        reject(() -> q.add(auto, bytes, true, 0));
        q.add(manual, bytes, false, 0);
        reject(() -> q.add(manual, bytes, false, 0));
        reject(() -> q.add("bad/path", bytes, false, 0));
        reject(() -> q.add(auto, new byte[ReportQueue.MAX_BYTES + 1], false, 0));
        q.optIn(true);
        Files.setLastModifiedTime(dir.resolve("automatic"), java.nio.file.attribute.FileTime.fromMillis(0));
        check(!q.optedIn(Long.MAX_VALUE), "unavailable consent timestamp");
        q.optIn(true);
        reject(() -> q.add(auto, bytes, true, 0));
        q.add(auto, bytes, true, Long.MAX_VALUE);
        check(q.pending().length == 2, "opted in");
        q.defer(1000, "900");
        ReportQueue after = new ReportQueue(dir.toFile());
        check(after.delay(2000) == 899000 && after.delay(901000) == 0 && after.pending().length == 2, "persisted delay");
        for (int code : new int[]{429, 500, 503, 504}) check(!ReportQueue.permanent(code), "transient");
        for (int code : new int[]{400, 409, 413, 415}) check(ReportQueue.permanent(code), "permanent");
        File pending = dir.resolve(auto + "-auto.json").toFile();
        byte[] buffered = Files.readAllBytes(pending.toPath());
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        check(q.writeIfPending(pending, buffered, body) && Arrays.equals(buffered, body.toByteArray()), "automatic upload");
        body.reset();
        after.optIn(false);
        check(!q.writeIfPending(pending, buffered, body) && body.size() == 0, "opted out during connection");
        Files.write(pending.toPath(), buffered);
        check(!q.writeIfPending(pending, buffered, body) && body.size() == 0, "revoked consent before deletion");
        Files.delete(pending.toPath());
        check(after.pending().length == 1 && Arrays.equals(bytes, Files.readAllBytes(after.pending()[0].toPath())), "manual survives");
        check(q.writeIfPending(after.pending()[0], bytes, body) && Arrays.equals(bytes, body.toByteArray()), "manual upload");
        after.finish(after.pending()[0], true);
        check(manual.equals(q.last(true)) && q.pending().length == 0, "sent");
        for (int i = 0; i < ReportQueue.MAX_REPORTS; i++) q.add("ABCD-EFG" + (char) ('A' + i), bytes, false, 0);
        reject(() -> q.add(auto, bytes, false, 0));
        q.finish(q.pending()[0], false);
        check(!q.last(false).isEmpty(), "failed");
        File cleared = q.pending()[0];
        q.clear();
        check(q.pending().length == 0, "cancel");
        body.reset();
        check(!q.writeIfPending(cleared, bytes, body) && body.size() == 0, "manual report cleared during connection");
    }
}
