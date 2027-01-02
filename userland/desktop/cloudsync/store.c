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
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/tls.h"

#define STORE_DAMAGED_BATCH_MAX		1000U
#define STORE_FILE_BUCKETS_INIT		256U
#define STORE_OBJ_BUCKETS_INIT		256U
#define STORE_RESCUE_CHUNK		65536U
#define STORE_RESCUE_NAMES_MAX		100000U	/* "<number>", "<number> (2)", ... looked at for a free one */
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

/*
 * A copy no program holds and nothing waits to send, which room can be made of.
 */
struct store_room_candidate {
	uint64_t file;
	int64_t mtime_sec;		/* when it was last opened */
	int64_t mtime_nsec;
	uint64_t size;
	uint64_t disk;			/* the bytes it takes on the disk */
};

static int store_sys_fsync(int fd);
static int store_sys_link(const char *oldpath, const char *newpath);
static int store_sys_rename(const char *oldpath, const char *newpath);
static int store_sys_unlink(const char *path);
static int store_sys_statvfs(const char *path, struct statvfs *buf);
static ssize_t store_sys_write(int fd, const void *buf, size_t count);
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
static int store_gen_uuid(char uuid_out[37]);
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
static int store_append_u64_item(uint64_t **arr_ptr, size_t *count_ptr, size_t *cap_ptr, uint64_t value);
static int store_collect_kw_files(struct ol_db *db, uint64_t **files_out, size_t *count_out);
static int store_finish_step1(struct cl_store *store, uint64_t file, struct ol_cancel *cancel, char version[513], char sha256[65], uint64_t *size_out, int64_t *mtime_out);
static int store_finish_prepare_payload(struct cl_store *store, const struct cl_write *w, uint64_t file_size, int64_t file_mtime, const char version[513], const char sha256[65], int waiting, char *target_out, size_t target_room, unsigned *op_out);
static int store_finish_commit_one(struct cl_store *store, uint64_t file, const char *target_obj, uint64_t file_size, const char *version, const char sha256[65]);
static int store_target_at_service(struct ol_db *db, const char *target, int *at_service_out);
static int store_scan_stray_candidates_locked(const struct cl_store *store, uint64_t **files_out, uint64_t **sizes_out, size_t *count_out);
static int store_rescue_one_file(struct cl_store *store, uint64_t file, struct ol_cancel *cancel, int *moved_out);
static int store_rescue_name(const struct cl_store *store, const char *tmp_path, const char *name);
static uint64_t store_statvfs_avail_bytes(const struct statvfs *sv);
static uint64_t store_room_floor_bytes(const struct statvfs *sv);
static int store_room_candidates_locked(const struct cl_store *store, struct store_room_candidate **candidates, size_t *count);
static int store_room_compare(const void *left, const void *right);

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
	struct store_file_entry *fent;
	int error;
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
	struct store_file_entry *fent;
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
	char *json;
	size_t json_len;
	struct cl_write w;
	int touched;
	char kw_key[64];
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
	char *json;
	size_t json_len;
	struct cl_write w;
	char kw_key[64];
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

/*
 * Completes settling an edited file after its final close: hashes without
 * holding locks, checks for unchanged or already-queued bytes, links and adds
 * a queue change, and promotes edit/<file> to cache/<file>.
 */
int
cl_store_finish(
	struct cl_store *store,
	uint64_t file,
	int unused,
	struct ol_cancel *cancel,
	struct cl_store_result *result)
{
	char version[513];
	char sha256[65];
	uint64_t file_size;
	int64_t file_mtime;
	struct cl_write w;
	int has_replaces;
	const char *target;
	int waiting;
	int there;
	char target_obj[1025];
	unsigned made_op;
	char kw_key[64];
	char edit_path[PATH_MAX];
	struct ol_batch *batch;
	struct store_file_entry *fent;
	int error;

	/* Validates arguments and clears the outcome structure. */
	if (result != NULL)
		memset(result, 0, sizeof(*result));
	if (store == NULL || file == 0ULL || result == NULL ||
	    store->options.hash == NULL || store->options.lock == NULL ||
	    store->options.unlock == NULL || store->options.last == NULL ||
	    store->options.add == NULL)
		return EINVAL;

	/* Step 1: ensures file is in edit/, flushes it, and hashes unlocked. */
	memset(version, 0, sizeof(version));
	memset(sha256, 0, sizeof(sha256));
	file_size = 0ULL;
	file_mtime = 0;
	error = store_finish_step1(store, file, cancel, version, sha256, &file_size, &file_mtime);
	if (error != 0)
		return error;

	/* Step 2: takes the account lock and re-reads k/w/<file> from the table. */
	store->options.lock(store->options.context);

	(void)pthread_mutex_lock(&store->lock);
	memset(&w, 0, sizeof(w));
	error = store_read_write_record(store->options.db, file, &w);
	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0) {
		store->options.unlock(store->options.context);
		return error;
	}

	/* Discards unused empty truncation writes while preserving the old copy. */
	if (unused != 0 && file_size == 0ULL) {
		(void)snprintf(result->object, sizeof(result->object), "%s", w.object);
		result->unchanged = 1;
		result->made = 0;

		(void)pthread_mutex_lock(&store->lock);
		store_format_kw_key(file, kw_key, sizeof(kw_key));
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error == 0) {
			error = ol_batch_delete(batch, kw_key);
			if (error == 0)
				error = ol_db_commit(store->options.db, batch);
			ol_batch_free(batch);
		}
		if (error == 0) {
			store_clear_kw_locked(store, file);
			fent = store_file_find_locked(store, file);
			if (fent != NULL) {
				fent->move_done = 0;
				store_file_prune_locked(store, fent);
			}
			store_remove_u64_item(store->unfinished, &store->unfinished_count, file);
			if (store_file_path(store, 1, file, edit_path, sizeof(edit_path)) == 0) {
				(void)store_sys_unlink(edit_path);
				(void)store_fsync_dir(store->dir_edit);
			}
		}
		(void)pthread_mutex_unlock(&store->lock);
		cl_write_clear(&w);
		store->options.unlock(store->options.context);
		return error;
	}

	/* Step 3: drops unchanged edits when SHA-256 matches non-empty base_sha256. */
	has_replaces = (w.replaces != NULL && w.replaces[0] != '\0') ? 1 : 0;
	if (has_replaces == 0 && w.base_sha256[0] != '\0' && strcmp(sha256, w.base_sha256) == 0) {
		(void)snprintf(result->object, sizeof(result->object), "%s", w.object);
		result->unchanged = 1;
		result->made = 0;

		if (w.base != NULL && w.base[0] != '\0') {
			error = store_finish_commit_one(store, file, w.object, file_size, w.base, sha256);
		} else {
			(void)pthread_mutex_lock(&store->lock);
			store_format_kw_key(file, kw_key, sizeof(kw_key));
			batch = NULL;
			error = ol_batch_new(&batch);
			if (error == 0) {
				error = ol_batch_delete(batch, kw_key);
				if (error == 0)
					error = ol_db_commit(store->options.db, batch);
				ol_batch_free(batch);
			}
			if (error == 0) {
				store_clear_kw_locked(store, file);
				fent = store_file_find_locked(store, file);
				if (fent != NULL) {
					fent->move_done = 0;
					store_file_prune_locked(store, fent);
				}
				store_remove_u64_item(store->unfinished, &store->unfinished_count, file);
				if (store_file_path(store, 1, file, edit_path, sizeof(edit_path)) == 0) {
					(void)store_sys_unlink(edit_path);
					(void)store_fsync_dir(store->dir_edit);
				}
			}
			(void)pthread_mutex_unlock(&store->lock);
		}
		cl_write_clear(&w);
		store->options.unlock(store->options.context);
		return error;
	}

	/* Step 4: asks the queue whether identical bytes and path are already queued. */
	target = has_replaces != 0 ? w.replaces : w.object;
	waiting = 0;
	there = 0;
	error = store->options.last(store->options.context, target, &w, sha256, &waiting, &there);
	if (error != 0) {
		cl_write_clear(&w);
		store->options.unlock(store->options.context);
		return error;
	}

	/* Step 5: hard-links payload/<uuid>, flushes payload/, and queues the change. */
	if (there == 0) {
		made_op = 0U;
		error = store_finish_prepare_payload(store, &w, file_size, file_mtime, version, sha256, waiting, target_obj, sizeof(target_obj), &made_op);
		if (error != 0) {
			cl_write_clear(&w);
			store->options.unlock(store->options.context);
			return error;
		}
		(void)snprintf(result->object, sizeof(result->object), "%s", target_obj);
		result->unchanged = 0;
		result->made = (int)made_op;
	} else {
		(void)snprintf(result->object, sizeof(result->object), "%s", target);
		result->unchanged = 0;
		result->made = 0;
	}

	/* Step 6: commits k/w removal and k/c update, then moves edit/<file> to cache/. */
	error = store_finish_commit_one(store, file, result->object, file_size, version, sha256);
	cl_write_clear(&w);
	store->options.unlock(store->options.context);

	if (error != 0)
		return error;

	/* Succeeded: bytes are queued/settled and recorded under cache/. */
	return 0;
}

