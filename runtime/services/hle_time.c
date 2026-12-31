// nn::time: a real device gets the network-calibrated user clock through the time service; the host reads the system clock directly (single machine, offline).
// Layout follows the public Horizon ABI: PosixTime = int64 seconds; CalendarTime = {s16 year, s8 month/day/hour/minute/second};
// CalendarAdditionalInfo = {u32 day of week, u32 day of year, char time zone name[8], u32 DST, s32 UTC offset in seconds}.
#include "guest/hle.h"
#include "guest/arm32_hooks.h"
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tz_rule.h"
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

typedef struct { int16_t year; int8_t month, day, hour, minute, second; int8_t pad; } CalendarTime;
typedef struct { uint32_t wday, yday; char tzname[8]; uint32_t dst; int32_t offset; } CalendarAdditionalInfo;

// DM_FIXED_TIME=seconds (for deterministic comparison): the user clock always returns this value (and main.c pins the host time zone to UTC)
static int64_t fixed_time(void) {
    static int64_t v = -2;
    if (v == -2) { const char *e = getenv("DM_FIXED_TIME"); v = e ? strtoll(e, 0, 0) : -1;
                   if (v >= 0) LOG("DM_FIXED_TIME=%lld: the user clock returns a fixed value", (long long)v); }
    return v;
}
// DM_TIME=YYYY-MM-DDTHH:MM[:SS] / DM_TIME_OFFSET=<±seconds>: a custom user clock, as Eden's "set the time" does. The clock runs from
// there instead of the host's: DM_TIME anchors it to the host's monotonic clock (it advances as much as the run lasts), DM_TIME_OFFSET
// follows the host clock at that offset. DM_FIXED_TIME= keeps precedence (a replay needs the same calendar time every run).
static void user_clock(int64_t *sec, int64_t *nsec, const struct timespec *wall) {
    static int mode = -2; static int64_t arg, base_ns;   // -1 host clock, 0 offset, 1 fixed start
    if (mode == -2) {
        const char *of = getenv("DM_TIME_OFFSET"), *t = getenv("DM_TIME");
        mode = -1; arg = 0;
        if (of && *of) { mode = 0; arg = (int64_t)strtoll(of, NULL, 0); LOG("DM_TIME_OFFSET=%lld: the user clock runs %+lld s off the host clock", (long long)arg, (long long)arg); }
        else if (t && *t) {
            struct tm tm; memset(&tm, 0, sizeof tm); tm.tm_sec = 0;
            if (sscanf(t, "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) >= 5) {
                tm.tm_year -= 1900; tm.tm_mon -= 1;
                // local wall-clock time, as Eden's "set the time" means it: the fields are read in the host's zone (DM_TZ, else the
                // system's), not in UTC. timegm gives the fields as UTC; the zone's offset at that instant moves them back
                mode = 1; arg = (int64_t)timegm(&tm);
                { struct tm lt; time_t e = (time_t)arg; if (localtime_r(&e, &lt)) arg -= (int64_t)lt.tm_gmtoff; }
                base_ns = (int64_t)plat_clock_ns(CLOCK_MONOTONIC);
                LOGQ(hle, "DM_TIME=%s: the user clock starts there and advances (epoch %lld, local time)", t, (long long)arg);
            } else LOG("[RED] DM_TIME=%s: want YYYY-MM-DDTHH:MM[:SS]", t);
        }
    }
    if (mode == 1) { int64_t ns = (int64_t)plat_clock_ns(CLOCK_MONOTONIC) - base_ns; *sec = arg + ns / 1000000000; *nsec = ns % 1000000000; return; }
    struct timespec ts;
    if (!wall) { clock_gettime(CLOCK_REALTIME, &ts); wall = &ts; }
    *sec = (int64_t)wall->tv_sec + (mode == 0 ? arg : 0); *nsec = wall->tv_nsec;
}
static int64_t user_now(void) { int64_t s, ns; user_clock(&s, &ns, NULL); return s; }
HLE_FORCE("_ZN2nn4time10InitializeEv", "connect to the time service; clocks come from the host system time instead", Result, h_time_Initialize, void) { return RES_OK; }
HLE_FORCE("_ZN2nn4time13IsInitializedEv", "the time service is taken over, always initialized", int, h_time_IsInitialized, void) { return 1; }
static pthread_mutex_t steady_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t local_source[16];
static int steady_initialized;
static int64_t last_second;

#ifdef CLOCK_BOOTTIME
typedef struct {
    char boot_id[40];
    int64_t offset, steady, wall, through;
    uint32_t version, checksum;
    uint8_t source[16];
} SteadyAnchor;
_Static_assert(offsetof(SteadyAnchor, source) == 80 && sizeof(SteadyAnchor) == 96, "steady anchor disk layout");
static uint32_t anchor_checksum(const SteadyAnchor *a) {
    const uint8_t *p = (const uint8_t *)a;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < offsetof(SteadyAnchor, checksum); ++i) hash = (hash ^ p[i]) * 16777619u;
    if (a->version == 2)
        for (size_t i = 0; i < sizeof a->source; ++i) hash = (hash ^ a->source[i]) * 16777619u;
    return hash;
}
static int steady_dir = -1, legacy, writing;
static char boot_id[40];
static SteadyAnchor active = { .through = -1 }, pending;
static int64_t last_attempt = -1, previous_floor = -1;

