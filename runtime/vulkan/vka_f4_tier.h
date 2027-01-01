#pragma once

static int f4_ready(int small) {
    if (!f4_init()) return 0;
    // Output size can change while another command buffer is using the old tier.
    // Create each graph on demand, and invalidate its history whenever we return.
    small = small && g_f4.has_small;
    if (g_f4.tier[small]) {
        if (g_f4.lite != g_f4.tier[small]) {
            g_f4.lite = g_f4.tier[small];
            wl_fsr412_lite_reset(g_f4.lite);
        }
        if (wl_fsr412_lite_is_gpu_ready(g_f4.lite)) return 1;
        f4_msg("GPU pipeline unavailable");
        return 0;
    }
    char pw[32]; if (vka_env_str("DM_VK_FSR4_POWER", pw, sizeof pw) <= 0) snprintf(pw, sizeof pw, "turbo");
    int async = small && g_f4.d.has_ext_ahb && VKA_ENV("DM_VK_FSR4_ASYNC", 1);
    g_f4.lite = g_f4.tier[small] = wl_fsr412_lite_create(&g_f4.d, g_f4.dir, pw, small, async);
    VLOG("FSR4 path | target %u, shared capable %d, async requested %d", small ? 720u : 1080u, g_f4.d.has_ext_ahb, async);
    if (!g_f4.lite || !wl_fsr412_lite_is_gpu_ready(g_f4.lite)) { VRED("NDSR FSR 4.1 Lite: not available (%s): SGSR 1 instead", g_f4.lite ? wl_fsr412_lite_fail_reason(g_f4.lite) : "no context");
        f4_msg("unavailable (%s), SGSR 1", g_f4.lite ? wl_fsr412_lite_fail_reason(g_f4.lite) : "no context"); return 0; }
    VLOG("NDSR FSR 4.1 Lite: pipeline ready from %s (power %s); NPU %s", g_f4.dir, pw, g_f4.inactive ? g_f4.inactive : "requested (the GPU runs it until its graph is compiled)");
    return 1;
}
