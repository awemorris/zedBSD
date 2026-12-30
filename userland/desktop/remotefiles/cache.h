/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The local copies of the remote files one mount reads
 * (docs/architecture/remote-files.md, "The copies on the disk").  A copy is a
 * file of the size of the remote one, with holes where nothing has come yet,
 * and a record of the units that are there.  A copy with every unit may be lent
 * to what keeps an unsent change (edit.h), and a whole file may be put back as
 * a copy.  It knows nothing of the mount or
 * the network.  Every function takes the cache's own lock and may be called
 * from any thread; they wait for the disk, so the threads that receive the
 * requests of the kernel do not call them.
 */

#ifndef REMOTEFILES_CACHE_H
#define REMOTEFILES_CACHE_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/units.h"

/* What tells one content of a remote file from the next. */
struct rf_version {
	unsigned known;			/* RF_INFO_* of what follows */
	uint64_t size;
	struct timespec modified;
	struct timespec changed;
	uint64_t change;
	uint64_t id;
};
void rf_version_of(const struct rf_info *info, struct rf_version *version);
int rf_version_same(const struct rf_version *a, const struct rf_version *b);	/* by the size and what both know */

/* The local copy of one remote file while somebody uses it. */
struct rf_copy {
	uint64_t number;
	char *path;			/* of the remote file */
	struct rf_version version;
	struct rf_units units;
	int64_t opened_s;		/* CLOCK_REALTIME when its bytes began to come */
	int synced;
};

struct rf_cache_options {
	const char *directory;		/* made when missing, 0700 */
	const char *boot;		/* 32 digits that differ at each start of the machine */
	size_t most;			/* copies; 20000 */
	uint64_t floor;			/* what stays free on the disk; UINT64_MAX: the usual rule */
};
struct rf_cache;

/* After the mount stands: what an earlier run left behind may be deleted. */
int rf_cache_open(const struct rf_cache_options *options, struct rf_cache **cache);
void rf_cache_close(struct rf_cache *cache);

/* The copy of path in version: the one that is there, or a new one full of holes.  *descriptor: O_RDWR, the caller's. */
int rf_cache_take(struct rf_cache *cache, const char *path, const struct rf_version *version, struct rf_copy **copy, int *descriptor);
/* Nobody uses it any more.  keep 0: deleted.  left 1: the kernel may still use the file (the mount stands without us), so nothing is deleted now. */
void rf_cache_give(struct rf_cache *cache, struct rf_copy *copy, int keep, int left);
int rf_cache_room(struct rf_cache *cache, uint64_t bytes);	/* makes room; 0 or ENOSPC */

/* A copy in use, all of it there, leaves the cache: its file gets the name to (on the same file system) and its record goes.  The struct stays the caller's, freed with rf_copy_free. */
int rf_cache_lend(struct rf_cache *cache, struct rf_copy *copy, const char *to);
/* The whole file from becomes the idle copy of path in version.  On an errno it is still at from. */
int rf_cache_put(struct rf_cache *cache, const char *from, const char *path, const struct rf_version *version);
int rf_copy_whole(const char *path, const struct rf_version *version, struct rf_copy **copy);	/* one of no file of the cache, with every unit there; number 0 */
void rf_copy_free(struct rf_copy *copy);

#endif
