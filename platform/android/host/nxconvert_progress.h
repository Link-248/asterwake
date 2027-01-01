#pragma once

typedef struct {
    nxformat_cancel *cancel;
    uint64_t total;
    atomic_int percent;
} Conversion;

// NXFormat serializes callbacks for one run. Only the percentage is shared
// with the Android service thread. Totals are deltas, progress is cumulative.
static int progress_line(Conversion *job, const char *line) {
    uint64_t bytes;
    if (sscanf(line, "@TOTAL\t%" SCNu64, &bytes) == 1) {
        job->total += bytes;
        return 1;
    }
    if (sscanf(line, "@PROGRESS\t%" SCNu64, &bytes) != 1) return 0;
    if (job->total) {
        // Rereads can exceed the estimate. Reserve completion for validation.
        int percent = bytes >= job->total ? 99 : (int)(100.0 * bytes / job->total);
        if (percent > atomic_load(&job->percent)) atomic_store(&job->percent, percent);
    }
    return 1;
}
