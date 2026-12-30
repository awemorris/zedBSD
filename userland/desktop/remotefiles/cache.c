/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copies of remote files on the disk (cache.h).  Each copy is the file
 * "<number>" of 16 hexadecimal digits, and, once it has been given back, the
 * record "<number>.map" (cache-map.c).
 *
 * An index in memory holds what each record says but the bits.  A copy in use
 * is marked busy and left alone; the lock is not held while a file is read,
 * written or deleted, as the index no longer names what is being deleted.
 *
 * A copy whose file has been lent leaves the index and takes the number 0,
 * which no file of the cache has, so that giving it back touches no file.
 */

#include "userland/desktop/remotefiles/cache.h"
#include "userland/desktop/remotefiles/cache-internal.h"

#include <sys/stat.h>
#include <sys/statvfs.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The fields of a version that a record keeps and compares. */
#define CACHE_VERSION_KNOWN	(RF_INFO_MODIFIED | RF_INFO_CHANGED | RF_INFO_ID | RF_INFO_CHANGE)

/* The most copies when the options give 0. */
#define CACHE_COPIES_MOST	20000U

/* The lists of the path index. */
#define CACHE_BUCKETS		8192U

/* A copy of this size or more is made durable when it is given back. */
#define CACHE_SYNC_SIZE		(UINT64_C(16) << 20)

/* A copy nobody used for this long is deleted when the cache opens. */
#define CACHE_AGE_MOST		(30 * 24 * 60 * 60)

/* A copy made within this time of the file's change is not used again. */
#define CACHE_FRESH_S		2

/* The copies deleted before the free space is looked at again. */
#define CACHE_BATCH		16U

/* The usual bounds of what stays free, and the room that lets a copy grow even below it. */
#define CACHE_FLOOR_LEAST	(UINT64_C(2) << 30)
#define CACHE_FLOOR_MOST	(UINT64_C(20) << 30)
#define CACHE_SPARE		(UINT64_C(64) << 20)

/* The digits of a copy's number in the name of its file. */
#define CACHE_DIGITS		16U

/*
 * What the index holds of one copy.  It lives until the copy is deleted; busy
 * means somebody has taken the copy and has not given it back.
 */
struct cache_entry {
	uint64_t number;
	char *path;
	struct rf_version version;
	int64_t opened_s;
	int64_t used_s;
	int synced;
	int busy;
	struct cache_entry *path_next;	/* in its bucket, or in a list of what is being deleted */
	struct cache_entry *older;
	struct cache_entry *newer;
};

/* One mount's copies; lock guards every field below it. */
struct rf_cache {
	pthread_mutex_t lock;
	char *directory;
	char boot[33];
	size_t most;
	uint64_t floor;
	uint64_t next;			/* the number of the next copy */
	size_t count;
	struct cache_entry *buckets[CACHE_BUCKETS];
	struct cache_entry *oldest;	/* all entries in the order of their last use */
	struct cache_entry *newest;
};

/* One name found in the directory when the cache opens. */
struct cache_found {
	uint64_t number;
	int kind;			/* CACHE_FOUND_* */
};

#define CACHE_FOUND_DATA	0
#define CACHE_FOUND_MAP		1
#define CACHE_FOUND_NEW		2

static int cache_scan(struct rf_cache *cache);
static int cache_list(struct rf_cache *cache, struct cache_found **found, size_t *count);
static int cache_name_parse(const char *name, struct cache_found *found);
static int cache_load(struct rf_cache *cache, uint64_t number, int64_t now, struct cache_entry **entry);
static int cache_older(const void *a, const void *b);
static int cache_reuse(struct rf_cache *cache, uint64_t number, struct rf_copy *copy, int *descriptor);
static int cache_fresh(struct rf_cache *cache, struct rf_copy *copy, int *descriptor);
static struct cache_entry *cache_entry_make(uint64_t number, const char *path, const struct rf_version *version);
static size_t cache_bucket(const char *path);
static struct cache_entry *cache_find_idle(struct rf_cache *cache, const char *path, uint64_t but);
static struct cache_entry *cache_find_number(struct rf_cache *cache, const char *path, uint64_t number);
static uint64_t cache_number(struct rf_cache *cache);
static void cache_insert(struct rf_cache *cache, struct cache_entry *entry);
static void cache_remove(struct rf_cache *cache, struct cache_entry *entry);
static void cache_detach(struct rf_cache *cache, struct cache_entry *entry, struct cache_entry **doomed);
static void cache_order_add(struct rf_cache *cache, struct cache_entry *entry);
static void cache_order_take(struct rf_cache *cache, struct cache_entry *entry);
static struct cache_entry *cache_oldest_idle(struct rf_cache *cache);
static void cache_trim(struct rf_cache *cache, struct cache_entry **doomed);
static void cache_bury(struct rf_cache *cache, struct cache_entry *doomed);
static void cache_delete(const struct rf_cache *cache, uint64_t number);
static int64_t cache_now(void);

/*
 * Takes from what a server told of a file what tells one content from another.
 */
void
rf_version_of(
	const struct rf_info *info,
	struct rf_version *version)
{
	/* Fields the server did not tell stay 0, so that two versions compare byte for byte. */
	memset(version, 0, sizeof(*version));
	version->known = info->known & CACHE_VERSION_KNOWN;
	version->size = info->size;

