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
    std::atomic<int> joyOffX{PORT_TOUCH_PART_DEFAULT}, joyOffY{PORT_TOUCH_PART_DEFAULT};
    std::atomic<int> dpadOffX{PORT_TOUCH_PART_DEFAULT}, dpadOffY{PORT_TOUCH_PART_DEFAULT};
    std::atomic<int> aOffX{PORT_TOUCH_PART_DEFAULT}, aOffY{PORT_TOUCH_PART_DEFAULT};
    std::atomic<int> bOffX{PORT_TOUCH_PART_DEFAULT}, bOffY{PORT_TOUCH_PART_DEFAULT};
    std::atomic<int> cOffX{PORT_TOUCH_PART_DEFAULT}, cOffY{PORT_TOUCH_PART_DEFAULT};
    std::atomic<int> zOffX{PORT_TOUCH_PART_DEFAULT}, zOffY{PORT_TOUCH_PART_DEFAULT};
    std::atomic<int> spinOffX{PORT_TOUCH_PART_DEFAULT}, spinOffY{PORT_TOUCH_PART_DEFAULT};
    std::atomic<int> startOffX{PORT_TOUCH_PART_DEFAULT}, startOffY{PORT_TOUCH_PART_DEFAULT};
    std::atomic<int> dragging{0};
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
    o.joyOffX = Clamp(o.joyOffX, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.joyOffY = Clamp(o.joyOffY, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.dpadOffX = Clamp(o.dpadOffX, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.dpadOffY = Clamp(o.dpadOffY, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.aOffX = Clamp(o.aOffX, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.aOffY = Clamp(o.aOffY, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.bOffX = Clamp(o.bOffX, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.bOffY = Clamp(o.bOffY, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.cOffX = Clamp(o.cOffX, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.cOffY = Clamp(o.cOffY, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.zOffX = Clamp(o.zOffX, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.zOffY = Clamp(o.zOffY, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.spinOffX = Clamp(o.spinOffX, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.spinOffY = Clamp(o.spinOffY, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.startOffX = Clamp(o.startOffX, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
    o.startOffY = Clamp(o.startOffY, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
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
    out->joyOffX = PORT_TOUCH_PART_DEFAULT;
    out->joyOffY = PORT_TOUCH_PART_DEFAULT;
    out->dpadOffX = PORT_TOUCH_PART_DEFAULT;
    out->dpadOffY = PORT_TOUCH_PART_DEFAULT;
    out->aOffX = PORT_TOUCH_PART_DEFAULT;
    out->aOffY = PORT_TOUCH_PART_DEFAULT;
    out->bOffX = PORT_TOUCH_PART_DEFAULT;
    out->bOffY = PORT_TOUCH_PART_DEFAULT;
    out->cOffX = PORT_TOUCH_PART_DEFAULT;
    out->cOffY = PORT_TOUCH_PART_DEFAULT;
    out->zOffX = PORT_TOUCH_PART_DEFAULT;
    out->zOffY = PORT_TOUCH_PART_DEFAULT;
    out->spinOffX = PORT_TOUCH_PART_DEFAULT;
    out->spinOffY = PORT_TOUCH_PART_DEFAULT;
    out->startOffX = PORT_TOUCH_PART_DEFAULT;
    out->startOffY = PORT_TOUCH_PART_DEFAULT;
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
    out->joyOffX = sStore.joyOffX.load(std::memory_order_relaxed);
    out->joyOffY = sStore.joyOffY.load(std::memory_order_relaxed);
    out->dpadOffX = sStore.dpadOffX.load(std::memory_order_relaxed);
    out->dpadOffY = sStore.dpadOffY.load(std::memory_order_relaxed);
    out->aOffX = sStore.aOffX.load(std::memory_order_relaxed);
    out->aOffY = sStore.aOffY.load(std::memory_order_relaxed);
    out->bOffX = sStore.bOffX.load(std::memory_order_relaxed);
    out->bOffY = sStore.bOffY.load(std::memory_order_relaxed);
    out->cOffX = sStore.cOffX.load(std::memory_order_relaxed);
    out->cOffY = sStore.cOffY.load(std::memory_order_relaxed);
    out->zOffX = sStore.zOffX.load(std::memory_order_relaxed);
    out->zOffY = sStore.zOffY.load(std::memory_order_relaxed);
    out->spinOffX = sStore.spinOffX.load(std::memory_order_relaxed);
    out->spinOffY = sStore.spinOffY.load(std::memory_order_relaxed);
    out->startOffX = sStore.startOffX.load(std::memory_order_relaxed);
    out->startOffY = sStore.startOffY.load(std::memory_order_relaxed);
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
    sStore.joyOffX.store(o.joyOffX, std::memory_order_relaxed);
    sStore.joyOffY.store(o.joyOffY, std::memory_order_relaxed);
    sStore.dpadOffX.store(o.dpadOffX, std::memory_order_relaxed);
    sStore.dpadOffY.store(o.dpadOffY, std::memory_order_relaxed);
    sStore.aOffX.store(o.aOffX, std::memory_order_relaxed);
    sStore.aOffY.store(o.aOffY, std::memory_order_relaxed);
    sStore.bOffX.store(o.bOffX, std::memory_order_relaxed);
    sStore.bOffY.store(o.bOffY, std::memory_order_relaxed);
    sStore.cOffX.store(o.cOffX, std::memory_order_relaxed);
    sStore.cOffY.store(o.cOffY, std::memory_order_relaxed);
    sStore.zOffX.store(o.zOffX, std::memory_order_relaxed);
    sStore.zOffY.store(o.zOffY, std::memory_order_relaxed);
    sStore.spinOffX.store(o.spinOffX, std::memory_order_relaxed);
    sStore.spinOffY.store(o.spinOffY, std::memory_order_relaxed);
    sStore.startOffX.store(o.startOffX, std::memory_order_relaxed);
    sStore.startOffY.store(o.startOffY, std::memory_order_relaxed);
}

extern "C" void port_touch_overlay_set_dragging(int dragging) {
    sStore.dragging.store(dragging ? 1 : 0, std::memory_order_release);
}

extern "C" int port_touch_overlay_dragging(void) {
    return sStore.dragging.load(std::memory_order_acquire);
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
    // about the bottom-left corner and the right-hand controls about the
    // bottom-right, so growing them keeps them near the edges; the offsets then
    // shift them and every control is clamped on-screen.
    const float s = static_cast<float>(o.scale) / 100.0f;
    const float shortSide = h;

    // Default placement follows Dolphin's on-screen pad (its 20:9 layout): the
    // stick at the lower left with the D-pad beside it, and at the right edge
    // Z at the top, B under it, A at the bottom corner, C low and to the left,
    // Start (+) above C and Spin between Start and B. Every distance is a
    // fraction of the short side, so the same shape fits 16:9 and wider screens.
    const float joyPct = static_cast<float>(o.joySize) / 100.0f;
    const float rJ = 0.130f * shortSide * joyPct;
    l.joy = {0.227f * shortSide, 0.783f * shortSide, rJ};
    l.stick = {l.joy.x, l.joy.y, 0.055f * shortSide * joyPct};
    l.travel = rJ * static_cast<float>(o.stickTravel) / 100.0f;

    const float rD = 0.110f * shortSide * static_cast<float>(o.dpadSize) / 100.0f;
    l.dpad = {0.580f * shortSide, 0.742f * shortSide, rD};

    const float btnPct = static_cast<float>(o.buttonSize) / 100.0f;
    const float gapPct = static_cast<float>(o.buttonGap) / 100.0f;
    const float rA = 0.080f * shortSide * btnPct;
    const float rB = 0.094f * shortSide * btnPct;
    const float rC = 0.073f * shortSide * btnPct;
    const float rZ = 0.085f * shortSide * btnPct;
    const float rSpin = 0.075f * shortSide * btnPct;
    const float rS = 0.050f * shortSide * static_cast<float>(o.startSize) / 100.0f;

    l.a = {w - 0.224f * shortSide, 0.783f * shortSide, rA};
    l.b = {w - 0.217f * shortSide, l.a.y - (rA + rB + 0.098f * shortSide * gapPct), rB};
    l.z = {w - 0.217f * shortSide, l.b.y - (rB + rZ + 0.042f * shortSide * gapPct), rZ};
    l.c = {l.a.x - (rA + rC + 0.230f * shortSide * gapPct), l.a.y + 0.022f * shortSide, rC};
    l.start = {l.c.x, l.c.y - (rC + rS + 0.065f * shortSide * gapPct), rS};
    l.spin = {l.c.x + (rC + rSpin + 0.020f * shortSide * gapPct),
              l.c.y - (rC + rSpin + 0.030f * shortSide * gapPct), rSpin};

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

    l.travel *= s;
    l.stick.r *= s;
    fromLeft(l.joy);
    fromLeft(l.dpad);
    fromRight(l.a);
    fromRight(l.b);
    fromRight(l.c);
    fromRight(l.z);
    fromRight(l.spin);
    fromRight(l.start);

    const float gx = static_cast<float>(o.posX) / 100.0f * shortSide;
    const float gy = static_cast<float>(o.posY) / 100.0f * shortSide;
    const float lx = gx + static_cast<float>(o.leftOffX) / 100.0f * shortSide;
    const float ly = gy + static_cast<float>(o.leftOffY) / 100.0f * shortSide;
    const float rx = gx + static_cast<float>(o.rightOffX) / 100.0f * shortSide;
    const float ry = gy + static_cast<float>(o.rightOffY) / 100.0f * shortSide;
    // Individual editor drag offsets, in tenths of a percent of the short side.
    auto part = [shortSide](int value) { return static_cast<float>(value) / 1000.0f * shortSide; };

    Place(l.joy, lx + part(o.joyOffX), ly + part(o.joyOffY), w, h);
    Place(l.dpad, lx + part(o.dpadOffX), ly + part(o.dpadOffY), w, h);
    Place(l.a, rx + part(o.aOffX), ry + part(o.aOffY), w, h);
    Place(l.b, rx + part(o.bOffX), ry + part(o.bOffY), w, h);
    Place(l.c, rx + part(o.cOffX), ry + part(o.cOffY), w, h);
    Place(l.z, rx + part(o.zOffX), ry + part(o.zOffY), w, h);
    Place(l.spin, rx + part(o.spinOffX), ry + part(o.spinOffY), w, h);
    Place(l.start, rx + part(o.startOffX), ry + part(o.startOffY), w, h);

    // The knob starts at the stick's centre and follows the finger from there.
    l.stick.x = l.joy.x;
    l.stick.y = l.joy.y;

    *out = l;
}
