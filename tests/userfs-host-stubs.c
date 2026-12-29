/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test stubs implementing kernel lock, wait-queue, clock, memory,
 * uaccess, file-descriptor, signal and device primitives for userfs tests.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>

typedef int32_t tid_t;
#define sigset_t userfs_kernel_sigset_t
#define sched_yield userfs_kernel_sched_yield

#include <hal/hal.h>
#include <kern/atomic.h>
#include <kern/cdev.h>
#include <kern/clock.h>
#include <kern/file.h>
#include <kern/filedesc.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <kern/poll.h>
#include <kern/process.h>
#include <kern/signal.h>
#include <kern/thread.h>
#include <kern/uaccess.h>
#include <kern/waitq.h>

#include "tests/userfs-host-stubs.h"

#undef sched_yield
#undef sigset_t

#define STUB_LOCK_SLOTS		4096U
#define STUB_WAITQ_SLOTS	4096U
#define STUB_FD_SLOTS		64U
#define STUB_HELD_MAX		32U

struct stub_spin_slot {
	int used;
	struct spinlock *key;
	pthread_mutex_t mtx;
	pthread_t owner;
	int held;
	unsigned long irq_held;
	enum lock_rank rank;
	const char *name;
};

struct stub_mutex_slot {
	int used;
	struct mutex *key;
	pthread_mutex_t mtx;
	pthread_t owner;
	int held;
	enum lock_rank rank;
	const char *name;
};

struct stub_waitq_slot {
	int used;
	struct wait_queue *key;
	pthread_cond_t cond;
};

struct stub_held_spin {
	struct stub_spin_slot *slot;
	int via_irqsave;
};

struct stub_thread_state {
	struct thread *thread;
	struct stub_held_spin held_spins[STUB_HELD_MAX];
	unsigned held_spin_count;
	struct thread default_thread;
	struct process default_proc;
};

struct stub_fd_slot {
	struct process *proc;
	int fd;
	struct file *file;
};

struct stub_thread_sig {
	struct thread *thread;
	enum signal_fatal fatal;
	int terminating;
	int unblocked;
};

#define STUB_SIG_SLOTS 64U

static pthread_mutex_t stub_global_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t stub_poll_cond = PTHREAD_COND_INITIALIZER;
static pthread_key_t stub_tls_key;
static pthread_once_t stub_tls_once = PTHREAD_ONCE_INIT;

static struct stub_spin_slot spin_slots[STUB_LOCK_SLOTS];
static struct stub_mutex_slot mutex_slots[STUB_LOCK_SLOTS];
static struct stub_waitq_slot waitq_slots[STUB_WAITQ_SLOTS];
static struct stub_fd_slot fd_slots[STUB_FD_SLOTS];
static struct stub_thread_sig sig_slots[STUB_SIG_SLOTS];

static uint64_t stub_clock_ms;
static unsigned stub_alloc_calls;
static unsigned stub_alloc_fail_nth;
static unsigned stub_live_allocs;
static unsigned stub_live_file_refs;

static unsigned stub_copyin_calls;
static unsigned stub_copyin_fail_nth;
static int stub_copyin_fail_err;
static unsigned stub_copyout_calls;
static unsigned stub_copyout_fail_nth;
static int stub_copyout_fail_err;
static userfs_stub_copy_hook_t stub_copyout_hook;
static void *stub_copyout_hook_ctx;
static size_t stub_copyout_hook_min;

static int stub_gate_owned;
static unsigned stub_hal_fatal_calls;
static jmp_buf *stub_fatal_jmp;
static unsigned stub_sig_locked_violations;
static unsigned stub_active_waiters;

static unsigned stub_poll_count;
static uint64_t stub_poll_seq;
static const void *stub_poll_last_obj;

static const struct filesystem_type *stub_reg_fs;
static const struct cdev_ops *stub_reg_cdev;
static char stub_reg_cdev_name[64];
static dev_t stub_reg_cdev_rdev;

static void
stub_tls_destructor(
	void *ptr)
{
	free(ptr);
}

static void
stub_tls_init(void)
{
	(void)pthread_key_create(&stub_tls_key, stub_tls_destructor);
}