	/* The times the server told. */
	if ((version->known & RF_INFO_MODIFIED) != 0)
		version->modified = info->modified;
	if ((version->known & RF_INFO_CHANGED) != 0)
		version->changed = info->changed;

	/* The server's own change count and the file's identity. */
	if ((version->known & RF_INFO_CHANGE) != 0)
		version->change = info->change;
	if ((version->known & RF_INFO_ID) != 0)
		version->id = info->id;
}

/*
 * Tells whether two versions are of one content, as far as both know.
 */
int
rf_version_same(
	const struct rf_version *a,
	const struct rf_version *b)
{
	unsigned both;

	/* A content of another size is another content. */
	if (a->size != b->size)
		return 0;

	/* Only what both sides were told can differ. */
	both = a->known & b->known;

	/* The time of the last change of the bytes. */
	if ((both & RF_INFO_MODIFIED) != 0) {
		if (a->modified.tv_sec != b->modified.tv_sec || a->modified.tv_nsec != b->modified.tv_nsec)
			return 0;
	}

	/* The time of the last change of the file. */
	if ((both & RF_INFO_CHANGED) != 0) {
		if (a->changed.tv_sec != b->changed.tv_sec || a->changed.tv_nsec != b->changed.tv_nsec)
			return 0;
	}

	/* The server's change count. */
	if ((both & RF_INFO_CHANGE) != 0 && a->change != b->change)
		return 0;

	/* A file replaced by another under the same name. */
	if ((both & RF_INFO_ID) != 0 && a->id != b->id)
		return 0;

	/* Succeeded: nothing known differs. */
	return 1;
}

/*
 * Opens a directory of copies and deletes what an earlier run left that is of
 * no use.
 */
int
rf_cache_open(
	const struct rf_cache_options *options,
	struct rf_cache **cache)
{
	struct rf_cache *made;
	struct cache_entry *doomed;
	struct stat status;
	size_t length;
	size_t index;
	int digit;
	int made_directory;
	int looked;
	int error;

	/* The boot mark is 32 hexadecimal digits, which a record holds as they are. */
	length = strlen(options->boot);
	if (length != 32U)
		return EINVAL;
	for (index = 0; index < length; index++) {
		digit = rf_cache_hex(options->boot[index]);
		if (digit < 0)
			return EINVAL;
	}

	/* The paths of the files must fit. */
	length = strlen(options->directory);
	if (length + RF_CACHE_FILE_TAIL >= RF_CACHE_FILE_MOST)
		return ENAMETOOLONG;

	/* Allocates the cache. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps the directory's name. */
	made->directory = strdup(options->directory);
	if (made->directory == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Fills the fields; numbers start at the clock so that those of an earlier run are not met again. */
	memcpy(made->boot, options->boot, sizeof(made->boot));
	made->floor = options->floor;
	made->most = options->most;
	if (made->most == 0)
		made->most = CACHE_COPIES_MOST;
	made->next = ((uint64_t)cache_now() << 20) | 1U;

	/* Makes the lock of the index. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made->directory);
		free(made);
		return error;
	}

	/* Makes the directory, which may be there from an earlier run. */
	error = 0;
	made_directory = mkdir(made->directory, 0700);
	if (made_directory != 0 && errno != EEXIST)
		error = errno;

	/* What has the name must be a directory. */
	if (error == 0) {
		looked = stat(made->directory, &status);
		if (looked != 0) {
			error = errno;
		} else if (!S_ISDIR(status.st_mode)) {
			error = ENOTDIR;
		}
	}

	/* Reads the copies that are there into the index. */
	if (error == 0)
		error = cache_scan(made);
	if (error != 0) {
		rf_cache_close(made);
		return error;
	}

	/* Deletes the copies over the limit, the least recently used first. */
	doomed = NULL;
	(void)pthread_mutex_lock(&made->lock);

	cache_trim(made, &doomed);

	(void)pthread_mutex_unlock(&made->lock);
	cache_bury(made, doomed);

	/* Succeeded: the cache is ready. */
	*cache = made;
	return 0;
}

/*
 * Forgets the index.  The files stay for the next run.
 */
void
rf_cache_close(
	struct rf_cache *cache)
{
	struct cache_entry *entry;
	struct cache_entry *newer;

	/* Frees every entry, along the order of use. */
	for (entry = cache->oldest; entry != NULL; entry = newer) {
		newer = entry->newer;
		free(entry->path);
		free(entry);
	}

