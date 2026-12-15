/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The directory index of one tmpfs directory.
 *
 * Finding a name in a long list and finding the entry after a cookie in
 * it both cost a walk of the whole directory, which made creating,
 * listing and removing a large directory quadratic (BUG-745).  Here the
 * entries are also chained in a hash table of their names, grown as the
 * directory grows, and the directory remembers the entry that follows the
 * one it returned last, so reading it from start to end costs one step
 * for each entry.
 *
 * The table is a physical run that the caller takes and gives back
 * outside its lock, because taking a run may reclaim memory.  A directory
 * whose table could not be had stays correct and only finds names by a
 * walk of its list.
 */

#include "tmpfs-dir.h"
#include "kern/page.h"
#include "kern/pmem.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/* A directory with fewer entries than this finds a name by walking its list. */
#define TMPFS_DIR_TABLE_MINIMUM 64U

/* The largest table, in bytes; a directory beyond it chains longer. */
#define TMPFS_DIR_TABLE_MAXIMUM ((size_t)1024U * 1024U)

/* The offset basis and the prime of the 32-bit FNV-1a hash. */
#define TMPFS_DIR_FNV_BASIS 2166136261U
#define TMPFS_DIR_FNV_PRIME 16777619U

static int tmpfs_dir_entry_matches(const struct tmpfs_dirent *entry, uint32_t hash, const char *name, size_t length);
static size_t tmpfs_dir_bucket_limit(void);

/*
 * Computes the hash of a name: the 32-bit FNV-1a of its bytes.
 */
uint32_t
tmpfs_dir_hash(
	const char *name,
	size_t length)
{
	uint32_t hash;
	size_t index;

	hash = TMPFS_DIR_FNV_BASIS;

	/* Folds each byte into the hash. */
	for (index = 0; index < length; index++) {
		hash ^= (uint32_t)(unsigned char)name[index];
		hash *= TMPFS_DIR_FNV_PRIME;
	}

	/* Reports the hash. */
	return hash;
}

/*
 * Finds the entry with a name, or NULL when the directory has none.
 *
 * Through the table the cost is the length of one chain; without a table
 * (a small directory, or one whose table could not be had) it is a walk of
 * the list.
 */
struct tmpfs_dirent *
tmpfs_dir_find(
	const struct tmpfs_dir *dir,
	const char *name,
	size_t length)
{
	struct tmpfs_dirent *entry;
	uint32_t hash;

	hash = tmpfs_dir_hash(name, length);

	/* With a table, only the chain of the name's bucket can hold it. */
	if (dir->bucket_count != 0) {
		entry = dir->buckets[hash & (dir->bucket_count - 1U)];
		while (entry != NULL) {
			if (tmpfs_dir_entry_matches(entry, hash, name, length))
				return entry;
			entry = entry->hash_next;
		}

		/* The chain has no such name. */
		return NULL;
	}

	/* Without a table, walks the list. */
	entry = dir->head;
	while (entry != NULL) {
		if (tmpfs_dir_entry_matches(entry, hash, name, length))
			return entry;
		entry = entry->next;
	}

	/* The list has no such name. */
	return NULL;
}

/*
 * Adds an entry at the end of the directory.
 *
 * The caller has set the entry's name, length and cookie, and the cookie
 * is greater than that of every entry already in the directory.
 */
void
tmpfs_dir_append(
	struct tmpfs_dir *dir,
	struct tmpfs_dirent *entry)
{
	size_t bucket;

	entry->hash = tmpfs_dir_hash(entry->name, entry->length);

	/* Links the entry after the tail of the list. */
	entry->next = NULL;
	entry->prev = dir->tail;
	if (dir->tail != NULL)
		dir->tail->next = entry;
	else
		dir->head = entry;
	dir->tail = entry;

	/* Chains the entry in its bucket when the directory has a table. */
	entry->hash_next = NULL;
	if (dir->bucket_count != 0) {
		bucket = entry->hash & (dir->bucket_count - 1U);
		entry->hash_next = dir->buckets[bucket];
		dir->buckets[bucket] = entry;
	}

	dir->count++;

