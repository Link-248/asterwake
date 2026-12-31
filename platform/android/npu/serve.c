// SPDX-License-Identifier: GPL-3.0-or-later
#include "channel.h"
#include <stdio.h>
#include <android/log.h>

static void serve(int fd, const char *root) {
    Request r;
    if (!transfer(fd, &r, sizeof r, false) || r.op > FRAME || r.mode >= MODE_COUNT || r.arg > 1) return;
    wl_fsr4_qnn *lite = NULL;
    vka_fsr4_qnn_fg *fg = NULL;
    F4Layout layout = f4_layout(r.op == SMALL);
    AHardwareBuffer *buffer;
    if (r.op == FRAME) {
        fg = vka_fsr4_qnn_fg_init(root, modes[r.mode]);
        buffer = vka_fsr4_qnn_fg_ahb(fg);
    } else {
        char pack[96], cache[96];
        const char *prefix = r.op == SMALL ? "720_" : "";
        const char *name = r.arg ? "fsr412_lite_zc_i8" : "fsr412_lite_zc_s8";
        snprintf(pack, sizeof pack, "fsr412_lite/%s%s.wpack", prefix, name);
        snprintf(cache, sizeof cache, "%s%s_cache.bin", prefix, name);
        uint64_t in[2] = {0, layout.stride}, out[2] = {layout.output, layout.stride + layout.output};
        lite = wl_fsr4_qnn_init_wpack_layout(root, pack, cache, name, modes[r.mode],
                                               2u * layout.stride, in, out);
        buffer = lite ? wl_fsr4_qnn_ahb(lite) : NULL;
    }
    // Send the handle alone so its ancillary data always belongs to recvmsg.
    if (!buffer || AHardwareBuffer_sendHandleToUnixSocket(buffer, fd)) goto done;
    unsigned completed = 0;
    while (transfer(fd, &r, sizeof r, false)) {
        double ms = 0;
        int ok;
        if (r.op == POWER && lite && r.mode < MODE_COUNT) {
            wl_fsr4_qnn_set_power_mode(lite, modes[r.mode]);
            ok = 1;
        } else if (r.op == EXEC && r.arg <= 1) {
            uint64_t offset = r.arg * layout.stride;
            ok = fg ? vka_fsr4_qnn_fg_exec(fg, r.arg, &ms) :
                wl_fsr4_qnn_exec_offsets_zc(lite, r.arg, offset, layout.plane,
                                            offset + layout.output, layout.plane, 1, &ms);
            if (ok && ++completed == 1)
                __android_log_print(ANDROID_LOG_INFO, "Support", "First %s inference complete, %.2f ms",
                                    fg ? "interpolation" : "upscale", ms);
        } else break;
        Reply result = {ok != 0, (uint32_t)(ms * 1000.0 + 0.5)};
        if (!transfer(fd, &result, sizeof result, true)) break;
    }
done:
    if (lite) wl_fsr4_qnn_free(lite);
    if (fg) vka_fsr4_qnn_fg_free(fg);
}

JNIEXPORT void JNICALL Java_dev_asterwake_support_Engine_serve(JNIEnv *env, jclass type,
                                                               jint fd, jstring path) {
    const char *root = (*env)->GetStringUTFChars(env, path, NULL);
    if (root) {
        serve(fd, root);
        (*env)->ReleaseStringUTFChars(env, path, root);
    }
}
