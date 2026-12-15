/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the character device registry in src/kern/dev/cdev.c.
 *
 * Two published devices never share a name or a device number, because the
 * device number is what stat reports and what devfs keys permissions by.  A
 * number is free again once its owner is unregistered.  A device that
 * supplies no ioctl operation answers ENOTTY.  The kernel primitives are
 * stubbed in one thread.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/cdev-registry-host-test.c -o <out> && <out>
 *
 * -DCDEV_TEST_SOURCE=\"path\" tests another copy of cdev.c (mutations).
 * A relative path is read from the directory of this file.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/errno.h>
#include <uapi/poll.h>
#include <uapi/types.h>

/* Host stubs for the kernel headers used by src/kern/dev/cdev.c. */
#define KERN_KERN_ATOMIC_H
#define KERN_KERN_FILE_H
#define KERN_KERN_KCRT_H
#define KERN_KERN_KLOG_H
#define KERN_KERN_KMEM_H
#define KERN_KERN_LOCK_H
#define KERN_KERN_POLL_H

#define LOCK_RANK_DEVICE 0

typedef struct {
	unsigned value;
} atomic_uint_t;

typedef struct {
	unsigned value;
} refcount_t;

struct spinlock {
	struct {
		int held;
	} state;
	int rank;
	const char *name;
	int a;
	int b;
};

struct inode {
	void *i_data;
};

struct vm_device_mapping;
struct file;

struct file_ops {
	int (*open)(struct file *);
	ssize_t (*read)(struct file *, void *, size_t);
	ssize_t (*write)(struct file *, const void *, size_t);
	off_t (*seek)(struct file *, off_t, int);
	int (*ioctl)(struct file *, unsigned long, uintptr_t);
	int (*poll)(struct file *, short, short *);
	int (*close)(struct file *);
	int (*mmap)(struct file *, off_t, size_t, uint32_t,
	    struct vm_device_mapping **);
};

struct file {
	struct inode *f_inode;
	const struct file_ops *f_ops;
	void *f_data;
};

/* The registry takes its lock in one thread, so it only has to be balanced. */
static int lock_depth;

static unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	lock->state.held = 1;
	lock_depth++;
	return 0;
}

static void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)irq;
	lock->state.held = 0;
	lock_depth--;
}

static void
refcount_init(refcount_t *count, unsigned value)
{
	count->value = value;
}

static void
refcount_get(refcount_t *count)
{
	count->value++;
}

static int
refcount_put(refcount_t *count)
{
	count->value--;
	return count->value == 0;
}

#define atomic_load_acquire(object) ((object)->value)
#define atomic_store_release(object, newvalue) ((object)->value = (newvalue))

/* The allocator stub can be told to fail, to check that nothing leaks. */
static void *
kern_calloc(size_t count, size_t size)
{
	return calloc(count, size);
}

static void
kern_free(void *pointer)
{
	free(pointer);
}

#define kern_strcmp strcmp
#define kern_strcpy strcpy
#define kern_strlen strlen
#define kern_strchr strchr

/*
 * Records the last log line, and whether the registry held its lock while
 * it was written (a log must not be written under the registry lock).
 */
static char log_text[256];
static int log_count;
static int log_under_lock;

static void
kern_logf(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(log_text, sizeof(log_text), format, arguments);
	va_end(arguments);

	log_count++;
	if (lock_depth != 0)
		log_under_lock = 1;
}

#ifndef CDEV_TEST_SOURCE
#define CDEV_TEST_SOURCE "../src/kern/dev/cdev.c"
#endif
#include CDEV_TEST_SOURCE

static int failures;

static void
check(int condition, const char *what)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

static const struct cdev_ops plain_ops = { 0 };

static int
ioctl_answers(struct file *file, unsigned long request, uintptr_t argument)
{
	(void)file;
	(void)request;
	(void)argument;
	return 0;
}

static const struct cdev_ops ioctl_ops = {
	.ioctl = ioctl_answers,
};

