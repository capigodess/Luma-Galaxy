// The vgx host on Android: an EGL/GLES window surface on the NativeActivity's
// ANativeWindow, and the present hook that shows the finished EFB the way the
// desktop and Vita hosts do (edge smoothing, the sharpened upscale), plus the
// touch overlay.
//
// The surface follows the window: Android destroys it when the activity goes
// to the background and hands over a new one on the way back. The render
// thread notices the change on its next present and recreates the surface
// there, where the context is current.
#include "vgx_cmd.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <android/native_window.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "android_touch.h"
#include "port/port.h"
#include "port/screen_aspect.h"
#include "vgx_android.h"

// The back end declares these itself: the GLES2 headers stop at 2.0.
extern "C" void glBlitFramebuffer(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
const GLenum kGlReadFramebuffer = 0x8CA8, kGlDrawFramebuffer = 0x8CA9;

namespace {

EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLSurface g_surf = EGL_NO_SURFACE;
EGLContext g_ctx = EGL_NO_CONTEXT;
EGLConfig g_cfg = nullptr;
int g_surfW = 0, g_surfH = 0;
uint64_t g_surfaceGen = 0;
bool g_hookImpossible = false;

std::mutex g_winLock;
ANativeWindow* g_window = nullptr;
uint64_t g_winGen = 0;

std::atomic<int> g_fpsOverlay{-1};
std::atomic<int> g_fpsLimit{0};

uint64_t NowNs() {
    return static_cast<uint64_t>(port_host_time_ns());
}

double PictureAspect() {
    return static_cast<double>(port_screen_aspect());
}

void FitRect(int dw, int dh, int& ox, int& oy, int& outW, int& outH) {
    if (dw <= 0 || dh <= 0) {
        ox = oy = 0;
        outW = dw;
        outH = dh;
        return;
    }
    const double aspect = PictureAspect();
    outW = dw;
    outH = static_cast<int>(static_cast<double>(dw) / aspect + 0.5);
    if (outH > dh) {
        outH = dh;
        outW = static_cast<int>(static_cast<double>(dh) * aspect + 0.5);
    }
    if (outW < 1) outW = 1;
    if (outH < 1) outH = 1;
    ox = (dw - outW) / 2;
    oy = (dh - outH) / 2;
}

const char* EglErrorName(EGLint e) {
    switch (e) {
    case EGL_SUCCESS: return "EGL_SUCCESS";
    case EGL_NOT_INITIALIZED: return "EGL_NOT_INITIALIZED";
    case EGL_BAD_ACCESS: return "EGL_BAD_ACCESS";
    case EGL_BAD_ALLOC: return "EGL_BAD_ALLOC";
    case EGL_BAD_ATTRIBUTE: return "EGL_BAD_ATTRIBUTE";
    case EGL_BAD_CONFIG: return "EGL_BAD_CONFIG";
    case EGL_BAD_CONTEXT: return "EGL_BAD_CONTEXT";
    case EGL_BAD_CURRENT_SURFACE: return "EGL_BAD_CURRENT_SURFACE";
    case EGL_BAD_DISPLAY: return "EGL_BAD_DISPLAY";
    case EGL_BAD_MATCH: return "EGL_BAD_MATCH";
    case EGL_BAD_NATIVE_PIXMAP: return "EGL_BAD_NATIVE_PIXMAP";
    case EGL_BAD_NATIVE_WINDOW: return "EGL_BAD_NATIVE_WINDOW";
    case EGL_BAD_PARAMETER: return "EGL_BAD_PARAMETER";
    case EGL_BAD_SURFACE: return "EGL_BAD_SURFACE";
    case EGL_CONTEXT_LOST: return "EGL_CONTEXT_LOST";
    default: return "EGL_<other>";
    }
}

// The window the surface should follow, with its own reference while in use.
ANativeWindow* TakeWindow(uint64_t& gen) {
    std::lock_guard<std::mutex> lock(g_winLock);
    gen = g_winGen;
    if (g_window) ANativeWindow_acquire(g_window);
    return g_window;
}

bool EnsureSurface() {
    uint64_t gen = 0;
    ANativeWindow* window = TakeWindow(gen);
    if (gen == g_surfaceGen && g_surf != EGL_NO_SURFACE) {
        if (window) ANativeWindow_release(window);
        return true;
    }
    if (g_surf != EGL_NO_SURFACE) {
        eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, g_ctx);
        eglDestroySurface(g_dpy, g_surf);
        g_surf = EGL_NO_SURFACE;
    }
    if (!window) {
        g_surfaceGen = gen;
        return false;
    }
    const EGLint attrs[] = {EGL_NONE};
    g_surf = eglCreateWindowSurface(g_dpy, g_cfg, static_cast<EGLNativeWindowType>(window), attrs);
    ANativeWindow_release(window);
    if (g_surf == EGL_NO_SURFACE) {
        port_log("[vgx-android] eglCreateWindowSurface failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        g_surfaceGen = gen;
        return false;
    }
    if (!eglMakeCurrent(g_dpy, g_surf, g_surf, g_ctx)) {
        port_log("[vgx-android] eglMakeCurrent failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        eglDestroySurface(g_dpy, g_surf);
        g_surf = EGL_NO_SURFACE;
        g_surfaceGen = gen;
        return false;
    }
    eglQuerySurface(g_dpy, g_surf, EGL_WIDTH, &g_surfW);
    eglQuerySurface(g_dpy, g_surf, EGL_HEIGHT, &g_surfH);
    if (g_surfW > 0 && g_surfH > 0) port_screen_set_size(g_surfW, g_surfH);
    // Never wait for vblank in the swap: the game's own pacing and the FPS cap
    // decide the cadence (as on the desktop host).
    eglSwapInterval(g_dpy, 0);
    g_surfaceGen = gen;
    port_log("[vgx-android] window surface %dx%d", g_surfW, g_surfH);
    return true;
}

// ---------------------------------------------------------------------------
// The FPS tile's number. Only frames whose draws actually ran are counted: with
// GXV_SKIP_BEHIND the back end keeps presenting the previous EFB for the frames
// it cannot draw in time, and counting those repeats would pin the meter at the
// present rate (60) while the picture really updates at the drawing rate.
// ---------------------------------------------------------------------------
int g_fpsShown = 0;

uint64_t g_fpsWindow = 0;
int g_fpsFrames = 0;

int UpdateFps(bool drew) {
    const uint64_t now = NowNs();
    if (!g_fpsWindow) g_fpsWindow = now;
    if (drew) ++g_fpsFrames;
    const double elapsed = static_cast<double>(now - g_fpsWindow) * 1e-9;
    if (elapsed >= 0.5) {
        g_fpsShown = static_cast<int>(g_fpsFrames / elapsed + 0.5);
        g_fpsWindow = now;
        g_fpsFrames = 0;
    }
    return g_fpsShown;
}

bool FpsOverlayWanted() {
    const int menuSwitch = g_fpsOverlay.load(std::memory_order_relaxed);
    if (menuSwitch == 0) return false;
    if (menuSwitch < 0) {
        const char* env = std::getenv("GXV_FPS_OVERLAY");
        if (env && env[0] == '0') return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The present hook (vgx_cmd.h backend::PresentHook).
// ---------------------------------------------------------------------------
bool PresentDisplayCopy(unsigned efb, int x, int y, int w, int h) {
    if (g_dpy == EGL_NO_DISPLAY) return false;
    if (!EnsureSurface()) return false;

    const int winW = g_surfW > 0 ? g_surfW : 1;
    const int winH = g_surfH > 0 ? g_surfH : 1;
    if (w <= 0 || h <= 0) return false;

    if (g_fpsLimit.load(std::memory_order_relaxed) == 30) {
        static unsigned parity = 0;
        if ((parity++ & 1u) == 0) return true;
    }

    int dx = 0, dy = 0, dw = winW, dh = winH;
    FitRect(winW, winH, dx, dy, dw, dh);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, winW, winH);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    const bool fullWindow = dx == 0 && dy == 0 && dw == winW && dh == winH;
    if (!fullWindow) {
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    const float sharpen = vgx::backend::SharpenAmount(w, h, dw, dh);
    const int sy0 = y + h, sy1 = y;
    const GLenum copyFilter = (w == dw && h == dh) ? GL_NEAREST : GL_LINEAR;
    bool sharpened = false;
    if (!vgx::backend::PresentEdgeAA(0, x, y, w, h, dx, dy, dw, dh, sharpen, true)) {
        if (sharpen < 0.05f ||
            !(sharpened = vgx::backend::PresentSharpened(0, x, y, w, h, dx, dy, dw, dh, sharpen, true))) {
            glBindFramebuffer(kGlReadFramebuffer, efb);
            glBindFramebuffer(kGlDrawFramebuffer, 0);
            glBlitFramebuffer(x, sy0, x + w, sy1, dx, dy, dx + dw, dy + dh, GL_COLOR_BUFFER_BIT, copyFilter);
        }
        vgx::backend::PresentCharaAA(0, x, y, w, h, dx, dy, dw, dh, sharpened ? sharpen : 0.0f, true);
    }

    const bool showFps = FpsOverlayWanted();
    const int fps = UpdateFps(!vgx::backend::SkipDraws());
    android_touch_draw(winW, winH, android_touch_has_message() ? 0 : 1, showFps ? 1 : 0, showFps ? fps : 0);

    if (!eglSwapBuffers(g_dpy, g_surf)) {
        const EGLint err = eglGetError();
        if (!g_hookImpossible) port_log("[vgx-android] eglSwapBuffers failed: %s (0x%X)", EglErrorName(err), err);
        g_hookImpossible = true;
        // The surface is gone (the window went away or changed); the next
        // present recreates it from whatever window the activity has then.
        g_surfaceGen = ~0ull;
        return false;
    }
    vgx::backend::AutoQualitySwapped();
    glBindFramebuffer(GL_FRAMEBUFFER, efb);
    return true;
}

}  // namespace

extern "C" void vgx_android_set_window(ANativeWindow* window) {
    ANativeWindow* old = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_winLock);
        if (window) ANativeWindow_acquire(window);
        old = g_window;
        g_window = window;
        ++g_winGen;
    }
    if (old) ANativeWindow_release(old);
}

// The options screen's switches, read on the render thread.
extern "C" void win_set_fps_overlay(int on) {
    g_fpsOverlay.store(on ? 1 : 0, std::memory_order_relaxed);
}
extern "C" int win_get_fps_overlay(void) {
    return g_fpsOverlay.load(std::memory_order_relaxed);
}
extern "C" void win_set_fps_limit(int limit) {
    if (limit != 30 && limit != 60) limit = 60;
    g_fpsLimit.store(limit, std::memory_order_relaxed);
}
extern "C" int win_get_fps_limit(void) {
    return g_fpsLimit.load(std::memory_order_relaxed);
}

namespace vgx::host {

bool CreateContext() {
    g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_dpy == EGL_NO_DISPLAY) {
        port_log("[vgx-android] eglGetDisplay failed (0x%X)", eglGetError());
        return false;
    }
    EGLint major = 0, minor = 0;
    if (!eglInitialize(g_dpy, &major, &minor)) {
        port_log("[vgx-android] eglInitialize failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        g_dpy = EGL_NO_DISPLAY;
        return false;
    }
    port_log("[vgx-android] EGL %d.%d: vendor \"%s\", version \"%s\"", major, minor, eglQueryString(g_dpy, EGL_VENDOR),
             eglQueryString(g_dpy, EGL_VERSION));
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        port_log("[vgx-android] eglBindAPI failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        return false;
    }

    const EGLint cfg3[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                           EGL_RENDERABLE_TYPE, 0x40 /* EGL_OPENGL_ES3_BIT */,
                           EGL_RED_SIZE, 8,
                           EGL_GREEN_SIZE, 8,
                           EGL_BLUE_SIZE, 8,
                           EGL_ALPHA_SIZE, 8,
                           EGL_DEPTH_SIZE, 0,
                           EGL_STENCIL_SIZE, 0,
                           EGL_NONE};
    const EGLint cfg2[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                           EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                           EGL_RED_SIZE, 8,
                           EGL_GREEN_SIZE, 8,
                           EGL_BLUE_SIZE, 8,
                           EGL_ALPHA_SIZE, 8,
                           EGL_DEPTH_SIZE, 0,
                           EGL_STENCIL_SIZE, 0,
                           EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(g_dpy, cfg3, &g_cfg, 1, &n) || n < 1) {
        if (!eglChooseConfig(g_dpy, cfg2, &g_cfg, 1, &n) || n < 1) {
            port_log("[vgx-android] eglChooseConfig failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
            return false;
        }
    }

    const EGLint ctx3[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    g_ctx = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, ctx3);
    if (g_ctx == EGL_NO_CONTEXT) {
        const EGLint ctx2[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        g_ctx = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, ctx2);
    }
    if (g_ctx == EGL_NO_CONTEXT) {
        port_log("[vgx-android] eglCreateContext failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        return false;
    }
    if (!eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, g_ctx)) {
        port_log("[vgx-android] eglMakeCurrent (no surface) failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        return false;
    }

    port_log("[vgx-android] GL: \"%s\" / \"%s\" (GLES %s)",
             reinterpret_cast<const char*>(glGetString(GL_VENDOR)),
             reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
             reinterpret_cast<const char*>(glGetString(GL_VERSION)));

    vgx::backend::SetPresentHook(PresentDisplayCopy);
    port_log("[vgx-android] context ready");
    return true;
}

}  // namespace vgx::host

// ---------------------------------------------------------------------------
// The still screen (missing game data): a context of its own, no game.
// ---------------------------------------------------------------------------
extern "C" void vgx_android_message_loop(struct android_app* app, int (*pump)(void* user, int timeoutMs), void* user) {
    (void)app;
    if (!vgx::host::CreateContext()) return;

    for (;;) {
        if (!pump(user, 16)) break;
        if (!EnsureSurface()) {
            port_host_sleep_ns(16 * 1000000LL);
            continue;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, g_surfW, g_surfH);
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_FALSE);
        glClearColor(0.035f, 0.05f, 0.08f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        android_touch_draw(g_surfW, g_surfH, 0, 0, 0);
        eglSwapBuffers(g_dpy, g_surf);
    }
    port_log("[vgx-android] message screen closed");
}