static int read_anchor(const char *name, SteadyAnchor *a) {
    int fd = openat(steady_dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    int ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
             (st.st_size == sizeof *a || st.st_size == offsetof(SteadyAnchor, source)) &&
             read(fd, a, st.st_size) == st.st_size;   // NOLINT(clang-analyzer-unix.BlockInCriticalSection): under steady_mu by design, so active stays one sample: a fstat-checked anchor of at most sizeof *a from a regular file, at most once a second near the interval's end; the writes run outside the lock (checkpoint_steady)
    close(fd);
    return ok && ((a->version == 2 && st.st_size == sizeof *a) ||
                  (a->version == 1 && st.st_size == offsetof(SteadyAnchor, source))) &&
           a->checksum == anchor_checksum(a) && a->steady >= 0 && a->through >= a->steady &&
           a->through <= INT64_MAX / 2 && a->offset <= a->steady &&
           a->offset >= -(int64_t)(UINT64_MAX / 1000000000ull);
}

static int write_anchor(const char *name, const SteadyAnchor *a, int durable) {
    const char *tmp = "steady-clock.tmp";
    int fd = openat(steady_dir, tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0) return 0;
    int ok = write(fd, a, sizeof *a) == sizeof *a && (!durable || fsync(fd) == 0);
    if (close(fd) != 0) ok = 0;
    return ok && renameat(steady_dir, tmp, steady_dir, name) == 0 && (!durable || fsync(steady_dir) == 0);
}

static void *checkpoint_steady(void *unused) {
    (void)unused;
    // A rename becomes visible before its directory sync finishes. Publish the
    // reservation only after either recovery copy can survive a power loss.
    int ok = write_anchor("steady-clock.bak", &pending, 1) && write_anchor("steady-clock", &pending, 1) &&
             write_anchor("steady-clock.ready", &pending, 0);
    pthread_mutex_lock(&steady_mu);
    if (ok) active = pending;
    flock(steady_dir, LOCK_UN);
    writing = 0;
    pthread_mutex_unlock(&steady_mu);
    return NULL;
}

// Read atomic replacements even when another process owns the writer lock. Only
// the published interval may be used under the shared ID before the worker finishes.
static void refresh_steady(int64_t boot, int64_t wall, int cold) {
    int locked = flock(steady_dir, LOCK_EX | LOCK_NB) == 0;
    SteadyAnchor saved = {0}, ready = {0};
    // Writers replace the backup first. It can have a newer reboot floor than
    // the primary after an interrupted commit.
    const SteadyAnchor *old = NULL;
    if (read_anchor("steady-clock.bak", &saved) || read_anchor("steady-clock", &saved)) old = &saved;
    int published = old && read_anchor("steady-clock.ready", &ready) && ready.version == 2;
    int same_boot = old && !memcmp(old->boot_id, boot_id, sizeof boot_id);
    SteadyAnchor next = { .version = 2, .wall = wall, .offset = active.offset };
    memcpy(next.boot_id, boot_id, sizeof boot_id);
    if (same_boot) {
        next.offset = old->offset;
    } else if (old) {
        __int128 resumed = (__int128)old->steady + wall - old->wall;
        if (!cold && old->version == 2 && !memcmp(active.source, old->source, sizeof old->source))
            resumed = boot + active.offset;
        if (resumed < old->through) resumed = old->through;
        if (resumed <= INT64_MAX / 2) next.offset = (int64_t)resumed - boot;
        else old = NULL;
    }
    if (old && old->version == 2) memcpy(next.source, old->source, sizeof next.source);
    else arc4random_buf(next.source, sizeof next.source);
    next.steady = boot + next.offset;
    // A cold launch records its first point exactly. Subsequent reservations
    // allow up to a minute of reads, including while the next sync is pending.
    next.through = next.steady + (cold ? 0 : 59);
    if (old && next.through < old->through) next.through = old->through;
    // A failed reread cannot invalidate seconds already covered in this process.
    if (old || cold) {
        active = next;
        active.through = -1;
    }
    if (same_boot && published &&
        !memcmp(ready.boot_id, boot_id, sizeof boot_id) && ready.offset == next.offset &&
        !memcmp(ready.source, next.source, sizeof next.source)) {
        active.steady = ready.steady > old->steady ? ready.steady : old->steady;
        active.through = ready.through < old->through ? ready.through : old->through;
    }
    if (!locked) return;
    if (same_boot && next.steady < old->steady) {
        // Another starter can sample just before the writer that won the lock.
        flock(steady_dir, LOCK_UN);
        return;
    }
    // This ID has never been issued. Any copy that could restore it already
    // contains this entire reservation, even if the first write is interrupted.
    if (cold && (!old || old->version == 1)) active.through = next.through;
    // On reboot the old durable ceiling itself is safe to return immediately.
    // The writer owns the new boot mapping until publication or failure.
    previous_floor = !same_boot && published && old && !memcmp(old, &ready, sizeof ready) ? old->through : -1;
    pending = next;
    pending.checksum = anchor_checksum(&pending);
    pthread_t worker;
    if (pthread_create(&worker, NULL, checkpoint_steady, NULL) == 0) {
        writing = 1;
        pthread_detach(worker);
    } else flock(steady_dir, LOCK_UN);
}
#endif

// The source and second are one sample. An unreserved second uses a process-local
// source so another launch cannot resume it from an earlier durable checkpoint.
static void steady_point(uint8_t *out, struct timespec *wall) {
    pthread_mutex_lock(&steady_mu);
    if (!steady_initialized) {
        arc4random_buf(local_source, sizeof local_source);
#ifdef CLOCK_BOOTTIME
        const char *e = getenv("DM_STEADY_LEGACY");
        legacy = e && atoi(e) == 1;
        const char *path = getenv("NX_STEADY_DIR"), *id = getenv("NX_BOOT_ID");
        if (!legacy && path && id && *id && strlcpy(boot_id, id, sizeof boot_id) < sizeof boot_id)
            steady_dir = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#endif
        steady_initialized = 1;
    }
    clockid_t clock = CLOCK_MONOTONIC;
#ifdef CLOCK_BOOTTIME
    if (!legacy) clock = CLOCK_BOOTTIME;
#endif
    int64_t s = (int64_t)(plat_clock_ns(clock) / 1000000000ull);
    if (wall) clock_gettime(CLOCK_REALTIME, wall);
    const uint8_t *source = local_source;
#ifdef CLOCK_BOOTTIME
    if (steady_dir >= 0 && !writing && s != last_attempt && s + active.offset >= active.through - 5) {
        struct timespec ts;
        if (!wall) { clock_gettime(CLOCK_REALTIME, &ts); wall = &ts; }
        refresh_steady(s, wall->tv_sec, last_attempt < 0);
        last_attempt = s;
    }
    s += active.offset;
    if (s >= last_second && s >= active.steady &&
        (s <= active.through || (writing && s == previous_floor))) source = active.source;
#endif
    if (s < last_second) s = last_second;
    last_second = s;
    memcpy(out, &s, 8); memcpy(out + 8, source, 16);
    pthread_mutex_unlock(&steady_mu);
}
HLE_FORCE("_ZN2nn4time19StandardSteadyClock19GetCurrentTimePointEPNS0_20SteadyClockTimePointE", "steady clock in seconds with its source ID", Result, h_time_SteadyNow, uint8_t *out) {
    steady_point(out, NULL); return RES_OK;
}
HLE_FORCE("_ZN2nn4time38GetStandardSteadyClockCurrentTimePointEPNS0_20SteadyClockTimePointE", "steady clock in seconds (the free function form, SDK 20)", Result, h_time_SteadyNowFn, uint8_t *out) { return h_time_SteadyNow(out); }
HLE_FORCE("_ZN2nn4time19StandardSteadyClock3nowEv", "steady clock now(): its seconds", int64_t, h_time_steady_now, void) { uint8_t p[24]; int64_t s; steady_point(p, NULL); memcpy(&s, p, 8); return s; }
HLE_FORCE("_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", "user clock → host time()", Result, h_time_GetCurrentTime, int64_t *out) {
    int64_t ft = fixed_time(); *out = ft >= 0 ? ft : user_now(); return RES_OK;
}
// The adjustable user clock (Animal Crossing: New Horizons 3.0.3, whose days follow it): the SDK keeps it in a MonotonicSystemClock that Adjust sets from the user clock's context, and its
// GetCurrentTime reads the time service's shared memory, which the host never maps (an abort in MonotonicSystemClock::GetCurrentTime, sdk+0x4421cc on that build). On the host the user clock
// is the host's own clock, so it is this one too; Adjust runs natively (it reads the user clock context, a host take-over) and only sets the SDK's copy. Its other readers and the
// adjustable network clock's follow the user clock context below
HLE_FORCE("_ZN2nn4time25AdjustableUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", "adjustable user clock → host time(), as the user clock", Result, h_time_AdjGetCurrentTime, int64_t *out) { return h_time_GetCurrentTime(out); }
// The C library's real-time clock (SDK 17): clock_gettime(CLOCK_REALTIME) calls the source that nntimeStartup selects once time::Initialize succeeds (sdk+0x8e414: 1 = the standard user clock,
// 2 = the adjustable one; 0, the system tick, before that), and std::chrono::system_clock::now() throws on its failure. The SDK's getters ask the time service: Ace Attorney Investigations
// Collection called std::terminate at its first real-time read, right after the first-boot language dialog (main+0x3f3f68; found by armyja, GitHub issue #18). The host user clock, to the nanosecond
static int h_time_timespec(int64_t *ts) {
    int64_t ft = fixed_time();
    if (ft >= 0) { ts[0] = ft; ts[1] = 0; return 0; }
    user_clock(&ts[0], &ts[1], NULL); return 0;
}
HLE_FORCE("_ZN2nn4time41GetStandardUserSystemClockCurrentTimespecEP8timespec", "C library real-time clock from the user clock → host real time", int, h_time_StdTimespec, int64_t *ts) { return h_time_timespec(ts); }
HLE_FORCE("_ZN2nn4time43GetAdjustableUserSystemClockCurrentTimespecEP8timespec", "C library real-time clock from the adjustable user clock → host real time", int, h_time_AdjTimespec, int64_t *ts) { return h_time_timespec(ts); }
// The C library's monotonic clock (SDK 22): musl's clock_gettime dispatches CLOCK_MONOTONIC to the steady clock through an ifunc over this symbol, whose SDK implementation asks the time service's
// shared memory, which the host never maps. Unbound, the call fails and std::chrono::steady_clock::now() throws std::system_error: Well Dweller reached that at its first frame timer read (sdk+0x5f2e58
// → std::terminate). Frame timers use the host's monotonic clock.
static int h_time_mono_timespec(int64_t *ts) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); ts[0] = t.tv_sec; ts[1] = t.tv_nsec; return 0;
}
HLE_FORCE("_ZN2nn4time37GetStandardSteadyClockCurrentTimespecEP8timespec", "C library monotonic clock from the steady clock → host monotonic time", int, h_time_MonoTimespec, int64_t *ts) { return h_time_mono_timespec(ts); }
// User clock context (0x20 bytes: s64 offset + the steady time point it was made at; user time = offset + a steady time point of the same source ID, the snapshot below fills its +0x00 the same way).
// The SDK reads it from the time service's shared memory, which the host never opens: it returns 0x74 and writes nothing. Unity's DateTime.UtcNow (Engage main+0x4ad40c; Ace Attorney Investigations
// 1&2 per PR #14) then never starts its clock and reads 0001-01-01. Unity takes its time from GetCurrentTime plus system ticks and only compares the context to notice the clock being set, so like a
// Switch's it stays the same until the host clock moves against the guest ticks by more than a second (clock set by hand, a sleep mach_absolute_time did not count); with DM_FIXED_TIME it is made once
static void sample_context(uint8_t *out, uint8_t *tp, int64_t *now) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static uint8_t ctx[0x20]; static int64_t drift; static int made;
    pthread_mutex_lock(&mu);
    struct timespec wall;
    steady_point(tp, &wall);
    int64_t ft = fixed_time(), ns;
    if (ft >= 0) *now = ft; else user_clock(now, &ns, &wall);
    int64_t d = *now - (int64_t)(guest_ns() / 1000000000ull);
    if (!made || memcmp(ctx + 16, tp + 8, 16) || (ft < 0 && llabs(d - drift) > 1)) {
        int64_t point; memcpy(&point, tp, 8);
        int64_t off = *now - point; memcpy(ctx, &off, 8); memcpy(ctx + 8, tp, 0x18);
        if (made && d != drift) LOGQ(hle, "time: host clock moved %+lld s against the guest ticks, new user clock context", (long long)(d - drift));
        drift = d; made = 1;
    }
    memcpy(out, ctx, 0x20);
    pthread_mutex_unlock(&mu);
}
HLE_FORCE("_ZN2nn4time23StandardUserSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", "user clock context from the time service; the host's user clock over its steady clock, renewed when the host clock is set",
          Result, h_time_GetContext, uint8_t *out) {
    uint8_t tp[0x18]; int64_t now;
    sample_context(out, tp, &now);
    return RES_OK;
}
HLE_FORCE("_ZN2nn4time23StandardUserSystemClock3nowEv", "user clock → host time()", int64_t, h_time_now, void) {
    int64_t ft = fixed_time(); return ft >= 0 ? ft : user_now(); }
