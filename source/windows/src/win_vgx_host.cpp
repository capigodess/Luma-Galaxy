// The vgx host on Windows: an EGL context through ANGLE (D3D11) on the SDL
// window's HWND, plus the present hook that shows the finished EFB the way the
// Vita host does: edge smoothing, the sharpened upscale, the character AA,
// then a real swap, and the EFB bound again for the back end's next clear.
#include "vgx_cmd.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>

#include "port/screen_aspect.h"
#include "win_window.h"

// The port's log (platform/src/os/os_alarm.cpp), as the other vgx sources
// declare it: the renderer also builds without one (host tests).
extern "C" void port_log(const char* fmt, ...) __attribute__((weak));

// A crash-proof trace of the context set-up: the port's log goes through the
// CRT's buffered FILE, so a fast-fail (0xC0000409) loses the line in flight.
// One unbuffered write per line, in logs/vgx-win.log beside the executable.
namespace {
void WinTrace(const char* fmt, ...) {
    char body[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(body, sizeof(body), fmt, args);
    va_end(args);
    char line[4160];
    const int n = snprintf(line, sizeof(line), "%s\r\n", body);
    if (n <= 0) return;
    HANDLE file = CreateFileW(L"logs\\vgx-win.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SetFilePointer(file, 0, nullptr, FILE_END);
    DWORD written = 0;
    WriteFile(file, line, static_cast<DWORD>(n), &written, nullptr);
    CloseHandle(file);
}
}  // namespace

// The port's back end declares these itself: GLES2 headers stop at 2.0.
extern "C" void glBlitFramebuffer(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
const GLenum kGlReadFramebuffer = 0x8CA8, kGlDrawFramebuffer = 0x8CA9;  // GL_READ_FRAMEBUFFER, GL_DRAW_FRAMEBUFFER

namespace {

EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLSurface g_surf = EGL_NO_SURFACE;
EGLContext g_ctx = EGL_NO_CONTEXT;
int g_suffW = 0, g_suffH = 0;
unsigned long long g_presented = 0;
bool g_hookImpossible = false;
// The options menu: the FPS counter's switch (-1: follow GXV_FPS_OVERLAY) and the picture-rate cap (30 or 60; 30 shows
// every other display copy, 60 is the game's own clock). Read on the render thread, set from the game thread.
std::atomic<int> g_fpsOverlay{-1};
std::atomic<int> g_fpsLimit{0};

// Where the present's wall time goes, logged with every 600th present: the
// window clear, the display copy (and the overlay), the swap (which waits for
// the GPU to finish the picture and for a buffer to present).
uint64_t g_presTicks[3] = {0, 0, 0};
uint64_t g_presSamples = 0;
inline uint64_t QpcNow() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<uint64_t>(t.QuadPart);
}

// The picture fills the window at its effective aspect (port_screen_aspect():
// 16:9 or wider, Hor+). On ultrawide displays the game widens its camera and
// layout instead of stretching, so the picture covers the whole width; only a
// window narrower than 16:9 gets black bars (above and below the picture).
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

// ---------------------------------------------------------------------------
// FPS counter: a small GDI-rendered "FPS n" tile drawn over the picture.  The
// text is re-rendered only when the number changes (twice a second); the tile
// is one textured quad, so the overlay costs a draw call a frame.
// ---------------------------------------------------------------------------
constexpr int kFpsTileW = 216;
constexpr int kFpsTileH = 44;
GLuint g_fpsProgram = 0;
GLuint g_fpsTexture = 0;
GLuint g_fpsBuffer = 0;
GLint g_fpsPosAttr = -1, g_fpsUvAttr = -1, g_fpsTexUniform = -1;
bool g_fpsReady = false, g_fpsTried = false;
HDC g_fpsDC = nullptr;
HBITMAP g_fpsBitmap = nullptr;
HFONT g_fpsFont = nullptr;
void* g_fpsBits = nullptr;
std::vector<unsigned char> g_fpsPixels;
char g_fpsLine1[80] = "FPS --";
char g_fpsLine2[80] = "CPU --  GPU --";
bool g_fpsWarn = false;

// ---- the counters -----------------------------------------------------------------
// The present rate is measured over one second of real presents, and the longest
// gap between two presents of that second is kept: a 250 ms hitch shows as
// "250ms!" even when the second's average still rounds to 60.
double g_qpcMs = 1.0 / 1000.0;      // ms per QueryPerformanceCounter tick
uint64_t g_statWindowStart = 0;     // QPC tick of the current window
uint64_t g_statLastPresent = 0;     // QPC tick of the previous present
unsigned g_statFrames = 0;
double g_statMaxMs = 0.0;
unsigned g_cpuCores = 1;
uint64_t g_cpuPrevWall = 0;         // QPC ticks
uint64_t g_cpuPrevProc = 0;         // 100 ns of process CPU time
int g_cpuPercent = -1;
int g_ramMb = -1;
int g_gpuPercent = -1;

// GPU load from the "GPU Engine" performance counters (the same source Task
// Manager uses): the busiest engine this process ran on, in percent.
struct GpuQuery {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER counter = nullptr;
    bool tried = false;
    double last = -1.0;
    std::vector<unsigned char> buffer;
};
GpuQuery g_gpuQuery;
// The busiest engines this process ran on, for the log ("3D 90%, Copy 12%").
struct GpuEngine { char name[24]; double pct; };
GpuEngine g_gpuTop[3] = {{"", -1.0}, {"", -1.0}, {"", -1.0}};

// "pid_1234_phys_0_eng_0_engtype_3D" -> "3D"
void GpuEngineName(const wchar_t* full, char* out, size_t outSize) {
    const wchar_t* tail = full ? wcsstr(full, L"engtype_") : nullptr;
    if (tail) tail += 8;
    else if (full) {
        tail = wcsrchr(full, L'_');
        tail = tail ? tail + 1 : full;
    } else {
        tail = L"?";
    }
    size_t i = 0;
    for (; tail[i] && i + 1 < outSize; ++i) out[i] = tail[i] < 128 ? static_cast<char>(tail[i]) : '?';
    out[i] = '\0';
}

int SampleGpuPercent() {
    if (!g_gpuQuery.tried) {
        g_gpuQuery.tried = true;
        if (PdhOpenQueryW(nullptr, 0, &g_gpuQuery.query) != ERROR_SUCCESS) {
            g_gpuQuery.query = nullptr;
            return -1;
        }
        if (PdhAddEnglishCounterW(g_gpuQuery.query, L"\\GPU Engine(*)\\Utilization Percentage", 0,
                                  &g_gpuQuery.counter) != ERROR_SUCCESS) {
            PdhCloseQuery(g_gpuQuery.query);
            g_gpuQuery.query = nullptr;
            g_gpuQuery.counter = nullptr;
            return -1;
        }
        PdhCollectQueryData(g_gpuQuery.query);  // (this first sample is only a baseline)
        return -1;
    }
    if (!g_gpuQuery.query || !g_gpuQuery.counter) return -1;
    if (PdhCollectQueryData(g_gpuQuery.query) != ERROR_SUCCESS) return -1;
    DWORD size = 0, count = 0;
    PDH_STATUS status = PdhGetFormattedCounterArrayW(g_gpuQuery.counter, PDH_FMT_DOUBLE, &size, &count, nullptr);
    if (status != PDH_MORE_DATA || size == 0)
        return g_gpuQuery.last < 0.0 ? -1 : static_cast<int>(g_gpuQuery.last + 0.5);
    g_gpuQuery.buffer.resize(size);
    status = PdhGetFormattedCounterArrayW(g_gpuQuery.counter, PDH_FMT_DOUBLE, &size, &count,
                                          reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(g_gpuQuery.buffer.data()));
    if (status != ERROR_SUCCESS) return -1;
    wchar_t tag[40];
    swprintf(tag, 40, L"pid_%lu_", GetCurrentProcessId());
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(g_gpuQuery.buffer.data());
    GpuEngine top[3] = {{"", -1.0}, {"", -1.0}, {"", -1.0}};
    for (DWORD i = 0; i < count; ++i) {
        if (!items[i].szName || !wcsstr(items[i].szName, tag)) continue;
        if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
        const double v = items[i].FmtValue.doubleValue;
        for (int s = 0; s < 3; ++s) {
            if (v > top[s].pct) {
                for (int m = 2; m > s; --m) top[m] = top[m - 1];
                top[s].pct = v;
                GpuEngineName(items[i].szName, top[s].name, sizeof top[s].name);
                break;
            }
        }
    }
    for (int s = 0; s < 3; ++s) g_gpuTop[s] = top[s];
    g_gpuQuery.last = top[0].pct;
    return static_cast<int>(top[0].pct + 0.5);
}

uint64_t FileTimeTo100ns(const FILETIME& t) {
    return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}

void SampleProcessCounters() {
    PROCESS_MEMORY_COUNTERS mem = {};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &mem, sizeof mem))
        g_ramMb = static_cast<int>((mem.WorkingSetSize + (1u << 19)) >> 20);

    FILETIME creation, exit, kernel, user;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        const uint64_t proc = FileTimeTo100ns(kernel) + FileTimeTo100ns(user);
        const uint64_t wall = static_cast<uint64_t>(now.QuadPart);
        if (g_cpuPrevWall && wall > g_cpuPrevWall) {
            const double wallMs = static_cast<double>(wall - g_cpuPrevWall) * g_qpcMs;
            const double cpuMs = static_cast<double>(proc - g_cpuPrevProc) / 10000.0;
            const double pct = wallMs > 1.0 ? cpuMs * 100.0 / (wallMs * g_cpuCores) : 0.0;
            g_cpuPercent = static_cast<int>(std::min(999.0, pct + 0.5));
        }
        g_cpuPrevWall = wall;
        g_cpuPrevProc = proc;
    }
    g_gpuPercent = SampleGpuPercent();
}

