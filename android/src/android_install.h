// The in-app data installer: the screen shown when the port has no game data,
// and the work behind it (extract the player's own ISO, then convert it with
// the same cooker the desktop installer uses, running on an embedded Python).
//
// Nothing of the game is ever distributed: the phone reads the disc image the
// player picks and writes only the converted game data to
// /storage/emulated/0/LumaGalaxy/game (or the app's own folder when the player
// declines the all-files permission).
#pragma once

#include <stddef.h>

struct android_app;

// Pages the screen can show; the drawing and the touch hit test share them.
enum InstallerPage {
    kInstallerWelcome = 0,
    kInstallerPermission = 1,
    kInstallerBusy = 2,
    kInstallerError = 3,
    kInstallerDone = 4,
};

struct InstallerUi {
    int page;
    int percent;   // -1: no bar
    unsigned rev;  // changes whenever anything below changes
    char title[96];
    char status[160];
    char detail[700];
};

struct InstallerRect {
    float x0, y0, x1, y1;
};

// Called by the host once the activity is up. `privateRoot` is the app's own
// data folder (the fallback when shared storage is not allowed); the shared
// root and the permission state come from MainActivity.
void android_install_init(android_app* app, const char* privateRoot);

// Where the game data ended up (valid after init and after a successful run).
const char* android_install_data_root(void);
const char* android_install_game_dir(void);
const char* android_install_save_dir(void);
const char* android_install_log_dir(void);

// The screen is up while the installer runs (render thread / touch).
void android_install_run(void);
void android_install_stop(void);
bool android_install_screen_active(void);
void android_install_ui(InstallerUi* out);

// The activity thread: one pass, and one touch.
void android_install_tick(void);
void android_install_touch(int action, float x, float y, int winW, int winH);

// Lays the page out on a canvas `canvasH` pixels tall (width follows the
// window's aspect). Returns the number of buttons and their rects; the hit
// test converts window pixels back to this canvas.
int android_install_layout(int page, float winW, float winH, float* canvasW, float* canvasH,
                           InstallerRect* rects, int maxRects);

// The text of each button, in the order android_install_layout returns them.
void android_install_labels(int page, const char** labels, int maxLabels);

// True once the converted data is in place (the loop then leaves the screen).
bool android_install_finished(void);
bool android_install_quit(void);
