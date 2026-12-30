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
#include <kern/cred.h>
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

#include "kern/fs/userfs-internal.h"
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
static int64_t stub_realtime_sec = 1700000000LL;
static long stub_realtime_nsec;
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
	stub_realtime_sec = 1700000000LL;
	stub_realtime_nsec = 0L;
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
userfs_stub_set_cred(
	struct thread *thread,
	struct ucred *cred)
{
	if (thread != NULL)
		thread->cred = cred;
}

void
userfs_stub_realtime_set(
	int64_t sec,
	long nsec)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_realtime_sec = sec;
	stub_realtime_nsec = nsec;
	(void)pthread_mutex_unlock(&stub_global_mtx);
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

#ifdef USERFS_MOUNT_HOST_TEST
static int
stub_pseudo_close(
	struct file *file)
{
	(void)file;
	return 0;
}

static const struct file_ops stub_pseudo_ops = {
	.close = stub_pseudo_close,
};
#endif

struct file *
userfs_stub_alloc_file(
	int flags)
{
#ifdef USERFS_MOUNT_HOST_TEST
	struct file *file;
	int err;

	file = NULL;
	err = file_create_pseudo(&stub_pseudo_ops, flags, NULL, &file);
	if (err != 0 || file == NULL)
		return NULL;
	(void)pthread_mutex_lock(&stub_global_mtx);
	stub_live_file_refs++;
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return file;
#else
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
#endif
}

void
userfs_stub_free_file(
	struct file *file)
{
	if (file != NULL) {
#ifdef USERFS_MOUNT_HOST_TEST
		(void)pthread_mutex_lock(&stub_global_mtx);
		if (stub_live_file_refs > 0U)
			stub_live_file_refs--;
		(void)pthread_mutex_unlock(&stub_global_mtx);
#endif
		(void)file_close(file);
	}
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
#ifdef USERFS_MOUNT_HOST_TEST
	slot = stub_spin_find_or_alloc(lock, 1);
#else
	slot = stub_spin_find_or_alloc(lock, 0);
#endif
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

void
mutex_set_fair(
	struct mutex *mutex)
{
	/* Waiter hand-off does not change what the host tests observe. */
	(void)mutex;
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
#ifdef USERFS_MOUNT_HOST_TEST
	slot = stub_mutex_find_or_alloc(mutex, 1);
#else
	slot = stub_mutex_find_or_alloc(mutex, 0);
#endif
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (slot == NULL)
		abort();
	(void)pthread_mutex_lock(&slot->mtx);
	__atomic_store_n(&slot->owner, pthread_self(), __ATOMIC_RELAXED);
	__atomic_store_n(&slot->held, 1, __ATOMIC_RELEASE);
}

void
mutex_unlock(
	struct mutex *mutex)
{
	struct stub_mutex_slot *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
#ifdef USERFS_MOUNT_HOST_TEST
	slot = stub_mutex_find_or_alloc(mutex, 1);
#else
	slot = stub_mutex_find_or_alloc(mutex, 0);
#endif
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (slot == NULL || slot->held == 0)
		abort();
	__atomic_store_n(&slot->held, 0, __ATOMIC_RELEASE);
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
	/* Another thread may take or give the mutex meanwhile; only the caller's own hold is answered. */
	owned = 0;
	if (slot != NULL && __atomic_load_n(&slot->held, __ATOMIC_ACQUIRE) != 0)
		owned = pthread_equal(__atomic_load_n(&slot->owner, __ATOMIC_RELAXED), pthread_self()) ? 1 : 0;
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
#ifdef USERFS_MOUNT_HOST_TEST
				file_ref(file);
#else
				refcount_get(&file->f_refs);
				stub_live_file_refs++;
#endif
			}
			break;
		}
	}
	(void)pthread_mutex_unlock(&stub_global_mtx);
	return file;
}

#ifndef USERFS_MOUNT_HOST_TEST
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
#endif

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

#ifndef USERFS_MOUNT_HOST_TEST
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

static int
stub_userfs_mount_op(
	struct mount *mountp)
{
	(void)mountp;
	return EOPNOTSUPP;
}

const struct filesystem_type userfs_fs_type = {
	.fs_name = "userfs",
	.fs_flags = FILESYSTEM_NODEV | FILESYSTEM_EXTERNAL,
	.mount = stub_userfs_mount_op,
};

int
userfs_mount_init(void)
{
	return 0;
}

void
userfs_file_init(void)
{
}

int
userfs_content_fill(
	struct userfs_connection *connection,
	uint64_t generation,
	const struct userfs_fill *fill)
{
	(void)connection;
	(void)generation;
	(void)fill;
	return ENOENT;
}

