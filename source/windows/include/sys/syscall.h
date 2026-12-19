#pragma once
// POSIX <sys/syscall.h> for the Windows build of the port.  The platform
// sources only ask for the calling thread's id (diagnostics).
#include "../win_port.h"
#define SYS_gettid 186
#define __NR_memfd_create 319
static __inline long port_syscall_gettid(long number) {
    (void)number;
    return (long)GetCurrentThreadId();
}
#define syscall(number, ...) port_syscall_gettid((long)(number))
