// The bridge to the Android host: the activity's window, and the fallback
// message screen drawn before (or instead of) the game.
#pragma once

#include <stdint.h>

struct ANativeWindow;
struct android_app;

// The activity thread hands the window over (null when it goes away); the
// render thread recreates its EGL surface from it.
extern "C" void vgx_android_set_window(ANativeWindow* window);

// Runs a still screen with `pump` (the host's event loop; returns 0 to quit)
// until the window goes away or the loop asks to. Used when the game data is
// missing: `android_touch_set_message` must have been called first.
extern "C" void vgx_android_message_loop(struct android_app* app, int (*pump)(void* user, int timeoutMs), void* user);
