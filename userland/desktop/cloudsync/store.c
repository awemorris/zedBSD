/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Per-account durable local file store for cached remote copies and in-flight
 * local edits (store.h).
 *
 * File numbers are monotonic 64-bit identifiers ((start << 32) | seq) that are
 * never reused across openings so stale records in a damaged database cannot
 * alias newer file bodies.  Before cl_store_recover runs, no file in cache/ or
 * edit/ is deleted except by explicit cl_store_drop or cl_store_let_go.
 */

#include "userland/desktop/cloudsync/store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/tls.h"

#define STORE_DAMAGED_BATCH_MAX		1000U
#define STORE_FILE_BUCKETS_INIT		256U
#define STORE_OBJ_BUCKETS_INIT		256U
#define STORE_RESCUE_CHUNK		65536U
#define STORE_GIB			(1024ULL * 1024ULL * 1024ULL)
#define STORE_ROOM_MIN			(2ULL * STORE_GIB)
#define STORE_ROOM_MAX			(20ULL * STORE_GIB)

#ifdef CL_STORE_TEST_HOOKS
extern void cl_store_test_stop_hook(const char *tag);
extern int cl_store_test_fsync(int fd);
extern int cl_store_test_link(const char *oldpath, const char *newpath);
extern int cl_store_test_rename(const char *oldpath, const char *newpath);
extern int cl_store_test_unlink(const char *path);
extern int cl_store_test_statvfs(const char *path, struct statvfs *buf);
extern ssize_t cl_store_test_write(int fd, const void *buf, size_t count);
#define CL_STOP(tag) cl_store_test_stop_hook(tag)
#else
#define CL_STOP(tag) ((void)0)
#endif

/*
 * Per-file-number state tracked in memory for open holds, deferred deletion,
 * modify move completion, and reverse k/c and k/w ownership lookups.
 */
struct store_file_entry {
	uint64_t file;
	unsigned hold_count;
	int displaced;
	int move_done;
	char *kc_object;
	char *kw_object;
	struct store_file_entry *next;
};

/*
 * Hash bucket entry mapping an object identifier to a backing file number.
 */
struct store_obj_entry {
	char *object;
	uint64_t file;
	struct store_obj_entry *next;
};

/*
 * Per-account store state protected by lock (lock order: account -> store ->
 * queue -> db).
 */
struct cl_store {
	pthread_mutex_t lock;
	int lock_ready;
	struct cl_store_options options;
	char *directory;
	char *dir_cache;
	char *dir_edit;
	char *dir_payload;
	char *rescue;
	uint32_t start;
	uint32_t next_seq;
	int recovered;

	struct store_file_entry **file_buckets;
	size_t file_bucket_count;
	size_t file_entry_count;

	struct store_obj_entry **kw_buckets;
	size_t kw_bucket_count;
	size_t kw_entry_count;

	struct store_obj_entry **kc_buckets;
	size_t kc_bucket_count;
	size_t kc_entry_count;

	uint64_t *unfinished;
	size_t unfinished_count;
	size_t unfinished_cap;

	uint64_t *strays;
	size_t strays_count;
	size_t strays_cap;
};

static int store_sys_fsync(int fd);
static int store_sys_rename(const char *oldpath, const char *newpath);
static int store_sys_unlink(const char *path);
static int store_ensure_dir(const char *path);
static int store_join_path(char *dst, size_t room, const char *dir, const char *name);
static int store_format_kc_key(const char *object, char *key, size_t room);
static void store_format_kw_key(uint64_t file, char *key, size_t room);
static void store_format_file_name(uint64_t file, char name[17]);
static int store_parse_hex16(const char *name, uint64_t *file_out);
static int store_parse_dec_u64(const char *text, size_t len, uint64_t *val_out);
static int store_file_path(const struct cl_store *store, int in_edit, uint64_t file, char *path, size_t room);
static int store_fsync_dir(const char *dir_path);
static int64_t store_now(const struct cl_store *store);
static uint64_t store_units_for_size(uint64_t size);
static uint64_t store_hash_u64(uint64_t value);
static uint64_t store_hash_str(const char *text);
static int store_init_tables(struct cl_store *store);
static void store_free_tables(struct cl_store *store);
static struct store_file_entry *store_file_find_locked(const struct cl_store *store, uint64_t file);
static struct store_file_entry *store_file_get_or_add_locked(struct cl_store *store, uint64_t file, int *error_out);
static void store_file_prune_locked(struct cl_store *store, struct store_file_entry *entry);
static int store_obj_table_add(struct store_obj_entry ***buckets_ptr, size_t *bcount_ptr, size_t *ecount_ptr, const char *object, uint64_t file);
static void store_obj_table_remove(struct store_obj_entry **buckets, size_t bcount, size_t *ecount_ptr, const char *object, uint64_t file);
static uint64_t store_obj_table_find(struct store_obj_entry *const *buckets, size_t bcount, const char *object);
static int store_set_kc_locked(struct cl_store *store, const char *object, uint64_t file, uint64_t *old_file_out);
static void store_clear_kc_by_file_locked(struct cl_store *store, uint64_t file);
static void store_clear_kc_by_obj_locked(struct cl_store *store, const char *object, uint64_t *old_file_out);
static int store_set_kw_locked(struct cl_store *store, uint64_t file, const char *object);
static void store_clear_kw_locked(struct cl_store *store, uint64_t file);
static void store_handle_displaced_locked(struct cl_store *store, uint64_t old_file);
static int store_alloc_number_locked(struct cl_store *store, uint64_t *file_out);
static int store_scan_dir_max_start(const char *dir_path, uint32_t *max_start);
static int store_scan_db_max_start(struct ol_db *db, uint32_t *max_start);
static int store_purge_damaged_kc(struct ol_db *db);
static int store_load_initial_indices(struct cl_store *store);
static int store_read_write_record(struct ol_db *db, uint64_t file, struct cl_write *write);
static int store_read_copy_record(struct ol_db *db, const char *object, struct cl_copy *copy);
static int store_dup_write(const struct cl_write *src, const char *boot, int64_t since, uint64_t file, struct cl_write *dst);
static int store_dup_copy(const struct cl_copy *src, struct cl_copy *dst);
static int store_ensure_moved_locked(struct cl_store *store, uint64_t file);
static void store_remove_u64_item(uint64_t *arr, size_t *count, uint64_t value);
static int store_collect_kw_files(struct ol_db *db, uint64_t **files_out, size_t *count_out);

/*
 * Opens an account's durable backing store, allocates a strictly higher start
 * epoch, purges untrusted copy metadata on damage, and builds in-memory indices.
 */
int
cl_store_open(
	const struct cl_store_options *options,
	struct cl_store **store_out)
{
	struct cl_store *store;
	uint32_t max_start;
	uint32_t new_start;
	char start_buf[32];
	struct ol_batch *batch;
	int error;

	/* Clears output and validates required configuration fields. */
	if (store_out == NULL)
		return EINVAL;
	*store_out = NULL;
	if (options == NULL || options->db == NULL || options->directory == NULL ||
	    options->directory[0] == '\0' || options->boot == NULL ||
	    options->boot[0] == '\0' || strlen(options->boot) > 32U)
		return EINVAL;

	/* Allocates and initializes the store descriptor and path strings. */
	store = calloc(1U, sizeof(*store));
	if (store == NULL)
		return ENOMEM;
	store->options = *options;
	store->directory = strdup(options->directory);
	if (store->directory == NULL) {
		cl_store_close(store);
		return ENOMEM;
	}
	if (options->rescue != NULL && options->rescue[0] != '\0') {
		store->rescue = strdup(options->rescue);
		if (store->rescue == NULL) {
			cl_store_close(store);
			return ENOMEM;
		}
	}
	error = pthread_mutex_init(&store->lock, NULL);
	if (error != 0) {
		cl_store_close(store);
		return error;
	}
	store->lock_ready = 1;

	/* Allocates cache/, edit/, and payload/ subdirectory paths. */
	store->dir_cache = malloc(PATH_MAX);
	store->dir_edit = malloc(PATH_MAX);
	store->dir_payload = malloc(PATH_MAX);
	if (store->dir_cache == NULL || store->dir_edit == NULL || store->dir_payload == NULL) {
		cl_store_close(store);
		return ENOMEM;
	}
	error = store_join_path(store->dir_cache, PATH_MAX, store->directory, "cache");
	if (error == 0)
		error = store_join_path(store->dir_edit, PATH_MAX, store->directory, "edit");
	if (error == 0)
		error = store_join_path(store->dir_payload, PATH_MAX, store->directory, "payload");
	if (error != 0) {
		cl_store_close(store);
		return error;
	}

	/* Ensures the store root and subdirectories exist with 0700 mode. */
	error = store_ensure_dir(store->directory);
	if (error == 0)
		error = store_ensure_dir(store->dir_cache);
	if (error == 0)
		error = store_ensure_dir(store->dir_edit);
	if (error == 0)
		error = store_ensure_dir(store->dir_payload);
	if (error != 0) {
		cl_store_close(store);
		return error;
	}

	/* Initializes in-memory file and object index tables. */
	error = store_init_tables(store);
	if (error != 0) {
		cl_store_close(store);
		return error;
	}

	/* Computes max start across directory names, k/w/ keys, and k/start. */
	max_start = 0U;
	error = store_scan_dir_max_start(store->dir_cache, &max_start);
	if (error == 0)
		error = store_scan_dir_max_start(store->dir_edit, &max_start);
	if (error == 0)
		error = store_scan_db_max_start(options->db, &max_start);
	if (error != 0) {
		cl_store_close(store);
		return error;
	}
	if (max_start == UINT32_MAX) {
		cl_store_close(store);
		return EOVERFLOW;
	}
	new_start = max_start + 1U;

	/* Commits the incremented start epoch before allocating any file number. */
	(void)snprintf(start_buf, sizeof(start_buf), "%u", new_start);
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0) {
		cl_store_close(store);
		return error;
	}
	error = ol_batch_put(batch, "k/start", start_buf, strlen(start_buf));
	if (error == 0)
		error = ol_db_commit(options->db, batch);
	ol_batch_free(batch);
	CL_STOP("open_after_start_commit");
	if (error != 0) {
		cl_store_close(store);
		return error;
	}
	store->start = new_start;
	store->next_seq = 1U;

	/* Purges untrusted k/c/ copy records in bounded batches when damaged. */
	if (options->damaged != 0U) {
		error = store_purge_damaged_kc(options->db);
		if (error != 0) {
			cl_store_close(store);
			return error;
		}
	}

	/* Populates in-memory indices from remaining k/c/ and k/w/ records. */
	error = store_load_initial_indices(store);
	if (error != 0) {
		cl_store_close(store);
		return error;
	}

	/* Succeeded: caller owns the opened store handle. */
	*store_out = store;
	return 0;
}

