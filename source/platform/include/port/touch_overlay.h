// Look, placement and geometry of the Android touch overlay (the on-screen
// controller).
//
// The Options screen (port/options_menu.cpp) edits these values and saves them
// in options.ini; the Android touch module (android/src/android_touch.cpp)
// reads them from both the activity thread (hit tests) and the render thread
// (drawing), so they live in one small store with atomic access. The layout
// below is shared by the Android overlay and the Options screen's live preview.
//
// All values are percentages:
//   opacity      10..100  alpha of the button art
//   scale        50..150  overall size of the controls
//   offsetX/Y   -25..25   shift of every control, in percent of the window's
//                         short side
//   joySize      60..150  size of the movement stick and its knob
//   dpadSize     60..150  size of the D-pad
//   buttonSize   60..150  size of A, B, C, Z and Spin
//   startSize    60..150  size of Start
//   buttonGap    60..150  spacing between the face buttons
//   stickTravel  25..100  how far the stick knob travels, % of the stick radius
//   leftOffX/Y  -25..25   extra shift of the left block (stick + D-pad)
//   rightOffX/Y -25..25   extra shift of the right block (face buttons + Start)
//   joy/dpad/a/b/c/z/spin/start OffX/Y  -2000..2000  individual drag
//                         offsets for each control, in tenths of a percent of
//                         the window's short side (1000 = 100 %, 0.72 px steps
//                         on a 720-pixel-tall phone)
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PORT_TOUCH_OPACITY_MIN = 10,
    PORT_TOUCH_OPACITY_MAX = 100,
    PORT_TOUCH_OPACITY_DEFAULT = 100,
    PORT_TOUCH_OPACITY_STEP = 5,
    PORT_TOUCH_SCALE_MIN = 50,
    PORT_TOUCH_SCALE_MAX = 150,
    PORT_TOUCH_SCALE_DEFAULT = 100,
    PORT_TOUCH_SCALE_STEP = 5,
    PORT_TOUCH_POS_MIN = -25,
    PORT_TOUCH_POS_MAX = 25,
    PORT_TOUCH_POS_DEFAULT = 0,
    PORT_TOUCH_POS_STEP = 5,
    PORT_TOUCH_SIZE_MIN = 60,
    PORT_TOUCH_SIZE_MAX = 150,
    PORT_TOUCH_SIZE_DEFAULT = 100,
    PORT_TOUCH_SIZE_STEP = 5,
    PORT_TOUCH_GAP_MIN = 60,
    PORT_TOUCH_GAP_MAX = 150,
    PORT_TOUCH_GAP_DEFAULT = 100,
    PORT_TOUCH_GAP_STEP = 5,
    PORT_TOUCH_TRAVEL_MIN = 25,
    PORT_TOUCH_TRAVEL_MAX = 100,
    PORT_TOUCH_TRAVEL_DEFAULT = 55,
    PORT_TOUCH_TRAVEL_STEP = 5,
    PORT_TOUCH_PART_MIN = -2000,
    PORT_TOUCH_PART_MAX = 2000,
    PORT_TOUCH_PART_DEFAULT = 0
};

typedef struct PortTouchOverlay {
    int opacity;
    int scale;
    int posX;
    int posY;
    int joySize;
    int dpadSize;
    int buttonSize;
    int startSize;
    int buttonGap;
    int stickTravel;
    int leftOffX;
    int leftOffY;
    int rightOffX;
    int rightOffY;
    int joyOffX, joyOffY;
    int dpadOffX, dpadOffY;
    int aOffX, aOffY;
    int bOffX, bOffY;
    int cOffX, cOffY;
    int zOffX, zOffY;
    int spinOffX, spinOffY;
    int startOffX, startOffY;
} PortTouchOverlay;

typedef struct PortTouchCircle {
    float x, y, r;
} PortTouchCircle;

typedef struct PortTouchLayout {
    float w, h;
    PortTouchCircle joy;    // movement stick base; the knob starts at its centre
    PortTouchCircle stick;  // knob radius (x/y follow the stick input)
    float travel;           // how far the knob travels at full stick
    PortTouchCircle dpad;
    PortTouchCircle a, b, c, z, spin, start;
} PortTouchLayout;

// The stock settings.
void port_touch_overlay_defaults(PortTouchOverlay* out);

// Store/read the current settings; port_touch_overlay_set clamps every field
// to its range.
void port_touch_overlay_get(PortTouchOverlay* out);
void port_touch_overlay_set(const PortTouchOverlay* in);

// Set while a control is being dragged in the full-screen editor; the Options
// screen uses it to save once the drag ends instead of on every touch move.
void port_touch_overlay_set_dragging(int dragging);
int port_touch_overlay_dragging(void);

// Lays out the controls for a w x h window. `in` may be NULL to use the store.
// Growing the controls keeps them near their corners, the offsets then move
// them, and every circle is clamped to the screen so no control can be lost
// off-screen.
void port_touch_overlay_layout(float w, float h, const PortTouchOverlay* in, PortTouchLayout* out);

#ifdef __cplusplus
}
#endif