HLE_FORCE("_ZN2nn4time23StandardUserSystemClock9to_time_tERKNSt3__16chrono10time_pointINS0_17SystemClockTraitsENS3_8durationIlNS2_5ratioILl1ELl1EEEEEEE",
          "the SDK implementation pairs with now(), taken over with it", int64_t, h_time_to_time_t, const int64_t *tp) { return *tp; }
// The network clock's now(), as the user clock's: the SDK's never calls GetCurrentTime, it reads the time service once its own initialized flag is set, which the host's Initialize
// take-over never sets, and returns 0 (1970) otherwise (Ocarina of Time's sdk+0x5d8490; its main imports it). Its to_time_t only reads the time point and needs nothing
HLE_FORCE("_ZN2nn4time26StandardNetworkSystemClock3nowEv", "network clock → host time(), as the user clock", int64_t, h_time_net_now, void) { return h_time_now(); }
// The network clock's context, as the user clock's (the snapshot's +0x20 carries the same). The SDK asks the time service, which the host never opens, and gets 0x74;
// AdjustableNetworkSystemClock::Adjust aborts on that (METAL GEAR SOLID: Peace Walker - Master Collection Version 1.3.1, SDK 19, sdk+0x42c514, PR #1875)
HLE_FORCE("_ZN2nn4time26StandardNetworkSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", "network clock context, as the user clock's (the host's clock is network-set)",
          Result, h_time_NetContext, uint8_t *out) { return h_time_GetContext(out); }
