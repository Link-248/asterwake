// Time zone rules: a zone's TZif file (RFC 8536) as the Switch's TimeZoneRule, and conversions with one. The rule's layout and that it is the tz database's own struct are from
// SwitchBrew (PSC services, TimeZoneRule); the conversion is written from the RFC. A rule without types (all zero) names no zone: the caller then uses the device's
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
enum { TZ_TIMES = 1000, TZ_TYPES = 128, TZ_CHARS = 512, TZ_FILE_MAX = 1 << 16 };
typedef struct { int32_t off; uint8_t dst, p[3]; int32_t abbr; uint8_t std, gmt, q[2]; } tz_type;
typedef struct {
    int32_t timecnt, typecnt, charcnt; uint8_t goback, goahead, pad[2];   // goback / goahead stay 0: the times run about 380 years on instead
    int64_t ats[TZ_TIMES]; uint8_t types[TZ_TIMES]; tz_type ttis[TZ_TYPES]; char chars[TZ_CHARS]; int32_t defaulttype; uint8_t unused[0x12c4];
} tz_rule;
_Static_assert(sizeof(tz_rule) == 0x4000 && offsetof(tz_rule, types) == 0x1f50 && offsetof(tz_rule, ttis) == 0x2338 && offsetof(tz_rule, defaulttype) == 0x2d38, "TimeZoneRule");

static uint32_t tz_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int64_t tz_be64(const uint8_t *p) { return (int64_t)((uint64_t)tz_be32(p) << 32 | tz_be32(p + 4)); }

// ---- The footer, a POSIX TZ string (EST5EDT,M3.2.0,M11.1.0): what holds after the file's last change ----
static const char *tz_word(const char *s, char out[8]) {   // a zone's abbreviation: letters, or anything in <>
    int q = *s == '<', n = 0; s += q;
    while (*s && (q ? *s != '>' : (*s | 32) >= 'a' && (*s | 32) <= 'z')) { if (n < 7) out[n++] = *s; s++; }
    out[n] = 0; return s + (q && *s == '>');
}
static const char *tz_hms(const char *s, int32_t *out) {   // [+-]h[:m[:s]] in seconds
    int neg = *s == '-'; s += *s == '-' || *s == '+'; int32_t v = 0;
    for (int unit = 3600; unit; unit /= 60) { char *e; v += (int32_t)strtol(s, &e, 10) * unit; s = e; if (*s != ':') break; s++; }
    *out = neg ? -v : v; return s;
}
static const char *tz_when(const char *s, int m[3], int32_t *at) {   // ,Mmonth.week.day[/time]; the other two forms are in no zone with yearly changes today
    int n = 0; if (sscanf(s, ",M%d.%d.%d%n", &m[0], &m[1], &m[2], &n) != 3 || !n) return NULL;
    s += n; *at = 7200; return *s == '/' ? tz_hms(s + 1, at) : s;
}
static int64_t tz_day(int year, const int m[3]) {   // midnight of the m[1]th weekday m[2] of month m[0] (5: the last), as if in UTC
    struct tm t = {.tm_year = year - 1900, .tm_mon = m[0] - 1, .tm_mday = 1}, next = {.tm_year = year - 1900, .tm_mon = m[0], .tm_mday = 1};
    int64_t first = timegm(&t), end = timegm(&next), d = first + ((m[2] - t.tm_wday + 7) % 7 + 7 * (m[1] - 1)) * 86400ll;
    return d < end ? d : d - 7 * 86400;
}
static int tz_type_of(tz_rule *r, int32_t off, int dst, const char *name) {   // its index, added when the file has none; -1: no room
    for (int i = 0; i < r->typecnt; i++) if (r->ttis[i].off == off && r->ttis[i].dst == dst && !strcmp(r->chars + r->ttis[i].abbr, name)) return i;
    int n = (int)strlen(name) + 1; if (r->typecnt == TZ_TYPES || r->charcnt + n > TZ_CHARS) return -1;
    memcpy(r->chars + r->charcnt, name, (size_t)n); r->ttis[r->typecnt] = (tz_type){.off = off, .dst = (uint8_t)dst, .abbr = r->charcnt}; r->charcnt += n; return r->typecnt++;
}
static void tz_extend(tz_rule *r, const char *s) {
    char name[2][8]; int32_t off[2], at[2]; int m[2][3], type[2];
    s = tz_hms(tz_word(s, name[0]), &off[0]); off[0] = -off[0]; if (!*s) return;   // no summer time: the last change holds
    s = tz_word(s, name[1]); off[1] = off[0] + 3600; if (*s && *s != ',') { s = tz_hms(s, &off[1]); off[1] = -off[1]; }
    if (!(s = tz_when(s, m[1], &at[1])) || !tz_when(s, m[0], &at[0])) return;   // [1]: summer time begins
    for (int k = 0; k < 2; k++) if ((type[k] = tz_type_of(r, off[k], k, name[k])) < 0) return;
    time_t last = r->timecnt ? (time_t)r->ats[r->timecnt - 1] : 0; struct tm t; gmtime_r(&last, &t);
    for (int y = t.tm_year + 1900; ; y++) {
        int64_t w[2]; for (int k = 0; k < 2; k++) w[k] = tz_day(y, m[k]) + at[k] - off[!k];
        for (int i = 0, k = w[1] < w[0]; i < 2; i++, k = !k) {
            if (r->timecnt && w[k] <= r->ats[r->timecnt - 1]) continue;
            if (r->timecnt == TZ_TIMES) return;
            r->ats[r->timecnt] = w[k]; r->types[r->timecnt++] = (uint8_t)type[k];
        }
    }
}
static int tz_parse(const uint8_t *f, size_t n, tz_rule *r) {   // 1: *r is the file's rule
    memset(r, 0, sizeof *r);
    for (int block = 0; block < 2; block++) {   // the first block has 32-bit times and is skipped
        if (n < 44 || memcmp(f, "TZif", 4) || f[4] < '2') return 0;
        uint64_t c[6], w = block ? 8 : 4; for (int i = 0; i < 6; i++) c[i] = tz_be32(f + 20 + 4 * i);   // UT flags, standard flags, leap seconds, times, types, characters
        uint64_t size = 44 + c[3] * (w + 1) + c[4] * 6 + c[5] + c[2] * (w + 4) + c[1] + c[0]; if (size > n) return 0;
        if (block) {
            if (c[3] > TZ_TIMES || !c[4] || c[4] > TZ_TYPES || !c[5] || c[5] >= TZ_CHARS) return 0;
            const uint8_t *t = f + 44, *k = t + 8 * c[3], *y = k + c[3], *s = y + 6 * c[4];
            for (uint64_t i = 0; i < c[3]; i++) { r->ats[i] = tz_be64(t + 8 * i); if (k[i] >= c[4] || (i && r->ats[i] <= r->ats[i - 1])) return 0; r->types[i] = k[i]; }
            for (uint64_t i = 0; i < c[4]; i++) { r->ttis[i] = (tz_type){.off = (int32_t)tz_be32(y + 6 * i), .dst = y[6 * i + 4], .abbr = y[6 * i + 5]}; if (r->ttis[i].abbr >= (int)c[5]) return 0; }
            memcpy(r->chars, s, (size_t)c[5]); r->timecnt = (int32_t)c[3]; r->typecnt = (int32_t)c[4]; r->charcnt = (int32_t)c[5];
            char foot[64]; size_t left = n - (size_t)size, m = 0;
            if (left > 1 && f[size] == '\n') { while (m + 1 < left && m + 1 < sizeof foot && f[size + 1 + m] != '\n') { foot[m] = (char)f[size + 1 + m]; m++; } foot[m] = 0; if (m) tz_extend(r, foot); }
        }
        f += size; n -= (size_t)size;
    }
    return 1;
}
// The file of a zone: a folder of them, or Android's one file (bionic libc/tzcode/bionic.cpp: 24 bytes of header, then 52 for each zone). 1: read, 0: no such zone, -1: no zones here
static int tz_load(const char *base, const char *name, tz_rule *r) {
    char path[512]; size_t len = strlen(name); if (!len || len >= 40 || *name == '/' || strstr(name, "..")) return 0;
    FILE *f = fopen(base, "rb"); if (!f) return -1;
    uint8_t h[24], e[52]; long at = 0; uint32_t size = TZ_FILE_MAX; int found = 0;
    if (fread(h, 1, sizeof h, f) == sizeof h && !memcmp(h, "tzdata", 6)) {
        uint32_t index = tz_be32(h + 12), data = tz_be32(h + 16);
        fseek(f, (long)index, SEEK_SET);
        for (uint64_t o = index; !found && o + 52 <= data && fread(e, 1, 52, f) == 52; o += 52)
            if (!strncmp((const char *)e, name, 40)) { at = (long)data + tz_be32(e + 40); size = tz_be32(e + 44); found = 1; }
    } else {
        fclose(f); snprintf(path, sizeof path, "%s/%s", base, name); f = fopen(path, "rb"); found = f != NULL;
    }
    int ok = 0; uint8_t *b = found && size <= TZ_FILE_MAX ? malloc(size) : NULL;
    if (b) { fseek(f, at, SEEK_SET); size_t n = fread(b, 1, size, f); ok = tz_parse(b, n, r); free(b); }
    if (f) fclose(f);
    return ok;
}

