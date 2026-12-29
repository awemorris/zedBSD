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
 * too long, or a file whose links changed before its RELEASE.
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

void fake_run(struct userfs_session *session);		/* four threads serve the requests */
void fake_halt(struct userfs_session *session);		/* the mount is gone: the threads end */

int fake_stat(struct userfs_session *session, const char *path, struct userfs_attr *attr);	/* "" is the top; ".." walks up */
int fake_getattr(struct userfs_session *session, uint64_t node, struct userfs_attr *attr);
int fake_list(struct userfs_session *session, const char *path, struct fake_entry **entries, size_t *count);	/* the caller frees entries */
int fake_open(struct userfs_session *session, const char *path, uint32_t flags, struct fake_file **file);
int fake_read(struct fake_file *file, uint64_t offset, void *bytes, size_t length, size_t *got);
void fake_close(struct fake_file *file);

uint64_t fake_node(const struct fake_file *file);
uint64_t fake_content(const struct fake_file *file);
uint64_t fake_size(const struct fake_file *file);
int fake_descriptor(const struct fake_file *file);
int fake_present(const struct fake_file *file);		/* 1: the OPEN said every byte is there */

void fake_hold_releases(struct userfs_session *session);	/* RELEASE notices wait ... */
void fake_deliver_releases(struct userfs_session *session);	/* ... until this */

#endif
