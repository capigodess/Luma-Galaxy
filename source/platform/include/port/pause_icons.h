// The pause menu's two icon buttons (Options and Achievements), top-left.
//
// They are drawn with GX from the two icons at the repository root
// (options.png and achievements.png, baked into port/pause_icons_data.h by
// tools/make_pause_icons.ps1) and hit-tested against the same screen layout
// the paint uses. PauseMenu.cpp owns the input: a click/tap or A while the
// pointer is over one opens the panel.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Which icon lies under the normalized star-pointer position (x right, y down,
// both -1..1). Returns 0 none, 1 Options, 2 Achievements.
int port_pause_icons_hit(float normX, float normY, float screenWidth, float screenHeight);

// Paints both icons in screen pixels (the game's EFB coordinates). hover is
// the value port_pause_icons_hit returned for the current pointer, alpha fades
// them with the pause menu while a panel takes over the screen.
void port_pause_icons_draw(float screenWidth, float screenHeight, int hover, float alpha);

// The icons enter and leave with the stock PauseMenu "ButtonAppear" / "ButtonEnd"
// animations (slide plus delayed fade). PauseMenu calls these beside its native
// ButtonPaneControllers; update() advances one animation frame per control step.
void port_pause_icons_play_appear(void);
void port_pause_icons_play_disappear(void);
void port_pause_icons_update(void);
void port_pause_icons_reset(void);

#ifdef __cplusplus
}
#endif
