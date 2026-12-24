// Windows entry point: an SDL window, the game boot, and the input loop.
//
// The game itself runs on the port's emulated Wii threads (os_thread.cpp); this
// thread only pumps the window, samples keyboard/mouse/gamepad into the Wii
// remote state, and keeps the process alive while the renderer presents.
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <SDL_syswm.h>

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

#include "port/input.h"
#include "port/port.h"
#include "port/screen_aspect.h"
#include "port/tilt_gain.h"
#include "win_launcher.h"
#include "win_window.h"

extern "C" void port_boot(const char* dataRoot, const char* saveRoot);
// True while a level is steering by tilt (Star Ball, ray surfing, the
// tutorial variants): the game calls port_input_use_tilt() on each of those
// turns.  Declared here because it is only exported from wpad.cpp.
extern "C" int port_input_tilt_active(void);
extern "C" void port_pthread_init_main(void);
// The pause menu's Options screen (platform/src/port/options_menu.cpp): applies options.ini before the renderer starts.
extern "C" void port_options_apply_startup(void);
// The saved screen mode (options.ini): windowed, fullscreen or borderless fullscreen.
extern "C" int port_options_screen_mode(void);

// WPAD button bits (the same values wpad.cpp reports to the game).
namespace {
constexpr uint32_t kLeft = 0x0001;
constexpr uint32_t kRight = 0x0002;
constexpr uint32_t kDown = 0x0004;
constexpr uint32_t kUp = 0x0008;
constexpr uint32_t kPlus = 0x0010;
constexpr uint32_t kTwo = 0x0100;
constexpr uint32_t kOne = 0x0200;
constexpr uint32_t kB = 0x0400;
constexpr uint32_t kA = 0x0800;
constexpr uint32_t kMinus = 0x1000;
constexpr uint32_t kZ = 0x2000;
constexpr uint32_t kC = 0x4000;

std::atomic<int> sWidth{1280};
std::atomic<int> sHeight{720};
std::atomic<bool> sQuit{false};
HWND sHwnd = nullptr;
SDL_Window* sWindow = nullptr;
SDL_GameController* sController = nullptr;
// 0 windowed, 1 exclusive fullscreen, 2 borderless fullscreen. sFullscreenChoice is the mode F11 returns to.
int sScreenMode = 0;
int sFullscreenChoice = 2;

// Pointer state shared with the pad sampler (the right stick moves it too).
float sPointerX = 0.0f;
float sPointerY = 0.0f;
// Last mouse sample: the mouse takes the pointer over only when it actually moves, so the right stick is not overwritten
// every frame by a stationary mouse.
int sLastMouseX = -1;
int sLastMouseY = -1;
// The left mouse button, edge-latched so a click survives until the options panel's next game turn reads it (the main loop
// samples input far more often than the game turns).
bool sPrevMouseLeft = false;
bool sPointerPressLatch = false;
// Time since the previous input sample: the right stick moves the pointer per second, so its speed does not depend on how
// often this loop happens to poll.
float sPadDeltaSeconds = 1.0f / 60.0f;

// The system cursor is hidden while it is over the game window (it doubles as
// the Wii pointer, so the arrow would only be in the way).
bool sCursorHidden = false;
}  // namespace

extern "C" WinWindowInfo win_window_info(void) {
    WinWindowInfo info;
    info.hwnd = sHwnd;
    info.width = sWidth.load(std::memory_order_relaxed);
    info.height = sHeight.load(std::memory_order_relaxed);
    return info;
}

namespace {

std::wstring exeDirectory() {
    wchar_t buffer[MAX_PATH * 2];
    DWORD length = GetModuleFileNameW(nullptr, buffer, (DWORD)(sizeof(buffer) / sizeof(buffer[0])));
    if (!length) return L".";
    std::wstring path(buffer, length);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring(L".") : path.substr(0, slash);
}

std::string toUtf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 0) return std::string();
    std::string out((size_t)length, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), length, nullptr, nullptr);
    out.resize((size_t)length - 1);
    return out;
}

void makeDirectory(const std::wstring& path) {
    CreateDirectoryW(path.c_str(), nullptr);
}

// ---------------------------------------------------------------------------
// Crash diagnostics: a vectored handler writes the fault to logs/crash.txt
// without touching the port's log locks.  The CRT's own fatal paths (a bad
// parameter, std::terminate, a pure virtual call) report there too: they end
// in a fast-fail, which no exception handler sees.
// ---------------------------------------------------------------------------
std::wstring sCrashPath;

