// Windows compatibility layer for the platform sources.
//
// The port's platform layer was written against a POSIX host (mmap, pthreads,
// open/read/lseek, clock_gettime, dirent...).  This header and win_shims.cpp
// provide the same calls on Windows, so the game-side code in decomp/ and the
// renderer stay untouched.  It is force-included into platform translation
// units only (never into decomp/), because the Windows headers define macros
// that would collide with the game's own names.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _CRT_NONSTDC_NO_WARNINGS
#define _CRT_NONSTDC_NO_WARNINGS
#endif

#ifndef _CRT_DECLARE_NONSTDC_NAMES
// The CRT's deprecated POSIX spellings (open, close, read, write, lseek) would
// collide with the port's own 64-bit versions below.
#define _CRT_DECLARE_NONSTDC_NAMES 0
#endif
#include <windows.h>
#include <io.h>
#include <direct.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>
#include <BaseTsd.h>

// The MSVC CRT's off_t is 32 bits; the port reads multi-gigabyte disc files.
// The macro is defined after every CRT header has been parsed and rewrites the
// port's own declarations and call sites from here on.
#define off_t long long

#ifdef __cplusplus
extern "C" {
#endif

// ---------------------------------------------------------------------------
// Types the POSIX headers would have provided
// ---------------------------------------------------------------------------
#if !defined(_SSIZE_T_DEFINED) && !defined(_SSIZE_T_DEFINED_)
typedef SSIZE_T ssize_t;
#define _SSIZE_T_DEFINED
#endif
#ifndef _MODE_T_DEFINED
typedef unsigned short mode_t;
#define _MODE_T_DEFINED
#endif
#ifndef _PID_T_DEFINED
typedef int pid_t;
#define _PID_T_DEFINED
#endif
#ifndef _ID_T_DEFINED
typedef unsigned int id_t;
#define _ID_T_DEFINED
#endif
typedef int clockid_t;
#ifndef _TIMEVAL_DEFINED
#define _TIMEVAL_DEFINED
struct timeval {
    long tv_sec;
    long tv_usec;
};
#endif

// ---------------------------------------------------------------------------
// open()/pread()/lseek(): POSIX flags and binary mode
// ---------------------------------------------------------------------------
// _CRT_DECLARE_NONSTDC_NAMES 0 above also removed the CRT's POSIX spellings of
// the open() flags; restore them for the platform sources.
#ifndef O_RDONLY
#define O_RDONLY _O_RDONLY
#define O_WRONLY _O_WRONLY
#define O_RDWR _O_RDWR
#define O_ACCMODE _O_ACCMODE
#define O_APPEND _O_APPEND
#define O_CREAT _O_CREAT
#define O_TRUNC _O_TRUNC
#define O_EXCL _O_EXCL
#define O_BINARY _O_BINARY
#define O_TEXT _O_TEXT
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#ifndef O_DIRECT
#define O_DIRECT 0
#endif
#ifndef O_SYNC
#define O_SYNC 0
#endif
#ifndef O_DSYNC
#define O_DSYNC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#ifndef S_IRUSR
#define S_IRUSR _S_IREAD
#define S_IWUSR _S_IWRITE
#define S_IXUSR 0
#endif

// Binary file I/O: the platform layer reads the cooked disc, saves and movies,
// so text-mode CRLF translation must never happen.  These carry POSIX names so
// that member functions called read/write/open/close keep working; `off_t` is
// widened to 64 bits below because the cooked disc holds files over 4 GiB.
int open(const char* path, int flags, ...);
int close(int fd);
ssize_t read(int fd, void* buffer, size_t count);
ssize_t write(int fd, const void* buffer, size_t count);
int64_t lseek(int fd, int64_t offset, int whence);
int ftruncate(int fd, int64_t size);
ssize_t pread(int fd, void* buffer, size_t count, int64_t offset);
ssize_t pwrite(int fd, const void* buffer, size_t count, int64_t offset);
int mkdir(const char* path, mode_t mode);
int port_setenv(const char* name, const char* value, int overwrite);
struct tm* port_localtime_r(const time_t* time, struct tm* out);
struct tm* port_gmtime_r(const time_t* time, struct tm* out);

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
#ifndef CLOCK_PROCESS_CPUTIME_ID
#define CLOCK_PROCESS_CPUTIME_ID 2
#endif
#ifndef CLOCK_THREAD_CPUTIME_ID
#define CLOCK_THREAD_CPUTIME_ID 3
#endif
int clock_gettime(clockid_t clock, struct timespec* ts);
int nanosleep(const struct timespec* request, struct timespec* remaining);
int usleep(unsigned int microseconds);
unsigned int sleep(unsigned int seconds);
int gettimeofday(struct timeval* tv, void* tz);
long sysconf(int name);
#ifndef _SC_PAGESIZE
#define _SC_PAGESIZE 30
#define _SC_PAGE_SIZE 30
#endif

// ---------------------------------------------------------------------------
// Memory mapping (win_shims.cpp): VirtualAlloc / pagefile-backed sections
// ---------------------------------------------------------------------------
#ifndef PROT_NONE
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#endif
#ifndef MAP_SHARED
#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_FIXED_NOREPLACE 0x100000
#define MAP_FAILED ((void*)-1)
#endif
void* mmap(void* address, size_t size, int protection, int flags, int fd, off_t offset);
int munmap(void* address, size_t size);
int mprotect(void* address, size_t size, int protection);
int msync(void* address, size_t size, int flags);
int memfd_create(const char* name, unsigned int flags);

// ---------------------------------------------------------------------------
// Misc POSIX
// ---------------------------------------------------------------------------
int posix_memalign(void** out, size_t alignment, size_t size);
size_t malloc_usable_size(void* p);
void port_aligned_free(void* p);
pid_t getpid(void);
int setpriority(int which, id_t who, int priority);
int getrusage(int who, void* usage);
#define PRIO_PROCESS 0
#define RUSAGE_SELF 0

int strcasecmp(const char* a, const char* b);
int strncasecmp(const char* a, const char* b, size_t n);

// Signals: the platform only uses SIGURG for native backtraces, which are
// disabled on Windows; a minimal sigaction keeps the code compiling.
#ifndef SIGURG
#define SIGURG 16
#endif
typedef void (*win_sighandler_t)(int);
struct sigaction {
    win_sighandler_t sa_handler;
    unsigned long sa_mask;
    int sa_flags;
};
#ifndef SA_SIGINFO
#define SA_SIGINFO 0
#endif
#ifndef SA_RESETHAND
#define SA_RESETHAND 0
#endif
int sigaction(int sig, const struct sigaction* action, struct sigaction* old);
int sigemptyset(unsigned long* set);

#ifdef __cplusplus
}
#endif