	/* Frees the cache itself. */
	(void)pthread_mutex_destroy(&cache->lock);
	free(cache->directory);
	free(cache);
}

/*
 * Gives the caller the copy of a file in a version, the one on the disk when it
 * is of that version, else a new one full of holes.
 */
int
rf_cache_take(
	struct rf_cache *cache,
	const char *path,
	const struct rf_version *version,
	struct rf_copy **copy,
	int *descriptor)
{
	struct rf_copy *made;
	struct cache_entry *entry;
	struct cache_entry *doomed;
	uint64_t number;
	size_t length;
	int reusable;
	int same;
	int error;

	/* Refuses what no copy can be made of. */
	length = strlen(path);
	if (length > RF_PATH_MOST)
		return ENAMETOOLONG;
	if (version->size > RF_CACHE_SIZE_MOST)
		return EFBIG;

	/* Allocates the copy the caller gets. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps the path and the version the caller asked for. */
	made->path = strdup(path);
	if (made->path == NULL) {
		free(made);
		return ENOMEM;
	}

	/* The version is the one of this open. */
	made->version = *version;

	/* Looks for an idle copy of the path, which is used again only when it holds the same content. */
	doomed = NULL;
	number = 0;
	(void)pthread_mutex_lock(&cache->lock);

	entry = cache_find_idle(cache, path, 0);
	reusable = 0;
	if (entry != NULL) {
		same = rf_version_same(&entry->version, version);

		/* A file changed a moment before it was copied may have changed again within its time's grain. */
		if (same != 0 &&
		    (entry->version.known & version->known & RF_INFO_MODIFIED) != 0 &&
		    entry->opened_s - (int64_t)entry->version.modified.tv_sec > CACHE_FRESH_S)
			reusable = 1;
	}

	/* A copy to use again is marked in use; another one goes. */
	if (reusable != 0) {
		entry->busy = 1;
		number = entry->number;
	} else if (entry != NULL) {
		cache_detach(cache, entry, &doomed);
	}

	(void)pthread_mutex_unlock(&cache->lock);
	cache_bury(cache, doomed);

	/* Opens the copy to use again; one that turns out broken is deleted. */
	error = ENOENT;
	if (reusable != 0) {
		error = cache_reuse(cache, number, made, descriptor);
		if (error != 0) {
			doomed = NULL;
			(void)pthread_mutex_lock(&cache->lock);

			cache_detach(cache, entry, &doomed);

			(void)pthread_mutex_unlock(&cache->lock);
			cache_bury(cache, doomed);
		}
	}

	/* Makes a new copy when there was none to use. */
	if (error != 0)
		error = cache_fresh(cache, made, descriptor);
	if (error != 0) {
		free(made->path);
		free(made);
		return error;
	}

	/* A new entry may put the cache over its limit. */
	doomed = NULL;
	(void)pthread_mutex_lock(&cache->lock);

	cache_trim(cache, &doomed);

	(void)pthread_mutex_unlock(&cache->lock);
	cache_bury(cache, doomed);

	/* Succeeded: the caller holds the copy and its descriptor. */
	*copy = made;
	return 0;
}

/*
 * Takes a copy back, keeping what it holds for the next open or deleting it.
 */
void
rf_cache_give(
	struct rf_cache *cache,
	struct rf_copy *copy,
	int keep,
	int left)
{
	struct cache_entry *entry;
	struct cache_entry *other;
	struct cache_entry *doomed;
	char name[RF_CACHE_FILE_MOST];
	int64_t now;
	int synced;
	int write_map;
	int error;

	/* A copy of no file of the cache, or one whose file was lent, has nothing on the disk to keep or delete. */
	if (copy->number == 0) {
		rf_copy_free(copy);
		return;
	}

	/* Only a copy with bytes in it is worth a record; an empty file has none to keep. */
	write_map = 0;
	if (keep != 0 && copy->units.present != 0 && copy->version.size != 0)
		write_map = 1;

	/* A large copy is made durable, so that it outlives a power cut. */
	synced = 0;
	now = cache_now();
	if (write_map != 0 && copy->version.size >= CACHE_SYNC_SIZE) {
		rf_cache_file(cache->directory, copy->number, "", name);
		error = rf_cache_sync(name);
		synced = 1;
		if (error != 0)
			write_map = 0;
	}

	/* Writes the record; a copy whose record cannot be written is deleted. */
	if (write_map != 0) {
		error = rf_cache_map_write(cache->directory, cache->boot, copy, now, synced);
		if (error != 0)
			write_map = 0;
	}

	/* Without a record a copy goes now, or, while the kernel may use it, when the cache next opens. */
	if (write_map == 0) {
		if (left == 0) {
			cache_delete(cache, copy->number);
		} else {
			rf_cache_file(cache->directory, copy->number, ".map", name);
			(void)unlink(name);
		}
	}

	/* Puts the entry back as idle, or takes it out of the index, together with any older idle copy of the path. */
	doomed = NULL;
	(void)pthread_mutex_lock(&cache->lock);

	/* Finds the copy's own entry in the bucket of its path. */
	entry = cache_find_number(cache, copy->path, copy->number);

	/* A copy whose file the kernel may still use leaves the index, so that nothing in this run deletes it. */
	if (entry != NULL && write_map != 0 && left == 0) {
		entry->version = copy->version;
		entry->opened_s = copy->opened_s;
		entry->used_s = now;
		entry->synced = synced;
		entry->busy = 0;
		cache_order_take(cache, entry);
		cache_order_add(cache, entry);

		/* The copy given back last is the one of its path. */
		for (;;) {
			other = cache_find_idle(cache, copy->path, copy->number);
			if (other == NULL)
				break;
			cache_detach(cache, other, &doomed);
		}
		cache_trim(cache, &doomed);
	} else if (entry != NULL) {
		cache_remove(cache, entry);
		free(entry->path);
		free(entry);
	}

	(void)pthread_mutex_unlock(&cache->lock);
	cache_bury(cache, doomed);

	/* The caller's copy is gone. */
	rf_copy_free(copy);
}

/*
 * Makes room on the disk for bytes by deleting the copies nobody uses, the
 * least recently used first.
 */
int
rf_cache_room(
	struct rf_cache *cache,
	uint64_t bytes)
{
	struct statvfs disk;
	struct cache_entry *entry;
	struct cache_entry *doomed;
	uint64_t unit;
	uint64_t free_bytes;
	uint64_t total;
	uint64_t floor_bytes;
	unsigned index;
	int status;

	/* Deletes a batch of copies, then looks at the free space again. */
	for (;;) {
		/* A disk that cannot be asked is left to the write to find out. */
		status = statvfs(cache->directory, &disk);
		if (status != 0)
			return 0;
		unit = disk.f_frsize;
		if (unit == 0)
			unit = disk.f_bsize;
		free_bytes = (uint64_t)disk.f_bavail * unit;
		total = (uint64_t)disk.f_blocks * unit;

		/* What is to stay free: the option's, or a tenth of the disk within its bounds. */
		floor_bytes = cache->floor;
		if (floor_bytes == UINT64_MAX) {
			floor_bytes = total / 10U;
			if (floor_bytes > CACHE_FLOOR_MOST)
				floor_bytes = CACHE_FLOOR_MOST;
			if (floor_bytes < CACHE_FLOOR_LEAST)
				floor_bytes = CACHE_FLOOR_LEAST;
		}

		/* Enough is free. */
		if (free_bytes >= floor_bytes && free_bytes - floor_bytes >= bytes)
			return 0;

		/* Takes the next copies out of the index. */
		doomed = NULL;
		(void)pthread_mutex_lock(&cache->lock);

		for (index = 0; index < CACHE_BATCH; index++) {
			entry = cache_oldest_idle(cache);
			if (entry == NULL)
				break;
			cache_detach(cache, entry, &doomed);
		}

		(void)pthread_mutex_unlock(&cache->lock);

		/* Nothing is left to delete. */
		if (doomed == NULL)
			break;
		cache_bury(cache, doomed);
	}

	/* A small disk still reads: the usual floor is given up while the bytes and a spare fit. */
	if (free_bytes >= bytes && free_bytes - bytes >= CACHE_SPARE)
		return 0;

	/* Reports that the disk is full. */
	return ENOSPC;
}

/*
 * Waits until the names in the cache's directory are on the disk.
 */
int
rf_cache_flush(
	struct rf_cache *cache)
{
	int error;