void noteFatal(const char* what) {
    HANDLE file = CreateFileW(sCrashPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SetFilePointer(file, 0, nullptr, FILE_END);
    DWORD written = 0;
    WriteFile(file, what, (DWORD)strlen(what), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
}

void narrow(const wchar_t* text, char* out, int size) {
    out[0] = '\0';
    if (!text) return;
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out, size, nullptr, nullptr);
    out[size - 1] = '\0';
}

void invalidParameterHandler(const wchar_t* expression, const wchar_t* function, const wchar_t* file, unsigned int line,
                             uintptr_t) {
    char expr[160] = "", func[96] = "", path[192] = "", message[560];
    narrow(expression, expr, sizeof(expr));
    narrow(function, func, sizeof(func));
    narrow(file, path, sizeof(path));
    snprintf(message, sizeof(message), "invalid parameter: %s in %s (%s:%u)", expr, func, path, line);
    noteFatal(message);
}

void terminateHandler() {
    noteFatal("std::terminate");
    abort();
}

void purecallHandler() { noteFatal("pure virtual call"); }

LONG CALLBACK crashFilter(EXCEPTION_POINTERS* info) {
    char message[1024];
    const EXCEPTION_RECORD* record = info ? info->ExceptionRecord : nullptr;
    const CONTEXT* ctx = info ? info->ContextRecord : nullptr;
    int n = snprintf(message, sizeof(message),
                     "unhandled exception code=0x%08lx address=%p flags=0x%lx\r\n",
                     record ? (unsigned long)record->ExceptionCode : 0ul,
                     record ? record->ExceptionAddress : nullptr,
                     record ? (unsigned long)record->ExceptionFlags : 0ul);
    if (record && record->NumberParameters >= 2) {
        n += snprintf(message + n, sizeof(message) - n, "fault %s at %p\r\n",
                      record->ExceptionInformation[0] ? "write" : "read",
                      (void*)record->ExceptionInformation[1]);
    }
    if (ctx) {
        static const char* kNames[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                         "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
        const unsigned long long values[16] = {ctx->Rax, ctx->Rcx, ctx->Rdx, ctx->Rbx, ctx->Rsp, ctx->Rbp,
                                               ctx->Rsi, ctx->Rdi, ctx->R8,  ctx->R9,  ctx->R10, ctx->R11,
                                               ctx->R12, ctx->R13, ctx->R14, ctx->R15};
        for (int i = 0; i < 16; i += 4) {
            n += snprintf(message + n, sizeof(message) - n, "%s=%p %s=%p %s=%p %s=%p\r\n", kNames[i],
                          (void*)values[i], kNames[i + 1], (void*)values[i + 1], kNames[i + 2],
                          (void*)values[i + 2], kNames[i + 3], (void*)values[i + 3]);
        }
        n += snprintf(message + n, sizeof(message) - n, "rip=%p rsp=%p\r\n", (void*)ctx->Rip, (void*)ctx->Rsp);
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((void*)ctx->Rsp, &mbi, sizeof(mbi))) {
            n += snprintf(message + n, sizeof(message) - n,
                          "rsp region base=%p size=%zx state=0x%lx protect=0x%lx\r\n", mbi.BaseAddress,
                          (size_t)mbi.RegionSize, mbi.State, mbi.Protect);
        }
        // Return addresses on the guest stack: values that fall inside the
        // executable's .text, listed from the innermost outwards.
        const uintptr_t imageLo = 0x98001000u, imageHi = 0x988C78C0u;
        const uintptr_t* sp = (const uintptr_t*)ctx->Rsp;
        for (int i = 0; i < 512 && n < (int)sizeof(message) - 64; ++i) {
            MEMORY_BASIC_INFORMATION page;
            if (!VirtualQuery((const void*)&sp[i], &page, sizeof(page))) break;
            if (page.State != MEM_COMMIT || (page.Protect & (PAGE_NOACCESS | PAGE_GUARD))) break;
            const uintptr_t value = sp[i];
            if (value > imageLo && value < imageHi) {
                n += snprintf(message + n, sizeof(message) - n, "stack[%d]=%p\r\n", i, (void*)value);
            }
        }
    }
    HANDLE file = CreateFileW(sCrashPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, message, (DWORD)(n > 0 ? n : 0), &written, nullptr);
        CloseHandle(file);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
float axisDeadzone(Sint16 value, int deadzone = 8000) {
    if (value > -deadzone && value < deadzone) return 0.0f;
    const float v = value / 32767.0f;
    const float sign = v < 0.0f ? -1.0f : 1.0f;
    return sign * (std::fabs(v) - deadzone / 32767.0f) / (1.0f - deadzone / 32767.0f);
}

PortPadState samplePad(int width, int height) {
    PortPadState pad{};
    pad.connected = 1;
    pad.pointerValid = 1;
    pad.pointerDist = 1.0f;

    // Read the mouse once: the stick below records this position as "already seen", so a resting mouse does not take the
    // pointer back after every stick sample, while a real move still does (the block at the end).
    int mouseX = 0, mouseY = 0;
    const Uint32 mouse = SDL_GetMouseState(&mouseX, &mouseY);
    const bool windowFocused = (SDL_GetWindowFlags(sWindow) & SDL_WINDOW_INPUT_FOCUS) != 0;

    const Uint8* keys = SDL_GetKeyboardState(nullptr);
    if (keys[SDL_SCANCODE_SPACE]) pad.buttons |= kA;
    if (keys[SDL_SCANCODE_J]) pad.buttons |= kB;
    if (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_L]) pad.buttons |= kZ;
    if (keys[SDL_SCANCODE_K]) pad.buttons |= kC;
    if (keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_P]) pad.buttons |= kPlus;
    if (keys[SDL_SCANCODE_M]) pad.buttons |= kMinus;
    if (keys[SDL_SCANCODE_UP]) pad.buttons |= kUp;
    if (keys[SDL_SCANCODE_DOWN]) pad.buttons |= kDown;
    if (keys[SDL_SCANCODE_LEFT]) pad.buttons |= kLeft;
    if (keys[SDL_SCANCODE_RIGHT]) pad.buttons |= kRight;

    // WASD is the Nunchuk stick (movement); the arrows are the D-pad.
    float stickX = 0.0f, stickY = 0.0f;
    if (keys[SDL_SCANCODE_D]) stickX += 1.0f;
    if (keys[SDL_SCANCODE_A]) stickX -= 1.0f;
    if (keys[SDL_SCANCODE_W]) stickY += 1.0f;
    if (keys[SDL_SCANCODE_S]) stickY -= 1.0f;

    // Spin is a shake of the remote.
    const bool spinKey = keys[SDL_SCANCODE_E] || keys[SDL_SCANCODE_R];
    if (spinKey) {
        pad.accX = 0.0f;
        pad.accY = 0.0f;
        pad.accZ = 2.5f;
    }

    if (sController && SDL_GameControllerGetAttached(sController)) {
        auto button = [&](SDL_GameControllerButton b) {
            return SDL_GameControllerGetButton(sController, b) != 0;
        };
        if (button(SDL_CONTROLLER_BUTTON_A)) pad.buttons |= kA;
        if (button(SDL_CONTROLLER_BUTTON_B)) pad.buttons |= kB;
        if (button(SDL_CONTROLLER_BUTTON_Y)) pad.buttons |= kC;
        if (button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) pad.buttons |= kZ;
        if (button(SDL_CONTROLLER_BUTTON_START)) pad.buttons |= kPlus;
        if (button(SDL_CONTROLLER_BUTTON_BACK)) pad.buttons |= kMinus;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_UP)) pad.buttons |= kUp;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_DOWN)) pad.buttons |= kDown;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_LEFT)) pad.buttons |= kLeft;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) pad.buttons |= kRight;

        const float lx = axisDeadzone(SDL_GameControllerGetAxis(sController, SDL_CONTROLLER_AXIS_LEFTX));
        const float ly = axisDeadzone(SDL_GameControllerGetAxis(sController, SDL_CONTROLLER_AXIS_LEFTY));
        if (lx != 0.0f || ly != 0.0f) {
            stickX = lx;
            stickY = -ly;
        }
        // Triggers, for pads whose Z/spin sit there (many modern controllers); the shoulder buttons keep working too.
        const Sint16 triggerLeft = SDL_GameControllerGetAxis(sController, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
        const Sint16 triggerRight = SDL_GameControllerGetAxis(sController, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
        if (triggerLeft > 8000) pad.buttons |= kZ;
        if (button(SDL_CONTROLLER_BUTTON_X) || button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) || triggerRight > 8000) {
            pad.accX = 0.0f;
            pad.accY = 0.0f;
            pad.accZ = 2.5f;
        }
        // The right stick aims: move the on-screen pointer. It keeps the last position while the stick is centred, and the
        // mouse only takes over when it actually moves (below). The main loop polls far more often than it draws, so the
        // movement is per second, not per sample (a per-sample step would cross the screen in a few milliseconds).
        const float rx = axisDeadzone(SDL_GameControllerGetAxis(sController, SDL_CONTROLLER_AXIS_RIGHTX));
        const float ry = axisDeadzone(SDL_GameControllerGetAxis(sController, SDL_CONTROLLER_AXIS_RIGHTY));
        if (rx != 0.0f || ry != 0.0f) {
            // ~0.9 screens a second just past the deadzone, ~2.7 at the edge: quick to cross, fine enough to stop on a
            // pause menu button.
            const float speed = 0.9f + 1.8f * std::fmax(std::fabs(rx), std::fabs(ry));
            sPointerX += rx * speed * sPadDeltaSeconds;
            sPointerY += ry * speed * sPadDeltaSeconds;
            if (sPointerX < -1.0f) sPointerX = -1.0f;
            if (sPointerX > 1.0f) sPointerX = 1.0f;
            if (sPointerY < -1.0f) sPointerY = -1.0f;
            if (sPointerY > 1.0f) sPointerY = 1.0f;
            // Mark the resting mouse as seen, so the mouse block below does not undo this sample; a real move still wins.
            sLastMouseX = mouseX;
            sLastMouseY = mouseY;
        }
        // Right-stick click recentres the pointer, so a menu can be reached again without the mouse.
        if (button(SDL_CONTROLLER_BUTTON_RIGHTSTICK)) {
            sPointerX = 0.0f;
            sPointerY = 0.0f;
        }
        if (port_input_rumble(0)) {
            SDL_GameControllerRumble(sController, 0x8000, 0x8000, 50);
        }
    }

    pad.stickX = stickX;
    pad.stickY = stickY;

    // A keyboard and a pad have no motion sensor, and without one the ray
    // surfing and Star Ball levels cannot be steered at all (the game asks for
    // gravity through getCorePadAcceleration, which the port leaves level when
    // the host reports no tilt).  galaxy-vita has the same problem and falls
    // back to the left stick: while a level steers by tilt, the stick becomes
    // the lean (0.65 at full deflection, straight down when centred), carrying
    // the level's own neutral pitch in wpad.cpp's remoteGravity.  The stick
    // stops driving the Nunchuk for those turns, exactly as on the handheld.
    // GXV_TILT_STICK=1 / GXV_TILT_GAIN keep their meanings (tilt_gain.h).
    if (port_input_tilt_active()) {
        const float tiltX = stickX * 0.65f, tiltZ = stickY * 0.65f;
        pad.tilted = 1;
        pad.downX = tiltX;
        pad.downZ = tiltZ;
        pad.downY = -std::sqrt(std::fmax(0.0f, 1.0f - tiltX * tiltX - tiltZ * tiltZ));
        port::tilt::Scale(pad.downX, pad.downY, pad.downZ, port::tilt::Percent());
        pad.stickX = pad.stickY = 0.0f;
    }

    // Mouse: absolute pointer position, like the sensor bar. It only steers when it moves, so a resting mouse does not
    // fight the right stick; moving it hands the pointer back.
    if (windowFocused && width > 0 && height > 0) {
        if (sLastMouseX < 0 || mouseX != sLastMouseX || mouseY != sLastMouseY) {
            sPointerX = ((float)mouseX / (float)width) * 2.0f - 1.0f;
            sPointerY = ((float)mouseY / (float)height) * 2.0f - 1.0f;
            sLastMouseX = mouseX;
            sLastMouseY = mouseY;
        }
    } else {
        sLastMouseX = -1;  // (re-sync on the next focus, without a jump)
    }
    const bool leftDown = (mouse & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
    if (leftDown && !sPrevMouseLeft) sPointerPressLatch = true;
    sPrevMouseLeft = leftDown;
    if (leftDown) pad.buttons |= kB;
    if (mouse & SDL_BUTTON(SDL_BUTTON_RIGHT)) pad.buttons |= kC;
    pad.pointerX = sPointerX;
    pad.pointerY = sPointerY;
    return pad;
}