GLuint CompileFpsShader(GLenum type, const char* source) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint compiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char log[512];
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        if (port_log) port_log("[vgx-win] fps overlay shader: %s", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

void RenderStatsTile() {
    if (!g_fpsBits) return;
    unsigned char* base = static_cast<unsigned char*>(g_fpsBits);
    for (int i = 0; i < kFpsTileW * kFpsTileH; ++i) {
        // BGRA, premultiplied by nothing: a black box at 40% alpha.
        base[i * 4 + 0] = 0;
        base[i * 4 + 1] = 0;
        base[i * 4 + 2] = 0;
        base[i * 4 + 3] = 0x66;
    }
    // The FPS line turns red when the second had a hitch (a frame of 40 ms or
    // more), so a stutter is visible even if the average still reads 60.
    SetTextColor(g_fpsDC, g_fpsWarn ? 0x0000FF : 0x00FFFFFF);
    TextOutA(g_fpsDC, 6, 2, g_fpsLine1, static_cast<int>(std::strlen(g_fpsLine1)));
    SetTextColor(g_fpsDC, 0x00FFFFFF);
    TextOutA(g_fpsDC, 6, 22, g_fpsLine2, static_cast<int>(std::strlen(g_fpsLine2)));

    unsigned char* out = g_fpsPixels.data();
    for (int i = 0; i < kFpsTileW * kFpsTileH; ++i) {
        const unsigned char b = base[i * 4 + 0];
        const unsigned char g = base[i * 4 + 1];
        const unsigned char r = base[i * 4 + 2];
        const unsigned char a = base[i * 4 + 3];
        const unsigned char cov = std::max(r, std::max(g, b));
        if (cov) {
            // Glyph (GDI antialiasing leaves the alpha alone): the coverage is
            // the brightest channel, the face keeps the drawn colour.  The
            // texture is RGBA, the GDI bitmap BGRA.
            if (r >= g && r >= b) {
                out[i * 4 + 0] = 255;  // red warning text
                out[i * 4 + 1] = 0;
                out[i * 4 + 2] = 0;
            } else {
                out[i * 4 + 0] = 255;
                out[i * 4 + 1] = 255;
                out[i * 4 + 2] = 255;
            }
            out[i * 4 + 3] = cov > a ? cov : a;
        } else {
            out[i * 4 + 0] = r;
            out[i * 4 + 1] = g;
            out[i * 4 + 2] = b;
            out[i * 4 + 3] = a;
        }
    }

    GLint unpack = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack);
    glBindTexture(GL_TEXTURE_2D, g_fpsTexture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kFpsTileW, kFpsTileH, GL_RGBA, GL_UNSIGNED_BYTE,
                    g_fpsPixels.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, unpack);
}

