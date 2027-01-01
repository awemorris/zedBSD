/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel as the USB serial drivers (usb-serial.c, usb-pl2303.c and
 * usb-ftdi.c) see it on the host.
 *
 * The build copies each of these drivers with its include lines removed
 * and compiles the copy with this header forced in front of it, so every
 * copy sees the same kernel types and functions, and no others.  The list
 * below is closed: a driver that needs another kernel function has it
 * added here first.  usb-serial-host-fake.c defines the functions: a fake
 * USB core (control transfers recorded and answered from a script, URBs
 * held until the test ends them), a fake scheduler (threads are made but
 * never run; the test calls the worker's round itself), and a fake
 * terminal layer (what reaches tty_port_ is recorded).
 *
 * The host build takes the standard names from the host C library: it is
 * compiled without KERN_UAPI_NATIVE, so the error numbers are the host's
 * in every file of one test, the pure modules compiled beside the copies
 * included.
 */

#ifndef TESTS_USB_SERIAL_HOST_TEST_H
#define TESTS_USB_SERIAL_HOST_TEST_H

#ifdef KERN_UAPI_NATIVE
#error "the USB serial host test takes the host C library's names; build it without KERN_UAPI_NATIVE"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/usb/usb.h>
#include <drivers/usb/usb-ftdi.h>
#include <drivers/usb/usb-pl2303.h>
#include <drivers/usb/usb-serial.h>
#include <drivers/usb/usb-serial-fifo.h>
#include <drivers/usb/usb-serial-ids.h>
#include <kern/klog.h>
#include <kern/tty.h>

/* The lock rank the drivers take their port lock at. */
enum lock_rank {
	LOCK_RANK_DEVICE = 125
};

/* The priority the worker threads run at. */
#define SCHED_PRIORITY_DEFAULT	8

/* A spin lock; the test runs on one thread and only records its use. */
struct spinlock {
	int held;
};

/* The life of a thread, as the kernel names its states. */
enum thread_state {
	THREAD_NEW = 0,
	THREAD_RUNNABLE,
	THREAD_RUNNING,
	THREAD_SLEEPING,
	THREAD_EXITING,
	THREAD_ZOMBIE,
	THREAD_REAPING,
	THREAD_DEAD
};

/*
 * A kernel thread a driver creates.  The fake makes it and records its
 * entry, but never runs it: the test calls drv_usb_serial_service() in
 * the thread's place and sets state to end it.
 */
struct thread {
	enum thread_state state;
	void (*entry)(void *argument);
	void *argument;
	int priority;
	unsigned wakeups;
};

/*
 * The running thread.  The kernel's curthread names the thread that runs
 * the code; here it is a variable the fake sets, NULL for the test's own
 * thread.
 */
extern struct thread *curthread;

/* Memory. */
void *kern_malloc(size_t size);
void kern_free(void *pointer);

/* The C runtime, with the meaning of the C functions of the same names. */
void *kern_memset(void *destination, int value, size_t count);
void *kern_memcpy(void *destination, const void *source, size_t count);
int kern_memcmp(const void *left, const void *right, size_t count);
int kern_strcmp(const char *left, const char *right);
int kern_snprintf(char *buffer, size_t capacity, const char *format, ...) __attribute__((format(printf, 3, 4)));

/*
 * The kernel log; the fake keeps the lines for the test to read, those of
 * kern_logf_debug() (kern/klog.h) with the rest.
 */
void kern_logf(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* Spin locks. */
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name);
unsigned long spin_lock_irqsave(struct spinlock *lock);
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled);

/* Threads. */
int kthread_create(void (*entry)(void *), void *arg, int priority, struct thread **result);
void thread_start(struct thread *thread);
int thread_wait(struct thread *thread, int *status);
void kern_thread_block(void);
void kern_thread_wakeup(struct thread *thread);
void kern_thread_wait_exit(struct thread *thread);

/* Time and the scheduler; the fake clock counts one tick a millisecond. */
void kern_thread_yield(void);
void kern_thread_sleep_until(uint64_t timeout_tick);
uint64_t clock_ticks(void);
uint64_t kern_ms_to_ticks(uint64_t milliseconds);

/* An acquiring load of a word another thread stores. */
unsigned atomic_raw_load_acquire(const volatile unsigned *value);

#endif
