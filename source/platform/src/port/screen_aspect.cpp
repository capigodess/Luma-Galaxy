#include "port/screen_aspect.h"

#include <atomic>
#include <cmath>

namespace {

std::atomic<int> sScreenW{0};
std::atomic<int> sScreenH{0};
std::atomic<int> sWideEnabled{1};

constexpr float kBaseAspect = 16.0f / 9.0f;

}  // namespace

extern "C" void port_screen_set_size(int width, int height) {
    if (width > 0 && height > 0) {
        sScreenW.store(width, std::memory_order_relaxed);
        sScreenH.store(height, std::memory_order_relaxed);
    }
}

extern "C" void port_screen_set_wide(int enabled) {
    sWideEnabled.store(enabled ? 1 : 0, std::memory_order_relaxed);
}

extern "C" int port_screen_wide_enabled(void) {
    return sWideEnabled.load(std::memory_order_relaxed);
}

extern "C" float port_screen_aspect(void) {
    if (!sWideEnabled.load(std::memory_order_relaxed)) {
        return kBaseAspect;
    }
    const int w = sScreenW.load(std::memory_order_relaxed);
    const int h = sScreenH.load(std::memory_order_relaxed);
    if (w <= 0 || h <= 0) {
        return kBaseAspect;
    }
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    if (!std::isfinite(aspect) || aspect <= 0.0f) {
        return kBaseAspect;
    }
    return aspect > kBaseAspect ? aspect : kBaseAspect;
}

extern "C" int port_screen_width_from_aspect(void) {
    return static_cast<int>(std::lround(468.0f * port_screen_aspect()));
}
