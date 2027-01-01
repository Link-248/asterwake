// The items of the offline compute pass that are left out for good, one line each: the shader's key, its form (vka_shader.c pass_item), and why. Beside the pass's record as
// <record>.left, which ComputeProgress.java counts. What is skipped and not in it was not needed. No file: a record of a version that did not note the reasons
#ifndef VKA_LEFTOUT_H
#define VKA_LEFTOUT_H
#include "vka_cachefile.h"

#define VKLO_REFUSED 'r'   // uses something this device or the renderer lacks
#define VKLO_CRASHED 'c'   // the driver crashed on it or got stuck in an earlier run
#define VKLO_DRIVER 'd'    // the driver gave no pipeline for it
typedef struct { char path[1100], *text; size_t n; int known, dirty; } vka_leftout;

// fresh: the pass starts at its first item, so nothing noted before counts
static inline void vklo_open(vka_leftout *l, const char *record, int fresh) {
    *l = (vka_leftout){0};
    if (!record || (size_t)snprintf(l->path, sizeof l->path, "%s.left", record) >= sizeof l->path) { l->path[0] = 0; return; }
    if (fresh) { l->known = l->dirty = 1; return; }
    FILE *f = fopen(l->path, "r"); if (!f) return;
    struct stat st; l->known = 1;
    if (!fstat(fileno(f), &st) && st.st_size > 0 && (l->text = malloc((size_t)st.st_size + 1))) { l->n = fread(l->text, 1, (size_t)st.st_size, f); l->text[l->n] = 0; }
    fclose(f);
}
// why 0: it was made, or is not needed
static inline void vklo_note(vka_leftout *l, uint64_t key, int form, int why) {
    char id[40], line[48]; int m = snprintf(id, sizeof id, "%016llx %d ", (unsigned long long)key, form);
    char *at = l->known && l->text ? strstr(l->text, id) : NULL;
    if (!l->known || (at ? at[m] == why : !why)) return;
    if (at) { char *end = strchr(at, '\n'); end = end ? end + 1 : l->text + l->n; memmove(at, end, (size_t)(l->text + l->n - end) + 1); l->n -= (size_t)(end - at); }
    l->dirty = 1;
    if (!why) return;
    m = snprintf(line, sizeof line, "%s%c\n", id, why);
    char *t = realloc(l->text, l->n + (size_t)m + 1); if (!t) return;
    memcpy(t + l->n, line, (size_t)m + 1); l->text = t; l->n += (size_t)m;
}
static inline int vklo_save(vka_leftout *l) {   // before the record that counts them. 0: not written
    if (l->path[0] && l->dirty && !vka_cache_replace(l->path, l->text ? l->text : "", l->n)) return 0;
    l->dirty = 0; return 1;
}
static inline unsigned vklo_count(const vka_leftout *l, int why) {   // 0: of every reason
    unsigned n = 0;
    for (const char *p = l->text, *e; p && (e = strchr(p, '\n')); p = e + 1) n += e > p && (!why || e[-1] == why);
    return n;
}
// For the log: the count of each reason and the first ones by name. "" when nothing is known
static inline const char *vklo_words(const vka_leftout *l, char *b, size_t n) {
    b[0] = 0;
    if (!l->known) return b;
    int at = snprintf(b, n, "%u left out for good: %u need what this device or the renderer lacks (r), %u crashed the driver or stuck in it before (c), %u got no pipeline from the driver (d)",
                      vklo_count(l, 0), vklo_count(l, VKLO_REFUSED), vklo_count(l, VKLO_CRASHED), vklo_count(l, VKLO_DRIVER));
    const char *p = l->text, *e;
    for (int i = 0; i < 24 && p && (e = strchr(p, '\n')) && at > 0 && (size_t)at < n; i++, p = e + 1) at += snprintf(b + at, n - (size_t)at, "%s%.*s", i ? ", " : ": ", (int)(e - p), p);
    return b;
}
static inline void vklo_close(vka_leftout *l) { free(l->text); l->text = NULL; l->n = 0; }
#endif