int
userfs_mount_request(
	struct file *file,
	uintptr_t argument)
{
	(void)file;
	(void)argument;
	return ENXIO;
}

int
userfs_ioctl_space(
	struct file *file,
	uintptr_t argument)
{
	struct userfs_connection *conn;
	uint64_t generation;
	unsigned long irq;
	int dead;
	int error;

	(void)argument;
	error = userfs_channel_snapshot(file, &conn, &generation);
	if (error != 0)
		return error;

	irq = spin_lock_irqsave(&conn->lock);
	dead = 0;
	if (generation != conn->channel_generation ||
	    conn->state != USERFS_CONNECTION_LIVE)
		dead = 1;
	spin_unlock_irqrestore(&conn->lock, irq);

	userfs_connection_release(conn);
	if (dead != 0)
		return ENODEV;
	return ENXIO;
}

void
userfs_mount_channel_close(
	struct userfs_connection *connection,
	uint64_t generation)
{
	(void)userfs_connection_gone_generation(connection, generation);
}
#endif

#ifdef USERFS_MOUNT_HOST_TEST
int
spin_trylock(
	struct spinlock *lock)
{
	struct stub_thread_state *st;
	struct stub_spin_slot *slot;

	st = stub_thread_state_get();
	(void)pthread_mutex_lock(&stub_global_mtx);
#ifdef USERFS_MOUNT_HOST_TEST
	slot = stub_spin_find_or_alloc(lock, 1);
#else
	slot = stub_spin_find_or_alloc(lock, 0);
#endif
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (slot == NULL)
		return 0;
	if (pthread_mutex_trylock(&slot->mtx) != 0)
		return 0;
	slot->owner = pthread_self();
	slot->held = 1;
	if (st->held_spin_count >= STUB_HELD_MAX)
		abort();
	st->held_spins[st->held_spin_count].slot = slot;
	st->held_spins[st->held_spin_count].via_irqsave = 0;
	st->held_spin_count++;
	return 1;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	struct stub_mutex_slot *slot;

	(void)pthread_mutex_lock(&stub_global_mtx);
#ifdef USERFS_MOUNT_HOST_TEST
	slot = stub_mutex_find_or_alloc(mutex, 1);
#else
	slot = stub_mutex_find_or_alloc(mutex, 0);
#endif
	(void)pthread_mutex_unlock(&stub_global_mtx);
	if (slot == NULL)
		return 0;
	if (pthread_mutex_trylock(&slot->mtx) != 0)
		return 0;
	__atomic_store_n(&slot->owner, pthread_self(), __ATOMIC_RELAXED);
	__atomic_store_n(&slot->held, 1, __ATOMIC_RELEASE);
	return 1;
}

int
mutex_lock_interruptible(
	struct mutex *mutex)
{
	mutex_lock(mutex);
	return 0;
}

void
kern_logf(
	const char *fmt,
	...)
{
	(void)fmt;
}

void
clock_realtime(
	time_t *seconds,
	long *nanoseconds)
{
	(void)pthread_mutex_lock(&stub_global_mtx);
	/* The kernel objects give room for their 64-bit time_t, also when the host's is 32 bits. */
	if (seconds != NULL)
		*(int64_t *)(void *)seconds = stub_realtime_sec;
	if (nanoseconds != NULL)
		*nanoseconds = stub_realtime_nsec;
	(void)pthread_mutex_unlock(&stub_global_mtx);
}

int
hal_pmem_alloc(
	size_t req_size,
	size_t req_align,
	hal_physaddr_t *block)
{
	void *ptr;
	size_t align;

	if (block == NULL)
		return -1;
	align = req_align < sizeof(void *) ? sizeof(void *) : req_align;
	ptr = NULL;
	if (posix_memalign(&ptr, align, req_size != 0U ? req_size : align) != 0 ||
	    ptr == NULL)
		return -1;
	*block = (hal_physaddr_t)(uintptr_t)ptr;
	return 0;
}

int
hal_pmem_free(
	hal_physaddr_t *block,
	size_t size)
{
	(void)size;
	if (block != NULL)
		free((void *)(uintptr_t)*block);
	return 0;
}

void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr)
{
	return (void *)(uintptr_t)paddr;
}

void
kern_preempt_disable(void)
{
}

void
kern_preempt_enable(void)
{
}

int
kern_preempt_active(void)
{
	return 0;
}

int
vm_phys_kernel_take(
	size_t pages)
{
	(void)pages;
	return 0;
}