static int tz_usable(const tz_rule *r) { return r->typecnt > 0 && r->typecnt <= TZ_TYPES && r->timecnt >= 0 && r->timecnt <= TZ_TIMES; }   // (it is the game's memory)
static const tz_type *tz_at(const tz_rule *r, int64_t t) {
    int lo = 0, hi = r->timecnt; while (lo < hi) { int mid = (lo + hi) / 2; if (r->ats[mid] <= t) lo = mid + 1; else hi = mid; }
    unsigned k = lo ? r->types[lo - 1] : (unsigned)r->defaulttype; return &r->ttis[k < (unsigned)r->typecnt ? k : 0];
}
static const char *tz_name(const tz_rule *r, const tz_type *y) { return y->abbr >= 0 && y->abbr < TZ_CHARS - 8 ? r->chars + y->abbr : ""; }
// A local time (timegm of its fields) as absolute seconds, earliest first: two when the clocks went back over it. When they skipped it, one, with the offset before the change
static int tz_posix(const tz_rule *r, int64_t local, int64_t out[2]) {
    int n = 0;
    for (int i = 0; i < r->typecnt && n < 2; i++) { int64_t t = local - r->ttis[i].off; if (tz_at(r, t)->off == r->ttis[i].off && !(n && out[0] == t)) out[n++] = t; }
    if (n == 2 && out[0] > out[1]) { int64_t t = out[0]; out[0] = out[1]; out[1] = t; }
    if (!n) out[n++] = local - tz_at(r, local - 86400)->off;
    return n;
}
