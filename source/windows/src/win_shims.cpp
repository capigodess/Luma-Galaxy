// POSIX compatibility layer for the Windows build (see win_port.h).
//
// Files are opened in binary mode through the wide-character CRT entry points
// (host paths are UTF-8), time comes from QueryPerformanceCounter/GetSystemTime,
// and memory mapping is built on VirtualAlloc plus pagefile-backed sections so
// that the emulated MEM1/MEM2 banks can appear at their console addresses and
// at a second, uncached alias.
#include "win_port.h"
#include "dirent.h"

#include <string>
#include <vector>
#include <mutex>

#include <string.h>
#include <sys/stat.h>

extern "C" {

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
static int64_t performanceCounterNs() {
    static const int64_t frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart ? f.QuadPart : 1;
    }();
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    const int64_t ticks = counter.QuadPart;
    return (ticks / frequency) * 1000000000ll + ((ticks % frequency) * 1000000000ll) / frequency;
}

static int64_t fileTimeToUnixNs(const FILETIME& ft) {
    ULARGE_INTEGER value;
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    // 100 ns intervals between 1601-01-01 and 1970-01-01.
    constexpr uint64_t kEpoch = 116444736000000000ull;
    if (value.QuadPart <= kEpoch) return 0;
    return (int64_t)((value.QuadPart - kEpoch) * 100ull);
}

static int64_t processTimeNs(bool thread) {
    FILETIME creation, exit, kernel, user;
    BOOL ok = thread ? GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)
                     : GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user);
    if (!ok) return 0;
    ULARGE_INTEGER k, u;
    k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;   u.HighPart = user.dwHighDateTime;
    return (int64_t)((k.QuadPart + u.QuadPart) * 100ull);
}

int clock_gettime(clockid_t clock, struct timespec* ts) {
    if (!ts) {
        errno = EINVAL;
        return -1;
    }    int64_t ns;
    switch (clock) {
    case CLOCK_PROCESS_CPUTIME_ID: ns = processTimeNs(false); break;
    case CLOCK_THREAD_CPUTIME_ID: ns = processTimeNs(true); break;
    case CLOCK_REALTIME: {
        FILETIME ft;
        GetSystemTimePreciseAsFileTime(&ft);
        ns = fileTimeToUnixNs(ft);
        break;
    }
    default: ns = performanceCounterNs(); break;
    }
    ts->tv_sec = (time_t)(ns / 1000000000ll);
    ts->tv_nsec = (long)(ns % 1000000000ll);
    return 0;
}

