#pragma once
// The replay has no presentation surface.
typedef struct ANativeWindow ANativeWindow;
enum { ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE = 1 };
void ANativeWindow_acquire(ANativeWindow *);
void ANativeWindow_release(ANativeWindow *);
int ANativeWindow_getWidth(ANativeWindow *);
int ANativeWindow_getHeight(ANativeWindow *);
