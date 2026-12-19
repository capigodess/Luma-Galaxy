// pthreads for the Windows port.  See pthread.h.
#include "pthread.h"

#include <new>

extern "C" void win_call_on_stack(void* stackTop, void* (*entry)(void*), void* arg);

struct WinPthread {
    HANDLE handle = nullptr;
    DWORD id = 0;
    void* (*func)(void*) = nullptr;
    void* arg = nullptr;
    void* result = nullptr;
    void* stackaddr = nullptr;
    size_t stacksize = 0;
    bool detached = false;
    bool finished = false;
};

static thread_local WinPthread* tlsCurrent = nullptr;

static unsigned __stdcall winThreadEntry(void* parameter) {
    WinPthread* self = static_cast<WinPthread*>(parameter);
    tlsCurrent = self;
    void* result;
    if (self->stackaddr && self->stacksize) {
        win_call_on_stack(static_cast<char*>(self->stackaddr) + self->stacksize, self->func, self->arg);
        result = nullptr;  // (the body normally ends through pthread_exit/ExitThread)
    } else {
        result = self->func(self->arg);
    }
    self->result = result;
    self->finished = true;
    return 0;
}

extern "C" {

int pthread_attr_init(pthread_attr_t* attr) {
    if (!attr) return EINVAL;
    attr->stacksize = 0;
    attr->stackaddr = nullptr;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t* attr) {
    (void)attr;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t* attr, size_t stacksize) {
    if (!attr) return EINVAL;
    attr->stacksize = stacksize;
    return 0;
}

int pthread_attr_setstack(pthread_attr_t* attr, void* stackaddr, size_t stacksize) {
    if (!attr || !stackaddr || stacksize < 16 * 1024) return EINVAL;
    attr->stackaddr = stackaddr;
    attr->stacksize = stacksize;
    return 0;
}

int pthread_create(pthread_t* out, const pthread_attr_t* attr, pthread_start_routine start, void* arg) {
    if (!out || !start) return EINVAL;
    WinPthread* thread = new (std::nothrow) WinPthread();
    if (!thread) return EAGAIN;
    thread->func = start;
    thread->arg = arg;
    if (attr) {
        thread->stackaddr = attr->stackaddr;
        thread->stacksize = attr->stacksize;
    }
    unsigned id = 0;
    const unsigned stackSize = thread->stackaddr ? 0u : (unsigned)thread->stacksize;
    uintptr_t handle = _beginthreadex(nullptr, stackSize, winThreadEntry, thread, 0, &id);
    if (!handle) {
        delete thread;
        return EAGAIN;
    }
    thread->handle = (HANDLE)handle;
    thread->id = (DWORD)id;
    *out = thread;
    return 0;
}

int pthread_join(pthread_t thread, void** retval) {
    if (!thread) return EINVAL;
    if (thread->handle) {
        WaitForSingleObject(thread->handle, INFINITE);
        if (retval) *retval = thread->result;
        CloseHandle(thread->handle);
        thread->handle = nullptr;
    }
    delete thread;
    return 0;
}

int pthread_detach(pthread_t thread) {
    if (!thread) return EINVAL;
    thread->detached = true;
    return 0;
}

void pthread_exit(void* retval) {
    if (tlsCurrent) {
        tlsCurrent->result = retval;
        tlsCurrent->finished = true;
    }
    ExitThread(0);
}

pthread_t pthread_self(void) {
    if (tlsCurrent) return tlsCurrent;
    // A host thread the port did not create (SDL's audio thread, the CRT's
    // helpers): give it a stable identity of its own.
    WinPthread* self = new (std::nothrow) WinPthread();
    if (!self) return nullptr;
    self->id = GetCurrentThreadId();
    self->detached = true;
    tlsCurrent = self;
    return self;
}

int pthread_equal(pthread_t a, pthread_t b) { return a == b; }

int pthread_kill(pthread_t thread, int sig) {
    (void)thread;
    (void)sig;
    return 0;  // (cross-thread backtraces are not used on Windows)
}

void port_pthread_init_main(void) { (void)pthread_self(); }

}  // extern "C"
