/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for mq_open in src/kern/ipc/posix-mq.c (BUG-787).
 *
 * O_CREAT has no effect on a queue that already exists: the open must not
 * look at the attributes, so a zero or over-limit attribute does not fail
 * it, and O_CREAT | O_EXCL on an existing name must give EEXIST.  Only a
 * name that does not exist is created, and then the attributes are checked.
 * The kernel primitives are stubs; the call runs in one thread, and a hook
 * can change the name table between the lookup and the binding to model a
 * racing creator or unlinker.
 *
 * The longest name, "/" and KERN_POSIX_MQ_NAME_MAX characters, is checked
 * for a caller that is not the superuser, and a longer one is refused.
 *
 * Build and run from the top of the tree with
 * tests/posix-mq-open-host-test.sh.
 *
 * -DMQ_TEST_SOURCE=\"path\" tests another copy of posix-mq.c (mutations).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <signal.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/posix-mq.h>

/* Host stubs for the kernel primitives used by src/kern/ipc/posix-mq.c. */
#define KERN_KERN_CLOCK_H
#define KERN_KERN_CRED_H
#define KERN_KERN_FILE_H
#define KERN_KERN_FILEDESC_H
#define KERN_KERN_KMEM_H
#define KERN_KERN_KCRT_H
#define KERN_KERN_PROCESS_H
#define KERN_KERN_SIGNAL_H
#define KERN_KERN_SYSV_IPC_H
#define KERN_KERN_THREAD_H
#define KERN_KERN_UACCESS_H
#define KERN_UAPI_SIGNAL_H
#define KERN_UAPI_TIME_H

#define WAITQ_CANCELABLE 1U
#define WAITQ_INTERRUPTIBLE 2U
#define FILEDESC_CLOEXEC 1U
#define CLOCK_REALTIME 0
#define FILEDESC_RESERVE_MAX 4

struct mutex {
	int held;
};
struct wait_queue {
	int unused;
};
struct kern_timespec {
	int64_t tv_sec;
	int32_t tv_nsec;
};
#define __KERN_SIGEV_THREAD_SIGNAL 64
struct signal_info {
	int code;
	int error;
	pid_t pid;
	uid_t uid;
	uint64_t value;
};
struct ucred {
	uid_t ruid;
	uid_t euid;
	gid_t egid;
};
struct filedesc {
	int unused;
};
struct file;
struct process;
struct file_ops {
	ssize_t (*read)(struct file *, void *, size_t);
	ssize_t (*write)(struct file *, const void *, size_t);
	int (*close)(struct file *);
	void (*descriptor_closed)(struct file *, struct process *);
	unsigned close_on_exec;
};
struct file {
	const struct file_ops *f_ops;
	void *f_data;
	int flags;
};
struct process {
	pid_t pid;
	struct filedesc *fd;
	mode_t umask;
};
struct thread {
	struct process *proc;
};
struct filedesc_reservation {
	unsigned active;
};

static struct thread test_thread;
static struct process test_process;
static struct filedesc test_fd;
static struct ucred test_cred;
static struct thread *curthread = &test_thread;
static struct mutex sysv_ipc_lock;
static struct wait_queue sysv_ipc_waitq;

/* Test state. */
static unsigned test_total;
static unsigned test_failures;
static unsigned test_files_open;
static unsigned test_reservations;
static unsigned test_allocs;
static unsigned test_frees;
static unsigned test_attr_copies;
static void (*test_hook)(void);
static void (*test_reserve_hook)(void);

#define kern_calloc test_calloc
#define kern_malloc test_malloc
#define kern_free test_free
#define kern_memcpy memcpy
#define kern_memmove memmove
#define kern_memset memset
#define kern_strcmp strcmp
#define kern_strlen strlen

static void *
test_calloc(size_t count, size_t size)
{
	if (test_hook != NULL)
		test_hook();
	test_allocs++;
	return calloc(count, size);
}

static void *
test_malloc(size_t size)
{
	test_allocs++;
	return malloc(size);
}