	/* Flushes the directory. */
	error = rf_cache_sync(cache->directory);
	if (error != 0)
		return error;

	/* Succeeded: the names are on the disk. */
	return 0;
}

/*
 * Tells whether a name is free: 0 when nothing has it, EEXIST when something
 * does, else why that cannot be told.
 */
int
rf_cache_name_free(
	const char *name)
{
	struct stat status;
	int looked;

	/* Looks at the name itself, not at what a link leads to. */
	looked = lstat(name, &status);
	if (looked == 0)
		return EEXIST;
	if (errno != ENOENT)
		return errno;

	/* Succeeded: the name is free. */
	return 0;
}

/*
 * Moves the file of a copy in use, all of it there, out of the cache under
 * another name; the copy stays the caller's, of no file from then on.
 */
int
rf_cache_lend(
	struct rf_cache *cache,
	struct rf_copy *copy,
	const char *to)
{
	struct cache_entry *entry;
	char name[RF_CACHE_FILE_MOST];
	int renamed;
	int error;

	/* Only a copy of the cache with every unit there can stand for the file. */
	if (copy->number == 0 || copy->units.present != copy->units.count)
		return EINVAL;

	/* A name that is taken is never written over. */
	error = rf_cache_name_free(to);
	if (error != 0)
		return error;

	/* Takes the entry out of the index, so that nothing in this run deletes the file while it moves. */
	(void)pthread_mutex_lock(&cache->lock);

	entry = cache_find_number(cache, copy->path, copy->number);
	if (entry != NULL)
		cache_remove(cache, entry);

	(void)pthread_mutex_unlock(&cache->lock);

	/* A copy the index does not know is not moved. */
	if (entry == NULL)
		return ENOENT;

	/* Moves the file; a failure leaves it where it was, and the entry goes back. */
	rf_cache_file(cache->directory, copy->number, "", name);
	renamed = rename(name, to);
	if (renamed != 0) {
		error = errno;
		(void)pthread_mutex_lock(&cache->lock);

		cache_insert(cache, entry);

		(void)pthread_mutex_unlock(&cache->lock);

		return error;
	}

	/* A record of the bytes that left would describe nothing. */
	rf_cache_file(cache->directory, copy->number, ".map", name);
	(void)unlink(name);
	free(entry->path);
	free(entry);
	copy->number = 0;

	/* Succeeded: the file is under its new name. */
	return 0;
}

/*
 * Takes a whole file in as the idle copy of a path in a version.
 */
int
rf_cache_put(
	struct rf_cache *cache,
	const char *from,
	const char *path,
	const struct rf_version *version)
{
	struct cache_entry *entry;
	struct cache_entry *other;
	struct cache_entry *doomed;
	struct rf_copy whole;
	struct stat status;
	char name[RF_CACHE_FILE_MOST];
	char map[RF_CACHE_FILE_MOST];
	size_t length;
	int64_t now;
	int looked;
	int unlinked;
	int renamed;
	int synced;
	int error;

	/* Refuses what no copy can be made of. */
	length = strlen(path);
	if (length > RF_PATH_MOST)
		return ENAMETOOLONG;
	if (version->size > RF_CACHE_SIZE_MOST)
		return EFBIG;

	/* The bytes must be a plain file of the size of the version. */
	looked = lstat(from, &status);
	if (looked != 0)
		return errno;
	if (!S_ISREG(status.st_mode) || (uint64_t)status.st_size != version->size)
		return EINVAL;

	/* An empty file holds nothing worth a copy. */
	if (version->size == 0) {
		unlinked = unlink(from);
		if (unlinked != 0)
			return errno;
		return 0;
	}

	/* Every unit of the file is there. */
	memset(&whole, 0, sizeof(whole));
	error = rf_units_open(&whole.units, version->size);
	if (error != 0)
		return error;
	rf_units_add(&whole.units, 0, whole.units.count);
	now = cache_now();
	whole.path = (char *)path;
	whole.version = *version;
	whole.opened_s = now;

	/* A large copy is made durable, so that it outlives a power cut. */
	synced = 0;
	if (version->size >= CACHE_SYNC_SIZE) {
		error = rf_cache_sync(from);
		if (error != 0) {
			rf_units_close(&whole.units);
			return error;
		}
		synced = 1;
	}

	/* Finds a number whose names are free; one that an earlier run used is passed over. */
	for (;;) {
		whole.number = cache_number(cache);
		rf_cache_file(cache->directory, whole.number, "", name);
		rf_cache_file(cache->directory, whole.number, ".map", map);
		error = rf_cache_name_free(name);
		if (error == 0)
			error = rf_cache_name_free(map);
		if (error != EEXIST)
			break;
	}

	/* Makes the entry of the index. */
	entry = NULL;
	if (error == 0) {
		entry = cache_entry_make(whole.number, path, version);
		if (entry == NULL)
			error = ENOMEM;
	}

	/* The record is written first, so that the file is at from whenever this fails; a record with no bytes goes again. */
	if (error == 0) {
		error = rf_cache_map_write(cache->directory, cache->boot, &whole, now, synced);
		if (error == 0) {
			renamed = rename(from, name);
			if (renamed != 0)
				error = errno;
		}
		if (error != 0)
			(void)unlink(map);
	}
	rf_units_close(&whole.units);
	if (error != 0) {
		if (entry != NULL) {
			free(entry->path);
			free(entry);
		}
		return error;
	}

	/* The new copy is the one of its path, idle and the most recently used. */
	entry->opened_s = now;
	entry->used_s = now;
	entry->synced = synced;
	doomed = NULL;
	(void)pthread_mutex_lock(&cache->lock);

	for (;;) {
		other = cache_find_idle(cache, path, whole.number);
		if (other == NULL)
			break;
		cache_detach(cache, other, &doomed);
	}
	cache_insert(cache, entry);
	cache_trim(cache, &doomed);

	(void)pthread_mutex_unlock(&cache->lock);
	cache_bury(cache, doomed);

	/* Succeeded: the file is a copy of the cache. */
	return 0;
}

/*
 * Makes a copy of no file of the cache, with every unit there, for bytes that
 * the caller holds itself.
 */
int
rf_copy_whole(
	const char *path,
	const struct rf_version *version,
	struct rf_copy **copy)
{
	struct rf_copy *made;
	size_t length;
	int error;

