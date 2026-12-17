/* -*- mode: c; c-file-style: "bsd"; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Character device
 */

#ifndef KERN_KERN_CDEV_H
#define KERN_KERN_CDEV_H

#include <kern/atomic.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>

struct file;
struct file_ops;
struct vm_device_mapping;

/* Releases driver data after the last reference on its cdev generation. */
typedef void (*cdev_finalizer_t)(void *);

/* Dispatches open file operations for every device using one driver. */
struct cdev_ops {
	int (*open)(struct file *);
	int (*close)(struct file *);
	ssize_t (*read)(struct file *, void *, size_t);
	ssize_t (*write)(struct file *, const void *,size_t);
	int (*ioctl)(struct file *, unsigned long, uintptr_t);
	int (*poll)(struct file *, short, short *);

	/*
	 * The object whose readiness changes an O_ASYNC owner is told of, as
	 * struct file_ops async_key says for a file.  A device whose changes
	 * are not reported by name leaves this out and cannot be followed.
	 */
	const void *(*async_key)(struct file *);

	/*
	 * Moves the read and write position.  A device without one leaves
	 * this out and a seek on it is refused, which is right for a
	 * terminal; a device whose contents do not depend on the position
	 * supplies it so that a caller asking where it is gets an answer
	 * rather than an error.
	 */
	off_t (*seek)(struct file *, off_t, int);

	/* Success transfers one retained device view; the caller must release its reference. */
	int (*mmap)(struct file *, off_t, size_t, uint32_t, struct vm_device_mapping **);

	/* CDEV_READ_NEVER_WAITS and the like. */
	unsigned flags;
};

/*
 * A read never waits for data (zero, null, random): read(2) fills a long
 * request through several transfers instead of returning after the first.
 */
#define CDEV_READ_NEVER_WAITS	0x0001U

/*
 * One immutable device generation retained by registry, driver and inodes.
 * registry_next belongs exclusively to the registry and its spinlock.
 */
struct cdev {
	struct cdev *registry_next;
	char name[32];
	dev_t rdev;
	const struct cdev_ops *ops;
	void *data;
	cdev_finalizer_t finalizer;
	refcount_t refs;
	uint64_t generation;
	atomic_uint_t published;
};

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
/* Explicitly unpublishes all devices; boot initialization does not call it. */
void
cdev_reset(void);
#endif

int
cdev_register(
	const char *name,
	dev_t rdev,
	const struct cdev_ops *ops,
	void *data);

/*
 * Publishes one managed, immutable character-device generation.
 *
 * The returned reference belongs to the caller.  The registry owns a
 * separate reference until cdev_unregister() or cdev_reset() unpublishes the
 * generation.  The finalizer runs after both those references and every
 * devfs inode reference have been released.  A failed registration does not
 * consume data and does not call the finalizer.
 */
int
cdev_register_managed(
	const char *name,
	dev_t rdev,
	const struct cdev_ops *ops,
	void *data,
	cdev_finalizer_t finalizer,
	struct cdev **result);

int
cdev_unregister(
	struct cdev *device);

void
cdev_ref(
	struct cdev *device);

void
cdev_release(
	struct cdev *device);

int
cdev_is_published(
	const struct cdev *device);

uint64_t
cdev_generation(
	const struct cdev *device);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
struct cdev *
cdev_find_ref(
	const char *name);

unsigned
cdev_snapshot(
	struct cdev **snapshot,
	unsigned capacity);

/*
 * Allocates a complete coherent snapshot and retains every returned device.
 * The caller releases each device and frees the array with kern_free().
 * An empty snapshot succeeds with a NULL array and zero count.
 */
int
cdev_snapshot_alloc(
	struct cdev ***result,
	unsigned *count_out);

unsigned
cdev_count(void);

/* Reports whether a file is a device whose reads never wait. */
int
cdev_file_read_never_waits(
	struct file *file);

/* Reports whether a file is a device that keeps a position to seek in. */
int
cdev_file_can_seek(
	struct file *file);

/* Reports whether a file is a device that can be mapped into memory. */
int
cdev_file_can_map(
	struct file *file);