// The adjustable clocks (user and network) keep a copy of their standard clock's context in the SDK's detail::MonotonicSystemClock, which Adjust sets and the readers turn into a
// time through the time service's shared memory, which the host never maps: MonotonicSystemClock::IsAdjusted, GetCurrentTime and GetCurrentTimespec abort (diag::detail::AbortImpl)
// when it is not mapped. Every adjustable network reader asks IsAdjusted first; the adjustable user clock's now() reads GetCurrentTime. On the host each adjustable clock is its standard
// clock, which is the host's clock, in every reader. Adjust has nothing to set: no reader looks at the SDK's copy
HLE_FORCE("_ZN2nn4time25AdjustableUserSystemClock3nowEv", "adjustable user clock now() → host time(), as the user clock", int64_t, h_time_adj_now, void) { return h_time_now(); }
HLE_FORCE("_ZN2nn4time25AdjustableUserSystemClock6AdjustEv", "adjustable user clock: always the host clock, nothing to adjust", void, h_time_adj_adjust, void) {}
HLE_FORCE("_ZN2nn4time28AdjustableNetworkSystemClock6AdjustEv", "adjustable network clock: always the host clock, nothing to adjust", void, h_time_adj_net_adjust, void) {}
HLE_FORCE("_ZN2nn4time25AdjustableUserSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", "adjustable user clock context, as the user clock's",
          Result, h_time_AdjContext, uint8_t *out) { return h_time_GetContext(out); }
