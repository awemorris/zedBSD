/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_PTHREAD_H
#define LIBC_PTHREAD_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include <sched.h>
#include <time.h>
#include <sys/types.h>

#define PTHREAD_MUTEX_INITIALIZER {0,0,0,0,0,0}
#define PTHREAD_COND_INITIALIZER {0,0,CLOCK_REALTIME}
#define PTHREAD_ONCE_INIT {0}
#define PTHREAD_RWLOCK_INITIALIZER {0,0,0,0,0}
#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1
#define PTHREAD_MUTEX_NORMAL 0
#define PTHREAD_MUTEX_RECURSIVE 1
#define PTHREAD_MUTEX_ERRORCHECK 2
/* The type pthread_mutexattr_init() gives a mutex: the normal type. */
#define PTHREAD_MUTEX_DEFAULT PTHREAD_MUTEX_NORMAL
#define PTHREAD_MUTEX_STALLED 0
#define PTHREAD_MUTEX_ROBUST 1
#define PTHREAD_PROCESS_PRIVATE 0
#define PTHREAD_PROCESS_SHARED 1
#define PTHREAD_CANCELED ((void *)-1)
#define PTHREAD_CANCEL_ENABLE 0
#define PTHREAD_CANCEL_DISABLE 1
#define PTHREAD_CANCEL_DEFERRED 0
#define PTHREAD_CANCEL_ASYNCHRONOUS 1
#define PTHREAD_STACK_MIN 65536U
#define PTHREAD_BARRIER_SERIAL_THREAD (-1)
/*
 * A pthread_t that names no thread.  A thread is named by its kernel thread
 * identifier, and the kernel gives a user thread an identifier of 1 or more.
 */
#define PTHREAD_NULL ((pthread_t)0)

/*
 * The thread types themselves (pthread_t, pthread_mutex_t and the rest) are
 * defined in <sys/types.h>, included above, as POSIX places them there.
 */

struct __pthread_cleanup {
	void (*routine)(void *);
	void *argument;
	struct __pthread_cleanup *previous;
};

int pthread_create(pthread_t *,const pthread_attr_t *,void *(*)(void *),void *);
void pthread_exit(void *) __attribute__((__noreturn__));
int pthread_join(pthread_t,void **); int pthread_detach(pthread_t);
pthread_t pthread_self(void); int pthread_equal(pthread_t,pthread_t);
int pthread_attr_init(pthread_attr_t *); int pthread_attr_destroy(pthread_attr_t *);
int pthread_attr_setdetachstate(pthread_attr_t *,int); int pthread_attr_getdetachstate(const pthread_attr_t *,int *);
int pthread_attr_setstacksize(pthread_attr_t *,size_t); int pthread_attr_getstacksize(const pthread_attr_t *,size_t *);
int pthread_attr_setguardsize(pthread_attr_t *,size_t); int pthread_attr_getguardsize(const pthread_attr_t *,size_t *);
int pthread_attr_setstack(pthread_attr_t *,void *,size_t); int pthread_attr_getstack(const pthread_attr_t *,void **,size_t *);
int pthread_attr_getschedparam(const pthread_attr_t *,struct sched_param *);
int pthread_attr_setschedparam(pthread_attr_t *,const struct sched_param *);
int pthread_getcpuclockid(pthread_t,clockid_t *);
int pthread_getschedparam(pthread_t,int *,struct sched_param *);
int pthread_setschedparam(pthread_t,int,const struct sched_param *);
int pthread_mutex_init(pthread_mutex_t *,const pthread_mutexattr_t *); int pthread_mutex_destroy(pthread_mutex_t *);
int pthread_mutexattr_init(pthread_mutexattr_t *); int pthread_mutexattr_destroy(pthread_mutexattr_t *);
int pthread_mutexattr_gettype(const pthread_mutexattr_t *,int *);
int pthread_mutexattr_settype(pthread_mutexattr_t *,int); int pthread_mutexattr_setpshared(pthread_mutexattr_t *,int);
int pthread_mutexattr_getpshared(const pthread_mutexattr_t *,int *);
int pthread_mutexattr_getrobust(const pthread_mutexattr_t *,int *);
int pthread_mutexattr_setrobust(pthread_mutexattr_t *,int);
int pthread_mutex_consistent(pthread_mutex_t *);
int pthread_mutex_lock(pthread_mutex_t *); int pthread_mutex_trylock(pthread_mutex_t *); int pthread_mutex_timedlock(pthread_mutex_t *,const struct timespec *); int pthread_mutex_unlock(pthread_mutex_t *);
int pthread_mutex_clocklock(pthread_mutex_t *mutex, clockid_t clock,
	const struct timespec *abstime);