static void
test_free(void *pointer)
{
	if (pointer != NULL)
		test_frees++;
	free(pointer);
}

static void mutex_lock(struct mutex *m) { m->held++; }
static void mutex_unlock(struct mutex *m) { m->held--; }

static int
copyin(uintptr_t user, void *kernel, size_t length)
{
	(void)length;
	memcpy(kernel, (const void *)user, length);
	test_attr_copies++;
	return 0;
}

static int
copyinstr(uintptr_t user, char *kernel, size_t length, size_t *done)
{
	size_t n = strlen((const char *)user) + 1U;

	if (n > length)
		return ENAMETOOLONG;
	memcpy(kernel, (const void *)user, n);
	*done = n;
	return 0;
}

static int copyout(const void *kernel, uintptr_t user, size_t length) { (void)user; (void)kernel; (void)length; return EFAULT; }
static const struct ucred *cred_current(void) { return &test_cred; }
static int cred_is_superuser(const struct ucred *c) { return c->euid == 0; }
static int cred_in_group(const struct ucred *c, gid_t g) { return c->egid == g; }
static void process_release(struct process *p) { (void)p; }
static struct process *process_ref(struct process *p) { return p; }
static int signal_send_process_info(struct process *p, int s, const struct signal_info *i) { (void)p; (void)s; (void)i; return 0; }
static uint64_t clock_ticks_ceil(void) { return 0; }
static int kern_clock_gettime(int id, struct timespec *t) { (void)id; t->tv_sec = 0; t->tv_nsec = 0; return 0; }
static int kern_timespec_sub(const struct kern_timespec *a, const struct kern_timespec *b, struct kern_timespec *r) { (void)a; (void)b; (void)r; return 0; }
static int kern_timespec_compare(const struct kern_timespec *a, const struct kern_timespec *b) { (void)a; (void)b; return 0; }
static int kern_duration_to_ticks_ceil(const struct timespec *d, uint64_t *t) { (void)d; *t = 0; return 0; }
static int kern_deadline_after(uint64_t now, uint64_t d, uint64_t *out) { *out = now + d; return 0; }
static uint64_t waitq_sequence(struct wait_queue *q) { (void)q; return 0; }
static void waitq_wake_all(struct wait_queue *q) { (void)q; }
static int sysv_ipc_sleep(uint64_t o, uint64_t d, unsigned f) { (void)o; (void)d; (void)f; return EINTR; }
static int file_status_flags_get(struct file *f) { return f->flags; }
static int file_status_flags_update(struct file *f, int set, int clear) { f->flags = (f->flags | set) & ~clear; return 0; }

static int
file_create_pseudo(const struct file_ops *ops, int flags, void *data, struct file **out)
{
	struct file *f = calloc(1, sizeof(*f));

	f->f_ops = ops;
	f->flags = flags;
	f->f_data = data;
	test_files_open++;
	*out = f;
	return 0;
}

static int
file_close(struct file *f)
{
	if (f->f_ops->close != NULL)
		f->f_ops->close(f);
	test_files_open--;
	free(f);
	return 0;
}

static int
filedesc_reserve_many(struct filedesc *fd, unsigned count, unsigned flags, struct filedesc_reservation *r)
{
	(void)fd; (void)count; (void)flags;
	if (test_reserve_hook != NULL) {
		void (*hook)(void) = test_reserve_hook;

		test_reserve_hook = NULL;
		hook();
	}
	r->active = 1U;
	test_reservations++;
	return 0;
}

static void
filedesc_abort_reserved(struct filedesc_reservation *r)
{
	if (r->active != 0U) {
		r->active = 0U;
		test_reservations--;
	}
}

static struct file *test_committed;

static int
filedesc_commit_reserved(struct filedesc_reservation *r, struct file **files, int *descriptors)
{
	r->active = 0U;
	test_reservations--;
	test_committed = files[0];
	*descriptors = 3;
	return 0;
}

