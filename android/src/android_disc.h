// Reading the player's own disc image on the phone, for the in-app installer.
//
// The port needs the game partition's sys/ and files/ folders (the same thing
// DolphinTool extracts on the desktop). This module opens a Wii ISO read-only
// and decrypts the partition in place, so nothing but the game's own files is
// ever written.
//
// Only plain ISO images are handled here; compressed containers (WBFS, RVZ,
// WIA, GCZ, CISO) are rejected with a message, and the desktop installer (which
// ships DolphinTool) extracts those.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace disc {

enum class Format { Unknown, Iso, Wbfs };

// What the file at `fd` looks like. Reads a few header sectors; no state kept.
Format Identify(int fd, int64_t size, char gameCode[8]);

// Extracts the whole game partition to `outDir`, creating directories as
// needed. `progress(bytesDone, bytesTotal)` is called as files are copied.
// Returns an empty string, or a message describing what failed.
std::string ExtractGamePartition(int fd, int64_t size, const std::string& outDir,
                                 const std::function<void(uint64_t, uint64_t)>& progress, bool* cancel);
}  // namespace disc