void InitFpsOverlay() {
    if (g_fpsTried) return;
    g_fpsTried = true;

    static const char* kVertex =
        "attribute vec2 aPos;\n"
        "attribute vec2 aUV;\n"
        "varying vec2 vUV;\n"
        "void main() { vUV = aUV; gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    static const char* kFragment =
        "precision mediump float;\n"
        "varying vec2 vUV;\n"
        "uniform sampler2D uTex;\n"
        "void main() { gl_FragColor = texture2D(uTex, vUV); }\n";
    const GLuint vs = CompileFpsShader(GL_VERTEX_SHADER, kVertex);
    const GLuint fs = CompileFpsShader(GL_FRAGMENT_SHADER, kFragment);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return;
    }
    g_fpsProgram = glCreateProgram();
    glAttachShader(g_fpsProgram, vs);
    glAttachShader(g_fpsProgram, fs);
    glBindAttribLocation(g_fpsProgram, 0, "aPos");
    glBindAttribLocation(g_fpsProgram, 1, "aUV");
    glLinkProgram(g_fpsProgram);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(g_fpsProgram, GL_LINK_STATUS, &linked);
    if (!linked) {
        if (port_log) port_log("[vgx-win] fps overlay program did not link");
        glDeleteProgram(g_fpsProgram);
        g_fpsProgram = 0;
        return;
    }
    g_fpsPosAttr = 0;
    g_fpsUvAttr = 1;
    g_fpsTexUniform = glGetUniformLocation(g_fpsProgram, "uTex");
    glGenBuffers(1, &g_fpsBuffer);
    glGenTextures(1, &g_fpsTexture);
    glBindTexture(GL_TEXTURE_2D, g_fpsTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kFpsTileW, kFpsTileH, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 nullptr);

    // The tile's pixels come from GDI: a native font, no font asset.
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = kFpsTileW;
    info.bmiHeader.biHeight = -kFpsTileH;  // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    g_fpsDC = CreateCompatibleDC(nullptr);
    g_fpsBitmap = CreateDIBSection(g_fpsDC, &info, DIB_RGB_COLORS, &g_fpsBits, nullptr, 0);
    if (!g_fpsDC || !g_fpsBitmap || !g_fpsBits) return;
    SelectObject(g_fpsDC, g_fpsBitmap);
    g_fpsFont = CreateFontW(-14, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                            DEFAULT_PITCH | FF_DONTCARE, L"Consolas");
    if (g_fpsFont) SelectObject(g_fpsDC, g_fpsFont);
    SetBkMode(g_fpsDC, TRANSPARENT);
    SetTextColor(g_fpsDC, 0x00FFFFFF);  // white (win_port.h undefines RGB)
    g_fpsPixels.resize(kFpsTileW * kFpsTileH * 4);

    LARGE_INTEGER freq;
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0)
        g_qpcMs = 1000.0 / static_cast<double>(freq.QuadPart);
    SYSTEM_INFO sysInfo;
    GetSystemInfo(&sysInfo);
    g_cpuCores = sysInfo.dwNumberOfProcessors ? sysInfo.dwNumberOfProcessors : 1;

    g_fpsReady = true;
    RenderStatsTile();
}