	/* Refuses what no copy can be made of. */
	length = strlen(path);
	if (length > RF_PATH_MOST)
		return ENAMETOOLONG;
	if (version->size > RF_CACHE_SIZE_MOST)
		return EFBIG;

	/* Allocates the copy. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps the path. */
	made->path = strdup(path);
	if (made->path == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Every unit is there. */
	error = rf_units_open(&made->units, version->size);
	if (error != 0) {
		free(made->path);
		free(made);
		return error;
	}
	rf_units_add(&made->units, 0, made->units.count);

	/* The number 0 says that no file of the cache is its. */
	made->version = *version;
	made->opened_s = cache_now();

	/* Succeeded: the copy is the caller's. */
	*copy = made;
	return 0;
}

/*
 * Frees a copy of no file of the cache.
 */
void
rf_copy_free(
	struct rf_copy *copy)
{
	/* Releases the units, the path and the copy. */
	rf_units_close(&copy->units);
	free(copy->path);
	free(copy);
}

/* Reads the directory into the index, deleting what is of no use. */
static int
cache_scan(
	struct rf_cache *cache)
{
	struct cache_found *found;
	struct cache_entry **loaded;
	struct cache_entry *doomed;
	struct cache_entry *older;
	struct stat status;
	char name[RF_CACHE_FILE_MOST];
	size_t count;
	size_t kept;
	size_t index;
	int64_t now;
	int looked;
	int error;

	/* Collects the names first, as files are deleted below. */
	found = NULL;
	count = 0;
	error = cache_list(cache, &found, &count);
	if (error != 0)
		return error;

	/* Room for the entries the records give. */
	loaded = calloc(count + 1U, sizeof(*loaded));
	if (loaded == NULL) {
		free(found);
		return ENOMEM;
	}

	/* A record that was being written is of no use; the others are loaded or deleted. */
	kept = 0;
	now = cache_now();
	for (index = 0; index < count; index++) {
		if (found[index].kind == CACHE_FOUND_NEW) {
			rf_cache_file(cache->directory, found[index].number, ".map.new", name);
			(void)unlink(name);
		} else if (found[index].kind == CACHE_FOUND_MAP) {
			error = cache_load(cache, found[index].number, now, &loaded[kept]);
			if (error == ENOMEM)
				break;

			/* A record that is loaded counts; one of no use goes with its bytes. */
			if (error == 0) {
				kept++;
			} else {
				cache_delete(cache, found[index].number);
				error = 0;
			}
		}
	}

