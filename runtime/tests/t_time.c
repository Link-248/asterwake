// Clock snapshot arithmetic (hle_time.c, from PR #36): CalculateSpanBetween and CalculateStandardUserSystemClockDifferenceByUser looked up by their mangled names in the real swforce
// registrations, run on both host snapshot entries and on edited copies; the C library's local-time functions, UTC as on a Switch, against nn::time's local conversion (issue #2784)
#include "guest/hle.h"
#include <sched.h>
#include <sys/wait.h>
#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME ((clockid_t)100)
#endif
static int64_t test_boot, test_wall, test_mono = 37;
static _Atomic unsigned boot_reads, wall_reads;
static uint64_t test_clock_ns(clockid_t clock) {
    if (clock == CLOCK_BOOTTIME) { ++boot_reads; return test_boot * 1000000000ull; }
    if (clock != CLOCK_MONOTONIC) abort();
    return test_mono * 1000000000ull + 123;
}
static int test_clock_gettime(clockid_t clock, struct timespec *ts) {
    if (clock == CLOCK_REALTIME) { ++wall_reads; *ts = (struct timespec){test_wall, 456}; }
    else if (clock == CLOCK_MONOTONIC) *ts = (struct timespec){test_mono, 123};
    else abort();
    return 0;
}
// Hold a checkpoint inside fsync while the guest exercises its clock hooks.
static _Atomic int hold_sync, at_sync;
static int sync_notice = -1;
static int test_fsync(int fd) {
    int n = atomic_fetch_add(&at_sync, 1) + 1;
    if (sync_notice >= 0 && n == 4) {
        // Both recovery renames are visible. The second directory sync is still pending.
        if (write(sync_notice, "x", 1) != 1) abort();
        for (;;) pause();
    }
    while (atomic_load(&hold_sync)) sched_yield();
    return fsync(fd);
}
#define fsync test_fsync
#define plat_clock_ns test_clock_ns
#define clock_gettime test_clock_gettime
#include "services/hle_time.c"
#undef fsync
#undef clock_gettime
#undef plat_clock_ns
#include "services/hle_net.c"   // DM_ONLINE: nifm proxy setting and nsd name resolution
#include <mach-o/getsect.h>

void dm_guest_sleep_ns(int64_t ns) { (void)ns; }   // hle_net.c (socket Poll) links these
uint64_t guest_ns(void) { return test_clock_ns(CLOCK_MONOTONIC); }
static int checks, fails;
extern const struct mach_header_64 _mh_execute_header;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)
static void *hook(const char *name) {
    unsigned long bytes = 0;
    const hle_force_ent *e = (const hle_force_ent *)getsectiondata(&_mh_execute_header, "__DATA", "swforce", &bytes);
    void *fn = NULL; unsigned count = 0;
    for (size_t i = 0; e && i < bytes / sizeof *e; i++) if (!strcmp(e[i].name, name)) { count++; fn = (void *)e[i].fn; }
    CHECK(count == 1 && fn, name);
    return count == 1 ? fn : NULL;
}
static void *section_fn(const char *sect, const char *name, unsigned *count) {
    unsigned long bytes = 0; void *fn = NULL; *count = 0;
    const hle_ent *e = (const hle_ent *)getsectiondata(&_mh_execute_header, "__DATA", sect, &bytes);   // hle_force_ent and hle_ent both begin {name, fn}
    size_t step = !strcmp(sect, "swforce") ? sizeof(hle_force_ent) : sizeof(hle_ent);
    for (size_t i = 0; e && i < bytes / step; i++) { const hle_ent *x = (const hle_ent *)((const char *)e + i * step); if (!strcmp(x->name, name)) { ++*count; fn = x->fn; } }
    return fn;
}
// The C library's local time is UTC (the SDK's own functions run; the pass-through table maps to the host's UTC ones), nn::time's is the host zone's
static void check_utc_libc(void) {
    static const char *names[] = {"localtime", "localtime_r", "mktime"}; unsigned n;
    for (int i = 0; i < 3; i++) { section_fn("swforce", names[i], &n); CHECK(n == 0, "the SDK's localtime / localtime_r / mktime are not taken over"); }
    setenv("TZ", "Asia/Seoul", 1); tzset();
    int64_t (*mk)(struct tm *) = section_fn("swhle", "mktime", &n);
    struct tm *(*lt)(const int64_t *, struct tm *) = section_fn("swhle", "localtime_r", &n);
    const int64_t save = 1794761043;   // Hades II's save header time, 2026-11-15 16:44:03 UTC
    struct tm u; time_t sv = (time_t)save; gmtime_r(&sv, &u);
    CHECK(mk && mk(&u) == save, "mktime of a UTC struct tm gives the time back unchanged (TZ=Asia/Seoul)");
    struct tm l; CHECK(lt && lt(&save, &l) == &l && l.tm_hour == 16 && l.tm_min == 44 && l.tm_gmtoff == 0, "localtime_r is UTC (TZ=Asia/Seoul)");
    Result (*cal)(CalendarTime *, CalendarAdditionalInfo *, const int64_t *) = hook("_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE");
    CalendarTime ct; CalendarAdditionalInfo ai;
    CHECK(cal && cal(&ct, &ai, &save) == RES_OK && ct.day == 16 && ct.hour == 1 && ct.minute == 44 && ai.offset == 9 * 3600, "ToCalendarTime converts in the host zone (01:44 KST)");
    setenv("TZ", "UTC", 1); tzset();
}
// The SDK's detail:: periodic benefit claim, as guest_sym finds it: records what the host's public entry passed on and answers 7
static const void *claim_args[5];
static uint64_t fake_claim(void *ctx, const uint8_t *snap, const int64_t *max_penalty, const int64_t *acceptable, const void *callback) {
    claim_args[0] = ctx; claim_args[1] = snap; claim_args[2] = max_penalty; claim_args[3] = acceptable; claim_args[4] = callback; return 7;
}
void *guest_sym(const char *name) {
    return !strcmp(name, "_ZN2nn4time6detail39ClaimPeriodicBenefitWithUserSystemClockEPNS0_27PeriodicBenefitClaimContextERKNS0_13ClockSnapshotERKNS_8TimeSpanES9_PKNS0_25CheckCalendarTimeCallbackE") ? (void *)fake_claim : NULL;
}
static void put64(uint8_t *s, int off, int64_t v) { memcpy(s + off, &v, 8); }
static int64_t get64(const uint8_t *s, int off) { int64_t v; memcpy(&v, s + off, 8); return v; }

