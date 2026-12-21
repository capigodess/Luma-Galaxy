// The touch overlay's settings and shared layout (see port/touch_overlay.h).
// Written by the Options screen on the game thread and read by the Android
// touch module on the activity and render threads, so every value is atomic.
#include "port/touch_overlay.h"

#include <atomic>

namespace {

struct Store {
    std::atomic<int> opacity{PORT_TOUCH_OPACITY_DEFAULT};
    std::atomic<int> scale{PORT_TOUCH_SCALE_DEFAULT};
    std::atomic<int> posX{PORT_TOUCH_POS_DEFAULT};
    std::atomic<int> posY{PORT_TOUCH_POS_DEFAULT};
    std::atomic<int> joySize{PORT_TOUCH_SIZE_DEFAULT};
    std::atomic<int> dpadSize{PORT_TOUCH_SIZE_DEFAULT};
    std::atomic<int> buttonSize{PORT_TOUCH_SIZE_DEFAULT};
    std::atomic<int> startSize{PORT_TOUCH_SIZE_DEFAULT};
    std::atomic<int> buttonGap{PORT_TOUCH_GAP_DEFAULT};
    std::atomic<int> stickTravel{PORT_TOUCH_TRAVEL_DEFAULT};
    std::atomic<int> leftOffX{PORT_TOUCH_POS_DEFAULT};
    std::atomic<int> leftOffY{PORT_TOUCH_POS_DEFAULT};
    std::atomic<int> rightOffX{PORT_TOUCH_POS_DEFAULT};
    std::atomic<int> rightOffY{PORT_TOUCH_POS_DEFAULT};
};

Store sStore;

int Clamp(int value, int lo, int hi) {
    return value < lo ? lo : (value > hi ? hi : value);
}

PortTouchOverlay Clamped(const PortTouchOverlay& in) {
    PortTouchOverlay o = in;
    o.opacity = Clamp(o.opacity, PORT_TOUCH_OPACITY_MIN, PORT_TOUCH_OPACITY_MAX);
    o.scale = Clamp(o.scale, PORT_TOUCH_SCALE_MIN, PORT_TOUCH_SCALE_MAX);
    o.posX = Clamp(o.posX, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
    o.posY = Clamp(o.posY, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
    o.joySize = Clamp(o.joySize, PORT_TOUCH_SIZE_MIN, PORT_TOUCH_SIZE_MAX);
    o.dpadSize = Clamp(o.dpadSize, PORT_TOUCH_SIZE_MIN, PORT_TOUCH_SIZE_MAX);
    o.buttonSize = Clamp(o.buttonSize, PORT_TOUCH_SIZE_MIN, PORT_TOUCH_SIZE_MAX);
    o.startSize = Clamp(o.startSize, PORT_TOUCH_SIZE_MIN, PORT_TOUCH_SIZE_MAX);
    o.buttonGap = Clamp(o.buttonGap, PORT_TOUCH_GAP_MIN, PORT_TOUCH_GAP_MAX);
    o.stickTravel = Clamp(o.stickTravel, PORT_TOUCH_TRAVEL_MIN, PORT_TOUCH_TRAVEL_MAX);
    o.leftOffX = Clamp(o.leftOffX, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
    o.leftOffY = Clamp(o.leftOffY, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
    o.rightOffX = Clamp(o.rightOffX, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
    o.rightOffY = Clamp(o.rightOffY, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
    return o;
}

void Place(PortTouchCircle& c, float dx, float dy, float w, float h) {
    c.x += dx;
    c.y += dy;
    if (c.r > w * 0.5f) {
        c.x = w * 0.5f;
    } else {
        if (c.x < c.r) c.x = c.r;
        if (c.x > w - c.r) c.x = w - c.r;
    }
    if (c.r > h * 0.5f) {
        c.y = h * 0.5f;
    } else {
        if (c.y < c.r) c.y = c.r;
        if (c.y > h - c.r) c.y = h - c.r;
    }
}

}  // namespace

extern "C" void port_touch_overlay_defaults(PortTouchOverlay* out) {
    if (!out) return;
    out->opacity = PORT_TOUCH_OPACITY_DEFAULT;
    out->scale = PORT_TOUCH_SCALE_DEFAULT;
    out->posX = PORT_TOUCH_POS_DEFAULT;
    out->posY = PORT_TOUCH_POS_DEFAULT;
    out->joySize = PORT_TOUCH_SIZE_DEFAULT;
    out->dpadSize = PORT_TOUCH_SIZE_DEFAULT;
    out->buttonSize = PORT_TOUCH_SIZE_DEFAULT;
    out->startSize = PORT_TOUCH_SIZE_DEFAULT;
    out->buttonGap = PORT_TOUCH_GAP_DEFAULT;
    out->stickTravel = PORT_TOUCH_TRAVEL_DEFAULT;
    out->leftOffX = PORT_TOUCH_POS_DEFAULT;
    out->leftOffY = PORT_TOUCH_POS_DEFAULT;
    out->rightOffX = PORT_TOUCH_POS_DEFAULT;
    out->rightOffY = PORT_TOUCH_POS_DEFAULT;
}

extern "C" void port_touch_overlay_get(PortTouchOverlay* out) {
    if (!out) return;
    out->opacity = sStore.opacity.load(std::memory_order_relaxed);
    out->scale = sStore.scale.load(std::memory_order_relaxed);
    out->posX = sStore.posX.load(std::memory_order_relaxed);
    out->posY = sStore.posY.load(std::memory_order_relaxed);
    out->joySize = sStore.joySize.load(std::memory_order_relaxed);
    out->dpadSize = sStore.dpadSize.load(std::memory_order_relaxed);
    out->buttonSize = sStore.buttonSize.load(std::memory_order_relaxed);
    out->startSize = sStore.startSize.load(std::memory_order_relaxed);
    out->buttonGap = sStore.buttonGap.load(std::memory_order_relaxed);
    out->stickTravel = sStore.stickTravel.load(std::memory_order_relaxed);
    out->leftOffX = sStore.leftOffX.load(std::memory_order_relaxed);
    out->leftOffY = sStore.leftOffY.load(std::memory_order_relaxed);
    out->rightOffX = sStore.rightOffX.load(std::memory_order_relaxed);
    out->rightOffY = sStore.rightOffY.load(std::memory_order_relaxed);
}

extern "C" void port_touch_overlay_set(const PortTouchOverlay* in) {
    if (!in) return;
    const PortTouchOverlay o = Clamped(*in);
    sStore.opacity.store(o.opacity, std::memory_order_relaxed);
    sStore.scale.store(o.scale, std::memory_order_relaxed);
    sStore.posX.store(o.posX, std::memory_order_relaxed);
    sStore.posY.store(o.posY, std::memory_order_relaxed);
    sStore.joySize.store(o.joySize, std::memory_order_relaxed);
    sStore.dpadSize.store(o.dpadSize, std::memory_order_relaxed);
    sStore.buttonSize.store(o.buttonSize, std::memory_order_relaxed);
    sStore.startSize.store(o.startSize, std::memory_order_relaxed);
    sStore.buttonGap.store(o.buttonGap, std::memory_order_relaxed);
    sStore.stickTravel.store(o.stickTravel, std::memory_order_relaxed);
    sStore.leftOffX.store(o.leftOffX, std::memory_order_relaxed);
    sStore.leftOffY.store(o.leftOffY, std::memory_order_relaxed);
    sStore.rightOffX.store(o.rightOffX, std::memory_order_relaxed);
    sStore.rightOffY.store(o.rightOffY, std::memory_order_relaxed);
}

extern "C" void port_touch_overlay_layout(float w, float h, const PortTouchOverlay* in, PortTouchLayout* out) {
    if (!out) return;
    PortTouchLayout l{};
    l.w = w;
    l.h = h;
    out->w = w;
    out->h = h;
    if (w <= 0.0f || h <= 0.0f) {
        *out = l;
        return;
    }

    PortTouchOverlay o;
    if (in) {
        o = *in;
    } else {
        port_touch_overlay_get(&o);
    }
    o = Clamped(o);

    // The layout is built at stock size first, then the left cluster is scaled
    // about the bottom-left corner, the face buttons about the bottom-right and
    // Start about the top-right, so growing the controls keeps them near the
    // edges; the offsets then shift them and every control is clamped on-screen.
    const float s = static_cast<float>(o.scale) / 100.0f;
    const float shortSide = h;
    const float m = 0.030f * shortSide;

    const float joyPct = static_cast<float>(o.joySize) / 100.0f;
    const float rJ = 0.130f * shortSide * joyPct;
    l.joy = {m + rJ, shortSide - m - rJ, rJ};
    l.stick = {l.joy.x, l.joy.y, 0.055f * shortSide * joyPct};
    l.travel = rJ * static_cast<float>(o.stickTravel) / 100.0f;

    const float rD = 0.075f * shortSide * static_cast<float>(o.dpadSize) / 100.0f;
    l.dpad = {m + 2.0f * rJ + 0.11f * shortSide, shortSide - m - rJ, rD};

    const float rB = 0.072f * shortSide * static_cast<float>(o.buttonSize) / 100.0f;
    const float gap = 2.30f * static_cast<float>(o.buttonGap) / 100.0f * rB;
    l.a = {w - m - rB, shortSide - m - rB, rB};
    l.b = {l.a.x - gap, l.a.y, rB};
    l.c = {l.b.x, l.a.y - gap, rB};
    l.z = {l.a.x, l.a.y - gap, rB};
    l.spin = {l.b.x - gap, l.a.y, rB};

    const float rS = 0.050f * shortSide * static_cast<float>(o.startSize) / 100.0f;
    l.start = {w - m - rS, m + rS, rS};

    auto fromLeft = [shortSide, s](PortTouchCircle& c) {
        c.x *= s;
        c.y = shortSide + (c.y - shortSide) * s;
        c.r *= s;
    };
    auto fromRight = [w, shortSide, s](PortTouchCircle& c) {
        c.x = w + (c.x - w) * s;
        c.y = shortSide + (c.y - shortSide) * s;
        c.r *= s;
    };
    auto fromTopRight = [w, s](PortTouchCircle& c) {
        c.x = w + (c.x - w) * s;
        c.y *= s;
        c.r *= s;
    };

    l.travel *= s;
    l.stick.r *= s;
    fromLeft(l.joy);
    fromLeft(l.dpad);
    fromRight(l.a);
    fromRight(l.b);
    fromRight(l.c);
    fromRight(l.z);
    fromRight(l.spin);
    fromTopRight(l.start);

    const float gx = static_cast<float>(o.posX) / 100.0f * shortSide;
    const float gy = static_cast<float>(o.posY) / 100.0f * shortSide;
    const float lx = gx + static_cast<float>(o.leftOffX) / 100.0f * shortSide;
    const float ly = gy + static_cast<float>(o.leftOffY) / 100.0f * shortSide;
    const float rx = gx + static_cast<float>(o.rightOffX) / 100.0f * shortSide;
    const float ry = gy + static_cast<float>(o.rightOffY) / 100.0f * shortSide;

    Place(l.joy, lx, ly, w, h);
    Place(l.dpad, lx, ly, w, h);
    Place(l.a, rx, ry, w, h);
    Place(l.b, rx, ry, w, h);
    Place(l.c, rx, ry, w, h);
    Place(l.z, rx, ry, w, h);
    Place(l.spin, rx, ry, w, h);
    Place(l.start, rx, ry, w, h);

    // The knob starts at the stick's centre and follows the finger from there.
    l.stick.x = l.joy.x;
    l.stick.y = l.joy.y;

    *out = l;
}