static struct stub_thread_state *
stub_thread_state_get(void)
{
	struct stub_thread_state *st;

	(void)pthread_once(&stub_tls_once, stub_tls_init);
	st = (struct stub_thread_state *)pthread_getspecific(stub_tls_key);
	if (st == NULL) {
		st = (struct stub_thread_state *)calloc(1U, sizeof(*st));
		if (st == NULL)
			abort();
		st->default_proc.pid = 100;
		st->default_proc.generation = 1ULL;
		st->default_proc.fd = (struct filedesc *)&st->default_proc;
		st->default_thread.proc = &st->default_proc;
		st->thread = &st->default_thread;
		(void)pthread_setspecific(stub_tls_key, st);
	}
	return st;
}

static struct stub_spin_slot *
stub_spin_find_or_alloc(
	struct spinlock *lock,
	int create_new)
{
	unsigned i;
	int free_idx;

	free_idx = -1;
	for (i = 0U; i < STUB_LOCK_SLOTS; i++) {
		if (spin_slots[i].used != 0 && spin_slots[i].key == lock)
			return &spin_slots[i];
		if (spin_slots[i].used == 0 && free_idx < 0)
			free_idx = (int)i;
	}
	if (create_new == 0 || free_idx < 0)
		return NULL;
	i = (unsigned)free_idx;
	memset(&spin_slots[i], 0, sizeof(spin_slots[i]));
	spin_slots[i].used = 1;
	spin_slots[i].key = lock;
	(void)pthread_mutex_init(&spin_slots[i].mtx, NULL);
	return &spin_slots[i];
}

static struct stub_mutex_slot *
stub_mutex_find_or_alloc(
	struct mutex *mutex,
	int create_new)
{
	unsigned i;
	int free_idx;

	free_idx = -1;
	for (i = 0U; i < STUB_LOCK_SLOTS; i++) {
		if (mutex_slots[i].used != 0 && mutex_slots[i].key == mutex)
			return &mutex_slots[i];
		if (mutex_slots[i].used == 0 && free_idx < 0)
			free_idx = (int)i;
	}
	if (create_new == 0 || free_idx < 0)
		return NULL;
	i = (unsigned)free_idx;
	memset(&mutex_slots[i], 0, sizeof(mutex_slots[i]));
	mutex_slots[i].used = 1;
	mutex_slots[i].key = mutex;
	(void)pthread_mutex_init(&mutex_slots[i].mtx, NULL);
	return &mutex_slots[i];
}

static struct stub_waitq_slot *
stub_waitq_find_or_alloc(
	struct wait_queue *queue,
	int create_new)
{
	unsigned i;
	int free_idx;

	free_idx = -1;
	for (i = 0U; i < STUB_WAITQ_SLOTS; i++) {
		if (waitq_slots[i].used != 0 && waitq_slots[i].key == queue)
			return &waitq_slots[i];
		if (waitq_slots[i].used == 0 && free_idx < 0)
			free_idx = (int)i;
	}
	if (create_new == 0 || free_idx < 0)
		return NULL;
	i = (unsigned)free_idx;
	memset(&waitq_slots[i], 0, sizeof(waitq_slots[i]));
	waitq_slots[i].used = 1;
	waitq_slots[i].key = queue;
	(void)pthread_cond_init(&waitq_slots[i].cond, NULL);
	return &waitq_slots[i];
}

static struct stub_thread_sig *
stub_sig_slot(
	const struct thread *thread,
	int create_new)
{
	unsigned i;
	int free_idx;

	free_idx = -1;
	for (i = 0U; i < STUB_SIG_SLOTS; i++) {
		if (sig_slots[i].thread == thread)
			return &sig_slots[i];
		if (sig_slots[i].thread == NULL && free_idx < 0)
			free_idx = (int)i;
	}
	if (create_new == 0 || free_idx < 0 || thread == NULL)
		return NULL;
	i = (unsigned)free_idx;
	memset(&sig_slots[i], 0, sizeof(sig_slots[i]));
	sig_slots[i].thread = (struct thread *)(uintptr_t)thread;
	return &sig_slots[i];
}

static void
stub_broadcast_all_waitqs_locked(void)
{
	unsigned i;

	for (i = 0U; i < STUB_WAITQ_SLOTS; i++) {
		if (waitq_slots[i].used != 0)
			(void)pthread_cond_broadcast(&waitq_slots[i].cond);
	}
}