// The POSIX spellings used by the platform sources.
#define setenv port_setenv
#define localtime_r port_localtime_r
#define gmtime_r port_gmtime_r

// Windows headers leave these generic names around; the game headers declare
// methods with some of them, so hide the ones that are never used through the
// bare name in the port.
#undef CreateFile
#undef CreateFileMapping
#undef OpenFile
#undef DeleteFile
#undef MoveFile
#undef CopyFile
#undef GetObject
#undef DrawText
#undef LoadString
#undef LoadImage
#undef SendMessage
#undef PostMessage
#undef GetMessage
#undef PeekMessage
#undef DispatchMessage
#undef GetCurrentTime
#undef GetCurrentThread
#undef GetCurrentProcess
#undef CreateThread
#undef CreateEvent
#undef CreateMutex
#undef CreateSemaphore
#undef WaitForSingleObject
#undef FindFirstFile
#undef FindNextFile
#undef FindClose
#undef GetFileAttributes
#undef SetFileAttributes
#undef GetModuleHandle
#undef GetModuleFileName
#undef GetCommandLine
#undef GetEnvironmentVariable
#undef SetEnvironmentVariable
#undef GetTempPath
#undef GetFullPathName
#undef GetUserName
#undef GetComputerName
#undef MessageBox
#undef PlaySound
#undef GetWindowText
#undef SetWindowText
#undef GetWindowLong
#undef SetWindowLong
#undef GetWindowRect
#undef GetClientRect
#undef InvalidateRect
#undef BeginPaint
#undef EndPaint
#undef GetDC
#undef ReleaseDC
#undef TextOut
#undef Rectangle
#undef Ellipse
#undef Polygon
// Legacy 16-bit spellings and the GDI colour macro, which collide with the
// port's own identifiers (settings_draw.cpp has its own RGB, vr_settings.cpp a
// local named `near`).
#undef RGB
#undef near
#undef far
// The GDI text macros rename the font APIs (nw4r::ut::Font::GetCharWidth and
// friends), so every TU that includes the decomp's font headers would declare
// members with a different name than the definition does.
#undef GetCharWidth
#undef GetCharHeight
#undef GetTextMetrics
#undef GetTextExtentPoint
#undef GetTextFace
#undef GetCharABCWidths
#undef GetGlyphOutline
#undef GetKerningPairs
#undef GetOutlineTextMetrics
#undef SetTextJustification
#undef CreateFont
#undef CreateFontIndirect
#undef AddFontResource
#undef EnumFonts
#undef EnumFontFamilies
#undef GetStockObject

// ---------------------------------------------------------------------------
// POSIX spellings for the CRT's file/process functions
// ---------------------------------------------------------------------------
// The MSVC CRT keeps 32-bit off_t and a 32-bit st_size in `struct stat`.  The
// cooked disc holds files of several hundred MiB, so stat()/fstat() are mapped
// to their 64-bit variants (the macro also rewrites `struct stat`, which then
// names `struct _stat64` in the same sources).
#define stat _stat64
#define fstat _fstat64
#define lstat _stat64
#define fsync _commit
#define rmdir _rmdir
#define unlink _unlink
#define access _access
#define setenv port_setenv
#define localtime_r port_localtime_r
#define gmtime_r port_gmtime_r
