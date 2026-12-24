// Touch controls for the Android port. See android_touch.h.
//
// The controls are laid out from the window's short side so the same code fits
// a phone and a tablet. By default they follow Dolphin's on-screen pad: the
// Nunchuk's stick at the lower left with the D-pad beside it, and the right
// hand's buttons in a column at the right edge (Z at the top, B under it, A at
// the bottom) with C low and to the left, Start (+) above C and Spin between
// them. Any finger on the picture that is not on a control moves the star pointer.
#include "android_touch.h"

#include <android/asset_manager.h>
#include <GLES2/gl2.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "port/port.h"
#include "port/screen_aspect.h"
#include "port/tilt_gain.h"
#include "port/touch_overlay.h"
#include "ui_canvas.h"

#include "android_install.h"

extern "C" int port_input_tilt_active(void);
// options_menu.cpp: while its full-screen Touch overlay submenu is up the real overlay steps aside and every touch is
// the star pointer / click latch for the panel's own rows and arrows.
extern "C" int port_options_touch_fullscreen(void);

namespace {

// ---------------------------------------------------------------------------
// The layout
// ---------------------------------------------------------------------------
using Circle = PortTouchCircle;
using Layout = PortTouchLayout;

Layout MakeLayout(float w, float h) {
    Layout l{};
    port_touch_overlay_layout(w, h, nullptr, &l);
    return l;
}

inline float Distance(const Circle& c, float x, float y) {
    const float dx = x - c.x, dy = y - c.y;
    return sqrtf(dx * dx + dy * dy);
}

// ---------------------------------------------------------------------------
// Input state
// ---------------------------------------------------------------------------
enum Control {
    CTL_NONE = 0,
    CTL_JOY,
    CTL_DPAD,
    CTL_A,
    CTL_B,
    CTL_C,
    CTL_Z,
    CTL_SPIN,
    CTL_START,
    CTL_SCREEN,
    CTL_COUNT
};

struct Finger {
    int id = -1;
    int control = CTL_NONE;
    bool held = false;          // this finger incremented the control's hold count
    float downX = 0.0f, downY = 0.0f;
    int startOffX = 0, startOffY = 0;  // editor drag start offsets (tenths of a percent)
};

const int kMaxFingers = 10;
Finger sFingers[kMaxFingers];
int sEditorDrags = 0;  // fingers dragging controls in the Touch overlay editor

// The per-control drag offsets of PortTouchOverlay for a control id.
void PartOffsets(const PortTouchOverlay& o, int control, int* x, int* y) {
    switch (control) {
    case CTL_JOY: *x = o.joyOffX; *y = o.joyOffY; break;
    case CTL_DPAD: *x = o.dpadOffX; *y = o.dpadOffY; break;
    case CTL_A: *x = o.aOffX; *y = o.aOffY; break;
    case CTL_B: *x = o.bOffX; *y = o.bOffY; break;
    case CTL_C: *x = o.cOffX; *y = o.cOffY; break;
    case CTL_Z: *x = o.zOffX; *y = o.zOffY; break;
    case CTL_SPIN: *x = o.spinOffX; *y = o.spinOffY; break;
    case CTL_START: *x = o.startOffX; *y = o.startOffY; break;
    default: *x = 0; *y = 0; break;
    }
}

void SetPartOffsets(PortTouchOverlay& o, int control, int x, int y) {
    switch (control) {
    case CTL_JOY: o.joyOffX = x; o.joyOffY = y; break;
    case CTL_DPAD: o.dpadOffX = x; o.dpadOffY = y; break;
    case CTL_A: o.aOffX = x; o.aOffY = y; break;
    case CTL_B: o.bOffX = x; o.bOffY = y; break;
    case CTL_C: o.cOffX = x; o.cOffY = y; break;
    case CTL_Z: o.zOffX = x; o.zOffY = y; break;
    case CTL_SPIN: o.spinOffX = x; o.spinOffY = y; break;
    case CTL_START: o.startOffX = x; o.startOffY = y; break;
    default: break;
    }
}

int sWidth = 0, sHeight = 0;
std::atomic<int> sStickXQ{0}, sStickYQ{0};  // stick * 10000, written by the activity thread
std::atomic<int> sHold[CTL_COUNT];         // fingers on each control (activity thread)
std::atomic<float> sPointerX{0.0f}, sPointerY{0.0f};
std::atomic<int> sPointerPress{0};
std::atomic<int> sDpadDir{0};  // a D-pad direction bit

int DpadDirection(const Layout& l, float x, float y) {
    const float dx = x - l.dpad.x, dy = y - l.dpad.y;
    if (fabsf(dx) < l.dpad.r * 0.22f && fabsf(dy) < l.dpad.r * 0.22f) return 0;
    if (fabsf(dx) > fabsf(dy)) return dx < 0.0f ? 0x0001 : 0x0002;  // left / right
    return dy < 0.0f ? 0x0008 : 0x0004;                            // up / down
}

void SetStickFromJoy(const Layout& l, float x, float y) {
    float dx = x - l.joy.x, dy = y - l.joy.y;
    const float d = sqrtf(dx * dx + dy * dy);
    const float dead = l.joy.r * 0.10f;
    if (d <= dead) {
        sStickXQ.store(0);
        sStickYQ.store(0);
        return;
    }
    float travel = d < l.travel ? 1.0f : l.travel / d;
    dx *= travel / l.travel;
    dy *= travel / l.travel;
    if (dx > 1.0f) dx = 1.0f;
    if (dx < -1.0f) dx = -1.0f;
    if (dy > 1.0f) dy = 1.0f;
    if (dy < -1.0f) dy = -1.0f;
    sStickXQ.store(static_cast<int>(dx * 10000.0f));
    sStickYQ.store(static_cast<int>(-dy * 10000.0f));
}

void RaiseHold(int control, int delta) {
    if (control <= CTL_NONE || control >= CTL_COUNT) return;
    sHold[control].fetch_add(delta, std::memory_order_relaxed);
}

// A touch on the picture aims the star pointer. The picture is the rectangle
// the renderer fills with the current effective aspect, so the window point is
// mapped into it (the whole window on a phone; bars only when the window is
// narrower than 16:9) and clamped to its edges.
void SetPointer(float x, float y) {
    const float aspect = port_screen_aspect();
    float pw = static_cast<float>(sWidth), ph = pw / aspect;
    if (ph > static_cast<float>(sHeight)) {
        ph = static_cast<float>(sHeight);
        pw = ph * aspect;
    }
    const float ox = (static_cast<float>(sWidth) - pw) * 0.5f;
    const float oy = (static_cast<float>(sHeight) - ph) * 0.5f;
    float u = (x - ox) / pw, v = (y - oy) / ph;
    if (u < 0.0f) u = 0.0f;
    if (u > 1.0f) u = 1.0f;
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    sPointerX.store(u * 2.0f - 1.0f);
    sPointerY.store(v * 2.0f - 1.0f);
}

int HitTest(const Layout& l, float x, float y) {
    // Controls on top first: start, the five buttons, then the pads, then the
    // screen. A press just outside a button's circle still takes it (12 %), so
    // the round art's corners are forgiving.
    if (Distance(l.start, x, y) <= l.start.r * 1.15f) return CTL_START;
    if (Distance(l.spin, x, y) <= l.spin.r * 1.15f) return CTL_SPIN;
    if (Distance(l.a, x, y) <= l.a.r * 1.15f) return CTL_A;
    if (Distance(l.b, x, y) <= l.b.r * 1.15f) return CTL_B;
    if (Distance(l.c, x, y) <= l.c.r * 1.15f) return CTL_C;
    if (Distance(l.z, x, y) <= l.z.r * 1.15f) return CTL_Z;
    if (Distance(l.dpad, x, y) <= l.dpad.r * 1.10f) return CTL_DPAD;
    if (Distance(l.joy, x, y) <= l.joy.r * 1.15f) return CTL_JOY;
    return CTL_SCREEN;
}

// Editor picking: when controls overlap after being moved, grab the one whose
// centre is nearest the finger (relative to its own radius), not by fixed order.
int HitTestNearest(const Layout& l, float x, float y) {
    struct Cand {
        int id;
        const Circle* c;
        float tol;
    };
    const Cand cs[] = {
        {CTL_START, &l.start, 1.15f}, {CTL_SPIN, &l.spin, 1.15f}, {CTL_A, &l.a, 1.15f},
        {CTL_B, &l.b, 1.15f},         {CTL_C, &l.c, 1.15f},         {CTL_Z, &l.z, 1.15f},
        {CTL_DPAD, &l.dpad, 1.10f},   {CTL_JOY, &l.joy, 1.15f},
    };
    int best = CTL_NONE;
    float bestRatio = 1e30f;
    for (const Cand& cand : cs) {
        const float reach = cand.c->r * cand.tol;
        const float d = Distance(*cand.c, x, y);
        if (d <= reach) {
            const float ratio = d / (reach > 0.0f ? reach : 1.0f);
            if (ratio < bestRatio) {
                bestRatio = ratio;
                best = cand.id;
            }
        }
    }
    return best == CTL_NONE ? CTL_SCREEN : best;
}

// ---------------------------------------------------------------------------
// The overlay's GL objects
// ---------------------------------------------------------------------------
AAssetManager* sAssets = nullptr;
bool sGlReady = false;
GLuint sProgram = 0, sVbo = 0;
GLint sPosAttr = -1, sUvAttr = -1, sTexUni = -1, sTintUni = -1;

enum ArtId { ART_A, ART_B, ART_C, ART_Z, ART_SPIN, ART_START, ART_DPAD, ART_JOYBASE, ART_STICK, ART_COUNT };
struct Art {
    const char* file;
    GLuint tex;
    int w, h;
};
Art sArt[ART_COUNT] = {
    {"touch/a.rgba", 0, 0, 0},
    {"touch/b.rgba", 0, 0, 0},
    {"touch/c.rgba", 0, 0, 0},
    {"touch/z.rgba", 0, 0, 0},
    {"touch/spin.rgba", 0, 0, 0},
    {"touch/start.rgba", 0, 0, 0},
    {"touch/dpad.rgba", 0, 0, 0},
    {"touch/joybase.rgba", 0, 0, 0},
    {"touch/stick.rgba", 0, 0, 0},
};

GLuint Compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        port_log("[android] touch shader: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

bool InitGl() {
    if (sGlReady) return true;
    static const char* kVs =
        "attribute vec2 aPos;\n"
        "attribute vec2 aUv;\n"
        "varying vec2 vUv;\n"
        "void main() { gl_Position = vec4(aPos, 0.0, 1.0); vUv = aUv; }\n";
    static const char* kFs =
        "precision mediump float;\n"
        "uniform sampler2D uTex;\n"
        "uniform vec4 uTint;\n"
        "varying vec2 vUv;\n"
        "void main() { gl_FragColor = texture2D(uTex, vUv) * uTint; }\n";
    GLuint vs = Compile(GL_VERTEX_SHADER, kVs);
    GLuint fs = Compile(GL_FRAGMENT_SHADER, kFs);
    if (!vs || !fs) return false;
    sProgram = glCreateProgram();
    glAttachShader(sProgram, vs);
    glAttachShader(sProgram, fs);
    glBindAttribLocation(sProgram, 0, "aPos");
    glBindAttribLocation(sProgram, 1, "aUv");
    glLinkProgram(sProgram);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(sProgram, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetProgramInfoLog(sProgram, sizeof log, nullptr, log);
        port_log("[android] touch program: %s", log);
        return false;
    }
    sPosAttr = glGetAttribLocation(sProgram, "aPos");
    sUvAttr = glGetAttribLocation(sProgram, "aUv");
    sTexUni = glGetUniformLocation(sProgram, "uTex");
    sTintUni = glGetUniformLocation(sProgram, "uTint");
    glGenBuffers(1, &sVbo);
    sGlReady = true;
    return true;
}

bool LoadArt(Art& a) {
    if (a.tex || !sAssets) return a.tex != 0;
    AAsset* f = AAssetManager_open(sAssets, a.file, AASSET_MODE_BUFFER);
    if (!f) {
        port_log("[android] touch: asset %s missing", a.file);
        return false;
    }
    const off_t len = AAsset_getLength(f);
    std::vector<unsigned char> data(static_cast<size_t>(len > 0 ? len : 0));
    const int got = static_cast<int>(AAsset_read(f, data.data(), data.size()));
    AAsset_close(f);
    if (got < 12 || memcmp(data.data(), "LGT1", 4) != 0) {
        port_log("[android] touch: asset %s is not LGT1", a.file);
        return false;
    }
    uint32_t w = 0, h = 0;
    memcpy(&w, data.data() + 4, 4);
    memcpy(&h, data.data() + 8, 4);
    const size_t need = 12 + static_cast<size_t>(w) * h * 4;
    if (w == 0 || h == 0 || data.size() < need) {
        port_log("[android] touch: asset %s is short", a.file);
        return false;
    }
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, data.data() + 12);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    a.tex = tex;
    a.w = static_cast<int>(w);
    a.h = static_cast<int>(h);
    return true;
}

int sDrawW = 1, sDrawH = 1;

void DrawTex(GLuint tex, float x, float y, float w, float h, float tint, bool flipX = false, float alpha = 1.0f) {
    if (!tex || w <= 0.0f || h <= 0.0f) return;
    const float l = 2.0f * x / static_cast<float>(sDrawW) - 1.0f;
    const float r = 2.0f * (x + w) / static_cast<float>(sDrawW) - 1.0f;
    const float t = 1.0f - 2.0f * y / static_cast<float>(sDrawH);
    const float b = 1.0f - 2.0f * (y + h) / static_cast<float>(sDrawH);
    const float u0 = flipX ? 1.0f : 0.0f, u1 = flipX ? 0.0f : 1.0f;
    const float v[] = {
        l, t, u0, 0.0f, r, t, u1, 0.0f, l, b, u0, 1.0f,
        r, t, u1, 0.0f, r, b, u1, 1.0f, l, b, u0, 1.0f,
    };
    glBindBuffer(GL_ARRAY_BUFFER, sVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glEnableVertexAttribArray(static_cast<GLuint>(sPosAttr));
    glEnableVertexAttribArray(static_cast<GLuint>(sUvAttr));
    glVertexAttribPointer(static_cast<GLuint>(sPosAttr), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glVertexAttribPointer(static_cast<GLuint>(sUvAttr), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                          reinterpret_cast<const void*>(2 * sizeof(float)));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(sTexUni, 0);
    // The button art is premultiplied RGBA, so fading it scales colour and alpha together.
    glUniform4f(sTintUni, tint * alpha, tint * alpha, tint * alpha, alpha);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void DrawArt(ArtId id, const Circle& c, float scale, float tint, float alpha) {
    Art& a = sArt[id];
    if (!a.tex) return;
    const float d = 2.0f * c.r * scale;
    if (d <= 0.0f) return;
    // The PNGs keep their own aspect (B is tall, C is wide): fit the texture
    // inside the control's square (2r) without stretching the art.
    float w = d, h = d;
    if (a.w > 0 && a.h > 0) {
        const float aspect = static_cast<float>(a.w) / static_cast<float>(a.h);
        if (aspect > 1.0f) {
            h = d / aspect;
        } else if (aspect < 1.0f) {
            w = d * aspect;
        }
    }
    DrawTex(a.tex, c.x - w * 0.5f, c.y - h * 0.5f, w, h, tint, false, alpha);
}

// ---------------------------------------------------------------------------
// The message (missing game data and the like)
// ---------------------------------------------------------------------------
std::mutex sMessageLock;
std::string sMessage;
unsigned sMessageRev = 0;
GLuint sMessageTex = 0;
unsigned sMessageBuilt = 0;
int sMessageW = 0, sMessageH = 0;

// The canvas follows the window's aspect at a 720-pixel height, so the text is
// never stretched on a phone or a tablet.
void CanvasSize(int winW, int winH, int* w, int* h) {
    const int height = 720;
    int width = (winW > 0 && winH > 0) ? int(double(height) * double(winW) / double(winH) + 0.5) : 1280;
    if (width < 720) width = 720;
    if (width > 1680) width = 1680;
    *w = width;
    *h = height;
}

void BuildMessage(unsigned rev, const std::string& text, int winW, int winH) {
    ui::initFonts();
    int w = 1280, h = 720;
    CanvasSize(winW, winH, &w, &h);
    const float pad = 48.0f * (float(w) / 1280.0f);
    ui::Canvas cv;
    cv.init(w, h);
    cv.roundRect(pad, pad, static_cast<float>(w) - pad, static_cast<float>(h) - pad, 26.0f,
                 ui::rgb(12, 18, 32, 0.95f));
    cv.roundRect(pad, pad, static_cast<float>(w) - pad, pad + 78.0f, 26.0f, ui::rgb(28, 44, 74, 0.98f));
    cv.text(pad + 40.0f, pad + 55.0f, ui::kFontLarge, "LUMA GALAXY", ui::rgb(255, 214, 110), 0);
    cv.textWrapped(pad + 40.0f, pad + 150.0f, static_cast<float>(w) - (pad + 40.0f) * 2.0f, 46.0f,
                   ui::kFontSmall, text.c_str(), ui::rgb(232, 238, 250));
    if (sMessageTex) glDeleteTextures(1, &sMessageTex);
    glGenTextures(1, &sMessageTex);
    glBindTexture(GL_TEXTURE_2D, sMessageTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, cv.px.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    sMessageBuilt = rev;
    sMessageW = w;
    sMessageH = h;
}

// FPS tile, baked with the same font when the number changes.
GLuint sFpsTex = 0;
int sFpsValue = -1;

// ---------------------------------------------------------------------------
// The installer screen: the same canvas as the message, but laid out from the
// window's aspect so it is never stretched, with real buttons.
// ---------------------------------------------------------------------------
GLuint sInstallTex = 0;
unsigned long long sInstallSig = 0;
int sInstallW = 0, sInstallH = 0;

void BuildInstaller(const InstallerUi& st, int cw, int ch, const InstallerRect* rects, int count,
                    const char* const* labels) {
    ui::initFonts();
    ui::Canvas cv;
    cv.init(cw, ch);

    // Night sky, like the pause menu's backdrop.
    for (int y = 0; y < ch; ++y) {
        const float t = static_cast<float>(y) / static_cast<float>(ch - 1 ? ch - 1 : 1);
        const uint32_t r = static_cast<uint32_t>(5 + 7 * t);
        const uint32_t g = static_cast<uint32_t>(10 + 14 * t);
        const uint32_t b = static_cast<uint32_t>(24 + 28 * t);
        const uint32_t c = 0xFF000000u | (b << 16) | (g << 8) | r;
        uint32_t* row = &cv.px[static_cast<size_t>(y) * cw];
        for (int x = 0; x < cw; ++x) row[x] = c;
    }

    const float mx = 44.0f;
    cv.roundRect(mx, 28.0f, static_cast<float>(cw) - mx, 96.0f, 18.0f, ui::rgb(28, 44, 74, 0.96f));
    cv.text(mx + 26.0f, 74.0f, ui::kFontLarge, st.title, ui::rgb(255, 214, 110));

    cv.text(mx + 8.0f, 158.0f, ui::kFontLarge, st.status, ui::rgb(255, 255, 255));
    cv.textWrapped(mx + 8.0f, 198.0f, static_cast<float>(cw) - (mx + 8.0f) * 2.0f, 34.0f, ui::kFontSmall,
                   st.detail, ui::rgb(214, 224, 240));

    if (st.percent >= 0) {
        const float by = (count > 0) ? rects[0].y0 - 46.0f : static_cast<float>(ch) - 150.0f;
        cv.roundRect(mx, by, static_cast<float>(cw) - mx, by + 22.0f, 11.0f, ui::rgb(30, 42, 64, 0.95f));
        const float fill = (static_cast<float>(cw) - mx * 2.0f) * static_cast<float>(st.percent) / 100.0f;
        if (fill > 0.0f) cv.roundRect(mx, by, mx + fill, by + 22.0f, 11.0f, ui::rgb(255, 176, 32));
        char percent[32];
        snprintf(percent, sizeof percent, "%d %%", st.percent);
        cv.text(static_cast<float>(cw) - mx, by - 12.0f, ui::kFontSmall, percent, ui::rgb(190, 200, 220), 2);
    }

    for (int i = 0; i < count; ++i) {
        const bool primary = (i == 0);
        const ui::Color fill = primary ? ui::rgb(255, 186, 40) : ui::rgb(48, 66, 98);
        cv.roundRect(rects[i].x0, rects[i].y0, rects[i].x1, rects[i].y1, 16.0f, fill);
        const float baseline = (rects[i].y0 + rects[i].y1) * 0.5f + 12.0f;
        cv.text((rects[i].x0 + rects[i].x1) * 0.5f, baseline, ui::kFontLarge, labels[i],
                primary ? ui::rgb(24, 20, 10) : ui::rgb(235, 240, 250), 1);
    }

    if (sInstallTex) glDeleteTextures(1, &sInstallTex);
    glGenTextures(1, &sInstallTex);
    glBindTexture(GL_TEXTURE_2D, sInstallTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, cw, ch, 0, GL_RGBA, GL_UNSIGNED_BYTE, cv.px.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    sInstallW = cw;
    sInstallH = ch;
}

void DrawInstallerScreen(int winW, int winH) {
    InstallerUi st{};
    android_install_ui(&st);

    float cw = 1280.0f, ch = 720.0f;
    InstallerRect rects[4] = {};
    const int count = android_install_layout(st.page, static_cast<float>(winW), static_cast<float>(winH), &cw, &ch,
                                             rects, 4);
    const char* labels[4] = {};
    android_install_labels(st.page, labels, 4);

    const unsigned long long sig = (static_cast<unsigned long long>(st.rev) << 20) ^
                                   (static_cast<unsigned long long>(st.percent + 1) << 8) ^
                                   static_cast<unsigned long long>(winW) * 31u ^
                                   static_cast<unsigned long long>(winH);
    if (!sInstallTex || sig != sInstallSig) {
        BuildInstaller(st, static_cast<int>(cw), static_cast<int>(ch), rects, count, labels);
        sInstallSig = sig;
    }
    if (sInstallTex) DrawTex(sInstallTex, 0.0f, 0.0f, static_cast<float>(winW), static_cast<float>(winH), 1.0f);
}

void BuildFps(int fps) {
    ui::initFonts();
    char line[32];
    snprintf(line, sizeof line, "FPS %d", fps);
    const int w = 240, h = 64;
    ui::Canvas cv;
    cv.init(w, h);
    cv.roundRect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 14.0f, ui::rgb(8, 12, 22, 0.62f));
    cv.text(18.0f, 45.0f, ui::kFontLarge, line, ui::rgb(255, 255, 255));
    if (sFpsTex) glDeleteTextures(1, &sFpsTex);
    glGenTextures(1, &sFpsTex);
    glBindTexture(GL_TEXTURE_2D, sFpsTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, cv.px.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    sFpsValue = fps;
}

}  // namespace

// ---------------------------------------------------------------------------
// The input side (activity thread)
// ---------------------------------------------------------------------------
void android_touch_init(AAssetManager* assets, int width, int height) {
    sAssets = assets;
    android_touch_resize(width, height);
}

void android_touch_resize(int width, int height) {
    if (width > 0 && height > 0) {
        sWidth = width;
        sHeight = height;
    }
}

void android_touch_event(int action, int pointerId, float x, float y) {
    if (sWidth <= 0 || sHeight <= 0) return;
    const Layout l = MakeLayout(static_cast<float>(sWidth), static_cast<float>(sHeight));

    if (action == TOUCH_CANCEL) {
        android_touch_release_all();
        return;
    }

    if (android_install_screen_active()) {
        android_install_touch(action, x, y, sWidth, sHeight);
        return;
    }

    Finger* finger = nullptr;
    for (Finger& f : sFingers) {
        if (f.id == pointerId) {
            finger = &f;
            break;
        }
    }

    if (port_options_touch_fullscreen() != 0) {
        // The full-screen Touch overlay submenu owns the screen. A touch on one of
        // the real-size controls being shown drags that control (no button press);
        // a touch anywhere else aims the star pointer and latches a click for the
        // panel's rows, arrows and Volver pill.
        if (sWidth <= 0 || sHeight <= 0) return;
        if (action == TOUCH_DOWN) {
            if (!finger) {
                for (Finger& f : sFingers) {
                    if (f.id < 0) {
                        finger = &f;
                        break;
                    }
                }
            }
            if (!finger) return;
            finger->id = pointerId;
            finger->downX = x;
            finger->downY = y;
            const int hit = HitTestNearest(l, x, y);
            if (hit != CTL_SCREEN) {
                PortTouchOverlay o{};
                port_touch_overlay_get(&o);
                PartOffsets(o, hit, &finger->startOffX, &finger->startOffY);
                finger->control = hit;
                finger->held = false;
                if (sEditorDrags == 0) port_touch_overlay_set_dragging(1);
                ++sEditorDrags;
            } else {
                finger->control = CTL_SCREEN;
                finger->held = true;
                RaiseHold(CTL_SCREEN, 1);
                SetPointer(x, y);
                sPointerPress.store(1);
            }
        } else if (!finger) {
            return;
        } else if (action == TOUCH_MOVE) {
            if (finger->control == CTL_SCREEN) {
                SetPointer(x, y);
            } else if (finger->control != CTL_NONE) {
                const float shortSide = static_cast<float>(sHeight);
                PortTouchOverlay o{};
                port_touch_overlay_get(&o);
                const int nx = finger->startOffX +
                               static_cast<int>(lroundf((x - finger->downX) / shortSide * 1000.0f));
                const int ny = finger->startOffY +
                               static_cast<int>(lroundf((y - finger->downY) / shortSide * 1000.0f));
                SetPartOffsets(o, finger->control, nx, ny);
                port_touch_overlay_set(&o);
            }
        } else if (action == TOUCH_UP) {
            if (finger->held) {
                RaiseHold(finger->control, -1);
            } else if (finger->control != CTL_NONE && finger->control != CTL_SCREEN) {
                if (sEditorDrags > 0) --sEditorDrags;
                if (sEditorDrags == 0) port_touch_overlay_set_dragging(0);
            }
            finger->id = -1;
            finger->control = CTL_NONE;
            finger->held = false;
        }
        return;
    }
    // Leaving the editor with a finger still down must not leave the drag latch set.
    if (sEditorDrags != 0) {
        sEditorDrags = 0;
        port_touch_overlay_set_dragging(0);
    }

    if (action == TOUCH_DOWN) {
        if (!finger) {
            for (Finger& f : sFingers) {
                if (f.id < 0) {
                    finger = &f;
                    break;
                }
            }
        }
        if (!finger) return;
        finger->id = pointerId;
        finger->control = HitTest(l, x, y);
        finger->held = true;
        RaiseHold(finger->control, 1);
        if (finger->control == CTL_JOY) {
            SetStickFromJoy(l, x, y);
        } else if (finger->control == CTL_DPAD) {
            sDpadDir.store(DpadDirection(l, x, y));
        } else if (finger->control == CTL_SCREEN) {
            SetPointer(x, y);
            // A touch on the picture is the desktop's left mouse button for the
            // Options panel's pointer click latch; it does not press B.
            sPointerPress.store(1);
        }
        return;
    }

    if (!finger) return;

    if (action == TOUCH_MOVE) {
        if (finger->control == CTL_JOY) {
            SetStickFromJoy(l, x, y);
        } else if (finger->control == CTL_DPAD) {
            sDpadDir.store(DpadDirection(l, x, y));
        } else if (finger->control == CTL_SCREEN) {
            SetPointer(x, y);
        }
        return;
    }

    if (action == TOUCH_UP) {
        if (finger->held) RaiseHold(finger->control, -1);
        if (finger->control == CTL_JOY) {
            sStickXQ.store(0);
            sStickYQ.store(0);
        } else if (finger->control == CTL_DPAD) {
            sDpadDir.store(0);
        }
        finger->id = -1;
        finger->control = CTL_NONE;
        finger->held = false;
    }
}

void android_touch_release_all(void) {
    for (Finger& f : sFingers) {
        if (f.id >= 0 && f.held) {
            RaiseHold(f.control, -1);
        }
        f.id = -1;
        f.control = CTL_NONE;
        f.held = false;
    }
    if (sEditorDrags != 0) {
        sEditorDrags = 0;
        port_touch_overlay_set_dragging(0);
    }
    sStickXQ.store(0);
    sStickYQ.store(0);
    sDpadDir.store(0);
}

PortPadState android_touch_sample(float deltaSeconds) {
    PortPadState pad{};
    pad.connected = 1;
    pad.pointerValid = 1;
    pad.pointerDist = 1.0f;

    if (sHold[CTL_A].load()) pad.buttons |= 0x0800;
    if (sHold[CTL_B].load()) pad.buttons |= 0x0400;
    if (sHold[CTL_C].load()) pad.buttons |= 0x4000;
    if (sHold[CTL_Z].load()) pad.buttons |= 0x2000;
    if (sHold[CTL_START].load()) pad.buttons |= 0x0010;
    pad.buttons |= static_cast<uint32_t>(sDpadDir.load());

    // A finger on the picture only moves the pointer; B is the dedicated touch
    // button (CTL_B, 0x0400). The title screen's "press A and B" also accepts a
    // touch of the picture (port_title_confirm reads `touched`).
    pad.touched = sHold[CTL_SCREEN].load() > 0 ? 1 : 0;

    float stickX = static_cast<float>(sStickXQ.load()) / 10000.0f;
    float stickY = static_cast<float>(sStickYQ.load()) / 10000.0f;
    if (fabsf(stickX) < 0.06f) stickX = 0.0f;
    if (fabsf(stickY) < 0.06f) stickY = 0.0f;

    // Spin is a shake of the remote.
    if (sHold[CTL_SPIN].load()) {
        pad.accX = 0.0f;
        pad.accY = 0.0f;
        pad.accZ = 2.5f;
    }

    pad.stickX = stickX;
    pad.stickY = stickY;

    // Tilt levels (Star Ball, ray surfing) steer from the stick, as on the
    // desktop host, which has no motion sensor either. Full stick leans the
    // remote far enough that the ray tutorial's turn lessons (which want
    // |accel.x| >= 0.65, i.e. more than 40 degrees of lean) pass well before
    // the rim: at 0.65 they only passed on a perfectly horizontal, perfectly
    // full deflection, which a thumb on the stick never holds. The lean vector
    // is kept at most unit length so diagonals are clamped to the rim.
    if (port_input_tilt_active()) {
        const float kFullLean = 0.95f;
        float tiltX = stickX * kFullLean, tiltZ = stickY * kFullLean;
        const float lean2 = tiltX * tiltX + tiltZ * tiltZ;
        if (lean2 > 1.0f) {
            const float s = 1.0f / sqrtf(lean2);
            tiltX *= s;
            tiltZ *= s;
        }
        pad.tilted = 1;
        pad.downX = tiltX;
        pad.downZ = tiltZ;
        pad.downY = -sqrtf(fmaxf(0.0f, 1.0f - (tiltX * tiltX + tiltZ * tiltZ)));
        port::tilt::Scale(pad.downX, pad.downY, pad.downZ, port::tilt::Percent());
        pad.stickX = pad.stickY = 0.0f;
    }

    pad.pointerX = sPointerX.load();
    pad.pointerY = sPointerY.load();
    return pad;
}

extern "C" int win_pointer_pressed(void) {
    return sPointerPress.exchange(0) ? 1 : 0;
}

// platform/src/port/pause_icons.cpp: the star pointer in normalized coordinates
// (x right, y down, both -1..1), the same convention as the desktop host.
extern "C" int port_pointer_norm(float* x, float* y) {
    if (x) *x = sPointerX.load();
    if (y) *y = sPointerY.load();
    return 1;
}

// ---------------------------------------------------------------------------
// The overlay (render thread)
// ---------------------------------------------------------------------------
void android_touch_set_message(const char* text) {
    std::lock_guard<std::mutex> lock(sMessageLock);
    sMessage = text ? text : "";
    ++sMessageRev;
}

int android_touch_has_message(void) {
    std::lock_guard<std::mutex> lock(sMessageLock);
    return !sMessage.empty();
}

void android_touch_draw(int winW, int winH, int controls, int showFps, int fps) {
    if (winW <= 0 || winH <= 0) return;
    if (!sGlReady && !InitGl()) return;

    sDrawW = winW;
    sDrawH = winH;

    // Save every piece of GL state this overlay changes. The present hook runs
    // between the game's passes (PresentEdgeAA/PresentCharaAA leave the viewport
    // on the last HUD/character rectangle), so the overlay must draw with the
    // whole window as its viewport and put the context back as it found it.
    GLint prevProgram = 0, prevArrayBuf = 0, prevTex = 0, prevActive = GL_TEXTURE0;
    GLint prevViewport[4] = {0, 0, 0, 0};
    GLint prevUnpack = 4;
    GLint prevBlendSrcRgb = GL_ONE, prevBlendDstRgb = GL_ZERO;
    GLint prevBlendSrcAlpha = GL_ONE, prevBlendDstAlpha = GL_ZERO;
    GLint prevBlendEqRgb = GL_FUNC_ADD, prevBlendEqAlpha = GL_FUNC_ADD;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpack);
    glGetIntegerv(GL_BLEND_SRC_RGB, &prevBlendSrcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &prevBlendDstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prevBlendSrcAlpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prevBlendDstAlpha);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &prevBlendEqRgb);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &prevBlendEqAlpha);
    GLboolean prevBlend = glIsEnabled(GL_BLEND);
    GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean prevDepthTest = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prevCull = glIsEnabled(GL_CULL_FACE);
    GLboolean prevDepthMask = GL_TRUE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
    // The game's cached GL state expects the attribute arrays it enabled to stay
    // enabled: save their state and put it back instead of disabling them.
    const GLuint posAttr = static_cast<GLuint>(sPosAttr), uvAttr = static_cast<GLuint>(sUvAttr);
    GLint prevPosEnabled = 0, prevUvEnabled = 0;
    glGetVertexAttribiv(posAttr, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &prevPosEnabled);
    glGetVertexAttribiv(uvAttr, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &prevUvEnabled);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);

    glViewport(0, 0, winW, winH);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(sProgram);

    // The message first: when it is up it replaces the controls.
    std::string message;
    unsigned rev = 0;
    {
        std::lock_guard<std::mutex> lock(sMessageLock);
        message = sMessage;
        rev = sMessageRev;
    }

    const bool installer = android_install_screen_active();
    if (installer) {
        DrawInstallerScreen(winW, winH);
    } else if (!message.empty()) {
        if (rev != sMessageBuilt || !sMessageTex) BuildMessage(rev, message, winW, winH);
        if (sMessageTex) {
            DrawTex(sMessageTex, 0.0f, 0.0f, static_cast<float>(winW), static_cast<float>(winH), 1.0f);
        }
    } else if (controls) {
        // In the Touch overlay editor the real overlay is drawn full-size exactly as in play (full opacity, no pressed
        // states) so its controls can be dragged on top of the Options page; otherwise it is the normal on-screen pad.
        const bool editor = port_options_touch_fullscreen() != 0;
        const Layout l = MakeLayout(static_cast<float>(winW), static_cast<float>(winH));
        auto pressed = [editor](int c) {
            return !editor && c > CTL_NONE && c < CTL_COUNT && sHold[c].load() > 0;
        };
        PortTouchOverlay settings{};
        port_touch_overlay_get(&settings);
        const float alpha = editor ? 1.0f : static_cast<float>(settings.opacity) / 100.0f;

        for (Art& a : sArt) LoadArt(a);

        // The stick's knob follows the finger while the base stays put.
        const float sx = editor ? 0.0f : static_cast<float>(sStickXQ.load()) / 10000.0f;
        const float sy = editor ? 0.0f : static_cast<float>(sStickYQ.load()) / 10000.0f;
        Circle knob = l.stick;
        knob.x += sx * l.travel;
        knob.y -= sy * l.travel;

        DrawArt(ART_JOYBASE, l.joy, 1.0f, 1.0f, alpha);
        DrawArt(ART_STICK, knob, 1.0f, 1.0f, alpha);

        int dir = editor ? 0 : sDpadDir.load();
        const float dpadScale = dir ? 0.94f : 1.0f;
        DrawArt(ART_DPAD, l.dpad, dpadScale, dir ? 0.82f : 1.0f, alpha);

        DrawArt(ART_A, l.a, pressed(CTL_A) ? 0.92f : 1.0f, pressed(CTL_A) ? 0.80f : 1.0f, alpha);
        DrawArt(ART_B, l.b, pressed(CTL_B) ? 0.92f : 1.0f, pressed(CTL_B) ? 0.80f : 1.0f, alpha);
        DrawArt(ART_C, l.c, pressed(CTL_C) ? 0.92f : 1.0f, pressed(CTL_C) ? 0.80f : 1.0f, alpha);
        DrawArt(ART_Z, l.z, pressed(CTL_Z) ? 0.92f : 1.0f, pressed(CTL_Z) ? 0.80f : 1.0f, alpha);
        DrawArt(ART_SPIN, l.spin, pressed(CTL_SPIN) ? 0.92f : 1.0f, pressed(CTL_SPIN) ? 0.80f : 1.0f, alpha);
        DrawArt(ART_START, l.start, pressed(CTL_START) ? 0.92f : 1.0f, pressed(CTL_START) ? 0.80f : 1.0f, alpha);
    }

    if (showFps && !installer) {
        if (fps != sFpsValue || !sFpsTex) BuildFps(fps);
        if (sFpsTex) {
            const float s = static_cast<float>(winH) * 0.00095f;
            DrawTex(sFpsTex, static_cast<float>(winW) * 0.012f, static_cast<float>(winH) * 0.014f,
                    240.0f * s * 2.2f, 64.0f * s * 2.2f, 1.0f);
        }
    }

    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevArrayBuf));
    if (prevPosEnabled) glEnableVertexAttribArray(posAttr); else glDisableVertexAttribArray(posAttr);
    if (prevUvEnabled) glEnableVertexAttribArray(uvAttr); else glDisableVertexAttribArray(uvAttr);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
    glActiveTexture(static_cast<GLenum>(prevActive));
    glUseProgram(static_cast<GLuint>(prevProgram));
    glBlendFuncSeparate(static_cast<GLenum>(prevBlendSrcRgb), static_cast<GLenum>(prevBlendDstRgb),
                        static_cast<GLenum>(prevBlendSrcAlpha), static_cast<GLenum>(prevBlendDstAlpha));
    glBlendEquationSeparate(static_cast<GLenum>(prevBlendEqRgb), static_cast<GLenum>(prevBlendEqAlpha));
    if (!prevBlend) glDisable(GL_BLEND);
    if (prevDepthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prevCull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (prevScissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    glDepthMask(prevDepthMask);
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpack);
}