void
userfs_stub_reset_all(void)
{
	unsigned i;

	(void)pthread_mutex_lock(&stub_global_mtx);
	for (i = 0U; i < STUB_LOCK_SLOTS; i++) {
		if (spin_slots[i].used != 0) {
			(void)pthread_mutex_destroy(&spin_slots[i].mtx);
			spin_slots[i].used = 0;
			spin_slots[i].key = NULL;
		}
		if (mutex_slots[i].used != 0) {
			(void)pthread_mutex_destroy(&mutex_slots[i].mtx);
			mutex_slots[i].used = 0;
			mutex_slots[i].key = NULL;
		}
	}
	for (i = 0U; i < STUB_WAITQ_SLOTS; i++) {
		if (waitq_slots[i].used != 0) {
			(void)pthread_cond_destroy(&waitq_slots[i].cond);
			waitq_slots[i].used = 0;
			waitq_slots[i].key = NULL;
		}
	}
	memset(fd_slots, 0, sizeof(fd_slots));
	memset(sig_slots, 0, sizeof(sig_slots));
	stub_clock_ms = 1000ULL;
	stub_alloc_calls = 0U;
	stub_alloc_fail_nth = 0U;
	stub_live_allocs = 0U;
	stub_live_file_refs = 0U;
	stub_copyin_calls = 0U;
	stub_copyin_fail_nth = 0U;
	stub_copyin_fail_err = 0;
	stub_copyout_calls = 0U;
	stub_copyout_fail_nth = 0U;
	stub_copyout_fail_err = 0;
	stub_copyout_hook = NULL;
	stub_copyout_hook_ctx = NULL;
	stub_copyout_hook_min = 0U;
	stub_gate_owned = 0;
	stub_hal_fatal_calls = 0U;
	stub_fatal_jmp = NULL;
	stub_sig_locked_violations = 0U;
	stub_active_waiters = 0U;
	stub_poll_count = 0U;
	stub_poll_seq = 0ULL;
	stub_poll_last_obj = NULL;
	stub_reg_fs = NULL;
	stub_reg_cdev = NULL;
	stub_reg_cdev_name[0] = '\0';
	stub_reg_cdev_rdev = 0;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_bind_thread(
	struct thread *thread,
	struct process *process)
{
	struct stub_thread_state *st;

	st = stub_thread_state_get();
	if (thread != NULL) {
		if (process != NULL)
			thread->proc = process;
		st->thread = thread;
	} else {
		st->thread = &st->default_thread;
	}
}

void
userfs_stub_init_process(
	struct process *process,
	pid_t pid,
	uint64_t generation)
{
	memset(process, 0, sizeof(*process));
	process->pid = pid;
	process->generation = generation;
	process->fd = (struct filedesc *)process;
}

void
userfs_stub_init_thread(
	struct thread *thread,
	struct process *process)
{
	memset(thread, 0, sizeof(*thread));
	thread->proc = process;
}

void
userfs_stub_set_signal_fatal(
	struct thread *thread,
	enum signal_fatal fatal)
{
	struct stub_thread_sig *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_sig_slot(thread, 1);
	if (slot != NULL)
		slot->fatal = fatal;
	stub_broadcast_all_waitqs_locked();
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_set_signal_terminating(
	struct thread *thread,
	int pending)
{
	struct stub_thread_sig *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_sig_slot(thread, 1);
	if (slot != NULL)
		slot->terminating = pending;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_set_signal_unblocked(
	struct thread *thread,
	int pending)
{
	struct stub_thread_sig *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_sig_slot(thread, 1);
	if (slot != NULL)
		slot->unblocked = pending;
	stub_broadcast_all_waitqs_locked();
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_clock_set(
	uint64_t ms)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_clock_ms = ms;
	stub_broadcast_all_waitqs_locked();
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_clock_advance(
	uint64_t delta_ms)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_clock_ms += delta_ms;
	stub_broadcast_all_waitqs_locked();
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

uint64_t
userfs_stub_clock_get(void)
{
	uint64_t val;

	(void)pthread_mutex_lock(&stub_global_mtx);
	val = stub_clock_ms;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return val;
}

void
userfs_stub_fail_copyin(
	unsigned nth_call,
	int error)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_copyin_calls = 0U;
	stub_copyin_fail_nth = nth_call;
	stub_copyin_fail_err = error;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_fail_copyout(
	unsigned nth_call,
	int error)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_copyout_calls = 0U;
	stub_copyout_fail_nth = nth_call;
	stub_copyout_fail_err = error;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_set_copyout_hook(
	userfs_stub_copy_hook_t hook,
	void *context,
	size_t min_size)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_copyout_hook = hook;
	stub_copyout_hook_ctx = context;
	stub_copyout_hook_min = min_size;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_clear_copy_controls(void)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_copyin_calls = 0U;
	stub_copyin_fail_nth = 0U;
	stub_copyin_fail_err = 0;
	stub_copyout_calls = 0U;
	stub_copyout_fail_nth = 0U;
	stub_copyout_fail_err = 0;
	stub_copyout_hook = NULL;
	stub_copyout_hook_ctx = NULL;
	stub_copyout_hook_min = 0U;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_fail_alloc_on(
	unsigned nth_call)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_alloc_calls = 0U;
	stub_alloc_fail_nth = nth_call;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

unsigned
userfs_stub_alloc_call_count(void)
{
	unsigned c;

	(void)pthread_mutex_lock(&stub_global_mtx);
	c = stub_alloc_calls;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return c;
}

unsigned
userfs_stub_live_allocs(void)
{
	unsigned c;

	(void)pthread_mutex_lock(&stub_global_mtx);
	c = stub_live_allocs;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return c;
}

struct file *
userfs_stub_alloc_file(
	int flags)
{
	struct file *file;

	file = (struct file *)calloc(1U, sizeof(*file));
	if (file == NULL)
		return NULL;
	refcount_init(&file->f_refs, 1U);
	atomic_store_release(&file->f_flags, (unsigned)flags);
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_live_file_refs++;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return file;
}

void
userfs_stub_free_file(
	struct file *file)
{
	if (file != NULL)
		(void)file_close(file);
}

int
userfs_stub_bind_fd(
	struct process *process,
	int fd,
	struct file *file)
{
	unsigned i;

	(void)pthread_mutex_lock(&stub_global_mtx);
	for (i = 0U; i < STUB_FD_SLOTS; i++) {
		if (fd_slots[i].proc == process && fd_slots[i].fd == fd) {
			fd_slots[i].file = file;
			(void)pthread_mutex_unlock(&stub_global_mtx);
			return 0;
		}
	}
	for (i = 0U; i < STUB_FD_SLOTS; i++) {
		if (fd_slots[i].proc == NULL) {
			fd_slots[i].proc = process;
			fd_slots[i].fd = fd;
			fd_slots[i].file = file;
			(void)pthread_mutex_unlock(&stub_global_mtx);
			return 0;
		}
	}
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return -1;
}

void
userfs_stub_unbind_fd(
	struct process *process,
	int fd)
{
	unsigned i;

	(void)pthread_mutex_lock(&stub_global_mtx);
	for (i = 0U; i < STUB_FD_SLOTS; i++) {
		if (fd_slots[i].proc == process && fd_slots[i].fd == fd) {
			fd_slots[i].proc = NULL;
			fd_slots[i].fd = 0;
			fd_slots[i].file = NULL;
			break;
		}
	}
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

unsigned
userfs_stub_live_file_refs(void)
{
	unsigned c;

	(void)pthread_mutex_lock(&stub_global_mtx);
	c = stub_live_file_refs;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return c;
}

void
userfs_stub_set_gate_owned(
	int owned)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_gate_owned = owned;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_fatal_jmp_begin(
	jmp_buf *env)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_fatal_jmp = env;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
userfs_stub_fatal_jmp_end(void)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_fatal_jmp = NULL;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

unsigned
userfs_stub_fatal_count(void)
{
	unsigned c;

	(void)pthread_mutex_lock(&stub_global_mtx);
	c = stub_hal_fatal_calls;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return c;
}

unsigned
userfs_stub_signal_check_while_locked_count(void)
{
	unsigned c;

	(void)pthread_mutex_lock(&stub_global_mtx);
	c = stub_sig_locked_violations;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return c;
}

unsigned
userfs_stub_waiters_count(void)
{
	unsigned c;

	(void)pthread_mutex_lock(&stub_global_mtx);
	c = stub_active_waiters;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return c;
}

unsigned
userfs_stub_poll_notify_count(
	const void *object)
{
	unsigned c;

	(void)pthread_mutex_lock(&stub_global_mtx);
	if (object == NULL || object == stub_poll_last_obj)
		c = stub_poll_count;
	else
		c = 0U;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return c;
}

uint64_t
userfs_stub_poll_notify_seq(void)
{
	uint64_t s;

	(void)pthread_mutex_lock(&stub_global_mtx);
	s = stub_poll_seq;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return s;
}

void
userfs_stub_wait_poll_notify(
	uint64_t seen_seq)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	while (stub_poll_seq == seen_seq)
		(void)pthread_cond_wait(&stub_poll_cond, &stub_global_mtx);
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

const struct filesystem_type *
userfs_stub_registered_fs(void)
{
	return stub_reg_fs;
}

const struct cdev_ops *
userfs_stub_registered_cdev(
	const char **name_out,
	dev_t *rdev_out)
{
	if (name_out != NULL)
		*name_out = stub_reg_cdev_name;
	if (rdev_out != NULL)
		*rdev_out = stub_reg_cdev_rdev;
	return stub_reg_cdev;
}

/* ---- Kernel symbol implementations ---- */

struct thread *
thread_current(void)
{
	return stub_thread_state_get()->thread;
}

void
hal_fatal(
	const char *file,
	int line,
	const char *s)
{
	jmp_buf *env;

	(void)file;
	(void)line;
	(void)s;
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_hal_fatal_calls++;
	env = stub_fatal_jmp;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (env != NULL)
		longjmp(*env, 1);
	fprintf(stderr, "HAL_FATAL(%s:%d): %s\n", file, line, s);
	abort();
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	struct stub_spin_slot *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_spin_find_or_alloc(lock, 1);
	if (slot == NULL) {
		(void)pthread_mutex_unlock(&stub_global_mtx);
		abort();
	}
	slot->rank = rank;
	slot->name = name;
	slot->held = 0;
	slot->irq_held = 0UL;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	lock->rank = rank;
	lock->name = name;
}

static void
stub_spin_acquire(
	struct spinlock *lock,
	int via_irqsave)
{
	struct stub_thread_state *st;
	struct stub_spin_slot *slot;

	st = stub_thread_state_get();
	if (st->held_spin_count > 0U) {
		struct stub_spin_slot *prev = st->held_spins[st->held_spin_count - 1U].slot;

		if (lock->rank <= prev->rank) {
			fprintf(stderr, "spinlock rank violation: %s(%d) after %s(%d)\n",
				lock->name ? lock->name : "?", (int)lock->rank,
				prev->name ? prev->name : "?", (int)prev->rank);
			abort();
		}
	}

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_spin_find_or_alloc(lock, 0);
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (slot == NULL)
		abort();

	(void)pthread_mutex_lock(&slot->mtx);
	slot->owner = pthread_self();
	slot->held = 1;
	if (st->held_spin_count >= STUB_HELD_MAX)
		abort();
	st->held_spins[st->held_spin_count].slot = slot;
	st->held_spins[st->held_spin_count].via_irqsave = via_irqsave;
	st->held_spin_count++;
}

static void
stub_spin_release(
	struct spinlock *lock,
	int expect_irqsave)
{
	struct stub_thread_state *st;
	struct stub_spin_slot *slot;

	st = stub_thread_state_get();
	if (st->held_spin_count == 0U)
		abort();
	slot = st->held_spins[st->held_spin_count - 1U].slot;
	if (slot->key != lock || st->held_spins[st->held_spin_count - 1U].via_irqsave != expect_irqsave)
		abort();
	st->held_spin_count--;
	slot->held = 0;
	(void)pthread_mutex_unlock(&slot->mtx);
}

void
spin_lock(
	struct spinlock *lock)
{
	stub_spin_acquire(lock, 0);
}

void
spin_unlock(
	struct spinlock *lock)
{
	stub_spin_release(lock, 0);
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	stub_spin_acquire(lock, 1);
	return 1UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	if (enabled != 1UL)
		abort();
	stub_spin_release(lock, 1);
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	struct stub_mutex_slot *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_mutex_find_or_alloc(mutex, 1);
	if (slot == NULL) {
		(void)pthread_mutex_unlock(&stub_global_mtx);
		return ENOMEM;
	}
	slot->rank = rank;
	slot->name = name;
	slot->held = 0;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	struct stub_mutex_slot *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_mutex_find_or_alloc(mutex, 0);
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (slot == NULL)
		abort();
	(void)pthread_mutex_lock(&slot->mtx);
	slot->owner = pthread_self();
	slot->held = 1;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	struct stub_mutex_slot *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_mutex_find_or_alloc(mutex, 0);
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (slot == NULL || slot->held == 0)
		abort();
	slot->held = 0;
	(void)pthread_mutex_unlock(&slot->mtx);
}

int
mutex_owned(
	struct mutex *mutex)
{
	struct stub_mutex_slot *slot;
	int owned;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_mutex_find_or_alloc(mutex, 0);
	owned = (slot != NULL && slot->held != 0 && pthread_equal(slot->owner, pthread_self())) ? 1 : 0;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return owned;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	struct stub_waitq_slot *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_waitq_find_or_alloc(queue, 1);
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (slot == NULL)
		abort();
	queue->head = NULL;
	queue->tail = NULL;
	queue->name = name;
	__atomic_store_n(&queue->sequence, 1ULL, __ATOMIC_RELEASE);
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return __atomic_load_n(&queue->sequence, __ATOMIC_ACQUIRE);
}

void
waitq_wake_one(
	struct wait_queue *queue)
{
	struct stub_waitq_slot *slot;

	if (queue == NULL)
		return;
	(void)__atomic_add_fetch(&queue->sequence, 1ULL, __ATOMIC_ACQ_REL);
	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_waitq_find_or_alloc(queue, 0);
	if (slot != NULL)
		(void)pthread_cond_signal(&slot->cond);
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	struct stub_waitq_slot *slot;

	if (queue == NULL)
		return;
	(void)__atomic_add_fetch(&queue->sequence, 1ULL, __ATOMIC_ACQ_REL);
	(void)pthread_mutex_lock(&stub_global_mtx);
	slot = stub_waitq_find_or_alloc(queue, 0);
	if (slot != NULL)
		(void)pthread_cond_broadcast(&slot->cond);
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	struct stub_thread_state *st;
	struct stub_spin_slot *lock_slot;
	struct stub_waitq_slot *wq_slot;
	struct thread *thread;
	struct stub_held_spin saved_held[STUB_HELD_MAX];
	unsigned saved_count;
	int killable;
	int interruptible;
	enum signal_fatal fatal;
	int pending;

	if (queue == NULL || condition_lock == NULL)
		return EINVAL;

	st = stub_thread_state_get();
	thread = st->thread;
	if (st->held_spin_count == 0U ||
	    st->held_spins[st->held_spin_count - 1U].slot->key != condition_lock ||
	    st->held_spins[st->held_spin_count - 1U].via_irqsave == 0) {
		fprintf(stderr, "waitq_sleep: condition_lock not held via spin_lock_irqsave\n");
		abort();
	}

	lock_slot = st->held_spins[st->held_spin_count - 1U].slot;
	killable = (flags & WAITQ_KILLABLE) != 0U;
	interruptible = (flags & WAITQ_INTERRUPTIBLE) != 0U;

	if (waitq_sequence(queue) != observed)
		return EAGAIN;

	/* Replicate kernel waitq_sleep unlocked signal check on entry. */
	if (interruptible || killable) {
		saved_count = st->held_spin_count;
		memcpy(saved_held, st->held_spins, saved_count * sizeof(saved_held[0]));
		st->held_spin_count = 0U;
		lock_slot->held = 0;
		(void)pthread_mutex_unlock(&lock_slot->mtx);

		fatal = signal_fatal_pending(thread);
		pending = 0;
		if (interruptible) {
			(void)pthread_mutex_lock(&stub_global_mtx);
			struct stub_thread_sig *sig = stub_sig_slot(thread, 0);
			if (sig != NULL && (sig->terminating != 0 || sig->unblocked != 0))
				pending = 1;
			(void)pthread_mutex_unlock(&stub_global_mtx);
		}

		(void)pthread_mutex_lock(&lock_slot->mtx);
		lock_slot->owner = pthread_self();
		lock_slot->held = 1;
		st->held_spin_count = saved_count;
		memcpy(st->held_spins, saved_held, saved_count * sizeof(saved_held[0]));

		if (fatal != SIGNAL_FATAL_NONE || pending != 0)
			return EINTR;
		if (waitq_sequence(queue) != observed)
			return EAGAIN;
	}

	(void)pthread_mutex_lock(&stub_global_mtx);
	wq_slot = stub_waitq_find_or_alloc(queue, 0);
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (wq_slot == NULL)
		abort();

	for (;;) {
		int woke_sig = 0;
		uint64_t now;

		(void)pthread_mutex_lock(&stub_global_mtx);
		now = stub_clock_ms;
		if (killable || interruptible) {
			struct stub_thread_sig *sig = stub_sig_slot(thread, 0);
			if (sig != NULL && sig->fatal != SIGNAL_FATAL_NONE)
				woke_sig = 1;
			if (interruptible && sig != NULL &&
			    (sig->terminating != 0 || sig->unblocked != 0))
				woke_sig = 1;
		}
		(void)pthread_mutex_unlock(&stub_global_mtx);

		if (woke_sig != 0)
			return EINTR;
		if (waitq_sequence(queue) != observed)
			return 0;
		if (deadline != 0ULL && now >= deadline)
			return ETIMEDOUT;

		/* Temporarily mark spinlock unlocked across timed condvar wait. */
		{
			struct timespec ts;

			(void)clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_nsec += 5000000L;
			if (ts.tv_nsec >= 1000000000L) {
				ts.tv_sec += 1;
				ts.tv_nsec -= 1000000000L;
			}

			saved_count = st->held_spin_count;
			memcpy(saved_held, st->held_spins, saved_count * sizeof(saved_held[0]));
			st->held_spin_count = 0U;
			lock_slot->held = 0;

			(void)pthread_mutex_lock(&stub_global_mtx);
			stub_active_waiters++;
			(void)pthread_mutex_unlock(&stub_global_mtx);

			(void)pthread_cond_timedwait(&wq_slot->cond, &lock_slot->mtx, &ts);

			(void)pthread_mutex_lock(&stub_global_mtx);
			stub_active_waiters--;
			(void)pthread_mutex_unlock(&stub_global_mtx);

			lock_slot->owner = pthread_self();
			lock_slot->held = 1;
			st->held_spin_count = saved_count;
			memcpy(st->held_spins, saved_held, saved_count * sizeof(saved_held[0]));
		}
	}
}

enum signal_fatal
signal_fatal_pending(
	const struct thread *thread)
{
	struct stub_thread_state *st;
	struct stub_thread_sig *sig;
	enum signal_fatal fatal;

	st = stub_thread_state_get();
	if (st->held_spin_count > 0U) {
		(void)pthread_mutex_lock(&stub_global_mtx);
		stub_sig_locked_violations++;
		(void)pthread_mutex_unlock(&stub_global_mtx);
		fprintf(stderr, "signal_fatal_pending called while holding spinlock\n");
		abort();
	}

	fatal = SIGNAL_FATAL_NONE;
	(void)pthread_mutex_lock(&stub_global_mtx);
	sig = stub_sig_slot(thread, 0);
	if (sig != NULL)
		fatal = sig->fatal;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return fatal;
}

int
signal_terminating_pending(
	const struct thread *thread)
{
	struct stub_thread_state *st;
	struct stub_thread_sig *sig;
	int terminating;

	st = stub_thread_state_get();
	if (st->held_spin_count > 0U) {
		(void)pthread_mutex_lock(&stub_global_mtx);
		stub_sig_locked_violations++;
		(void)pthread_mutex_unlock(&stub_global_mtx);
		fprintf(stderr, "signal_terminating_pending called while holding spinlock\n");
		abort();
	}

	terminating = 0;
	(void)pthread_mutex_lock(&stub_global_mtx);
	sig = stub_sig_slot(thread, 0);
	if (sig != NULL)
		terminating = sig->terminating;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return terminating;
}

uint64_t
clock_ticks(void)
{
	return userfs_stub_clock_get();
}

uint64_t
clock_ticks_ceil(void)
{
	return userfs_stub_clock_get();
}

uint64_t
clock_milliseconds(
	void *context)
{
	(void)context;
	return userfs_stub_clock_get();
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

void *
kern_malloc(
	size_t size)
{
	void *ptr;

	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_alloc_calls++;
	if (stub_alloc_fail_nth != 0U && stub_alloc_calls == stub_alloc_fail_nth) {
		(void)pthread_mutex_unlock(&stub_global_mtx);
		return NULL;
	}
	stub_live_allocs++;
	(void)pthread_mutex_unlock(&stub_global_mtx);

	ptr = malloc(size > 0U ? size : 1U);
	if (ptr == NULL) {
		(void)pthread_mutex_lock(&stub_global_mtx);
		stub_live_allocs--;
		(void)pthread_mutex_unlock(&stub_global_mtx);
	}
	return ptr;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *ptr;

	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_alloc_calls++;
	if (stub_alloc_fail_nth != 0U && stub_alloc_calls == stub_alloc_fail_nth) {
		(void)pthread_mutex_unlock(&stub_global_mtx);
		return NULL;
	}
	stub_live_allocs++;
	(void)pthread_mutex_unlock(&stub_global_mtx);

	ptr = calloc(count > 0U ? count : 1U, size > 0U ? size : 1U);
	if (ptr == NULL) {
		(void)pthread_mutex_lock(&stub_global_mtx);
		stub_live_allocs--;
		(void)pthread_mutex_unlock(&stub_global_mtx);
	}
	return ptr;
}

void
kern_free(
	void *pointer)
{
	if (pointer == NULL)
		return;
	free(pointer);
	(void)pthread_mutex_lock(&stub_global_mtx);
	if (stub_live_allocs == 0U) {
		(void)pthread_mutex_unlock(&stub_global_mtx);
		abort();
	}
	stub_live_allocs--;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	int err;

	if (source == 0U || destination == NULL)
		return EFAULT;

	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_copyin_calls++;
	err = 0;
	if (stub_copyin_fail_nth != 0U && stub_copyin_calls == stub_copyin_fail_nth)
		err = stub_copyin_fail_err != 0 ? stub_copyin_fail_err : EFAULT;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (err != 0)
		return err;

	memcpy(destination, (const void *)source, size);
	return 0;
}

int
copyout(
	const void *source,
	uintptr_t destination,
	size_t size)
{
	userfs_stub_copy_hook_t hook;
	void *ctx;
	size_t min_size;
	int err;

	if (source == NULL || destination == 0U)
		return EFAULT;

	(void)pthread_mutex_lock(&stub_global_mtx);
	hook = stub_copyout_hook;
	ctx = stub_copyout_hook_ctx;
	min_size = stub_copyout_hook_min;
	(void)pthread_mutex_unlock(&stub_global_mtx);

	if (hook != NULL && size >= min_size)
		hook(ctx, source, destination, size);

	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_copyout_calls++;
	err = 0;
	if (stub_copyout_fail_nth != 0U && stub_copyout_calls == stub_copyout_fail_nth)
		err = stub_copyout_fail_err != 0 ? stub_copyout_fail_err : EFAULT;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (err != 0)
		return err;

	memcpy((void *)destination, source, size);
	return 0;
}

struct file *
filedesc_get_ref(
	struct filedesc *fd,
	int descriptor)
{
	struct process *proc;
	struct file *file;
	unsigned i;

	proc = (struct process *)fd;
	file = NULL;
	(void)pthread_mutex_lock(&stub_global_mtx);
	for (i = 0U; i < STUB_FD_SLOTS; i++) {
		if (fd_slots[i].proc == proc && fd_slots[i].fd == descriptor) {
			file = fd_slots[i].file;
			if (file != NULL) {
				refcount_get(&file->f_refs);
				stub_live_file_refs++;
			}
			break;
		}
	}
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return file;
}

void
file_ref(
	struct file *file)
{
	if (file == NULL)
		return;
	refcount_get(&file->f_refs);
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_live_file_refs++;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

int
file_close(
	struct file *file)
{
	int last;

	if (file == NULL)
		return 0;
	(void)pthread_mutex_lock(&stub_global_mtx);
	if (stub_live_file_refs == 0U) {
		(void)pthread_mutex_unlock(&stub_global_mtx);
		abort();
	}
	stub_live_file_refs--;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	last = refcount_put(&file->f_refs);
	if (last != 0)
		free(file);
	return 0;
}

void *
cdev_file_private(
	const struct file *file)
{
	return file != NULL ? file->f_data : NULL;
}

void
cdev_file_set_private(
	struct file *file,
	void *data)
{
	if (file != NULL)
		file->f_data = data;
}

int
cdev_file_status_flags(
	const struct file *file)
{
	return file != NULL ? (int)atomic_load_acquire(&file->f_flags) : 0;
}

int
cdev_register(
	const char *name,
	dev_t rdev,
	const struct cdev_ops *ops,
	void *data)
{
	(void)data;
	stub_reg_cdev = ops;
	stub_reg_cdev_rdev = rdev;
	if (name != NULL) {
		strncpy(stub_reg_cdev_name, name, sizeof(stub_reg_cdev_name) - 1U);
		stub_reg_cdev_name[sizeof(stub_reg_cdev_name) - 1U] = '\0';
	}
	return 0;
}

int
filesystem_register(
	const struct filesystem_type *type)
{
	stub_reg_fs = type;
	return 0;
}

int
mount_namespace_gate_owned(void)
{
	int owned;

	(void)pthread_mutex_lock(&stub_global_mtx);
	owned = stub_gate_owned;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return owned;
}

void
poll_wait_object(
	const void *object)
{
	(void)object;
}

void
poll_notify_object(
	const void *object)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_poll_count++;
	stub_poll_seq++;
	stub_poll_last_obj = object;
	(void)pthread_cond_broadcast(&stub_poll_cond);
	(void)pthread_mutex_unlock(&stub_global_mtx);
}