void DrawFpsOverlay(int winW, int winH) {
    const int menuSwitch = g_fpsOverlay.load(std::memory_order_relaxed);
    if (menuSwitch == 0) return;
    if (menuSwitch < 0) {
        const char* env = std::getenv("GXV_FPS_OVERLAY");
        if (env && env[0] == '0') return;
    }
    if (!g_fpsReady) InitFpsOverlay();
    if (!g_fpsReady || winW <= 0 || winH <= 0) return;

    // Only frames whose draws actually ran count: with GXV_SKIP_BEHIND the back end keeps presenting the
    // previous EFB for the frames it cannot draw in time, and counting those repeats would pin the meter at
    // the present rate (60) while the picture really updates at the drawing rate.
    if (!vgx::backend::SkipDraws()) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const uint64_t tick = static_cast<uint64_t>(now.QuadPart);
        if (g_statLastPresent && tick > g_statLastPresent) {
            const double gap = static_cast<double>(tick - g_statLastPresent) * g_qpcMs;
            if (gap > g_statMaxMs) g_statMaxMs = gap;
        }
        g_statLastPresent = tick;
        if (!g_statWindowStart) g_statWindowStart = tick;
        ++g_statFrames;
        const double elapsedMs = static_cast<double>(tick - g_statWindowStart) * g_qpcMs;
        if (elapsedMs >= 1000.0) {
            // The drawn frames in the window, not a rounded guess: time the back end spent skipping
            // stretches the window, so the rate drops with it.
            const int fps = static_cast<int>(g_statFrames * 1000.0 / elapsedMs + 0.5);
            const double avgMs = elapsedMs / static_cast<double>(g_statFrames);
            const bool hitch = g_statMaxMs >= 40.0;
            SampleProcessCounters();
            // The same numbers in logs/game.log, so a hitch or a hot scene can be
            // found in time order (the overlay only shows the current second).
            if (port_log)
                port_log("[stats] %d fps, %.1f ms a picture (worst %.1f), RAM %d MiB, CPU %d%%, GPU %d%% "
                         "(%.0f %s, %.0f %s, %.0f %s)",
                         fps, avgMs, g_statMaxMs, g_ramMb, g_cpuPercent, g_gpuPercent,
                         g_gpuTop[0].pct, g_gpuTop[0].name, g_gpuTop[1].pct, g_gpuTop[1].name,
                         g_gpuTop[2].pct, g_gpuTop[2].name);

            char rate[40];
            if (hitch)
                std::snprintf(rate, sizeof(rate), "FPS %d  %dms!", fps, static_cast<int>(g_statMaxMs + 0.5));
            else
                std::snprintf(rate, sizeof(rate), "FPS %d  %dms", fps, static_cast<int>(avgMs + 0.5));
            char line1[80];
            if (g_ramMb >= 0) std::snprintf(line1, sizeof(line1), "%s  RAM %dM", rate, g_ramMb);
            else std::snprintf(line1, sizeof(line1), "%s  RAM --", rate);
            char line2[80];
            if (g_cpuPercent >= 0 && g_gpuPercent >= 0)
                std::snprintf(line2, sizeof(line2), "CPU %d%%  GPU %d%%", g_cpuPercent, g_gpuPercent);
            else if (g_cpuPercent >= 0)
                std::snprintf(line2, sizeof(line2), "CPU %d%%  GPU --", g_cpuPercent);
            else
                std::snprintf(line2, sizeof(line2), "CPU --  GPU --");

            if (std::strcmp(line1, g_fpsLine1) != 0 || std::strcmp(line2, g_fpsLine2) != 0 || hitch != g_fpsWarn) {
                std::snprintf(g_fpsLine1, sizeof(g_fpsLine1), "%s", line1);
                std::snprintf(g_fpsLine2, sizeof(g_fpsLine2), "%s", line2);
                g_fpsWarn = hitch;
                RenderStatsTile();
            }
            g_statWindowStart = tick;
            g_statFrames = 0;
            g_statMaxMs = 0.0;
        }
    }

    const float scale = std::max(1.0f, static_cast<float>(winH) / 720.0f);
    const float x0 = 8.0f * scale, y0 = 8.0f * scale;
    const float x1 = x0 + kFpsTileW * scale, y1 = y0 + kFpsTileH * scale;
    const float left = x0 / winW * 2.0f - 1.0f;
    const float right = x1 / winW * 2.0f - 1.0f;
    const float top = 1.0f - y0 / winH * 2.0f;
    const float bottom = 1.0f - y1 / winH * 2.0f;
    const float vertices[] = {
        left, top,    0.0f, 0.0f,
        right, top,   1.0f, 0.0f,
        left, bottom, 0.0f, 1.0f,
        right, bottom, 1.0f, 1.0f,
    };

    // The whole window: the edge-smoothing pass leaves the viewport on its last HUD rectangle, and the tile would then be drawn
    // inside that rectangle (over the HUD's text and the pointer) instead of at the top-left corner.
    glViewport(0, 0, winW, winH);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(g_fpsProgram);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_fpsTexture);
    glUniform1i(g_fpsTexUniform, 0);
    // The back end keeps its own cache of which attribute arrays are enabled
    // across the present hook (vgx_backend_gl.cpp: Invalidate preserves
    // attrEnabled), so this overlay must put those two arrays back exactly as
    // it found them.  Disabling them unconditionally made the back end skip the
    // re-enable and every 3D draw lost its position array: the picture went
    // black after the first present.
    GLint wasPos = 0, wasUv = 0;
    glGetVertexAttribiv(g_fpsPosAttr, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &wasPos);
    glGetVertexAttribiv(g_fpsUvAttr, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &wasUv);
    GLint prevArrayBuf = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);
    glBindBuffer(GL_ARRAY_BUFFER, g_fpsBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(g_fpsPosAttr);
    glEnableVertexAttribArray(g_fpsUvAttr);
    glVertexAttribPointer(g_fpsPosAttr, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                          reinterpret_cast<const void*>(0));
    glVertexAttribPointer(g_fpsUvAttr, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                          reinterpret_cast<const void*>(2 * sizeof(float)));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (!wasPos) glDisableVertexAttribArray(g_fpsPosAttr);
    if (!wasUv) glDisableVertexAttribArray(g_fpsUvAttr);
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevArrayBuf));
    glUseProgram(0);
    glDisable(GL_BLEND);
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

