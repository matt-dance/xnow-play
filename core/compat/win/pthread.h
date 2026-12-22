// SPDX-License-Identifier: GPL-3.0-or-later
// The part of pthreads the core uses, on Win32 primitives that are allowed in UWP.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <process.h>
#include <stdlib.h>
typedef SRWLOCK pthread_mutex_t;
typedef HANDLE pthread_t;
#define PTHREAD_MUTEX_INITIALIZER SRWLOCK_INIT
static inline int pthread_mutex_init(pthread_mutex_t* m, const void* a) { (void)a; InitializeSRWLock(m); return 0; }
static inline int pthread_mutex_destroy(pthread_mutex_t* m) { (void)m; return 0; }
static inline int pthread_mutex_lock(pthread_mutex_t* m) { AcquireSRWLockExclusive(m); return 0; }
static inline int pthread_mutex_unlock(pthread_mutex_t* m) { ReleaseSRWLockExclusive(m); return 0; }
typedef struct { void* (*run)(void*); void* arg; } opennow_thread_start;
static inline unsigned __stdcall opennow_thread_entry(void* p) {
    opennow_thread_start s = *(opennow_thread_start*)p; free(p); s.run(s.arg); return 0;
}
static inline int pthread_create(pthread_t* t, const void* a, void* (*run)(void*), void* arg) {
    (void)a;
    opennow_thread_start* s = (opennow_thread_start*)malloc(sizeof(*s));
    if (!s) return 12;
    s->run = run; s->arg = arg;
    *t = (HANDLE)_beginthreadex(NULL, 0, opennow_thread_entry, s, 0, NULL);
    if (!*t) { free(s); return 11; }
    return 0;
}
static inline int pthread_join(pthread_t t, void** r) {
    (void)r; WaitForSingleObject(t, INFINITE); CloseHandle(t); return 0;
}
