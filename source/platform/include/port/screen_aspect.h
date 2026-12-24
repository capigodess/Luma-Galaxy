// Effective picture aspect shared by the hosts and the game.
//
// The desktop and Android hosts report the real pixel size of their window or
// display here. The game draws its 16:9 content into a 640x456 EFB; on a
// display wider than 16:9 the camera widens horizontally (Hor+, same vertical
// field of view) and the layout gains virtual width, while the present fills
// the whole window. Displays narrower than 16:9 keep the 16:9 picture (with
// bars when presented). The Hor+ expansion can be switched off from the
// Options screen, which keeps the picture at 16:9 with pillars on wide screens.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Records the current window/display size in pixels. Non-positive sizes are ignored.
void port_screen_set_size(int width, int height);

// Enables (non-zero) or disables Hor+ expansion on screens wider than 16:9.
// Enabled by default; the Options screen persists and applies the player's choice.
void port_screen_set_wide(int enabled);

// Non-zero while Hor+ expansion on wide screens is enabled.
int port_screen_wide_enabled(void);

// Effective aspect ratio: max(16/9, width/height) when wide expansion is enabled,
// 16/9 when disabled, or 16/9 when no valid size has been reported yet.
float port_screen_aspect(void);

// Virtual screen width in layout units for the current aspect: 832 at 16:9
// (the original anamorphic layout width) and proportionally wider otherwise.
int port_screen_width_from_aspect(void);

#ifdef __cplusplus
}
#endif
