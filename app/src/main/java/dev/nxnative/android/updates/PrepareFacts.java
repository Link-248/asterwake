package dev.nxnative.android.updates;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** One Prepare attempt. Recognize facts before redaction removes a path or a whole line.
 * Only fixed labels and bounded numbers can reach the summary. The body still needs full redaction. */
final class PrepareFacts {
    private static final Pattern TOOL = Pattern.compile(", engine [^:]{1,64}: (?:prepare/pack/|prepare/shaders/)"
            + "((?:pack_android|split_android|prepare_split|shader_split|vk_android_build)\\.py)(?: |$)");
    private static final String CODE = "(-?[0-9]{1,3})(?=$|[\\s,);:])";
    private static final Pattern EXIT = Pattern.compile("^(?:[^:=/\\\\]{1,96}(?:: exit code | stopped with code )"
            + "|(?:\\[RED\\] )?(?:patch_nso|nro_collect|shader_split|vk_android_build)\\.py exit code )" + CODE);
    private static final Pattern STATUS = Pattern.compile("(?:pack process [0-9]+ ended \\((native crash|Java crash|low memory|reason [0-9]{1,2}), status "
            + "|GPU import preparation returned )" + CODE);
    private static final Pattern SIGNAL = Pattern.compile("(?:Fatal signal |CRASH sig=|, signal )" + CODE);
    private static final Pattern MISSING_RESULTS = Pattern.compile(
            "^(?:\\[RED\\] )?([1-9][0-9]{0,7}) shaders have no result \\(the translator wrote neither a module nor a reason for them, from ");
    private static final Pattern UNSUPPORTED_VULKAN = Pattern.compile(
            "^(?:\\[dm\\] )?(?:\\[RED\\] )?vk: device .+ is Vulkan ([0-9]\\.[0-9]{1,2}): the replay needs ([0-9]\\.[0-9]{1,2})$");
    private static final Pattern ERRNO = Pattern.compile("\\b(?:errno[ =]|Errno )([0-9]{1,3})\\b");
    private enum OsError {
        ENOSPC(28, "No space left on device"), ENOMEM(12, "Cannot allocate memory"),
        EACCES(13, "Permission denied"), EPERM(1, "Operation not permitted"),
        EROFS(30, "Read-only file system"), EIO(5, "Input/output error"),
        ENOENT(2, "No such file or directory"), EMFILE(24, "Too many open files");

        final int code;
        final String message;
        final Pattern text;

        OsError(int code, String message) {
            this.code = code;
            this.message = message;
            text = Pattern.compile("(?:^|[\\s(:=])(?:" + name() + "|" + Pattern.quote(message) + ")(?=$|[\\s,):]|\\.$)");
        }
    }
    private static final OsError[] ERRORS = OsError.values();
    private String tool = "", operation = "", category = "", exception = "", errno = "", check = "";
    private String exit = "", status = "", signal = "";
    private boolean decoderCorruption;
    private int warnings;

    // Called on complete lines from each scan window, before compaction can displace the actual failure.
    String scan(String raw) {
        StringBuilder kept = null;
        int from = 0;
        for (int i = 0; i < raw.length(); ) {
            int end = raw.indexOf('\n', i);
            if (end < 0) end = raw.length();
            if (end - i <= 4096) {
                String line = raw.substring(i, end);
                boolean warning = line.contains("Access denied finding property ") && line.contains("vendor.mesa");
                if (warning || ReportLog.override(line)) {
                    if (kept == null) kept = new StringBuilder();
                    kept.append(raw, from, i);
                    from = Math.min(raw.length(), end + 1);
                    if (warning) warnings++;
                } else accept(line);
            }
            i = end + 1;
        }
        return kept == null ? raw : kept.append(raw, from, raw.length()).toString();
    }

    private void accept(String line) {
        if (line.startsWith("== ")) {
            Matcher m = TOOL.matcher(line);
            if (m.find()) tool = " tool=" + m.group(1);
            return;
        }
        if (line.startsWith("stage: ")) {
            if (line.startsWith("stage: checking the rewritten code")) operation = " operation=check-code";
            if (line.startsWith("stage: checking the shader library")) operation = " operation=check-library";
            if (line.startsWith("stage: copying the shader library into the pack")) operation = " operation=copy-library";
            if (line.startsWith("stage: writing the pack's list of files")) operation = " operation=write-manifest";
            return;
        }
        if (line.startsWith("dump check: no SHA-256 mismatch")) check = " dumpCheck=no-mismatch";
        if (line.startsWith("dump check: not finished")) check = " dumpCheck=incomplete";
        if (line.contains("does not match its SHA-256")) check = " dumpCheck=mismatch";
        if (line.contains("exit code ") || line.contains("stopped with code ")) {
            Matcher m = EXIT.matcher(line);
            if (m.find()) exit = " exit=" + Integer.parseInt(m.group(1));
        }
        if (line.contains("status ") || line.contains("GPU import preparation returned ")) {
            Matcher m = STATUS.matcher(line);
            if (m.find()) {
                String reason = m.group(1);
                status = " status=" + Integer.parseInt(m.group(2));
                if (reason != null) status += " processExit=" + reason.replace(" crash", "").replace(' ', '-');
            }
        }
        if (line.contains("signal ") || line.contains("sig=")) {
            Matcher m = SIGNAL.matcher(line);
            if (m.find()) {
                int n = Integer.parseInt(m.group(1));
                if (n > 0 && n <= 64) signal = " signal=" + n;
            }
        }
        failure(line);
    }

