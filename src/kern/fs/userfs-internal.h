/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Internal declarations shared across the kernel userfs implementation.
 */

#ifndef KERN_FS_USERFS_INTERNAL_H
#define KERN_FS_USERFS_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "kern/atomic.h"
#include "kern/lock.h"
#include "kern/waitq.h"
#include "kern/fs/userfs-queue.h"

struct file;
struct file_ops;
struct filesystem_type;
struct inode;
struct inode_ops;
struct mount;
struct process;
struct userfs_content;
struct userfs_connection;
struct userfs_pending;

/* Lifecycle state of one userfs mount connection. */
enum userfs_connection_state {
	USERFS_CONNECTION_LIVE,
	USERFS_CONNECTION_UNMOUNTED,	/* normal unmount done; queued RELEASE notices stay for RECEIVE */
	USERFS_CONNECTION_GONE		/* channel closed or forced unmount; all requests and notices drained */
};

/*
 * One mount and the daemon that answers for it.
 *
 * The mount and the active channel each hold a reference on the connection.
 */
struct userfs_connection {
	refcount_t refs;
	struct spinlock lock;		/* rank USERFS_STATE; everything below but what says otherwise */
	enum userfs_connection_state state;
	uint64_t channel_generation;	/* starts at 1; incremented on gone and on takeover */
	struct userfs_queue queue;
	struct wait_queue arrival;	/* RECEIVE sleeps here */
	struct wait_queue room;		/* who found 256 requests outstanding */
	struct process *daemon;		/* only compared, never followed */
	uint64_t daemon_generation;
	uint64_t change_sequence;
	uint64_t next_content;
	struct userfs_content *live;	/* the contents a FILL may find; the lock also guards their refs */
	unsigned contents;		/* the live ones and those whose RELEASE is not taken yet */
	struct userfs_space space;
	uid_t owner_uid;		/* fixed when it is made, with the one below */
	gid_t owner_gid;
	unsigned flags;
	char label[32];			/* mount source name shown by mount(8); guarded by userfs_mounts_lock */
	struct userfs_connection *list_next;	/* active mount list; guarded by userfs_list_lock */
	unsigned listed;		/* nonzero while linked on userfs_list_lock list */
	struct mutex node_lock;		/* rank USERFS_NODE: finding and making an inode is one step */
};

/* Decoded reply payload returned to a caller of userfs_call(). */
struct userfs_result {
	struct userfs_attr attr;	/* not judged yet */
	uint64_t replaced;
	uint32_t replaced_nlink;
	uint32_t flags;
	struct file *file;		/* the answer's descriptor, a reference of the caller's; NULL for none */
	uint64_t sequence;		/* change_sequence when the request was sent */
};

/* Predicate called with condition_lock held to test whether a wait has finished. */
typedef int (*userfs_wait_done_fn)(void *context, int *error);

/* Arguments describing a single bounded killable sleep in userfs_wait(). */
struct userfs_waiting {
	struct spinlock *condition_lock;
	struct wait_queue *waitq;
	userfs_wait_done_fn done;
	void *context;
	uint64_t timeout_ms;
};

/*
 * Queued notice record embedding struct userfs_event as its first member.
 *
 * Callers embed or allocate this structure so userfs_post() neither allocates
 * nor fails.  finish is invoked outside conn->lock once the notice completes
 * delivery or is drained on connection teardown.
 */
struct userfs_notice {
	struct userfs_event event;
	struct userfs_request message;
	void (*finish)(struct userfs_connection *, struct userfs_notice *);
};

/*
 * Queued request header embedding struct userfs_event as its first member.
 *
 * The requester retains ownership while waiting; once abandoned in COPYING or
 * DELIVERED, the queue owns the header until REPLY or drain retires it.
 */
struct userfs_pending {
	struct userfs_event event;
	uint32_t kind;
	uint32_t body_size;
	void *body;
	struct wait_queue waitq;
	struct userfs_result result;
	void (*late_open)(struct userfs_connection *, struct userfs_pending *, int, struct file *);
	struct userfs_notice *late_release;
	void *late_context;
	unsigned late_has_content;
	uint64_t timeout_ms;
};

/*
 * What the kernel knows of one node, the i_data of its inode.  It lives as
 * long as the inode does; the root has none.
 */
struct userfs_node {
	struct spinlock lock;		/* rank USERFS_STATE: the four below */
	struct userfs_attr attr;	/* the last ones taken over */
	uint64_t attr_time;		/* when, in milliseconds */
	uint64_t attr_sequence;		/* the change_sequence they are good for */
	unsigned attr_fresh;		/* nonzero when they may answer for a later call */
	struct mutex content_lock;	/* rank USERFS_NODE: the one below */
	struct userfs_content *content;	/* the local file in use; NULL when none is */
};

extern const struct filesystem_type userfs_fs_type;
extern const struct inode_ops userfs_node_ops;
extern const struct file_ops userfs_dir_file_ops;
extern const struct file_ops userfs_reg_file_ops;

int userfs_init(void);
int userfs_mount_init(void);
int userfs_mount_request(struct file *file, uintptr_t argument);
int userfs_ioctl_space(struct file *file, uintptr_t argument);
void userfs_mount_channel_close(struct userfs_connection *connection, uint64_t generation);
int userfs_channel_begin_mount(struct file *file);
void userfs_channel_finish_mount(struct file *file, struct userfs_connection *connection, uint64_t generation);
int userfs_channel_snapshot(struct file *file, struct userfs_connection **conn_out, uint64_t *generation_out);
int userfs_connection_gone_generation(struct userfs_connection *connection, uint64_t generation);
int userfs_connection_create(uid_t owner_uid, gid_t owner_gid, unsigned flags, struct userfs_connection **result);
void userfs_connection_ref(struct userfs_connection *connection);
void userfs_connection_release(struct userfs_connection *connection);
int userfs_call(struct userfs_connection *connection, const struct userfs_request *request, const char *name, const char *name2, struct userfs_result *result);
int userfs_wait(struct userfs_waiting *waiting);
void userfs_post(struct userfs_connection *connection, struct userfs_event *event);
void userfs_connection_unmount(struct userfs_connection *connection);
void userfs_connection_gone(struct userfs_connection *connection);
int userfs_node_get(struct mount *mountp, const struct userfs_attr *attr, uint64_t sequence, struct inode **result);
void userfs_node_take(struct inode *inode, const struct userfs_attr *attr, uint64_t sequence);

#ifdef USERFS_HOST_TEST
int userfs_channel_attach_test(struct file *file, struct userfs_connection *connection);
void userfs_connection_set_daemon_test(struct userfs_connection *connection, struct process *daemon, uint64_t generation);
int userfs_connection_takeover_test(struct file *new_file, struct userfs_connection *connection, struct process *daemon, uint64_t generation);
int userfs_channel_open_test(struct file *file);
int userfs_channel_close_test(struct file *file);
int userfs_channel_ioctl_test(struct file *file, unsigned long request, uintptr_t argument);
int userfs_channel_poll_test(struct file *file, short requested, short *returned);
const void *userfs_channel_async_key_test(struct file *file);
#endif

#endif
