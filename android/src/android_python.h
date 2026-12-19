// Embedded CPython for the on-device conversion (see android_python.h).
//
// The desktop installer runs the same tools/cook scripts with the bundled
// Python. Android has no Python, so the app carries the official Android
// embeddable build (libpython3.14.so) and the standard library, both from
// python.org, and runs the cooker in-process on the conversion thread.
#pragma once

#include <string>

// Starts the embedded interpreter and checks that the standard library it
// needs is on the phone, before the disc is extracted (so a broken interpreter
// costs seconds, not four minutes). `logPath` receives the details.
bool android_python_selftest(const std::string& home, const std::string& logPath, std::string* error);

// Runs <cookDir>/android_entry.py <discDir> <outDir> <statusPath> <progressPath>
// <logPath>. The script itself writes the status file ("OK" / "ERROR <text>");
// `error` is only set when the interpreter could not start or the script
// raised outside its own try block.
bool android_python_cook(const std::string& home, const std::string& script, const std::string& discDir,
                         const std::string& outDir, const std::string& statusPath,
                         const std::string& progressPath, const std::string& logPath, std::string* error);