// ---------------------------------------------------------------------------
// The present hook (vgx_cmd.h backend::PresentHook): called on the render
// thread at every display copy, with the EFB's framebuffer object.
// ---------------------------------------------------------------------------
bool PresentDisplayCopy(unsigned efb, int x, int y, int w, int h) {
    if (g_dpy == EGL_NO_DISPLAY || g_surf == EGL_NO_SURFACE) return false;
    const WinWindowInfo win = win_window_info();
    int winW = win.width > 0 ? win.width : g_suffW;
    int winH = win.height > 0 ? win.height : g_suffH;
    if (winW <= 0 || winH <= 0) return false;
    g_suffW = winW;
    g_suffH = winH;
    if (w <= 0 || h <= 0) return false;

    // The options menu's 30 FPS limit: show every other display copy. 60 does not skip (the engine draws 60 pictures a
    // second); returning true tells the back end the frame's EFB scene ended, as a presented picture would. This is presentation
    // only: the game keeps stepping on its own clock, so the skipped swap leaves the last picture on the display for one more
    // refresh.
    if (g_fpsLimit.load(std::memory_order_relaxed) == 30) {
        static unsigned parity = 0;
        if ((parity++ & 1u) == 0) return true;
    }

    int dx = 0, dy = 0, dw = winW, dh = winH;
    FitRect(winW, winH, dx, dy, dw, dh);

    const uint64_t tClear0 = QpcNow();
    // The window's own picture, black in the bars around the game's.  When the
    // picture covers the whole window the clear only writes what the copy
    // writes again right after it: skipped, a full window of fill a frame.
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
    const uint64_t tClear1 = QpcNow();

    // Sharpened upscale (GXV_SHARPEN, auto: the amount follows the upscale).
    const float sharpen = vgx::backend::SharpenAmount(w, h, dw, dh);
    // Source rows are given bottom-up so the picture comes out upright.
    const int sy0 = y + h, sy1 = y;
    // A copy at its own size needs no filtering (and is the sharper for it).
    const GLenum copyFilter = (w == dw && h == dh) ? GL_NEAREST : GL_LINEAR;
    // GXV_EDGE_AA: the whole picture through the edge filter, in place of the
    // sharpened present; both decline when they cannot run (no shader).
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

    if (++g_presented == 1) {
        WinTrace("step: first present %d,%d %dx%d -> %d,%d %dx%d of %dx%d", x, y, w, h, dx, dy, dw, dh, winW, winH);
        port_log("[vgx-win] first present: display copy %d,%d %dx%d from framebuffer object %u into %d,%d %dx%d of %dx%d",
                 x, y, w, h, efb, dx, dy, dw, dh, winW, winH);
    }

    // The FPS tile draws after the display copy; the options menu's switch (or GXV_FPS_OVERLAY) turns it off.
    DrawFpsOverlay(winW, winH);
    const uint64_t tCopy1 = QpcNow();

    if (!eglSwapBuffers(g_dpy, g_surf)) {
        const EGLint err = eglGetError();
        if (!g_hookImpossible)
            port_log("[vgx-win] eglSwapBuffers failed: %s (0x%X)", EglErrorName(err), err);
        g_hookImpossible = true;
        return false;
    }
    const uint64_t tSwap1 = QpcNow();
    g_presTicks[0] += tClear1 - tClear0;
    g_presTicks[1] += tCopy1 - tClear1;
    g_presTicks[2] += tSwap1 - tCopy1;
    if (++g_presSamples >= 600) {
        const double toMs = g_qpcMs / static_cast<double>(g_presSamples);
        port_log("[vgx-win] present %llu: a present %.2f ms (window clear %.2f, display copy %.2f, swap %.2f), "
                 "copy %d,%d %dx%d into %d,%d %dx%d of %dx%d",
                 g_presented, (g_presTicks[0] + g_presTicks[1] + g_presTicks[2]) * toMs,
                 g_presTicks[0] * toMs, g_presTicks[1] * toMs, g_presTicks[2] * toMs,
                 x, y, w, h, dx, dy, dw, dh, winW, winH);
        g_presTicks[0] = g_presTicks[1] = g_presTicks[2] = 0;
        g_presSamples = 0;
    }
    // Automatic quality: the GPU clock times this frame's completion.
    vgx::backend::AutoQualitySwapped();
    // Back to what the back end had: it clears the EFB next.
    glBindFramebuffer(GL_FRAMEBUFFER, efb);
    return true;
}