	/* A copy with no record was in use when the run ended, or was left to be deleted. */
	for (index = 0; error == 0 && index < count; index++) {
		if (found[index].kind != CACHE_FOUND_DATA)
			continue;
		rf_cache_file(cache->directory, found[index].number, ".map", name);
		looked = stat(name, &status);
		if (looked != 0 && errno == ENOENT)
			cache_delete(cache, found[index].number);
	}

	/* The entries enter the index oldest first, so that of two copies of one path the newer stays. */
	doomed = NULL;
	qsort(loaded, kept, sizeof(*loaded), cache_older);
	for (index = 0; index < kept; index++) {
		older = cache_find_idle(cache, loaded[index]->path, 0);
		if (older != NULL)
			cache_detach(cache, older, &doomed);
		cache_insert(cache, loaded[index]);
	}
	cache_bury(cache, doomed);

	/* Frees what the scan used; a failure leaves the entries for rf_cache_close. */
	free(loaded);
	free(found);
	if (error != 0)
		return error;

	/* Succeeded: the index holds the copies on the disk. */
	return 0;
}

/* Collects the files of the cache's own names; others are left alone. */
static int
cache_list(
	struct rf_cache *cache,
	struct cache_found **found,
	size_t *count)
{
	DIR *directory;
	struct dirent *item;
	struct cache_found *list;
	struct cache_found *grown;
	struct cache_found one;
	size_t length;
	size_t room;
	int ours;

	/* Opens the directory. */
	directory = opendir(cache->directory);
	if (directory == NULL)
		return errno;

	/* Adds each name the cache writes. */
	list = NULL;
	length = 0;
	room = 0;
	for (;;) {
		item = readdir(directory);
		if (item == NULL)
			break;
		ours = cache_name_parse(item->d_name, &one);
		if (ours == 0)
			continue;

		/* Grows the array when it is full. */
		if (length == room) {
			room = room * 2U + 64U;
			grown = realloc(list, room * sizeof(*list));
			if (grown == NULL) {
				free(list);
				(void)closedir(directory);
				return ENOMEM;
			}
			list = grown;
		}
		list[length] = one;
		length++;
	}
	(void)closedir(directory);

	/* Succeeded: the caller frees the array. */
	*found = list;
	*count = length;
	return 0;
}

/* Tells whether a name is one the cache writes, and which. */
static int
cache_name_parse(
	const char *name,
	struct cache_found *found)
{
	uint64_t number;
	unsigned index;
	int digit;
	int compared;

	/* The number is 16 hexadecimal digits, in the form the cache writes them. */
	number = 0;
	for (index = 0; index < CACHE_DIGITS; index++) {
		digit = rf_cache_hex(name[index]);
		if (digit < 0 || (name[index] >= 'A' && name[index] <= 'F'))
			return 0;
		number = (number << 4) | (uint64_t)digit;
	}
	found->number = number;

	/* The bytes of the file itself. */
	if (name[CACHE_DIGITS] == '\0') {
		found->kind = CACHE_FOUND_DATA;
		return 1;
	}

	/* The record. */
	compared = strcmp(name + CACHE_DIGITS, ".map");
	if (compared == 0) {
		found->kind = CACHE_FOUND_MAP;
		return 1;
	}

	/* A record that was being written. */
	compared = strcmp(name + CACHE_DIGITS, ".map.new");
	if (compared == 0) {
		found->kind = CACHE_FOUND_NEW;
		return 1;
	}

	/* Reports another name, which is not the cache's. */
	return 0;
}

/* Makes the entry of a record that is whole, recent enough and of this run of the machine or durable. */
static int
cache_load(
	struct rf_cache *cache,
	uint64_t number,
	int64_t now,
	struct cache_entry **entry)
{
	struct rf_cache_record *record;
	struct cache_entry *made;
	int compared;
	int error;

	/* The record is too large for the stack. */
	record = malloc(sizeof(*record));
	if (record == NULL)
		return ENOMEM;

	/* Reads and checks the record against the file of the bytes. */
	error = rf_cache_map_read(cache->directory, number, record, NULL);

	/* A copy long unused is not worth its room. */
	if (error == 0 && now - record->used_s > CACHE_AGE_MOST)
		error = ESTALE;

	/* Bytes that were not made durable may be lost by a power cut. */
	if (error == 0 && record->synced == 0) {
		compared = memcmp(record->boot, cache->boot, 32U);
		if (compared != 0)
			error = ESTALE;
	}