	/* A reader that had reached the end finds the new entry next. */
	if (dir->hint_valid && dir->hint_next == NULL && entry->cookie > dir->hint_cookie)
		dir->hint_next = entry;
}

/*
 * Takes an entry out of the directory.
 *
 * The entry is not freed; its pointers are cleared.  The entry may be any
 * one of the directory's.
 */
void
tmpfs_dir_remove(
	struct tmpfs_dir *dir,
	struct tmpfs_dirent *entry)
{
	struct tmpfs_dirent **link;

	/* A reader waiting for this entry moves on to the one after it. */
	if (dir->hint_valid && dir->hint_next == entry)
		dir->hint_next = entry->next;

	/* Unlinks the entry from the list. */
	if (entry->prev != NULL)
		entry->prev->next = entry->next;
	else
		dir->head = entry->next;
	if (entry->next != NULL)
		entry->next->prev = entry->prev;
	else
		dir->tail = entry->prev;

	/* Unlinks the entry from its chain when the directory has a table. */
	if (dir->bucket_count != 0) {
		link = &dir->buckets[entry->hash & (dir->bucket_count - 1U)];
		while (*link != NULL && *link != entry)
			link = &(*link)->hash_next;
		if (*link != NULL)
			*link = entry->hash_next;
	}

	dir->count--;

	/* Leaves nothing in the entry that points into the directory. */
	entry->next = NULL;
	entry->prev = NULL;
	entry->hash_next = NULL;
}

/*
 * Finds the first entry whose cookie is greater than a cookie, or NULL.
 *
 * A reader that continues from the cookie of the entry it returned last
 * is answered from the remembered position; any other cookie is found by
 * a walk from the head.  Either way the answer becomes the remembered
 * position.
 */
struct tmpfs_dirent *
tmpfs_dir_next(
	struct tmpfs_dir *dir,
	uint64_t cookie)
{
	struct tmpfs_dirent *entry;

	/* Uses the remembered position when it was left at this cookie. */
	if (dir->hint_valid && dir->hint_cookie == cookie) {
		entry = dir->hint_next;
	} else {
		entry = dir->head;
		while (entry != NULL && entry->cookie <= cookie)
			entry = entry->next;
	}

	/* Remembers what follows the entry that is returned. */
	dir->hint_valid = 1;
	if (entry != NULL) {
		dir->hint_cookie = entry->cookie;
		dir->hint_next = entry->next;
	} else {
		dir->hint_cookie = cookie;
		dir->hint_next = NULL;
	}

	/* Reports the entry. */
	return entry;
}

/*
 * Reports how many buckets the table should have now, or 0 when it should
 * stay as it is.
 *
 * A directory gets its first table (one page) at 64 entries and doubles it
 * whenever it holds more than two entries per bucket, up to the largest
 * table.  After a failed attempt it asks again only when the directory has
 * grown a quarter.
 */
size_t
tmpfs_dir_wanted_buckets(
	const struct tmpfs_dir *dir)
{
	/* Waits out a failed attempt. */
	if (dir->count < dir->grow_retry)
		return 0;

	/* A directory without a table gets the first one when it is no longer small. */
	if (dir->bucket_count == 0) {
		if (dir->count >= TMPFS_DIR_TABLE_MINIMUM)
			return KERN_PAGE_SIZE / sizeof(struct tmpfs_dirent *);
		return 0;
	}

	/* The largest table is not grown. */
	if (dir->bucket_count >= tmpfs_dir_bucket_limit())
		return 0;

	/* Doubles a table that holds more than two entries per bucket. */
	if (dir->count > 2U * dir->bucket_count)
		return 2U * dir->bucket_count;

	/* The table is large enough. */
	return 0;
}

/*
 * Takes a zeroed physical run for a table of a number of buckets.
 *
 * Reports 0, or the error of the allocator, in which case the run is
 * empty.  The caller holds no lock.
 */
int
tmpfs_dir_table_alloc(
	size_t buckets,
	struct kern_pmem *run)
{
	size_t size;
	void *memory;
	int error;

	run->paddr = 0;
	run->size = 0;

	/* Sizes the table, refusing one beyond the largest. */
	size = buckets * sizeof(struct tmpfs_dirent *);
	if (buckets == 0 || size > TMPFS_DIR_TABLE_MAXIMUM)
		return EINVAL;