// ---------------------------------------------------------------------------
// ANGLE's program blob cache (EGL_ANDROID_blob_cache).  ANGLE translates every
// GLSL program to HLSL and compiles it with D3DCompile: 10-30 ms per program on
// this GPU, which is what the "draws' new programs N (N ms)" stalls in
// logs/game.log are (up to 466 ms in one frame during the intro).  The blob
// cache keeps that compiled result on disk, so a program linked once is a load
// on every later run, whatever stage it appears in.
// ---------------------------------------------------------------------------
std::mutex g_blobMutex;
std::unordered_map<std::string, std::vector<unsigned char>> g_blobs;
bool g_blobLoaded = false;
bool g_blobWritable = false;
size_t g_blobBytes = 0;
const char* const kBlobPath = "logs\\angle_cache.bin";
const char kBlobMagic[8] = {'A', 'G', 'B', 'C', '0', '0', '0', '1'};
constexpr size_t kBlobFileLimit = 64u << 20;

void BlobLoad() {
    if (g_blobLoaded) return;
    g_blobLoaded = true;
    bool valid = false;
    if (FILE* f = std::fopen(kBlobPath, "rb")) {
        char magic[8];
        if (std::fread(magic, 1, sizeof magic, f) == sizeof magic &&
            std::memcmp(magic, kBlobMagic, sizeof magic) == 0) {
            valid = true;
            uint32_t keySize = 0, valueSize = 0;
            while (std::fread(&keySize, sizeof keySize, 1, f) == 1 &&
                   std::fread(&valueSize, sizeof valueSize, 1, f) == 1) {
                if (keySize == 0 || keySize > (1u << 20) || valueSize > (32u << 20)) break;
                std::string key(keySize, '\0');
                std::vector<unsigned char> value(valueSize);
                if (std::fread(&key[0], 1, keySize, f) != keySize) break;
                if (valueSize && std::fread(value.data(), 1, valueSize, f) != valueSize) break;
                g_blobBytes += key.size() + value.size();
                g_blobs[std::move(key)] = std::move(value);
            }
        }
        std::fclose(f);
    }
    if (!valid) {
        // A new (or unusable) file: start it with the magic; blobs are appended.
        FILE* w = std::fopen(kBlobPath, "wb");
        if (w) {
            std::fwrite(kBlobMagic, 1, sizeof kBlobMagic, w);
            std::fclose(w);
        }
    }
    g_blobWritable = true;
    if (port_log)
        port_log("[vgx-win] ANGLE program cache: %zu programs, %zu KiB from %s", g_blobs.size(),
                 g_blobBytes >> 10, kBlobPath);
}