void
vm_phys_kernel_cancel(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_kernel_settle(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_kernel_freed(
	size_t pages)
{
	(void)pages;
}

void
sched_sleep(
	uint64_t deadline)
{
	(void)deadline;
}

int
backing_mutation_begin_inode(
	struct inode *inode,
	struct backing_mutation_guard *guard)
{
	(void)inode;
	(void)guard;
	return 0;
}

int
backing_mutation_begin_inode_claimed(
	struct inode *inode,
	const struct backing_claim *claim,
	struct backing_mutation_guard *guard)
{
	(void)inode;
	(void)claim;
	(void)guard;
	return 0;
}

int
backing_mutation_begin_disk(
	struct disk *disk,
	uint64_t start,
	uint64_t count,
	const struct backing_claim *claim,
	struct backing_mutation_guard *guard)
{
	(void)disk;
	(void)start;
	(void)count;
	(void)claim;
	(void)guard;
	return 0;
}

void
backing_mutation_end(
	struct backing_mutation_guard *guard)
{
	(void)guard;
}

int
backing_claim_check_mount(
	struct disk *disk,
	unsigned flags)
{
	(void)disk;
	(void)flags;
	return 0;
}

void
backing_claim_release(
	struct backing_claim *claim)
{
	(void)claim;
}

void
record_lock_release_file(
	void *file)
{
	(void)file;
}

void
record_lock_inode_destroy(
	void *inode)
{
	(void)inode;
}

void
file_async_forget(
	void *file)
{
	(void)file;
}

const void *
fifo_file_ops(void)
{
	return NULL;
}

struct disk *
disk_find(
	const char *name)
{
	(void)name;
	return NULL;
}

void
disk_release(
	struct disk *disk)
{
	(void)disk;
}

int
disk_open(
	struct disk *disk)
{
	(void)disk;
	return 13;
}

void
disk_close(
	struct disk *disk)
{
	(void)disk;
}

/* No disk of these tests loses a write. */
unsigned
disk_flush_lost(
	struct disk *disk)
{
	(void)disk;
	return 0U;
}

int
disk_media_status(
	const struct disk *disk)
{
	(void)disk;
	return 0;
}

int
disk_resolve_range(
	struct disk *disk,
	uint64_t start,
	uint32_t count,
	struct disk **leaf,
	uint64_t *out_start)
{
	(void)disk;
	(void)start;
	(void)count;
	(void)leaf;
	(void)out_start;
	return 3;
}

int
cdev_file_can_seek(
	struct file *file)
{
	(void)file;
	return 0;
}

int
cdev_file_read_never_waits(
	struct file *file)
{
	(void)file;
	return 0;
}

int
pipe_file_is_pipe(
	void *file)
{
	(void)file;
	return 0;
}

void *
socket_from_file(
	void *file)
{
	(void)file;
	return NULL;
}

void
socket_ref(
	void *socket)
{
	(void)socket;
}

void
socket_release(
	void *socket)
{
	(void)socket;
}

int
socket_tryref(
	void *socket)
{
	(void)socket;
	return 0;
}

int
socket_file_takes_pinned(
	void *file)
{
	(void)file;
	return 0;
}

ssize_t
socket_file_write_pinned(
	void *file,
	const void *buf,
	size_t len)
{
	(void)file;
	(void)buf;
	(void)len;
	return -21;
}

int
socket_poll_common(
	void *file,
	unsigned events)
{
	(void)file;
	(void)events;
	return 0;
}

int
filedesc_get_file(
	struct filedesc *table,
	int fd,
	struct file **result)
{
	(void)table;
	(void)fd;
	if (result != NULL)
		*result = NULL;
	return 19; /* EBADF */
}

void
fd_object_get(
	const struct fd_object *obj)
{
	(void)obj;
}

int
fd_object_put(
	struct fd_object *obj)
{
	(void)obj;
	return 0;
}

void
fd_object_clear(
	struct fd_object *obj)
{
	(void)obj;
}

int
copyin_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	void *destination,
	size_t size)
{
	(void)pin;
	(void)offset;
	(void)destination;
	(void)size;
	return 23;
}

int
copyout_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	const void *source,
	size_t size)
{
	(void)pin;
	(void)offset;
	(void)source;
	(void)size;
	return 23;
}

int
uaccess_pin(
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct uaccess_pin *pin)
{
	(void)address;
	(void)size;
	(void)prot;
	(void)pin;
	return 23;
}

void
uaccess_unpin(
	struct uaccess_pin *pin)
{
	(void)pin;
}

void *
io_pool_borrow(
	size_t size)
{
	return malloc(size != 0U ? size : 1U);
}

void
io_pool_release(
	void *buf)
{
	free(buf);
}

void
io_stats_record(
	unsigned kind,
	uint64_t bytes)
{
	(void)kind;
	(void)bytes;
}

const void *
kern_boot_parameters_current(void)
{
	return NULL;
}

