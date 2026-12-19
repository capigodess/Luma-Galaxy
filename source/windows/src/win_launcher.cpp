// First-run data installer for the Windows port. See win_launcher.h.
//
// The window is drawn with GDI (the game's renderer is not up yet), in the
// port's dark blue and pale cream. The heavy work (DolphinTool extraction and
// the Python conversion) runs on a worker thread; the window only shows its
// phases and the conversion's progress lines.
#define NOMINMAX
#include "win_launcher.h"

#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr UINT kMsgTick = WM_APP + 1;
constexpr UINT kMsgDone = WM_APP + 2;
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
constexpr wchar_t kWindowClass[] = L"LumaGalaxyDataInstaller";
constexpr int kClientWidth = 1152;
constexpr int kClientHeight = 660;
// The whole dialog is laid out for a 920x528 client (its original size) and
// scaled up so it reads comfortably on a desktop screen.
constexpr int kUiPercent = 125;
// Written only after a complete conversion. It lets the next start trust
// game\sys and game\files even if the extracted disc in game\_install could
// not be deleted (a crash while cooking leaves no marker).
constexpr wchar_t kInstallMarker[] = L"\\.luma-install-ok";

const COLORREF kCream = RGB(244, 246, 208);
const COLORREF kCreamDim = RGB(196, 202, 172);
const COLORREF kMuted = RGB(148, 160, 152);
const COLORREF kError = RGB(255, 142, 142);
const COLORREF kDarkText = RGB(8, 14, 28);

struct Installer {
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    std::wstring exeDir;
    std::wstring dataDir;
    std::wstring logDir;

    std::mutex lock;
    std::wstring phase;
    std::wstring status;
    std::wstring error;
    std::wstring source;
    int percent = -1;  // -1: busy/indeterminate
    bool working = false;
    bool success = false;
    bool sourceIsFolder = false;

    std::atomic<bool> cancel{false};
    std::thread worker;
    HANDLE childJob = nullptr;

    RECT rcPrimary{};
    RECT rcFolder{};
    RECT rcExit{};
    int hot = 0;  // 1 primary, 2 folder, 3 exit
    ULONGLONG started = 0;
    int dpi = 96;

    HFONT fontTitle = nullptr;
    HFONT fontCaption = nullptr;
    HFONT fontBody = nullptr;
    HFONT fontSmall = nullptr;
    HFONT fontButton = nullptr;
    HBRUSH brushBg = nullptr;

    // The whole frame is drawn into this bitmap and copied to the window in one
    // BitBlt, so the 33 ms progress repaints never show a half-drawn window.
    HDC backDc = nullptr;
    HBITMAP backBitmap = nullptr;
    HGDIOBJ backOriginal = nullptr;
    int backWidth = 0;
    int backHeight = 0;
};

Installer* g_installer = nullptr;

// ---------------------------------------------------------------------------
// Small string and file helpers
// ---------------------------------------------------------------------------

std::wstring Quote(const std::wstring& text) {
    return L"\"" + text + L"\"";
}

std::wstring Widen(const std::string& text) {
    if (text.empty()) {
        return std::wstring();
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
        if (n <= 0) {
            return std::wstring();
        }
        std::wstring out(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()), out.data(), n);
        return out;
    }
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

bool IsDirectory(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool IsFile(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool FileExists(const std::wstring& path) {
    return IsFile(path);
}

bool JoinExists(const std::wstring& dir, const wchar_t* name) {
    return IsFile(dir + L"\\" + name);
}

bool DirExists(const std::wstring& dir, const wchar_t* name) {
    return IsDirectory(dir + L"\\" + name);
}

// The game reads sys\fst.bin and a language folder under files\. This is the
// check that decides whether the installer is needed; completion is tracked
// separately so a half-cooked tree can never pass for a finished one.
bool GameDataLooksComplete(const std::wstring& dataDir) {
    if (dataDir.empty() || !IsFile(dataDir + L"\\sys\\fst.bin") || !IsDirectory(dataDir + L"\\files")) {
        return false;
    }
    static const wchar_t* const kLanguages[] = {L"UsEnglish", L"EuEnglish", L"JpJapanese", L"KrKorean"};
    for (const wchar_t* language : kLanguages) {
        if (IsDirectory(dataDir + L"\\files\\" + language)) {
            return true;
        }
    }
    return false;
}

bool WriteInstallMarker(const std::wstring& dataDir) {
    HANDLE marker = CreateFileW((dataDir + kInstallMarker).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker == INVALID_HANDLE_VALUE) {
        return false;
    }
    const char text[] = "Luma Galaxy game data installed\n";
    DWORD written = 0;
    WriteFile(marker, text, sizeof(text) - 1, &written, nullptr);
    CloseHandle(marker);
    return true;
}

std::wstring DirectoryName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return L".";
    }
    if (pos == 2 && path[1] == L':') {
        return path.substr(0, 3);
    }
    return path.substr(0, pos);
}

std::wstring FileName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

std::wstring FullPath(const std::wstring& path) {
    wchar_t buffer[MAX_PATH * 2] = {};
    DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])), buffer, nullptr);
    return n > 0 && n < sizeof(buffer) / sizeof(buffer[0]) ? std::wstring(buffer, n) : path;
}

std::wstring LowerExtension(const std::wstring& path) {
    size_t pos = path.find_last_of(L'.');
    if (pos == std::wstring::npos) {
        return std::wstring();
    }
    std::wstring ext = path.substr(pos);
    for (wchar_t& c : ext) {
        if (c >= L'A' && c <= L'Z') {
            c = static_cast<wchar_t>(c - L'A' + L'a');
        }
    }
    return ext;
}

bool IsDiscImage(const std::wstring& path) {
    static const wchar_t* const kExtensions[] = {L".iso", L".rvz", L".wbfs", L".gcz", L".wia", L".ciso"};
    const std::wstring ext = LowerExtension(path);
    for (const wchar_t* candidate : kExtensions) {
        if (ext == candidate) {
            return true;
        }
    }
    return false;
}

