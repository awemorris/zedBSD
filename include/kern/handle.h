/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Typed kernel objects whose lifetime can be carried by ordinary descriptors.
 */

#ifndef KERN_KERN_HANDLE_H
#define KERN_KERN_HANDLE_H

#include <kern/atomic.h>
#include <stdint.h>

/* Driver implementations own payload identity; generic descriptors only classify the wrapper. */
enum kernel_handle_type {
	KERNEL_HANDLE_DRIVER = 1,
};

/* Final destruction belongs to the subsystem that supplied the payload. */
struct kernel_handle_ops {
	void (*release)(void *object);
	int (*poll)(void *object, short events, short *revents);
};

/*
 * One immutable typed payload, retained by descriptors, messages and kernel work.
 * handle_create allocates this standalone wrapper; final put releases the payload
 * before freeing the wrapper. Callers never allocate or embed it themselves.
 */
struct kernel_handle {
	refcount_t refcnt;
	uint32_t type;
	const struct kernel_handle_ops *ops;
	void *object;
};

/* Success owns the payload and returns one reference; failure owns nothing. */
int handle_create(uint32_t type, const struct kernel_handle_ops *ops, void *object, struct kernel_handle **result);
void handle_get(struct kernel_handle *handle);
void handle_put(struct kernel_handle *handle);

/*
 * Create returns a descriptor or negative errno and retains a new reference on
 * success. The caller keeps its input reference on every result. Only O_CLOEXEC
 * and O_CLOFORK are accepted. Get returns a strong reference of the exact type,
 * or NULL. Both operations address the current thread's process descriptor table.
 */
int handle_fd_create(struct kernel_handle *handle, int flags);
struct kernel_handle *handle_fd_get(int descriptor, uint32_t expected_type);

/*
 * Reserves a descriptor of the current process, publishes its number, and
 * installs a handle in it.
 *
 * Input: handle is the handle the caller holds one reference of, not NULL.
 * flags is 0 or a combination of O_CLOEXEC and O_CLOFORK; any other bit is
 * refused.  publish is called as publish(context, descriptor) once the
 * descriptor number is reserved, and copies the number out to the caller's
 * user memory; it returns 0, or a positive errno to refuse the install.
 * context is passed to it unchanged.  publish is not NULL.
 *
 * Output: the installed descriptor number (0 or more) on success, with the
 * caller's reference moved to the descriptor.  A negative errno on failure,
 * with the reservation withdrawn and the caller's reference still the
 * caller's.  The sign matches handle_fd_create().
 *
 * Precondition: a system call context: the calling thread belongs to a
 * process that is not process0 and has a descriptor table.  publish runs
 * before the handle is installed, so it may fail without leaving a
 * descriptor behind; it may sleep (a user copy), so no spinlock is held.
 *
 * Errors: -EINVAL (handle or publish is NULL, or an unknown flag bit),
 * -ESRCH (the caller has no process, is a kernel thread of process0, or has
 * no descriptor table), the errors of reserving and installing a
 * descriptor (-EMFILE and the like), and -(the positive errno of publish).
 */
int handle_fd_install(struct kernel_handle *handle, int flags,
    int (*publish)(void *context, int descriptor), void *context);

#endif