static _Atomic int start_readers;
static void *first_point(void *out) {
    while (!atomic_load(&start_readers)) sched_yield();
    h_time_SteadyNow(out);
    return NULL;
}

static void finish_checkpoint(void) {
    atomic_store(&hold_sync, 0);
    for (;;) {
        pthread_mutex_lock(&steady_mu);
        int busy = writing;
        pthread_mutex_unlock(&steady_mu);
        if (!busy) return;
        sched_yield();
    }
}

enum ClockReaders { SERIAL, CONCURRENT, INTERRUPT_WRITE };
typedef struct { uint8_t initial[24], first[0xd0], last[0xd0]; int checks, fails; } ClockRun;
// Each child starts with cold clock caches. Only the anchor survives the process.
static ClockRun clock_run(const char *id, int64_t boot, int64_t wall, int64_t sleep, int64_t wall_step,
                          int legacy, enum ClockReaders readers) {
    int pipefd[2], status;
    ClockRun run = {0};
    if (pipe(pipefd) < 0) abort();
    pid_t pid = fork();
    if (pid < 0) abort();
    if (!pid) {
        close(pipefd[0]);
        alarm(10);
        atomic_store(&hold_sync, 1);
        checks = fails = 0;
        test_boot = boot; test_wall = wall;
        setenv("NX_BOOT_ID", id, 1);
        if (legacy) setenv("DM_STEADY_LEGACY", "1", 1); else unsetenv("DM_STEADY_LEGACY");
        Result (*point)(uint8_t *) = hook("_ZN2nn4time19StandardSteadyClock19GetCurrentTimePointEPNS0_20SteadyClockTimePointE");
        Result (*free_point)(uint8_t *) = hook("_ZN2nn4time38GetStandardSteadyClockCurrentTimePointEPNS0_20SteadyClockTimePointE");
        uint8_t initial[24];
        if (readers == CONCURRENT) {
            pthread_t threads[8]; uint8_t points[8][24];
            for (int i = 0; i < 8; ++i) if (pthread_create(&threads[i], NULL, first_point, points[i])) abort();
            atomic_store(&start_readers, 1);
            for (int i = 0; i < 8; ++i) pthread_join(threads[i], NULL);
            for (int i = 1; i < 8; ++i) CHECK(!memcmp(points[0], points[i], 24), "concurrent first reads agree");
            memcpy(initial, points[0], sizeof initial);
        }
        unsigned before_boot = boot_reads, before_wall = wall_reads;
        h_time_Snapshot(run.first);
        if (readers == CONCURRENT) CHECK(!memcmp(initial, run.first + 0x90, sizeof initial), "concurrent initialization and subsequent snapshot agree");
        CHECK(boot_reads == before_boot + !legacy && wall_reads == before_wall + 1, "one clock pair per snapshot including its context");
        uint8_t tp[24];
        CHECK(point && point(tp) == RES_OK && !memcmp(tp, run.first + 0x90, 24), "member point matches snapshot");
        if (readers != SERIAL) {
            while (!atomic_load(&at_sync)) sched_yield();
            CHECK(point(tp) == RES_OK && !memcmp(tp, run.first + 0x90, 24), "guest clock returns while checkpoint fsync is stalled");
        }
        memcpy(run.initial, tp, sizeof run.initial);
        if (readers != INTERRUPT_WRITE) finish_checkpoint();
        h_time_Snapshot(run.first);
        CHECK(!memcmp(run.first + 16, run.first + 0x98, 16), "user context follows the published steady source");
        int64_t net = -1;
        CHECK(h_time_NetNow(&net) == RES_FAIL && net == -1 && !memcmp(run.first, run.first + 0x20, 0x20) &&
              get64(run.first, 0x40) == get64(run.first, 0x48), "offline snapshot carries the user clock in its network fields");
        setenv("DM_STEADY_LEGACY", legacy ? "0" : "1", 1);  // takes effect at restart
        test_boot += sleep; test_wall += sleep + wall_step;
        h_time_Snapshot(run.last);
        if (readers != INTERRUPT_WRITE) finish_checkpoint();
        h_time_Snapshot(run.last);
        CHECK(free_point && free_point(tp) == RES_OK && !memcmp(tp, run.last + 0x90, 24), "free point matches snapshot");
        int64_t frame[2];
        CHECK(h_time_MonoTimespec(frame) == 0 && frame[0] == test_mono && frame[1] == 123, "frame timespec uses awake time");
        run.checks = checks; run.fails = fails;
        _exit(write(pipefd[1], &run, sizeof run) == sizeof run ? 0 : 1);
    }
    close(pipefd[1]);
    ssize_t n = read(pipefd[0], &run, sizeof run);
    close(pipefd[0]);
    if (waitpid(pid, &status, 0) != pid) abort();
    CHECK(n == sizeof run && WIFEXITED(status) && !WEXITSTATUS(status), "clock process completed");
    checks += run.checks; fails += run.fails;
    return run;
}

