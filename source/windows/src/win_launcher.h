// First-run data installer for the Windows port.
//
// The port itself ships no Nintendo data, only the engine. When the cooked
// game folder (`game\` next to the executable, or the directory given on the
// command line) is missing or incomplete, wWinMain calls this before creating
// the game window: a small dark launcher asks for the player's own disc image
// (ISO / RVZ / WBFS / GCZ / WIA / CISO) or an already extracted disc folder,
// extracts it with the bundled DolphinTool, converts it with the bundled
// Python and the cook tools, and returns once `game\` is ready.
#pragma once

#include <string>

// True when `dataDir` holds a converted game the port can boot: sys/fst.bin
// and the disc's language folder with its texts and files.
bool win_game_data_present(const std::wstring& dataDir);

// Runs the installer window until the data is ready or the player closes it.
// Returns true when the data is complete afterwards.
bool win_install_game_data(const std::wstring& exeDir, const std::wstring& dataDir, const std::wstring& logDir);