static int filedesc_get_file(struct filedesc *fd, int d, struct file **f) { (void)fd; (void)d; (void)f; return EBADF; }

#ifdef MQ_TEST_SOURCE
#include MQ_TEST_SOURCE
#else
#include "kern/ipc/posix-mq.c"
#endif

static void
test_expect(int condition, const char *what)
{
	test_total++;
	if (condition == 0) {
		test_failures++;
		printf("FAIL: %s\n", what);
	}
}

static void
test_expect_int(intptr_t got, intptr_t want, const char *what)
{
	test_total++;
	if (got != want) {
		test_failures++;
		printf("FAIL: %s: got %ld want %ld\n", what, (long)got, (long)want);
	}
}

/* Calls mq_open and, on success, closes the descriptor at once. */
static intptr_t
test_open(const char *name, unsigned oflag, const struct kern_posix_mq_attr *attr)
{
	uintptr_t args[6];
	intptr_t result;

	test_committed = NULL;
	memset(args, 0, sizeof(args));
	args[0] = KERN_POSIX_MQ_OPEN;
	args[1] = (uintptr_t)name;
	args[2] = oflag;
	args[3] = 0600U;
	args[4] = (uintptr_t)attr;
	result = sys_posix_mq_call(args);
	return result;
}

static void
test_close_committed(void)
{
	if (test_committed != NULL)
		file_close(test_committed);
	test_committed = NULL;
}

static intptr_t
test_unlink(const char *name)
{
	uintptr_t args[6];

	memset(args, 0, sizeof(args));
	args[0] = KERN_POSIX_MQ_UNLINK;
	args[1] = (uintptr_t)name;
	return sys_posix_mq_call(args);
}

static void
test_clean(const char *what)
{
	test_expect_int((intptr_t)test_reservations, 0, what);
	test_expect_int((intptr_t)test_files_open, 0, what);
}

/* A queue made by a racing creator while the call allocates its own. */
static const char *test_race_name;

static void
test_race_hook(void)
{
	struct kern_posix_mq_attr other = {0, 3, 64, 0};

	/* One shot: the creator's own allocations must not recurse. */
	test_hook = NULL;

	/* A creator wins: the name appears. */
	(void)test_open(test_race_name, O_RDWR | O_CREAT, &other);
	test_close_committed();
}

static void
test_unlink_hook(void)
{
	/* The queue the caller found is unlinked before it binds its file. */
	(void)test_unlink(test_race_name);
}

