// Touch controls for the Android port: the on-screen controller drawn over the
// game's picture, and the pad it produces for the Wii remote emulation.
//
// The art is the player's own (a.png, b.png ...): tools/build-android.ps1
// converts each into a premultiplied RGBA texture in the APK's assets/touch/,
// which this module uploads on the render thread at its first draw.
//
// Threads: the activity thread feeds events (android_touch_event), the host
// loop samples the pad (android_touch_sample), the render thread draws the
// overlay from the present hook (android_touch_draw).
#pragma once

#include "port/input.h"

struct AAssetManager;

enum AndroidTouchAction { TOUCH_DOWN = 0, TOUCH_MOVE = 1, TOUCH_UP = 2, TOUCH_CANCEL = 3 };

// Called once the activity's window is up (activity thread).
void android_touch_init(AAssetManager* assets, int width, int height);
void android_touch_resize(int width, int height);

// One pointer's event, in window pixels. DOWN/UP carry the pointer that
// changed; MOVE is given for every pointer that moved.
void android_touch_event(int action, int pointerId, float x, float y);
void android_touch_release_all(void);

// The pad for this turn (host loop). The left stick is the Nunchuk's, the
// buttons are the remote's, a finger on the picture is the pointer.
PortPadState android_touch_sample(float deltaSeconds);

// A full-screen message instead of the controls (missing game data, and the
// like); empty clears it. Drawn by android_touch_draw on the render thread.
void android_touch_set_message(const char* text);
int android_touch_has_message(void);

// The overlay (render thread, GLES context current): buttons when `controls`,
// the FPS tile when `showFps`, and the message when one is set.
void android_touch_draw(int winW, int winH, int controls, int showFps, int fps);