    private void osError(String line) {
        if (line.startsWith("[pack] thread placement:")) return;
        // plat_maps_count can use the kernel default when Android hides this limit.
        // Keep the diagnostic in the log without replacing the failed operation's errno.
        if (line.contains("vm.max_map_count: /proc/sys/vm/max_map_count could not be read (")
                && line.endsWith("65530, the kernel's default, assumed")) return;
        if (line.contains("errno") || line.contains("Errno")) {
            Matcher number = ERRNO.matcher(ReportLog.maskPath(line));
            if (number.find()) {
                int code = Integer.parseInt(number.group(1));
                for (OsError error : ERRORS) if (code == error.code) errno = " errno=" + error;
                return;
            }
        }
        for (OsError error : ERRORS)
            if ((line.contains(error.name()) || line.contains(error.message)) && error.text.matcher(ReportLog.maskPath(line)).find()) {
                errno = " errno=" + error;
                return;
            }
    }

    // PrepareText strips [RED] from the checkpoint's copy of the final tool message.
    private void failure(String line) {
        osError(line);
        // A decoder can reject a candidate stream and continue. Record the observation separately.
        if (line.contains("ZstdError:") && line.contains("Data corruption detected")) decoderCorruption = true;
        if (line.contains("zeros, not a zstd frame")) category = "zstd-zeroes";
        else if (line.contains("bytes that are not a zstd frame")) category = "zstd-not-frame";
        else if (line.contains("zstd frame damaged after its start")) category = "zstd-damaged";
        else if (line.contains("the zstd frame ends early")) category = "zstd-truncated";
        else if (line.contains("zstd made no progress")) category = "zstd-stalled";
        else if (line.contains("zstd extent")) category = "zstd-extent";
        else if (line.contains("The .nup is damaged")) category = "damaged-package";
        else if (line.contains("result files are still cut short after translating them again")) category = "truncated-results";
        else if (line.contains("shaders have no result")) {
            Matcher m = MISSING_RESULTS.matcher(line);
            if (m.find()) category = "missing-results missingResults=" + m.group(1);
        } else if (line.contains("the replay needs")) {
            Matcher m = UNSUPPORTED_VULKAN.matcher(line);
            if (m.matches()) category = "vulkan-unsupported vulkan=" + m.group(1) + " required=" + m.group(2);
        } else if (line.contains("control section or code area differs")) category = "shader-conflict";
        else if (line.contains("thread group is 0")) category = "shader-thread-group";
        else if (line.contains("cannot publish a complete shader survey")) category = "incomplete-survey";
        else if (line.contains("archive decoder service exited")) category = "decoder-exit";
        else if (line.contains("rewritten code differs")) category = "code-mismatch";
        else if (line.contains("rewrite step has not finished")) category = "incomplete-rewrite";
        else if (line.contains("did not build: no library written")) category = "library-build";
        else if (line.contains("are not in the package")) category = "missing-shaders";
        else if (line.contains("MemoryError") || line.contains("out of memory")) category = "out-of-memory";
        else if (line.contains("KeyError:")) exception = "key-error";
        else if (line.contains("ValueError:")) exception = "value-error";
        else if (line.contains("OSError:")) exception = "os-error";
        else if (exception.isEmpty() && line.contains("[RED]")) exception = "tool-message";
    }

    String summary() {
        // A later wrapper exception is less specific than a decoder or compiler diagnosis.
        String cause = category.isEmpty() ? exception : category;
        String facts = tool + operation + (cause.isEmpty() ? "" : " category=" + cause) + exit + status + signal + errno
                + check + (decoderCorruption ? " decoderError=zstd-corruption" : "")
                + (warnings == 0 ? "" : " propertyWarnings=" + warnings);
        return facts.isEmpty() ? "" : "[prepare]" + facts + "\n";
    }
}