bool RemoveTree(const std::wstring& path) {
    if (path.size() < 4) {
        return false;
    }
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return true;
    }
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(path.c_str()) != FALSE;
    }
    WIN32_FIND_DATAW find{};
    HANDLE handle = FindFirstFileW((path + L"\\*").c_str(), &find);
    if (handle != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(find.cFileName, L".") == 0 || wcscmp(find.cFileName, L"..") == 0) {
                continue;
            }
            RemoveTree(path + L"\\" + find.cFileName);
        } while (FindNextFileW(handle, &find));
        FindClose(handle);
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(path.c_str()) != FALSE;
}

bool MakeDirectoryTree(const std::wstring& path) {
    if (path.empty()) {
        return false;
    }
    std::wstring current;
    for (size_t i = 0; i < path.size(); ++i) {
        current.push_back(path[i]);
        if (path[i] == L'\\' || path[i] == L'/') {
            if (current.size() > 3) {
                CreateDirectoryW(current.c_str(), nullptr);
            }
        }
    }
    if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return false;
    }
    return true;
}

unsigned long long FreeBytes(const std::wstring& path) {
    wchar_t root[MAX_PATH] = {};
    if (!GetVolumePathNameW(path.c_str(), root, MAX_PATH)) {
        return 0;
    }
    ULARGE_INTEGER freeBytes{};
    if (!GetDiskFreeSpaceExW(root, &freeBytes, nullptr, nullptr)) {
        return 0;
    }
    return freeBytes.QuadPart;
}



bool IsGamePartition(const std::wstring& dir) {
    return FileExists(dir + L"\\sys\\fst.bin") && FileExists(dir + L"\\sys\\main.dol") && DirExists(dir, L"files");
}

std::wstring FindGamePartition(const std::wstring& folder) {
    if (IsGamePartition(folder)) {
        return folder;
    }
    const std::wstring inner = folder + L"\\DATA";
    if (IsGamePartition(inner)) {
        return inner;
    }
    return std::wstring();
}

// Windows and the bundled tools: an app-local tools\ folder wins, then the
// development layout (tools\ next to build\), then PATH.
std::wstring FindInPath(const wchar_t* name) {
    wchar_t buffer[MAX_PATH] = {};
    DWORD n = SearchPathW(nullptr, name, nullptr, MAX_PATH, buffer, nullptr);
    return n > 0 && n < MAX_PATH ? std::wstring(buffer) : std::wstring();
}

std::wstring FindToolDirectory(const std::wstring& exeDir) {
    const std::wstring beside = exeDir + L"\\tools";
    if (IsDirectory(beside)) {
        return beside;
    }
    const std::wstring above = DirectoryName(exeDir) + L"\\tools";
    if (IsDirectory(above)) {
        return above;
    }
    return std::wstring();
}

std::wstring FindPython(const std::wstring& exeDir) {
    const std::wstring tools = FindToolDirectory(exeDir);
    if (!tools.empty()) {
        const std::wstring bundled = tools + L"\\python\\pythonw.exe";
        if (FileExists(bundled)) {
            return bundled;
        }
        const std::wstring embedded = tools + L"\\python-embed\\pythonw.exe";
        if (FileExists(embedded)) {
            return embedded;
        }
    }
    // Development layout: the embedded interpreter lives in tools/python-embed.
    const std::wstring above = DirectoryName(exeDir) + L"\\tools\\python-embed\\pythonw.exe";
    if (FileExists(above)) {
        return above;
    }
    std::wstring found = FindInPath(L"pythonw.exe");
    if (!found.empty()) {
        return found;
    }
    return FindInPath(L"python.exe");
}

std::wstring FindCookScript(const std::wstring& exeDir) {
    const std::wstring tools = FindToolDirectory(exeDir);
    if (!tools.empty()) {
        const std::wstring script = tools + L"\\cook\\install_cook.py";
        if (FileExists(script)) {
            return script;
        }
    }
    return std::wstring();
}

std::wstring FindDolphinTool(const std::wstring& exeDir) {
    const std::wstring tools = FindToolDirectory(exeDir);
    if (!tools.empty()) {
        const std::wstring candidates[] = {tools + L"\\dolphin\\DolphinTool.exe", tools + L"\\DolphinTool.exe"};
        for (const std::wstring& candidate : candidates) {
            if (FileExists(candidate)) {
                return candidate;
            }
        }
    }
    const std::wstring above = DirectoryName(exeDir) + L"\\tools\\dolphin\\DolphinTool.exe";
    if (FileExists(above)) {
        return above;
    }
    std::wstring found = FindInPath(L"DolphinTool.exe");
    if (!found.empty()) {
        return found;
    }
    found = FindInPath(L"dolphin-tool.exe");
    return found;
}

// ---------------------------------------------------------------------------
// Worker/UI shared state
// ---------------------------------------------------------------------------

void PostTick(Installer* s) {
    if (s->hwnd != nullptr && IsWindow(s->hwnd)) {
        PostMessageW(s->hwnd, kMsgTick, 0, 0);
    }
}

void SetPhase(Installer* s, const std::wstring& phase, const std::wstring& status, int percent) {
    {
        std::lock_guard<std::mutex> guard(s->lock);
        s->phase = phase;
        s->status = status;
        s->percent = percent;
    }
    PostTick(s);
}

void SetStatus(Installer* s, const std::wstring& status) {
    {
        std::lock_guard<std::mutex> guard(s->lock);
        s->status = status;
    }
    PostTick(s);
}

void SetPercent(Installer* s, int percent) {
    {
        std::lock_guard<std::mutex> guard(s->lock);
        s->percent = percent;
    }
    PostTick(s);
}

void SetError(Installer* s, const std::wstring& error) {
    {
        std::lock_guard<std::mutex> guard(s->lock);
        s->error = error;
        s->percent = -1;
    }
    PostTick(s);
}

// ---------------------------------------------------------------------------
// Running DolphinTool and the Python converter
// ---------------------------------------------------------------------------

void LogLine(FILE* log, const wchar_t* prefix, const std::wstring& line) {
    if (log == nullptr) {
        return;
    }
    fwprintf(log, L"%ls%ls\n", prefix, line.c_str());
    fflush(log);
}

std::wstring LastCookError;