static Result h_time_NetNow(int64_t *out);   // defined below with the network clock
HLE_FORCE("_ZN2nn4time28AdjustableNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", "adjustable network clock → host time(), as the network clock", Result, h_time_AdjNetNow, int64_t *out) { return h_time_NetNow(out); }
HLE_FORCE("_ZN2nn4time28AdjustableNetworkSystemClock3nowEv", "adjustable network clock now() → host time(), as the network clock", int64_t, h_time_adj_net_now, void) { return h_time_now(); }
HLE_FORCE("_ZN2nn4time28AdjustableNetworkSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", "adjustable network clock context, as the network clock's",
          Result, h_time_AdjNetContext, uint8_t *out) { return h_time_GetContext(out); }
// The C library's real-time getters over the network clocks (SDK 17): the standard one reads the time service's shared memory (0x74 without it), the adjustable one its MonotonicSystemClock
HLE_FORCE("_ZN2nn4time44GetStandardNetworkSystemClockCurrentTimespecEP8timespec", "real time from the network clock → host real time, as the user clock", int, h_time_NetTimespec, int64_t *ts) { return h_time_timespec(ts); }
HLE_FORCE("_ZN2nn4time46GetAdjustableNetworkSystemClockCurrentTimespecEP8timespec", "real time from the adjustable network clock → host real time, as the user clock", int, h_time_AdjNetTimespec, int64_t *ts) { return h_time_timespec(ts); }
// The device's zone as a Switch names it, a location (America/New_York): $TZ, else the system's setting, else the C library's abbreviation (EST), which names no location
static void dm_zone_name(char out[0x24]) {
    char s[256] = ""; const char *z = getenv("TZ"), *p; memset(out, 0, 0x24);
    if (z && *z) strlcpy(s, z + (*z == ':'), sizeof s);
#ifdef __ANDROID__
    else __system_property_get("persist.sys.timezone", s);
#else
    else { ssize_t n = readlink("/etc/localtime", s, sizeof s - 1); s[n > 0 ? n : 0] = 0; }
#endif
    if ((p = strstr(s, "zoneinfo/"))) memmove(s, p + 9, strlen(p + 9) + 1);
    if (!*s || strlen(s) >= 0x24) { tzset(); strlcpy(s, tzname[0] && *tzname[0] ? tzname[0] : "UTC", 0x24); }
    memcpy(out, s, strlen(s));
}
HLE_FORCE("_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE",
          "time zone rules of the time service; uses the host localtime_r instead", Result, h_time_ToCalendarTime, CalendarTime *ct, CalendarAdditionalInfo *ai, const int64_t *pt) {
    time_t t = *pt; struct tm tm; localtime_r(&t, &tm);
    static int once; if (!once++) LOGQ(hle, "ToCalendarTime: first conversion %lld → %04d-%02d-%02d %02d:%02d (time zone %s, offset %ld s)", (long long)t, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_zone ? tm.tm_zone : "?", (long)tm.tm_gmtoff);
    if (ct) *ct = (CalendarTime){(int16_t)(tm.tm_year + 1900), (int8_t)(tm.tm_mon + 1), (int8_t)tm.tm_mday, (int8_t)tm.tm_hour, (int8_t)tm.tm_min, (int8_t)tm.tm_sec, 0};
    if (ai) { memset(ai, 0, sizeof *ai); ai->wday = tm.tm_wday; ai->yday = tm.tm_yday; strlcpy(ai->tzname, tm.tm_zone ? tm.tm_zone : "UTC", sizeof ai->tzname);
              ai->dst = tm.tm_isdst > 0; ai->offset = (int32_t)tm.tm_gmtoff; }
    return RES_OK;
}
HLE_FORCE("_ZN2nn4time21GetDeviceLocationNameEPNS0_12LocationNameE", "device time zone name → the host's zone", Result, h_time_LocName, char *out) { dm_zone_name(out); return RES_OK; }
// Explicit time zone rules (Monster Hunter Rise, SDK 11): the named zone's own (tz_rule.h), from the phone's zone files. Without those files, or for a name of the device's own zone they
// do not have, the rule is left empty and conversions with it use the device's zone. Another unknown name is not found (2116-0989, SwitchBrew)
#define RES_TIME_ZONE_NOT_FOUND 0x7ba74u
HLE_FORCE("_ZN2nn4time16LoadTimeZoneRuleEPNS0_12TimeZoneRuleERKNS0_12LocationNameE", "time zone rule: the named zone's, from the phone's zone files", Result, h_time_LoadRule, void *rule, const char *location) {
    static const char *const k_zones[] = {"/apex/com.android.tzdata/etc/tz/tzdata", "/system/usr/share/zoneinfo/tzdata", "/usr/share/zoneinfo"};
    char name[0x25] = "", own[0x24]; memcpy(name, location, 0x24); dm_zone_name(own);
    int got = -1; for (int i = 0; i < 3 && got < 0; i++) got = tz_load(k_zones[i], name, rule);
    if (got == 1) { LOGQ(hle, "time::LoadTimeZoneRule %s", name); return RES_OK; }
    memset(rule, 0, sizeof(tz_rule));
    if (!got && strcmp(name, own)) { LOG("[RED] time::LoadTimeZoneRule: no zone named \"%s\"", name); return RES_TIME_ZONE_NOT_FOUND; }
    LOG("time::LoadTimeZoneRule %s: %s, the device's zone is used", name, got ? "no zone files" : "not in the zone files"); return RES_OK;
}
HLE_FORCE("_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeERKNS0_12TimeZoneRuleE", "conversion with an explicit time zone rule",
          Result, h_time_ToCalendarTimeRule, CalendarTime *ct, CalendarAdditionalInfo *ai, const int64_t *pt, const void *rule) {
    const tz_rule *r = rule; if (!tz_usable(r)) return h_time_ToCalendarTime(ct, ai, pt);
    const tz_type *y = tz_at(r, *pt); time_t t = (time_t)(*pt + y->off); struct tm tm = {0}; gmtime_r(&t, &tm);
    if (ct) *ct = (CalendarTime){(int16_t)(tm.tm_year + 1900), (int8_t)(tm.tm_mon + 1), (int8_t)tm.tm_mday, (int8_t)tm.tm_hour, (int8_t)tm.tm_min, (int8_t)tm.tm_sec, 0};
    if (ai) { memset(ai, 0, sizeof *ai); ai->wday = (uint32_t)tm.tm_wday; ai->yday = (uint32_t)tm.tm_yday; strlcpy(ai->tzname, tz_name(r, y), sizeof ai->tzname); ai->dst = y->dst != 0; ai->offset = y->off; }
    return RES_OK;
}
// The network clock: unavailable offline; with DM_ONLINE=1 it reads the user clock (DM_TIME moves both, so a game that prefers the network date sees one date) and is accurate
HLE_FORCE("_ZN2nn4time26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", "network clock (offline, unavailable; the user clock with DM_ONLINE=1)", Result, h_time_NetNow, int64_t *out) {
    NET_TRACE("time::StandardNetworkSystemClock::GetCurrentTime -> %s", dm_online() ? "user clock" : "fail");
    if (!dm_online()) return RES_FAIL;
    int64_t ft = fixed_time(); *out = ft >= 0 ? ft : user_now(); return RES_OK;
}
HLE_FORCE("_ZN2nn4time26StandardNetworkSystemClock20IsAccuracySufficientEv", "network clock accuracy (time service): offline, never sufficient (always with DM_ONLINE=1)", unsigned, h_time_NetAccurate, void) { NET_TRACE("time::StandardNetworkSystemClock::IsAccuracySufficient -> %d", dm_online()); return dm_online(); }
// Clock snapshot (Tears of the Kingdom: CreateWithStandardSystemClock asks the time service, which the host never opens → abort in sm::Initialize). 0xD0 bytes, laid out
// as Ryujinx lays out the service's ClockSnapshot and as this SDK's constructor clears it (its last store is the byte at +0xcd): +0x00 user clock context {offset,
// steady time point}, +0x20 network clock context, +0x40 user time, +0x48 network time, +0x50 / +0x58 user / network calendar, +0x60 / +0x78 their additional info,
// +0x90 steady time point, +0xa8 location name (0x24), +0xcc automatic correction, +0xcd type. A steady time point is {int64 seconds, 16-byte source ID} (h_time_SteadyNow).
// The network fields are the user clock's, as the network clock is (h_time_NetNow): a Switch fills them whenever its network clock reads. Two host snapshots share their steady clock's
// source ID, so CalculateSpanBetween (below) takes their steady time points; one made on a Switch (a save brought over) has another, and the span comes from the network times
HLE_FORCE("_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_", "snapshot from the time service; the host fills it on the spot (network clock = user clock)", Result, h_time_Snapshot, uint8_t *s) {
    memset(s, 0, 0xd0);
    uint8_t tp[0x18]; int64_t now;
    sample_context(s, tp, &now);
    memcpy(s + 0x40, &now, 8);
    h_time_ToCalendarTime((CalendarTime *)(s + 0x50), (CalendarAdditionalInfo *)(s + 0x60), &now);
    memcpy(s + 0x20, s, 0x20); memcpy(s + 0x48, &now, 8); memcpy(s + 0x58, s + 0x50, 8); memcpy(s + 0x78, s + 0x60, 0x18);   // the network clock's context, time, calendar and its info
    memcpy(s + 0x90, tp, 0x18);
    dm_zone_name((char *)s + 0xa8);
    s[0xcd] = 1;   // The SDK passes type 1 for standard snapshots, 2 for adjustable snapshots; 0 is uninitialized.
    return RES_OK;
}
// The adjustable user clock already reads host time, so both snapshots share the fill path.
// Its SDK entry otherwise dereferences the time-service session, which the host never opens.
HLE_FORCE("_ZN2nn4time13ClockSnapshot31CreateWithAdjustableSystemClockEPS1_", "adjustable clock snapshot from host time; the host has no time service session", Result, h_time_AdjSnapshot, uint8_t *s) {
    h_time_Snapshot(s);
    s[0xcd] = 2;
    return RES_OK;
}
// Arithmetic on two snapshots: the SDK hands both to the time service (a call through its session, AbortImpl when there is none: STEINS;GATE RE:BOOT's and Tears of the Kingdom's SDK;
// Tears of the Kingdom imports both); the host computes what the service does (as Ryujinx's time service). TimeSpan is nanoseconds. CalculateSpanBetween returns bool, not a Result:
// true when the span was stored (SDK 12 to 20 end it with `cset w0, eq` on the service's result, Metroid Dread's sdk+0x3ab540, Tears of the Kingdom's sdk+0x440f60); a Result 0 read as false
// (Super Smash Bros. Ultimate's Spirit Board refilled at every visit, found by MacNativeGames)
static int64_t snap64(const uint8_t *s, int off) { int64_t v; memcpy(&v, s + off, 8); return v; }
static int same_source(const uint8_t *a, const uint8_t *b, int tp) { return !memcmp(a + tp + 8, b + tp + 8, 16); }   // the source IDs of the steady time points at +tp
HLE_FORCE("_ZN2nn4time20CalculateSpanBetweenEPNS_8TimeSpanERKNS0_13ClockSnapshotES5_", "span between two snapshots (time service): their steady time points, else their network times",
          unsigned, h_time_SpanBetween, int64_t *out, const uint8_t *a, const uint8_t *b) {
    int64_t s;
    if (same_source(a, b, 0x90)) s = snap64(b, 0x90) - snap64(a, 0x90);
    else if (snap64(a, 0x48) && snap64(b, 0x48)) s = snap64(b, 0x48) - snap64(a, 0x48);
    else return 0;   // no common clock: the service answers "not found", *out untouched (as the SDK leaves it)
    *out = s * 1000000000; return 1;
}
// How far the user moved the user clock between two snapshots (asked at Pokémon: Let's Go's first save, PR #36): the change of the user clock offset, 0 when the two contexts' steady
// sources differ or both snapshots have automatic correction on. The snapshots carry h_time_GetContext's context, renewed when the host clock is set, so that shows up here
HLE_FORCE("_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_", "user clock change between two snapshots (time service): from their user clock offsets",
          int64_t, h_time_UserDiff, const uint8_t *a, const uint8_t *b) {
    if (!same_source(a, b, 0x08) || (a[0xcc] && b[0xcc])) return 0;
    return (snap64(b, 0x00) - snap64(a, 0x00)) * 1000000000;
}
// A periodic benefit (Tetris 99 2.5.0's daily reward, asked right after its first save at the title): the public entry aborts unless g_pStaticService, the time service session that
// Initialize opens, is set (OnAssertionFailure from sdk+0x375b84 on its SDK 6.4 sdk), and the host's Initialize take-over opens none. Past that check it only tail-calls detail:: with the
// same arguments (SDK 6.5 and 20.5). detail:: compares the snapshots' fields (CalculateSpanBetween and the user clock difference above) and asks the service two things, both taken over below:
// when the context's snapshot and this one differ in automatic correction, when automatic correction was last switched; when they differ in location name, the device's location and when it was set
HLE_FORCE("_ZN2nn4time39ClaimPeriodicBenefitWithUserSystemClockEPNS0_27PeriodicBenefitClaimContextERKNS0_13ClockSnapshotERKNS_8TimeSpanES8_PKNS0_25CheckCalendarTimeCallbackE",
          "periodic benefit claim (time service session check); the SDK's detail implementation compares the snapshots", uint64_t, h_time_ClaimBenefit,
          void *ctx, const uint8_t *snap, const int64_t *max_penalty, const int64_t *acceptable, const void *callback) {
    typedef uint64_t (*claim_fn)(void *, const uint8_t *, const int64_t *, const int64_t *, const void *); static claim_fn impl;
    if (!impl && !(impl = guest_sym("_ZN2nn4time6detail39ClaimPeriodicBenefitWithUserSystemClockEPNS0_27PeriodicBenefitClaimContextERKNS0_13ClockSnapshotERKNS_8TimeSpanES9_PKNS0_25CheckCalendarTimeCallbackE")))
        die("time: the sdk has ClaimPeriodicBenefitWithUserSystemClock but not its detail:: implementation");
    uint64_t r = !g_is_arm32 ? impl(ctx, snap, max_penalty, acceptable, callback)
        : arm32_call6(arm32_addr((void *)impl), arm32_out(GUEST_P(ctx)), arm32_out(GUEST_P(snap)), arm32_out(GUEST_P(max_penalty)), arm32_out(GUEST_P(acceptable)), arm32_out(GUEST_P(callback)), 0);
    LOGQ(hle, "time: periodic benefit claim → %u", (unsigned)r);
    return r;
}
// The two service questions of the claim above (each through g_pStaticService in the SDK, which the host never sets). A saved claim context from a Switch (a location such as Asia/Tokyo where the
// host's is its zone abbreviation, automatic correction on) or a Mac whose time zone changed reaches them. The host knows neither moment, so the time point comes back cleared: its source ID matches
// no snapshot's, and the claim then uses only the snapshots (it takes the time point only when its source ID is the current snapshot's steady clock's, SDK 6.5's detail:: +0x2e8 and +0x3b0)
HLE_FORCE("_ZN2nn4time6detail56GetStandardUserSystemClockAutomaticCorrectionUpdatedTimeEPNS0_20SteadyClockTimePointE",
          "when automatic correction was last switched (time service); not known on the host: a time point of no clock", Result, h_time_AutoCorrUpdated, uint8_t *tp) {
    memset(tp, 0, 0x18); return RES_OK;
}
HLE_FORCE("_ZN2nn4time6detail35GetDeviceLocationNameAndUpdatedTimeEPNS0_12LocationNameEPNS0_20SteadyClockTimePointE",
          "device location and when it was set (time service): the host's zone, as in its snapshots, and a time point of no clock", Result, h_time_LocUpdated, char *name, uint8_t *tp) {
    dm_zone_name(name);
    memset(tp, 0, 0x18); return RES_OK;
}
// The reverse: local calendar → absolute seconds (13 Sentinels). Around a daylight-saving switch one local time maps to 0 or 2 absolute seconds; the host's mktime gives one
HLE_FORCE("_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeE",
          "time zone rules of the time service; uses the host mktime instead", Result, h_time_ToPosixTime, int *count, int64_t *out, int n, const CalendarTime *ct) {
    struct tm tm = {.tm_year = ct->year - 1900, .tm_mon = ct->month - 1, .tm_mday = ct->day, .tm_hour = ct->hour, .tm_min = ct->minute, .tm_sec = ct->second, .tm_isdst = -1};
    time_t t = mktime(&tm);
    if (count) *count = n > 0;
    if (n > 0 && out) out[0] = (int64_t)t;
    return RES_OK;
}
// With an explicit time zone rule (Pokémon Legends: Z-A, SDK 19)
HLE_FORCE("_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeERKNS0_12TimeZoneRuleE", "conversion with an explicit time zone rule",
          Result, h_time_ToPosixTimeRule, int *count, int64_t *out, int n, const CalendarTime *ct, const void *rule) {
    if (!tz_usable(rule)) return h_time_ToPosixTime(count, out, n, ct);
    struct tm tm = {.tm_year = ct->year - 1900, .tm_mon = ct->month - 1, .tm_mday = ct->day, .tm_hour = ct->hour, .tm_min = ct->minute, .tm_sec = ct->second};
    int64_t two[2]; int k = tz_posix(rule, (int64_t)timegm(&tm), two); if (k > n) k = n > 0 ? n : 0;
    for (int i = 0; i < k && out; i++) out[i] = two[i];   // NOLINT(clang-analyzer-security.ArrayBound): tz_posix returns at most 2
    if (count) *count = k;
    return RES_OK;
}
// UTC calendar → absolute seconds (Super Mario Odyssey); no time zone involved, the host's timegm
HLE_FORCE("_ZN2nn4time18ToPosixTimeFromUtcERKNS0_12CalendarTimeE", "UTC calendar → absolute seconds; host timegm", int64_t, h_time_ToPosixUtc, const CalendarTime *ct) {
    struct tm tm = {.tm_year = ct->year - 1900, .tm_mon = ct->month - 1, .tm_mday = ct->day, .tm_hour = ct->hour, .tm_min = ct->minute, .tm_sec = ct->second};
    return (int64_t)timegm(&tm);
}
// The C library's localtime / localtime_r / mktime are not taken over: on a Switch they are UTC. The SDK's musl time zone helper (__secs_to_zone) is a fixed stub, offset 0, no DST, name "UTC",
// in every sdk checked from SDK 3.5.0 to 22.2.10, so its mktime(gmtime_r(t)) == t. Local time on a Switch comes only from nn::time (ToCalendarTime / ToPosixTime above, in the host's zone).
// The host once forced them onto its own local-time functions: Hades II then read its save times' UTC struct tm as local time and showed them shifted by the host's offset (issue #2784)
