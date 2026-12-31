// The timing changes a module gets while it is mapped (loader.c): a generated profile's timing plan (fps_profile_plan.h) or the FPS locker's clock (fpslocker_plan.h), for main alone.
// Both need pages after the module's image
#include "guest/hle.h"
#include "fpslocker_plan.h"
#include "fps_profile_plan.h"
#include <sys/mman.h>

static enum fpslocker_method fpslocker_select(module_t *m, int report) {
    if (!PLAT_ANDROID || m->nro || strcmp(m->name, "main")) return 0;
    const char *on = getenv("DM_FPSLOCKER"), *owned = getenv("DM_FPSLOCKER_OWNED");
    if (!on || strcmp(on, "1") || (owned && !strcmp(owned, "1"))) return 0;
    if (m->native_fps_blocked) {
        if (report) LOG("[RED] FPS locker: Prepare marked timing corrections incomplete for main %s", m->build_id);
        return LOCKER_OFF;
    }
    enum fpslocker_method method = fpslocker_matches(m->build_id, getenv("DM_FPSLOCKER_PLAN"));
    if (!method && report) LOG("[RED] FPS locker: no matching plan for main build %s", m->build_id);
    return method;
}
static int fps_profile_select(const module_t *m) {
    if (!PLAT_ANDROID || m->nro || strcmp(m->name, "main") ||
        strlen(m->build_id) != 32 || !dm_fps_profile_rate()) return 0;
    return strstr(FPW_PROFILE_PLAN(), m->build_id) != NULL;
}

static void fps_profile_install(module_t *m) {
    struct fpw_plan plan;
    int words = fpw_plan_parse(FPW_PROFILE_PLAN(), m->build_id, &plan);
    if (words <= 0 || !dm_fps_profile_prepare(m->build_id, m->data_off, m->size)) {
        LOG("[RED] FPS profile: invalid timing plan for main %s", m->build_id);
        return;
    }
    size_t code = m->size, data = code + FPW_AUX_PAGE;
    int applied = fpw_plan_apply(&plan, m->base, m->size, code, data, m->text_end, 0);
    if (applied <= 0) {
        LOG("[RED] FPS profile: timing plan rejected for main %s (%d). Game timing retained", m->build_id, applied);
        return;
    }
    if (mprotect(m->base + code, FPW_AUX_PAGE, PROT_READ | PROT_EXEC))
        die("%s mprotect FPS profile code", m->name);
    plat_icache_invalidate(m->base, m->text_end);
    plat_icache_invalidate(m->base + code, FPW_AUX_PAGE);
    dm_fps_profile_start(m->base, m->base + data);
    LOG("FPS profile: installed %d timing words for main %s", applied, m->build_id);
}

static void fpslocker_install(module_t *m, enum fpslocker_method method) {
    if (!method) return;
    if (method == LOCKER_RATE_PAIR) {
        // The Hundred Line 1.2.1 starts with 60 in the image. Its startup
        // selects 30 and sets the microsecond period before the first present.
        const unsigned rate = 0xc97ce4, period = 0xc97d18;
        uint64_t data_end = m->patch_off < 0 ? m->file_image_len : (uint64_t)m->patch_off;
        if (rate < m->data_off || period + 4 > data_end || period + 4 > m->size ||
            *(uint32_t *)(m->base + rate) != 60) {
            LOG("[RED] FPS locker: main %s has unexpected rate data; plan skipped", m->build_id);
            return;
        }
        dm_fpslocker_rate_start((uint32_t *)(m->base + rate), (uint32_t *)(m->base + period));
        return;
    }
    uint8_t *page = m->base + m->size;
    unsigned offset;
    size_t len = m->text_end < m->size ? m->text_end : m->size;
    const char *err = fpslocker_patch(m->base, len, (uintptr_t)page, &offset);
    if (err) {
        LOG("[RED] FPS locker: main %s +%#x: %s; plan skipped", m->build_id, offset, err);
        return;
    }
    plat_icache_invalidate(m->base + clock_words[0].offset,
                          clock_words[sizeof clock_words / sizeof clock_words[0] - 1].offset + 4 - clock_words[0].offset);
    const char *interval = getenv("DM_FPSLOCKER_INTERVAL");
    dm_fpslocker_start(page, !interval || !strcmp(interval, "1"));
    LOG("FPS locker: applied measured frame clock for main %s", m->build_id);
}

size_t dm_timing_space(module_t *m, int report) {
    return fps_profile_select(m) ? 2 * FPW_AUX_PAGE : fpslocker_select(m, report) == LOCKER_CLOCK ? 0x4000 : 0;
}
void dm_timing_install(module_t *m) {
    if (fps_profile_select(m)) fps_profile_install(m); else fpslocker_install(m, fpslocker_select(m, 0));
}