bool RunTool(Installer* s, const std::wstring& command, const std::wstring& cwd, DWORD& exitCode,
             std::wstring& launchError, bool cookProgress) {
    exitCode = 1;
    launchError.clear();
    LastCookError.clear();

    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &security, 0)) {
        launchError = L"No se pudo preparar la salida del proceso.";
        return false;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = nul != INVALID_HANDLE_VALUE ? nul : nullptr;
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;

    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');

    const std::wstring logPath = s->logDir + L"\\install.log";
    FILE* log = _wfopen(logPath.c_str(), L"a, ccs=UTF-8");

    const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
    BOOL created = CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, TRUE, flags, nullptr,
                                  cwd.empty() ? nullptr : cwd.c_str(), &startup, &process);
    CloseHandle(writePipe);
    if (nul != INVALID_HANDLE_VALUE) {
        CloseHandle(nul);
    }
    if (!created) {
        CloseHandle(readPipe);
        if (log != nullptr) {
            fclose(log);
        }
        launchError = L"No se pudo iniciar el proceso (error " + std::to_wstring(GetLastError()) + L").";
        return false;
    }

    // A job keeps the Python worker processes together, so cancelling or an
    // error cannot leave conversion workers running in the background.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        AssignProcessToJobObject(job, process.hProcess);
    }
    {
        std::lock_guard<std::mutex> guard(s->lock);
        s->childJob = job;
    }
    ResumeThread(process.hThread);

    if (log != nullptr) {
        LogLine(log, L"", L"$ " + command);
    }

    std::string pending;
    char buffer[8192];
    for (;;) {
        DWORD got = 0;
        BOOL ok = ReadFile(readPipe, buffer, sizeof(buffer), &got, nullptr);
        if (!ok || got == 0) {
            break;
        }
        pending.append(buffer, got);
        size_t start = 0;
        for (;;) {
            size_t end = pending.find('\n', start);
            if (end == std::string::npos) {
                break;
            }
            std::string raw = pending.substr(start, end - start);
            start = end + 1;
            if (!raw.empty() && raw.back() == '\r') {
                raw.pop_back();
            }
            std::wstring line = Widen(raw);
            if (line.empty()) {
                continue;
            }
            if (log != nullptr) {
                LogLine(log, L"", line);
            }
            if (cookProgress && line.rfind(L"PROGRESS ", 0) == 0) {
                long long done = 0;
                long long total = 0;
                if (swscanf(line.c_str(), L"PROGRESS %lld %lld", &done, &total) == 2 && total > 0) {
                    int percent = 12 + static_cast<int>(82.0 * static_cast<double>(done) / static_cast<double>(total));
                    wchar_t status[128];
                    swprintf(status, 128, L"Archivos convertidos: %lld de %lld", done, total);
                    SetPhase(s, L"Convirtiendo los archivos del juego", status, percent);
                }
            } else if (cookProgress && line.rfind(L"COOK_ERROR", 0) == 0) {
                LastCookError = line.substr(10);
                while (!LastCookError.empty() && LastCookError.front() == L' ') {
                    LastCookError.erase(LastCookError.begin());
                }
            } else if (cookProgress && (line.rfind(L"COOK_DONE", 0) == 0 || line.rfind(L"COOK_START", 0) == 0)) {
                // markers, not status text
            } else if (cookProgress) {
                // The converter prints its file kinds at the end; showing the
                // last line keeps the window alive without noise.
                if (line.size() < 180) {
                    SetStatus(s, line);
                }
            }
        }
        pending.erase(0, start);
    }
    CloseHandle(readPipe);

    if (s->cancel.load()) {
        if (job != nullptr) {
            TerminateJobObject(job, 1);
        }
        TerminateProcess(process.hProcess, 1);
    }

    WaitForSingleObject(process.hProcess, INFINITE);
    GetExitCodeProcess(process.hProcess, &exitCode);

    if (job != nullptr) {
        TerminateJobObject(job, 0);
        CloseHandle(job);
    }
    {
        std::lock_guard<std::mutex> guard(s->lock);
        s->childJob = nullptr;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    if (log != nullptr) {
        fclose(log);
    }
    return true;
}

// ---------------------------------------------------------------------------
// The installation itself, on the worker thread
// ---------------------------------------------------------------------------

void FinishWorker(Installer* s, bool success, const std::wstring& phase, const std::wstring& status,
                  const std::wstring& error) {
    {
        std::lock_guard<std::mutex> guard(s->lock);
        s->working = false;
        s->success = success;
        s->phase = phase;
        s->status = status;
        s->error = success ? std::wstring() : error;
        s->percent = success ? 100 : -1;
        s->started = GetTickCount64();
    }
    PostMessageW(s->hwnd, kMsgDone, success ? 1 : 0, 0);
}