/*
 * Reconciles k/w/, edit/, and cache/ after mount startup without hashing or
 * copying bytes, classifying unfinished writes and stray edit files.
 */
int
cl_store_recover(
	struct cl_store *store,
	int (*restored)(void *context, const struct cl_write *write, char fresh[64], char name[256]),
	void *context)
{
	struct recover_entry {
		struct cl_write w;
		int in_edit;
		int in_cache;
		struct stat st_edit;
		int deleted;
	};
	uint64_t *kw_files;
	size_t kw_count;
	struct recover_entry *entries;
	size_t i;
	size_t j;
	struct ol_batch *batch;
	size_t missing_count;
	int need_commit;
	DIR *dp;
	struct dirent *de;
	int moved_to_cache;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	char edit_path[PATH_MAX];
	char cache_path[PATH_MAX];
	struct stat st_cache;
	char kw_key[64];
	int dup_smaller;
	int boot_differs;
	int has_base;
	int has_replaces;
	int need_restore;
	char fresh[64];
	char rname[256];
	char *json;
	size_t json_len;
	uint64_t fnum;
	struct store_file_entry *fent;
	char key[OL_DB_KEY_MAX + 1U];
	struct cl_copy copy;
	int error;

	/* Validates handle before starting recovery. */
	if (store == NULL)
		return EINVAL;

	/* Holds store->lock across the fast metadata-only recovery pass. */
	(void)pthread_mutex_lock(&store->lock);

	store->unfinished_count = 0U;
	store->strays_count = 0U;

	kw_files = NULL;
	kw_count = 0U;
	error = store_collect_kw_files(store->options.db, &kw_files, &kw_count);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	entries = NULL;
	if (kw_count > 0U) {
		entries = calloc(kw_count, sizeof(*entries));
		if (entries == NULL) {
			free(kw_files);
			(void)pthread_mutex_unlock(&store->lock);
			return ENOMEM;
		}
	}

	/* Loads each k/w/ record and checks edit/ and cache/ presence via lstat. */
	for (i = 0U; i < kw_count; i++) {
		error = store_read_write_record(store->options.db, kw_files[i], &entries[i].w);
		if (error == 0)
			error = store_file_path(store, 1, kw_files[i], edit_path, sizeof(edit_path));
		if (error == 0)
			error = store_file_path(store, 0, kw_files[i], cache_path, sizeof(cache_path));
		if (error != 0)
			break;
		if (lstat(edit_path, &entries[i].st_edit) == 0) {
			entries[i].in_edit = 1;
		} else if (errno != ENOENT) {
			error = errno;
			break;
		}
		if (entries[i].in_edit == 0) {
			if (lstat(cache_path, &st_cache) == 0)
				entries[i].in_cache = 1;
			else if (errno != ENOENT) {
				error = errno;
				break;
			}
		}
	}
	free(kw_files);

	/* Pass 1 (rows 1 and 2): deletes k/w/ entries whose file is absent from edit/. */
	missing_count = 0U;
	need_commit = 0;
	batch = NULL;
	if (error == 0)
		error = ol_batch_new(&batch);
	for (i = 0U; error == 0 && i < kw_count; i++) {
		if (entries[i].in_edit != 0)
			continue;
		store_format_kw_key(entries[i].w.file, kw_key, sizeof(kw_key));
		error = ol_batch_delete(batch, kw_key);
		if (error != 0)
			break;
		entries[i].deleted = 1;
		need_commit = 1;
		if (entries[i].in_cache == 0)
			missing_count++;
	}
	if (error == 0 && need_commit != 0)
		error = ol_db_commit(store->options.db, batch);
	ol_batch_free(batch);
	if (error == 0) {
		for (i = 0U; i < kw_count; i++) {
			if (entries[i].deleted != 0)
				store_clear_kw_locked(store, entries[i].w.file);
		}
		if (missing_count > 0U)
			syslog(LOG_WARNING, "cloudsync: removed %zu missing active write record(s)", missing_count);
	}

	/* Pass 2 (rows 3-8): classifies surviving edit/ k/w/ records. */
	batch = NULL;
	need_commit = 0;
	if (error == 0)
		error = ol_batch_new(&batch);
	for (i = 0U; error == 0 && i < kw_count; i++) {
		if (entries[i].deleted != 0)
			continue;

		dup_smaller = 0;
		for (j = 0U; j < kw_count; j++) {
			if (j == i || entries[j].deleted != 0)
				continue;
			if (strcmp(entries[j].w.object, entries[i].w.object) == 0 &&
			    entries[j].w.file > entries[i].w.file) {
				dup_smaller = 1;
				break;
			}
		}

		boot_differs = (strcmp(entries[i].w.boot, store->options.boot) != 0) ? 1 : 0;
		has_base = (entries[i].w.base != NULL && entries[i].w.base[0] != '\0') ? 1 : 0;
		has_replaces = (entries[i].w.replaces != NULL && entries[i].w.replaces[0] != '\0') ? 1 : 0;

		need_restore = 0;
		if (dup_smaller != 0) {
			need_restore = 1;
		} else if (entries[i].st_edit.st_nlink > 1) {
			error = store_append_u64_item(&store->unfinished, &store->unfinished_count, &store->unfinished_cap, entries[i].w.file);
		} else if (entries[i].st_edit.st_size == 0 &&
			   (has_base != 0 || (boot_differs != 0 && has_replaces != 0))) {
			store_format_kw_key(entries[i].w.file, kw_key, sizeof(kw_key));
			error = ol_batch_delete(batch, kw_key);
			if (error == 0) {
				entries[i].deleted = 1;
				need_commit = 1;
			}
		} else if (boot_differs == 0) {
			error = store_append_u64_item(&store->unfinished, &store->unfinished_count, &store->unfinished_cap, entries[i].w.file);
		} else if (has_base == 0 && has_replaces == 0) {
			error = store_append_u64_item(&store->unfinished, &store->unfinished_count, &store->unfinished_cap, entries[i].w.file);
		} else {
			need_restore = 1;
		}

		if (error == 0 && need_restore != 0) {
			if (restored == NULL) {
				error = EINVAL;
				break;
			}
			memset(fresh, 0, sizeof(fresh));
			memset(rname, 0, sizeof(rname));
			error = restored(context, &entries[i].w, fresh, rname);
			if (error == 0 && (fresh[0] == '\0' || rname[0] == '\0'))
				error = EINVAL;
			if (error == 0) {
				free(entries[i].w.object);
				entries[i].w.object = strdup(fresh);
				free(entries[i].w.name);
				entries[i].w.name = strdup(rname);
				free(entries[i].w.base);
				entries[i].w.base = strdup("");
				free(entries[i].w.replaces);
				entries[i].w.replaces = strdup("");
				free(entries[i].w.replaces_version);
				entries[i].w.replaces_version = strdup("");
				(void)snprintf(entries[i].w.boot, sizeof(entries[i].w.boot), "%s", store->options.boot);
				if (entries[i].w.object == NULL || entries[i].w.name == NULL ||
				    entries[i].w.base == NULL || entries[i].w.replaces == NULL ||
				    entries[i].w.replaces_version == NULL)
					error = ENOMEM;
			}
			if (error == 0) {
				json = NULL;
				json_len = 0U;
				error = cl_write_store(&entries[i].w, &json, &json_len);
				if (error == 0) {
					store_format_kw_key(entries[i].w.file, kw_key, sizeof(kw_key));
					error = ol_batch_put(batch, kw_key, json, json_len);
					free(json);
					if (error == 0)
						need_commit = 1;
				}
			}
			if (error == 0)
				error = store_append_u64_item(&store->unfinished, &store->unfinished_count, &store->unfinished_cap, entries[i].w.file);
		}
	}
	if (error == 0 && need_commit != 0)
		error = ol_db_commit(store->options.db, batch);
	ol_batch_free(batch);
	CL_STOP("recover_after_kw");

	if (error == 0) {
		for (i = 0U; i < kw_count; i++) {
			if (entries[i].deleted != 0) {
				store_clear_kw_locked(store, entries[i].w.file);
				if (store_file_path(store, 1, entries[i].w.file, edit_path, sizeof(edit_path)) == 0)
					(void)store_sys_unlink(edit_path);
			} else {
				error = store_set_kw_locked(store, entries[i].w.file, entries[i].w.object);
				if (error != 0)
					break;
			}
		}
	}
	for (i = 0U; i < kw_count; i++)
		cl_write_clear(&entries[i].w);
	free(entries);

	/* Pass 3a: moves k/c-backed files out of edit/, collects unreferenced strays. */
	moved_to_cache = 0;
	if (error == 0) {
		dp = opendir(store->dir_edit);
		if (dp == NULL) {
			error = errno;
		} else {
			for (;;) {
				errno = 0;
				de = readdir(dp);
				if (de == NULL) {
					if (errno != 0)
						error = errno;
					break;
				}
				if (store_parse_hex16(de->d_name, &fnum) != 0)
					continue;
				fent = store_file_find_locked(store, fnum);
				if (fent != NULL && fent->kw_object != NULL)
					continue;
				if (fent != NULL && fent->kc_object != NULL) {
					if (store_file_path(store, 1, fnum, edit_path, sizeof(edit_path)) == 0 &&
					    store_file_path(store, 0, fnum, cache_path, sizeof(cache_path)) == 0) {
						if (store_sys_rename(edit_path, cache_path) == 0)
							moved_to_cache = 1;
						else {
							error = errno;
							break;
						}
					}
				} else {
					error = store_append_u64_item(&store->strays, &store->strays_count, &store->strays_cap, fnum);
					if (error != 0)
						break;
				}
			}
			(void)closedir(dp);
		}
	}
	if (error == 0 && moved_to_cache != 0) {
		error = store_fsync_dir(store->dir_edit);
		if (error == 0)
			error = store_fsync_dir(store->dir_cache);
	}

	/* Pass 3b: removes cache/ files no longer referenced by any k/c/ record. */
	if (error == 0) {
		dp = opendir(store->dir_cache);
		if (dp == NULL) {
			error = errno;
		} else {
			for (;;) {
				errno = 0;
				de = readdir(dp);
				if (de == NULL) {
					if (errno != 0)
						error = errno;
					break;
				}
				if (store_parse_hex16(de->d_name, &fnum) != 0)
					continue;
				fent = store_file_find_locked(store, fnum);
				if (fent == NULL || fent->kc_object == NULL) {
					if (store_file_path(store, 0, fnum, cache_path, sizeof(cache_path)) == 0)
						(void)store_sys_unlink(cache_path);
				}
			}
			(void)closedir(dp);
		}
	}

	/* Pass 3c: removes k/c/ records whose backing file is missing from cache/. */
	if (error == 0) {
		batch = NULL;
		need_commit = 0;
		error = ol_batch_new(&batch);
		has_cursor = 0;
		while (error == 0) {
			error = ol_db_next(store->options.db, "k/c/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
			if (error == ENOENT) {
				error = 0;
				break;
			}
			if (error != 0)
				break;
			(void)snprintf(cursor, sizeof(cursor), "%s", key);
			has_cursor = 1;
			memset(&copy, 0, sizeof(copy));
			if (store_read_copy_record(store->options.db, key + 4U, &copy) == 0) {
				if (copy.file == 0ULL ||
				    store_file_path(store, 0, copy.file, cache_path, sizeof(cache_path)) != 0 ||
				    lstat(cache_path, &st_cache) != 0) {
					error = ol_batch_delete(batch, key);
					if (error == 0) {
						store_clear_kc_by_obj_locked(store, key + 4U, NULL);
						need_commit = 1;
					}
				}
				cl_copy_clear(&copy);
			}
		}
		if (error == 0 && need_commit != 0)
			error = ol_db_commit(store->options.db, batch);
		ol_batch_free(batch);
	}

	if (error == 0)
		store->recovered = 1;

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;

	/* Succeeded: in-memory unfinished and strays lists are populated. */
	return 0;
}

/*
 * Returns the next unheld recovered write file number to finish, or ENOENT.
 */
int
cl_store_unfinished(
	struct cl_store *store,
	uint64_t *file)
{
	size_t i;
	uint64_t cand;
	struct store_file_entry *fent;

	/* Validates outputs before reading the recovered queue. */
	if (file == NULL)
		return EINVAL;
	*file = 0ULL;
	if (store == NULL)
		return EINVAL;

	/* Pops the first unheld file still backed by k/w/. */
	(void)pthread_mutex_lock(&store->lock);

	for (i = 0U; i < store->unfinished_count; i++) {
		cand = store->unfinished[i];
		fent = store_file_find_locked(store, cand);
		if (fent == NULL || fent->kw_object == NULL) {
			store_remove_u64_item(store->unfinished, &store->unfinished_count, cand);
			i--;
			continue;
		}
		if (fent->hold_count > 0U)
			continue;
		store_remove_u64_item(store->unfinished, &store->unfinished_count, cand);
		*file = cand;
		(void)pthread_mutex_unlock(&store->lock);
		return 0;
	}

	(void)pthread_mutex_unlock(&store->lock);

	/* None left to finish now. */
	return ENOENT;
}

/*
 * Enumerates stray files in edit/ that belong to no k/w/ or k/c/ record.
 */
int
cl_store_strays(
	struct cl_store *store,
	size_t *at,
	uint64_t *file,
	uint64_t *size)
{
	size_t i;
	uint64_t *files;
	uint64_t *sizes;
	size_t count;
	uint64_t cand;
	struct store_file_entry *fent;
	char edit_path[PATH_MAX];
	struct stat st;
	int error;

	/* Validates arguments and clears outputs. */
	if (file != NULL)
		*file = 0ULL;
	if (size != NULL)
		*size = 0ULL;
	if (store == NULL || at == NULL || file == NULL || size == NULL)
		return EINVAL;

	(void)pthread_mutex_lock(&store->lock);

	/* After recovery, returns surviving entries from the recovered stray list. */
	if (store->recovered != 0) {
		for (i = *at; i < store->strays_count; i++) {
			cand = store->strays[i];
			fent = store_file_find_locked(store, cand);
			if (fent != NULL && (fent->kw_object != NULL || fent->kc_object != NULL))
				continue;
			if (store_file_path(store, 1, cand, edit_path, sizeof(edit_path)) != 0 ||
			    lstat(edit_path, &st) != 0 || !S_ISREG(st.st_mode))
				continue;
			*file = cand;
			*size = (uint64_t)st.st_size;
			*at = i + 1U;
			(void)pthread_mutex_unlock(&store->lock);
			return 0;
		}
		*at = i;
		(void)pthread_mutex_unlock(&store->lock);
		return ENOENT;
	}

	/* Before recovery, inspects edit/ directly against the store indices. */
	files = NULL;
	sizes = NULL;
	count = 0U;
	error = store_scan_stray_candidates_locked(store, &files, &sizes, &count);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	if (*at >= count) {
		free(files);
		free(sizes);
		(void)pthread_mutex_unlock(&store->lock);
		return ENOENT;
	}
	*file = files[*at];
	*size = sizes[*at];
	(*at)++;
	free(files);
	free(sizes);

	(void)pthread_mutex_unlock(&store->lock);

	/* Succeeded: returned one stray file and its byte length. */
	return 0;
}

/*
 * Opens a stray edit/ backing file read-only for inspection or external copy.
 */
int
cl_store_open_stray(
	struct cl_store *store,
	uint64_t file,
	int *descriptor)
{
	struct store_file_entry *fent;
	char edit_path[PATH_MAX];
	int fd;
	int error;

	/* Validates arguments and initializes descriptor. */
	if (descriptor != NULL)
		*descriptor = -1;
	if (store == NULL || file == 0ULL || descriptor == NULL)
		return EINVAL;

	/* Confirms file has neither k/w/ nor k/c/ ownership before opening. */
	(void)pthread_mutex_lock(&store->lock);

	fent = store_file_find_locked(store, file);
	if (fent != NULL && (fent->kw_object != NULL || fent->kc_object != NULL)) {
		(void)pthread_mutex_unlock(&store->lock);
		return ENOENT;
	}
	error = store_file_path(store, 1, file, edit_path, sizeof(edit_path));
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	fd = open(edit_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		error = errno;
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	(void)pthread_mutex_unlock(&store->lock);

	*descriptor = fd;
	return 0;
}

/*
 * Copies recovered stray files into the rescue directory via temp->fsync->
 * re-read verification->a free name, deleting each edit/ source only then.
 *
 * The directory is shared: another account of the same service gives the same
 * file numbers, and the user keeps files there.  Nothing in it is replaced.
 */
int
cl_store_rescue(
	struct cl_store *store,
	struct ol_cancel *cancel,
	unsigned *moved)
{
	uint64_t *snapshot;
	size_t snap_count;
	size_t i;
	int last_error;
	int did_move;
	int error;
	if (moved != NULL)
		*moved = 0U;
	if (store == NULL || moved == NULL || store->rescue == NULL || store->rescue[0] == '\0')
		return EINVAL;

	/* Ensures the destination rescue directory exists with 0700 mode. */
	error = store_ensure_dir(store->rescue);
	if (error != 0)
		return error;

	/* Snapshots the stray list under lock so copying runs without holding locks. */
	(void)pthread_mutex_lock(&store->lock);

	snapshot = NULL;
	snap_count = store->strays_count;
	if (snap_count > 0U) {
		snapshot = malloc(snap_count * sizeof(*snapshot));
		if (snapshot == NULL) {
			(void)pthread_mutex_unlock(&store->lock);
			return ENOMEM;
		}
		memcpy(snapshot, store->strays, snap_count * sizeof(*snapshot));
	}

	(void)pthread_mutex_unlock(&store->lock);

	/* Moves each stray individually, preserving any file that fails to copy. */
	last_error = 0;
	for (i = 0U; i < snap_count; i++) {
		if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
			free(snapshot);
			return ECANCELED;
		}
		did_move = 0;
		error = store_rescue_one_file(store, snapshot[i], cancel, &did_move);
		if (did_move != 0)
			(*moved)++;
		if (error == ECANCELED) {
			free(snapshot);
			return ECANCELED;
		}
		if (error != 0)
			last_error = error;
	}
	free(snapshot);

	if (last_error != 0)
		return last_error;

	/* Succeeded: all recovered strays have been rescued safely. */
	return 0;
}

/*
 * The bytes a download may take: what is free now and what the unused copies
 * would free, above what stays free.  0 when even that is short.
 */
int
cl_store_room(
	struct cl_store *store,
	uint64_t *bytes)
{
	struct statvfs sv;
	struct store_room_candidate *candidates;
	size_t count;
	size_t at;
	uint64_t available;
	uint64_t floor_bytes;
	int error;

	/* Refuses missing arguments. */
	if (store == NULL || bytes == NULL)
		return EINVAL;
	*bytes = 0ULL;
	error = store_sys_statvfs(store->dir_cache, &sv);
	if (error != 0)
		return errno;
	available = store_statvfs_avail_bytes(&sv);
	floor_bytes = store_room_floor_bytes(&sv);

	/* The unused copies count once the store knows which they are. */
	(void)pthread_mutex_lock(&store->lock);

	error = 0;
	candidates = NULL;
	count = 0U;
	if (store->recovered != 0)
		error = store_room_candidates_locked(store, &candidates, &count);

	(void)pthread_mutex_unlock(&store->lock);

	if (error != 0)
		return error;
	for (at = 0U; at < count; at++) {
		if (candidates[at].disk > UINT64_MAX - available)
			available = UINT64_MAX;
		else
			available += candidates[at].disk;
	}
	free(candidates);
	if (available > floor_bytes)
		*bytes = available - floor_bytes;

	/* Succeeded: counted. */
	return 0;
}

/*
 * The copies room can be made of, sorted by when they were last opened and then
 * by number, in one block the caller frees.  Called with store->lock held.
 */
static int
store_room_candidates_locked(
	const struct cl_store *store,
	struct store_room_candidate **candidates,
	size_t *count)
{
	struct store_room_candidate *cands;
	struct store_room_candidate *grown;
	struct store_file_entry *fent;
	struct dirent *de;
	struct stat st;
	DIR *dp;
	char cache_path[PATH_MAX];
	size_t cand_count;
	size_t cand_cap;
	size_t ncap;
	uint64_t fnum;
	int error;

	*candidates = NULL;
	*count = 0U;
	cands = NULL;
	cand_count = 0U;
	cand_cap = 0U;
	error = 0;

	/* Every unheld, unshared, not written file of cache/. */
	dp = opendir(store->dir_cache);
	if (dp == NULL)
		return errno;
	for (;;) {
		errno = 0;
		de = readdir(dp);
		if (de == NULL) {
			if (errno != 0)
				error = errno;
			break;
		}
		if (store_parse_hex16(de->d_name, &fnum) != 0)
			continue;
		fent = store_file_find_locked(store, fnum);
		if (fent != NULL && (fent->hold_count > 0U || fent->kw_object != NULL))
			continue;
		if (store_file_path(store, 0, fnum, cache_path, sizeof(cache_path)) != 0)
			continue;
		if (lstat(cache_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink > 1)
			continue;
		if (cand_count == cand_cap) {
			ncap = cand_cap == 0U ? 32U : cand_cap * 2U;
			grown = realloc(cands, ncap * sizeof(*grown));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			cands = grown;
			cand_cap = ncap;
		}
		cands[cand_count].file = fnum;
		cands[cand_count].mtime_sec = (int64_t)st.st_mtim.tv_sec;
		cands[cand_count].mtime_nsec = (int64_t)st.st_mtim.tv_nsec;
		cands[cand_count].size = (uint64_t)st.st_size;
		cands[cand_count].disk = (uint64_t)st.st_blocks * 512ULL;
		cand_count++;
	}
	(void)closedir(dp);
	if (error != 0) {
		free(cands);
		return error;
	}

	/* The oldest opened first. */
	if (cand_count > 1U)
		qsort(cands, cand_count, sizeof(*cands), store_room_compare);
	*candidates = cands;
	*count = cand_count;

	/* Succeeded: listed. */
	return 0;
}

/* The order copies go in: the oldest opened first, then the lower number. */
static int
store_room_compare(
	const void *left,
	const void *right)
{
	const struct store_room_candidate *one;
	const struct store_room_candidate *two;

	one = left;
	two = right;
	if (one->mtime_sec != two->mtime_sec)
		return one->mtime_sec < two->mtime_sec ? -1 : 1;
	if (one->mtime_nsec != two->mtime_nsec)
		return one->mtime_nsec < two->mtime_nsec ? -1 : 1;
	if (one->file != two->file)
		return one->file < two->file ? -1 : 1;
	return 0;
}

/*
 * Evicts oldest unheld, unshared cache/ files until free space meets the
 * dynamic floor plus bytes, never touching edit/ or payload/.
 */
int
cl_store_make_room(
	struct cl_store *store,
	uint64_t bytes,
	uint64_t *freed)
{
	struct statvfs sv;
	uint64_t avail;
	uint64_t floor_bytes;
	uint64_t need;
	uint64_t shortfall;
	uint64_t total_freed;
	struct store_room_candidate *cands;
	size_t cand_count;
	size_t i;
	struct store_file_entry *fent;
	char cache_path[PATH_MAX];
	struct stat st;
	char kc_key[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;
	int error;
	if (freed != NULL)
		*freed = 0ULL;
	if (store == NULL)
		return EINVAL;

	/* Checks whether available space already covers the floor plus bytes. */
	if (store_sys_statvfs(store->dir_cache, &sv) != 0)
		return errno;
	avail = store_statvfs_avail_bytes(&sv);
	floor_bytes = store_room_floor_bytes(&sv);
	if (bytes > UINT64_MAX - floor_bytes)
		need = UINT64_MAX;
	else
		need = floor_bytes + bytes;
	if (avail >= need)
		return 0;
	shortfall = need - avail;

	/* Never deletes cache/ files before cl_store_recover has completed. */
	(void)pthread_mutex_lock(&store->lock);
	if (store->recovered == 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return ENOSPC;
	}

	/* The unused copies, the oldest opened first. */
	error = store_room_candidates_locked(store, &cands, &cand_count);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Evicts candidates in order: commit k/c/ deletion first, then unlink. */
	total_freed = 0ULL;
	for (i = 0U; i < cand_count; i++) {
		if (total_freed >= shortfall)
			break;
		fent = store_file_find_locked(store, cands[i].file);
		if (fent != NULL && (fent->hold_count > 0U || fent->kw_object != NULL))
			continue;
		if (store_file_path(store, 0, cands[i].file, cache_path, sizeof(cache_path)) != 0)
			continue;
		if (lstat(cache_path, &st) != 0 || st.st_nlink > 1)
			continue;

		if (fent != NULL && fent->kc_object != NULL) {

			error = store_format_kc_key(fent->kc_object, kc_key, sizeof(kc_key));
			if (error != 0)
				break;
			batch = NULL;
			error = ol_batch_new(&batch);
			if (error == 0) {
				error = ol_batch_delete(batch, kc_key);
				if (error == 0)
					error = ol_db_commit(store->options.db, batch);
				ol_batch_free(batch);
			}
			if (error != 0)
				break;
			store_clear_kc_by_file_locked(store, cands[i].file);
		}
		if (store_sys_unlink(cache_path) != 0 && errno != ENOENT) {
			error = errno;
			break;
		}
		total_freed += cands[i].size;
		if (store_sys_statvfs(store->dir_cache, &sv) == 0 &&
		    store_statvfs_avail_bytes(&sv) >= need)
			break;
	}
	free(cands);

	(void)pthread_mutex_unlock(&store->lock);

	if (freed != NULL)
		*freed = total_freed;
	if (error != 0)
		return error;

	/* Reports ENOSPC if space still falls short after evicting all eligible files. */
	if (total_freed < shortfall &&
	    store_sys_statvfs(store->dir_cache, &sv) == 0 &&
	    store_statvfs_avail_bytes(&sv) < need)
		return ENOSPC;

	/* Succeeded: required room is available or freed. */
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

/* Calls link or the test fault-injection hook. */
static int
store_sys_link(
	const char *oldpath,
	const char *newpath)
{
#ifdef CL_STORE_TEST_HOOKS
	return cl_store_test_link(oldpath, newpath);
#else
	return link(oldpath, newpath);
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
	struct store_file_entry *fcur;
	struct store_file_entry *fnxt;
	struct store_obj_entry *ocur;
	struct store_obj_entry *onxt;

	if (store->file_buckets != NULL) {
		for (i = 0U; i < store->file_bucket_count; i++) {
			fcur = store->file_buckets[i];
			while (fcur != NULL) {
				fnxt = fcur->next;
				free(fcur->kc_object);
				free(fcur->kw_object);
				free(fcur);
				fcur = fnxt;
			}
		}
		free(store->file_buckets);
		store->file_buckets = NULL;
	}
	if (store->kw_buckets != NULL) {
		for (i = 0U; i < store->kw_bucket_count; i++) {
			ocur = store->kw_buckets[i];
			while (ocur != NULL) {
				onxt = ocur->next;
				free(ocur->object);
				free(ocur);
				ocur = onxt;
			}
		}
		free(store->kw_buckets);
		store->kw_buckets = NULL;
	}
	if (store->kc_buckets != NULL) {
		for (i = 0U; i < store->kc_bucket_count; i++) {
			ocur = store->kc_buckets[i];
			while (ocur != NULL) {
				onxt = ocur->next;
				free(ocur->object);
				free(ocur);
				ocur = onxt;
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
	size_t new_count;
	struct store_file_entry **new_buckets;
	size_t i;
	struct store_file_entry *cur;
	struct store_file_entry *nxt;
	size_t nidx;

	*error_out = 0;
	found = store_file_find_locked(store, file);
	if (found != NULL)
		return found;

	if ((store->file_entry_count + 1U) * 2U > store->file_bucket_count) {
		new_count = store->file_bucket_count * 2U;
		new_buckets = calloc(new_count, sizeof(*new_buckets));
		if (new_buckets != NULL) {
			for (i = 0U; i < store->file_bucket_count; i++) {
				cur = store->file_buckets[i];
				while (cur != NULL) {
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
	size_t new_count;
	struct store_obj_entry **new_buckets;
	size_t i;
	struct store_obj_entry *nxt;
	size_t nidx;

	idx = (size_t)(store_hash_str(object) & (uint64_t)(*bcount_ptr - 1U));
	for (cur = (*buckets_ptr)[idx]; cur != NULL; cur = cur->next) {
		if (cur->file == file && strcmp(cur->object, object) == 0)
			return 0;
	}

	if ((*ecount_ptr + 1U) * 2U > *bcount_ptr) {
		new_count = (*bcount_ptr) * 2U;
		new_buckets = calloc(new_count, sizeof(*new_buckets));
		if (new_buckets != NULL) {
			for (i = 0U; i < *bcount_ptr; i++) {
				cur = (*buckets_ptr)[i];
				while (cur != NULL) {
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
	struct store_obj_entry *victim;

	idx = (size_t)(store_hash_str(object) & (uint64_t)(bcount - 1U));
	for (prev = &buckets[idx]; *prev != NULL; prev = &(*prev)->next) {
		if ((*prev)->file == file && strcmp((*prev)->object, object) == 0) {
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
	uint64_t num;
	uint32_t hi;
	int err;

	dp = opendir(dir_path);
	if (dp == NULL)
		return errno;
	for (;;) {
		errno = 0;
		de = readdir(dp);
		if (de == NULL) {
			if (errno != 0) {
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
	char key[OL_DB_KEY_MAX + 1U];
	uint32_t hi;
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
	struct ol_batch *batch;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	unsigned count;
	char key[OL_DB_KEY_MAX + 1U];
	int error;

	done = 0;
	while (done == 0) {
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error != 0)
			return error;
		has_cursor = 0;
		count = 0U;
		while (count < STORE_DAMAGED_BATCH_MAX) {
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
	char key[OL_DB_KEY_MAX + 1U];
	struct cl_copy copy;
	uint64_t file_num;
	struct cl_write w;
	int error;

	has_cursor = 0;
	for (;;) {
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
	char key[OL_DB_KEY_MAX + 1U];
	uint64_t file_num;
	size_t ncap;
	uint64_t *grown;
	int error;

	*files_out = NULL;
	*count_out = 0U;
	list = NULL;
	count = 0U;
	cap = 0U;
	has_cursor = 0;

	for (;;) {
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

/* Calls statvfs or the test fault-injection hook. */
static int
store_sys_statvfs(
	const char *path,
	struct statvfs *buf)
{
#ifdef CL_STORE_TEST_HOOKS
	return cl_store_test_statvfs(path, buf);
#else
	return statvfs(path, buf);
#endif
}

/* Calls write or the test fault-injection hook. */
static ssize_t
store_sys_write(
	int fd,
	const void *buf,
	size_t count)
{
#ifdef CL_STORE_TEST_HOOKS
	return cl_store_test_write(fd, buf, count);
#else
	return write(fd, buf, count);
#endif
}

/* Generates a random lowercase version-4 UUID string. */
static int
store_gen_uuid(
	char uuid_out[37])
{
	unsigned char rnd[16];
	size_t done;
	ssize_t got;

	done = 0U;
	while (done < sizeof(rnd)) {
		got = getrandom(rnd + done, sizeof(rnd) - done, 0U);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		done += (size_t)got;
	}
	rnd[6] = (unsigned char)((rnd[6] & 0x0fU) | 0x40U);
	rnd[8] = (unsigned char)((rnd[8] & 0x3fU) | 0x80U);
	(void)snprintf(uuid_out, 37U,
		       "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		       rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7],
		       rnd[8], rnd[9], rnd[10], rnd[11], rnd[12], rnd[13], rnd[14], rnd[15]);
	return 0;
}

/* Appends value to a growable uint64_t array when not already present. */
static int
store_append_u64_item(
	uint64_t **arr_ptr,
	size_t *count_ptr,
	size_t *cap_ptr,
	uint64_t value)
{
	size_t i;
	size_t ncap;
	uint64_t *grown;

	for (i = 0U; i < *count_ptr; i++) {
		if ((*arr_ptr)[i] == value)
			return 0;
	}
	if (*count_ptr == *cap_ptr) {
		ncap = *cap_ptr == 0U ? 16U : (*cap_ptr) * 2U;
		grown = realloc(*arr_ptr, ncap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*arr_ptr = grown;
		*cap_ptr = ncap;
	}
	(*arr_ptr)[(*count_ptr)++] = value;
	return 0;
}

/* Runs finish step 1 unlocked: completes move, flushes file, and computes hashes. */
static int
store_finish_step1(
	struct cl_store *store,
	uint64_t file,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	uint64_t *size_out,
	int64_t *mtime_out)
{
	struct cl_write w;
	char edit_path[PATH_MAX];
	int fd;
	struct stat st;
	int hash_err;
	int error;

	/* Verifies k/w/<file> exists, finishes any pending modify move, and opens edit/. */
	(void)pthread_mutex_lock(&store->lock);

	memset(&w, 0, sizeof(w));
	error = store_read_write_record(store->options.db, file, &w);
	cl_write_clear(&w);
	if (error == 0)
		error = store_ensure_moved_locked(store, file);
	if (error == 0)
		error = store_file_path(store, 1, file, edit_path, sizeof(edit_path));
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}
	fd = open(edit_path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		error = errno;
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	(void)pthread_mutex_unlock(&store->lock);

	/* Checks cancellation, flushes the backing file, and inspects size and mtime. */
	if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
		(void)close(fd);
		return ECANCELED;
	}
	CL_STOP("finish_before_fsync");
	if (store_sys_fsync(fd) != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	if (fstat(fd, &st) != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	*size_out = (uint64_t)st.st_size;
	*mtime_out = (int64_t)st.st_mtime;

	/* Computes both service version hash and SHA-256 in a single unlocked read. */
	if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
		(void)close(fd);
		return ECANCELED;
	}
	CL_STOP("finish_before_hash");
	hash_err = 0;
	store->options.hash(fd, *size_out, cancel, version, sha256, &hash_err);
	(void)close(fd);
	if (hash_err != 0)
		return hash_err;
	if (cancel != NULL && ol_cancel_is_set(cancel) != 0)
		return ECANCELED;
	CL_STOP("finish_after_hash");
	return 0;
}

/* Reports whether target currently has a live i/drive/<target> entry in db. */
static int
store_target_at_service(
	struct ol_db *db,
	const char *target,
	int *at_service_out)
{
	char item_key[OL_DB_KEY_MAX + 1U];
	void *val;
	size_t val_len;
	int gone;
	int error;

	*at_service_out = 0;
	error = ol_key(item_key, sizeof(item_key), "drive", target);
	if (error == EMSGSIZE)
		return 0;
	if (error != 0)
		return error;
	val = NULL;
	val_len = 0U;
	gone = 0;
	error = ol_item_get(db, item_key, &val, &val_len, &gone);
	free(val);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	if (gone == 0)
		*at_service_out = 1;
	return 0;
}

/* Runs finish step 5 under the account lock: links payload/<uuid>, flushes, and adds op. */
static int
store_finish_prepare_payload(
	struct cl_store *store,
	const struct cl_write *w,
	uint64_t file_size,
	int64_t file_mtime,
	const char version[513],
	const char sha256[65],
	int waiting,
	char *target_out,
	size_t target_room,
	unsigned *op_out)
{
	char uuid[37];
	char edit_path[PATH_MAX];
	char pay_path[PATH_MAX];
	int has_replaces;
	int has_base;
	const char *target;
	int at_service;
	const char *target_obj;
	const char *add_base;
	struct cl_edit edit;
	int error;

	*op_out = 0U;
	target_out[0] = '\0';

	error = store_file_path(store, 1, w->file, edit_path, sizeof(edit_path));
	if (error == 0)
		error = store_gen_uuid(uuid);
	if (error == 0)
		error = store_join_path(pay_path, sizeof(pay_path), store->dir_payload, uuid);
	if (error != 0)
		return error;

	/* Hard-links edit/<file> into payload/<uuid> and flushes payload/. */
	CL_STOP("finish_before_link");
	if (store_sys_link(edit_path, pay_path) != 0)
		return errno;
	CL_STOP("finish_after_link");
	error = store_fsync_dir(store->dir_payload);
	CL_STOP("finish_after_payload_fsync");
	if (error != 0) {
		(void)store_sys_unlink(pay_path);
		return error;
	}

	/* Determines operation kind, target object, base version, and fallback names. */
	has_replaces = (w->replaces != NULL && w->replaces[0] != '\0') ? 1 : 0;
	has_base = (w->base != NULL && w->base[0] != '\0') ? 1 : 0;
	target = has_replaces != 0 ? w->replaces : w->object;
	at_service = 0;
	error = store_target_at_service(store->options.db, target, &at_service);
	if (error != 0) {
		(void)store_sys_unlink(pay_path);
		return error;
	}

	memset(&edit, 0, sizeof(edit));
	if (has_replaces != 0) {
		if (at_service != 0 || waiting != 0) {
			target_obj = w->replaces;
			edit.op = CL_CONTENT;
			add_base = w->replaces_version != NULL ? w->replaces_version : "";
			edit.parent = w->parent;
			edit.name = w->name;
		} else if (has_base == 0) {
			target_obj = w->object;
			edit.op = CL_MAKE;
			add_base = "";
			edit.parent = w->parent;
			edit.name = w->name;
		} else {
			target_obj = w->replaces;
			edit.op = CL_CONTENT;
			add_base = w->replaces_version != NULL ? w->replaces_version : "";
			edit.parent = w->parent;
			edit.name = w->name;
		}
	} else {
		target_obj = w->object;
		if (has_base != 0) {
			edit.op = CL_CONTENT;
			add_base = w->base;
			if (at_service == 0 && waiting == 0) {
				edit.parent = w->parent;
				edit.name = w->name;
			}
		} else if (at_service != 0 || waiting != 0) {
			edit.op = CL_CONTENT;
			add_base = "";
		} else {
			edit.op = CL_MAKE;
			add_base = "";
			edit.parent = w->parent;
			edit.name = w->name;
		}
	}
	edit.version = (char *)version;
	edit.modified = (w->modified >= 0) ? w->modified : file_mtime;

	/* Adds the change into the upload queue and unlinks payload/<uuid> on error. */
	CL_STOP("finish_before_add");
	error = store->options.add(store->options.context, target_obj, &edit, add_base, uuid, file_size, sha256);
	CL_STOP("finish_after_add");
	if (error != 0) {
		(void)store_sys_unlink(pay_path);
		return error;
	}

	(void)snprintf(target_out, target_room, "%s", target_obj);
	*op_out = edit.op;
	return 0;
}

/* Runs finish step 6: commits k/w removal and k/c update, then renames to cache/. */
static int
store_finish_commit_one(
	struct cl_store *store,
	uint64_t file,
	const char *target_obj,
	uint64_t file_size,
	const char *version,
	const char sha256[65])
{
	char kw_key[64];
	char kc_key[OL_DB_KEY_MAX + 1U];
	char edit_path[PATH_MAX];
	char cache_path[PATH_MAX];
	struct cl_copy copy;
	uint64_t units;
	char *json;
	size_t json_len;
	struct ol_batch *batch;
	uint64_t old_file;
	struct store_file_entry *fent;
	int error;

	error = store_format_kc_key(target_obj, kc_key, sizeof(kc_key));
	if (error != 0)
		return error;
	error = store_file_path(store, 1, file, edit_path, sizeof(edit_path));
	if (error == 0)
		error = store_file_path(store, 0, file, cache_path, sizeof(cache_path));
	if (error != 0)
		return error;

	/* Builds the full-range cl_copy record for k/c/<target_obj>. */
	memset(&copy, 0, sizeof(copy));
	copy.file = file;
	copy.size = file_size;
	copy.version = strdup(version != NULL ? version : "");
	if (copy.version == NULL)
		return ENOMEM;
	memcpy(copy.sha256, sha256, 65U);
	units = store_units_for_size(file_size);
	if (units > 0ULL) {
		error = cl_ranges_add(&copy.ranges, 0ULL, units);
		if (error != 0) {
			cl_copy_clear(&copy);
			return error;
		}
	}
	copy.ranges.whole = 1U;

	json = NULL;
	json_len = 0U;
	error = cl_copy_store(&copy, &json, &json_len);
	cl_copy_clear(&copy);
	if (error != 0)
		return error;

	(void)pthread_mutex_lock(&store->lock);

	/* Commits k/w/<file> deletion and k/c/<target_obj> update atomically. */
	store_format_kw_key(file, kw_key, sizeof(kw_key));
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error == 0) {
		error = ol_batch_delete(batch, kw_key);
		if (error == 0)
			error = ol_batch_put(batch, kc_key, json, json_len);
		if (error == 0) {
			CL_STOP("finish_before_commit");
			error = ol_db_commit(store->options.db, batch);
			CL_STOP("finish_after_commit");
		}
		ol_batch_free(batch);
	}
	free(json);
	if (error != 0) {
		(void)pthread_mutex_unlock(&store->lock);
		return error;
	}

	/* Updates memory indices before renaming edit/<file> to cache/<file>. */
	store_clear_kw_locked(store, file);
	fent = store_file_find_locked(store, file);
	if (fent != NULL)
		fent->move_done = 0;
	store_remove_u64_item(store->unfinished, &store->unfinished_count, file);
	old_file = 0ULL;
	error = store_set_kc_locked(store, target_obj, file, &old_file);
	if (error == 0 && old_file != 0ULL && old_file != file)
		store_handle_displaced_locked(store, old_file);

	if (error == 0) {
		CL_STOP("finish_before_rename");
		if (store_sys_rename(edit_path, cache_path) != 0)
			error = errno;
		CL_STOP("finish_after_rename");
	}
	if (error == 0)
		error = store_fsync_dir(store->dir_edit);
	if (error == 0)
		error = store_fsync_dir(store->dir_cache);

	(void)pthread_mutex_unlock(&store->lock);
	return error;
}

/* Scans edit/ before recovery for files without k/w or k/c, sorted by number. */
static int
store_scan_stray_candidates_locked(
	const struct cl_store *store,
	uint64_t **files_out,
	uint64_t **sizes_out,
	size_t *count_out)
{
	DIR *dp;
	struct dirent *de;
	uint64_t *files;
	uint64_t *sizes;
	size_t count;
	size_t cap;
	size_t i;
	size_t j;
	uint64_t fnum;
	struct store_file_entry *fent;
	char edit_path[PATH_MAX];
	struct stat st;
	size_t ncap;
	uint64_t *nf;
	uint64_t *ns;
	uint64_t kf;
	uint64_t ks;
	int error;

	*files_out = NULL;
	*sizes_out = NULL;
	*count_out = 0U;
	files = NULL;
	sizes = NULL;
	count = 0U;
	cap = 0U;
	error = 0;

	dp = opendir(store->dir_edit);
	if (dp == NULL)
		return errno;
	for (;;) {
		errno = 0;
		de = readdir(dp);
		if (de == NULL) {
			if (errno != 0)
				error = errno;
			break;
		}
		if (store_parse_hex16(de->d_name, &fnum) != 0)
			continue;
		fent = store_file_find_locked(store, fnum);
		if (fent != NULL && (fent->kw_object != NULL || fent->kc_object != NULL))
			continue;
		if (store_file_path(store, 1, fnum, edit_path, sizeof(edit_path)) != 0)
			continue;
		if (lstat(edit_path, &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		if (count == cap) {
			ncap = cap == 0U ? 16U : cap * 2U;
			nf = realloc(files, ncap * sizeof(*nf));
			if (nf == NULL) {
				error = ENOMEM;
				break;
			}
			files = nf;
			ns = realloc(sizes, ncap * sizeof(*ns));
			if (ns == NULL) {
				error = ENOMEM;
				break;
			}
			sizes = ns;
			cap = ncap;
		}
		files[count] = fnum;
		sizes[count] = (uint64_t)st.st_size;
		count++;
	}
	(void)closedir(dp);
	if (error != 0) {
		free(files);
		free(sizes);
		return error;
	}

	for (i = 1U; i < count; i++) {
		kf = files[i];
		ks = sizes[i];
		j = i;
		while (j > 0U && files[j - 1U] > kf) {
			files[j] = files[j - 1U];
			sizes[j] = sizes[j - 1U];
			j--;
		}
		files[j] = kf;
		sizes[j] = ks;
	}

	*files_out = files;
	*sizes_out = sizes;
	*count_out = count;
	return 0;
}

/* Copies one stray file, verifies its bytes, names it rescue/<16hex>, then unlinks edit/. */
static int
store_rescue_one_file(
	struct cl_store *store,
	uint64_t file,
	struct ol_cancel *cancel,
	int *moved_out)
{
	char name[17];
	char tmp_name[NAME_MAX + 1U];
	char edit_path[PATH_MAX];
	char tmp_path[PATH_MAX];
	const char *account;
	unsigned char *buf_src;
	unsigned char *buf_dst;
	int src_fd;
	int tmp_fd;
	int dst_fd;
	struct store_file_entry *fent;
	int still_stray;
	ssize_t got;
	size_t off;
	ssize_t put;
	ssize_t sgot;
	ssize_t dgot;
	size_t total_d;
	ssize_t extra;
	int error;

	*moved_out = 0;

	/* Re-checks under lock that file is still an unowned stray in edit/. */
	(void)pthread_mutex_lock(&store->lock);
	fent = store_file_find_locked(store, file);
	still_stray = (fent == NULL || (fent->kw_object == NULL && fent->kc_object == NULL)) ? 1 : 0;
	error = store_file_path(store, 1, file, edit_path, sizeof(edit_path));
	(void)pthread_mutex_unlock(&store->lock);
	if (error != 0)
		return error;
	if (still_stray == 0)
		return 0;

	/*
	 * The temporary name carries the account's own (its directory's), so that
	 * one left by a stopped daemon is made anew and another account's, which
	 * may be under way for the same number, is not touched.
	 */
	store_format_file_name(file, name);
	account = strrchr(store->directory, '/');
	account = account != NULL ? account + 1 : store->directory;
	(void)snprintf(tmp_name, sizeof(tmp_name), ".tmp.%s.%s", name, account);
	error = store_join_path(tmp_path, sizeof(tmp_path), store->rescue, tmp_name);
	if (error != 0)
		return error;

	buf_src = malloc(STORE_RESCUE_CHUNK);
	buf_dst = malloc(STORE_RESCUE_CHUNK);
	if (buf_src == NULL || buf_dst == NULL) {
		free(buf_src);
		free(buf_dst);
		return ENOMEM;
	}

	src_fd = open(edit_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (src_fd < 0) {
		error = errno;
		free(buf_src);
		free(buf_dst);
		if (error == ENOENT) {
			(void)pthread_mutex_lock(&store->lock);
			store_remove_u64_item(store->strays, &store->strays_count, file);
			(void)pthread_mutex_unlock(&store->lock);
			return 0;
		}
		return error;
	}

	tmp_fd = open(tmp_path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (tmp_fd < 0 && errno == EEXIST) {
		(void)store_sys_unlink(tmp_path);
		tmp_fd = open(tmp_path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	}
	if (tmp_fd < 0) {
		error = errno;
		(void)close(src_fd);
		free(buf_src);
		free(buf_dst);
		return error;
	}

	/* Streams bytes in chunks while watching cancellation. */
	error = 0;
	for (;;) {
		if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
			error = ECANCELED;
			break;
		}
		got = read(src_fd, buf_src, STORE_RESCUE_CHUNK);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}
		if (got == 0)
			break;
		off = 0U;
		while (off < (size_t)got) {
			put = store_sys_write(tmp_fd, buf_src + off, (size_t)got - off);
			if (put < 0) {
				if (errno == EINTR)
					continue;
				error = errno;
				break;
			}
			off += (size_t)put;
		}
		if (error != 0)
			break;
	}

	/* Flushes the temp file. */
	if (error == 0 && store_sys_fsync(tmp_fd) != 0)
		error = errno;
	(void)close(tmp_fd);
	if (error != 0) {
		(void)store_sys_unlink(tmp_path);
		(void)close(src_fd);
		free(buf_src);
		free(buf_dst);
		return error;
	}

	/* Re-reads the temp file and compares byte-for-byte with edit/<file>. */
	dst_fd = open(tmp_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (dst_fd < 0) {
		error = errno;
		(void)store_sys_unlink(tmp_path);
		(void)close(src_fd);
		free(buf_src);
		free(buf_dst);
		return error;
	}
	if (lseek(src_fd, 0, SEEK_SET) < 0) {
		error = errno;
	} else {
		for (;;) {
			if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
				error = ECANCELED;
				break;
			}
			sgot = read(src_fd, buf_src, STORE_RESCUE_CHUNK);
			if (sgot < 0) {
				if (errno == EINTR)
					continue;
				error = errno;
				break;
			}
			total_d = 0U;
			while (total_d < (size_t)sgot) {
				dgot = read(dst_fd, buf_dst + total_d, (size_t)sgot - total_d);
				if (dgot < 0) {
					if (errno == EINTR)
						continue;
					error = errno;
					break;
				}
				if (dgot == 0) {
					error = EIO;
					break;
				}
				total_d += (size_t)dgot;
			}
			if (error != 0)
				break;
			if (sgot == 0) {
				extra = read(dst_fd, buf_dst, 1U);
				if (extra != 0)
					error = (extra < 0) ? errno : EIO;
				break;
			}
			if (memcmp(buf_src, buf_dst, (size_t)sgot) != 0) {
				error = EIO;
				break;
			}
		}
	}
	(void)close(dst_fd);
	(void)close(src_fd);
	free(buf_src);
	free(buf_dst);

	/* Gives the verified copy its name; without one, edit/<file> stays for a later try. */
	if (error == 0)
		error = store_rescue_name(store, tmp_path, name);
	if (error != 0) {
		(void)store_sys_unlink(tmp_path);
		return error;
	}

	/* Deletes the original edit/<file> only after verified rescue on disk. */
	(void)pthread_mutex_lock(&store->lock);
	fent = store_file_find_locked(store, file);
	if (fent == NULL || (fent->kw_object == NULL && fent->kc_object == NULL)) {
		if (store_sys_unlink(edit_path) == 0 || errno == ENOENT) {
			(void)store_fsync_dir(store->dir_edit);
			store_remove_u64_item(store->strays, &store->strays_count, file);
			*moved_out = 1;
		} else {
			error = errno;
		}
	}
	(void)pthread_mutex_unlock(&store->lock);
	return error;
}

/*
 * Moves a verified copy to the first free of rescue/<name>, "<name> (2)", ...
 * and flushes the directory.  A taken name is refused by the call that would
 * take it, never looked at first, so nothing is replaced whoever makes it.
 */
static int
store_rescue_name(
	const struct cl_store *store,
	const char *tmp_path,
	const char *name)
{
	char free_name[32];
	char dst_path[PATH_MAX];
	unsigned number;
	int error;

	/* Tries one name after another while the only trouble is that it is taken. */
	error = EEXIST;
	for (number = 1U; error == EEXIST && number <= STORE_RESCUE_NAMES_MAX; number++) {
		(void)snprintf(free_name, sizeof(free_name), "%s", name);
		if (number > 1U)
			(void)snprintf(free_name, sizeof(free_name), "%s (%u)", name, number);
		error = store_join_path(dst_path, sizeof(dst_path), store->rescue, free_name);
		if (error != 0)
			return error;
		if (store_sys_link(tmp_path, dst_path) != 0)
			error = errno;
#ifdef RENAME_NOREPLACE
		/* A file system without hard links: the rename that refuses a taken name. */
		if (error != 0 && error != EEXIST) {
			error = 0;
			if (renameat2(AT_FDCWD, tmp_path, AT_FDCWD, dst_path, RENAME_NOREPLACE) != 0)
				error = errno;
		}
#endif
	}
	if (error != 0)
		return error;

	/* The name must outlast a power cut before edit/<file> goes; else it is taken back. */
	error = store_fsync_dir(store->rescue);
	if (error != 0) {
		(void)store_sys_unlink(dst_path);
		return error;
	}

	/* Succeeded: the temporary name, when a link was made, is no longer needed. */
	(void)store_sys_unlink(tmp_path);
	return 0;
}

/* Computes available bytes from a statvfs snapshot without 64-bit overflow. */
static uint64_t
store_statvfs_avail_bytes(
	const struct statvfs *sv)
{
	uint64_t unit;
	uint64_t blocks;

	unit = sv->f_frsize > 0UL ? (uint64_t)sv->f_frsize : (uint64_t)sv->f_bsize;
	blocks = (uint64_t)sv->f_bavail;
	if (unit == 0ULL || blocks == 0ULL)
		return 0ULL;
	if (blocks > UINT64_MAX / unit)
		return UINT64_MAX;
	return blocks * unit;
}

/* Computes max(2 GiB, min(20 GiB, 10% of total filesystem size)). */
static uint64_t
store_room_floor_bytes(
	const struct statvfs *sv)
{
	uint64_t unit;
	uint64_t blocks;
	uint64_t total;
	uint64_t floor_bytes;

	unit = sv->f_frsize > 0UL ? (uint64_t)sv->f_frsize : (uint64_t)sv->f_bsize;
	blocks = (uint64_t)sv->f_blocks;
	if (unit == 0ULL || blocks == 0ULL)
		return STORE_ROOM_MIN;
	if (blocks > UINT64_MAX / unit)
		total = UINT64_MAX;
	else
		total = blocks * unit;
	floor_bytes = total / 10ULL;
	if (floor_bytes > STORE_ROOM_MAX)
		floor_bytes = STORE_ROOM_MAX;
	if (floor_bytes < STORE_ROOM_MIN)
		floor_bytes = STORE_ROOM_MIN;
	return floor_bytes;
}