static void
test_cases(void)
{
	static const char name[] = "/bug787";
	static const char other[] = "/bug787-other";
	struct kern_posix_mq_attr zero = {0, 0, 8, 0};
	struct kern_posix_mq_attr huge = {0, 2000, 8, 0};
	struct kern_posix_mq_attr bigmsg = {0, 4, 70000, 0};
	struct kern_posix_mq_attr good = {0, 5, 16, 0};
	struct kern_posix_mq_attr nomsg = {0, 4, 0, 0};
	struct posix_mq *queue;
	intptr_t result;

	/* A missing name without O_CREAT does not exist. */
	result = test_open(name, O_RDWR, NULL);
	test_expect_int(result, -ENOENT, "missing, no O_CREAT: ENOENT");

	/* A creation with bad attributes fails, and creates nothing. */
	result = test_open(name, O_RDWR | O_CREAT, &zero);
	test_expect_int(result, -EINVAL, "new, maxmsg 0: EINVAL");
	result = test_open(name, O_RDWR | O_CREAT, &nomsg);
	test_expect_int(result, -EINVAL, "new, msgsize 0: EINVAL");
	result = test_open(name, O_RDWR | O_CREAT, &huge);
	test_expect_int(result, -ENOSPC, "new, maxmsg over limit: ENOSPC");
	result = test_open(name, O_RDWR | O_CREAT, &bigmsg);
	test_expect_int(result, -ENOSPC, "new, msgsize over limit: ENOSPC");
	result = test_open(name, O_RDWR, NULL);
	test_expect_int(result, -ENOENT, "failed creations left no queue");
	test_clean("after failed creations");

	/* A creation with good attributes makes the queue. */
	result = test_open(name, O_RDWR | O_CREAT | O_EXCL, &good);
	test_expect(result >= 0, "new, good attr, O_EXCL: created");
	queue = test_committed != NULL ? test_committed->f_data : NULL;
	test_expect(queue != NULL && queue->maxmsg == 5 && queue->msgsize == 16, "created with the given attr");
	test_close_committed();

	/* O_CREAT does not look at the attributes of an existing queue. */
	result = test_open(name, O_RDWR | O_CREAT, &zero);
	test_expect(result >= 0, "existing, O_CREAT, maxmsg 0: opens");
	queue = test_committed != NULL ? test_committed->f_data : NULL;
	test_expect(queue != NULL && queue->maxmsg == 5, "existing queue keeps its attr (zero)");
	test_close_committed();

	result = test_open(name, O_RDWR | O_CREAT, &huge);
	test_expect(result >= 0, "existing, O_CREAT, maxmsg over limit: opens");
	test_close_committed();

	result = test_open(name, O_RDWR | O_CREAT, &bigmsg);
	test_expect(result >= 0, "existing, O_CREAT, msgsize over limit: opens");
	test_close_committed();

	result = test_open(name, O_RDONLY | O_CREAT, &nomsg);
	test_expect(result >= 0, "existing, O_CREAT, msgsize 0: opens");
	test_close_committed();

	result = test_open(name, O_RDWR | O_CREAT, &good);
	test_expect(result >= 0, "existing, O_CREAT, good attr: opens");
	queue = test_committed != NULL ? test_committed->f_data : NULL;
	test_expect(queue != NULL && queue->maxmsg == 5 && queue->msgsize == 16, "existing queue keeps its attr (other attr given)");
	test_close_committed();

	/* O_CREAT without attributes opens it too. */
	result = test_open(name, O_RDWR | O_CREAT, NULL);
	test_expect(result >= 0, "existing, O_CREAT, no attr: opens");
	test_close_committed();

	/* O_CREAT | O_EXCL on an existing name is EEXIST whatever the attributes. */
	result = test_open(name, O_RDWR | O_CREAT | O_EXCL, &good);
	test_expect_int(result, -EEXIST, "existing, O_CREAT|O_EXCL, good attr: EEXIST");
	result = test_open(name, O_RDWR | O_CREAT | O_EXCL, &zero);
	test_expect_int(result, -EEXIST, "existing, O_CREAT|O_EXCL, maxmsg 0: EEXIST");
	result = test_open(name, O_RDWR | O_CREAT | O_EXCL, &huge);
	test_expect_int(result, -EEXIST, "existing, O_CREAT|O_EXCL, over limit: EEXIST");
	result = test_open(name, O_RDWR | O_CREAT | O_EXCL, NULL);
	test_expect_int(result, -EEXIST, "existing, O_CREAT|O_EXCL, no attr: EEXIST");
	test_clean("after EEXIST opens");

	/* Without O_CREAT an existing queue opens. */
	result = test_open(name, O_RDWR, &zero);
	test_expect(result >= 0, "existing, no O_CREAT: opens");
	test_close_committed();

	/* A creator wins between the lookup and the binding: O_CREAT opens its queue. */
	test_race_name = other;
	test_hook = test_race_hook;
	result = test_open(other, O_RDWR | O_CREAT, &good);
	test_hook = NULL;
	test_expect(result >= 0, "race, creator wins, O_CREAT: opens the winner's queue");
	queue = test_committed != NULL ? test_committed->f_data : NULL;
	test_expect(queue != NULL && queue->maxmsg == 3 && queue->msgsize == 64, "race, creator wins: the winner's attr");
	test_close_committed();
	test_clean("after race, O_CREAT");
	result = test_unlink(other);
	test_expect_int(result, 0, "unlink the racing queue");

	/* The same with O_EXCL: the loser gets EEXIST. */
	test_hook = test_race_hook;
	result = test_open(other, O_RDWR | O_CREAT | O_EXCL, &good);
	test_hook = NULL;
	test_expect_int(result, -EEXIST, "race, creator wins, O_EXCL: EEXIST");
	test_clean("after race, O_EXCL");
	result = test_unlink(other);
	test_expect_int(result, 0, "unlink the racing queue (2)");

	/* The queue is unlinked after the lookup: O_CREAT makes a new one. */
	test_race_name = name;
	test_reserve_hook = test_unlink_hook;
	result = test_open(name, O_RDWR | O_CREAT, &good);
	test_reserve_hook = NULL;
	test_expect(result >= 0, "race, unlinked after lookup, O_CREAT: creates");
	queue = test_committed != NULL ? test_committed->f_data : NULL;
	test_expect(queue != NULL && queue->maxmsg == 5 && queue->msgsize == 16, "race, unlinked after lookup: new queue has the given attr");
	test_close_committed();
	test_clean("after the unlink race, O_CREAT");

	/* The same without O_CREAT: the name is gone. */
	test_reserve_hook = test_unlink_hook;
	result = test_open(name, O_RDWR, NULL);
	test_reserve_hook = NULL;
	test_expect_int(result, -ENOENT, "race, unlinked after lookup, no O_CREAT: ENOENT");
	test_clean("after the unlink race, no O_CREAT");

	/* Makes the queue again for the end of the test. */
	result = test_open(name, O_RDWR | O_CREAT, &good);
	test_expect(result >= 0, "creates it again");
	test_close_committed();

	/* Removes the queue; every allocation is given back. */
	result = test_unlink(name);
	test_expect_int(result, 0, "unlink");
	result = test_open(name, O_RDWR, NULL);
	test_expect_int(result, -ENOENT, "unlinked: ENOENT");
	test_clean("at the end");
	test_expect_int((intptr_t)test_allocs, (intptr_t)test_frees, "every allocation was freed");
}