// CPU time of the calling thread, in microseconds.  Defined here and not in
// perf.cpp: vgx_workload.h declares it weak, and a COFF weak definition ends
// up as an absolute zero, so the strong definition must live in a TU that
// never sees that declaration.
int64_t port_thread_cpu_us(void) {
    struct timespec ts = {};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

int nanosleep(const struct timespec* request, struct timespec* remaining) {
    if (!request) {
        errno = EINVAL;
        return -1;
    }
    int64_t ns = (int64_t)request->tv_sec * 1000000000ll + request->tv_nsec;
    if (ns > 0) {
        // Sleep's resolution is the scheduler tick; round up so a short sleep
        // still yields.
        DWORD ms = (DWORD)((ns + 999999ll) / 1000000ll);
        Sleep(ms ? ms : 1);
    }
    if (remaining) {
        remaining->tv_sec = 0;
        remaining->tv_nsec = 0;
    }
    return 0;
}

int usleep(unsigned int microseconds) {
    if (microseconds) Sleep((microseconds + 999u) / 1000u);
    return 0;
}

unsigned int sleep(unsigned int seconds) {
    Sleep(seconds * 1000u);
    return 0;
}

int gettimeofday(struct timeval* tv, void* tz) {
    (void)tz;
    if (!tv) return -1;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    tv->tv_sec = (long)ts.tv_sec;
    tv->tv_usec = (long)(ts.tv_nsec / 1000);
    return 0;
}

long sysconf(int name) {
    switch (name) {
    case _SC_PAGESIZE: return 4096;
    default: return -1;
    }
}

pid_t getpid(void) { return (pid_t)_getpid(); }

struct tm* port_localtime_r(const time_t* time, struct tm* out) {
    if (!time || !out) return nullptr;
    return localtime_s(out, time) == 0 ? out : nullptr;
}

struct tm* port_gmtime_r(const time_t* time, struct tm* out) {
    if (!time || !out) return nullptr;
    return gmtime_s(out, time) == 0 ? out : nullptr;
}

int port_setenv(const char* name, const char* value, int overwrite) {
    if (!name || !*name) return -1;
    if (!overwrite && getenv(name)) return 0;
    return _putenv_s(name, value ? value : "") == 0 ? 0 : -1;
}

// ---------------------------------------------------------------------------
// File descriptors: binary mode, UTF-8 paths, 64-bit offsets
// ---------------------------------------------------------------------------
static std::wstring widen(const char* path) {
    if (!path) return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    if (length <= 0) return std::wstring();
    std::wstring out((size_t)length, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, out.data(), length);
    out.resize((size_t)length - 1);
    return out;
}

// memfd stand-ins: a table entry is a pagefile-backed section created on the
// first mapping.  Values returned to the caller live above every CRT fd.
static constexpr int kMemFdBase = 0x10000;
struct MemFd {
    bool used = false;
    size_t size = 0;
    HANDLE section = nullptr;
};
static std::mutex sMemFdMutex;
static std::vector<MemFd> sMemFds;

static MemFd* lookupMemFd(int fd) {
    const int index = fd - kMemFdBase;
    if (index < 0 || (size_t)index >= sMemFds.size()) return nullptr;
    MemFd& entry = sMemFds[(size_t)index];
    return entry.used ? &entry : nullptr;
}

int memfd_create(const char* name, unsigned int flags) {
    (void)name;
    (void)flags;
    std::lock_guard<std::mutex> lock(sMemFdMutex);
    for (size_t i = 0; i < sMemFds.size(); ++i) {
        if (!sMemFds[i].used) {
            sMemFds[i] = MemFd{};
            sMemFds[i].used = true;
            return kMemFdBase + (int)i;
        }
    }
    sMemFds.emplace_back();
    sMemFds.back().used = true;
    return kMemFdBase + (int)(sMemFds.size() - 1);
}

int open(const char* path, int flags, ...) {
    int mode = 0;
    if (flags & _O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    const std::wstring wide = widen(path);
    if (wide.empty()) {
        errno = ENOENT;
        return -1;
    }
    int fd;
    if (flags & _O_CREAT) {
        fd = _wopen(wide.c_str(), flags | _O_BINARY, mode);
    } else {
        fd = _wopen(wide.c_str(), flags | _O_BINARY);
    }
    return fd;
}

int close(int fd) {
    if (fd >= kMemFdBase) {
        std::lock_guard<std::mutex> lock(sMemFdMutex);
        if (MemFd* entry = lookupMemFd(fd)) {
            // Open views keep the section alive after the handle is closed.
            if (entry->section) CloseHandle(entry->section);
            *entry = MemFd{};
            return 0;
        }
        errno = EBADF;
        return -1;
    }
    return _close(fd);
}

ssize_t read(int fd, void* buffer, size_t count) {
    if (count > 0x7fffffffu) count = 0x7fffffffu;
    return (ssize_t)_read(fd, buffer, (unsigned)count);
}

ssize_t write(int fd, const void* buffer, size_t count) {
    if (count > 0x7fffffffu) count = 0x7fffffffu;
    return (ssize_t)_write(fd, buffer, (unsigned)count);
}

int64_t lseek(int fd, int64_t offset, int whence) {
    return (int64_t)_lseeki64(fd, offset, whence);
}

int ftruncate(int fd, int64_t size) {
    if (fd >= kMemFdBase) {
        std::lock_guard<std::mutex> lock(sMemFdMutex);
        MemFd* entry = lookupMemFd(fd);
        if (!entry) {
            errno = EBADF;
            return -1;
        }
        if (entry->section) {
            errno = EINVAL;  // (the port always truncates before mapping)
            return -1;
        }
        entry->size = (size_t)size;
        return 0;
    }
    return _chsize_s(fd, size) == 0 ? 0 : -1;
}

// lseek+read/write are not atomic in the CRT; the disc reader can call pread
// from more than one host thread, so the pair is serialized here.
static std::mutex sFileMutex;

ssize_t pread(int fd, void* buffer, size_t count, int64_t offset) {
    if (count > 0x7fffffffu) count = 0x7fffffffu;
    std::lock_guard<std::mutex> lock(sFileMutex);
    if (_lseeki64(fd, offset, SEEK_SET) < 0) return -1;
    return (ssize_t)_read(fd, buffer, (unsigned)count);
}

ssize_t pwrite(int fd, const void* buffer, size_t count, int64_t offset) {
    if (count > 0x7fffffffu) count = 0x7fffffffu;
    std::lock_guard<std::mutex> lock(sFileMutex);
    if (_lseeki64(fd, offset, SEEK_SET) < 0) return -1;
    return (ssize_t)_write(fd, buffer, (unsigned)count);
}

int mkdir(const char* path, mode_t mode) {
    (void)mode;
    const std::wstring wide = widen(path);
    if (wide.empty()) {
        errno = ENOENT;
        return -1;
    }
    return _wmkdir(wide.c_str());
}

// POSIX rename() replaces an existing destination; the CRT's (like Windows'
// MoveFile) refuses to.  The game's save flow depends on the replacement: it
// writes the new banner to /tmp and moves it onto the previous one.
int rename(const char* from, const char* to) {
    const std::wstring wideFrom = widen(from);
    const std::wstring wideTo = widen(to);
    if (wideFrom.empty() || wideTo.empty()) {
        errno = ENOENT;
        return -1;
    }
    if (MoveFileExW(wideFrom.c_str(), wideTo.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return 0;
    }
    switch (GetLastError()) {
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        errno = EEXIST;
        break;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        errno = ENOENT;
        break;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        errno = EACCES;
        break;
    case ERROR_NOT_SAME_DEVICE:
        errno = EXDEV;
        break;
    default:
        errno = EIO;
        break;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Memory mapping
// ---------------------------------------------------------------------------
static DWORD pageProtection(int protection) {
    const int p = protection & (PROT_READ | PROT_WRITE | PROT_EXEC);
    switch (p) {
    case 0: return PAGE_NOACCESS;
    case PROT_READ: return PAGE_READONLY;
    case PROT_WRITE: return PAGE_READWRITE;
    case PROT_EXEC: return PAGE_EXECUTE;
    case PROT_READ | PROT_EXEC: return PAGE_EXECUTE_READ;
    case PROT_WRITE | PROT_EXEC: return PAGE_EXECUTE_READWRITE;
    case PROT_READ | PROT_WRITE: return PAGE_READWRITE;
    default: return PAGE_READWRITE;
    }
}

void* mmap(void* address, size_t size, int protection, int flags, int fd, off_t offset) {
    if (!size) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    (void)offset;
    const bool fixed = (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) != 0;

    if (fd >= kMemFdBase) {
        HANDLE section = nullptr;
        {
            std::lock_guard<std::mutex> lock(sMemFdMutex);
            MemFd* entry = lookupMemFd(fd);
            if (!entry) {
                errno = EBADF;
                return MAP_FAILED;
            }
            if (!entry->section) {
                entry->section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                                    (DWORD)((uint64_t)entry->size >> 32),
                                                    (DWORD)((uint64_t)entry->size & 0xffffffffu), nullptr);
                if (!entry->section) {
                    errno = ENOMEM;
                    return MAP_FAILED;
                }
            }
            section = entry->section;
        }
        void* view = MapViewOfFileEx(section, FILE_MAP_ALL_ACCESS, 0, 0, size, fixed ? address : nullptr);
        if (!view) {
            errno = ENOMEM;
            return MAP_FAILED;
        }
        return view;
    }

    if (fd >= 0) {
        const intptr_t osHandle = _get_osfhandle(fd);
        if (osHandle == -1) {
            errno = EBADF;
            return MAP_FAILED;
        }
        const DWORD protect = (protection & PROT_WRITE) ? PAGE_READWRITE : PAGE_READONLY;
        HANDLE section = CreateFileMappingW((HANDLE)osHandle, nullptr, protect, 0, 0, nullptr);
        if (!section) {
            errno = ENOMEM;
            return MAP_FAILED;
        }
        const DWORD access = (protection & PROT_WRITE) ? FILE_MAP_ALL_ACCESS : FILE_MAP_READ;
        void* view = MapViewOfFileEx(section, access, 0, 0, size, fixed ? address : nullptr);
        CloseHandle(section);
        if (!view) {
            errno = ENOMEM;
            return MAP_FAILED;
        }
        return view;
    }

    // Anonymous.  A PROT_NONE mapping reserves address space (the low pool),
    // and later commits carve pieces out of it.
    if ((protection & (PROT_READ | PROT_WRITE | PROT_EXEC)) == 0) {
        void* p = VirtualAlloc(fixed ? address : nullptr, size, MEM_RESERVE, PAGE_NOACCESS);
        if (!p || (fixed && p != address)) {
            if (p) VirtualFree(p, 0, MEM_RELEASE);
            errno = ENOMEM;
            return MAP_FAILED;
        }
        return p;
    }
    DWORD type = MEM_RESERVE | MEM_COMMIT;
    void* p = VirtualAlloc(fixed ? address : nullptr, size, type, pageProtection(protection));
    if (!p && fixed) {
        // A piece of an earlier reservation (the low pool): commit it.
        p = VirtualAlloc(address, size, MEM_COMMIT, pageProtection(protection));
    }
    if (!p || (fixed && p != address)) {
        if (p && !fixed) VirtualFree(p, 0, MEM_RELEASE);
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return p;
}

int munmap(void* address, size_t size) {
    if (!address) {
        errno = EINVAL;
        return -1;
    }
    MEMORY_BASIC_INFORMATION info;
    if (!VirtualQuery(address, &info, sizeof(info))) return -1;
    if (info.Type == MEM_MAPPED) {
        return UnmapViewOfFile(address) ? 0 : -1;
    }
    if ((void*)info.AllocationBase == address) {
        return VirtualFree(address, 0, MEM_RELEASE) ? 0 : -1;
    }
    return VirtualFree(address, size, MEM_DECOMMIT) ? 0 : -1;
}

int mprotect(void* address, size_t size, int protection) {
    DWORD old = 0;
    return VirtualProtect(address, size, pageProtection(protection), &old) ? 0 : -1;
}

int msync(void* address, size_t size, int flags) {
    (void)flags;
    return FlushViewOfFile(address, size) ? 0 : -1;
}

// ---------------------------------------------------------------------------
// Misc
// ---------------------------------------------------------------------------
// Aligned host allocations for the game's `new`.  The MSVC CRT's _aligned_malloc
// requires _aligned_free and its usable size needs the original alignment, so
// the block keeps a small header instead; port_aligned_free() releases the raw
// pointer.
namespace {
struct AlignedHeader {
    size_t size;
    void* raw;
};
}  // namespace

int posix_memalign(void** out, size_t alignment, size_t size) {
    if (!out || !alignment || (alignment & (alignment - 1))) return EINVAL;
    if (alignment < 16) alignment = 16;
    if (size > SIZE_MAX - alignment - sizeof(AlignedHeader)) return ENOMEM;
    void* raw = malloc(size + alignment + sizeof(AlignedHeader));
    if (!raw) return ENOMEM;
    const uintptr_t aligned =
        ((uintptr_t)raw + sizeof(AlignedHeader) + alignment - 1) & ~(uintptr_t)(alignment - 1);
    AlignedHeader* header = reinterpret_cast<AlignedHeader*>(aligned) - 1;
    header->size = size;
    header->raw = raw;
    *out = reinterpret_cast<void*>(aligned);
    return 0;
}

size_t malloc_usable_size(void* p) {
    if (!p) return 0;
    return (reinterpret_cast<AlignedHeader*>(p) - 1)->size;
}

void port_aligned_free(void* p) {
    if (!p) return;
    free((reinterpret_cast<AlignedHeader*>(p) - 1)->raw);
}

int setpriority(int which, id_t who, int priority) {
    (void)which; (void)who; (void)priority;
    return 0;
}

int getrusage(int who, void* usage) {
    (void)who;
    if (usage) memset(usage, 0, 144);  // (opaque; only diagnostic fields are read)
    return 0;
}

int strcasecmp(const char* a, const char* b) { return _stricmp(a, b); }
int strncasecmp(const char* a, const char* b, size_t n) { return _strnicmp(a, b, n); }

int sigaction(int sig, const struct sigaction* action, struct sigaction* old) {
    (void)sig;
    if (old) memset(old, 0, sizeof(*old));
    (void)action;
    return 0;
}

int sigemptyset(unsigned long* set) {
    if (set) *set = 0;
    return 0;
}

// ---------------------------------------------------------------------------
// dirent
// ---------------------------------------------------------------------------
struct PortDir {
    HANDLE handle = INVALID_HANDLE_VALUE;
    WIN32_FIND_DATAW data{};
    bool first = true;
    bool done = false;
    struct dirent entry{};
};

static void fillDirent(PortDir* dir) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, dir->data.cFileName, -1, dir->entry.d_name,
                                           (int)sizeof(dir->entry.d_name), nullptr, nullptr);
    if (length <= 0) dir->entry.d_name[0] = 0;
    dir->entry.d_type = (dir->data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 4 /*DT_DIR*/ : 8 /*DT_REG*/;
}

DIR* opendir(const char* path) {
    std::wstring wide = widen(path);
    if (wide.empty()) return nullptr;
    if (wide.back() != L'\\' && wide.back() != L'/') wide += L'\\';
    wide += L'*';
    PortDir* dir = new (std::nothrow) PortDir();
    if (!dir) return nullptr;
    dir->handle = FindFirstFileW(wide.c_str(), &dir->data);
    if (dir->handle == INVALID_HANDLE_VALUE) {
        delete dir;
        return nullptr;
    }
    fillDirent(dir);
    return dir;
}

struct dirent* readdir(DIR* dir) {
    if (!dir || dir->done) return nullptr;
    if (dir->first) {
        dir->first = false;
        return &dir->entry;
    }
    if (!FindNextFileW(dir->handle, &dir->data)) {
        dir->done = true;
        return nullptr;
    }
    fillDirent(dir);
    return &dir->entry;
}

int closedir(DIR* dir) {
    if (!dir) return -1;
    if (dir->handle != INVALID_HANDLE_VALUE) FindClose(dir->handle);
    delete dir;
    return 0;
}

// ---------------------------------------------------------------------------
// The MSL mathematics helpers (libs/MSL_C/source/math_api.c), which the port
// does not build: the decompiled game calls them from MathUtil.cpp, and
// ansi_fp.c's float printing.  The codes are MSL's own: 1 NaN, 2 infinity,
// 3 zero, 4 normal, 5 subnormal.
// ---------------------------------------------------------------------------
int __fpclassifyf(float f) {
    unsigned bits;
    memcpy(&bits, &f, sizeof(bits));
    switch (bits & 0x7F800000u) {
    case 0x7F800000u: return (bits & 0x007FFFFFu) ? 1 : 2;
    case 0u: return (bits & 0x007FFFFFu) ? 5 : 3;
    default: return 4;
    }
}

int __fpclassifyd(double d) {
    unsigned long long bits;
    memcpy(&bits, &d, sizeof(bits));
    switch (static_cast<unsigned>((bits >> 52) & 0x7FFull)) {
    case 0x7FFu: return (bits & 0x000FFFFFFFFFFFFFull) ? 1 : 2;
    case 0u: return (bits & 0x000FFFFFFFFFFFFFull) ? 5 : 3;
    default: return 4;
    }
}

int __signbitf(float f) {
    unsigned bits;
    memcpy(&bits, &f, sizeof(bits));
    return (bits & 0x80000000u) ? 1 : 0;
}

int __signbitd(double d) {
    unsigned long long bits;
    memcpy(&bits, &d, sizeof(bits));
    return (bits >> 63) ? 1 : 0;
}

}  // extern "C"
