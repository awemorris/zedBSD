/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_SYS_TYPES_H
#define LIBC_SYS_TYPES_H

#include <features.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Which user ABI these declarations describe.  A build inside this repository
 * says so on the command line, because the kernel also compiles these headers
 * and may be describing a user ABI narrower than its own.  A program compiled
 * on the machine has no such build to speak for it, and for a program the
 * answer is never in doubt: the user ABI it is part of is the one it is being
 * compiled for, which the compiler already states.
 */
#ifndef KERN_USER_ABI_LP64
#ifdef __LP64__
#define KERN_USER_ABI_LP64 1
#endif
#endif

#include <uapi/types.h>

/*
 * The type a memory address had before void * existed.  It is kept because
 * interfaces written then still name it.
 */
typedef char *caddr_t;

/*
 * The split of a device number into a major and a minor number: the class of
 * the device in the upper 16 bits and its unit in the lower 16 (cdev(9)).  The
 * reserved names are always here so that <sys/sysmacros.h> can name them.  The
 * short names major(), minor() and makedev() are not defined here: as in glibc
 * only <sys/sysmacros.h> shows them, because portable code uses them as
 * identifiers.
 */
#define __LIBC_DEV_MAJOR(d)	((unsigned int)(((dev_t)(d) >> 16) & 0xffffU))
#define __LIBC_DEV_MINOR(d)	((unsigned int)((dev_t)(d) & 0xffffU))
#define __LIBC_DEV_MAKE(M, m)	((dev_t)((((dev_t)(M) & 0xffffU) << 16) | ((dev_t)(m) & 0xffffU)))

#if __LIBC_BSD_VISIBLE
/*
 * The short names of the unsigned types and the fixed-width names of BSD,
 * which older interfaces and much portable software still use.
 */
typedef unsigned char u_char;
typedef unsigned short u_short;
typedef unsigned int u_int;
typedef unsigned long u_long;
typedef unsigned short ushort;
typedef unsigned int uint;
typedef uint8_t u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;
typedef int64_t quad_t;
typedef uint64_t u_quad_t;
#endif

/*
 * A processor time in the units of CLOCKS_PER_SEC or of sysconf(_SC_CLK_TCK),
 * as clock() and times() report it.  <time.h> and <sys/times.h> take it from
 * here so that a program including both sees one definition.
 */
typedef long clock_t;

/*
 * The name of a System V IPC object, as ftok() makes it.  <sys/ipc.h> takes
 * it from here.
 */
typedef int key_t;

/*
 * The scheduling parameters of a thread or a process.  <sched.h> is where a
 * program looks for it; it is defined here because a thread attribute object
 * below carries one by value, and <sched.h> includes this header.
 */
struct sched_param {
	int sched_priority;
};

/*
 * The thread types.  <pthread.h> declares the functions that work on them
 * and the initializers that fill them; the objects themselves are defined
 * here so that a program can hold one, or name its size, with only
 * <sys/types.h>.  A thread is named by the kernel's thread identifier, and
 * every lock and condition is a plain structure the C library waits on with
 * a futex, so none of them owns memory outside itself.
 */
typedef tid_t pthread_t;
typedef unsigned pthread_key_t;
typedef struct __pthread_attr { size_t stacksize, guardsize; void *stackaddr; int detachstate, stackset; struct sched_param schedparam; } pthread_attr_t;
typedef struct { volatile uint32_t locked; pthread_t owner; unsigned count, type, pshared, robust; } pthread_mutex_t;
typedef struct { unsigned type, pshared, robust; } pthread_mutexattr_t;
typedef struct { volatile uint32_t sequence; unsigned pshared, clock; } pthread_cond_t;
typedef struct { unsigned clock, pshared; } pthread_condattr_t;
typedef struct { volatile uint32_t state; } pthread_once_t;
typedef struct { volatile uint32_t guard, sequence; unsigned readers, writer, pshared; } pthread_rwlock_t;
typedef struct { unsigned pshared; } pthread_rwlockattr_t;
typedef struct { volatile uint32_t guard, sequence; unsigned count, trip, pshared; } pthread_barrier_t;
typedef struct { unsigned pshared; } pthread_barrierattr_t;
typedef volatile uint32_t pthread_spinlock_t;

#endif