// The three screen modes the Options screen offers: a normal window, an exclusive fullscreen display mode, or the
// borderless fullscreen (desktop resolution, no mode change) most players use. F11 and Esc toggle between the window and
// whichever fullscreen mode was chosen last.
void applyScreenMode(int mode) {
    if (!sWindow) return;
    if (mode < 0 || mode > 2) mode = 0;
    const Uint32 flags = mode == 1 ? SDL_WINDOW_FULLSCREEN : (mode == 2 ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    SDL_SetWindowFullscreen(sWindow, flags);
    sScreenMode = mode;
    if (mode != 0) sFullscreenChoice = mode;
    port_log("win: screen mode %s", mode == 0 ? "windowed" : (mode == 1 ? "fullscreen" : "borderless fullscreen"));
}

void toggleFullscreen() {
    applyScreenMode(sScreenMode == 0 ? sFullscreenChoice : 0);
}

// A black frame: the dark title bar (Windows 10 1809+) and, where the system
// knows the newer attributes (Windows 11), a black caption with white text.
void styleWindowFrame(HWND hwnd) {
    if (!hwnd) return;
    const BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    }
    const COLORREF caption = RGB(0, 0, 0);
    const COLORREF text = RGB(255, 255, 255);
    const COLORREF border = RGB(0, 0, 0);
    DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, 36 /* DWMWA_TEXT_COLOR */, &text, sizeof(text));
    DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// The system cursor is hidden while it is over the game window: the mouse