void WorkerMain(Installer* s) {
    bool success = false;
    std::wstring error;
    std::wstring workDir;
    bool haveWorkDir = false;

    {
        SetPhase(s, L"Preparando la instalación", L"Comprobando el archivo y el espacio libre", -1);

        std::wstring discDir;
        if (s->sourceIsFolder) {
            discDir = FindGamePartition(s->source);
            if (discDir.empty()) {
                error = L"Esa carpeta no contiene un disco de Super Mario Galaxy. Elige la carpeta "
                        L"extraída completa o su carpeta DATA (debe tener sys/main.dol, sys/fst.bin y files).";
                FinishWorker(s, false, L"No se pudo instalar", L"", error);
                return;
            }
        } else {
            const std::wstring tool = FindDolphinTool(s->exeDir);
            if (tool.empty()) {
                error = L"Falta la herramienta de extracción (tools\\dolphin\\DolphinTool.exe). "
                        L"Instala el port completo o elige una carpeta de disco ya extraída.";
                FinishWorker(s, false, L"No se pudo instalar", L"", error);
                return;
            }

            if (!MakeDirectoryTree(s->dataDir)) {
                error = L"No se pudo crear la carpeta de datos game\\.";
                FinishWorker(s, false, L"No se pudo instalar", L"", error);
                return;
            }
            // Everything the installer writes stays inside game (or the data
            // folder given on the command line): game\_install holds the
            // extracted disc and the converted files until they are moved into
            // place, then it is removed. No sibling LumaGalaxy-install folder.
            const unsigned long long dataFree = FreeBytes(s->dataDir);
            const unsigned long long needed = 10ull * 1024 * 1024 * 1024;  // extracted disc 6 GB + converted 4 GB
            if (dataFree != 0 && dataFree < needed) {
                error = L"No hay espacio suficiente: la instalación necesita unos 10 GB libres en el disco del juego.";
                FinishWorker(s, false, L"No se pudo instalar", L"", error);
                return;
            }

            workDir = s->dataDir + L"\\_install";
            RemoveTree(workDir);
            if (!MakeDirectoryTree(workDir)) {
                error = L"No se pudo crear la carpeta de trabajo game\\_install.";
                FinishWorker(s, false, L"No se pudo instalar", L"", error);
                return;
            }
            haveWorkDir = true;

            SetPhase(s, L"Extrayendo la imagen del disco", L"Leyendo tu copia de Super Mario Galaxy", -1);
            const std::wstring extracted = workDir + L"\\disc";
            const std::wstring command = Quote(tool) + L" extract -i " + Quote(s->source) + L" -o " + Quote(extracted) +
                                         L" --gameonly --quiet";
            DWORD exitCode = 1;
            std::wstring launchError;
            if (!RunTool(s, command, workDir, exitCode, launchError, false)) {
                error = launchError;
                FinishWorker(s, false, L"No se pudo instalar", L"", error);
                return;
            }
            if (s->cancel.load()) {
                error = L"Instalación cancelada.";
                FinishWorker(s, false, L"Instalación cancelada", L"", error);
                return;
            }
            if (exitCode != 0) {
                error = L"No se pudo extraer la imagen. Comprueba que el archivo es una copia completa de "
                        L"Super Mario Galaxy (ISO, RVZ, WBFS, GCZ, WIA o CISO) y vuelve a intentarlo.";
                FinishWorker(s, false, L"No se pudo instalar", L"", error);
                return;
            }
            discDir = FindGamePartition(extracted);
            if (discDir.empty()) {
                error = L"La imagen se abrió pero no contiene el disco de Super Mario Galaxy.";
                FinishWorker(s, false, L"No se pudo instalar", L"", error);
                return;
            }
        }

        const std::wstring python = FindPython(s->exeDir);
        const std::wstring script = FindCookScript(s->exeDir);
        if (python.empty() || script.empty()) {
            error = L"Faltan las herramientas de conversión (tools\\python y tools\\cook). "
                    L"Reinstala el port completo.";
            FinishWorker(s, false, L"No se pudo instalar", L"", error);
            return;
        }

        if (s->cancel.load()) {
            FinishWorker(s, false, L"Instalación cancelada", L"", L"Instalación cancelada.");
            return;
        }

        // The converted files go straight into game: sys\ and files\ are
        // written where the game reads them, so there is no second copy to
        // rename at the end. The extracted disc (if any) stays in
        // game\_install until the worker removes it below.
        if (!MakeDirectoryTree(s->dataDir)) {
            error = L"No se pudo crear la carpeta de datos game\\.";
            FinishWorker(s, false, L"No se pudo instalar", L"", error);
            return;
        }
        if (s->sourceIsFolder && _wcsicmp(discDir.c_str(), s->dataDir.c_str()) == 0) {
            error = L"Elige la carpeta del disco ya extraído, no la carpeta game del port.";
            FinishWorker(s, false, L"No se pudo instalar", L"", error);
            return;
        }

        SetPhase(s, L"Convirtiendo los archivos del juego", L"Preparando la carpeta del juego...", 0);
        DeleteFileW((s->dataDir + kInstallMarker).c_str());
        if (!RemoveTree(s->dataDir + L"\\sys") || !RemoveTree(s->dataDir + L"\\files")) {
            error = L"No se pudo limpiar la instalación anterior en game\\. Cierra cualquier programa que "
                    L"use esa carpeta y vuelve a intentarlo.";
            FinishWorker(s, false, L"No se pudo instalar", L"", error);
            return;
        }

        const std::wstring command = Quote(python) + L" -X utf8 " + Quote(script) + L" " + Quote(discDir) + L" " + Quote(s->dataDir);
        DWORD exitCode = 1;
        std::wstring launchError;
        if (!RunTool(s, command, s->exeDir, exitCode, launchError, true)) {
            error = launchError;
            FinishWorker(s, false, L"No se pudo instalar", L"", error);
            return;
        }
        if (s->cancel.load()) {
            error = L"Instalación cancelada.";
            FinishWorker(s, false, L"Instalación cancelada", L"", error);
            return;
        }
        if (!GameDataLooksComplete(s->dataDir)) {
            error = L"La conversión no terminó con datos válidos. Revisa logs\\install.log";
            if (!LastCookError.empty()) {
                error += L" (" + LastCookError + L")";
            }
            error += L".";
            FinishWorker(s, false, L"No se pudo instalar", L"", error);
            return;
        }
        // Mark the install complete before the cleanup: the cooked files are
        // what the game reads, so a leftover game\_install must not make the
        // next start believe the conversion failed.
        WriteInstallMarker(s->dataDir);
        if (haveWorkDir) {
            RemoveTree(workDir);
            haveWorkDir = false;
        }

        success = true;
        FinishWorker(s, true, L"Listo", L"Iniciando Luma Galaxy...", L"");
    }

    if (!success) {
        // A failed or cancelled cook must not leave a half-written game that
        // looks complete (sys/fst.bin plus a language folder) on the next
        // start; the installer will offer to cook again.
        DeleteFileW((s->dataDir + kInstallMarker).c_str());
        RemoveTree(s->dataDir + L"\\sys");
        RemoveTree(s->dataDir + L"\\files");
    }
    if (haveWorkDir) {
        RemoveTree(workDir);
    }
}

// ---------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------

int S(const Installer* s, int value) {
    return MulDiv(value, s->dpi * kUiPercent, 96 * 100);
}

COLORREF Blend(COLORREF a, COLORREF b, double t) {
    int r = static_cast<int>(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t);
    int g = static_cast<int>(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t);
    int bl = static_cast<int>(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t);
    return RGB(r, g, bl);
}

HFONT MakeFont(int height, int weight, const wchar_t* face) {
    return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
}