int pthread_cond_init(pthread_cond_t *,const pthread_condattr_t *); int pthread_cond_destroy(pthread_cond_t *);
int pthread_condattr_init(pthread_condattr_t *); int pthread_condattr_destroy(pthread_condattr_t *);
int pthread_condattr_setpshared(pthread_condattr_t *,int);
int pthread_condattr_getpshared(const pthread_condattr_t *,int *);
int pthread_condattr_setclock(pthread_condattr_t *,clockid_t); int pthread_condattr_getclock(const pthread_condattr_t *,clockid_t *);
int pthread_cond_wait(pthread_cond_t *,pthread_mutex_t *); int pthread_cond_timedwait(pthread_cond_t *,pthread_mutex_t *,const struct timespec *);
int pthread_cond_clockwait(pthread_cond_t *condition, pthread_mutex_t *mutex,
	clockid_t clock, const struct timespec *abstime);
int pthread_cond_signal(pthread_cond_t *); int pthread_cond_broadcast(pthread_cond_t *);
int pthread_rwlock_init(pthread_rwlock_t *,const pthread_rwlockattr_t *);
int pthread_rwlock_destroy(pthread_rwlock_t *); int pthread_rwlock_rdlock(pthread_rwlock_t *);
int pthread_rwlock_tryrdlock(pthread_rwlock_t *); int pthread_rwlock_timedrdlock(pthread_rwlock_t *,const struct timespec *); int pthread_rwlock_wrlock(pthread_rwlock_t *);
int pthread_rwlock_trywrlock(pthread_rwlock_t *); int pthread_rwlock_timedwrlock(pthread_rwlock_t *,const struct timespec *); int pthread_rwlock_unlock(pthread_rwlock_t *);
int pthread_rwlock_clockrdlock(pthread_rwlock_t *lock, clockid_t clock,
	const struct timespec *abstime);
int pthread_rwlock_clockwrlock(pthread_rwlock_t *lock, clockid_t clock,
	const struct timespec *abstime);
int pthread_rwlockattr_init(pthread_rwlockattr_t *); int pthread_rwlockattr_destroy(pthread_rwlockattr_t *);
int pthread_rwlockattr_setpshared(pthread_rwlockattr_t *,int);
int pthread_rwlockattr_getpshared(const pthread_rwlockattr_t *,int *);
int pthread_barrier_init(pthread_barrier_t *,const pthread_barrierattr_t *,unsigned);
int pthread_barrier_destroy(pthread_barrier_t *); int pthread_barrier_wait(pthread_barrier_t *);
int pthread_barrierattr_init(pthread_barrierattr_t *); int pthread_barrierattr_destroy(pthread_barrierattr_t *);
int pthread_barrierattr_setpshared(pthread_barrierattr_t *,int);
int pthread_barrierattr_getpshared(const pthread_barrierattr_t *,int *);
int pthread_spin_init(pthread_spinlock_t *,int); int pthread_spin_destroy(pthread_spinlock_t *);
int pthread_spin_lock(pthread_spinlock_t *); int pthread_spin_trylock(pthread_spinlock_t *);
int pthread_spin_unlock(pthread_spinlock_t *);
int pthread_once(pthread_once_t *,void (*)(void));
int pthread_key_create(pthread_key_t *,void (*)(void *)); int pthread_key_delete(pthread_key_t);
int pthread_setspecific(pthread_key_t,const void *); void *pthread_getspecific(pthread_key_t);
int pthread_sigmask(int,const sigset_t *,sigset_t *); int pthread_kill(pthread_t,int);
int pthread_cancel(pthread_t); int pthread_setcancelstate(int,int *);
int pthread_setcanceltype(int,int *); void pthread_testcancel(void);
int pthread_atfork(void (*)(void),void (*)(void),void (*)(void));
int pthread_getconcurrency(void);

/*
 * A thread's name, as the BSD and GNU libraries give it (not in POSIX): at
 * most 15 bytes and a NUL; pthread_setname_np refuses a longer one with
 * ERANGE, pthread_getname_np a buffer too small for the name.
 */
int pthread_setname_np(pthread_t thread, const char *name);
int pthread_getname_np(pthread_t thread, char *name, size_t size);
int pthread_getattr_np(pthread_t thread, pthread_attr_t *attr);
int pthread_attr_get_np(pthread_t thread, pthread_attr_t *attr);
int pthread_setconcurrency(int);
void __pthread_cleanup_push(struct __pthread_cleanup *,
	void (*)(void *),void *);
void __pthread_cleanup_pop(struct __pthread_cleanup *,int);

#define pthread_cleanup_push(routine,argument) do { \
	struct __pthread_cleanup __pthread_cleanup_record; \
	__pthread_cleanup_push(&__pthread_cleanup_record,(routine),(argument));

#define pthread_cleanup_pop(execute) \
	__pthread_cleanup_pop(&__pthread_cleanup_record,(execute)); \
} while (0)

#ifdef __cplusplus
}
#endif

#endif