const char *
kern_boot_parameters_value(
	const void *params,
	const char *key)
{
	(void)params;
	(void)key;
	return NULL;
}

int
posix_acl_check_access(
	void *inode,
	const void *cred,
	int requested)
{
	(void)inode;
	(void)cred;
	(void)requested;
	return 62;
}

int
posix_acl_chmod(
	void *inode,
	unsigned mode)
{
	(void)inode;
	(void)mode;
	return 0;
}

int
posix_acl_load(
	void *inode,
	const char *name,
	void *acl)
{
	(void)inode;
	(void)name;
	(void)acl;
	return 62;
}

int
posix_acl_store(
	void *inode,
	const char *name,
	const void *acl)
{
	(void)inode;
	(void)name;
	(void)acl;
	return 21;
}

int
fat_file_set_format_claim(
	void *file,
	void *claim)
{
	(void)file;
	(void)claim;
	return 21;
}

void
slow_report_begin(
	void *report,
	const char *what)
{
	(void)report;
	(void)what;
}

void
slow_report_note(
	void *report,
	const char *msg)
{
	(void)report;
	(void)msg;
}

void
slow_report_end(
	void *report)
{
	(void)report;
}

void
shutdown_limit_begin(
	uint64_t limit_ms)
{
	(void)limit_ms;
}

void
shutdown_limit_volume(
	struct mount *mountp)
{
	(void)mountp;
}

int
shutdown_limit_failed(
	const struct mount *mountp)
{
	(void)mountp;
	return 0;
}

int
shutdown_limit_settle(
	struct mount *mountp,
	int error)
{
	(void)mountp;
	return error;
}

int
shutdown_limit_gave_up(
	const struct mount *mountp)
{
	(void)mountp;
	return 0;
}

void
shutdown_limit_tell(
	struct mount *mountp)
{
	(void)mountp;
}
#endif

struct stub_thread_wrap {
	pthread_t thread;
};

struct stub_barrier_wrap {
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	unsigned target;
	unsigned arrived;
	unsigned phase;
};

int
userfs_stub_thread_create(
	void **handle_out,
	void *(*fn)(void *),
	void *arg)
{
	struct stub_thread_wrap *wrap;

	wrap = (struct stub_thread_wrap *)calloc(1U, sizeof(*wrap));
	if (wrap == NULL)
		return ENOMEM;
	if (pthread_create(&wrap->thread, NULL, fn, arg) != 0) {
		free(wrap);
		return ENOMEM;
	}
	*handle_out = wrap;
	return 0;
}

void
userfs_stub_thread_join(
	void *handle)
{
	struct stub_thread_wrap *wrap;

	if (handle == NULL)
		return;
	wrap = (struct stub_thread_wrap *)handle;
	(void)pthread_join(wrap->thread, NULL);
	free(wrap);
}

void
userfs_stub_barrier_init(
	void **handle_out,
	unsigned count)
{
	struct stub_barrier_wrap *bar;

	bar = (struct stub_barrier_wrap *)calloc(1U, sizeof(*bar));
	if (bar == NULL)
		abort();
	(void)pthread_mutex_init(&bar->mutex, NULL);
	(void)pthread_cond_init(&bar->cond, NULL);
	bar->target = count;
	*handle_out = bar;
}

void
userfs_stub_barrier_wait(
	void *handle)
{
	struct stub_barrier_wrap *bar;
	unsigned phase;

	bar = (struct stub_barrier_wrap *)handle;
	(void)pthread_mutex_lock(&bar->mutex);
	phase = bar->phase;
	bar->arrived++;
	if (bar->arrived == bar->target) {
		bar->arrived = 0U;
		bar->phase++;
		(void)pthread_cond_broadcast(&bar->cond);
	} else {
		while (bar->phase == phase)
			(void)pthread_cond_wait(&bar->cond, &bar->mutex);
	}
	(void)pthread_mutex_unlock(&bar->mutex);
}

void
userfs_stub_barrier_destroy(
	void *handle)
{
	struct stub_barrier_wrap *bar;

	if (handle == NULL)
		return;
	bar = (struct stub_barrier_wrap *)handle;
	(void)pthread_cond_destroy(&bar->cond);
	(void)pthread_mutex_destroy(&bar->mutex);
	free(bar);
}

void
userfs_stub_printf(
	const char *fmt,
	...)
{
	va_list ap;

	va_start(ap, fmt);
	(void)vprintf(fmt, ap);
	va_end(ap);
}

/* Lets the other threads run for a while, in real time. */
void
userfs_stub_sleep_ms(
	unsigned milliseconds)
{
	struct timespec step;

	step.tv_sec = (time_t)(milliseconds / 1000U);
	step.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&step, NULL);
}

void
userfs_stub_abort(void)
{
	abort();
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