static void check_pending_reservation(const ClockRun *committed) {
    int notice[2], status;
    if (pipe(notice)) abort();
    pid_t writer = fork();
    if (writer < 0) abort();
    if (!writer) {
        close(notice[0]);
        sync_notice = notice[1];
        alarm(10);
        setenv("NX_BOOT_ID", "boot-f", 1);
        test_boot = 200; test_wall = 278;
        uint8_t point[24];
        h_time_SteadyNow(point);
        for (;;) pause();
    }
    close(notice[1]);
    char byte;
    if (read(notice[0], &byte, 1) != 1) abort();
    close(notice[0]);
    ClockRun reader = clock_run("boot-f", 200, 278, 0, 0, 0, SERIAL);
    CHECK(!same_source(committed->first, reader.first, 0x90) &&
          get64(reader.first, 0x90) == get64(committed->first, 0x90) + 198,
          "a cold reader cannot spend a reservation whose second directory sync is stalled");
    if (kill(writer, SIGKILL) || waitpid(writer, &status, 0) != writer || !WIFSIGNALED(status)) abort();
}

static void check_steady_clock(void) {
    char dir[] = "/tmp/t_time.XXXXXX", path[128];
    if (!mkdtemp(dir)) abort();
    snprintf(path, sizeof path, "%s/steady-clock", dir);
    setenv("NX_STEADY_DIR", dir, 1);
    unsetenv("DM_TIME"); unsetenv("DM_TIME_OFFSET"); unsetenv("DM_FIXED_TIME"); unsetenv("DM_ONLINE");
    ClockRun a = clock_run("boot-a", 100, 1000, 3600, 0, 0, CONCURRENT);
    CHECK(get64(a.first, 0x90) == 100 && get64(a.last, 0x90) == 3700, "missing anchor and an hour of deep sleep");
    CHECK(get64(a.first, 0x40) == 1000 && get64(a.last, 0x40) == 4600 &&
          get64(a.first, 0) == get64(a.last, 0), "sleep advances user and steady together");

    ClockRun b = clock_run("boot-b", 7, 4900, 15, -500, 0, CONCURRENT);
    int64_t span;
    CHECK(get64(b.first, 0x90) == 4000 && get64(b.last, 0x90) == 4015, "reboot bridges wall time, a wall adjustment during play leaves steady running");
    CHECK(h_time_SpanBetween(&span, a.last, b.first) == 1 && span == 300000000000LL, "CalculateSpanBetween across boots");

    setenv("DM_TIME_OFFSET", "5000", 1);
    ClockRun same = clock_run("boot-b", 25, 2000, 56, 0, 0, SERIAL);
    CHECK(get64(same.first, 0x90) == 4018 && get64(same.first, 0x40) == 7000, "relaunch reuses offset despite wall rollback and user override");
    unsetenv("DM_TIME_OFFSET");
    FILE *f = fopen(path, "rb"); SteadyAnchor saved;
    if (!f || fread(&saved, sizeof saved, 1, f) != 1 || fclose(f)) abort();
    CHECK(saved.wall == 2056 && saved.steady == get64(same.last, 0x90), "checkpoint uses raw wall time despite the user offset");
    ClockRun c = clock_run("boot-c", 3, 2000, 59, 0, 0, SERIAL);
    CHECK(get64(c.first, 0x90) == saved.through && same_source(c.first, same.last, 0x90),
          "unchanged or earlier wall time across reboot covers every reserved second");
    ClockRun d = clock_run("boot-d", 9, 100, 20, 0, 0, SERIAL);
    CHECK(get64(d.first, 0x90) == get64(c.last, 0x90) + 59 && same_source(d.first, c.last, 0x90),
          "backward wall across a reboot covers the prior minute");
    ClockRun legacy = clock_run("boot-d", 50, 200, 70, 0, 1, SERIAL);
    CHECK(get64(legacy.first, 0x90) == 37 && get64(legacy.last, 0x90) == 37 &&
          !same_source(d.last, legacy.first, 0x90), "legacy awake time has its own source");
    setenv("DM_FIXED_TIME", "444", 1);
    ClockRun fixed = clock_run("boot-d", 130, 300, 10, 0, 0, SERIAL);
    CHECK(get64(fixed.first, 0x90) == get64(d.first, 0x90) + 121 && get64(fixed.last, 0x40) == 444,
          "legacy left the anchor intact and fixed time affects only user time");
    unsetenv("DM_FIXED_TIME");
    setenv("TZ", "UTC", 1); setenv("DM_TIME", "2000-01-01T00:00:00", 1);
    ClockRun custom = clock_run("boot-d", 150, 350, 60, 0, 0, SERIAL);
    CHECK(get64(custom.first, 0x40) == 946684800 && get64(custom.last, 0x40) == 946684800 &&
          get64(custom.last, 0x90) - get64(custom.first, 0x90) == 60, "custom user clock still follows awake time");
    unsetenv("DM_TIME");

    char backup[128];
    snprintf(backup, sizeof backup, "%s/steady-clock.bak", dir);
    if (truncate(path, 8)) abort();
    a = clock_run("boot-e", 4, 100, 0, 0, 0, SERIAL);
    CHECK(!memcmp(a.initial + 8, custom.last + 0x98, 16), "reboot can return the backed-up ceiling before the repair syncs");
    CHECK(same_source(custom.last, a.first, 0x90) && get64(a.first, 0x90) >= get64(custom.last, 0x90),
          "truncated primary recovers the source and reboot floor from the backup");
    if (truncate(backup, 8)) abort();
    b = clock_run("boot-f", 2, 80, 0, 0, 0, SERIAL);
    CHECK(same_source(a.last, b.first, 0x90) && get64(b.first, 0x90) >= get64(a.last, 0x90),
          "truncated backup recovers from the primary");

    if (truncate(path, 8)) abort();
    int held = open(dir, O_RDONLY | O_DIRECTORY);
    if (held < 0 || flock(held, LOCK_EX | LOCK_NB)) abort();
    ClockRun busy = clock_run("boot-f", 2, 80, 150, 0, 0, SERIAL);
    CHECK(!memcmp(busy.first + 0x90, b.first + 0x90, 24), "cold read uses the committed point while the directory is locked");
    CHECK(!same_source(busy.first, busy.last, 0x90) && get64(busy.last, 0x90) == get64(busy.first, 0x90) + 150,
          "past the durable reservation a contended clock keeps ticking under a private source");
    close(held);
    ClockRun interrupted = clock_run("boot-f", 2, 80, 200, 0, 0, INTERRUPT_WRITE);
    CHECK(same_source(b.first, interrupted.first, 0x90) && !same_source(interrupted.first, interrupted.last, 0x90),
          "process death during fsync cannot publish an uncovered point under the shared source");
    check_pending_reservation(&b);
    c = clock_run("boot-g", 1, 70, 0, 0, 0, SERIAL);
    CHECK(!same_source(interrupted.last, c.first, 0x90) && !same_source(busy.last, c.first, 0x90), "reboot cannot reuse an uncheckpointed source");
    f = fopen(path, "r+b");
    if (!f || fputc('!', f) == EOF || fclose(f) || truncate(backup, 8)) abort();
    a = clock_run("boot-h", 8, 60, -4, 0, 0, SERIAL);
    CHECK(!same_source(c.last, a.first, 0x90) && get64(a.first, 0x90) == 8,
          "two damaged records start a new clock at boot time");
    CHECK(get64(a.last, 0x90) == 8, "a lower clock sample preserves the in-process high-water mark");
    char ready[128];
    snprintf(ready, sizeof ready, "%s/steady-clock.ready", dir);
    if (unlink(backup) || unlink(ready)) abort();
    SteadyAnchor v1 = { .boot_id = "older-boot", .steady = 1300, .wall = 700, .through = 1359, .version = 1 };
    v1.checksum = anchor_checksum(&v1);
    f = fopen(path, "wb");
    if (!f || fwrite(&v1, offsetof(SteadyAnchor, source), 1, f) != 1 || fclose(f)) abort();
    b = clock_run("boot-i", 3, 600, 0, 0, 0, SERIAL);
    CHECK(get64(b.first, 0x90) == v1.through && memcmp(b.initial + 8, "dmhost-steady-01", 16) &&
          !memcmp(b.initial + 8, b.first + 0x98, 16), "version 1 keeps its reboot floor and migrates the untracked source ID");
    if (unlink(path) || unlink(backup) || unlink(ready) || rmdir(dir)) abort();
    a = clock_run("boot-i", 30, 600, 10, 0, 0, SERIAL);
    CHECK(get64(a.last, 0x90) == 40 && same_source(a.first, a.last, 0x90), "unavailable storage still counts sleep");
    b = clock_run("boot-j", 1, 500, 0, 0, 0, SERIAL);
    CHECK(!same_source(a.last, b.first, 0x90), "unavailable storage gives a cold process a distinct source");
    unsetenv("NX_STEADY_DIR");
}
// Named zones against this Mac's own C library, over 1902 to 2090, and Android's one file of them
static void check_zone_rules(void) {
    static const char *const zones[] = {"America/New_York", "Europe/London", "Europe/Dublin", "Asia/Tokyo", "Australia/Sydney", "America/Nuuk", "Asia/Kolkata", "America/Sao_Paulo", "Africa/Casablanca", "Pacific/Apia", "Etc/UTC"};
    static tz_rule r, s; char name[0x24]; int bad = 0, n = 0; static uint8_t file[1 << 16];
    setenv("TZ", "Asia/Seoul", 1); tzset();
    for (unsigned z = 0; z < sizeof zones / sizeof *zones; z++) {
        memset(name, 0, sizeof name); strlcpy(name, zones[z], sizeof name); memset(&r, 0xa5, sizeof r);
        CHECK(h_time_LoadRule(&r, name) == RES_OK && r.typecnt > 0, "a named zone loads");
        int64_t end = strcmp(zones[z], "America/Nuuk") ? 3786000000 : 2145916800;   // macOS leaves out Greenland's summer time after 2037 (its rule starts before midnight); Python's zoneinfo has it, as ours
        for (int64_t t = -2145000000; t < end; t += 5000011) {
            CalendarTime c, w; CalendarAdditionalInfo i, j; int64_t back[2] = {0}; int k = 0;
            h_time_ToCalendarTimeRule(&c, &i, &t, &r); h_time_ToPosixTimeRule(&k, back, 2, &c, &r);
            setenv("TZ", zones[z], 1); tzset(); h_time_ToCalendarTime(&w, &j, &t); n++;
            int wrong = memcmp(&c, &w, sizeof c) || memcmp(&i, &j, sizeof i) || !(back[0] == t || (k == 2 && back[1] == t));
            if (wrong && bad++ < 3) printf("%s at %lld: %02d:%02d %s %d, expected %02d:%02d %s %d, back %d\n", zones[z], (long long)t, c.hour, c.minute, i.tzname, i.offset, w.hour, w.minute, j.tzname, j.offset, k);
            setenv("TZ", "Asia/Seoul", 1); tzset();
        }
    }
    printf("time zones: %d times compared\n", n); CHECK(!bad, "every time as the C library's");
    memset(name, 0, sizeof name); h_time_LocName(name); CHECK(!strcmp(name, "Asia/Seoul"), "the device's zone is a location");
    CHECK(h_time_LoadRule(&s, "Nowhere/City\0........................") == RES_TIME_ZONE_NOT_FOUND && !s.typecnt, "an unknown zone is not found");
    int64_t t = 1700000000; CalendarTime a, b; h_time_ToCalendarTimeRule(&a, NULL, &t, &s); h_time_ToCalendarTime(&b, NULL, &t); CHECK(!memcmp(&a, &b, sizeof a), "an empty rule is the device's zone");
    h_time_LoadRule(&r, "America/New_York\0....................");   // 2023: 5 November 01:30 twice, 12 March 02:30 never
    int64_t two[2]; int k; h_time_ToPosixTimeRule(&k, two, 2, &(CalendarTime){2023, 11, 5, 1, 30, 0, 0}, &r); CHECK(k == 2 && two[0] == 1699162200 && two[1] == 1699165800, "a time that comes twice");
    h_time_ToPosixTimeRule(&k, two, 2, &(CalendarTime){2023, 3, 12, 2, 30, 0, 0}, &r); CHECK(k == 1 && two[0] == 1678606200, "a time that never comes");
    // Android's file: the header, two zones in the index, their data
    char path[] = "/tmp/t_time_tz_XXXXXX"; int fd = mkstemp(path); FILE *in = fopen("/usr/share/zoneinfo/Asia/Tokyo", "rb"); size_t len = fread(file, 1, sizeof file, in); fclose(in);
    uint8_t head[24 + 104] = "tzdata2026a"; head[15] = 24; head[19] = 128; strcpy((char *)head + 24, "Africa/Abidjan"); strcpy((char *)head + 76, "Asia/Tokyo"); head[76 + 46] = (uint8_t)(len >> 8); head[76 + 47] = (uint8_t)len;
    CHECK(write(fd, head, sizeof head) == sizeof head && write(fd, file, len) == (ssize_t)len, "written"); close(fd);
    memset(&r, 0, sizeof r); tz_parse(file, len, &r); CHECK(tz_load(path, "Asia/Tokyo", &s) == 1 && !memcmp(&r, &s, sizeof r), "from Android's file, the same rule");
    CHECK(!tz_load(path, "Asia/Seoul", &s) && !tz_load(path, "Africa/Abidjan", &s) && tz_load("/nowhere", "Asia/Tokyo", &s) == -1, "not in it, empty, no file"); unlink(path);
    for (size_t cut = 0; cut < len; cut++) tz_parse(file, cut, &s);   // a file cut short is refused or whole, never read past its end
    unsetenv("TZ"); tzset(); h_time_LocName(name); CHECK(strchr(name, '/') || !strcmp(name, "UTC"), "without TZ, the system's setting");
}
int main(void) {
    check_steady_clock();
    check_zone_rules();
    Result (*snap)(uint8_t *) = hook("_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_");
    Result (*adj_snap)(uint8_t *) = hook("_ZN2nn4time13ClockSnapshot31CreateWithAdjustableSystemClockEPS1_");
    unsigned (*span)(int64_t *, const uint8_t *, const uint8_t *) = hook("_ZN2nn4time20CalculateSpanBetweenEPNS_8TimeSpanERKNS0_13ClockSnapshotES5_");
    int64_t (*udiff)(const uint8_t *, const uint8_t *) = hook("_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_");
    check_utc_libc();
    if (!snap || !adj_snap || !span || !udiff) { printf("time: %d checks, %d failed\n", checks, fails); return 1; }
    uint8_t a[0xd0], b[0xd0], c[0xd0]; int64_t ts = -1;
    // Before the first snapshot: h_time_GetCurrentTime reads DM_FIXED_TIME once and caches it
    setenv("DM_FIXED_TIME", "1700000000", 1);
    setenv("DM_ONLINE", "1", 1);   // read once: the network clock then follows the user clock
    setenv("TZ", "UTC", 1); tzset();
    {   // DM_ONLINE=1: the network clock reads the user clock and is accurate (offline both fail)
        Result (*net)(int64_t *) = hook("_ZN2nn4time26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE");
        unsigned (*acc)(void) = hook("_ZN2nn4time26StandardNetworkSystemClock20IsAccuracySufficientEv");
        int64_t nt = 0;
        CHECK(net && net(&nt) == RES_OK && nt == 1700000000, "online: the network clock is the user clock");
        CHECK(acc && acc() == 1, "online: the network clock is accurate");
    }
    {   // DM_ONLINE=1: the proxy query succeeds with no proxy, the nsd resolution keeps the name (offline both fail)
        Result (*proxy)(void *) = hook("_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE");
        Result (*resex)(void *, const void *) = hook("_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_");
        Result (*res)(void *, const void *) = hook("_ZN2nn3nsd7ResolveEPNS0_4FqdnERKS1_");
        uint8_t ps[0xaa]; memset(ps, 0xaa, sizeof ps);
        CHECK(proxy && proxy(ps) == RES_OK && ps[0] == 0 && ps[0xa9] == 0, "online: no proxy, buffer cleared");
        char in[256] = "receive-lp1.dg.srv.nintendo.net", out[256]; memset(out, 0x7f, sizeof out);
        CHECK(resex && resex(out, in) == RES_OK && !strcmp(out, in) && out[255] == 0, "online: ResolveEx keeps the name");
        CHECK(res && res(out, in) == RES_OK && !strcmp(out, in), "online: Resolve keeps the name");
        CHECK(resex && resex(NULL, in) != RES_OK, "online: ResolveEx without a buffer fails");
    }
    CHECK(snap(a) == RES_OK, "snapshot a");
    CHECK(a[0xcd] == 1, "standard snapshot type is 1");
    // Both entries must stay inside the SDK's 0xd0-byte buffer, including the type near its end.
    uint8_t guarded[0xf0]; memset(guarded, 0xa5, sizeof guarded);
    uint8_t *adjustable = guarded + 0x10;
    CHECK(snap(adjustable) == RES_OK, "standard snapshot in guarded buffer");
    int standard_guards_ok = 1;
    for (int i = 0; i < 0x10; i++) standard_guards_ok &= guarded[i] == 0xa5 && guarded[0xe0 + i] == 0xa5;
    CHECK(standard_guards_ok, "standard snapshot writes only its 0xd0 bytes");
    memset(guarded, 0xa5, sizeof guarded);
    CHECK(adj_snap(adjustable) == RES_OK, "adjustable snapshot");
    int guards_ok = 1;
    for (int i = 0; i < 0x10; i++) guards_ok &= guarded[i] == 0xa5 && guarded[0xe0 + i] == 0xa5;
    CHECK(guards_ok, "adjustable snapshot writes only its 0xd0 bytes");
    CHECK(adjustable[0xcd] == 2, "adjustable snapshot type is 2");
    CHECK(get64(adjustable, 0x40) == 1700000000, "adjustable user time follows the host clock");
    Result (*net)(int64_t *) = hook("_ZN2nn4time26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE");
    int64_t nt = -1;
    CHECK(net && net(&nt) == RES_OK && nt == 1700000000, "the network clock reads the host clock, as the user clock (saves are dated by it)");
    const CalendarTime *cal = (const CalendarTime *)(adjustable + 0x50);
    CHECK(cal->year == 2023 && cal->month == 11 && cal->day == 14 && cal->hour == 22 && cal->minute == 13 && cal->second == 20,
          "adjustable snapshot has the UTC calendar for the fixed time");
    CHECK(!memcmp(adjustable + 0x20, adjustable, 0x20) && get64(adjustable, 0x48) == 1700000000 && !memcmp(adjustable + 0x58, adjustable + 0x50, 8) &&
          !memcmp(adjustable + 0x78, adjustable + 0x60, 0x18), "snapshot network fields are the user clock's (context, time, calendar, its info)");
    int64_t (*net_now)(void) = hook("_ZN2nn4time26StandardNetworkSystemClock3nowEv");
    CHECK(net_now && net_now() == 1700000000, "the network clock's now() reads the host clock, as GetCurrentTime does");
    CHECK(!memcmp(a + 0x98, adjustable + 0x98, 16), "both snapshots use the same steady clock source");
    CHECK(udiff(a, adjustable) == 0, "changing snapshot type does not report a user clock change");
    CHECK(!strcmp((const char *)adjustable + 0xa8, "UTC"), "adjustable snapshot carries the host time zone");
    memcpy(b, a, sizeof b); b[0xcd] = 2;
    CHECK(span(&ts, a, b) == 1 && ts == 0, "changing only the type leaves the elapsed span at zero");
    unsetenv("DM_FIXED_TIME");
    CHECK(span(&ts, a, a) == 1 && ts == 0, "span of a snapshot with itself is 0");
    memcpy(b, a, sizeof b); put64(b, 0x90, get64(a, 0x90) + 90);   // b: 90 s of steady clock later
    CHECK(span(&ts, a, b) == 1 && ts == 90 * 1000000000LL, "span from the steady time points, in nanoseconds");
    CHECK(span(&ts, b, a) == 1 && ts == -90 * 1000000000LL, "span backwards is negative");
    memcpy(c, b, sizeof c); c[0x98] ^= 1; ts = 1234;   // c: another steady clock source, no network time
    put64(a, 0x48, 0); put64(c, 0x48, 0);   // as a snapshot made with no network clock
    CHECK(span(&ts, a, c) == 0 && ts == 1234, "different sources and no network time: false, output untouched");
    put64(a, 0x48, 1000); put64(c, 0x48, 1600);   // with network times the span comes from them
    CHECK(span(&ts, a, c) == 1 && ts == 600 * 1000000000LL, "different sources: span from the network times");
    CHECK(snap(a) == RES_OK && snap(b) == RES_OK && udiff(a, b) == 0, "two host snapshots in a row: the user did not move the clock");
    memcpy(b, a, sizeof b); put64(b, 0x00, get64(a, 0x00) + 3600);   // b: the user clock offset one hour later
    CHECK(udiff(a, b) == 3600 * 1000000000LL, "user clock moved an hour");
    b[0x10] ^= 1; CHECK(udiff(a, b) == 0, "user contexts of different steady sources: 0");
    b[0x10] ^= 1; a[0xcc] = b[0xcc] = 1; CHECK(udiff(a, b) == 0, "automatic correction on in both: 0");
    a[0xcc] = 0; CHECK(udiff(a, b) == 3600 * 1000000000LL, "automatic correction in one only: the difference");
    // The network clock's context and the adjustable clocks (PR #1875): each is the user clock in every reader, its context the snapshot's, within the context's 0x20 bytes
    // (DM_FIXED_TIME is read once, above, so the clocks still read 1700000000)
    static const char *ctx_hooks[] = {
        "_ZN2nn4time26StandardNetworkSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE",
        "_ZN2nn4time25AdjustableUserSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE",
        "_ZN2nn4time28AdjustableNetworkSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE"};
    CHECK(snap(a) == RES_OK, "snapshot for the contexts");
    for (int h = 0; h < 3; h++) {
        Result (*get_ctx)(uint8_t *) = hook(ctx_hooks[h]);
        uint8_t g[0x40]; memset(g, 0xa5, sizeof g);
        int ok = get_ctx && get_ctx(g + 0x10) == RES_OK && !memcmp(g + 0x10, a, 0x20) && !memcmp(g + 0x10, a + 0x20, 0x20);
        for (int i = 0; i < 0x10; i++) ok &= g[i] == 0xa5 && g[0x30 + i] == 0xa5;
        CHECK(ok, ctx_hooks[h]);
    }
    Result (*adj_net)(int64_t *) = hook("_ZN2nn4time28AdjustableNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE");
    nt = -1; CHECK(adj_net && adj_net(&nt) == RES_OK && nt == 1700000000, "the adjustable network clock reads the host clock");
    int64_t (*adj_now)(void) = hook("_ZN2nn4time25AdjustableUserSystemClock3nowEv");
    int64_t (*adj_net_now)(void) = hook("_ZN2nn4time28AdjustableNetworkSystemClock3nowEv");
    CHECK(adj_now && adj_now() == 1700000000 && adj_net_now && adj_net_now() == 1700000000, "the adjustable clocks' now() read the host clock");
    int (*net_ts)(int64_t *) = hook("_ZN2nn4time44GetStandardNetworkSystemClockCurrentTimespecEP8timespec");
    int (*adj_net_ts)(int64_t *) = hook("_ZN2nn4time46GetAdjustableNetworkSystemClockCurrentTimespecEP8timespec");
    int64_t tsp[2] = {-1, -1}, tsq[2] = {-1, -1};
    CHECK(net_ts && net_ts(tsp) == 0 && tsp[0] == 1700000000 && tsp[1] == 0 && adj_net_ts && adj_net_ts(tsq) == 0 && tsq[0] == 1700000000 && tsq[1] == 0,
          "the network clocks' real-time getters read the host clock");
    // The periodic benefit claim skips the SDK's time service session check and hands every argument to its detail:: implementation, whose answer it returns
    uint64_t (*claim)(void *, const uint8_t *, const int64_t *, const int64_t *, const void *) =
        hook("_ZN2nn4time39ClaimPeriodicBenefitWithUserSystemClockEPNS0_27PeriodicBenefitClaimContextERKNS0_13ClockSnapshotERKNS_8TimeSpanES8_PKNS0_25CheckCalendarTimeCallbackE");
    uint8_t ctx[0x100] = {0}; int64_t pen = 1, acc = 2; int cbk = 0;
    CHECK(claim && claim(ctx, a, &pen, &acc, &cbk) == 7, "periodic benefit claim returns the SDK implementation's answer");
    CHECK(claim_args[0] == ctx && claim_args[1] == a && claim_args[2] == &pen && claim_args[3] == &acc && claim_args[4] == &cbk, "periodic benefit claim passes every argument on");
    // Its two service questions: the location the host's snapshots carry, and time points of no clock (a source ID no snapshot has)
    Result (*auto_upd)(uint8_t *) = hook("_ZN2nn4time6detail56GetStandardUserSystemClockAutomaticCorrectionUpdatedTimeEPNS0_20SteadyClockTimePointE");
    Result (*loc_upd)(char *, uint8_t *) = hook("_ZN2nn4time6detail35GetDeviceLocationNameAndUpdatedTimeEPNS0_12LocationNameEPNS0_20SteadyClockTimePointE");
    uint8_t tp[0x18], none[0x18] = {0}; char loc[0x24];
    memset(tp, 0xaa, sizeof tp); CHECK(auto_upd && auto_upd(tp) == RES_OK && !memcmp(tp, none, sizeof tp), "automatic correction updated time: a cleared time point");
    memset(tp, 0xaa, sizeof tp); memset(loc, 0xaa, sizeof loc);
    CHECK(loc_upd && loc_upd(loc, tp) == RES_OK && !memcmp(loc, a + 0xa8, sizeof loc) && !memcmp(tp, none, sizeof tp), "device location: the snapshot's name, a cleared time point");
    CHECK(memcmp(tp + 8, a + 0x90 + 8, 16), "the cleared time point's source ID is not the snapshots' steady clock");
    printf("time: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