/*
 * Releases all memory and synchronization primitives owned by store.
 */
void
cl_store_close(
	struct cl_store *store)
{
	/* Allows closing NULL safely. */
	if (store == NULL)
		return;

	store_free_tables(store);
	free(store->unfinished);
	free(store->strays);
	free(store->directory);
	free(store->dir_cache);
	free(store->dir_edit);
	free(store->dir_payload);
	free(store->rescue);
	if (store->lock_ready != 0)
		(void)pthread_mutex_destroy(&store->lock);
	free(store);
}

/*
 * Returns the monotonic account start epoch assigned when store was opened.
 */
uint32_t
cl_store_start(
	const struct cl_store *store)
{
	/* Returns 0 if no store handle was supplied. */
	if (store == NULL)
		return 0U;

	return store->start;
}

/*
 * Reads the cached copy metadata for object from the store table.
 */
int
cl_store_copy(
	struct cl_store *store,
	const char *object,
	struct cl_copy *copy)
{
	int error;

	/* Clears output and validates inputs before taking the store lock. */
	if (copy == NULL)
		return EINVAL;
	memset(copy, 0, sizeof(*copy));
	if (store == NULL || object == NULL || object[0] == '\0')
		return EINVAL;

	/* Reads and decodes k/c/<object> under the store lock. */
	(void)pthread_mutex_lock(&store->lock);

	error = store_read_copy_record(store->options.db, object, copy);

	(void)pthread_mutex_unlock(&store->lock);

	/* Propagates ENOENT or decoding errors cleanly. */
	if (error != 0)
		return error;

	/* Succeeded: caller owns copy and frees it with cl_copy_clear. */
	return 0;
}

/*
 * Allocates a new empty backing file of size bytes in cache/ and commits its
 * k/c/<object> record, displacing any prior copy file once recovered.
 */
int
cl_store_new_copy(
	struct cl_store *store,
	const char *object,
	const char *version,
	uint64_t size,
	int *descriptor,
	struct cl_copy *copy)
{
	uint64_t file_num;
	uint64_t old_file;
	char path[PATH_MAX];
	int fd;
	struct cl_copy rec;
	char *json;
	size_t json_len;
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;
	int error;

	/* Validates arguments and clears optional outputs. */
	if (descriptor != NULL)
		*descriptor = -1;
	if (copy != NULL)
		memset(copy, 0, sizeof(*copy));
	if (store == NULL || object == NULL || object[0] == '\0')
		return EINVAL;
	error = store_format_kc_key(object, key, sizeof(key));
	if (error != 0)
		return error;

	/* Allocates a new monotonic file number under the store lock. */
	(void)pthread_mutex_lock(&store->lock);

