/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of lsipc that do not depend on the System V tables: the USE%
 * text of the summary and the POSIX objects of /dev/shm (posix.c), and the
 * POSIX message queues (mqueue.c).
 *
 * POSIX shared memory objects and named semaphores live as files of
 * /dev/shm: the object "/NAME" of shm_open is the file NAME, and the
 * semaphore "/NAME" of sem_open is the file "sem.NAME" (src/libc/shm.c,
 * src/libc/semaphore.c).  Anyone may list the directory and stat its
 * files.  POSIX message queues have no file; the kernel lists their names
 * through /dev/system.
 *
 * Conventions: a function that can fail returns 0 or an errno value
 * (EINVAL for an argument out of range, ENOMEM when memory runs out,
 * ENOBUFS for a buffer too small).
 */

#ifndef USERLAND_BASE_LSIPC_LSIPC_H
#define USERLAND_BASE_LSIPC_LSIPC_H

#include "userland/base/common/lstable.h"

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <uapi/system.h>

/*
 * The size of a buffer that always holds lsipc_use_percent's text: the
 * largest is a 20-digit whole part, ".99%" and the NUL.
 */
#define LSIPC_PERCENT_TEXT_MAX	32U

/*
 * The size of a POSIX object's name as lsipc shows it, "/" and the name and
 * the NUL; a longer name is skipped by the scan.
 */
#define LSIPC_POSIX_NAME_MAX	256U

/* What a file of /dev/shm is (lsipc_posix_classify's answer, lsipc_posix_object's kind). */
#define LSIPC_POSIX_NONE	0U	/* not a POSIX object: ".", "..", "sem." alone */
#define LSIPC_POSIX_SHM		1U	/* a shared memory object */
#define LSIPC_POSIX_SEM		2U	/* a named semaphore */

/* The columns of the list of POSIX message queues (lsipc_mqueue_columns). */
#define LSIPC_MQUEUE_NAME	0U
#define LSIPC_MQUEUE_OWNER	1U
#define LSIPC_MQUEUE_PERMS	2U
#define LSIPC_MQUEUE_USEDBYTES	3U
#define LSIPC_MQUEUE_MSGS	4U
#define LSIPC_MQUEUE_MAXMSG	5U
#define LSIPC_MQUEUE_MSGSIZE	6U
#define LSIPC_MQUEUE_UID	7U
#define LSIPC_MQUEUE_GID	8U
#define LSIPC_MQUEUE_COUNT	9U

/* The columns, with NAME, OWNER, PERMS, USED-BYTES and MSGS shown by default. */
extern const struct lstable_column lsipc_mqueue_columns[LSIPC_MQUEUE_COUNT];

/*
 * One POSIX object found in /dev/shm.
 *
 * kind: LSIPC_POSIX_SHM or LSIPC_POSIX_SEM.  name: "/" and the object's
 * name as shm_open or sem_open takes it.  size: the file's size in bytes
 * (st_size).  mode: the nine permission bits (st_mode & 0777).  uid, gid:
 * the owner.  mtime: the last change of the contents, seconds since the
 * Epoch (st_mtime).
 */
struct lsipc_posix_object {
	unsigned int kind;
	char name[LSIPC_POSIX_NAME_MAX];
	uint64_t size;
	unsigned int mode;
	uid_t uid;
	gid_t gid;
	int64_t mtime;
};

/*
 * Writes how much of a limit is used, as lsipc's USE% column shows it.
 *
 * The value is used x 100 / limit, rounded half up to two decimal places,
 * written with exactly two decimals and a '%' ("0.00%", "12.50%",
 * "100.00%"; more than 100 is written as it is).  A limit of 0 gives "-",
 * and so does a used or a limit of 2^48 or more, which no IPC limit comes
 * near; below that, used x 10000 fits in 64 bits and nothing overflows.
 *
 * Hand calculation (the hundredths are (used x 10000 + limit / 2) /
 * limit, without overflow): used 1, limit 8 is 12.5, "12.50%"; used 1,
 * limit 3 is 33.333..., "33.33%"; used 2, limit 3 is 66.666...,
 * "66.67%"; used 1, limit 200 is 0.5, "0.50%"; used 1, limit 40000 is
 * 0.0025, "0.00%"; used 1, limit 20000 is 0.005, exactly half a
 * hundredth, "0.01%"; used 0, limit 128 is "0.00%"; used 3, limit 2 is
 * "150.00%".
 *
 * Returns 0; or ENOBUFS when the text does not fit (text is then "" when
 * size is at least 1); or EINVAL for a NULL text or a size of 0.
 */
int lsipc_use_percent(uint64_t used, uint64_t limit, char *text, size_t size);

/*
 * Tells what a file of /dev/shm is and gives the object's name.
 *
 * entry: a file name of the directory (no '/').  A name that begins with
 * "sem." and has at least one more byte is a semaphore named "/" and the
 * rest; ".", "..", "sem." alone and "" are no object; anything else is a
 * shared memory object named "/" and the whole entry.  The name is written
 * into name (size bytes) when it is an object.
 *
 * Returns LSIPC_POSIX_SHM, LSIPC_POSIX_SEM or LSIPC_POSIX_NONE.  When it is
 * an object whose name does not fit in size bytes, or entry or name is
 * NULL, or size is 0, it returns LSIPC_POSIX_NONE (and name is "" when it
 * can be written).
 */
unsigned int lsipc_posix_classify(const char *entry, char *name, size_t size);

/*
 * Lists the POSIX objects of a directory.
 *
 * directory: "/dev/shm" for lsipc; a test gives another directory.  Each
 * entry that lsipc_posix_classify says is an object and that lstat says is
 * a regular file is kept (others are skipped, and so is an entry that
 * vanishes between readdir and lstat).  The objects are sorted by kind
 * (shared memory first) and then by name in byte order.
 *
 * objects: receives an array allocated with malloc, which the caller frees
 * with free; NULL when count is 0.  count: receives the number of objects.
 *
 * Returns 0; or ENOENT when the directory does not exist (an empty list:
 * *objects NULL, *count 0, so a system without /dev/shm shows nothing);
 * or the error of opendir or readdir; or ENOMEM; or EINVAL for a NULL
 * argument.  On an error other than ENOENT nothing is allocated.
 */
int lsipc_posix_scan(const char *directory, struct lsipc_posix_object **objects, size_t *count);

/*
 * Orders two struct system_mqueue_info by their names in byte order, as
 * qsort takes it: negative, zero or positive.
 */
int lsipc_mqueue_compare(const void *left, const void *right);

/*
 * Lists the named POSIX message queues the kernel has.
 *
 * Every user sees every queue; no message is read.  A queue that was
 * unlinked has no name and is not listed.  The queues are sorted by name.
 *
 * queues: receives an array allocated with malloc, which the caller frees
 * with free; NULL when count is 0.  count: receives the number of queues.
 *
 * Returns 0; or ENOTTY when the kernel does not list the queues; or the
 * error of opening /dev/system or of the request; or ENOMEM; or EINVAL for
 * a NULL argument.  On an error nothing is allocated.  Built with a host C
 * library it gives an empty list.
 */
int lsipc_mqueue_read(struct system_mqueue_info **queues, size_t *count);

#endif