	/* Keeps what the record said, but the bits. */
	made = NULL;
	if (error == 0) {
		made = cache_entry_make(number, record->path, &record->version);
		if (made == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		made->opened_s = record->opened_s;
		made->used_s = record->used_s;
		made->synced = record->synced;
	}
	free(record);
	if (error != 0)
		return error;

	/* Succeeded: the entry is the caller's. */
	*entry = made;
	return 0;
}

/* Orders entries for qsort: the least recently used first. */
static int
cache_older(
	const void *a,
	const void *b)
{
	const struct cache_entry *left;
	const struct cache_entry *right;

	/* The arrays hold pointers to the entries. */
	left = *(struct cache_entry *const *)a;
	right = *(struct cache_entry *const *)b;

	/* The time of the last use decides, then the number. */
	if (left->used_s < right->used_s)
		return -1;
	if (left->used_s > right->used_s)
		return 1;
	if (left->number < right->number)
		return -1;
	if (left->number > right->number)
		return 1;

	/* Succeeded: the same copy. */
	return 0;
}

/* Fills a copy from the record on the disk and opens its bytes. */
static int
cache_reuse(
	struct rf_cache *cache,
	uint64_t number,
	struct rf_copy *copy,
	int *descriptor)
{
	struct rf_cache_record *record;
	char name[RF_CACHE_FILE_MOST];
	int compared;
	int opened;
	int error;

	/* The record is too large for the stack. */
	record = malloc(sizeof(*record));
	if (record == NULL)
		return ENOMEM;

	/* Reads the units that are there, from a record that must still be of this path. */
	error = rf_cache_map_read(cache->directory, number, record, &copy->units);
	if (error == 0) {
		compared = strcmp(record->path, copy->path);
		if (compared != 0) {
			rf_units_close(&copy->units);
			error = ESTALE;
		}
	}
	if (error != 0) {
		free(record);
		return error;
	}

	/* Keeps when the bytes began to come. */
	copy->number = number;
	copy->opened_s = record->opened_s;
	copy->synced = record->synced;
	free(record);

	/* Opens the bytes for the caller. */
	rf_cache_file(cache->directory, number, "", name);
	opened = open(name, O_RDWR | O_CLOEXEC);
	if (opened < 0) {
		error = errno;
		rf_units_close(&copy->units);
		return error;
	}

	/* Succeeded: the copy is the one on the disk. */
	*descriptor = opened;
	return 0;
}

/* Makes a copy of the copy's path and version with a new number, full of holes. */
static int
cache_fresh(
	struct rf_cache *cache,
	struct rf_copy *copy,
	int *descriptor)
{
	struct cache_entry *entry;
	char name[RF_CACHE_FILE_MOST];
	uint64_t number;
	int opened;
	int resized;
	int error;

	/* Allocates the record of what is there. */
	error = rf_units_open(&copy->units, copy->version.size);
	if (error != 0)
		return error;

	/* Makes the file under the next number; one that an earlier run used is passed over. */
	for (;;) {
		number = cache_number(cache);
		rf_cache_file(cache->directory, number, "", name);
		opened = open(name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (opened >= 0 || errno != EEXIST)
			break;
	}

	/* A file that cannot be made ends the take. */
	if (opened < 0) {
		error = errno;
		rf_units_close(&copy->units);
		return error;
	}

	/* The file has the size of the remote one before the kernel is given it. */
	entry = NULL;
	resized = ftruncate(opened, (off_t)copy->version.size);
	if (resized != 0)
		error = errno;
	if (error == 0) {
		entry = cache_entry_make(number, copy->path, &copy->version);
		if (entry == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		(void)close(opened);
		(void)unlink(name);
		rf_units_close(&copy->units);
		return error;
	}

	/* The copy is in use until it is given back. */
	copy->number = number;
	copy->opened_s = cache_now();
	copy->synced = 0;
	entry->opened_s = copy->opened_s;
	entry->used_s = copy->opened_s;
	entry->busy = 1;

	/* Puts the entry into the index. */
	(void)pthread_mutex_lock(&cache->lock);

	cache_insert(cache, entry);

	(void)pthread_mutex_unlock(&cache->lock);

	/* Succeeded: the caller holds a new copy. */
	*descriptor = opened;
	return 0;
}

/* Allocates an entry of the index, idle and in no list. */
static struct cache_entry *
cache_entry_make(
	uint64_t number,
	const char *path,
	const struct rf_version *version)
{
	struct cache_entry *entry;

	/* Allocates the entry. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return NULL;

	/* Keeps its own copy of the path. */
	entry->path = strdup(path);
	if (entry->path == NULL) {
		free(entry);
		return NULL;
	}

	/* Fills what the caller knows; the times are the caller's to set. */
	entry->number = number;
	entry->version = *version;

	/* Succeeded: the entry is the caller's. */
	return entry;
}

/* The list of the path index a path belongs to. */
static size_t
cache_bucket(
	const char *path)
{
	const unsigned char *byte;
	uint32_t hash;

	/* Mixes every byte of the path (FNV-1a). */
	hash = 2166136261U;
	for (byte = (const unsigned char *)path; *byte != 0; byte++) {
		hash ^= *byte;
		hash *= 16777619U;
	}

	/* Reports the bucket. */
	return hash % CACHE_BUCKETS;
}

/* The idle entry of a path, but not the one of number but; NULL: none.  Called with the lock held. */
static struct cache_entry *
cache_find_idle(
	struct rf_cache *cache,
	const char *path,
	uint64_t but)
{
	struct cache_entry *entry;
	int compared;

	/* Walks the bucket of the path. */
	for (entry = cache->buckets[cache_bucket(path)]; entry != NULL; entry = entry->path_next) {
		if (entry->busy != 0 || entry->number == but)
			continue;
		compared = strcmp(entry->path, path);
		if (compared == 0)
			return entry;
	}

	/* Succeeded: no idle copy of the path. */
	return NULL;
}

/* The entry of a path with a number; NULL: none.  Called with the lock held. */
static struct cache_entry *
cache_find_number(
	struct rf_cache *cache,
	const char *path,
	uint64_t number)
{
	struct cache_entry *entry;
	size_t bucket;

	/* Walks the bucket of the path. */
	bucket = cache_bucket(path);
	for (entry = cache->buckets[bucket]; entry != NULL; entry = entry->path_next) {
		if (entry->number == number)
			return entry;
	}

	/* Succeeded: no entry of the number. */
	return NULL;
}

/* The number of the next copy. */
static uint64_t
cache_number(
	struct rf_cache *cache)
{
	uint64_t number;

	/* Takes it under the lock. */
	(void)pthread_mutex_lock(&cache->lock);

	number = cache->next;
	cache->next++;

	(void)pthread_mutex_unlock(&cache->lock);

	/* Reports the number, which nobody else in this run gets. */
	return number;
}

/* Puts an entry into the index, as the most recently used.  Called with the lock held. */
static void
cache_insert(
	struct rf_cache *cache,
	struct cache_entry *entry)
{
	size_t bucket;

	/* Heads its bucket. */
	bucket = cache_bucket(entry->path);
	entry->path_next = cache->buckets[bucket];
	cache->buckets[bucket] = entry;

	/* Ends the order of use. */
	cache_order_add(cache, entry);
	cache->count++;
}

/* Takes an entry out of the index; it is the caller's afterwards.  Called with the lock held. */
static void
cache_remove(
	struct rf_cache *cache,
	struct cache_entry *entry)
{
	struct cache_entry **link;
	size_t bucket;

	/* Unlinks it from its bucket. */
	bucket = cache_bucket(entry->path);
	for (link = &cache->buckets[bucket]; *link != entry; link = &(*link)->path_next)
		continue;
	*link = entry->path_next;

	/* Unlinks it from the order of use. */
	cache_order_take(cache, entry);
	cache->count--;
}

/* Takes an entry out of the index onto a list of what is to be deleted.  Called with the lock held. */
static void
cache_detach(
	struct rf_cache *cache,
	struct cache_entry *entry,
	struct cache_entry **doomed)
{
	/* Takes it out of the index. */
	cache_remove(cache, entry);

	/* Its files are deleted once the lock is let go. */
	entry->path_next = *doomed;
	*doomed = entry;
}

/* Puts an entry at the recent end of the order of use. */
static void
cache_order_add(
	struct rf_cache *cache,
	struct cache_entry *entry)
{
	/* Follows the newest one. */
	entry->older = cache->newest;
	entry->newer = NULL;
	if (cache->newest != NULL)
		cache->newest->newer = entry;
	cache->newest = entry;

	/* The first entry is the oldest too. */
	if (cache->oldest == NULL)
		cache->oldest = entry;
}

/* Takes an entry out of the order of use. */
static void
cache_order_take(
	struct rf_cache *cache,
	struct cache_entry *entry)
{
	/* The one before it, or the old end, now leads past it. */
	if (entry->older != NULL) {
		entry->older->newer = entry->newer;
	} else {
		cache->oldest = entry->newer;
	}

	/* The one after it, or the recent end, now leads back past it. */
	if (entry->newer != NULL) {
		entry->newer->older = entry->older;
	} else {
		cache->newest = entry->older;
	}
}

/* The least recently used entry nobody has taken; NULL: none.  Called with the lock held. */
static struct cache_entry *
cache_oldest_idle(
	struct rf_cache *cache)
{
	struct cache_entry *entry;

	/* Passes over the copies in use. */
	for (entry = cache->oldest; entry != NULL; entry = entry->newer) {
		if (entry->busy == 0)
			return entry;
	}

	/* Succeeded: every copy is in use. */
	return NULL;
}

/* Takes out of the index the oldest idle entries beyond the limit.  Called with the lock held. */
static void
cache_trim(
	struct rf_cache *cache,
	struct cache_entry **doomed)
{
	struct cache_entry *entry;

	/* Stops when the limit holds or every copy left is in use. */
	while (cache->count > cache->most) {
		entry = cache_oldest_idle(cache);
		if (entry == NULL)
			break;
		cache_detach(cache, entry, doomed);
	}
}

/* Deletes the files of the entries taken out of the index, and frees them. */
static void
cache_bury(
	struct rf_cache *cache,
	struct cache_entry *doomed)
{
	struct cache_entry *next;

	/* Each entry is named by nobody else. */
	while (doomed != NULL) {
		next = doomed->path_next;
		cache_delete(cache, doomed->number);
		free(doomed->path);
		free(doomed);
		doomed = next;
	}
}

/* Deletes a copy's bytes and record. */
static void
cache_delete(
	const struct rf_cache *cache,
	uint64_t number)
{
	char name[RF_CACHE_FILE_MOST];

	/* The record first, so that a half deleted copy has none. */
	rf_cache_file(cache->directory, number, ".map", name);
	(void)unlink(name);
	rf_cache_file(cache->directory, number, "", name);
	(void)unlink(name);
}

/* The seconds of the wall clock, which the records hold across restarts. */
static int64_t
cache_now(void)
{
	struct timespec now;

	/* Reads the wall clock. */
	(void)clock_gettime(CLOCK_REALTIME, &now);

	/* Reports the whole seconds. */
	return (int64_t)now.tv_sec;
}
