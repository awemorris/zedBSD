/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The directory index of one tmpfs directory.
 *
 * A directory keeps its entries in one list ordered by cookie, so that a
 * reader can continue from the cookie it last saw, and in a hash table
 * keyed by name once the directory is large, so that finding a name does
 * not walk the list.  A small remembered position makes the common reading
 * pattern, one entry after the other, cost one step each.  Nothing here
 * takes a lock: the owner (tmpfs.c, under the mount's namespace lock)
 * serializes every call.
 */

#ifndef KERN_TMPFS_DIR_H
#define KERN_TMPFS_DIR_H

#include "kern/pmem.h"
#include <stddef.h>
#include <stdint.h>

struct inode;

/* The bytes a directory entry reserves for its name and the terminator. */
#define TMPFS_DIR_NAME_SIZE 256U

/*
 * One name in a directory.
 *
 * An entry stands for one link from a name to an inode.  It lives from the
 * moment it is appended to a directory until it is removed, and the owner
 * gives it back to its slab after the removal.  next and prev link the
 * entries of its directory in cookie order; hash_next links the entries
 * that share a bucket of the directory's table.  The cookie and the name
 * are set by the owner before the entry is appended; the hash is set by
 * the append.
 */
struct tmpfs_dirent {
	struct tmpfs_dirent *next;
	struct tmpfs_dirent *prev;
	struct tmpfs_dirent *hash_next;
	struct inode *inode;
	uint64_t cookie;
	uint32_t hash;
	uint32_t length;
	char name[TMPFS_DIR_NAME_SIZE];
};

/*
 * The entries of one directory.
 *
 * The zeroed value is an empty directory.  The list runs from head to tail
 * in ascending cookie order; an entry is always added at the tail.  When
 * bucket_count is not zero (a power of two) buckets points to that many
 * chains held in the physical run, and every entry is in exactly one
 * chain.  While hint_valid is set, hint_next is the first entry whose
 * cookie is greater than hint_cookie, or NULL when there is none: it is
 * what a reader that returned hint_cookie last will ask for next.
 * grow_retry is the entry count below which a failed attempt to grow the
 * table is not repeated.
 */
struct tmpfs_dir {
	struct tmpfs_dirent *head;
	struct tmpfs_dirent *tail;
	size_t count;
	struct tmpfs_dirent **buckets;
	struct kern_pmem run;
	size_t bucket_count;
	size_t grow_retry;
	int hint_valid;
	uint64_t hint_cookie;
	struct tmpfs_dirent *hint_next;
};

uint32_t
tmpfs_dir_hash(
	const char *name,
	size_t length);

struct tmpfs_dirent *
tmpfs_dir_find(
	const struct tmpfs_dir *dir,
	const char *name,
	size_t length);

void
tmpfs_dir_append(
	struct tmpfs_dir *dir,
	struct tmpfs_dirent *entry);

void
tmpfs_dir_remove(
	struct tmpfs_dir *dir,
	struct tmpfs_dirent *entry);

struct tmpfs_dirent *
tmpfs_dir_next(
	struct tmpfs_dir *dir,
	uint64_t cookie);

size_t
tmpfs_dir_wanted_buckets(
	const struct tmpfs_dir *dir);

int
tmpfs_dir_table_alloc(
	size_t buckets,
	struct kern_pmem *run);

void
tmpfs_dir_table_install(
	struct tmpfs_dir *dir,
	const struct kern_pmem *run,
	size_t buckets,
	struct kern_pmem *old);

void
tmpfs_dir_table_take(
	struct tmpfs_dir *dir,
	struct kern_pmem *old);

void
tmpfs_dir_table_release(
	struct kern_pmem *run);

struct tmpfs_dirent *
tmpfs_dir_retire(
	struct tmpfs_dir *dir,
	struct kern_pmem *old);

#endif