/*
 * The longest name, "/" and 255 characters, names one queue that can be
 * opened again and unlinked; one character more is refused.  The caller is
 * not the superuser.
 */
static void
test_long_name(void)
{
	static char longest[KERN_POSIX_MQ_NAME_MAX + 2U];
	static char longer[KERN_POSIX_MQ_NAME_MAX + 3U];
	intptr_t result;

	memset(longest, 'a', sizeof(longest) - 1U);
	longest[0] = '/';
	memset(longer, 'a', sizeof(longer) - 1U);
	longer[0] = '/';

	result = test_open(longest, O_RDWR | O_CREAT | O_EXCL, NULL);
	test_expect(result >= 0, "longest name: created");
	test_close_committed();
	result = test_open(longest, O_RDWR, NULL);
	test_expect(result >= 0, "longest name: opens again");
	test_close_committed();
	result = test_open(longest, O_RDWR | O_CREAT | O_EXCL, NULL);
	test_expect_int(result, -EEXIST, "longest name: exists");
	result = test_unlink(longest);
	test_expect_int(result, 0, "longest name: unlinked");
	result = test_open(longest, O_RDWR, NULL);
	test_expect_int(result, -ENOENT, "longest name: gone");

	result = test_open(longer, O_RDWR | O_CREAT, NULL);
	test_expect_int(result, -ENAMETOOLONG, "longer name: refused");
	result = test_unlink(longer);
	test_expect_int(result, -ENAMETOOLONG, "longer name: unlink refused");
	test_clean("long names");
}

int
main(void)
{
	test_process.fd = &test_fd;
	test_process.umask = 0;
	test_thread.proc = &test_process;
	test_cred.euid = 1000;
	test_cred.ruid = 1000;
	test_cred.egid = 1000;

	test_cases();
	test_long_name();
	if (test_failures != 0U) {
		printf("posix-mq-open-host-test: FAIL %u/%u\n", test_failures, test_total);
		return 1;
	}
	printf("posix-mq-open-host-test: PASS %u/%u\n", test_total, test_total);
	return 0;
}