	error = store_alloc_number_locked(store, &file_num);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	error = store_file_path(store, 0, file_num, path, sizeof(path));
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Creates the backing file exclusively in cache/ with 0600 permissions. */
	fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0) {
		error = errno;
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	if (size > 0ULL && ftruncate(fd, (off_t)size) != 0) {
		error = errno;
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	error = store_fsync_dir(store->dir_cache);
	if (error != 0) {
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Serializes and commits k/c/<object> pointing to the new file. */
	memset(&rec, 0, sizeof(rec));
	rec.file = file_num;
	rec.size = size;
	rec.version = strdup(version != NULL ? version : "");
	if (rec.version == NULL) {
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return ENOMEM;
	}
	json = NULL;
	json_len = 0U;
	error = cl_copy_store(&rec, &json, &json_len);
	if (error == 0) {
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error == 0) {
			error = ol_batch_put(batch, key, json, json_len);
			if (error == 0)
				error = ol_db_commit(store->options.db, batch);
			ol_batch_free(batch);
		}
		free(json);
	}
	if (error != 0) {
		cl_copy_clear(&rec);
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Updates the reverse number->object index and disposes of any old file. */
	old_file = 0ULL;
	error = store_set_kc_locked(store, object, file_num, &old_file);
	if (error == 0 && old_file != 0ULL && old_file != file_num)
		store_handle_displaced_locked(store, old_file);

	if (copy != NULL) {
		error = store_dup_copy(&rec, copy);
		if (error != 0) {
			cl_copy_clear(&rec);
			(void)close(fd);
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
	}
	cl_copy_clear(&rec);

	(void)pthread_mutex_unlock(&store->lock);

	/* Hands out or closes the opened file descriptor as requested. */
	if (descriptor != NULL)
		*descriptor = fd;
	else
		(void)close(fd);

	/* Succeeded: the new copy record and backing file are durable. */
	return 0;
}

/*
 * Opens an existing cached copy file in cache/, reporting whether it is
 * hard-linked into payload/ and recording the access timestamp via futimens.
 */
int
cl_store_open_copy(
	struct cl_store *store,
	const char *object,
	const struct cl_copy *copy,
	int *descriptor,
	int *shared)
{
	char path[PATH_MAX];
	int fd;
	struct stat st;
	int64_t now_sec;
	struct timespec ts[2];
	int error;

	/* Validates arguments and resets output parameters. */
	if (descriptor != NULL)
		*descriptor = -1;
	if (shared != NULL)
		*shared = 0;
	if (store == NULL || object == NULL || object[0] == '\0' ||
	    copy == NULL || copy->file == 0ULL || descriptor == NULL || shared == NULL)
		return EINVAL;

	/* Opens the backing file inside cache/ without following symlinks. */
	error = store_file_path(store, 0, copy->file, path, sizeof(path));
	if (error != 0)
		return error;
	fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno;

	/* Checks link count to detect files shared with a queued payload. */
	if (fstat(fd, &st) != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	*shared = (st.st_nlink > 1) ? 1 : 0;

	/* Stamps the last-opened wall time for LRU cache eviction ordering. */
	if (*shared == 0) {
		now_sec = store_now(store);
		ts[0].tv_sec = (time_t)now_sec;
		ts[0].tv_nsec = 0;
		ts[1].tv_sec = (time_t)now_sec;
		ts[1].tv_nsec = 0;
		(void)futimens(fd, ts);
	}
	*descriptor = fd;

	/* Succeeded: caller owns the open descriptor. */
	return 0;
}

/*
 * Flushes newly downloaded bytes for a cached copy and records verified ranges
 * and full-file SHA-256 when the copy record still points to file.
 */
int
cl_store_filled(
	struct cl_store *store,
	const char *object,
	uint64_t file,
	const struct cl_ranges *ranges,
	const char *sha256)
{
	struct cl_copy cur;
	char path[PATH_MAX];
	char key[OL_DB_KEY_MAX + 1U];
	int fd;
	uint32_t i;
	uint64_t units;
	char *json;
	size_t json_len;
	struct ol_batch *batch;
	int error;

	/* Validates arguments before verifying file ownership. */
	if (store == NULL || object == NULL || object[0] == '\0' ||
	    file == 0ULL || ranges == NULL || sha256 == NULL)
		return EINVAL;
	error = store_format_kc_key(object, key, sizeof(key));
	if (error != 0)
		return error;

	/* Confirms k/c/<object> currently points to file before flushing disk. */
	(void)pthread_mutex_lock(&store->lock);

	memset(&cur, 0, sizeof(cur));
	error = store_read_copy_record(store->options.db, object, &cur);
	if (error == 0 && cur.file != file)
		error = ENOENT;
	cl_copy_clear(&cur);

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	/* Opens and flushes the backing file without holding the store lock. */
	error = store_file_path(store, 0, file, path, sizeof(path));
	if (error != 0)
		return error;
	fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	CL_STOP("filled_before_fsync");
	if (store_sys_fsync(fd) != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	CL_STOP("filled_after_fsync");
	(void)close(fd);

	/* Re-checks ownership under lock and merges the newly filled ranges. */
	(void)pthread_mutex_lock(&store->lock);

	memset(&cur, 0, sizeof(cur));
	error = store_read_copy_record(store->options.db, object, &cur);
	if (error == 0 && cur.file != file)
		error = ENOENT;
	if (error == 0) {
		for (i = 0U; i < ranges->count; i++) {
			error = cl_ranges_add(&cur.ranges, ranges->list[i].first, ranges->list[i].last);
			if (error != 0)
				break;
		}
		if (error == 0 && ranges->whole != 0U) {
			units = store_units_for_size(cur.size);
			if (units > 0ULL)
				error = cl_ranges_add(&cur.ranges, 0ULL, units);
			if (error == 0)
				cur.ranges.whole = 1U;
		}
		if (error == 0 && sha256[0] != '\0') {
			if (strlen(sha256) != 64U)
				error = EINVAL;
			else
				memcpy(cur.sha256, sha256, 65U);
		}
	}

	/* Commits the updated copy record atomically. */
	if (error == 0) {
		json = NULL;
		json_len = 0U;
		error = cl_copy_store(&cur, &json, &json_len);
		if (error == 0) {
			batch = NULL;
			error = ol_batch_new(&batch);
			if (error == 0) {
				error = ol_batch_put(batch, key, json, json_len);
				if (error == 0)
					error = ol_db_commit(store->options.db, batch);
				ol_batch_free(batch);
			}
			free(json);
		}
	}
	cl_copy_clear(&cur);

	(void)pthread_mutex_unlock(&store->lock);

	/* Propagates ENOENT or I/O errors cleanly. */
	if (error != 0)
		return error;

	/* Succeeded: filled ranges are durable on disk and in the table. */
	return 0;
}

/*
 * Removes the cached copy record for object and deletes its backing file from
 * cache/ when recovered, unheld, and not referenced by an active write or payload.
 */
int
cl_store_forget(
	struct cl_store *store,
	const char *object,
	uint64_t file)
{
	struct cl_copy cur;
	struct store_file_entry *fent;
	char key[OL_DB_KEY_MAX + 1U];
	char path[PATH_MAX];
	struct stat st;
	struct ol_batch *batch;
	int error;

	/* Validates arguments before acquiring the store lock. */
	if (store == NULL || object == NULL || object[0] == '\0')
		return EINVAL;
	error = store_format_kc_key(object, key, sizeof(key));
	if (error != 0)
		return error;

	/* Refuses eviction/forget before recovery or while held/shared/writing. */
	(void)pthread_mutex_lock(&store->lock);

	if (store->recovered == 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return EBUSY;
	}
	if (file != 0ULL) {
		fent = store_file_find_locked(store, file);
		if (fent != NULL && fent->hold_count > 0U) {
			(void)pthread_mutex_unlock(&store->lock);
			return EBUSY;
		}
	}
	memset(&cur, 0, sizeof(cur));
	error = store_read_copy_record(store->options.db, object, &cur);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	if (file != 0ULL && cur.file != file) {
		cl_copy_clear(&cur);
		(void)pthread_mutex_unlock(&store->lock);
		return ENOENT;
	}
	fent = store_file_find_locked(store, cur.file);
	if (fent != NULL && (fent->hold_count > 0U || fent->kw_object != NULL)) {
		cl_copy_clear(&cur);
		(void)pthread_mutex_unlock(&store->lock);
		return EBUSY;
	}
	error = store_file_path(store, 0, cur.file, path, sizeof(path));
	if (error == 0 && lstat(path, &st) == 0 && st.st_nlink > 1) {
		cl_copy_clear(&cur);
		(void)pthread_mutex_unlock(&store->lock);
		return EBUSY;
	}

	/* Commits deleting k/c/<object> before unlinking the cache file. */
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error == 0) {
		error = ol_batch_delete(batch, key);
		if (error == 0)
			error = ol_db_commit(store->options.db, batch);
		ol_batch_free(batch);
	}
	if (error == 0) {
		store_clear_kc_by_obj_locked(store, object, NULL);
		if (store_file_path(store, 0, cur.file, path, sizeof(path)) == 0)
			(void)store_sys_unlink(path);
	}
	cl_copy_clear(&cur);

	(void)pthread_mutex_unlock(&store->lock);

	/* Propagates commit failures cleanly. */
	if (error != 0)
		return error;

	/* Succeeded: cached copy record and backing file are forgotten. */
	return 0;
}

/*
 * Drops any k/c/<object> reference to file and removes cache/<file> before an
 * unlinked open file receives writes that must not remain as a cached copy.
 */
int
cl_store_let_go(
	struct cl_store *store,
	uint64_t file)
{
	struct store_file_entry *fent;
	char key[OL_DB_KEY_MAX + 1U];
	char path[PATH_MAX];
	struct ol_batch *batch;
	int error;

	/* Ignores invalid handles or zero file numbers gracefully. */
	if (store == NULL || file == 0ULL)
		return EINVAL;

	/* Removes any k/c/ pointing to file in the table before unlinking cache/. */
	(void)pthread_mutex_lock(&store->lock);

	fent = store_file_find_locked(store, file);
	if (fent != NULL && fent->kc_object != NULL) {
		error = store_format_kc_key(fent->kc_object, key, sizeof(key));
		if (error != 0) {
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error == 0) {
			error = ol_batch_delete(batch, key);
			if (error == 0)
				error = ol_db_commit(store->options.db, batch);
			ol_batch_free(batch);
		}
		if (error != 0) {
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
		store_clear_kc_by_file_locked(store, file);
	}

	/* Removes cache/<file> only when no k/w/<file> exists. */
	fent = store_file_find_locked(store, file);
	if (fent != NULL)
		fent->displaced = 0;
	if (fent == NULL || fent->kw_object == NULL) {
		if (store_file_path(store, 0, file, path, sizeof(path)) == 0)
			(void)store_sys_unlink(path);
	}
	if (fent != NULL)
		store_file_prune_locked(store, fent);

	(void)pthread_mutex_unlock(&store->lock);

	/* Succeeded: file is no longer referenced as a cached service copy. */
	return 0;
}

/*
 * Tracks whether a program currently holds file open, deleting any displaced
 * cache file once the last hold releases after recovery.
 */
void
cl_store_hold(
	struct cl_store *store,
	uint64_t file,
	int held)
{
	struct store_file_entry *fent;
	char path[PATH_MAX];
	int error;

	/* Ignores invalid arguments safely. */
	if (store == NULL || file == 0ULL)
		return;

	/* Adjusts hold refcount and deletes displaced cache files on final release. */
	(void)pthread_mutex_lock(&store->lock);

	if (held != 0) {
		error = 0;
		fent = store_file_get_or_add_locked(store, file, &error);
		if (fent != NULL)
			fent->hold_count++;
	} else {
		fent = store_file_find_locked(store, file);
		if (fent != NULL) {
			if (fent->hold_count > 0U)
				fent->hold_count--;
			if (fent->hold_count == 0U && fent->displaced != 0 &&
			    store->recovered != 0 && fent->kw_object == NULL &&
			    fent->kc_object == NULL) {
				fent->displaced = 0;
				if (store_file_path(store, 0, file, path, sizeof(path)) == 0)
					(void)store_sys_unlink(path);
			}
			store_file_prune_locked(store, fent);
		}
	}

	(void)pthread_mutex_unlock(&store->lock);
}

/*
 * Creates a new empty file in edit/ and commits its k/w/<file> write record.
 */
int
cl_store_create(
	struct cl_store *store,
	const char *object,
	const char *parent,
	const char *name,
	int *descriptor,
	struct cl_write *write)
{
	uint64_t file_num;
	char path[PATH_MAX];
	char key[64];
	int fd;
	struct cl_write w;
	char *json;
	size_t json_len;
	struct ol_batch *batch;
	int error;

	/* Validates parameters and clears optional output storage. */
	if (descriptor != NULL)
		*descriptor = -1;
	if (write != NULL)
		memset(write, 0, sizeof(*write));
	if (store == NULL || object == NULL || object[0] == '\0' ||
	    parent == NULL || name == NULL || name[0] == '\0')
		return EINVAL;

	/* Refuses creating a second active write record for the same object. */
	(void)pthread_mutex_lock(&store->lock);

	if (store_obj_table_find(store->kw_buckets, store->kw_bucket_count, object) != 0ULL) {
		(void)pthread_mutex_unlock(&store->lock);
		return EEXIST;
	}
	error = store_alloc_number_locked(store, &file_num);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	error = store_file_path(store, 1, file_num, path, sizeof(path));
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Creates edit/<file> exclusively and flushes the edit/ directory. */
	fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0) {
		error = errno;
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	CL_STOP("create_after_file");
	error = store_fsync_dir(store->dir_edit);
	CL_STOP("create_after_dir_fsync");
	if (error != 0) {
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Builds and commits the k/w/<file> record with an empty base version. */
	memset(&w, 0, sizeof(w));
	w.file = file_num;
	w.object = strdup(object);
	(void)snprintf(w.boot, sizeof(w.boot), "%s", store->options.boot);
	w.base = strdup("");
	w.parent = strdup(parent);
	w.name = strdup(name);
	w.replaces = strdup("");
	w.replaces_version = strdup("");
	w.modified = -1;
	w.since = store_now(store);
	if (w.object == NULL || w.base == NULL || w.parent == NULL ||
	    w.name == NULL || w.replaces == NULL || w.replaces_version == NULL) {
		cl_write_clear(&w);
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return ENOMEM;
	}

	json = NULL;
	json_len = 0U;
	error = cl_write_store(&w, &json, &json_len);
	if (error == 0) {
		store_format_kw_key(file_num, key, sizeof(key));
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error == 0) {
			error = ol_batch_put(batch, key, json, json_len);
			if (error == 0)
				error = ol_db_commit(store->options.db, batch);
			ol_batch_free(batch);
		}
		free(json);
	}
	CL_STOP("create_after_commit");
	if (error != 0) {
		cl_write_clear(&w);
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Marks the file as active in edit/ and updates the caller outputs. */
	error = store_set_kw_locked(store, file_num, object);
	if (error == 0) {
		struct store_file_entry *fent;

		fent = store_file_get_or_add_locked(store, file_num, &error);
		if (fent != NULL)
			fent->move_done = 1;
	}
	if (error == 0 && write != NULL)
		error = store_dup_write(&w, w.boot, w.since, w.file, write);
	cl_write_clear(&w);
	if (error != 0) {
		(void)close(fd);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	(void)pthread_mutex_unlock(&store->lock);

	/* Hands out or closes the new backing descriptor as requested. */
	if (descriptor != NULL)
		*descriptor = fd;
	else
		(void)close(fd);

	/* Succeeded: new file exists durably in edit/ and k/w/. */
	return 0;
}

/*
 * Transitions an existing cached copy file into an active write in edit/,
 * preserving base metadata and completing any interrupted move on retry.
 */
int
cl_store_modify(
	struct cl_store *store,
	const struct cl_write *as,
	struct cl_write *write)
{
	struct cl_write w;
	struct store_file_entry *fent;
	char cache_path[PATH_MAX];
	char edit_path[PATH_MAX];
	char kw_key[64];
	char kc_key[OL_DB_KEY_MAX + 1U];
	struct stat st;
	int fd;
	uint64_t existing_file;
	char *json;
	size_t json_len;
	struct ol_batch *batch;
	int error;

	/* Validates arguments and clears optional output storage. */
	if (write != NULL)
		memset(write, 0, sizeof(*write));
	if (store == NULL || as == NULL || as->file == 0ULL ||
	    as->object == NULL || as->object[0] == '\0' ||
	    as->parent == NULL || as->name == NULL || as->name[0] == '\0')
		return EINVAL;

	/* Checks whether k/w/<file> already exists or begins a fresh write transition. */
	(void)pthread_mutex_lock(&store->lock);

	fent = store_file_find_locked(store, as->file);
	if (fent != NULL)
		fent->displaced = 0;

	memset(&w, 0, sizeof(w));
	error = store_read_write_record(store->options.db, as->file, &w);
	if (error == ENOENT) {
		/* Refuses when another file is already being written for the same object. */
		existing_file = store_obj_table_find(store->kw_buckets, store->kw_bucket_count, as->object);
		if (existing_file != 0ULL && existing_file != as->file) {
			(void)pthread_mutex_unlock(&store->lock);
			return EEXIST;
		}

		/* Verifies cache/<file> is unshared and flushes its bytes before commit. */
		error = store_file_path(store, 0, as->file, cache_path, sizeof(cache_path));
		if (error != 0) {
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
		fd = open(cache_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
		if (fd < 0) {
			error = errno;
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
		if (fstat(fd, &st) != 0) {
			error = errno;
			(void)close(fd);
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
		if (st.st_nlink > 1) {
			(void)close(fd);
			(void)pthread_mutex_unlock(&store->lock);
			return EBUSY;
		}
		CL_STOP("modify_before_fsync");
		if (store_sys_fsync(fd) != 0) {
			error = errno;
			(void)close(fd);
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
		(void)close(fd);
		CL_STOP("modify_after_fsync");

		/* Builds k/w/<file> and removes any k/c/ pointing to this file in one commit. */
		error = store_dup_write(as, store->options.boot, store_now(store), as->file, &w);
		if (error != 0) {
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
		json = NULL;
		json_len = 0U;
		error = cl_write_store(&w, &json, &json_len);
		if (error == 0) {
			store_format_kw_key(as->file, kw_key, sizeof(kw_key));
			batch = NULL;
			error = ol_batch_new(&batch);
			if (error == 0) {
				error = ol_batch_put(batch, kw_key, json, json_len);
				if (error == 0 && fent != NULL && fent->kc_object != NULL) {
					error = store_format_kc_key(fent->kc_object, kc_key, sizeof(kc_key));
					if (error == 0)
						error = ol_batch_delete(batch, kc_key);
				}
				if (error == 0) {
					CL_STOP("modify_before_commit");
					error = ol_db_commit(store->options.db, batch);
					CL_STOP("modify_after_commit");
				}
				ol_batch_free(batch);
			}
			free(json);
		}
		if (error != 0) {
			cl_write_clear(&w);
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}

		/* Updates in-memory k/c and k/w ownership before moving to edit/. */
		store_clear_kc_by_file_locked(store, as->file);
		error = store_set_kw_locked(store, as->file, as->object);
		if (error != 0) {
			cl_write_clear(&w);
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
	} else if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	} else {
		/* Existing write record stays untouched; verify it is not hard-linked. */
		if (store_file_path(store, 1, as->file, edit_path, sizeof(edit_path)) == 0 &&
		    lstat(edit_path, &st) == 0 && st.st_nlink > 1) {
			cl_write_clear(&w);
			(void)pthread_mutex_unlock(&store->lock);
			return EBUSY;
		}
		if (store_file_path(store, 0, as->file, cache_path, sizeof(cache_path)) == 0 &&
		    lstat(cache_path, &st) == 0 && st.st_nlink > 1) {
			cl_write_clear(&w);
			(void)pthread_mutex_unlock(&store->lock);
			return EBUSY;
		}
	}

	/* Completes any pending rename and directory fsyncs before returning 0. */
	error = store_ensure_moved_locked(store, as->file);
	if (error == 0 && write != NULL)
		*write = w;
	else
		cl_write_clear(&w);

	(void)pthread_mutex_unlock(&store->lock);

	/* Propagates move/fsync failures without rolling back k/w. */
	if (error != 0)
		return error;

	/* Succeeded: file is durably recorded in k/w/ and present in edit/. */
	return 0;
}

/*
 * Opens a new empty edit/ file for a truncated write while keeping k/c/<object>
 * intact so an unused close reverts cleanly to the previous copy.
 */
int
cl_store_truncate(
	struct cl_store *store,
	const struct cl_write *as,
	int *descriptor,
	struct cl_write *write)
{
	uint64_t file_num;
	char path[PATH_MAX];
	char key[64];
	int fd;
	struct cl_write w;
	char *json;
	size_t json_len;
	struct ol_batch *batch;
	int error;

	/* Validates arguments and resets optional output storage. */
	if (descriptor != NULL)
		*descriptor = -1;
	if (write != NULL)
		memset(write, 0, sizeof(*write));
	if (store == NULL || as == NULL || as->object == NULL || as->object[0] == '\0' ||
	    as->parent == NULL || as->name == NULL || as->name[0] == '\0')
		return EINVAL;

	/* Refuses a second active write record for the same object. */
	(void)pthread_mutex_lock(&store->lock);

	if (store_obj_table_find(store->kw_buckets, store->kw_bucket_count, as->object) != 0ULL) {
		(void)pthread_mutex_unlock(&store->lock);
		return EEXIST;
	}
	error = store_alloc_number_locked(store, &file_num);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	error = store_file_path(store, 1, file_num, path, sizeof(path));
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Creates the new empty backing file in edit/ and flushes edit/. */
	fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0) {
		error = errno;
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	CL_STOP("truncate_after_file");
	error = store_fsync_dir(store->dir_edit);
	CL_STOP("truncate_after_dir_fsync");
	if (error != 0) {
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Commits k/w/<file_num> without touching k/c/<object>. */
	memset(&w, 0, sizeof(w));
	error = store_dup_write(as, store->options.boot, store_now(store), file_num, &w);
	if (error == 0) {
		json = NULL;
		json_len = 0U;
		error = cl_write_store(&w, &json, &json_len);
		if (error == 0) {
			store_format_kw_key(file_num, key, sizeof(key));
			batch = NULL;
			error = ol_batch_new(&batch);
			if (error == 0) {
				error = ol_batch_put(batch, key, json, json_len);
				if (error == 0)
					error = ol_db_commit(store->options.db, batch);
				ol_batch_free(batch);
			}
			free(json);
		}
	}
	CL_STOP("truncate_after_commit");
	if (error != 0) {
		cl_write_clear(&w);
		(void)close(fd);
		(void)store_sys_unlink(path);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Records active write ownership and returns descriptor and write info. */
	error = store_set_kw_locked(store, file_num, as->object);
	if (error == 0) {
		struct store_file_entry *fent;

		fent = store_file_get_or_add_locked(store, file_num, &error);
		if (fent != NULL)
			fent->move_done = 1;
	}
	if (error == 0 && write != NULL)
		*write = w;
	else
		cl_write_clear(&w);
	if (error != 0) {
		(void)close(fd);
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	(void)pthread_mutex_unlock(&store->lock);

	if (descriptor != NULL)
		*descriptor = fd;
	else
		(void)close(fd);

	/* Succeeded: new empty edit file is ready and prior k/c/ remains intact. */
	return 0;
}

/*
 * Reads the active k/w/<file> record for a backing file number.
 */
int
cl_store_write(
	struct cl_store *store,
	uint64_t file,
	struct cl_write *write)
{
	int error;

	/* Validates arguments and clears output struct. */
	if (write == NULL)
		return EINVAL;
	memset(write, 0, sizeof(*write));
	if (store == NULL || file == 0ULL)
		return EINVAL;

	/* Reads k/w/<file> under the store lock. */
	(void)pthread_mutex_lock(&store->lock);

	error = store_read_write_record(store->options.db, file, write);

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	/* Succeeded: caller owns write and clears it with cl_write_clear. */
	return 0;
}

/*
 * Reads the active k/w record currently associated with object.
 */
int
cl_store_write_of(
	struct cl_store *store,
	const char *object,
	struct cl_write *write)
{
	uint64_t file_num;
	int error;

	/* Validates arguments and clears output struct. */
	if (write == NULL)
		return EINVAL;
	memset(write, 0, sizeof(*write));
	if (store == NULL || object == NULL || object[0] == '\0')
		return EINVAL;

	/* Resolves object to its active write file number under lock. */
	(void)pthread_mutex_lock(&store->lock);

	file_num = store_obj_table_find(store->kw_buckets, store->kw_bucket_count, object);
	if (file_num == 0ULL) {
		(void)pthread_mutex_unlock(&store->lock);
		return ENOENT;
	}
	error = store_read_write_record(store->options.db, file_num, write);

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	/* Succeeded: caller owns write and clears it with cl_write_clear. */
	return 0;
}

/*
 * Opens an active write file in edit/, finishing any deferred modify move
 * and reporting whether the file is shared with a payload hard link.
 */
int
cl_store_open_write(
	struct cl_store *store,
	uint64_t file,
	int *descriptor,
	int *shared)
{
	struct cl_write w;
	char path[PATH_MAX];
	int fd;
	struct stat st;
	int error;

	/* Validates arguments and resets output parameters. */
	if (descriptor != NULL)
		*descriptor = -1;
	if (shared != NULL)
		*shared = 0;
	if (store == NULL || file == 0ULL || descriptor == NULL || shared == NULL)
		return EINVAL;

	/* Verifies k/w/<file> exists and completes any interrupted move to edit/. */
	(void)pthread_mutex_lock(&store->lock);

	memset(&w, 0, sizeof(w));
	error = store_read_write_record(store->options.db, file, &w);
	cl_write_clear(&w);
	if (error == 0)
		error = store_ensure_moved_locked(store, file);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	error = store_file_path(store, 1, file, path, sizeof(path));
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		error = errno;
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	(void)pthread_mutex_unlock(&store->lock);

	/* Reports whether the file is shared with payload/ (st_nlink > 1). */
	if (fstat(fd, &st) != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	*shared = (st.st_nlink > 1) ? 1 : 0;
	*descriptor = fd;

	/* Succeeded: caller owns the open descriptor. */
	return 0;
}

/*
 * Updates parent, name, replacement target, and modified timestamp on an active
 * k/w/<file> record, clearing base_sha256 when a base-less write is renamed.
 */
int
cl_store_write_changed(
	struct cl_store *store,
	const struct cl_write *write)
{
	struct cl_write cur;
	char key[64];
	char *json;
	size_t json_len;
	struct ol_batch *batch;
	int name_or_parent_changed;
	int error;

	/* Validates required store and file number inputs. */
	if (store == NULL || write == NULL || write->file == 0ULL)
		return EINVAL;

	/* Reads the existing k/w/<file> record under lock and updates metadata. */
	(void)pthread_mutex_lock(&store->lock);

	memset(&cur, 0, sizeof(cur));
	error = store_read_write_record(store->options.db, write->file, &cur);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	name_or_parent_changed = 0;
	if (write->parent != NULL) {
		if (strcmp(cur.parent, write->parent) != 0)
			name_or_parent_changed = 1;
		free(cur.parent);
		cur.parent = strdup(write->parent);
		if (cur.parent == NULL) {
			cl_write_clear(&cur);
			(void)pthread_mutex_unlock(&store->lock);
			return ENOMEM;
		}
	}
	if (write->name != NULL && write->name[0] != '\0') {
		if (strcmp(cur.name, write->name) != 0)
			name_or_parent_changed = 1;
		free(cur.name);
		cur.name = strdup(write->name);
		if (cur.name == NULL) {
			cl_write_clear(&cur);
			(void)pthread_mutex_unlock(&store->lock);
			return ENOMEM;
		}
	}
	if (name_or_parent_changed != 0 && (cur.base == NULL || cur.base[0] == '\0'))
		cur.base_sha256[0] = '\0';

	if (write->replaces != NULL) {
		free(cur.replaces);
		cur.replaces = strdup(write->replaces);
		if (cur.replaces == NULL) {
			cl_write_clear(&cur);
			(void)pthread_mutex_unlock(&store->lock);
			return ENOMEM;
		}
	}
	if (write->replaces_version != NULL) {
		free(cur.replaces_version);
		cur.replaces_version = strdup(write->replaces_version);
		if (cur.replaces_version == NULL) {
			cl_write_clear(&cur);
			(void)pthread_mutex_unlock(&store->lock);
			return ENOMEM;
		}
	}
	cur.modified = write->modified;

	/* Commits the updated k/w/<file> record atomically. */
	json = NULL;
	json_len = 0U;
	error = cl_write_store(&cur, &json, &json_len);
	if (error == 0) {
		store_format_kw_key(write->file, key, sizeof(key));
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error == 0) {
			error = ol_batch_put(batch, key, json, json_len);
			if (error == 0)
				error = ol_db_commit(store->options.db, batch);
			ol_batch_free(batch);
		}
		free(json);
	}
	cl_write_clear(&cur);

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	/* Succeeded: k/w/<file> metadata changes are durable. */
	return 0;
}

/*
 * Removes an active write record (or stray edit file) from the table and
 * deletes its edit/ backing file.
 */
int
cl_store_drop(
	struct cl_store *store,
	uint64_t file,
	unsigned why)
{
	struct cl_write cur;
	struct store_file_entry *fent;
	char key[64];
	char path[PATH_MAX];
	struct stat st;
	struct ol_batch *batch;
	int error;

	/* Validates parameters and drop reason. */
	if (store == NULL || file == 0ULL)
		return EINVAL;
	if (why != CL_WHY_REMOVED && why != CL_WHY_DISCARDED)
		return EINVAL;

	/* Checks whether file is an active write or an unreferenced edit stray. */
	(void)pthread_mutex_lock(&store->lock);

	memset(&cur, 0, sizeof(cur));
	error = store_read_write_record(store->options.db, file, &cur);
	if (error == 0) {
		cl_write_clear(&cur);
		store_format_kw_key(file, key, sizeof(key));
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error == 0) {
			error = ol_batch_delete(batch, key);
			if (error == 0)
				error = ol_db_commit(store->options.db, batch);
			ol_batch_free(batch);
		}
		if (error != 0) {
			(void)pthread_mutex_unlock(&store->lock);
			return error;
		}
		store_clear_kw_locked(store, file);
		fent = store_file_find_locked(store, file);
		if (fent != NULL) {
			fent->move_done = 0;
			store_file_prune_locked(store, fent);
		}
		if (store_file_path(store, 1, file, path, sizeof(path)) == 0)
			(void)store_sys_unlink(path);
		store_remove_u64_item(store->unfinished, &store->unfinished_count, file);
		store_remove_u64_item(store->strays, &store->strays_count, file);
		(void)pthread_mutex_unlock(&store->lock);
		return 0;
	}
	if (error != ENOENT) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Drops an unreferenced stray in edit/ when no k/c points to it. */
	fent = store_file_find_locked(store, file);
	if (fent != NULL && fent->kc_object != NULL) {
		(void)pthread_mutex_unlock(&store->lock);
		return ENOENT;
	}
	error = store_file_path(store, 1, file, path, sizeof(path));
	if (error != 0 || lstat(path, &st) != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return ENOENT;
	}
	if (store_sys_unlink(path) != 0) {
		error = errno;
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	store_remove_u64_item(store->strays, &store->strays_count, file);

	(void)pthread_mutex_unlock(&store->lock);

	/* Succeeded: stray backing file has been removed. */
	return 0;
}

/*
 * Atomically rewrites all k/c and k/w references from a temporary id to its
 * assigned service id in one commit.
 */
int
cl_store_became(
	struct cl_store *store,
	const char *from,
	const char *to,
	const char *version)
{
	struct ol_batch *batch;
	struct cl_copy copy_from;
	struct cl_copy copy_to;
	int has_copy_from;
	uint64_t old_to_file;
	char key_from[OL_DB_KEY_MAX + 1U];
	char key_to[OL_DB_KEY_MAX + 1U];
	uint64_t *kw_files;
	size_t kw_count;
	size_t i;
	struct cl_write *updated_writes;
	size_t updated_count;
	int error;

	/* Validates arguments and ignores no-op identity rewrites. */
	if (store == NULL || from == NULL || from[0] == '\0' ||
	    to == NULL || to[0] == '\0')
		return EINVAL;
	if (strcmp(from, to) == 0)
		return 0;
	error = store_format_kc_key(from, key_from, sizeof(key_from));
	if (error == 0)
		error = store_format_kc_key(to, key_to, sizeof(key_to));
	if (error != 0)
		return error;

	/* Prepares a single atomic batch covering k/c and all matching k/w records. */
	(void)pthread_mutex_lock(&store->lock);

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	memset(&copy_from, 0, sizeof(copy_from));
	memset(&copy_to, 0, sizeof(copy_to));
	has_copy_from = 0;
	old_to_file = 0ULL;
	error = store_read_copy_record(store->options.db, from, &copy_from);
	if (error == 0) {
		char *json;
		size_t json_len;

		has_copy_from = 1;
		if (store_read_copy_record(store->options.db, to, &copy_to) == 0)
			old_to_file = copy_to.file;
		json = NULL;
		json_len = 0U;
		error = cl_copy_store(&copy_from, &json, &json_len);
		if (error == 0) {
			error = ol_batch_put(batch, key_to, json, json_len);
			if (error == 0)
				error = ol_batch_delete(batch, key_from);
			free(json);
		}
	} else if (error == ENOENT) {
		error = 0;
	}

	/* Rewrites every k/w mentioning from in object, parent, or replaces. */
	kw_files = NULL;
	kw_count = 0U;
	updated_writes = NULL;
	updated_count = 0U;
	if (error == 0)
		error = store_collect_kw_files(store->options.db, &kw_files, &kw_count);
	if (error == 0 && kw_count > 0U) {
		updated_writes = calloc(kw_count, sizeof(*updated_writes));
		if (updated_writes == NULL)
			error = ENOMEM;
	}
	for (i = 0U; error == 0 && i < kw_count; i++) {
		struct cl_write w;
		int touched;

		memset(&w, 0, sizeof(w));
		error = store_read_write_record(store->options.db, kw_files[i], &w);
		if (error != 0)
			break;
		touched = 0;
		if (strcmp(w.object, from) == 0) {
			free(w.object);
			w.object = strdup(to);
			if (w.object == NULL)
				error = ENOMEM;
			if (error == 0 && (w.base == NULL || w.base[0] == '\0')) {
				free(w.base);
				w.base = strdup(version != NULL ? version : "");
				if (w.base == NULL)
					error = ENOMEM;
				w.base_sha256[0] = '\0';
			}
			touched = 1;
		}
		if (error == 0 && strcmp(w.parent, from) == 0) {
			free(w.parent);
			w.parent = strdup(to);
			if (w.parent == NULL)
				error = ENOMEM;
			touched = 1;
		}
		if (error == 0 && w.replaces != NULL && strcmp(w.replaces, from) == 0) {
			free(w.replaces);
			w.replaces = strdup(to);
			if (w.replaces == NULL)
				error = ENOMEM;
			touched = 1;
		}
		if (error == 0 && touched != 0) {
			char *json;
			size_t json_len;
			char kw_key[64];

			json = NULL;
			json_len = 0U;
			error = cl_write_store(&w, &json, &json_len);
			if (error == 0) {
				store_format_kw_key(w.file, kw_key, sizeof(kw_key));
				error = ol_batch_put(batch, kw_key, json, json_len);
				free(json);
			}
			if (error == 0)
				updated_writes[updated_count++] = w;
			else
				cl_write_clear(&w);
		} else {
			cl_write_clear(&w);
		}
	}

	/* Commits the combined k/c and k/w transition atomically. */
	if (error == 0) {
		CL_STOP("became_before_commit");
		error = ol_db_commit(store->options.db, batch);
		CL_STOP("became_after_commit");
	}
	ol_batch_free(batch);
	free(kw_files);

	/* Syncs in-memory indices and disposes of any displaced target copy. */
	if (error == 0) {
		if (has_copy_from != 0) {
			store_clear_kc_by_obj_locked(store, from, NULL);
			error = store_set_kc_locked(store, to, copy_from.file, NULL);
			if (old_to_file != 0ULL && old_to_file != copy_from.file)
				store_handle_displaced_locked(store, old_to_file);
		}
		for (i = 0U; i < updated_count; i++) {
			if (strcmp(updated_writes[i].object, to) == 0)
				(void)store_set_kw_locked(store, updated_writes[i].file, to);
		}
	}
	for (i = 0U; i < updated_count; i++)
		cl_write_clear(&updated_writes[i]);
	free(updated_writes);
	cl_copy_clear(&copy_from);
	cl_copy_clear(&copy_to);

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	/* Succeeded: all references to from have been moved to to. */
	return 0;
}

/*
 * Moves the cached copy and active write of object onto fresh for conflict
 * resolution, updating fallback parent/name and clearing replacement state.
 */
int
cl_store_forked(
	struct cl_store *store,
	const char *object,
	const char *fresh,
	const char *parent,
	const char *name)
{
	struct ol_batch *batch;
	struct cl_copy copy_obj;
	struct cl_copy copy_fresh;
	int has_copy_obj;
	uint64_t old_fresh_file;
	char key_obj[OL_DB_KEY_MAX + 1U];
	char key_fresh[OL_DB_KEY_MAX + 1U];
	uint64_t *kw_files;
	size_t kw_count;
	size_t i;
	struct cl_write *updated_writes;
	size_t updated_count;
	int error;

	/* Validates arguments and ignores identity forks. */
	if (store == NULL || object == NULL || object[0] == '\0' ||
	    fresh == NULL || fresh[0] == '\0')
		return EINVAL;
	if (strcmp(object, fresh) == 0)
		return 0;
	error = store_format_kc_key(object, key_obj, sizeof(key_obj));
	if (error == 0)
		error = store_format_kc_key(fresh, key_fresh, sizeof(key_fresh));
	if (error != 0)
		return error;

	/* Reassigns k/c and matching k/w records from object to fresh atomically. */
	(void)pthread_mutex_lock(&store->lock);

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	memset(&copy_obj, 0, sizeof(copy_obj));
	memset(&copy_fresh, 0, sizeof(copy_fresh));
	has_copy_obj = 0;
	old_fresh_file = 0ULL;
	error = store_read_copy_record(store->options.db, object, &copy_obj);
	if (error == 0) {
		char *json;
		size_t json_len;

		has_copy_obj = 1;
		if (store_read_copy_record(store->options.db, fresh, &copy_fresh) == 0)
			old_fresh_file = copy_fresh.file;
		json = NULL;
		json_len = 0U;
		error = cl_copy_store(&copy_obj, &json, &json_len);
		if (error == 0) {
			error = ol_batch_put(batch, key_fresh, json, json_len);
			if (error == 0)
				error = ol_batch_delete(batch, key_obj);
			free(json);
		}
	} else if (error == ENOENT) {
		error = 0;
	}

	kw_files = NULL;
	kw_count = 0U;
	updated_writes = NULL;
	updated_count = 0U;
	if (error == 0)
		error = store_collect_kw_files(store->options.db, &kw_files, &kw_count);
	if (error == 0 && kw_count > 0U) {
		updated_writes = calloc(kw_count, sizeof(*updated_writes));
		if (updated_writes == NULL)
			error = ENOMEM;
	}
	for (i = 0U; error == 0 && i < kw_count; i++) {
		struct cl_write w;

		memset(&w, 0, sizeof(w));
		error = store_read_write_record(store->options.db, kw_files[i], &w);
		if (error != 0)
			break;
		if (strcmp(w.object, object) == 0) {
			free(w.object);
			w.object = strdup(fresh);
			free(w.base);
			w.base = strdup("");
			free(w.replaces);
			w.replaces = strdup("");
			free(w.replaces_version);
			w.replaces_version = strdup("");
			if (w.object == NULL || w.base == NULL ||
			    w.replaces == NULL || w.replaces_version == NULL)
				error = ENOMEM;
			if (error == 0 && parent != NULL) {
				free(w.parent);
				w.parent = strdup(parent);
				if (w.parent == NULL)
					error = ENOMEM;
			}
			if (error == 0 && name != NULL && name[0] != '\0') {
				free(w.name);
				w.name = strdup(name);
				if (w.name == NULL)
					error = ENOMEM;
			}
			if (error == 0) {
				char *json;
				size_t json_len;
				char kw_key[64];

				json = NULL;
				json_len = 0U;
				error = cl_write_store(&w, &json, &json_len);
				if (error == 0) {
					store_format_kw_key(w.file, kw_key, sizeof(kw_key));
					error = ol_batch_put(batch, kw_key, json, json_len);
					free(json);
				}
			}
			if (error == 0)
				updated_writes[updated_count++] = w;
			else
				cl_write_clear(&w);
		} else {
			cl_write_clear(&w);
		}
	}

	if (error == 0)
		error = ol_db_commit(store->options.db, batch);
	ol_batch_free(batch);
	free(kw_files);

	if (error == 0) {
		if (has_copy_obj != 0) {
			store_clear_kc_by_obj_locked(store, object, NULL);
			error = store_set_kc_locked(store, fresh, copy_obj.file, NULL);
			if (old_fresh_file != 0ULL && old_fresh_file != copy_obj.file)
				store_handle_displaced_locked(store, old_fresh_file);
		}
		for (i = 0U; i < updated_count; i++)
			(void)store_set_kw_locked(store, updated_writes[i].file, fresh);
	}
	for (i = 0U; i < updated_count; i++)
		cl_write_clear(&updated_writes[i]);
	free(updated_writes);
	cl_copy_clear(&copy_obj);
	cl_copy_clear(&copy_fresh);

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	/* Succeeded: copy and write state now belong to fresh. */
	return 0;
}

/* Calls fsync or the test fault-injection hook. */
static int
store_sys_fsync(
	int fd)
{
#ifdef CL_STORE_TEST_HOOKS
	return cl_store_test_fsync(fd);
#else
	return fsync(fd);
#endif
}

/* Calls rename or the test fault-injection hook. */
static int
store_sys_rename(
	const char *oldpath,
	const char *newpath)
{
#ifdef CL_STORE_TEST_HOOKS
	return cl_store_test_rename(oldpath, newpath);
#else
	return rename(oldpath, newpath);
#endif
}

/* Calls unlink or the test fault-injection hook. */
static int
store_sys_unlink(
	const char *path)
{
#ifdef CL_STORE_TEST_HOOKS
	return cl_store_test_unlink(path);
#else
	return unlink(path);
#endif
}

/* Creates directory path with 0700 permissions if missing and verifies it is a dir. */
static int
store_ensure_dir(
	const char *path)
{
	struct stat st;

	if (mkdir(path, 0700) == 0)
		return 0;
	if (errno != EEXIST)
		return errno;
	if (stat(path, &st) != 0)
		return errno;
	if (!S_ISDIR(st.st_mode))
		return ENOTDIR;
	return 0;
}

/* Joins dir and name into dst, rejecting paths that exceed room. */
static int
store_join_path(
	char *dst,
	size_t room,
	const char *dir,
	const char *name)
{
	int written;

	written = snprintf(dst, room, "%s/%s", dir, name);
	if (written < 0 || (size_t)written >= room)
		return ENAMETOOLONG;
	return 0;
}

/* Formats a k/c/<object> database key within OL_DB_KEY_MAX. */
static int
store_format_kc_key(
	const char *object,
	char *key,
	size_t room)
{
	size_t len;

	len = strlen(object);
	if (4U + len > OL_DB_KEY_MAX || 4U + len + 1U > room)
		return EMSGSIZE;
	memcpy(key, "k/c/", 4U);
	memcpy(key + 4U, object, len + 1U);
	return 0;
}

/* Formats a zero-padded 20-digit decimal k/w/<file> database key. */
static void
store_format_kw_key(
	uint64_t file,
	char *key,
	size_t room)
{
	(void)snprintf(key, room, "k/w/%020llu", (unsigned long long)file);
}

/* Formats a 16-digit lowercase hex filename for cache/ and edit/. */
static void
store_format_file_name(
	uint64_t file,
	char name[17])
{
	(void)snprintf(name, 17U, "%016llx", (unsigned long long)file);
}

/* Parses an exact 16-digit lowercase hex filename into file_out. */
static int
store_parse_hex16(
	const char *name,
	uint64_t *file_out)
{
	size_t i;
	uint64_t val;
	char ch;
	unsigned nibble;

	*file_out = 0ULL;
	if (name == NULL || strlen(name) != 16U)
		return EINVAL;
	val = 0ULL;
	for (i = 0U; i < 16U; i++) {
		ch = name[i];
		if (ch >= '0' && ch <= '9')
			nibble = (unsigned)(ch - '0');
		else if (ch >= 'a' && ch <= 'f')
			nibble = (unsigned)(ch - 'a') + 10U;
		else
			return EINVAL;
		val = (val << 4) | (uint64_t)nibble;
	}
	if (val == 0ULL)
		return EINVAL;
	*file_out = val;
	return 0;
}

/* Parses a non-empty unsigned decimal integer string into val_out. */
static int
store_parse_dec_u64(
	const char *text,
	size_t len,
	uint64_t *val_out)
{
	size_t i;
	uint64_t val;
	unsigned digit;

	*val_out = 0ULL;
	if (text == NULL || len == 0U)
		return EINVAL;
	val = 0ULL;
	for (i = 0U; i < len; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;
		digit = (unsigned)(text[i] - '0');
		if (val > (UINT64_MAX - (uint64_t)digit) / 10ULL)
			return EOVERFLOW;
		val = val * 10ULL + (uint64_t)digit;
	}
	*val_out = val;
	return 0;
}

/* Builds the full backing file path inside cache/ (in_edit=0) or edit/ (in_edit=1). */
static int
store_file_path(
	const struct cl_store *store,
	int in_edit,
	uint64_t file,
	char *path,
	size_t room)
{
	char name[17];

	store_format_file_name(file, name);
	return store_join_path(path, room, in_edit != 0 ? store->dir_edit : store->dir_cache, name);
}

/* Flushes a directory entry table to disk with fsync. */
static int
store_fsync_dir(
	const char *dir_path)
{
	int dfd;
	int err;

	dfd = open(dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0)
		return errno;
	err = 0;
	if (store_sys_fsync(dfd) != 0)
		err = errno;
	(void)close(dfd);
	return err;
}

/* Returns current wall-clock seconds via options.now or time(NULL). */
static int64_t
store_now(
	const struct cl_store *store)
{
	if (store->options.now != NULL)
		return store->options.now();
	return (int64_t)time(NULL);
}

/* Computes the number of 64 KiB units covering size bytes. */
static uint64_t
store_units_for_size(
	uint64_t size)
{
	uint64_t units;

	units = size / 65536ULL;
	if ((size % 65536ULL) != 0ULL)
		units++;
	return units;
}

/* Mixes a 64-bit file number into a well-distributed bucket hash. */
static uint64_t
store_hash_u64(
	uint64_t value)
{
	value ^= value >> 33;
	value *= 0xff51afd7ed558ccdULL;
	value ^= value >> 33;
	value *= 0xc4ceb9fe1a85ec53ULL;
	value ^= value >> 33;
	return value;
}

/* Computes an FNV-1a 64-bit hash over a NUL-terminated string. */
static uint64_t
store_hash_str(
	const char *text)
{
	uint64_t h;
	const unsigned char *p;

	h = 14695981039346656037ULL;
	for (p = (const unsigned char *)text; *p != 0U; p++) {
		h ^= (uint64_t)(*p);
		h *= 1099511628211ULL;
	}
	return h;
}

/* Allocates initial hash bucket arrays for file and object indices. */
static int
store_init_tables(
	struct cl_store *store)
{
	store->file_bucket_count = STORE_FILE_BUCKETS_INIT;
	store->file_buckets = calloc(store->file_bucket_count, sizeof(*store->file_buckets));
	store->kw_bucket_count = STORE_OBJ_BUCKETS_INIT;
	store->kw_buckets = calloc(store->kw_bucket_count, sizeof(*store->kw_buckets));
	store->kc_bucket_count = STORE_OBJ_BUCKETS_INIT;
	store->kc_buckets = calloc(store->kc_bucket_count, sizeof(*store->kc_buckets));
	if (store->file_buckets == NULL || store->kw_buckets == NULL || store->kc_buckets == NULL)
		return ENOMEM;
	return 0;
}

/* Frees all entries and buckets in the store's in-memory hash indices. */
static void
store_free_tables(
	struct cl_store *store)
{
	size_t i;

	if (store->file_buckets != NULL) {
		for (i = 0U; i < store->file_bucket_count; i++) {
			struct store_file_entry *cur;
			struct store_file_entry *nxt;

			cur = store->file_buckets[i];
			while (cur != NULL) {
				nxt = cur->next;
				free(cur->kc_object);
				free(cur->kw_object);
				free(cur);
				cur = nxt;
			}
		}
		free(store->file_buckets);
		store->file_buckets = NULL;
	}
	if (store->kw_buckets != NULL) {
		for (i = 0U; i < store->kw_bucket_count; i++) {
			struct store_obj_entry *cur;
			struct store_obj_entry *nxt;

			cur = store->kw_buckets[i];
			while (cur != NULL) {
				nxt = cur->next;
				free(cur->object);
				free(cur);
				cur = nxt;
			}
		}
		free(store->kw_buckets);
		store->kw_buckets = NULL;
	}
	if (store->kc_buckets != NULL) {
		for (i = 0U; i < store->kc_bucket_count; i++) {
			struct store_obj_entry *cur;
			struct store_obj_entry *nxt;

			cur = store->kc_buckets[i];
			while (cur != NULL) {
				nxt = cur->next;
				free(cur->object);
				free(cur);
				cur = nxt;
			}
		}
		free(store->kc_buckets);
		store->kc_buckets = NULL;
	}
}

/* Looks up the per-file metadata entry for file under store->lock. */
static struct store_file_entry *
store_file_find_locked(
	const struct cl_store *store,
	uint64_t file)
{
	size_t idx;
	struct store_file_entry *cur;

	idx = (size_t)(store_hash_u64(file) & (uint64_t)(store->file_bucket_count - 1U));
	for (cur = store->file_buckets[idx]; cur != NULL; cur = cur->next) {
		if (cur->file == file)
			return cur;
	}
	return NULL;
}

/* Looks up or inserts the per-file metadata entry for file under store->lock. */
static struct store_file_entry *
store_file_get_or_add_locked(
	struct cl_store *store,
	uint64_t file,
	int *error_out)
{
	struct store_file_entry *found;
	struct store_file_entry *entry;
	size_t idx;

	*error_out = 0;
	found = store_file_find_locked(store, file);
	if (found != NULL)
		return found;

	if ((store->file_entry_count + 1U) * 2U > store->file_bucket_count) {
		size_t new_count;
		struct store_file_entry **new_buckets;
		size_t i;

		new_count = store->file_bucket_count * 2U;
		new_buckets = calloc(new_count, sizeof(*new_buckets));
		if (new_buckets != NULL) {
			for (i = 0U; i < store->file_bucket_count; i++) {
				struct store_file_entry *cur;

				cur = store->file_buckets[i];
				while (cur != NULL) {
					struct store_file_entry *nxt;
					size_t nidx;

					nxt = cur->next;
					nidx = (size_t)(store_hash_u64(cur->file) & (uint64_t)(new_count - 1U));
					cur->next = new_buckets[nidx];
					new_buckets[nidx] = cur;
					cur = nxt;
				}
			}
			free(store->file_buckets);
			store->file_buckets = new_buckets;
			store->file_bucket_count = new_count;
		}
	}

	entry = calloc(1U, sizeof(*entry));
	if (entry == NULL) {
		*error_out = ENOMEM;
		return NULL;
	}
	entry->file = file;
	idx = (size_t)(store_hash_u64(file) & (uint64_t)(store->file_bucket_count - 1U));
	entry->next = store->file_buckets[idx];
	store->file_buckets[idx] = entry;
	store->file_entry_count++;
	return entry;
}

/* Removes a per-file entry when it carries no remaining flags or ownership. */
static void
store_file_prune_locked(
	struct cl_store *store,
	struct store_file_entry *entry)
{
	size_t idx;
	struct store_file_entry **prev;

	if (entry == NULL || entry->hold_count != 0U || entry->displaced != 0 ||
	    entry->move_done != 0 || entry->kc_object != NULL || entry->kw_object != NULL)
		return;
	idx = (size_t)(store_hash_u64(entry->file) & (uint64_t)(store->file_bucket_count - 1U));
	for (prev = &store->file_buckets[idx]; *prev != NULL; prev = &(*prev)->next) {
		if (*prev == entry) {
			*prev = entry->next;
			free(entry);
			store->file_entry_count--;
			return;
		}
	}
}

/* Adds or updates an (object, file) mapping in an object hash table. */
static int
store_obj_table_add(
	struct store_obj_entry ***buckets_ptr,
	size_t *bcount_ptr,
	size_t *ecount_ptr,
	const char *object,
	uint64_t file)
{
	size_t idx;
	struct store_obj_entry *cur;
	struct store_obj_entry *node;

	idx = (size_t)(store_hash_str(object) & (uint64_t)(*bcount_ptr - 1U));
	for (cur = (*buckets_ptr)[idx]; cur != NULL; cur = cur->next) {
		if (cur->file == file && strcmp(cur->object, object) == 0)
			return 0;
	}

	if ((*ecount_ptr + 1U) * 2U > *bcount_ptr) {
		size_t new_count;
		struct store_obj_entry **new_buckets;
		size_t i;

		new_count = (*bcount_ptr) * 2U;
		new_buckets = calloc(new_count, sizeof(*new_buckets));
		if (new_buckets != NULL) {
			for (i = 0U; i < *bcount_ptr; i++) {
				cur = (*buckets_ptr)[i];
				while (cur != NULL) {
					struct store_obj_entry *nxt;
					size_t nidx;

					nxt = cur->next;
					nidx = (size_t)(store_hash_str(cur->object) & (uint64_t)(new_count - 1U));
					cur->next = new_buckets[nidx];
					new_buckets[nidx] = cur;
					cur = nxt;
				}
			}
			free(*buckets_ptr);
			*buckets_ptr = new_buckets;
			*bcount_ptr = new_count;
			idx = (size_t)(store_hash_str(object) & (uint64_t)(*bcount_ptr - 1U));
		}
	}

	node = malloc(sizeof(*node));
	if (node == NULL)
		return ENOMEM;
	node->object = strdup(object);
	if (node->object == NULL) {
		free(node);
		return ENOMEM;
	}
	node->file = file;
	node->next = (*buckets_ptr)[idx];
	(*buckets_ptr)[idx] = node;
	(*ecount_ptr)++;
	return 0;
}

/* Removes an (object, file) mapping from an object hash table. */
static void
store_obj_table_remove(
	struct store_obj_entry **buckets,
	size_t bcount,
	size_t *ecount_ptr,
	const char *object,
	uint64_t file)
{
	size_t idx;
	struct store_obj_entry **prev;

	idx = (size_t)(store_hash_str(object) & (uint64_t)(bcount - 1U));
	for (prev = &buckets[idx]; *prev != NULL; prev = &(*prev)->next) {
		if ((*prev)->file == file && strcmp((*prev)->object, object) == 0) {
			struct store_obj_entry *victim;

			victim = *prev;
			*prev = victim->next;
			free(victim->object);
			free(victim);
			(*ecount_ptr)--;
			return;
		}
	}
}

/* Finds the file number associated with object in an object hash table. */
static uint64_t
store_obj_table_find(
	struct store_obj_entry *const *buckets,
	size_t bcount,
	const char *object)
{
	size_t idx;
	struct store_obj_entry *cur;

	idx = (size_t)(store_hash_str(object) & (uint64_t)(bcount - 1U));
	for (cur = buckets[idx]; cur != NULL; cur = cur->next) {
		if (strcmp(cur->object, object) == 0)
			return cur->file;
	}
	return 0ULL;
}

/* Records k/c/<object> -> file in both indices, returning any previous file. */
static int
store_set_kc_locked(
	struct cl_store *store,
	const char *object,
	uint64_t file,
	uint64_t *old_file_out)
{
	uint64_t old_file;
	struct store_file_entry *fent;
	char *obj_copy;
	int error;

	old_file = store_obj_table_find(store->kc_buckets, store->kc_bucket_count, object);
	if (old_file_out != NULL)
		*old_file_out = old_file;
	if (old_file == file)
		return 0;
	if (old_file != 0ULL)
		store_clear_kc_by_obj_locked(store, object, NULL);

	fent = store_file_get_or_add_locked(store, file, &error);
	if (fent == NULL)
		return error;
	obj_copy = strdup(object);
	if (obj_copy == NULL)
		return ENOMEM;
	error = store_obj_table_add(&store->kc_buckets, &store->kc_bucket_count, &store->kc_entry_count, object, file);
	if (error != 0) {
		free(obj_copy);
		return error;
	}
	free(fent->kc_object);
	fent->kc_object = obj_copy;
	fent->displaced = 0;
	return 0;
}

/* Removes any k/c/ ownership associated with file from in-memory indices. */
static void
store_clear_kc_by_file_locked(
	struct cl_store *store,
	uint64_t file)
{
	struct store_file_entry *fent;

	fent = store_file_find_locked(store, file);
	if (fent == NULL || fent->kc_object == NULL)
		return;
	store_obj_table_remove(store->kc_buckets, store->kc_bucket_count, &store->kc_entry_count, fent->kc_object, file);
	free(fent->kc_object);
	fent->kc_object = NULL;
	store_file_prune_locked(store, fent);
}

/* Removes k/c/ ownership for object from in-memory indices. */
static void
store_clear_kc_by_obj_locked(
	struct cl_store *store,
	const char *object,
	uint64_t *old_file_out)
{
	uint64_t old_file;
	struct store_file_entry *fent;

	old_file = store_obj_table_find(store->kc_buckets, store->kc_bucket_count, object);
	if (old_file_out != NULL)
		*old_file_out = old_file;
	if (old_file == 0ULL)
		return;
	store_obj_table_remove(store->kc_buckets, store->kc_bucket_count, &store->kc_entry_count, object, old_file);
	fent = store_file_find_locked(store, old_file);
	if (fent != NULL && fent->kc_object != NULL && strcmp(fent->kc_object, object) == 0) {
		free(fent->kc_object);
		fent->kc_object = NULL;
		store_file_prune_locked(store, fent);
	}
}

/* Records k/w/<file> -> object in both in-memory indices. */
static int
store_set_kw_locked(
	struct cl_store *store,
	uint64_t file,
	const char *object)
{
	struct store_file_entry *fent;
	char *obj_copy;
	int error;

	fent = store_file_get_or_add_locked(store, file, &error);
	if (fent == NULL)
		return error;
	if (fent->kw_object != NULL) {
		if (strcmp(fent->kw_object, object) == 0)
			return 0;
		store_obj_table_remove(store->kw_buckets, store->kw_bucket_count, &store->kw_entry_count, fent->kw_object, file);
		free(fent->kw_object);
		fent->kw_object = NULL;
	}
	obj_copy = strdup(object);
	if (obj_copy == NULL)
		return ENOMEM;
	error = store_obj_table_add(&store->kw_buckets, &store->kw_bucket_count, &store->kw_entry_count, object, file);
	if (error != 0) {
		free(obj_copy);
		return error;
	}
	fent->kw_object = obj_copy;
	return 0;
}

/* Removes k/w/<file> ownership from in-memory indices. */
static void
store_clear_kw_locked(
	struct cl_store *store,
	uint64_t file)
{
	struct store_file_entry *fent;

	fent = store_file_find_locked(store, file);
	if (fent == NULL || fent->kw_object == NULL)
		return;
	store_obj_table_remove(store->kw_buckets, store->kw_bucket_count, &store->kw_entry_count, fent->kw_object, file);
	free(fent->kw_object);
	fent->kw_object = NULL;
	store_file_prune_locked(store, fent);
}

/* Unlinks or defers deletion of a displaced cache file when unreferenced by k/w. */
static void
store_handle_displaced_locked(
	struct cl_store *store,
	uint64_t old_file)
{
	struct store_file_entry *fent;
	char path[PATH_MAX];
	int error;

	fent = store_file_find_locked(store, old_file);
	if (fent != NULL && (fent->kw_object != NULL || fent->kc_object != NULL))
		return;
	if (fent != NULL && fent->hold_count > 0U) {
		fent->displaced = 1;
		return;
	}
	if (store->recovered == 0) {
		error = 0;
		fent = store_file_get_or_add_locked(store, old_file, &error);
		if (fent != NULL)
			fent->displaced = 1;
		return;
	}
	if (store_file_path(store, 0, old_file, path, sizeof(path)) == 0)
		(void)store_sys_unlink(path);
}

/* Allocates the next monotonic 64-bit file number under store->lock. */
static int
store_alloc_number_locked(
	struct cl_store *store,
	uint64_t *file_out)
{
	if (store->next_seq == 0U)
		return EOVERFLOW;
	*file_out = ((uint64_t)store->start << 32) | (uint64_t)store->next_seq;
	if (store->next_seq == UINT32_MAX)
		store->next_seq = 0U;
	else
		store->next_seq++;
	return 0;
}

/* Reads only directory entry names in dir_path to find the maximum high 32-bit epoch. */
static int
store_scan_dir_max_start(
	const char *dir_path,
	uint32_t *max_start)
{
	DIR *dp;
	struct dirent *de;

	dp = opendir(dir_path);
	if (dp == NULL)
		return errno;
	for (;;) {
		uint64_t num;
		uint32_t hi;

		errno = 0;
		de = readdir(dp);
		if (de == NULL) {
			if (errno != 0) {
				int err;

				err = errno;
				(void)closedir(dp);
				return err;
			}
			break;
		}
		if (store_parse_hex16(de->d_name, &num) == 0) {
			hi = (uint32_t)(num >> 32);
			if (hi > *max_start)
				*max_start = hi;
		}
	}
	(void)closedir(dp);
	return 0;
}

/* Scans k/start and k/w/ keys in db to find the maximum start epoch. */
static int
store_scan_db_max_start(
	struct ol_db *db,
	uint32_t *max_start)
{
	void *raw;
	size_t raw_len;
	uint64_t val;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	int error;

	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, "k/start", &raw, &raw_len);
	if (error == 0) {
		if (store_parse_dec_u64((const char *)raw, raw_len, &val) == 0 && val <= (uint64_t)UINT32_MAX) {
			if ((uint32_t)val > *max_start)
				*max_start = (uint32_t)val;
		}
		free(raw);
	} else if (error != ENOENT) {
		return error;
	}

	has_cursor = 0;
	for (;;) {
		char key[OL_DB_KEY_MAX + 1U];
		uint32_t hi;

		error = ol_db_next(db, "k/w/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
		if (strlen(key) > 4U && store_parse_dec_u64(key + 4U, strlen(key + 4U), &val) == 0) {
			hi = (uint32_t)(val >> 32);
			if (hi > *max_start)
				*max_start = hi;
		}
	}
	return 0;
}

/* Deletes every k/c/ record in batches of 1,000 when opening a damaged db. */
static int
store_purge_damaged_kc(
	struct ol_db *db)
{
	int done;

	done = 0;
	while (done == 0) {
		struct ol_batch *batch;
		char cursor[OL_DB_KEY_MAX + 1U];
		int has_cursor;
		unsigned count;
		int error;

		batch = NULL;
		error = ol_batch_new(&batch);
		if (error != 0)
			return error;
		has_cursor = 0;
		count = 0U;
		while (count < STORE_DAMAGED_BATCH_MAX) {
			char key[OL_DB_KEY_MAX + 1U];

			error = ol_db_next(db, "k/c/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
			if (error == ENOENT) {
				done = 1;
				break;
			}
			if (error != 0) {
				ol_batch_free(batch);
				return error;
			}
			(void)snprintf(cursor, sizeof(cursor), "%s", key);
			has_cursor = 1;
			error = ol_batch_delete(batch, key);
			if (error != 0) {
				ol_batch_free(batch);
				return error;
			}
			count++;
		}
		if (count > 0U) {
			error = ol_db_commit(db, batch);
			CL_STOP("open_damaged_batch");
			if (error != 0) {
				ol_batch_free(batch);
				return error;
			}
		}
		ol_batch_free(batch);
	}
	return 0;
}

/* Loads existing k/c/ and k/w/ table records into the store's memory indices. */
static int
store_load_initial_indices(
	struct cl_store *store)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	int error;

	has_cursor = 0;
	for (;;) {
		char key[OL_DB_KEY_MAX + 1U];
		struct cl_copy copy;

		error = ol_db_next(store->options.db, "k/c/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
		memset(&copy, 0, sizeof(copy));
		if (store_read_copy_record(store->options.db, key + 4U, &copy) == 0) {
			if (copy.file != 0ULL)
				error = store_set_kc_locked(store, key + 4U, copy.file, NULL);
			cl_copy_clear(&copy);
			if (error != 0)
				return error;
		}
	}

	has_cursor = 0;
	for (;;) {
		char key[OL_DB_KEY_MAX + 1U];
		uint64_t file_num;
		struct cl_write w;

		error = ol_db_next(store->options.db, "k/w/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
		if (store_parse_dec_u64(key + 4U, strlen(key + 4U), &file_num) == 0) {
			memset(&w, 0, sizeof(w));
			if (store_read_write_record(store->options.db, file_num, &w) == 0) {
				error = store_set_kw_locked(store, file_num, w.object);
				cl_write_clear(&w);
				if (error != 0)
					return error;
			}
		}
	}
	return 0;
}

/* Reads and decodes k/w/<file> from db into caller-owned write. */
static int
store_read_write_record(
	struct ol_db *db,
	uint64_t file,
	struct cl_write *write)
{
	char key[64];
	void *raw;
	size_t raw_len;
	int error;

	store_format_kw_key(file, key, sizeof(key));
	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, key, &raw, &raw_len);
	if (error != 0)
		return error;
	error = cl_write_read(raw, raw_len, write);
	free(raw);
	return error;
}

/* Reads and decodes k/c/<object> from db into caller-owned copy. */
static int
store_read_copy_record(
	struct ol_db *db,
	const char *object,
	struct cl_copy *copy)
{
	char key[OL_DB_KEY_MAX + 1U];
	void *raw;
	size_t raw_len;
	int error;

	error = store_format_kc_key(object, key, sizeof(key));
	if (error != 0)
		return error;
	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, key, &raw, &raw_len);
	if (error != 0)
		return error;
	error = cl_copy_read(raw, raw_len, copy);
	free(raw);
	return error;
}

/* Duplicates a cl_write record with the supplied boot string, since time, and file. */
static int
store_dup_write(
	const struct cl_write *src,
	const char *boot,
	int64_t since,
	uint64_t file,
	struct cl_write *dst)
{
	memset(dst, 0, sizeof(*dst));
	dst->file = file;
	dst->object = strdup(src->object);
	(void)snprintf(dst->boot, sizeof(dst->boot), "%s", boot);
	dst->base = strdup(src->base != NULL ? src->base : "");
	memcpy(dst->base_sha256, src->base_sha256, sizeof(dst->base_sha256));
	dst->parent = strdup(src->parent);
	dst->name = strdup(src->name);
	dst->replaces = strdup(src->replaces != NULL ? src->replaces : "");
	dst->replaces_version = strdup(src->replaces_version != NULL ? src->replaces_version : "");
	dst->modified = src->modified;
	dst->since = since;
	if (dst->object == NULL || dst->base == NULL || dst->parent == NULL ||
	    dst->name == NULL || dst->replaces == NULL || dst->replaces_version == NULL) {
		cl_write_clear(dst);
		return ENOMEM;
	}
	return 0;
}

/* Duplicates a cl_copy record into caller-owned dst. */
static int
store_dup_copy(
	const struct cl_copy *src,
	struct cl_copy *dst)
{
	uint32_t i;
	int error;

	memset(dst, 0, sizeof(*dst));
	dst->file = src->file;
	dst->size = src->size;
	dst->version = strdup(src->version != NULL ? src->version : "");
	if (dst->version == NULL)
		return ENOMEM;
	memcpy(dst->sha256, src->sha256, sizeof(dst->sha256));
	for (i = 0U; i < src->ranges.count; i++) {
		error = cl_ranges_add(&dst->ranges, src->ranges.list[i].first, src->ranges.list[i].last);
		if (error != 0) {
			cl_copy_clear(dst);
			return error;
		}
	}
	dst->ranges.whole = src->ranges.whole;
	return 0;
}

/* Finishes moving a modified file from cache/ to edit/ and flushes both dirs. */
static int
store_ensure_moved_locked(
	struct cl_store *store,
	uint64_t file)
{
	struct store_file_entry *fent;
	char cache_path[PATH_MAX];
	char edit_path[PATH_MAX];
	struct stat st;
	int error;

	fent = store_file_find_locked(store, file);
	if (fent != NULL && fent->move_done != 0)
		return 0;
	error = store_file_path(store, 1, file, edit_path, sizeof(edit_path));
	if (error == 0)
		error = store_file_path(store, 0, file, cache_path, sizeof(cache_path));
	if (error != 0)
		return error;

	if (lstat(edit_path, &st) != 0) {
		if (errno != ENOENT)
			return errno;
		if (lstat(cache_path, &st) != 0)
			return errno;
		if (st.st_nlink > 1)
			return EBUSY;
		CL_STOP("modify_before_rename");
		if (store_sys_rename(cache_path, edit_path) != 0)
			return errno;
		CL_STOP("modify_after_rename");
	} else if (st.st_nlink > 1) {
		return EBUSY;
	}

	error = store_fsync_dir(store->dir_edit);
	CL_STOP("modify_after_edit_fsync");
	if (error != 0)
		return error;
	error = store_fsync_dir(store->dir_cache);
	CL_STOP("modify_after_cache_fsync");
	if (error != 0)
		return error;

	fent = store_file_get_or_add_locked(store, file, &error);
	if (fent != NULL)
		fent->move_done = 1;
	return error;
}

/* Removes value from a dynamic uint64_t array if present. */
static void
store_remove_u64_item(
	uint64_t *arr,
	size_t *count,
	uint64_t value)
{
	size_t i;

	if (arr == NULL || count == NULL)
		return;
	for (i = 0U; i < *count; i++) {
		if (arr[i] == value) {
			if (i + 1U < *count)
				memmove(&arr[i], &arr[i + 1U], (*count - i - 1U) * sizeof(*arr));
			(*count)--;
			return;
		}
	}
}

/* Collects all file numbers currently keyed under k/w/ in db. */
static int
store_collect_kw_files(
	struct ol_db *db,
	uint64_t **files_out,
	size_t *count_out)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	uint64_t *list;
	size_t count;
	size_t cap;
	int error;

	*files_out = NULL;
	*count_out = 0U;
	list = NULL;
	count = 0U;
	cap = 0U;
	has_cursor = 0;

	for (;;) {
		char key[OL_DB_KEY_MAX + 1U];
		uint64_t file_num;

		error = ol_db_next(db, "k/w/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0) {
			free(list);
			return error;
		}
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
		if (store_parse_dec_u64(key + 4U, strlen(key + 4U), &file_num) == 0) {
			if (count == cap) {
				size_t ncap;
				uint64_t *grown;

				ncap = cap == 0U ? 16U : cap * 2U;
				grown = realloc(list, ncap * sizeof(*grown));
				if (grown == NULL) {
					free(list);
					return ENOMEM;
				}
				list = grown;
				cap = ncap;
			}
			list[count++] = file_num;
		}
	}
	*files_out = list;
	*count_out = count;
	return 0;
}