#endif

/*
 * Reads the driver data of one open of a device.
 *
 * Input: file is the open file the driver is serving, or NULL.
 *
 * Output: returns the pointer last stored with cdev_file_set_private() for
 * this open; at the start of an open it is the data the device was
 * registered with.  NULL when file is NULL.
 *
 * Precondition: the call is made from the device's own operations while the
 * file is open, so the file cannot go away.  The data is the driver's: the
 * kernel does not look at it, order it, or free it.
 *
 * Errors: none.
 */
void *
cdev_file_private(
	const struct file *file);

/*
 * Stores the driver data of one open of a device.
 *
 * Input: file is the open file the driver is serving, or NULL, which does
 * nothing.  data is any pointer, including NULL.
 *
 * Output: later cdev_file_private() calls on the same file return data.
 *
 * Precondition: as for cdev_file_private().  The driver frees what data
 * points to, in its close operation.
 *
 * Errors: none.
 */
void
cdev_file_set_private(
	struct file *file,
	void *data);

/*
 * Reads the position of an open of a device.
 *
 * Input: file is the open file the driver is serving, or NULL.
 *
 * Output: the byte position the next read or write starts at, as the kernel
 * keeps it for this open.  0 when file is NULL.
 *
 * Precondition: as for cdev_file_private().
 *
 * Errors: none.
 */
off_t
cdev_file_offset(
	const struct file *file);

/*
 * Stores the position of an open of a device.
 *
 * Input: file is the open file the driver is serving, or NULL, which does
 * nothing.  offset is the new byte position.
 *
 * Output: later cdev_file_offset() calls on the same file return offset.
 *
 * Precondition: as for cdev_file_private().  The kernel does not range-check
 * the value; the driver decides what a position means for its device.
 *
 * Errors: none.
 */
void
cdev_file_set_offset(
	struct file *file,
	off_t offset);

/*
 * Reads the data of the device node an open file was made on.
 *
 * Input: file is the open file the driver is serving, or NULL.
 *
 * Output: the data pointer of the device (the one given to cdev_register()
 * or cdev_register_managed()) that the file's device node stands for.  NULL
 * when file is NULL, the file has no device node, or the node has no
 * device.
 *
 * Precondition: as for cdev_file_private().  The device stays alive while
 * the file is open.
 *
 * Errors: none.
 */
void *
cdev_file_node_data(
	const struct file *file);

/*
 * Reads the status flags of an open file.
 *
 * Input: file is the open file the driver is serving, or NULL.
 *
 * Output: the flags of the open: the access mode (mask O_ACCMODE) and the
 * status flags that can change after the open, such as O_NONBLOCK and
 * O_APPEND, with the values of <uapi/fcntl.h>.  0 when file is NULL.
 *
 * Precondition: as for cdev_file_private().  The value is read once, with
 * acquire ordering, and another thread may change it afterwards.
 *
 * Errors: none.
 */
int
cdev_file_status_flags(
	const struct file *file);

/*
 * Judges whether the calling process may use the device an open file is on.
 *
 * It allows the superuser, the user the device node belongs to, and a member
 * of the node's group when the node's mode gives its group both read and
 * write (0060).  Anyone else is refused whatever the other mode bits say.
 * One referenced credential is used for the whole judgment, so a concurrent
 * change to the process's credentials does not change the answer halfway.
 *
 * Input: file is the open file the driver is serving, not NULL.  caller_euid
 * is where to store the caller's effective user id, or NULL.
 *
 * Output: 0 when the caller is allowed.  EACCES when it is refused, or when
 * the calling thread has no credential.  EINVAL when file is NULL.
 * *caller_euid is written whenever the caller has a credential, allowed or
 * refused, so the driver can name the user in its log; it is not written
 * for EINVAL or for a missing credential.
 *
 * Precondition: the call is made from the device's open operation, in the
 * context of the process that opens the node.
 *
 * Errors: EACCES, EINVAL.
 */
int
cdev_caller_access(
	const struct file *file,
	uid_t *caller_euid);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
extern const struct file_ops cdev_file_ops;
#endif

#endif
