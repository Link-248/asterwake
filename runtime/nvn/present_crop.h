// The part of a window texture that a present shows. Part of hle_nvnwindow.c.
#pragma once
#include "base/log.h"
#include "gpu/nvn_present.h"   // dm_vi_layer_crop
#include <stdint.h>

// The window's own crop (nvnWindowSetCrop), else the vi layer's (vi::SetLayerCrop); on the Switch both become the crop of the buffer queued to the layer. Link's Awakening
// crops only its layer: in handheld mode it draws 1280x720 into its 1920x1080 window textures and crops the layer to that.
// Neither may reach past the texture, where the scalers repeat its last column and row. The launcher's Game resolution gives Donkey Kong Bananza 1280x720 window textures,
// and a crop the game still sets at 1920x1080 would leave its picture in two thirds of the screen: the part inside the texture is shown. A layer crop that does not fit is
// left out as a whole. Both are reported once. at receives the crop that is not the window's own
static const int *present_crop(const int win[4], int tw, int th, int at[4]) {
    if (win[2] > 0 && win[3] > 0) {
        int64_t x0 = win[0] > 0 ? win[0] : 0, y0 = win[1] > 0 ? win[1] : 0, x1 = (int64_t)win[0] + win[2], y1 = (int64_t)win[1] + win[3];
        if (x1 > tw) x1 = tw;
        if (y1 > th) y1 = th;
        if (x1 - x0 == win[2] && y1 - y0 == win[3]) return win;
        static int once; if (!once++) LOG("[RED] window crop %d,%d %dx%d does not fit the window texture %dx%d: the present shows the part inside", win[0], win[1], win[2], win[3], tw, th);
        if (x1 <= x0 || y1 <= y0) { x0 = y0 = 0; x1 = tw; y1 = th; }   // nothing inside: the whole texture
        at[0] = (int)x0; at[1] = (int)y0; at[2] = (int)(x1 - x0); at[3] = (int)(y1 - y0);
        return at;
    }
    if (win[2] || win[3]) return win;   // one side is empty: the present takes the whole texture
    dm_vi_layer_crop(at);
    if (!at[2] || !at[3]) return win;   // no layer crop either: the whole texture
    if (at[0] + at[2] > tw || at[1] + at[3] > th) {
        static int once; if (!once++) LOG("[RED] vi layer crop %d,%d %dx%d does not fit the window texture %dx%d: the present shows the whole texture", at[0], at[1], at[2], at[3], tw, th);
        return win;
    }
    return at;
}
