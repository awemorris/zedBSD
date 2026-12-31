/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A kernel that is not there: libuserfs's functions (userfs.h) implemented in
 * the test itself, with calls a test makes as a program would, by path.
 *
 * Whenever the daemon breaks a promise it has made to the kernel, the fake
 * says so and ends the test: a descriptor whose size is not the attributes',
 * bytes of a handed-over file changed other than by userfs_fill, one file for
 * two live contents, an errno a daemon may not answer, an answer that takes
 * too long, or a file that gained a name before its RELEASE (losing its last
 * one is the daemon's to do).
 *
 * A program's writes stay with the kernel (in memory) until it writes them
 * back: at a flush, a sync or the last close.
 *
 * A daemon under test may serve itself: it finds the descriptor readable when
 * a request waits, and once it made it non-blocking userfs_session_serve
 * reports EAGAIN instead of waiting.  fake_run is then not called.
 */

#ifndef TESTS_CLOUD_KERNEL_FAKE_H
#define TESTS_CLOUD_KERNEL_FAKE_H

#include <stddef.h>
#include <stdint.h>

#include "userland/base/libuserfs/userfs.h"

struct fake_file;		/* one open of a file by a program */

/* One name of a directory's list. */
struct fake_entry {
	uint64_t node;
	uint32_t type;
	char name[256];
};

void fake_busy_opens(unsigned count);			/* the next count userfs_session_open report EBUSY */
int fake_session_wait(const char *directory, struct userfs_session **session);	/* the session mounted on directory, waited for */
void fake_space(struct userfs_session *session, struct userfs_space *space);	/* what userfs_space said last */

void fake_run(struct userfs_session *session);		/* four threads serve the requests */
void fake_halt(struct userfs_session *session);		/* the mount is gone: the threads end */

int fake_stat(struct userfs_session *session, const char *path, struct userfs_attr *attr);	/* "" is the top; ".." walks up */
int fake_getattr(struct userfs_session *session, uint64_t node, struct userfs_attr *attr);
int fake_list(struct userfs_session *session, const char *path, struct fake_entry **entries, size_t *count);	/* the caller frees entries */
int fake_open(struct userfs_session *session, const char *path, uint32_t flags, struct fake_file **file);
int fake_read(struct fake_file *file, uint64_t offset, void *bytes, size_t length, size_t *got);
int fake_write(struct fake_file *file, uint64_t offset, const void *bytes, size_t length);	/* every unit brought and MODIFY first */
int fake_truncate(struct fake_file *file, uint64_t size);
void fake_flush(struct fake_file *file);		/* written back, as the kernel does in its own time */
int fake_sync(struct fake_file *file);			/* written back, then SYNC */
void fake_close(struct fake_file *file);

int fake_create(struct userfs_session *session, const char *path, struct fake_file **file);	/* CREATE, then OPEN */
int fake_mkdir(struct userfs_session *session, const char *path);
int fake_unlink(struct userfs_session *session, const char *path);
int fake_rmdir(struct userfs_session *session, const char *path);
int fake_rename(struct userfs_session *session, const char *from, const char *to, uint32_t flags, uint64_t *replaced);
int fake_set_time(struct userfs_session *session, const char *path, int64_t modified);	/* SETATTR of the mtime */

void fake_kill(struct userfs_session *session);		/* the daemon is gone: no more requests; the programs keep their files */

uint64_t fake_node(const struct fake_file *file);
uint64_t fake_content(const struct fake_file *file);
uint64_t fake_size(const struct fake_file *file);
int fake_descriptor(const struct fake_file *file);
int fake_present(const struct fake_file *file);		/* 1: the OPEN said every byte is there */

uint32_t fake_mount_flags(struct userfs_session *session);	/* the flags of its MOUNT */
void fake_unused_next(struct userfs_session *session);	/* the next truncating open returns EINTR and releases its content unused */
void fake_hold_releases(struct userfs_session *session);	/* RELEASE notices wait ... */
void fake_deliver_releases(struct userfs_session *session);	/* ... until this */

#endif
