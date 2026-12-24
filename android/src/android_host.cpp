// The Android host: boot the port on a NativeActivity, feed the touch pad and
// keep the activity's window in step with the renderer.
//
// The game data is not shipped in the APK (it is the player's own disc): the
// app expects it under the external files directory, `.../files/game`
// (`sys/fst.bin` plus `files/`), and saves under `.../files/saves`. Until the
// data is there it shows where it belongs instead of aborting.
#include <android/input.h>
#include <android/keycodes.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <string>

#include "port/input.h"
#include "port/port.h"
#include "port/screen_aspect.h"
#include "port/tilt_gain.h"

#include "android_install.h"
#include "android_touch.h"
#include "vgx_android.h"

extern "C" void port_boot(const char* dataRoot, const char* saveRoot);
extern "C" void port_options_apply_startup(void);
extern "C" void port_mem_set_reserved_window(uintptr_t base, size_t size);
extern "C" const PortDisc* port_dvd_identify(const char* root);
extern "C" void port_set_paused(int paused);
extern "C" int port_input_tilt_active(void);

namespace {

std::atomic<int> sPaused{0};
android_app* sApp = nullptr;
int sScreenMode = 2;  // the app is the screen

void SetDefault(const char* name, const char* value) {
    if (!getenv(name)) setenv(name, value, 1);
}

// The same switches the desktop host sets before the renderer reads them
// (source/windows/src/win_main.cpp). The user's environment still wins.
void ApplyEnvDefaults() {
    SetDefault("PETARI_BACKEND", "vgx");
    SetDefault("GXV_RENDER_SIZE", "1280x720");
    SetDefault("GXV_TEVWRAP", "2");
    SetDefault("GXV_FIX_TEVIN", "1");
    SetDefault("GXV_DXT1", "0");
    SetDefault("GXV_ANIM_LOD", "0");
    SetDefault("GXV_DL_LAZY", "0");
    static const char* const kOn[] = {
        "GXV_FIX_DSTA", "GXV_DSTALPHA_ZERO", "GXV_FIX_INDPREV", "GXV_FIX_LOGICOP", "GXV_FIX_TEXOFF",
        "GXV_FIX_LODBIAS", "GXV_AUTHORED_I4_MIPS", "GXV_NODISCARD", "GXV_COPYVAR", "GXV_LTMERGE",
        "GXV_PALROWS", "GXV_FIX_LINES", "GXV_PRESENT_FAST", "GXV_STATICCULL", "GXV_RIGIDMERGE",
        "GXV_TEXBAKE", "GXV_PX_NOOP", "GXV_PX_DEADCLEAR", "GXV_PX_SCISSOR", "GXV_DISCARD_BLEND",
        "GXV_IND_VS", "GXV_FS_TRIM", "GXV_VS_TRIM",
    };
    for (const char* name : kOn) SetDefault(name, "1");
    SetDefault("GXV_FOGVTX", "2");
    SetDefault("GXV_PASSHALF", "2");
    SetDefault("GXV_SOFTXFORM", "32");
    SetDefault("GXV_FS_TRIM_PARTS", "47");
    SetDefault("GXV_STAGEWARM_IDLE", "1");
    // The phone's GPU is much slower than a desktop's: the automatic quality
    // path may lower the internal resolution when frames run long.
    SetDefault("GXV_AUTOQ", "1");
    // TEMPORARY (diagnosis): the plain blit present. If the picture appears,
    // the sharpened/edge present shaders are what the Mali driver draws black.
    SetDefault("GXV_SHARPEN", "0");
    SetDefault("GXV_EDGE_AA", "0");
}

bool FileExists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// <data>/env.txt: NAME=VALUE lines that win over the defaults above (and over
// nothing else: the process environment still wins over the file). It lets a
// switch be changed on the phone, without a new build, while diagnosing.
void ApplyEnvFile(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[512];
    int applied = 0;
    while (fgets(line, sizeof(line), f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char* name = p;
        char* value = eq + 1;
        char* end = name + strlen(name);
        while (end > name && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
        while (*value == ' ' || *value == '\t') ++value;
        end = value + strlen(value);
        while (end > value && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) *--end = '\0';
        if (!*name) continue;
        setenv(name, value, 1);
        ++applied;
    }
    fclose(f);
    port_log("[env] %s: %d switch(es)", path.c_str(), applied);
}

std::string sDataDir, sGameDir, sSaveDir, sLogDir;

void UseInstallerDirs() {
    sDataDir = android_install_data_root();
    sGameDir = android_install_game_dir();
    sSaveDir = android_install_save_dir();
    sLogDir = android_install_log_dir();
    mkdir(sSaveDir.c_str(), 0777);
    mkdir(sLogDir.c_str(), 0777);
    chdir(sDataDir.c_str());
    port_log_file((sLogDir + "/game.log").c_str());
}

void SetPaused(int paused) {
    const int was = sPaused.exchange(paused);
    if (was != paused) port_set_paused(paused);
}

void UpdateTouchSize() {
    if (!sApp || !sApp->window) return;
    const int w = ANativeWindow_getWidth(sApp->window);
    const int h = ANativeWindow_getHeight(sApp->window);
    if (w > 0 && h > 0) {
        port_screen_set_size(w, h);
        android_touch_resize(w, h);
    }
}

void OnAppCmd(android_app* app, int32_t cmd) {
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        vgx_android_set_window(app->window);
        UpdateTouchSize();
        port_log("[android] window up %dx%d", app->window ? ANativeWindow_getWidth(app->window) : 0,
                 app->window ? ANativeWindow_getHeight(app->window) : 0);
        SetPaused(0);
        break;
    case APP_CMD_TERM_WINDOW:
        port_log("[android] window down");
        vgx_android_set_window(nullptr);
        android_touch_release_all();
        break;
    case APP_CMD_GAINED_FOCUS:
        SetPaused(0);
        break;
    case APP_CMD_LOST_FOCUS:
        android_touch_release_all();
        SetPaused(1);
        break;
    case APP_CMD_PAUSE:
        android_touch_release_all();
        SetPaused(1);
        break;
    case APP_CMD_RESUME:
        SetPaused(0);
        break;
    case APP_CMD_CONFIG_CHANGED:
        UpdateTouchSize();
        break;
    case APP_CMD_DESTROY:
        port_log("[android] destroy requested");
        break;
    default:
        break;
    }
}

int32_t OnInput(android_app* app, AInputEvent* event) {
    (void)app;
    if (AInputEvent_getType(event) != AINPUT_EVENT_TYPE_MOTION) return 0;
    const int32_t action = AMotionEvent_getAction(event);
    const int32_t masked = action & AMOTION_EVENT_ACTION_MASK;
    const size_t index = static_cast<size_t>((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                                             AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    const size_t count = AMotionEvent_getPointerCount(event);

    switch (masked) {
    case AMOTION_EVENT_ACTION_DOWN:
    case AMOTION_EVENT_ACTION_POINTER_DOWN: {
        const size_t i = masked == AMOTION_EVENT_ACTION_DOWN ? 0 : index;
        if (i < count) {
            android_touch_event(TOUCH_DOWN, AMotionEvent_getPointerId(event, i), AMotionEvent_getX(event, i),
                                AMotionEvent_getY(event, i));
        }
        return 1;
    }
    case AMOTION_EVENT_ACTION_MOVE:
        for (size_t i = 0; i < count; ++i) {
            android_touch_event(TOUCH_MOVE, AMotionEvent_getPointerId(event, i), AMotionEvent_getX(event, i),
                                AMotionEvent_getY(event, i));
        }
        return 1;
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_POINTER_UP: {
        const size_t i = masked == AMOTION_EVENT_ACTION_UP ? 0 : index;
        if (i < count) {
            android_touch_event(TOUCH_UP, AMotionEvent_getPointerId(event, i), AMotionEvent_getX(event, i),
                                AMotionEvent_getY(event, i));
        }
        return 1;
    }
    case AMOTION_EVENT_ACTION_CANCEL:
        android_touch_event(TOUCH_CANCEL, 0, 0.0f, 0.0f);
        return 1;
    default:
        return 1;
    }
}

// One pass of the activity's queue. Returns 0 when the activity is gone.
int PumpEvents(void* user, int timeoutMs) {
    android_app* app = static_cast<android_app*>(user);
    for (;;) {
        int events = 0;
        android_poll_source* source = nullptr;
        const int ident = ALooper_pollOnce(timeoutMs, nullptr, &events, reinterpret_cast<void**>(&source));
        timeoutMs = 0;  // drain whatever else is ready
        if (ident < 0) break;
        if (source) source->process(app, source);
        if (app->destroyRequested) return 0;
    }
    android_install_tick();
    return 1;
}

// The installer's loop stops as soon as the player has installed the data or
// left the screen.
int InstallerPump(void* user, int timeoutMs) {
    if (android_install_finished() || android_install_quit()) return 0;
    return PumpEvents(user, timeoutMs);
}

// Runs the installer screen until it is done. Returns true when the converted
// game data is in place.
bool RunInstaller(android_app* app) {
    android_touch_set_message("");
    android_install_run();
    vgx_android_message_loop(app, InstallerPump, app);
    const bool done = android_install_finished();
    android_install_stop();
    port_log("[install] screen closed (done=%d quit=%d destroy=%d)", done ? 1 : 0,
             android_install_quit() ? 1 : 0, app->destroyRequested);
    return done;
}

}  // namespace

// The options screen's screen-mode row: the app is always the whole screen.
extern "C" void win_set_screen_mode(int mode) {
    if (mode < 0 || mode > 2) mode = 2;
    sScreenMode = mode;
}
extern "C" int win_get_screen_mode(void) {
    return sScreenMode;
}

extern "C" void port_android_main(struct android_app* app, uintptr_t windowBase, size_t windowSize) {
    sApp = app;

    app->onAppCmd = OnAppCmd;
    app->onInputEvent = OnInput;

    ApplyEnvDefaults();
    // launcher.c reserved the console's 32-bit address window before loading
    // libgame.so; tell the memory layer those addresses are ours to map.
    port_mem_set_reserved_window(windowBase, windowSize);

    const char* external = app->activity->externalDataPath;
    const char* internal = app->activity->internalDataPath;
    const std::string privateRoot = external && *external ? external : (internal && *internal ? internal : "");
    if (privateRoot.empty()) {
        port_log("[android] no data directory");
        return;
    }

    android_install_init(app, privateRoot.c_str());
    UseInstallerDirs();
    ApplyEnvFile(sDataDir + "/env.txt");
    port_log("[android] data=%s save=%s", sDataDir.c_str(), sSaveDir.c_str());

    const std::string warm = sDataDir + "/shaderwarm.bin";
    SetDefault("GXV_STAGEWARM_FILE", warm.c_str());

    android_touch_init(app->activity->assetManager, 1280, 720);

    // The window is handed over through the activity's queue: wait for it
    // before booting, because the renderer creates its surface on its first
    // frame and has nowhere to draw before that.
    while (!app->window && !app->destroyRequested) {
        if (!PumpEvents(app, -1)) return;
    }
    if (app->destroyRequested) return;
    UpdateTouchSize();

    if (!FileExists((sGameDir + "/sys/fst.bin").c_str()) || !port_dvd_identify(sGameDir.c_str())) {
        port_log("[android] game data missing, starting the installer");
        // A failed EGL/window setup must not close the app: only the player's
        // own "Salir" (or the system destroying the activity) ends it.
        while (!RunInstaller(app)) {
            if (android_install_quit() || app->destroyRequested) {
                port_log("[android] leaving the installer");
                ANativeActivity_finish(app->activity);
                return;
            }
            port_log("[android] installer screen could not start, retrying");
            port_host_sleep_ns(250 * 1000000LL);
        }
        UseInstallerDirs();
    }

    port_options_apply_startup();
    port_log("[android] booting %s", sGameDir.c_str());

    PortPadState neutral{};
    neutral.connected = 1;
    neutral.pointerValid = 1;
    neutral.pointerDist = 1.0f;
    port_input_set(0, &neutral);

    port_boot(sGameDir.c_str(), sSaveDir.c_str());

    int64_t last = port_host_time_ns();
    while (!app->destroyRequested) {
        // Wait up to a few milliseconds for input or an activity command, then
        // hand the game one sample (the loop's own 4 ms beat is the pad's).
        if (!PumpEvents(app, 4)) break;
        const int64_t now = port_host_time_ns();
        float dt = static_cast<float>(now - last) * 1e-9f;
        last = now;
        if (dt <= 0.0f) dt = 1.0f / 250.0f;
        if (dt > 0.05f) dt = 0.05f;
        PortPadState pad = android_touch_sample(dt);
        port_input_set(0, &pad);
    }

    port_log("[android] closing");
    port_log_flush();
    port_set_paused(1);
}
