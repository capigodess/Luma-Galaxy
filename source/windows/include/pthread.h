// Minimal POSIX threads for the Windows port.
//
// The platform layer uses pthreads only for its own host threads (the renderer,
// the audio mixer, the alarm/log helpers) and for the guest OSThreads.  The
// guest OSThreads need a stack at an address chosen by port_low_alloc(), so
// win_thread.cpp runs the body on that stack through a small MASM trampoline.
#pragma once

#include "win_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WinPthread* pthread_t;
typedef void* (*pthread_start_routine)(void*);

typedef struct pthread_attr_t {
    size_t stacksize;
    void* stackaddr;
} pthread_attr_t;

int pthread_attr_init(pthread_attr_t* attr);
int pthread_attr_destroy(pthread_attr_t* attr);
int pthread_attr_setstacksize(pthread_attr_t* attr, size_t stacksize);
int pthread_attr_setstack(pthread_attr_t* attr, void* stackaddr, size_t stacksize);

int pthread_create(pthread_t* thread, const pthread_attr_t* attr, pthread_start_routine start, void* arg);
int pthread_join(pthread_t thread, void** retval);
int pthread_detach(pthread_t thread);
void pthread_exit(void* retval);
pthread_t pthread_self(void);
int pthread_equal(pthread_t a, pthread_t b);
int pthread_kill(pthread_t thread, int sig);

// The host thread that owns the SDL window registers itself so pthread_self()
// and the diagnostics have a stable identity.
void port_pthread_init_main(void);

#ifdef __cplusplus
}
#endif