	/* Takes the run. */
	error = kern_pmem_alloc(size, KERN_PAGE_SIZE, run);
	if (error != 0) {
		run->paddr = 0;
		run->size = 0;
		return error;
	}

	/* An empty table has no chain. */
	memory = kern_pmem_to_kernel(run->paddr);
	kern_memset(memory, 0, size);

	/* Reports the table. */
	return 0;
}

/*
 * Puts a table in place, if the directory still wants it.
 *
 * run is what tmpfs_dir_table_alloc() took for buckets; an empty run with
 * a number of buckets stands for an allocation that failed.  The table is
 * used when the directory still wants a table at least that large and has
 * a smaller one; every entry is chained into it.  What the directory no
 * longer needs (its old table, or the run if it was not used) is left in
 * old for the caller to give back outside the lock.
 */
void
tmpfs_dir_table_install(
	struct tmpfs_dir *dir,
	const struct kern_pmem *run,
	size_t buckets,
	struct kern_pmem *old)
{
	struct tmpfs_dirent *entry;
	size_t bucket;

	old->paddr = 0;
	old->size = 0;

	/* Remembers a failure so that it is not repeated for every entry. */
	if (run->size == 0) {
		if (buckets != 0)
			dir->grow_retry = dir->count + (dir->count >> 2) + 1U;
		return;
	}

	/* Gives the run back when the directory no longer wants a larger table. */
	if (tmpfs_dir_wanted_buckets(dir) == 0 || buckets <= dir->bucket_count) {
		*old = *run;
		return;
	}

	/* The table of the directory is the one it was given. */
	*old = dir->run;
	dir->run = *run;
	dir->buckets = kern_pmem_to_kernel(run->paddr);
	dir->bucket_count = buckets;
	dir->grow_retry = 0;

	/* Chains every entry in the new table. */
	entry = dir->head;
	while (entry != NULL) {
		bucket = entry->hash & (dir->bucket_count - 1U);
		entry->hash_next = dir->buckets[bucket];
		dir->buckets[bucket] = entry;
		entry = entry->next;
	}
}

/*
 * Takes the table away from a directory, leaving the run for the caller to
 * give back outside the lock.  The entries stay in the list.
 */
void
tmpfs_dir_table_take(
	struct tmpfs_dir *dir,
	struct kern_pmem *old)
{
	struct tmpfs_dirent *entry;

	*old = dir->run;
	dir->run.paddr = 0;
	dir->run.size = 0;
	dir->buckets = NULL;
	dir->bucket_count = 0;
	dir->grow_retry = 0;

	/* No entry is chained any more. */
	entry = dir->head;
	while (entry != NULL) {
		entry->hash_next = NULL;
		entry = entry->next;
	}
}

/*
 * Gives a run back to the allocator; an empty run is nothing to give back.
 */
void
tmpfs_dir_table_release(
	struct kern_pmem *run)
{
	if (run->size == 0)
		return;
	(void)kern_pmem_free(run);
	run->paddr = 0;
	run->size = 0;
}

/*
 * Empties a directory for good and reports its entries.
 *
 * The entries come back as the list they were in, linked by next, for the
 * caller to free; the table's run is left in old.
 */
struct tmpfs_dirent *
tmpfs_dir_retire(
	struct tmpfs_dir *dir,
	struct kern_pmem *old)
{
	struct tmpfs_dirent *head;

	head = dir->head;
	*old = dir->run;
	kern_memset(dir, 0, sizeof(*dir));

	/* Reports the entries. */
	return head;
}

/* Tests whether an entry has a name, comparing the hash first. */
static int
tmpfs_dir_entry_matches(
	const struct tmpfs_dirent *entry,
	uint32_t hash,
	const char *name,
	size_t length)
{
	if (entry->hash != hash)
		return 0;
	if (entry->length != length)
		return 0;
	if (kern_memcmp(entry->name, name, length) != 0)
		return 0;
	return 1;
}

/* Reports the most buckets a table may have. */
static size_t
tmpfs_dir_bucket_limit(
	void)
{
	return TMPFS_DIR_TABLE_MAXIMUM / sizeof(struct tmpfs_dirent *);
}