void BlobSet(const void* key, EGLsizeiANDROID keySize, const void* value, EGLsizeiANDROID valueSize) {
    if (!key || keySize <= 0 || !value || valueSize <= 0) return;
    std::lock_guard<std::mutex> lock(g_blobMutex);
    std::string k(static_cast<const char*>(key), static_cast<size_t>(keySize));
    const auto* v = static_cast<const unsigned char*>(value);
    const size_t vs = static_cast<size_t>(valueSize);
    auto it = g_blobs.find(k);
    if (it != g_blobs.end() && it->second.size() == vs && std::memcmp(it->second.data(), v, vs) == 0)
        return;  // already stored
    if (!g_blobWritable || g_blobBytes + k.size() + vs > kBlobFileLimit) return;
    g_blobs[k] = std::vector<unsigned char>(v, v + vs);
    g_blobBytes += k.size() + vs;
    if (FILE* f = std::fopen(kBlobPath, "ab")) {
        const uint32_t ks = static_cast<uint32_t>(k.size());
        const uint32_t v32 = static_cast<uint32_t>(vs);
        if (std::fwrite(&ks, sizeof ks, 1, f) != 1 || std::fwrite(&v32, sizeof v32, 1, f) != 1 ||
            std::fwrite(k.data(), 1, k.size(), f) != k.size() || std::fwrite(v, 1, vs, f) != vs) {
            g_blobWritable = false;
        }
        std::fclose(f);
    }
}

EGLsizeiANDROID BlobGet(const void* key, EGLsizeiANDROID keySize, void* value, EGLsizeiANDROID valueSize) {
    if (!key || keySize <= 0) return 0;
    std::lock_guard<std::mutex> lock(g_blobMutex);
    auto it = g_blobs.find(std::string(static_cast<const char*>(key), static_cast<size_t>(keySize)));
    if (it == g_blobs.end()) return 0;
    const size_t n = valueSize > 0 ? std::min<size_t>(it->second.size(), static_cast<size_t>(valueSize)) : 0;
    if (n && value) std::memcpy(value, it->second.data(), n);
    return static_cast<EGLsizeiANDROID>(it->second.size());
}

}  // namespace