void RecreateFonts(Installer* s) {
    HFONT* fonts[] = {&s->fontTitle, &s->fontCaption, &s->fontBody, &s->fontSmall, &s->fontButton};
    for (HFONT* font : fonts) {
        if (*font != nullptr) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
    s->fontTitle = MakeFont(S(s, 46), FW_SEMIBOLD, L"Segoe UI Semibold");
    s->fontCaption = MakeFont(S(s, 13), FW_SEMIBOLD, L"Segoe UI Semibold");
    s->fontBody = MakeFont(S(s, 16), FW_NORMAL, L"Segoe UI");
    s->fontSmall = MakeFont(S(s, 13), FW_NORMAL, L"Segoe UI");
    s->fontButton = MakeFont(S(s, 16), FW_SEMIBOLD, L"Segoe UI Semibold");
}

void LayoutButtons(Installer* s) {
    const int margin = S(s, 52);
    const int y = S(s, 316);
    const int h = S(s, 54);
    s->rcPrimary = RECT{margin, y, margin + S(s, 372), y + h};
    s->rcFolder = RECT{margin + S(s, 388), y, margin + S(s, 388) + S(s, 294), y + h};
    s->rcExit = RECT(margin + S(s, 698), y, margin + S(s, 826), y + h);
}

void DrawTrackedText(HDC dc, const std::wstring& text, int x, int y, int tracking) {
    for (wchar_t c : text) {
        wchar_t one[2] = {c, 0};
        SIZE size{};
        GetTextExtentPoint32W(dc, one, 1, &size);
        TextOutW(dc, x, y, one, 1);
        x += size.cx + tracking;
    }
}

void FreeBackBuffer(Installer* s) {
    if (s->backDc != nullptr) {
        if (s->backOriginal != nullptr) {
            SelectObject(s->backDc, s->backOriginal);
            s->backOriginal = nullptr;
        }
        DeleteDC(s->backDc);
        s->backDc = nullptr;
    }
    if (s->backBitmap != nullptr) {
        DeleteObject(s->backBitmap);
        s->backBitmap = nullptr;
    }
    s->backWidth = 0;
    s->backHeight = 0;
}

bool EnsureBackBuffer(Installer* s, int width, int height) {
    if (s->backDc != nullptr && s->backWidth == width && s->backHeight == height) {
        return true;
    }
    FreeBackBuffer(s);
    // Always use the window's own DC: a DC from WM_PRINTCLIENT (PrintWindow,
    // a screenshot tool) may be a memory DC, and a compatible bitmap made from
    // one is monochrome.
    HDC windowDc = GetDC(s->hwnd);
    if (windowDc == nullptr) {
        return false;
    }
    s->backDc = CreateCompatibleDC(windowDc);
    if (s->backDc != nullptr) {
        s->backBitmap = CreateCompatibleBitmap(windowDc, width, height);
    }
    ReleaseDC(s->hwnd, windowDc);
    if (s->backDc == nullptr || s->backBitmap == nullptr) {
        FreeBackBuffer(s);
        return false;
    }
    s->backOriginal = SelectObject(s->backDc, s->backBitmap);
    s->backWidth = width;
    s->backHeight = height;
    return true;
}

void PaintInstaller(Installer* s, HDC dc) {
    RECT client{};
    GetClientRect(s->hwnd, &client);
    const int width = client.right;
    const int height = client.bottom;
    if (width <= 0 || height <= 0) {
        return;
    }
    SetBkMode(dc, TRANSPARENT);

    // One line per run in logs\install.log: the client size and DPI the frame
    // was laid out for (a white window means this never ran).
    static bool loggedPaint = false;
    if (!loggedPaint) {
        loggedPaint = true;
        FILE* log = _wfopen((s->logDir + L"\\install.log").c_str(), L"a, ccs=UTF-8");
        if (log != nullptr) {
            fwprintf(log, L"paint: %dx%d dpi %d\n", width, height, s->dpi);
            fclose(log);
        }
    }

    // Night sky: a vertical gradient with a few stars, like the pause menu.
    const int band = S(s, 3);
    for (int y = 0; y < height; y += band) {
        double t = static_cast<double>(y) / std::max(1, height - 1);
        RECT row{0, y, width, std::min(y + band, height)};
        HBRUSH brush = CreateSolidBrush(Blend(RGB(5, 10, 24), RGB(10, 22, 46), t));
        FillRect(dc, &row, brush);
        DeleteObject(brush);
    }
    {
        unsigned int seed = 0x9e3779b9u;
        for (int i = 0; i < 110; ++i) {
            seed = seed * 1664525u + 1013904223u;
            int x = static_cast<int>((seed >> 8) % static_cast<unsigned>(width));
            seed = seed * 1664525u + 1013904223u;
            int y = static_cast<int>((seed >> 8) % static_cast<unsigned>(std::max(1, height - S(s, 100))));
            seed = seed * 1664525u + 1013904223u;
            int r = S(s, (seed % 3) == 0 ? 2 : 1);
            COLORREF color = Blend(RGB(10, 22, 46), RGB(210, 218, 210), 0.18 + (seed % 40) / 100.0);
            HBRUSH star = CreateSolidBrush(color);
            RECT dot{x, y, x + r, y + r};
            FillRect(dc, &dot, star);
            DeleteObject(star);
        }
    }

    const int margin = S(s, 52);

    // Title.
    SelectObject(dc, s->fontTitle);
    SetTextColor(dc, kCream);
    RECT titleRect{margin, S(s, 42), width - margin, S(s, 104)};
    DrawTextW(dc, L"LUMA GALAXY", -1, &titleRect, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(dc, s->fontCaption);
    SetTextColor(dc, Blend(kCreamDim, RGB(10, 22, 46), 0.35));
    DrawTrackedText(dc, L"INSTALADOR DE DATOS DEL JUEGO", margin, S(s, 112), S(s, 3));

    RECT divider{margin, S(s, 140), width - margin, S(s, 141)};
    HBRUSH line = CreateSolidBrush(RGB(62, 76, 86));
    FillRect(dc, &divider, line);
    DeleteObject(line);

    // Body.
    SelectObject(dc, s->fontBody);
    SetTextColor(dc, RGB(214, 220, 206));
    RECT body{margin, S(s, 158), width - margin, S(s, 262)};
    DrawTextW(dc,
              L"Este port no incluye los archivos de Super Mario Galaxy. Para jugar necesitas tu propia copia del "
              L"juego: el instalador extrae y convierte los datos en la carpeta game\\ junto al ejecutable.",
              -1, &body, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

    RECT body2{margin, S(s, 222), width - margin, S(s, 304)};
    SetTextColor(dc, kMuted);
    DrawTextW(dc,
              L"Selecciona una imagen de disco (.iso, .rvz, .wbfs, .gcz, .wia o .ciso) o una carpeta de disco ya "
              L"extraída. También puedes arrastrarla a esta ventana. La extracción necesita unos 10 GB libres.",
              -1, &body2, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

    std::wstring phase;
    std::wstring status;
    std::wstring error;
    int percent = -1;
    bool working = false;
    bool success = false;
    ULONGLONG started = 0;
    {
        std::lock_guard<std::mutex> guard(s->lock);
        phase = s->phase;
        status = s->status;
        error = s->error;
        percent = s->percent;
        working = s->working;
        success = s->success;
        started = s->started;
    }

    // Buttons.
    auto drawButton = [&](const RECT& rc, const wchar_t* label, bool primary, bool enabled, bool hovered) {
        COLORREF fill;
        COLORREF border;
        COLORREF text;
        if (primary) {
            fill = enabled ? (hovered ? RGB(255, 255, 224) : kCream) : RGB(36, 48, 72);
            border = fill;
            text = enabled ? kDarkText : RGB(122, 132, 150);
        } else {
            fill = enabled && hovered ? RGB(20, 38, 68) : RGB(12, 25, 48);
            border = enabled ? RGB(96, 110, 92) : RGB(48, 60, 82);
            text = enabled ? kCreamDim : RGB(96, 106, 124);
        }
        HBRUSH brush = CreateSolidBrush(fill);
        HPEN pen = CreatePen(PS_SOLID, S(s, 1), border);
        HGDIOBJ oldBrush = SelectObject(dc, brush);
        HGDIOBJ oldPen = SelectObject(dc, pen);
        RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, S(s, 12), S(s, 12));
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(brush);
        DeleteObject(pen);

        SelectObject(dc, s->fontButton);
        SetTextColor(dc, text);
        RECT textRect = rc;
        DrawTextW(dc, label, -1, &textRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    };

    drawButton(s->rcPrimary, L"Seleccionar imagen de disco", true, !working, s->hot == 1);
    drawButton(s->rcFolder, L"Usar carpeta ya extraída", false, !working, s->hot == 2);
    drawButton(s->rcExit, L"Salir", false, !working, s->hot == 3);

    // Progress / status.
    const int statusTop = S(s, 390);
    if (working || success || !error.empty()) {
        SelectObject(dc, s->fontButton);
        SetTextColor(dc, success ? kCream : kCreamDim);
        RECT phaseRect{margin, statusTop, width - margin, statusTop + S(s, 24)};
        DrawTextW(dc, phase.c_str(), -1, &phaseRect, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    if (working && !success) {
        // Progress bar, determinate when the converter reports counts and a
        // moving slice while DolphinTool works.
        RECT track{margin, S(s, 418), width - margin, S(s, 430)};
        HBRUSH trackBrush = CreateSolidBrush(RGB(22, 36, 60));
        FillRect(dc, &track, trackBrush);
        DeleteObject(trackBrush);

        RECT fill = track;
        if (percent >= 0) {
            fill.right = track.left + static_cast<int>((track.right - track.left) * (percent / 100.0));
        } else {
            const int span = track.right - track.left;
            const int slice = std::max(S(s, 60), span / 4);
            const int period = span + slice;
            const int offset = static_cast<int>((GetTickCount64() / 8) % static_cast<unsigned long long>(period));
            fill.left = track.left + offset - slice;
            fill.right = fill.left + slice;
            if (fill.left < track.left) {
                fill.left = track.left;
            }
            if (fill.right > track.right) {
                fill.right = track.right;
            }
        }
        HBRUSH fillBrush = CreateSolidBrush(kCream);
        FillRect(dc, &fill, fillBrush);
        DeleteObject(fillBrush);

        SelectObject(dc, s->fontSmall);
        SetTextColor(dc, kMuted);
        RECT progressRect{margin, S(s, 436), width - margin, S(s, 456)};
        std::wstring progressText = status;
        if (percent >= 0) {
            wchar_t pct[16];
            swprintf(pct, 16, L"%d%%", percent);
            progressText += L"  ·  ";
            progressText += pct;
        }
        if (started != 0 && !success) {
            unsigned long long seconds = (GetTickCount64() - started) / 1000;
            if (seconds > 0) {
                wchar_t elapsed[64];
                swprintf(elapsed, 64, L"  ·  %llu:%02llu", seconds / 60, seconds % 60);
                progressText += elapsed;
            }
        }
        DrawTextW(dc, progressText.c_str(), -1, &progressRect, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    if (!error.empty()) {
        SelectObject(dc, s->fontSmall);
        SetTextColor(dc, kError);
        RECT errorRect{margin, S(s, 436), width - margin, height - S(s, 44)};
        DrawTextW(dc, error.c_str(), -1, &errorRect, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    }

    if (!working && error.empty()) {
        SelectObject(dc, s->fontSmall);
        SetTextColor(dc, RGB(112, 124, 136));
        RECT note{margin, S(s, 430), width - margin, height - S(s, 42)};
        DrawTextW(dc,
                  L"No se descarga nada de internet: todo se lee de tu propia copia. Los saves existentes no se tocan.",
                  -1, &note, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    }

    // Footer.
    SelectObject(dc, s->fontSmall);
    SetTextColor(dc, RGB(84, 98, 112));
    RECT footer{margin, height - S(s, 28), width - margin, height - S(s, 8)};
    DrawTextW(dc, L"Luma Galaxy · instalador de datos · los archivos del juego no se distribuyen con el port", -1,
              &footer, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

void PaintBuffered(Installer* s, HDC dc) {
    RECT client{};
    GetClientRect(s->hwnd, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 0) {
        return;
    }
    if (EnsureBackBuffer(s, width, height)) {
        PaintInstaller(s, s->backDc);
        BitBlt(dc, 0, 0, width, height, s->backDc, 0, 0, SRCCOPY);
    } else {
        PaintInstaller(s, dc);
    }
}

// ---------------------------------------------------------------------------
// Window procedure and setup
// ---------------------------------------------------------------------------

void StartInstall(Installer* s, const std::wstring& path) {
    if (s->working || path.empty()) {
        return;
    }
    if (IsDirectory(path)) {
        if (FindGamePartition(path).empty()) {
            std::lock_guard<std::mutex> guard(s->lock);
            s->error = L"Esa carpeta no contiene un disco de Super Mario Galaxy extraído "
                       L"(necesita sys/main.dol, sys/fst.bin y files).";
            InvalidateRect(s->hwnd, nullptr, FALSE);
            return;
        }
        s->sourceIsFolder = true;
    } else if (IsFile(path)) {
        if (!IsDiscImage(path)) {
            std::lock_guard<std::mutex> guard(s->lock);
            s->error = L"Ese archivo no es una imagen de disco compatible. Usa .iso, .rvz, .wbfs, .gcz, .wia o .ciso.";
            InvalidateRect(s->hwnd, nullptr, FALSE);
            return;
        }
        s->sourceIsFolder = false;
    } else {
        return;
    }

    {
        std::lock_guard<std::mutex> guard(s->lock);
        s->source = path;
        s->phase = L"Preparando la instalación";
        s->status = L"Comprobando el archivo y el espacio libre";
        s->error.clear();
        s->percent = -1;
        s->working = true;
        s->success = false;
        s->started = GetTickCount64();
    }
    s->hot = 0;
    s->cancel.store(false);
    if (s->worker.joinable()) {
        s->worker.join();
    }
    s->worker = std::thread(WorkerMain, s);
    // Repaint while a phase has no progress lines (DolphinTool is quiet), so
    // the indeterminate bar keeps moving.
    SetTimer(s->hwnd, 2, 33, nullptr);
    InvalidateRect(s->hwnd, nullptr, FALSE);
}

void ChooseDiscImage(Installer* s) {
    wchar_t path[MAX_PATH * 2] = {};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = s->hwnd;
    dialog.lpstrFilter =
        L"Imágenes de disco (*.iso;*.rvz;*.wbfs;*.gcz;*.wia;*.ciso)\0*.iso;*.rvz;*.wbfs;*.gcz;*.wia;*.ciso\0"
        L"Todos los archivos (*.*)\0*.*\0\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
    dialog.lpstrTitle = L"Selecciona tu copia de Super Mario Galaxy";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    dialog.lpstrDefExt = L"iso";
    if (GetOpenFileNameW(&dialog)) {
        StartInstall(s, path);
    }
}

void ChooseExtractedFolder(Installer* s) {
    BROWSEINFOW browse{};
    browse.hwndOwner = s->hwnd;
    browse.lpszTitle = L"Selecciona la carpeta del disco extraído (con sys, env o DATA)";
    browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE item = SHBrowseForFolderW(&browse);
    if (item == nullptr) {
        return;
    }
    wchar_t path[MAX_PATH] = {};
    if (SHGetPathFromIDListW(item, path)) {
        StartInstall(s, path);
    }
    CoTaskMemFree(item);
}

int HitTestButton(Installer* s, POINT point) {
    // The buttons are painted as disabled while the installer works and must
    // not react to the pointer either (hover, hand cursor or click).
    if (s->working) {
        return 0;
    }
    if (PtInRect(&s->rcPrimary, point)) {
        return 1;
    }
    if (PtInRect(&s->rcFolder, point)) {
        return 2;
    }
    if (PtInRect(&s->rcExit, point)) {
        return 3;
    }
    return 0;
}

void CloseInstaller(Installer* s) {
    if (s->working) {
        int answer = MessageBoxW(s->hwnd, L"La instalación está en curso. ¿Cancelarla y salir?", L"Luma Galaxy",
                                 MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        if (answer != IDYES) {
            return;
        }
        s->cancel.store(true);
        HANDLE job = nullptr;
        {
            std::lock_guard<std::mutex> guard(s->lock);
            job = s->childJob;
        }
        if (job != nullptr) {
            TerminateJobObject(job, 1);
        }
        // Join without holding the lock: the worker publishes its last state
        // through it before returning.
        if (s->worker.joinable()) {
            s->worker.join();
        }
        s->working = false;
    }
    DestroyWindow(s->hwnd);
}

LRESULT CALLBACK InstallerProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    Installer* s = reinterpret_cast<Installer*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (message) {
    case WM_NCCREATE: {
        CREATESTRUCTW* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        s = static_cast<Installer*>(create->lpCreateParams);
        s->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
        return TRUE;
    }
    case WM_CREATE: {
        s = g_installer;
        s->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
        auto getDpi = reinterpret_cast<UINT(WINAPI*)(HWND)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        s->dpi = getDpi != nullptr ? static_cast<int>(getDpi(hwnd)) : 96;
        if (s->dpi < 96) {
            s->dpi = 96;
        }
        RecreateFonts(s);
        LayoutButtons(s);
        if (s->brushBg == nullptr) {
            s->brushBg = CreateSolidBrush(RGB(5, 10, 24));
        }
        s->started = 0;
        DragAcceptFiles(hwnd, TRUE);
        return 0;
    }
    case WM_DPICHANGED: {
        if (s == nullptr) {
            break;
        }
        s->dpi = HIWORD(wParam);
        RecreateFonts(s);
        LayoutButtons(s);
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested != nullptr) {
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        if (s != nullptr) {
            PaintBuffered(s, dc);
        }
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_ERASEBKGND: {
        // Once the back buffer exists, PaintBuffered covers every pixel with
        // an opaque frame; erasing first is what made the old direct-to-window
        // paint flicker. Before the first frame, paint the dark base colour so
        // no white window can show.
        if (s == nullptr || s->backDc == nullptr) {
            HDC dc = reinterpret_cast<HDC>(wParam);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            HBRUSH brush = s != nullptr && s->brushBg != nullptr
                               ? s->brushBg
                               : static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            FillRect(dc, &rc, brush);
        }
        return 1;
    }
    case WM_PRINTCLIENT: {
        if (s != nullptr) {
            PaintBuffered(s, reinterpret_cast<HDC>(wParam));
        }
        return 0;
    }
    case WM_SIZE: {
        if (s != nullptr) {
            // The back buffer follows the client size; the next paint recreates it.
            FreeBackBuffer(s);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (s == nullptr) {
            break;
        }
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        int hot = HitTestButton(s, point);
        if (hot != s->hot) {
            s->hot = hot;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_SETCURSOR: {
        if (s != nullptr && LOWORD(lParam) == HTCLIENT && s->hot != 0) {
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32649)));  // IDC_HAND
            return TRUE;
        }
        break;
    }
    case WM_LBUTTONUP: {
        if (s == nullptr || s->working) {
            return 0;
        }
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        int hot = HitTestButton(s, point);
        if (hot == 1) {
            ChooseDiscImage(s);
        } else if (hot == 2) {
            ChooseExtractedFolder(s);
        } else if (hot == 3) {
            CloseInstaller(s);
        }
        return 0;
    }
    case WM_KEYDOWN: {
        if (s == nullptr) {
            break;
        }
        if (wParam == VK_RETURN && !s->working) {
            ChooseDiscImage(s);
        } else if (wParam == VK_ESCAPE) {
            CloseInstaller(s);
        }
        return 0;
    }
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wParam);
        if (s == nullptr || s->working) {
            DragFinish(drop);
            return 0;
        }
        wchar_t path[MAX_PATH * 2] = {};
        if (DragQueryFileW(drop, 0, path, static_cast<UINT>(sizeof(path) / sizeof(path[0]))) > 0) {
            StartInstall(s, path);
        }
        DragFinish(drop);
        return 0;
    }
    case kMsgTick:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case kMsgDone: {
        if (s == nullptr) {
            break;
        }
        KillTimer(hwnd, 2);
        if (s->worker.joinable()) {
            s->worker.join();
        }
        if (wParam != 0) {
            SetTimer(hwnd, 1, 1100, nullptr);
        } else {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_TIMER:
        if (wParam == 1) {
            KillTimer(hwnd, 1);
            PostQuitMessage(0);
        } else if (wParam == 2) {
            if (s != nullptr && s->working) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_CLOSE:
        if (s != nullptr) {
            CloseInstaller(s);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

bool win_game_data_present(const std::wstring& dataDir) {
    if (!GameDataLooksComplete(dataDir)) {
        return false;
    }
    // Installs written by this version carry a completion marker. Without
    // one, a leftover game\_install means a cook stopped early, so the files
    // (fst.bin is copied first, language folders appear during conversion)
    // cannot be trusted. Older installs have no workspace and no marker.
    if (!IsFile(dataDir + kInstallMarker) && IsDirectory(dataDir + L"\\_install")) {
        return false;
    }
    return true;
}

bool win_install_game_data(const std::wstring& exeDir, const std::wstring& dataDir, const std::wstring& logDir) {
    Installer installer;
    installer.exeDir = exeDir;
    installer.dataDir = FullPath(dataDir);
    installer.logDir = logDir;
    installer.instance = GetModuleHandleW(nullptr);
    g_installer = &installer;

    wchar_t logPath[MAX_PATH * 2] = {};
    swprintf(logPath, MAX_PATH * 2, L"%s\\install.log", logDir.c_str());
    FILE* log = _wfopen(logPath, L"w, ccs=UTF-8");
    if (log != nullptr) {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        fwprintf(log, L"Luma Galaxy data installer %04u-%02u-%02u %02u:%02u:%02u\n",
                 now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
        fwprintf(log, L"  exe:  %s\n  data: %s\n", exeDir.c_str(), dataDir.c_str());
        fclose(log);
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    windowClass.lpfnWndProc = InstallerProc;
    windowClass.hInstance = installer.instance;
    windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    windowClass.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));      // IDI_APPLICATION
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&windowClass)) {
        g_installer = nullptr;
        CoUninitialize();
        return false;
    }

    int dpi = 96;
    auto getDpi = reinterpret_cast<UINT(WINAPI*)(HWND)>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (getDpi != nullptr) {
        dpi = static_cast<int>(getDpi(GetDesktopWindow()));
        if (dpi < 96) {
            dpi = 96;
        }
    }
    installer.dpi = dpi;

    RECT windowRect{0, 0, MulDiv(kClientWidth, dpi, 96), MulDiv(kClientHeight, dpi, 96)};
    AdjustWindowRectEx(&windowRect, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, 0);
    const int windowWidth = windowRect.right - windowRect.left;
    const int windowHeight = windowRect.bottom - windowRect.top;
    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int windowX = workArea.left + ((workArea.right - workArea.left) - windowWidth) / 2;
    const int windowY = workArea.top + ((workArea.bottom - workArea.top) - windowHeight) / 2;

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, kWindowClass, L"Luma Galaxy - Instalador de datos", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                windowX, windowY, windowWidth, windowHeight, nullptr, nullptr, installer.instance, &installer);
    if (hwnd == nullptr) {
        UnregisterClassW(kWindowClass, installer.instance);
        g_installer = nullptr;
        CoUninitialize();
        return false;
    }

    // Match the game window's dark frame and the pause menu's palette.
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));

    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    if (installer.worker.joinable()) {
        installer.worker.join();
    }
    const bool success = installer.success;

    if (installer.fontTitle != nullptr) DeleteObject(installer.fontTitle);
    if (installer.fontCaption != nullptr) DeleteObject(installer.fontCaption);
    if (installer.fontBody != nullptr) DeleteObject(installer.fontBody);
    if (installer.fontSmall != nullptr) DeleteObject(installer.fontSmall);
    if (installer.fontButton != nullptr) DeleteObject(installer.fontButton);
    if (installer.brushBg != nullptr) DeleteObject(installer.brushBg);
    FreeBackBuffer(&installer);

    DestroyWindow(hwnd);
    UnregisterClassW(kWindowClass, installer.instance);
    g_installer = nullptr;
    CoUninitialize();
    return success;
}