// doubles as the Wii pointer, so the arrow would only be in the way.
void updateCursorVisibility() {
    if (!sWindow) return;
    const bool inside = (SDL_GetWindowFlags(sWindow) & SDL_WINDOW_MOUSE_FOCUS) != 0;
    if (inside == sCursorHidden) return;
    sCursorHidden = inside;
    SDL_ShowCursor(inside ? SDL_DISABLE : SDL_ENABLE);
    port_log("win: the cursor is %s over the window", inside ? "hidden" : "shown");
}

// Opens the first pad SDL's mapping database knows. gamecontrollerdb.txt, if it sits next to the exe, extends that database
// (SDL_GameControllerAddMappingsFromFile), so unusual pads do not need a build to work.
void openFirstController() {
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (!SDL_IsGameController(i)) continue;
        sController = SDL_GameControllerOpen(i);
        if (sController) {
            port_log("win: controller \"%s\" opened", SDL_GameControllerName(sController));
            return;
        }
    }
}

}  // namespace

// platform/src/port/options_menu.cpp: the Options screen's "Modo de pantalla" row.
extern "C" void win_set_screen_mode(int mode) {
    applyScreenMode(mode);
}

extern "C" int win_get_screen_mode(void) {
    return sScreenMode;
}

// platform/src/port/options_menu.cpp: one left-button press, read once. The latch is drained by the panel's next turn.
extern "C" int win_pointer_pressed(void) {
    const int pressed = sPointerPressLatch ? 1 : 0;
    sPointerPressLatch = false;
    return pressed;
}