// The options menu's switches (platform/src/port/options_menu.cpp): safe from the game thread, read on the render thread.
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
    const WinWindowInfo win = win_window_info();
    if (!win.hwnd) {
        port_log("[vgx-win] no window to draw into");
        return false;
    }
    // ANGLE's default display is D3D11 on Windows; the window is the surface.
    g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_dpy == EGL_NO_DISPLAY) {
        port_log("[vgx-win] eglGetDisplay failed (0x%X)", eglGetError());
        return false;
    }
    EGLint major = 0, minor = 0;
    WinTrace("step: eglInitialize");
    if (!eglInitialize(g_dpy, &major, &minor)) {
        port_log("[vgx-win] eglInitialize failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        g_dpy = EGL_NO_DISPLAY;
        return false;
    }
    WinTrace("step: eglInitialize ok %d.%d, vendor=%s", major, minor, eglQueryString(g_dpy, EGL_VENDOR));
    port_log("[vgx-win] EGL %d.%d: vendor \"%s\", version \"%s\", renderer \"%s\"", major, minor,
             eglQueryString(g_dpy, EGL_VENDOR), eglQueryString(g_dpy, EGL_VERSION), eglQueryString(g_dpy, EGL_EXTENSIONS));
    // ANGLE's compiled-program cache (see BlobLoad above): has to be in place
    // before the first program links, and it is a display-wide setting.
    BlobLoad();
    auto setBlobCache = reinterpret_cast<PFNEGLSETBLOBCACHEFUNCSANDROIDPROC>(
        eglGetProcAddress("eglSetBlobCacheFuncsANDROID"));
    if (setBlobCache) {
        setBlobCache(g_dpy, BlobSet, BlobGet);
        WinTrace("step: blob cache on");
    } else {
        WinTrace("step: blob cache unsupported");
    }
    WinTrace("step: eglBindAPI");
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        port_log("[vgx-win] eglBindAPI(OpenGL ES) failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        return false;
    }

    const EGLint cfgAttr[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                              EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                              EGL_RED_SIZE, 8,
                              EGL_GREEN_SIZE, 8,
                              EGL_BLUE_SIZE, 8,
                              EGL_ALPHA_SIZE, 8,
                              EGL_DEPTH_SIZE, 0,
                              EGL_STENCIL_SIZE, 0,
                              EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    WinTrace("step: eglChooseConfig");
    if (!eglChooseConfig(g_dpy, cfgAttr, &cfg, 1, &n) || n < 1) {
        port_log("[vgx-win] eglChooseConfig failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        return false;
    }

    const EGLint ctxAttr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    WinTrace("step: eglCreateContext");
    g_ctx = eglCreateContext(g_dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
    if (g_ctx == EGL_NO_CONTEXT) {
        const EGLint es2Attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        g_ctx = eglCreateContext(g_dpy, cfg, EGL_NO_CONTEXT, es2Attr);
    }
    if (g_ctx == EGL_NO_CONTEXT) {
        port_log("[vgx-win] eglCreateContext failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        return false;
    }

    const EGLint surfAttr[] = {EGL_NONE};
    WinTrace("step: eglCreateWindowSurface hwnd=%p %dx%d", win.hwnd, win.width, win.height);
    g_surf = eglCreateWindowSurface(g_dpy, cfg, static_cast<EGLNativeWindowType>(win.hwnd), surfAttr);
    if (g_surf == EGL_NO_SURFACE) {
        port_log("[vgx-win] eglCreateWindowSurface failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        return false;
    }
    WinTrace("step: eglMakeCurrent");
    if (!eglMakeCurrent(g_dpy, g_surf, g_surf, g_ctx)) {
        port_log("[vgx-win] eglMakeCurrent failed: %s (0x%X)", EglErrorName(eglGetError()), eglGetError());
        return false;
    }
    // The port paces its own frames (as the Vita host does): no swap wait here.
    WinTrace("step: eglSwapInterval");
    eglSwapInterval(g_dpy, 0);
    WinTrace("step: eglQuerySurface");
    eglQuerySurface(g_dpy, g_surf, EGL_WIDTH, &g_suffW);
    eglQuerySurface(g_dpy, g_surf, EGL_HEIGHT, &g_suffH);
    WinTrace("step: surface %dx%d", g_suffW, g_suffH);
    WinTrace("step: glGetString vendor");
    WinTrace("  vendor=%s", reinterpret_cast<const char*>(glGetString(GL_VENDOR)));
    WinTrace("step: glGetString renderer");
    WinTrace("  renderer=%s", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
    WinTrace("step: glGetString version");
    WinTrace("  version=%s", reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    port_log("[vgx-win] GL: \"%s\" / \"%s\" (GLES %s), window surface %dx%d",
             reinterpret_cast<const char*>(glGetString(GL_VENDOR)), reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
             reinterpret_cast<const char*>(glGetString(GL_VERSION)), g_suffW, g_suffH);
    const GLenum glErr = glGetError();
    WinTrace("step: glGetError=0x%X", glErr);
    if (glErr != GL_NO_ERROR) port_log("[vgx-win] OpenGL ES first error: 0x%X", glErr);

    WinTrace("step: SetPresentHook");
    vgx::backend::SetPresentHook(PresentDisplayCopy);
    WinTrace("step: context ready");
    return true;
}

}  // namespace vgx::host
