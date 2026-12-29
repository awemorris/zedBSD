/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libuserfs: the daemon's side of a file system made over /dev/userfs.
 *
 * A daemon fills a struct userfs_operations, opens a session on a directory
 * of its own and calls userfs_session_serve() from as many threads as it
 * likes.  The library starts no threads of its own.  A program builds the
 * library's sources into itself; see userfs.4 for the rules a daemon keeps
 * and userfs-sample(8) for an example.
 */

#ifndef LIBUSERFS_USERFS_H
#define LIBUSERFS_USERFS_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/userfs.h>

struct userfs_session;		/* one channel and mount; made by userfs_session_open */
struct userfs_call;		/* one request, until it is answered; the library's */
struct userfs_list;		/* a directory's list being written */

/*
 * What the daemon does.  A NULL member answers EOPNOTSUPP.  Each returns 0
 * when it has answered or will answer the call later, or an errno, with which
 * the library answers it.  They run on the thread that serves; two may run at
 * once.  The names and the attributes a callback is given stay until its call
 * is answered.
 */
struct userfs_operations {
	int (*lookup)(void *context, struct userfs_call *call, uint64_t directory, const char *name);
	int (*getattr)(void *context, struct userfs_call *call, uint64_t node);
	int (*setattr)(void *context, struct userfs_call *call, uint64_t node, uint32_t flags, const struct userfs_attr *attr);
	int (*opendir)(void *context, struct userfs_call *call, uint64_t node);
	int (*open)(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint32_t flags);
	int (*fetch)(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint64_t offset, uint64_t length);
	int (*modify)(void *context, struct userfs_call *call, uint64_t node, uint64_t content);
	int (*sync)(void *context, struct userfs_call *call, uint64_t node, uint64_t content);
	int (*create)(void *context, struct userfs_call *call, uint64_t directory, const char *name, uint32_t mode);
	int (*mkdir)(void *context, struct userfs_call *call, uint64_t directory, const char *name, uint32_t mode);
	int (*unlink)(void *context, struct userfs_call *call, uint64_t directory, const char *name);
	int (*rmdir)(void *context, struct userfs_call *call, uint64_t directory, const char *name);
	int (*rename)(void *context, struct userfs_call *call, uint64_t from, const char *name, uint64_t to, const char *new_name, uint32_t flags);
	/* A notice: the content is no longer used.  It takes no answer. */
	void (*release)(void *context, uint64_t node, uint64_t content, uint32_t flags, const struct userfs_attr *attr);
};

/* Where and how to mount. */
struct userfs_options {
	const char *directory;		/* where to mount */
	const char *name;		/* shown as the source, 1 to 31 bytes */
	uint32_t flags;			/* USERFS_MOUNT_* */
	unsigned wait_seconds;		/* how long to try again while the mount an earlier daemon left is in use; 0 does not */
};

/* Every int function returns 0 or an errno. */
int userfs_session_open(const struct userfs_options *options, const struct userfs_operations *operations, void *context,
    struct userfs_session **result);
int userfs_session_descriptor(const struct userfs_session *session);	/* for poll */
int userfs_session_serve(struct userfs_session *session);		/* one request; ENODEV when the mount is gone, EINTR on a signal */
void userfs_session_close(struct userfs_session *session);		/* after every serving thread has returned */

/*
 * Each answers the call and ends it, whatever it returns: when the kernel
 * refuses the answer, the request is answered with EIO instead.
 */
int userfs_answer_error(struct userfs_call *call, int error);
int userfs_answer_done(struct userfs_call *call);			/* FETCH, MODIFY, SYNC */
int userfs_answer_attr(struct userfs_call *call, const struct userfs_attr *attr);
int userfs_answer_rename(struct userfs_call *call, const struct userfs_attr *moved, uint64_t replaced, uint32_t replaced_nlink);
/* The descriptor stays the caller's, which may close it once this returns. */
int userfs_answer_open(struct userfs_call *call, int descriptor, uint32_t flags, const struct userfs_attr *attr);
int userfs_answer_list(struct userfs_call *call, struct userfs_list *list);	/* ends the list too */

/* The bytes of a content: any length from a unit on, split by the library. */
int userfs_fill(struct userfs_session *session, uint64_t content, uint64_t offset, const void *bytes, size_t length);
/* The bytes are in the local file already. */
int userfs_present(struct userfs_session *session, uint64_t content, uint64_t offset, uint64_t length);
int userfs_space(struct userfs_session *session, const struct userfs_space *space);

/* A directory's list, a file made in directory (on UFS or tmpfs) and unlinked. */
int userfs_list_begin(const char *directory, struct userfs_list **result);
int userfs_list_add(struct userfs_list *list, uint64_t node, uint32_t type, const char *name);
void userfs_list_end(struct userfs_list *list);			/* only for a list that was not answered with */

#endif
