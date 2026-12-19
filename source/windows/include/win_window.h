// The SDL window shared by the host main loop and the ANGLE/EGL present path.
#pragma once

struct WinWindowInfo {
    void* hwnd;   // HWND
    int width;    // client area, pixels
    int height;
};

extern "C" WinWindowInfo win_window_info(void);