// platform/src/port/pause_icons.cpp: the star pointer in the pad sampler's
// normalized coordinates (x right, y down, both -1..1).
extern "C" int port_pointer_norm(float* x, float* y) {
    if (x) *x = sPointerX;
    if (y) *y = sPointerY;
    return 1;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        MessageBoxA(nullptr, SDL_GetError(), "Luma Galaxy", MB_ICONERROR);
        return 1;
    }

    const std::wstring exeDir = exeDirectory();
    SetCurrentDirectoryW(exeDir.c_str());
    const std::wstring logDir = exeDir + L"\\logs";
    const std::wstring saveDir = exeDir + L"\\saves";
    makeDirectory(logDir);
    makeDirectory(saveDir);
    sCrashPath = logDir + L"\\crash.txt";
    AddVectoredExceptionHandler(1, crashFilter);
    _set_invalid_parameter_handler(invalidParameterHandler);
    _set_purecall_handler(purecallHandler);
    std::set_terminate(terminateHandler);
    // The renderer and the CRT report through stderr, which a GUI process has
    // nowhere to show: keep it in logs/stderr.txt.
    {
        const std::wstring stderrPath = logDir + L"\\stderr.txt";
        FILE* err = nullptr;
        if (_wfreopen_s(&err, stderrPath.c_str(), L"w", stderr) != 0) {
            freopen("NUL", "w", stderr);
        }
    }

    // Command line: [cooked-data-dir] [save-dir], otherwise the build layout.
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring dataDir = exeDir + L"\\game";
    std::wstring saves = saveDir;
    if (argv) {
        if (argc >= 2 && argv[1][0]) dataDir = argv[1];
        if (argc >= 3 && argv[2][0]) saves = argv[2];
        LocalFree(argv);
    }
    const std::string dataRoot = toUtf8(dataDir);
    const std::string saveRoot = toUtf8(saves);
    const std::string logPath = toUtf8(logDir + L"\\game.log");
    port_log_file(logPath.c_str());
    port_log("win: data=%s save=%s", dataRoot.c_str(), saveRoot.c_str());

    // The port ships no game data: when the cooked folder is missing or
    // incomplete, ask for the player's own disc image first (win_launcher.cpp)
    // and extract/convert it into `game` next to the executable.
    if (!win_game_data_present(dataDir)) {
        port_log("win: game data missing, opening the data installer");
        if (!win_install_game_data(exeDir, dataDir, logDir)) {
            port_log("win: data installer closed without complete game data");
            return 0;
        }
        port_log("win: game data installed");
    }

    // More pads out of the box: SDL's built-in database plus the optional gamecontrollerdb.txt next to the exe.
    {
        const int added = SDL_GameControllerAddMappingsFromFile("gamecontrollerdb.txt");
        if (added > 0) {
            port_log("win: gamecontrollerdb.txt added %d mappings", added);
        }
    }

    // The player's saved options (options.ini, written by the pause menu's Options screen): the internal resolution becomes
    // this run's GXV_RENDER_SIZE before the renderer reads it, and the audio gains are read by AudSystem when it starts.
    port_options_apply_startup();

    // The renderer: vgx on ANGLE over D3D11.  Without this the port falls back
    // to the legacy GX recorder, which draws nothing on a PC.
    if (!std::getenv("PETARI_BACKEND")) _putenv_s("PETARI_BACKEND", "vgx");
    // Internal 3D resolution: vgx renders the game's 640x456 EFB at 1280x720
    // (720p), while the window/display stays 1280x720.  GXV_RENDER_SIZE is the
    // back end's own override; the user's environment wins if already set.
    if (!std::getenv("GXV_RENDER_SIZE")) _putenv_s("GXV_RENDER_SIZE", "1280x720");
    // Mario's eyelids rely on the TEV output being wrapped to 8 bits before
    // the alpha test (the legacy GL shader does it unconditionally).  vgx only
    // wraps when GXV_TEVWRAP is on; 2 is the alpha-only wrap the eye repair
    // needs, at a quarter of the cost of the full wrap.
    if (!std::getenv("GXV_TEVWRAP")) _putenv_s("GXV_TEVWRAP", "2");
    // TEV colour registers are 11-bit signed on GX and the hardware reads the
    // low 8 bits of them on the inputs A/B/C (a value of 270 reads as 14).
    // vgx clamps instead unless GXV_FIX_TEVIN is on, and Galaxy's BRK material
    // animations store the Lumas' colours above 255: clamped they all read as
    // white (the white Lumas of the Comet Observatory), wrapped they are the
    // colours the animation asks for.
    if (!std::getenv("GXV_FIX_TEVIN")) _putenv_s("GXV_FIX_TEVIN", "1");
    // Texture compression: the Vita port re-uploads the game's CMPR textures as
    // S3TC/DXT1 (an eighth of the memory and no decode) to fit in the handheld's
    // RAM.  A PC has memory to spare, and DXT1 changes colours at block edges
    // and turns the transparent texels of some textures black, so decode every
    // texture to full RGBA8 instead.  GXV_DXT1=0 is vgx's "always decode".
    if (!std::getenv("GXV_DXT1")) _putenv_s("GXV_DXT1", "0");
    // Far-animation LOD (GXV_ANIM_LOD: an actor far from Mario computes its
    // pose once per picture instead of every turn) and per-picture material
    // updates (GXV_DL_LAZY=2: its materials too).  The port's Settings menu
    // warns that a deferral can leave a character on a stale pose ("try Every
    // turn if a character shows a stale animation"), and on this build the
    // Settings' "Far animation" / "Material updates" rows never reach the
    // environment: the deferral was always on, and a model whose flush entry
    // was dropped stayed frozen even after Mario walked up to it.  Full /
    // Every turn is the original game's behaviour; the picture here is
    // GPU-bound, so the extra per-turn CPU work does not cost frames.
    if (!std::getenv("GXV_ANIM_LOD")) _putenv_s("GXV_ANIM_LOD", "0");
    if (!std::getenv("GXV_DL_LAZY")) _putenv_s("GXV_DL_LAZY", "0");
    // vgx player defaults from galaxy-vita (vita/vgx-game/entry.cpp).  This
    // harness was written before them, so the renderer ran with every repair
    // and fast path switched off: the Comet Observatory's shadows came out
    // white (GX's destination alpha as a mask plane needs GXV_FIX_DSTA and
    // GXV_DSTALPHA_ZERO), and the GPU did work the Vita build avoids.  Same
    // defaults, same meanings; the user's environment still wins.
    static const char* const kPortDefaultsOn[] = {
        "GXV_FIX_DSTA",        // GXSetDstAlpha(TRUE, a) writes the constant under blending (shadow / light masks)
        "GXV_DSTALPHA_ZERO",   // the constant-0 half of the same repair
        "GXV_FIX_INDPREV",     // indirect stage adds the previous stage's coordinate
        "GXV_FIX_LOGICOP",     // exact logic-op blend factors on 0/255 channels
        "GXV_FIX_TEXOFF",      // a switched-off texture stage reads white
        "GXV_FIX_LODBIAS",     // per-texture LOD bias in the shader
        "GXV_AUTHORED_I4_MIPS",// the game's authored I4 mip chain
        "GXV_NODISCARD",       // no `discard` where the alpha test cannot fail (keeps hidden-surface removal)
        "GXV_COPYVAR",         // dedicated EFB copy programs
        "GXV_LTMERGE",         // one light pass where colour and alpha share their lights
        "GXV_PALROWS",         // small per-vertex palette
        "GXV_FIX_LINES",       // GX line and point sizes (as quads)
        "GXV_PRESENT_FAST",    // one-pass present
        "GXV_STATICCULL",      // static runs outside the view
        "GXV_RIGIDMERGE",      // join rigid draws through one palette run
        "GXV_TEXBAKE",         // texture matrix folded into CPU-transformed coordinates
        "GXV_PX_NOOP",         // leave out draws that cannot change anything
        "GXV_PX_DEADCLEAR",    // the colour/depth part of a clear the next draw overwrites
        "GXV_PX_SCISSOR",      // keep a scissor that cannot cut the draw
        "GXV_DISCARD_BLEND",   // discard only where blending could reveal the fragment
        "GXV_IND_VS",          // indirect scale in the vertex shader
        "GXV_FS_TRIM",         // drop fragment-shader outputs nothing reads
        "GXV_VS_TRIM",         // drop vertex-shader outputs nothing reads
    };
    for (const char* name : kPortDefaultsOn) {
        if (!std::getenv(name)) _putenv_s(name, "1");
    }
    if (!std::getenv("GXV_FOGVTX")) _putenv_s("GXV_FOGVTX", "2");            // per-vertex fog
    if (!std::getenv("GXV_PASSHALF")) _putenv_s("GXV_PASSHALF", "2");        // bloom blur at half size
    if (!std::getenv("GXV_SOFTXFORM")) _putenv_s("GXV_SOFTXFORM", "32");     // merge small particle draws
    if (!std::getenv("GXV_FS_TRIM_PARTS")) _putenv_s("GXV_FS_TRIM_PARTS", "47");
    // Shader warm-up: vgx records the (vertex shader, fragment shader, layout,
    // blend) of every draw under the stage it was drawn in, and on later runs
    // links a stage's programs while it loads instead of in its first frames.
    // Without a file nothing is recorded and every new program links at draw
    // time: 10-30 ms each on this GPU, 100-450 ms in a stage's first frames
    // (the "draws' new programs N (N ms)" stalls in logs/game.log).
    if (!std::getenv("GXV_STAGEWARM_FILE")) {
        const std::string warmPath = toUtf8(exeDir + L"\\shaderwarm.bin");
        _putenv_s("GXV_STAGEWARM_FILE", warmPath.c_str());
    }
    // Also link the stage's programs on the loading thread, between frames.
    if (!std::getenv("GXV_STAGEWARM_IDLE")) _putenv_s("GXV_STAGEWARM_IDLE", "1");

    sWindow = SDL_CreateWindow("Luma Galaxy", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               1280, 720, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!sWindow) {
        MessageBoxA(nullptr, SDL_GetError(), "Luma Galaxy", MB_ICONERROR);
        return 1;
    }
    SDL_SysWMinfo wmInfo;
    SDL_VERSION(&wmInfo.version);
    if (SDL_GetWindowWMInfo(sWindow, &wmInfo) && wmInfo.subsystem == SDL_SYSWM_WINDOWS) {
        sHwnd = wmInfo.info.win.window;
        // Style the frame before the first show: Windows 10 keeps the caption
        // white if the dark-mode attribute is set while the window is already
        // composed, until it is deactivated and activated again.
        styleWindowFrame(sHwnd);
    }
    // The player's saved screen mode (options.ini): set while the window is still hidden, so it opens where it belongs.
    applyScreenMode(port_options_screen_mode());

    SDL_ShowWindow(sWindow);
    SDL_RaiseWindow(sWindow);
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(sWindow, &width, &height);
    sWidth.store(width);
    sHeight.store(height);
    if (width > 0 && height > 0) {
        port_screen_set_size(width, height);
    }

    // First attached controller.
    openFirstController();

    port_pthread_init_main();

    // Neutral pad before boot, so the title screen does not see a disconnect.
    PortPadState neutral{};
    neutral.connected = 1;
    neutral.pointerValid = 1;
    neutral.pointerDist = 1.0f;
    port_input_set(0, &neutral);

    port_boot(dataRoot.c_str(), saveRoot.c_str());

    int64_t last = SDL_GetTicks64();
    while (!sQuit.load(std::memory_order_relaxed)) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_QUIT:
                sQuit.store(true);
                break;
            case SDL_KEYDOWN:
                if (event.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
                    if (sScreenMode != 0) toggleFullscreen();
                    else sQuit.store(true);
                } else if (event.key.keysym.scancode == SDL_SCANCODE_F11) {
                    toggleFullscreen();
                }
                break;
            case SDL_WINDOWEVENT:
                if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                    event.window.event == SDL_WINDOWEVENT_RESIZED) {
                    int w = 0, h = 0;
                    SDL_GetWindowSizeInPixels(sWindow, &w, &h);
                    if (w > 0 && h > 0) {
                        sWidth.store(w);
                        sHeight.store(h);
                        port_screen_set_size(w, h);
                    }
                } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ||
                           event.window.event == SDL_WINDOWEVENT_SHOWN ||
                           event.window.event == SDL_WINDOWEVENT_RESTORED) {
                    // Windows re-creates or re-activates the non-client frame on
                    // these; re-apply so the caption stays dark.
                    styleWindowFrame(sHwnd);
                }
                break;
            case SDL_CONTROLLERDEVICEADDED:
                if (!sController) {
                    sController = SDL_GameControllerOpen(event.cdevice.which);
                    if (sController) {
                        port_log("win: controller \"%s\" added", SDL_GameControllerName(sController));
                    }
                }
                break;
            case SDL_CONTROLLERDEVICEREMOVED:
                if (sController != nullptr &&
                    SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(sController)) == event.cdevice.which) {
                    SDL_GameControllerClose(sController);
                    sController = nullptr;
                    // A second pad may still be plugged in.
                    openFirstController();
                }
                break;
            default:
                break;
            }
        }

        const int w = sWidth.load(std::memory_order_relaxed);
        const int h = sHeight.load(std::memory_order_relaxed);
        updateCursorVisibility();

        const int64_t now = SDL_GetTicks64();
        const int64_t elapsedMs = now - last;
        last = now;
        // Seconds since the last sample, clamped so a stalled frame cannot fling the pointer across the screen.
        sPadDeltaSeconds = elapsedMs > 0 ? (float)elapsedMs * 0.001f : 1.0f / 60.0f;
        if (sPadDeltaSeconds > 0.05f) sPadDeltaSeconds = 0.05f;

        PortPadState pad = samplePad(w, h);
        port_input_set(0, &pad);

        SDL_Delay(1);
    }

    port_log("win: closing");
    port_log_flush();
    if (sController) SDL_GameControllerClose(sController);
    SDL_DestroyWindow(sWindow);
    SDL_Quit();
    ExitProcess(0);
    return 0;
}