/* A device number is held by one device at a time. */
static void
test_number_is_unique(void)
{
	struct cdev *found;
	int error;

	cdev_reset();
	log_count = 0;

	error = cdev_register("alpha", 0x00010001U, &plain_ops, NULL);
	check(error == 0, "first registration succeeds");

	/* The same name is refused. */
	error = cdev_register("alpha", 0x00010002U, &plain_ops, NULL);
	check(error == EEXIST, "same name is EEXIST");

	/* A different name with the same number is refused and logged. */
	error = cdev_register("beta", 0x00010001U, &plain_ops, NULL);
	check(error == EEXIST, "same number under another name is EEXIST");
	check(log_count == 1, "the clash is logged once");
	check(strstr(log_text, "beta") != NULL, "log names the new device");
	check(strstr(log_text, "alpha") != NULL, "log names the holder");
	check(strstr(log_text, "0x10001") != NULL, "log gives the number");
	check(log_under_lock == 0, "log is written outside the lock");
	check(lock_depth == 0, "the registry lock is released");

	/* The refused device is not published. */
	found = cdev_find_ref("beta");
	check(found == NULL, "refused device is not published");

	/* A different number is accepted. */
	error = cdev_register("beta", 0x00010002U, &plain_ops, NULL);
	check(error == 0, "different number succeeds");
	check(log_count == 1, "success does not log");
}

/* A number is reusable once its owner is unregistered. */
static void
test_number_reusable_after_unregister(void)
{
	struct cdev *first;
	struct cdev *second;
	int error;

	cdev_reset();

	error = cdev_register_managed("gamma", 0x00020000U, &plain_ops, NULL,
	    NULL, &first);
	check(error == 0, "managed registration succeeds");

	error = cdev_register_managed("delta", 0x00020000U, &plain_ops, NULL,
	    NULL, &second);
	check(error == EEXIST, "number held while the owner is published");
	check(second == NULL, "a refused registration clears the result");

	error = cdev_unregister(first);
	check(error == 0, "unregister succeeds");
	cdev_release(first);

	error = cdev_register_managed("delta", 0x00020000U, &plain_ops, NULL,
	    NULL, &second);
	check(error == 0, "number is free after unregister");
	cdev_unregister(second);
	cdev_release(second);
}

/* A request is forwarded to the device's own ioctl. */
static void
test_ioctl_forwarded(void)
{
	struct cdev *device;
	struct inode inode;
	struct file file;
	int error;

	cdev_reset();

	error = cdev_register_managed("epsilon", 0x00030000U, &ioctl_ops, NULL,
	    NULL, &device);
	check(error == 0, "ioctl device registers");

	memset(&inode, 0, sizeof(inode));
	memset(&file, 0, sizeof(file));
	inode.i_data = device;
	file.f_inode = &inode;
	file.f_ops = &cdev_file_ops;

	error = cdev_file_ops.ioctl(&file, 1UL, 0);
	check(error == 0, "the device's ioctl answers");

	cdev_unregister(device);
	cdev_release(device);
}

/* A device without an ioctl operation answers ENOTTY, as a non-terminal. */
static void
test_ioctl_missing(void)
{
	struct cdev *device;
	struct inode inode;
	struct file file;
	int error;

	cdev_reset();

	error = cdev_register_managed("zeta", 0x00040000U, &plain_ops, NULL,
	    NULL, &device);
	check(error == 0, "device without ioctl registers");

	memset(&inode, 0, sizeof(inode));
	memset(&file, 0, sizeof(file));
	inode.i_data = device;
	file.f_inode = &inode;
	file.f_ops = &cdev_file_ops;

	error = cdev_file_ops.ioctl(&file, 1UL, 0);
	check(error == ENOTTY, "a device without ioctl answers ENOTTY");

	cdev_unregister(device);
	cdev_release(device);
}

int
main(void)
{
	test_number_is_unique();
	test_number_reusable_after_unregister();
	test_ioctl_forwarded();
	test_ioctl_missing();

	if (failures != 0) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}

	printf("PASS cdev-registry-host-test\n");
	return 0;
}
