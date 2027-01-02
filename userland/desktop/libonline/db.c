/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Append-only durable key-value store (db.h).
 *
 * The file starts with two identical 16-byte header copies carrying the magic
 * "OLDB0001" and an 8-byte per-file random nonce.  Every commit verifies the
 * on-disk file size, appends one frame whose CRC-32 covers the nonce, payload
 * length, strictly increasing serial number and payload bytes, calls fsync,
 * and then updates both the in-memory sorted key index and any open watchers
 * under the same writer lock.  Writer open checks the format version before
 * touching any file, refuses newer format versions with ENOTSUP, always
 * flushes the file and directory on a clean open, and persists damage across
 * reopens in "<path>.damaged" until ol_db_damage_done clears it.  Compaction
 * re-verifies every existing frame's CRC before rewriting live keys in sorted
 * order into "<path>.new" within the file size ceiling, flushes the new file,
 * renames it over the original, and flushes the directory.
 *
 * The index holds no allocation per key: the keys of one index sit one after
 * another in a single buffer, and an entry names its key by the 32-bit position
 * there, so an entry is 16 bytes.  The bytes of a key no entry names any more
 * stay where they are until they are more than half of the buffer and more than
 * DB_KEYS_PACK_MIN, when the live keys are copied into a new buffer.  Every
 * allocation a commit or a refresh needs, the room for new keys included, is
 * taken before anything changes.
 */

#include "userland/desktop/libonline/db.h"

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
#include <time.h>
#include <unistd.h>

/* On-disk header layout: two 16-byte copies of magic plus 8-byte nonce. */
#define DB_HEADER_MAGIC_LEN	8U
#define DB_NONCE_LEN		8U
#define DB_HEADER_COPY_LEN	(DB_HEADER_MAGIC_LEN + DB_NONCE_LEN)
#define DB_HEADER_LEN		(2U * DB_HEADER_COPY_LEN)

/* Frame header and record header sizes and magic value. */
#define DB_FRAME_MAGIC		0x4d52464fU
#define DB_FRAME_HEADER_LEN	24U
#define DB_RECORD_HEADER_LEN	8U

/* Record operation codes stored in the payload. */
#define DB_OP_PUT		1U
#define DB_OP_DELETE		2U

/* Compaction threshold, target frame size and backup retention limits. */
#ifndef DB_COMPACT_MIN_SIZE
#define DB_COMPACT_MIN_SIZE	(4U * 1024U * 1024U)
#endif
#ifndef DB_COMPACT_FRAME_TARGET
#define DB_COMPACT_FRAME_TARGET	(1024U * 1024U)
#endif
#define DB_BAD_KEEP_MAX		3U

/* IEEE 802.3 CRC-32 reflected polynomial and streaming buffer size. */
#define DB_CRC32_POLY		0xedb88320U
#define DB_IO_CHUNK		65536U

/* Maximum decimal suffix tries when two backups fall in the same second. */
#define DB_BAD_SUFFIX_MAX	1000U

/* The smallest key buffer, and the dead bytes below which it is never packed. */
#define DB_KEYS_SIZE_MIN	4096U
#define DB_KEYS_PACK_MIN	65536U

/* The bytes a key takes in a key buffer besides its own: its length and a NUL. */
#define DB_KEY_LENGTH_LEN	2U
#define DB_KEY_EXTRA		3U

/* Per-watch pending limits before coalescing into a full-table rescan. */
#define DB_WATCH_KEYS_MAX	20000U
#define DB_WATCH_BYTES_MAX	(4U * 1024U * 1024U)

/*
 * The keys of an index one after another: each is two bytes of length, the key,
 * a NUL.
 *
 * A position in the buffer names a key.  The buffer moves when it grows, so a
 * pointer into it is good only until the next reserve or pack.
 */
struct db_keys {
	char *bytes;
	size_t used;
	size_t size;
	size_t waste;	/* bytes of keys that no entry names any more */
};

/*
 * One live entry kept in the handle's sorted in-memory index.
 *
 * Values are never held in memory; val_offset points directly to the value
 * bytes inside the currently open file descriptor, and key_at is where the key
 * is in the index's buffer.
 */
struct db_entry {
	uint64_t val_offset;
	uint32_t key_at;
	uint32_t val_len;
};

/*
 * The live entries of one table by key, with the keys they name.
 *
 * A handle holds one, and an open or a refresh builds one aside before it
 * publishes it.
 */
struct db_index {
	struct db_entry *entries;
	size_t count;
	struct db_keys keys;
};

/*
 * One pending put or delete accumulated inside an uncommitted batch.
 *
 * order records insertion sequence so that when the same key is modified more
 * than once in one batch, the later operation wins.
 */
struct db_batch_item {
	unsigned op;
	char *key;
	uint16_t key_len;
	unsigned char *value;
	uint32_t val_len;
	size_t order;
};

/*
 * A caller-owned batch of puts and deletes to be committed as one frame.
 *
 * Not shared across threads without external synchronization; ol_db_commit
 * treats it as read-only.
 */
struct ol_batch {
	struct db_batch_item *items;
	size_t count;
	size_t capacity;
	size_t payload_bytes;
};

/*
 * One record decoded during file open or incremental refresh before sorting.
 *
 * order increases across all frames in file order so a single sort and scan
 * yields the final state of every key.
 */
struct db_load_rec {
	const char *key;	/* set just before sorting: the keys move while loading */
	uint32_t key_at;
	uint64_t val_offset;
	uint64_t order;
	uint32_t val_len;
	uint16_t key_len;
	unsigned op;
};

/*
 * Growable list of decoded records gathered while reading one or more frames.
 *
 * Owns the keys of its records until the buffer transfers to the live index.
 */
struct db_load_list {
	struct db_load_rec *items;
	size_t count;
	size_t capacity;
	uint64_t next_order;
	struct db_keys keys;
};

/*
 * One backup file entry found in the parent directory while pruning old copies.
 *
 * Sorted newest-first by timestamp and optional same-second collision suffix.
 */
struct db_bad_entry {
	char *name;
	int64_t sec;
	unsigned sub;
};

/*
 * Per-watcher queue of distinct keys committed since the previous take.
 *
 * Protected by lock, which is strictly inner to ol_db.lock so take, wait and
 * stop never touch the database lock.  keys holds NUL-terminated copies whose
 * ownership transfers directly to ol_db_changes on take without allocating;
 * buckets is an open-addressed hash table storing (index + 1) into keys for
 * O(1) deduplication.  broken is set when the owning handle enters permanent
 * EIO state so ol_db_watch_wait wakes and returns EIO without taking db->lock.
 */
struct ol_db_watch {
	struct ol_db *db;
	struct ol_db_watch *next;
	struct ol_db_watch *prev;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	char **keys;
	size_t key_count;
	size_t key_cap;
	size_t key_bytes;
	size_t *buckets;
	size_t bucket_cap;
	uint64_t serial;
	int all;
	int has_changes;
	int stopped;
	int broken;
};

/*
 * An open database handle, safe for concurrent use across threads.
 *
 * lock protects every mutable field and keeps fd open while pread runs.
 * broken becomes 1 after an fsync or ftruncate failure on a writer handle,
 * after which operations fail with EIO until the handle is reopened.
 * watches lists open ol_db_watch instances linked under lock.
 */
struct ol_db {
	pthread_rwlock_t lock;
	int fd;
	unsigned flags;
	int broken;
	int has_header;
	unsigned char nonce[DB_NONCE_LEN];
	dev_t dev;
	ino_t ino;
	uint64_t file_size;
	uint64_t read_offset;
	uint64_t serial;
	uint64_t live_bytes;
	uint64_t compact_retry_at;
	char *path;
	char *dir_path;
	char *base_name;
	struct db_index index;
	struct ol_db_watch *watches;
};

/*
 * The 8-byte ASCII magic stored at the start of both copies of the file header.
 *
 * Constant after compile time; requires no synchronization.
 */
static const unsigned char db_header_magic[DB_HEADER_MAGIC_LEN] = {
	'O', 'L', 'D', 'B', '0', '0', '0', '1'
};

/*
 * One-time initialization guard for db_crc32_tables.
 *
 * Protected by pthread_once so concurrent threads opening or committing files
 * at process startup populate the lookup tables once safely.
 */
static pthread_once_t db_crc32_once = PTHREAD_ONCE_INIT;

/*
 * Slice-by-8 IEEE 802.3 CRC-32 lookup tables (reflected polynomial 0xedb88320).
 *
 * Populated once by db_crc32_init under db_crc32_once and read-only for the
 * remainder of the process lifetime.
 */
static uint32_t db_crc32_tables[8][256];

#ifdef OL_DB_TEST_HOOKS
extern ssize_t ol_db_test_pwrite(int fd, const void *buf, size_t count, off_t offset);
extern int ol_db_test_fsync(int fd);
extern int ol_db_test_ftruncate(int fd, off_t length);
extern int ol_db_test_rename(const char *old_path, const char *new_path);
extern void ol_db_test_compact_stage(int stage);
uint32_t ol_db_test_crc32_update(uint32_t crc, const unsigned char *data, size_t length);
#endif

#ifdef OL_DB_TEST_OPEN_HOOK
extern int ol_db_test_open(const char *path, int flags, mode_t mode);
#endif

#ifdef OL_DB_TEST_PACK_HOOK
/* Told of a pack about to be made; nonzero refuses it as a lack of memory would. */
extern int ol_db_test_pack(size_t used, size_t waste);
#endif

static int db_sys_open(const char *path, int flags, mode_t mode);
static ssize_t db_sys_pwrite(int fd, const void *buf, size_t count, off_t offset);
static int db_sys_fsync(int fd);
static int db_sys_ftruncate(int fd, off_t length);
static int db_sys_rename(const char *old_path, const char *new_path);
static void db_compact_hook(int stage);
static uint16_t db_get16(const unsigned char *bytes);
static uint32_t db_get32(const unsigned char *bytes);
static uint64_t db_get64(const unsigned char *bytes);
static void db_put16(unsigned char *bytes, uint16_t value);
static void db_put32(unsigned char *bytes, uint32_t value);
static void db_put64(unsigned char *bytes, uint64_t value);
static void db_crc32_init(void);
static uint32_t db_crc32_update(uint32_t crc, const unsigned char *data, size_t length);
static uint32_t db_frame_crc(const unsigned char nonce[DB_NONCE_LEN], const unsigned char hdr[DB_FRAME_HEADER_LEN], const unsigned char *payload, size_t payload_len);
static int db_random_bytes(unsigned char *buf, size_t length);
static int db_key_valid(const unsigned char *data, size_t length);
static int db_key_cmp(const char *a, size_t a_len, const char *b, size_t b_len);
static int db_pread_all(int fd, void *buf, size_t count, uint64_t offset);
static int db_pwrite_all(int fd, const void *buf, size_t count, uint64_t offset);
static int db_fsync_dir(const char *dir_path);
static int db_split_path(const char *path, char **dir_out, char **base_out);
static char *db_join_suffix(const char *prefix, const char *suffix);
static void db_build_header(unsigned char header[DB_HEADER_LEN], const unsigned char nonce[DB_NONCE_LEN]);
static int db_bytes_all_zero(const unsigned char *bytes, size_t length);
static int db_is_version_magic(const unsigned char magic[DB_HEADER_MAGIC_LEN]);
static int db_header_is_newer_version(const unsigned char *bytes, size_t length);
static int db_header_is_truncated_prefix(const unsigned char *bytes, size_t length);
static int db_check_damaged_marker(const struct ol_db *db, int *exists_out);
static int db_create_damaged_marker(const struct ol_db *db);
static void db_index_clear(struct db_index *index);
static void db_index_pack(struct db_index *index);
static const char *db_index_key(const struct db_index *index, size_t at, size_t *length);
static const char *db_keys_read(const struct db_keys *keys, uint32_t at, size_t *length);
static int db_keys_reserve(struct db_keys *keys, size_t more);
static uint32_t db_keys_push(struct db_keys *keys, const char *key, size_t length);
static void db_load_list_point(struct db_load_list *list);
static void db_load_list_free(struct db_load_list *list);
static int db_load_list_push(struct db_load_list *list, unsigned op, const unsigned char *key, uint16_t key_len, uint64_t val_offset, uint32_t val_len);
static int db_load_rec_cmp(const void *a, const void *b);
static int db_batch_ptr_cmp(const void *a, const void *b);
static int db_bad_entry_cmp(const void *a, const void *b);
static int db_validate_payload(const unsigned char *payload, size_t payload_len);
static int db_decode_frame_into(const unsigned char *payload, size_t payload_len, uint64_t payload_offset, struct db_load_list *list);
static int db_read_valid_frame(int fd, uint64_t pos, uint64_t file_size, const unsigned char nonce[DB_NONCE_LEN], uint64_t min_serial, uint32_t *payload_len_out, uint64_t *serial_out, unsigned char **buf_ptr, size_t *buf_cap);
static int db_find_next_frame(int fd, uint64_t start_pos, uint64_t file_size, const unsigned char nonce[DB_NONCE_LEN], uint64_t min_serial, uint64_t *found_pos, uint32_t *payload_len_out, uint64_t *serial_out, unsigned char **buf_ptr, size_t *buf_cap);
static int db_bad_tail_shows_more(int fd, uint64_t pos, uint64_t file_size, uint64_t prev_serial, int *more_out);
static int db_verify_frames(int fd, uint64_t file_size, const unsigned char nonce[DB_NONCE_LEN], uint64_t expected_serial);
static int db_build_index_from_list(struct db_load_list *list, struct db_index *index, uint64_t *live_bytes_out);
static int db_merge_list_into_index(struct ol_db *db, struct db_load_list *list);
static int db_choose_damaged_nonce(int fd, uint64_t file_size, const unsigned char header[DB_HEADER_LEN], unsigned char nonce_out[DB_NONCE_LEN], int *found_out);
static int db_scan_reader(int fd, uint64_t start_pos, uint64_t file_size, const unsigned char nonce[DB_NONCE_LEN], uint64_t start_serial, struct db_load_list *list, uint64_t *end_pos_out, uint64_t *end_serial_out);
static int db_backup_bad_file(const struct ol_db *db, int src_fd, uint64_t file_size, char **created_path_out);
static void db_prune_bad_files(const struct ol_db *db, const char *keep_name);
static int db_write_compacted(struct ol_db *db, int src_fd, const struct db_index *index, uint64_t start_serial, int write_empty_serial, int *new_fd_out, struct stat *new_st_out, unsigned char new_nonce_out[DB_NONCE_LEN], uint64_t *new_size_out, uint64_t *new_serial_out, uint64_t **new_offsets_out);
static int db_compact_locked(struct ol_db *db);
static int db_open_writer(struct ol_db *db, unsigned *damaged_out);
static int db_open_reader(struct ol_db *db);
static int db_refresh_reopen_locked(struct ol_db *db);
static size_t db_lower_bound(const struct db_index *index, const char *key, size_t key_len);
static size_t db_upper_bound(const struct db_index *index, const char *key, size_t key_len);
static uint64_t db_hash_key(const char *key, size_t key_len);
static void db_watch_discard_keys_locked(struct ol_db_watch *watch);
static void db_watch_set_all_locked(struct ol_db_watch *watch);
static int db_watch_grow_buckets_locked(struct ol_db_watch *watch, size_t need_entries);
static void db_watch_add_key_locked(struct ol_db_watch *watch, const char *key, size_t key_len);
static void db_watches_notify_locked(struct ol_db *db, const struct db_batch_item *const *uniq, size_t uniq_count, uint64_t serial);
static void db_mark_broken_locked(struct ol_db *db);

/*
 * Opens a database file for reading or writing.
 *
 * Refuses files created by a newer format version with ENOTSUP without
 * modifying any file.  When OL_DB_WRITE is set, removes any leftover ".new"
 * file, checks for an existing "<path>.damaged" marker, treats empty or
 * unfinished headers as new files, truncates an incomplete final frame without
 * marking damage, always flushes the file and directory before returning on
 * the clean path, or persists "<path>.damaged", copies the damaged file to
 * "<path>.bad-<seconds>", and rewrites recoverable frames with *damaged set
 * to 1.  Without OL_DB_WRITE, opens read-only and never modifies the file.
 */
int
ol_db_open(
	const char *path,
	unsigned flags,
	struct ol_db **db,
	unsigned *damaged)
{
	struct ol_db *handle;
	unsigned was_damaged;
	int lock_ready;
	int error;

	/* Validates arguments and clears outputs before any work. */
	if (db == NULL)
		return EINVAL;
	*db = NULL;
	if (damaged != NULL)
		*damaged = 0U;
	if (path == NULL || path[0] == '\0')
		return EINVAL;
	if ((flags & ~OL_DB_WRITE) != 0U)
		return EINVAL;

	/* Allocates the database handle. */
	handle = calloc(1U, sizeof(*handle));
	if (handle == NULL)
		return ENOMEM;
	handle->fd = -1;
	handle->flags = flags;

	/* Initializes the reader-writer lock guarding the handle. */
	lock_ready = 0;
	error = pthread_rwlock_init(&handle->lock, NULL);
	if (error != 0) {
		free(handle);
		return error;
	}
	lock_ready = 1;

	/* Copies the path and splits out its directory and file name. */
	handle->path = strdup(path);
	if (handle->path == NULL) {
		error = ENOMEM;
		goto fail;
	}

	/* Splits directory and base name for temporary and backup siblings. */
	error = db_split_path(path, &handle->dir_path, &handle->base_name);
	if (error != 0)
		goto fail;

	/* Opens according to the requested access mode. */
	was_damaged = 0U;
	if ((flags & OL_DB_WRITE) != 0U)
		error = db_open_writer(handle, &was_damaged);
	else
		error = db_open_reader(handle);
	if (error != 0)
		goto fail;

	/* Publishes the opened handle and damage indicator. */
	if (damaged != NULL)
		*damaged = was_damaged;
	*db = handle;

	/* Succeeded: the handle is ready for concurrent reads and writes. */
	return 0;

fail:
	if (handle->fd >= 0)
		(void)close(handle->fd);
	db_index_clear(&handle->index);
	free(handle->path);
	free(handle->dir_path);
	free(handle->base_name);
	if (lock_ready != 0)
		(void)pthread_rwlock_destroy(&handle->lock);
	free(handle);

	/* Reports why the database could not be opened. */
	return error;
}

/*
 * Clears the persistent damage marker once the caller has saved recovery work.
 *
 * Removes "<path>.damaged" if present and always flushes the parent directory
 * without taking the table lock, so retrying after a failed directory fsync
 * still makes an earlier unlink durable.  Returns 0 on success, EROFS on a
 * reader handle, or an errno if unlinking or flushing fails.
 */
int
ol_db_damage_done(
	struct ol_db *db)
{
	char *dmg_path;
	int unlink_result;
	int error;

	/* Rejects a NULL handle and read-only handles. */
	if (db == NULL)
		return EINVAL;
	if ((db->flags & OL_DB_WRITE) == 0U)
		return EROFS;

	/* Builds the sibling marker path "<path>.damaged". */
	dmg_path = db_join_suffix(db->path, ".damaged");
	if (dmg_path == NULL)
		return ENOMEM;

	/* Removes the marker if present; ENOENT still proceeds to flush the directory. */
	unlink_result = unlink(dmg_path);
	error = 0;
	if (unlink_result != 0)
		error = errno;
	free(dmg_path);
	if (error != 0 && error != ENOENT)
		return error;

	/* Flushes the parent directory so marker removal survives power loss. */
	error = db_fsync_dir(db->dir_path);
	if (error != 0)
		return error;

	/* Succeeded: subsequent opens will no longer report prior damage. */
	return 0;
}

/*
 * Closes a database handle and releases all memory and file descriptors.
 */
void
ol_db_close(
	struct ol_db *db)
{
	/* Accepts a NULL handle as a no-op. */
	if (db == NULL)
		return;

	/* Releases the file descriptor, index entries, paths and lock. */
	if (db->fd >= 0)
		(void)close(db->fd);
	db_index_clear(&db->index);
	free(db->path);
	free(db->dir_path);
	free(db->base_name);
	(void)pthread_rwlock_destroy(&db->lock);
	free(db);
}

/*
 * Updates a reader handle with frames committed since it was opened or last
 * refreshed.
 *
 * Reopens the file if the inode at the path changed (for example after a
 * compaction), or reads newly appended frames from the last valid offset.
 * If the path has disappeared, returns ENOENT while keeping the open file
 * readable.
 */
int
ol_db_refresh(
	struct ol_db *db,
	unsigned *changed)
{
	struct stat path_st;
	struct db_load_list list;
	uint64_t file_size;
	uint64_t new_offset;
	uint64_t new_serial;
	int had_header;
	int stat_result;
	int error;

	/* Validates arguments and initializes the changed flag. */
	if (changed != NULL)
		*changed = 0U;
	if (db == NULL)
		return EINVAL;

	/* Takes the exclusive lock while checking the path and updating the index. */
	error = pthread_rwlock_wrlock(&db->lock);
	if (error != 0)
		return error;

	/* A broken handle reports EIO until reopened. */
	if (db->broken != 0) {
		(void)pthread_rwlock_unlock(&db->lock);
		return EIO;
	}

	/* A writer handle already reflects all of its own commits. */
	if ((db->flags & OL_DB_WRITE) != 0U) {
		(void)pthread_rwlock_unlock(&db->lock);
		return 0;
	}

	/* Inspects the path to detect replacement, growth or disappearance. */
	stat_result = stat(db->path, &path_st);
	if (stat_result != 0) {
		error = errno;
		(void)pthread_rwlock_unlock(&db->lock);
		return error;
	}

	/* Refuses a path that no longer names a regular file. */
	if (!S_ISREG(path_st.st_mode)) {
		(void)pthread_rwlock_unlock(&db->lock);
		return EINVAL;
	}

	/* Waits without reporting a change if the file is still too short to hold a magic. */
	file_size = (uint64_t)path_st.st_size;
	if (path_st.st_dev == db->dev &&
	    path_st.st_ino == db->ino &&
	    db->has_header == 0 &&
	    file_size < DB_HEADER_MAGIC_LEN) {
		(void)pthread_rwlock_unlock(&db->lock);
		return 0;
	}

	/* Reopens from scratch if the file was replaced, shrank, or just gained a header. */
	if (path_st.st_dev != db->dev ||
	    path_st.st_ino != db->ino ||
	    file_size < db->read_offset ||
	    db->has_header == 0) {
		had_header = db->has_header;
		error = db_refresh_reopen_locked(db);
		if (error != 0) {
			(void)pthread_rwlock_unlock(&db->lock);
			return error;
		}
		if (changed != NULL) {
			if (had_header != 0 || db->has_header != 0)
				*changed = 1U;
		}
		(void)pthread_rwlock_unlock(&db->lock);
		return 0;
	}

	/* Returns quickly when no additional bytes have been written. */
	if (file_size == db->read_offset) {
		(void)pthread_rwlock_unlock(&db->lock);
		return 0;
	}

	/* Reads any newly appended complete frames from the saved offset. */
	memset(&list, 0, sizeof(list));
	new_offset = db->read_offset;
	new_serial = db->serial;
	error = db_scan_reader(db->fd,
			       db->read_offset,
			       file_size,
			       db->nonce,
			       db->serial,
			       &list,
			       &new_offset,
			       &new_serial);
	if (error != 0) {
		db_load_list_free(&list);
		(void)pthread_rwlock_unlock(&db->lock);
		return error;
	}

	/* Leaves the index unchanged when the appended bytes are not yet a complete frame. */
	if (new_offset == db->read_offset) {
		db_load_list_free(&list);
		(void)pthread_rwlock_unlock(&db->lock);
		return 0;
	}

	/* Merges newly decoded records into the sorted index in one pass. */
	if (list.count > 0U) {
		error = db_merge_list_into_index(db, &list);
		db_load_list_free(&list);
		if (error != 0) {
			(void)pthread_rwlock_unlock(&db->lock);
			return error;
		}
	} else {
		db_load_list_free(&list);
	}

	/* Advances the reader cursor and reports that newer frames arrived. */
	db->read_offset = new_offset;
	db->file_size = new_offset;
	db->serial = new_serial;
	if (changed != NULL)
		*changed = 1U;

	(void)pthread_rwlock_unlock(&db->lock);

	/* Succeeded: the reader index matches the latest complete frame. */
	return 0;
}

/*
 * Reads the value associated with a key into a freshly allocated buffer.
 *
 * Always appends a NUL byte after *length bytes so text values can be used as
 * C strings.  Returns ENOENT if the key is not present.
 */
int
ol_db_get(
	struct ol_db *db,
	const char *key,
	void **value,
	size_t *length)
{
	size_t key_len;
	size_t found_len;
	size_t idx;
	const char *found;
	unsigned char *buf;
	uint64_t val_offset;
	uint32_t val_len;
	int cmp;
	int error;

	/* Validates arguments and clears outputs before locking. */
	if (value != NULL)
		*value = NULL;
	if (length != NULL)
		*length = 0U;
	if (db == NULL || key == NULL || value == NULL)
		return EINVAL;

	/* Measures the lookup key. */
	key_len = strlen(key);

	/* Holds a shared lock so the open descriptor cannot change during pread. */
	error = pthread_rwlock_rdlock(&db->lock);
	if (error != 0)
		return error;

	/* Refuses reads on a broken writer handle. */
	if (db->broken != 0) {
		(void)pthread_rwlock_unlock(&db->lock);
		return EIO;
	}

	/* Locates the key in the sorted index. */
	idx = db_lower_bound(&db->index, key, key_len);
	if (idx >= db->index.count) {
		(void)pthread_rwlock_unlock(&db->lock);
		return ENOENT;
	}
	found = db_index_key(&db->index, idx, &found_len);
	cmp = db_key_cmp(found, found_len, key, key_len);
	if (cmp != 0) {
		(void)pthread_rwlock_unlock(&db->lock);
		return ENOENT;
	}

	/* Allocates the return buffer with one extra byte for the trailing NUL. */
	val_offset = db->index.entries[idx].val_offset;
	val_len = db->index.entries[idx].val_len;
	buf = malloc((size_t)val_len + 1U);
	if (buf == NULL) {
		(void)pthread_rwlock_unlock(&db->lock);
		return ENOMEM;
	}

	/* Reads the value bytes directly from the already-verified frame offset. */
	error = 0;
	if (val_len > 0U)
		error = db_pread_all(db->fd, buf, (size_t)val_len, val_offset);

	(void)pthread_rwlock_unlock(&db->lock);

	/* Discards the buffer if the read failed. */
	if (error != 0) {
		free(buf);
		return error;
	}

	/* Terminates with NUL and returns ownership to the caller. */
	buf[val_len] = '\0';
	*value = buf;
	if (length != NULL)
		*length = (size_t)val_len;

	/* Succeeded: caller owns the allocated value buffer. */
	return 0;
}

/*
 * Copies the next key with the given prefix after a cursor key.
 *
 * When after is NULL, returns the first key matching prefix.  Returns ENOENT
 * when no matching key remains, or ERANGE if room is too small for the key
 * and its terminating NUL.
 */
int
ol_db_next(
	struct ol_db *db,
	const char *prefix,
	const char *after,
	char *key,
	size_t room)
{
	const char *search_prefix;
	const char *found;
	size_t found_len;
	size_t prefix_len;
	size_t after_len;
	size_t idx;
	size_t prefix_idx;
	int match;
	int error;

	/* Validates arguments before locking. */
	if (db == NULL || key == NULL || room == 0U)
		return EINVAL;

	/* Treats a NULL prefix as matching all keys. */
	search_prefix = "";
	prefix_len = 0U;
	if (prefix != NULL) {
		search_prefix = prefix;
		prefix_len = strlen(prefix);
	}

	/* Holds a shared lock while scanning the sorted index. */
	error = pthread_rwlock_rdlock(&db->lock);
	if (error != 0)
		return error;

	/* Refuses iteration on a broken writer handle. */
	if (db->broken != 0) {
		(void)pthread_rwlock_unlock(&db->lock);
		return EIO;
	}

	/* Finds the first candidate at or after prefix and strictly after cursor. */
	prefix_idx = db_lower_bound(&db->index, search_prefix, prefix_len);
	if (after == NULL) {
		idx = prefix_idx;
	} else {
		after_len = strlen(after);
		idx = db_upper_bound(&db->index, after, after_len);
		if (idx < prefix_idx)
			idx = prefix_idx;
	}

	/* Reports end of iteration when no entry remains. */
	if (idx >= db->index.count) {
		(void)pthread_rwlock_unlock(&db->lock);
		return ENOENT;
	}

	/* Stops when the candidate no longer begins with the requested prefix. */
	found = db_index_key(&db->index, idx, &found_len);
	match = 1;
	if (prefix_len > 0U) {
		if (found_len < prefix_len) {
			match = 0;
		} else {
			error = memcmp(found, prefix, prefix_len);
			if (error != 0)
				match = 0;
		}
	}
	if (match == 0) {
		(void)pthread_rwlock_unlock(&db->lock);
		return ENOENT;
	}

	/* Refuses to truncate a key that does not fit in the caller's buffer. */
	if (found_len + 1U > room) {
		(void)pthread_rwlock_unlock(&db->lock);
		return ERANGE;
	}

	/* Copies the key and its terminating NUL into the caller's buffer. */
	memcpy(key, found, found_len + 1U);

	(void)pthread_rwlock_unlock(&db->lock);

	/* Succeeded: key holds the next matching key. */
	return 0;
}

/*
 * Counts how many live keys start with the given prefix.
 */
size_t
ol_db_count(
	struct ol_db *db,
	const char *prefix)
{
	const char *found;
	size_t found_len;
	size_t prefix_len;
	size_t lo;
	size_t hi;
	size_t mid;
	size_t result;
	int cmp;
	int error;

	/* Returns 0 for a NULL handle. */
	if (db == NULL)
		return 0U;

	/* Holds a shared lock while reading the sorted index bounds. */
	error = pthread_rwlock_rdlock(&db->lock);
	if (error != 0)
		return 0U;

	/* Returns the total entry count when no prefix is given. */
	if (prefix == NULL || prefix[0] == '\0') {
		result = db->index.count;
		(void)pthread_rwlock_unlock(&db->lock);
		return result;
	}

	/* Finds the contiguous range of entries starting with prefix. */
	prefix_len = strlen(prefix);
	lo = db_lower_bound(&db->index, prefix, prefix_len);
	hi = db->index.count;
	while (lo < hi) {
		mid = lo + (hi - lo) / 2U;
		found = db_index_key(&db->index, mid, &found_len);
		if (found_len >= prefix_len) {
			cmp = memcmp(found, prefix, prefix_len);
			if (cmp == 0) {
				lo = mid + 1U;
				continue;
			}
		}
		hi = mid;
	}

	/* Computes the count from the start and end indices of the range. */
	mid = db_lower_bound(&db->index, prefix, prefix_len);
	result = lo - mid;

	(void)pthread_rwlock_unlock(&db->lock);

	/* Succeeded: returns the number of keys matching prefix. */
	return result;
}

/*
 * Returns the serial number of the latest frame reflected in this handle.
 */
uint64_t
ol_db_serial(
	struct ol_db *db)
{
	uint64_t serial;
	int error;

	/* Returns 0 for a NULL handle. */
	if (db == NULL)
		return 0U;

	/* Samples the serial number under the shared lock. */
	error = pthread_rwlock_rdlock(&db->lock);
	if (error != 0)
		return 0U;

	serial = db->serial;

	(void)pthread_rwlock_unlock(&db->lock);

	/* Succeeded: returns the monotonic frame serial number. */
	return serial;
}

/*
 * Allocates an empty batch for collecting puts and deletes.
 */
int
ol_batch_new(
	struct ol_batch **batch)
{
	struct ol_batch *created;

	/* Validates the output pointer. */
	if (batch == NULL)
		return EINVAL;
	*batch = NULL;

	/* Allocates and zeroes the batch container. */
	created = calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	*batch = created;

	/* Succeeded: caller owns the empty batch. */
	return 0;
}

/*
 * Appends a put operation to a batch after enforcing key, value and payload limits.
 */
int
ol_batch_put(
	struct ol_batch *batch,
	const char *key,
	const void *value,
	size_t length)
{
	struct db_batch_item *grown;
	char *key_copy;
	unsigned char *val_copy;
	size_t key_len;
	size_t rec_size;
	size_t new_cap;
	int valid;

	/* Validates arguments and checks individual item limits. */
	if (batch == NULL || key == NULL)
		return EINVAL;
	if (length > 0U && value == NULL)
		return EINVAL;
	key_len = strnlen(key, OL_DB_KEY_MAX + 1U);
	if (key_len == 0U)
		return EINVAL;
	if (key_len > OL_DB_KEY_MAX)
		return EMSGSIZE;
	valid = db_key_valid((const unsigned char *)key, key_len);
	if (valid == 0)
		return EINVAL;
	if (length > OL_DB_VALUE_MAX)
		return EMSGSIZE;

	/* Checks table entry count and per-batch payload size ceilings. */
	if (batch->count >= OL_DB_ENTRIES_MAX)
		return ENOSPC;
	rec_size = DB_RECORD_HEADER_LEN + key_len + length;
	if (rec_size > OL_DB_PAYLOAD_MAX - batch->payload_bytes)
		return EMSGSIZE;

	/* Grows the batch array if full. */
	if (batch->count == batch->capacity) {
		new_cap = 16U;
		if (batch->capacity > 0U)
			new_cap = batch->capacity * 2U;
		grown = realloc(batch->items, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		batch->items = grown;
		batch->capacity = new_cap;
	}

	/* Copies the key bytes into batch-owned storage. */
	key_copy = malloc(key_len + 1U);
	if (key_copy == NULL)
		return ENOMEM;
	memcpy(key_copy, key, key_len);
	key_copy[key_len] = '\0';

	/* Copies non-empty value bytes into batch-owned storage. */
	val_copy = NULL;
	if (length > 0U) {
		val_copy = malloc(length);
		if (val_copy == NULL) {
			free(key_copy);
			return ENOMEM;
		}
		memcpy(val_copy, value, length);
	}

	/* Appends the put item and updates the running payload size. */
	batch->items[batch->count].op = DB_OP_PUT;
	batch->items[batch->count].key = key_copy;
	batch->items[batch->count].key_len = (uint16_t)key_len;
	batch->items[batch->count].value = val_copy;
	batch->items[batch->count].val_len = (uint32_t)length;
	batch->items[batch->count].order = batch->count;
	batch->count++;
	batch->payload_bytes += rec_size;

	/* Succeeded: the put is queued in the batch. */
	return 0;
}

/*
 * Appends a delete operation to a batch.
 *
 * Deleting a key that is absent at commit time is not an error.
 */
int
ol_batch_delete(
	struct ol_batch *batch,
	const char *key)
{
	struct db_batch_item *grown;
	char *key_copy;
	size_t key_len;
	size_t rec_size;
	size_t new_cap;
	int valid;

	/* Validates arguments and enforces key limits. */
	if (batch == NULL || key == NULL)
		return EINVAL;
	key_len = strnlen(key, OL_DB_KEY_MAX + 1U);
	if (key_len == 0U)
		return EINVAL;
	if (key_len > OL_DB_KEY_MAX)
		return EMSGSIZE;
	valid = db_key_valid((const unsigned char *)key, key_len);
	if (valid == 0)
		return EINVAL;

	/* Checks entry count and payload size ceilings. */
	if (batch->count >= OL_DB_ENTRIES_MAX)
		return ENOSPC;
	rec_size = DB_RECORD_HEADER_LEN + key_len;
	if (rec_size > OL_DB_PAYLOAD_MAX - batch->payload_bytes)
		return EMSGSIZE;

	/* Grows the batch array if full. */
	if (batch->count == batch->capacity) {
		new_cap = 16U;
		if (batch->capacity > 0U)
			new_cap = batch->capacity * 2U;
		grown = realloc(batch->items, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		batch->items = grown;
		batch->capacity = new_cap;
	}

	/* Copies the key bytes into batch-owned storage. */
	key_copy = malloc(key_len + 1U);
	if (key_copy == NULL)
		return ENOMEM;
	memcpy(key_copy, key, key_len);
	key_copy[key_len] = '\0';

	/* Appends the delete item and updates the running payload size. */
	batch->items[batch->count].op = DB_OP_DELETE;
	batch->items[batch->count].key = key_copy;
	batch->items[batch->count].key_len = (uint16_t)key_len;
	batch->items[batch->count].value = NULL;
	batch->items[batch->count].val_len = 0U;
	batch->items[batch->count].order = batch->count;
	batch->count++;
	batch->payload_bytes += rec_size;

	/* Succeeded: the delete is queued in the batch. */
	return 0;
}

/*
 * Frees a batch and all key and value copies it owns.
 */
void
ol_batch_free(
	struct ol_batch *batch)
{
	size_t i;

	/* Accepts NULL as a no-op. */
	if (batch == NULL)
		return;

	/* Frees every queued key and value buffer. */
	for (i = 0U; i < batch->count; i++) {
		free(batch->items[i].key);
		free(batch->items[i].value);
	}
	free(batch->items);
	free(batch);
}

/*
 * Commits a batch atomically as one frame, flushes it to disk, updates the
 * sorted index in a single merge pass, and compacts if dead space warrants it.
 */
int
ol_db_commit(
	struct ol_db *db,
	const struct ol_batch *batch)
{
	const struct db_batch_item **sorted;
	const struct db_batch_item **uniq;
	struct stat st;
	uint64_t *rel_val_offsets;
	struct db_entry *new_entries;
	unsigned char *frame_buf;
	const char *found;
	size_t found_len;
	size_t new_key_bytes;
	size_t uniq_count;
	size_t i;
	size_t j;
	size_t out;
	size_t new_count;
	size_t payload_len;
	size_t frame_size;
	size_t pos;
	uint64_t new_serial;
	uint64_t new_live_bytes;
	uint64_t frame_offset;
	uint64_t dead_bytes;
	uint32_t crc;
	int cmp;
	int stat_result;
	int trunc_result;
	int sync_result;
	int error;

	/* Validates arguments before taking the lock. */
	if (db == NULL || batch == NULL)
		return EINVAL;

	/* Initializes cleanup pointers for the shared error exit. */
	sorted = NULL;
	uniq = NULL;
	rel_val_offsets = NULL;
	new_entries = NULL;
	frame_buf = NULL;
	uniq_count = 0U;

	/* Takes the exclusive lock for the duration of the commit. */
	error = pthread_rwlock_wrlock(&db->lock);
	if (error != 0)
		return error;

	/* Refuses writes on a read-only or broken handle. */
	if ((db->flags & OL_DB_WRITE) == 0U) {
		error = EROFS;
		goto fail;
	}
	if (db->broken != 0) {
		error = EIO;
		goto fail;
	}

	/* Committing an empty batch writes nothing and succeeds immediately. */
	if (batch->count == 0U) {
		(void)pthread_rwlock_unlock(&db->lock);
		return 0;
	}

	/* Sorts pointers to batch items by key and insertion order so later writes win. */
	sorted = malloc(batch->count * sizeof(*sorted));
	if (sorted == NULL) {
		error = ENOMEM;
		goto fail;
	}
	for (i = 0U; i < batch->count; i++)
		sorted[i] = &batch->items[i];
	qsort(sorted, batch->count, sizeof(*sorted), db_batch_ptr_cmp);

	/* Keeps only the last operation for each distinct key. */
	uniq = malloc(batch->count * sizeof(*uniq));
	if (uniq == NULL) {
		error = ENOMEM;
		goto fail;
	}
	payload_len = 0U;
	for (i = 0U; i < batch->count; i++) {
		if (i + 1U < batch->count) {
			cmp = db_key_cmp(sorted[i]->key, sorted[i]->key_len, sorted[i + 1U]->key, sorted[i + 1U]->key_len);
			if (cmp == 0)
				continue;
		}
		uniq[uniq_count] = sorted[i];
		uniq_count++;
		payload_len += DB_RECORD_HEADER_LEN + (size_t)sorted[i]->key_len + (size_t)sorted[i]->val_len;
	}

	/* Verifies the deduplicated payload fits the per-frame limit. */
	if (payload_len > OL_DB_PAYLOAD_MAX) {
		error = EMSGSIZE;
		goto fail;
	}

	/* Dry-run merge computes the resulting entry count, live byte total and room for new keys. */
	i = 0U;
	j = 0U;
	new_count = 0U;
	new_live_bytes = 0U;
	new_key_bytes = 0U;
	while (i < db->index.count && j < uniq_count) {
		found = db_index_key(&db->index, i, &found_len);
		cmp = db_key_cmp(found, found_len, uniq[j]->key, uniq[j]->key_len);
		if (cmp < 0) {
			new_count++;
			new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)found_len + (uint64_t)db->index.entries[i].val_len;
			i++;
		} else if (cmp == 0) {
			if (uniq[j]->op == DB_OP_PUT) {
				new_count++;
				new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)uniq[j]->key_len + (uint64_t)uniq[j]->val_len;
			}
			i++;
			j++;
		} else {
			if (uniq[j]->op == DB_OP_PUT) {
				new_count++;
				new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)uniq[j]->key_len + (uint64_t)uniq[j]->val_len;
				new_key_bytes += (size_t)uniq[j]->key_len + DB_KEY_EXTRA;
			}
			j++;
		}
	}
	while (i < db->index.count) {
		(void)db_index_key(&db->index, i, &found_len);
		new_count++;
		new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)found_len + (uint64_t)db->index.entries[i].val_len;
		i++;
	}
	while (j < uniq_count) {
		if (uniq[j]->op == DB_OP_PUT) {
			new_count++;
			new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)uniq[j]->key_len + (uint64_t)uniq[j]->val_len;
			new_key_bytes += (size_t)uniq[j]->key_len + DB_KEY_EXTRA;
		}
		j++;
	}

	/* Enforces the table entry limit before writing anything to disk. */
	if (new_count > OL_DB_ENTRIES_MAX) {
		error = ENOSPC;
		goto fail;
	}

	/* Checks the file size limit, trying compaction first if dead bytes exist. */
	frame_size = DB_FRAME_HEADER_LEN + payload_len;
	if (db->file_size >= OL_DB_FILE_MAX ||
	    (uint64_t)frame_size > OL_DB_FILE_MAX - db->file_size) {
		dead_bytes = 0U;
		if (db->file_size > DB_HEADER_LEN + db->live_bytes)
			dead_bytes = db->file_size - DB_HEADER_LEN - db->live_bytes;
		if (dead_bytes > 0U)
			(void)db_compact_locked(db);
		if (db->broken != 0) {
			error = EIO;
			goto fail;
		}
		if (db->file_size >= OL_DB_FILE_MAX ||
		    (uint64_t)frame_size > OL_DB_FILE_MAX - db->file_size) {
			error = ENOSPC;
			goto fail;
		}
	}

	/* Pre-allocates the merged index and the room for the new keys before I/O. */
	if (new_count > 0U) {
		new_entries = malloc(new_count * sizeof(*new_entries));
		if (new_entries == NULL) {
			error = ENOMEM;
			goto fail;
		}
	}
	error = db_keys_reserve(&db->index.keys, new_key_bytes);
	if (error != 0)
		goto fail;

	/* Builds the complete frame in one contiguous buffer before writing. */
	rel_val_offsets = malloc(uniq_count * sizeof(*rel_val_offsets));
	if (rel_val_offsets == NULL) {
		error = ENOMEM;
		goto fail;
	}
	frame_buf = malloc(frame_size);
	if (frame_buf == NULL) {
		error = ENOMEM;
		goto fail;
	}

	/* Encodes all records into the payload region and notes each value offset. */
	pos = DB_FRAME_HEADER_LEN;
	for (j = 0U; j < uniq_count; j++) {
		frame_buf[pos] = (unsigned char)uniq[j]->op;
		frame_buf[pos + 1U] = 0U;
		db_put16(frame_buf + pos + 2U, uniq[j]->key_len);
		db_put32(frame_buf + pos + 4U, uniq[j]->val_len);
		pos += DB_RECORD_HEADER_LEN;
		memcpy(frame_buf + pos, uniq[j]->key, (size_t)uniq[j]->key_len);
		pos += (size_t)uniq[j]->key_len;
		rel_val_offsets[j] = (uint64_t)pos;
		if (uniq[j]->val_len > 0U) {
			memcpy(frame_buf + pos, uniq[j]->value, (size_t)uniq[j]->val_len);
			pos += (size_t)uniq[j]->val_len;
		}
	}

	/* Encodes the 24-byte frame header and computes the nonce-keyed CRC-32. */
	new_serial = db->serial + 1U;
	db_put32(frame_buf, DB_FRAME_MAGIC);
	db_put32(frame_buf + 4U, (uint32_t)payload_len);
	db_put64(frame_buf + 8U, new_serial);
	db_put32(frame_buf + 16U, 0U);
	db_put32(frame_buf + 20U, 0U);
	crc = db_frame_crc(db->nonce, frame_buf, frame_buf + DB_FRAME_HEADER_LEN, payload_len);
	db_put32(frame_buf + 16U, crc);

	/* Verifies the on-disk file size still matches before appending a frame. */
	stat_result = fstat(db->fd, &st);
	if (stat_result != 0 || st.st_size < 0 || (uint64_t)st.st_size != db->file_size) {
		db_mark_broken_locked(db);
		error = EIO;
		goto fail;
	}

	/* Appends the frame with pwrite; rolls back the file length on write failure. */
	frame_offset = db->file_size;
	error = db_pwrite_all(db->fd, frame_buf, frame_size, frame_offset);
	if (error != 0) {
		trunc_result = db_sys_ftruncate(db->fd, (off_t)frame_offset);
		if (trunc_result != 0) {
			db_mark_broken_locked(db);
			error = EIO;
		}
		goto fail;
	}

	/* Flushes the committed frame before mutating the in-memory index. */
	sync_result = db_sys_fsync(db->fd);
	if (sync_result != 0) {
		db_mark_broken_locked(db);
		error = EIO;
		goto fail;
	}

	/* Merges the old sorted index and the deduplicated batch in one linear pass. */
	i = 0U;
	j = 0U;
	out = 0U;
	while (i < db->index.count && j < uniq_count) {
		found = db_index_key(&db->index, i, &found_len);
		cmp = db_key_cmp(found, found_len, uniq[j]->key, uniq[j]->key_len);
		if (cmp < 0) {
			new_entries[out] = db->index.entries[i];
			out++;
			i++;
		} else if (cmp == 0) {
			if (uniq[j]->op == DB_OP_PUT) {
				new_entries[out].key_at = db->index.entries[i].key_at;
				new_entries[out].val_offset = frame_offset + rel_val_offsets[j];
				new_entries[out].val_len = uniq[j]->val_len;
				out++;
			} else {
				db->index.keys.waste += found_len + DB_KEY_EXTRA;
			}
			i++;
			j++;
		} else {
			if (uniq[j]->op == DB_OP_PUT) {
				new_entries[out].key_at = db_keys_push(&db->index.keys, uniq[j]->key, uniq[j]->key_len);
				new_entries[out].val_offset = frame_offset + rel_val_offsets[j];
				new_entries[out].val_len = uniq[j]->val_len;
				out++;
			}
			j++;
		}
	}
	while (i < db->index.count) {
		new_entries[out] = db->index.entries[i];
		out++;
		i++;
	}
	while (j < uniq_count) {
		if (uniq[j]->op == DB_OP_PUT) {
			new_entries[out].key_at = db_keys_push(&db->index.keys, uniq[j]->key, uniq[j]->key_len);
			new_entries[out].val_offset = frame_offset + rel_val_offsets[j];
			new_entries[out].val_len = uniq[j]->val_len;
			out++;
		}
		j++;
	}

	/* Publishes the new index and updated file state. */
	free(db->index.entries);
	db->index.entries = new_entries;
	db->index.count = out;
	db->live_bytes = new_live_bytes;
	db->file_size = frame_offset + (uint64_t)frame_size;
	db->read_offset = db->file_size;
	db->serial = new_serial;

	/* Packs the keys once enough of them are dead. */
	db_index_pack(&db->index);

	/* Notifies open watches under the same writer lock so commits remain atomic. */
	if (db->watches != NULL)
		db_watches_notify_locked(db, uniq, uniq_count, new_serial);

	/* Releases temporary commit buffers. */
	free(frame_buf);
	free(rel_val_offsets);
	free(uniq);
	free(sorted);

	/* Compacts the file when dead bytes exceed half and size exceeds 4 MiB. */
	dead_bytes = 0U;
	if (db->file_size > DB_HEADER_LEN + db->live_bytes)
		dead_bytes = db->file_size - DB_HEADER_LEN - db->live_bytes;
	if (db->file_size > DB_COMPACT_MIN_SIZE &&
	    db->file_size >= db->compact_retry_at &&
	    dead_bytes > db->file_size / 2U) {
		(void)db_compact_locked(db);
	}

	/* Reports EIO if compaction left the handle broken after a directory fsync failure. */
	if (db->broken != 0) {
		(void)pthread_rwlock_unlock(&db->lock);
		return EIO;
	}

	(void)pthread_rwlock_unlock(&db->lock);

	/* Succeeded: the batch is durable on disk and visible in memory. */
	return 0;

fail:
	free(new_entries);
	free(frame_buf);
	free(rel_val_offsets);
	free(uniq);
	free(sorted);
	(void)pthread_rwlock_unlock(&db->lock);

	/* Reports why the commit did not complete. */
	return error;
}

/*
 * Opens a change watcher on a writer handle.
 *
 * The watcher receives every distinct key committed after it is opened; its
 * first ol_db_watch_take always reports all = 1 so the caller initializes its
 * in-memory mirror from the full table.  Returns EROFS on a reader handle.
 */
int
ol_db_watch_open(
	struct ol_db *db,
	struct ol_db_watch **watch)
{
	struct ol_db_watch *created;
	pthread_condattr_t cond_attr;
	int attr_ready;
	int lock_ready;
	int cond_ready;
	int error;

	/* Validates arguments and clears output before allocating. */
	if (watch == NULL)
		return EINVAL;
	*watch = NULL;
	if (db == NULL)
		return EINVAL;

	/* Allocates the watcher structure. */
	created = calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Initializes the watcher's private mutex and monotonic condition variable. */
	lock_ready = 0;
	cond_ready = 0;
	attr_ready = 0;
	error = pthread_mutex_init(&created->lock, NULL);
	if (error != 0)
		goto fail;
	lock_ready = 1;

	error = pthread_condattr_init(&cond_attr);
	if (error != 0)
		goto fail;
	attr_ready = 1;

	error = pthread_condattr_setclock(&cond_attr, CLOCK_MONOTONIC);
	if (error != 0)
		goto fail;

	error = pthread_cond_init(&created->cond, &cond_attr);
	(void)pthread_condattr_destroy(&cond_attr);
	attr_ready = 0;
	if (error != 0)
		goto fail;
	cond_ready = 1;

	/* Links the watcher onto the writer handle under db->lock. */
	error = pthread_rwlock_wrlock(&db->lock);
	if (error != 0)
		goto fail;

	/* Refuses watchers on read-only or broken handles. */
	if ((db->flags & OL_DB_WRITE) == 0U) {
		(void)pthread_rwlock_unlock(&db->lock);
		error = EROFS;
		goto fail;
	}
	if (db->broken != 0) {
		(void)pthread_rwlock_unlock(&db->lock);
		error = EIO;
		goto fail;
	}

	/* Seeds the watcher so the very first take requests a full scan. */
	created->db = db;
	created->all = 1;
	created->has_changes = 1;
	created->serial = db->serial;
	created->next = db->watches;
	created->prev = NULL;
	if (db->watches != NULL)
		db->watches->prev = created;
	db->watches = created;

	(void)pthread_rwlock_unlock(&db->lock);

	*watch = created;

	/* Succeeded: caller owns *watch and closes it before ol_db_close. */
	return 0;

fail:
	if (attr_ready != 0)
		(void)pthread_condattr_destroy(&cond_attr);
	if (cond_ready != 0)
		(void)pthread_cond_destroy(&created->cond);
	if (lock_ready != 0)
		(void)pthread_mutex_destroy(&created->lock);
	free(created);

	/* Reports why the watcher could not be created. */
	return error;
}

/*
 * Transfers all pending committed keys from a watcher to the caller without
 * allocating or waiting on the database lock.
 *
 * Returns 1 when changes were transferred (which the caller frees with
 * ol_db_changes_clear) or 0 when nothing has been committed since the last
 * take.
 */
int
ol_db_watch_take(
	struct ol_db_watch *watch,
	struct ol_db_changes *changes)
{
	int error;

	/* Always clears the output structure first. */
	if (changes != NULL) {
		changes->keys = NULL;
		changes->count = 0U;
		changes->all = 0;
		changes->serial = 0U;
	}
	if (watch == NULL || changes == NULL)
		return 0;

	/* Takes only the watcher's own mutex, never db->lock. */
	error = pthread_mutex_lock(&watch->lock);
	if (error != 0)
		return 0;

	/* Reports nothing when no commit has arrived since the last take. */
	if (watch->has_changes == 0) {
		(void)pthread_mutex_unlock(&watch->lock);
		return 0;
	}

	/* Transfers accumulated keys directly to the caller without allocation. */
	changes->all = watch->all;
	changes->serial = watch->serial;
	if (watch->all == 0) {
		changes->keys = watch->keys;
		changes->count = watch->key_count;
		watch->keys = NULL;
		watch->key_count = 0U;
		watch->key_cap = 0U;
		watch->key_bytes = 0U;
		free(watch->buckets);
		watch->buckets = NULL;
		watch->bucket_cap = 0U;
	}
	watch->all = 0;
	watch->has_changes = 0;

	(void)pthread_mutex_unlock(&watch->lock);

	/* Succeeded: caller owns the transferred change set. */
	return 1;
}

/*
 * Waits until a watcher has changes ready to take, the timeout expires, the
 * owning database handle becomes broken, or ol_db_watch_stop is called.
 *
 * Pass milliseconds == -1 to wait without a timeout.  Returns 0 when changes
 * are ready, ETIMEDOUT on timeout, ECANCELED once stopped, or EIO when the
 * owning handle is broken and can produce no further commits.
 */
int
ol_db_watch_wait(
	struct ol_db_watch *watch,
	int64_t milliseconds)
{
	struct timespec deadline;
	int64_t add_sec;
	int64_t add_nsec;
	int infinite;
	int was_stopped;
	int was_broken;
	int wait_err;
	int error;

	/* Validates arguments before locking. */
	if (watch == NULL || milliseconds < -1)
		return EINVAL;

	/* Locks only the watcher's own mutex. */
	error = pthread_mutex_lock(&watch->lock);
	if (error != 0)
		return error;

	/* Returns immediately if stopped, broken, or changes are already queued. */
	if (watch->stopped != 0) {
		(void)pthread_mutex_unlock(&watch->lock);
		return ECANCELED;
	}
	if (watch->broken != 0) {
		(void)pthread_mutex_unlock(&watch->lock);
		return EIO;
	}
	if (watch->has_changes != 0) {
		(void)pthread_mutex_unlock(&watch->lock);
		return 0;
	}
	if (milliseconds == 0) {
		(void)pthread_mutex_unlock(&watch->lock);
		return ETIMEDOUT;
	}

	/* Computes the monotonic deadline once for bounded waits. */
	infinite = 0;
	if (milliseconds < 0) {
		infinite = 1;
	} else {
		(void)clock_gettime(CLOCK_MONOTONIC, &deadline);
		add_sec = milliseconds / 1000LL;
		add_nsec = (milliseconds % 1000LL) * 1000000LL;
		if (add_sec > (int64_t)(INT64_MAX - (int64_t)deadline.tv_sec - 1LL)) {
			infinite = 1;
		} else {
			deadline.tv_sec += (time_t)add_sec;
			deadline.tv_nsec += (long)add_nsec;
			if (deadline.tv_nsec >= 1000000000L) {
				deadline.tv_sec += 1;
				deadline.tv_nsec -= 1000000000L;
			}
		}
	}

	/* Waits until stopped, broken, notified of commits, or the deadline passes. */
	while (watch->stopped == 0 && watch->broken == 0 && watch->has_changes == 0) {
		if (infinite != 0) {
			wait_err = pthread_cond_wait(&watch->cond, &watch->lock);
		} else {
			wait_err = pthread_cond_timedwait(&watch->cond, &watch->lock, &deadline);
			if (wait_err == ETIMEDOUT) {
				if (watch->stopped != 0 ||
				    watch->broken != 0 ||
				    watch->has_changes != 0)
					break;
				(void)pthread_mutex_unlock(&watch->lock);
				return ETIMEDOUT;
			}
		}
		if (wait_err != 0 && wait_err != EINTR) {
			(void)pthread_mutex_unlock(&watch->lock);
			return wait_err;
		}
	}

	was_stopped = watch->stopped;
	was_broken = watch->broken;
	(void)pthread_mutex_unlock(&watch->lock);

	/* Reports cancellation if stop woke or preceded the return. */
	if (was_stopped != 0)
		return ECANCELED;

	/* Reports EIO if the owning handle broke while waiting. */
	if (was_broken != 0)
		return EIO;

	/* Succeeded: changes are ready for ol_db_watch_take. */
	return 0;
}

/*
 * Permanently wakes all current and future ol_db_watch_wait calls with ECANCELED.
 */
void
ol_db_watch_stop(
	struct ol_db_watch *watch)
{
	int error;

	/* Accepts NULL as a no-op. */
	if (watch == NULL)
		return;

	/* Sets stopped under the watcher's mutex and wakes every waiting thread. */
	error = pthread_mutex_lock(&watch->lock);
	if (error != 0)
		return;

	watch->stopped = 1;
	(void)pthread_cond_broadcast(&watch->cond);

	(void)pthread_mutex_unlock(&watch->lock);
}

/*
 * Unlinks and destroys a watcher after all threads using it have finished.
 *
 * Must be called before ol_db_close on the owning database handle.
 */
void
ol_db_watch_close(
	struct ol_db_watch *watch)
{
	struct ol_db *db;
	int error;

	/* Accepts NULL as a no-op. */
	if (watch == NULL)
		return;

	/* Unlinks the watcher from its owning database handle under db->lock. */
	db = watch->db;
	error = pthread_rwlock_wrlock(&db->lock);
	if (error == 0) {
		if (watch->prev != NULL)
			watch->prev->next = watch->next;
		else
			db->watches = watch->next;
		if (watch->next != NULL)
			watch->next->prev = watch->prev;
		watch->prev = NULL;
		watch->next = NULL;
		(void)pthread_rwlock_unlock(&db->lock);
	}

	/* Releases queued keys, hash table and synchronization primitives. */
	db_watch_discard_keys_locked(watch);
	(void)pthread_cond_destroy(&watch->cond);
	(void)pthread_mutex_destroy(&watch->lock);
	free(watch);
}

/*
 * Releases the key array transferred by ol_db_watch_take and resets *changes.
 */
void
ol_db_changes_clear(
	struct ol_db_changes *changes)
{
	size_t i;

	/* Accepts NULL as a no-op. */
	if (changes == NULL)
		return;

	/* Frees every owned key string and the pointer array. */
	if (changes->keys != NULL) {
		for (i = 0U; i < changes->count; i++)
			free(changes->keys[i]);
		free(changes->keys);
	}
	changes->keys = NULL;
	changes->count = 0U;
	changes->all = 0;
	changes->serial = 0U;
}

#ifdef OL_DB_TEST_HOOKS
/*
 * Runs the internal CRC-32 accumulator for host unit verification.
 */
uint32_t
ol_db_test_crc32_update(
	uint32_t crc,
	const unsigned char *data,
	size_t length)
{
	uint32_t updated;

	/* Delegates directly to the slice-by-8 CRC-32 accumulator. */
	updated = db_crc32_update(crc, data, length);

	/* Succeeded: returns the updated un-finalized CRC-32 state. */
	return updated;
}
#endif

/* Calls open or the test build's injected replacement. */
static int
db_sys_open(
	const char *path,
	int flags,
	mode_t mode)
{
	int fd;

#ifdef OL_DB_TEST_OPEN_HOOK
	/* Delegates to the test build's fault-injecting open. */
	fd = ol_db_test_open(path, flags, mode);
#else
	/* Opens the path directly with the requested flags and mode. */
	fd = open(path, flags, mode);
#endif

	/* Reports the opened descriptor or -1 with errno set. */
	return fd;
}

/* Calls pwrite or the test build's injected replacement. */
static ssize_t
db_sys_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	ssize_t written;

#ifdef OL_DB_TEST_HOOKS
	/* Delegates to the test build's fault-injecting pwrite. */
	written = ol_db_test_pwrite(fd, buf, count, offset);
#else
	/* Writes directly to the underlying file descriptor. */
	written = pwrite(fd, buf, count, offset);
#endif

	/* Reports bytes written or -1 with errno set. */
	return written;
}

/* Calls fsync or the test build's injected replacement. */
static int
db_sys_fsync(
	int fd)
{
	int result;

#ifdef OL_DB_TEST_HOOKS
	/* Delegates to the test build's fault-injecting fsync. */
	result = ol_db_test_fsync(fd);
#else
	/* Flushes the file descriptor to storage. */
	result = fsync(fd);
#endif

	/* Reports 0 on success or -1 with errno set. */
	return result;
}

/* Calls ftruncate or the test build's injected replacement. */
static int
db_sys_ftruncate(
	int fd,
	off_t length)
{
	int result;

#ifdef OL_DB_TEST_HOOKS
	/* Delegates to the test build's fault-injecting ftruncate. */
	result = ol_db_test_ftruncate(fd, length);
#else
	/* Adjusts the file size to length bytes. */
	result = ftruncate(fd, length);
#endif

	/* Reports 0 on success or -1 with errno set. */
	return result;
}

/* Calls rename or the test build's injected replacement. */
static int
db_sys_rename(
	const char *old_path,
	const char *new_path)
{
	int result;

#ifdef OL_DB_TEST_HOOKS
	/* Delegates to the test build's rename wrapper. */
	result = ol_db_test_rename(old_path, new_path);
#else
	/* Atomically replaces new_path with old_path. */
	result = rename(old_path, new_path);
#endif

	/* Reports 0 on success or -1 with errno set. */
	return result;
}

/* Notifies the test build of a compaction stage boundary. */
static void
db_compact_hook(
	int stage)
{
#ifdef OL_DB_TEST_HOOKS
	/* Allows crash tests to stop the process at each compaction step. */
	ol_db_test_compact_stage(stage);
#else
	/* Compaction hooks are absent in production builds. */
	(void)stage;
#endif
}

/* Decodes a 16-bit unsigned little-endian integer one byte at a time. */
static uint16_t
db_get16(
	const unsigned char *bytes)
{
	uint16_t value;

	/* Combines the low and high bytes in little-endian order. */
	value = (uint16_t)bytes[0];
	value |= (uint16_t)((uint16_t)bytes[1] << 8U);

	/* Returns the decoded 16-bit value. */
	return value;
}

/* Decodes a 32-bit unsigned little-endian integer one byte at a time. */
static uint32_t
db_get32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* Combines all four bytes in little-endian order. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8U;
	value |= (uint32_t)bytes[2] << 16U;
	value |= (uint32_t)bytes[3] << 24U;

	/* Returns the decoded 32-bit value. */
	return value;
}

/* Decodes a 64-bit unsigned little-endian integer one byte at a time. */
static uint64_t
db_get64(
	const unsigned char *bytes)
{
	uint64_t value;

	/* Combines all eight bytes in little-endian order. */
	value = (uint64_t)bytes[0];
	value |= (uint64_t)bytes[1] << 8U;
	value |= (uint64_t)bytes[2] << 16U;
	value |= (uint64_t)bytes[3] << 24U;
	value |= (uint64_t)bytes[4] << 32U;
	value |= (uint64_t)bytes[5] << 40U;
	value |= (uint64_t)bytes[6] << 48U;
	value |= (uint64_t)bytes[7] << 56U;

	/* Returns the decoded 64-bit value. */
	return value;
}

/* Encodes a 16-bit unsigned integer in little-endian byte order. */
static void
db_put16(
	unsigned char *bytes,
	uint16_t value)
{
	/* Stores low byte first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8U) & 0xffU);
}

/* Encodes a 32-bit unsigned integer in little-endian byte order. */
static void
db_put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* Stores bytes from least to most significant. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8U) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16U) & 0xffU);
	bytes[3] = (unsigned char)((value >> 24U) & 0xffU);
}

/* Encodes a 64-bit unsigned integer in little-endian byte order. */
static void
db_put64(
	unsigned char *bytes,
	uint64_t value)
{
	/* Stores bytes from least to most significant. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8U) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16U) & 0xffU);
	bytes[3] = (unsigned char)((value >> 24U) & 0xffU);
	bytes[4] = (unsigned char)((value >> 32U) & 0xffU);
	bytes[5] = (unsigned char)((value >> 40U) & 0xffU);
	bytes[6] = (unsigned char)((value >> 48U) & 0xffU);
	bytes[7] = (unsigned char)((value >> 56U) & 0xffU);
}

/* Populates the 8 x 256 slice-by-8 reflected IEEE CRC-32 lookup tables once. */
static void
db_crc32_init(void)
{
	uint32_t crc;
	unsigned slice;
	unsigned entry;
	unsigned bit;

	/* Builds the primary single-byte table using the reflected IEEE polynomial. */
	for (entry = 0U; entry < 256U; entry++) {
		/* Reduces all eight bits of this byte entry. */
		crc = (uint32_t)entry;
		for (bit = 0U; bit < 8U; bit++) {
			if ((crc & 1U) != 0U)
				crc = (crc >> 1U) ^ DB_CRC32_POLY;
			else
				crc >>= 1U;
		}

		/* Records the single-byte CRC remainder. */
		db_crc32_tables[0][entry] = crc;
	}

	/* Derives higher slices so table[s][b] gives the CRC of byte b followed by s zero bytes. */
	for (slice = 1U; slice < 8U; slice++) {
		/* Advances each byte entry by one additional zero byte. */
		for (entry = 0U; entry < 256U; entry++) {
			crc = db_crc32_tables[slice - 1U][entry];
			db_crc32_tables[slice][entry] =
				(crc >> 8U) ^ db_crc32_tables[0][crc & 0xffU];
		}
	}
}

/* Updates a running IEEE CRC-32 accumulator over data bytes. */
static uint32_t
db_crc32_update(
	uint32_t crc,
	const unsigned char *data,
	size_t length)
{
	size_t i;

	/* Leaves the accumulator unchanged for empty input. */
	if (length == 0U)
		return crc;

	/* Populates the lookup tables once safely across concurrent threads. */
	(void)pthread_once(&db_crc32_once, db_crc32_init);

	/* Folds eight bytes per step by reading individual bytes regardless of endianness. */
	i = 0U;
	while (length - i >= 8U) {
		crc = db_crc32_tables[7][(crc ^ (uint32_t)data[i]) & 0xffU] ^
		      db_crc32_tables[6][((crc >> 8U) ^ (uint32_t)data[i + 1U]) & 0xffU] ^
		      db_crc32_tables[5][((crc >> 16U) ^ (uint32_t)data[i + 2U]) & 0xffU] ^
		      db_crc32_tables[4][((crc >> 24U) ^ (uint32_t)data[i + 3U]) & 0xffU] ^
		      db_crc32_tables[3][data[i + 4U]] ^
		      db_crc32_tables[2][data[i + 5U]] ^
		      db_crc32_tables[1][data[i + 6U]] ^
		      db_crc32_tables[0][data[i + 7U]];
		i += 8U;
	}

	/* Folds any remaining trailing bytes with the primary single-byte table. */
	while (i < length) {
		crc = (crc >> 8U) ^ db_crc32_tables[0][(crc ^ (uint32_t)data[i]) & 0xffU];
		i++;
	}

	/* Returns the updated un-finalized CRC-32 state. */
	return crc;
}

/* Computes the IEEE CRC-32 covering nonce, payload length, serial and payload. */
static uint32_t
db_frame_crc(
	const unsigned char nonce[DB_NONCE_LEN],
	const unsigned char hdr[DB_FRAME_HEADER_LEN],
	const unsigned char *payload,
	size_t payload_len)
{
	uint32_t crc;

	/* Feeds the file nonce first so frames from other files never match. */
	crc = 0xffffffffU;
	crc = db_crc32_update(crc, nonce, DB_NONCE_LEN);

	/* Feeds the encoded payload length (bytes 4..7) and serial (bytes 8..15). */
	crc = db_crc32_update(crc, hdr + 4U, 12U);

	/* Feeds the payload bytes when non-empty. */
	if (payload_len > 0U)
		crc = db_crc32_update(crc, payload, payload_len);

	/* Finalizes the IEEE CRC-32 by inverting all bits. */
	return crc ^ 0xffffffffU;
}

/* Fills a buffer with cryptographically strong random bytes from the kernel. */
static int
db_random_bytes(
	unsigned char *buf,
	size_t length)
{
	size_t done;
	ssize_t got;

	/* Loops over signals and short reads until all requested bytes arrive. */
	done = 0U;
	while (done < length) {
		got = getrandom(buf + done, length - done, 0U);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (got == 0)
			return EIO;
		done += (size_t)got;
	}

	/* Succeeded: buf holds length fresh random bytes. */
	return 0;
}

/* Checks that a key is valid UTF-8 with no NUL and no C0 or C1 control bytes. */
static int
db_key_valid(
	const unsigned char *data,
	size_t length)
{
	size_t i;
	size_t k;
	size_t need;
	uint32_t code;
	uint32_t smallest;
	unsigned char byte;

	/* Rejects empty keys and keys exceeding the maximum byte length. */
	if (length == 0U || length > OL_DB_KEY_MAX)
		return 0;

	/* Decodes and validates every UTF-8 scalar value. */
	i = 0U;
	while (i < length) {
		byte = data[i];
		if (byte < 0x80U) {
			if (byte < 0x20U || byte == 0x7fU)
				return 0;
			i++;
			continue;
		}

		/* Determines expected continuation length from the lead byte. */
		if (byte >= 0xc2U && byte <= 0xdfU) {
			need = 1U;
			code = (uint32_t)(byte & 0x1fU);
			smallest = 0x80U;
		} else if (byte >= 0xe0U && byte <= 0xefU) {
			need = 2U;
			code = (uint32_t)(byte & 0x0fU);
			smallest = 0x800U;
		} else if (byte >= 0xf0U && byte <= 0xf4U) {
			need = 3U;
			code = (uint32_t)(byte & 0x07U);
			smallest = 0x10000U;
		} else {
			return 0;
		}

		/* Rejects truncated multi-byte sequences. */
		if (need > length - i - 1U)
			return 0;

		/* Verifies and accumulates continuation bytes. */
		for (k = 1U; k <= need; k++) {
			byte = data[i + k];
			if ((byte & 0xc0U) != 0x80U)
				return 0;
			code = (code << 6U) | (uint32_t)(byte & 0x3fU);
		}

		/* Rejects overlong forms, surrogates, out-of-range scalars and C1 controls. */
		if (code < smallest || code > 0x10ffffU)
			return 0;
		if ((code >= 0xd800U && code <= 0xdfffU) || code <= 0x9fU)
			return 0;

		i += need + 1U;
	}

	/* Succeeded: key is valid UTF-8 with no control characters. */
	return 1;
}

/* Compares two keys in unsigned lexicographical byte order. */
static int
db_key_cmp(
	const char *a,
	size_t a_len,
	const char *b,
	size_t b_len)
{
	size_t common;
	int cmp;

	/* Compares the common prefix as unsigned bytes. */
	common = a_len;
	if (b_len < common)
		common = b_len;
	if (common > 0U) {
		cmp = memcmp(a, b, common);
		if (cmp < 0)
			return -1;
		if (cmp > 0)
			return 1;
	}

	/* Breaks prefix ties by key length. */
	if (a_len < b_len)
		return -1;
	if (a_len > b_len)
		return 1;

	/* Equal keys. */
	return 0;
}

/* Reads exactly count bytes at offset, retrying signals and short reads. */
static int
db_pread_all(
	int fd,
	void *buf,
	size_t count,
	uint64_t offset)
{
	unsigned char *bytes;
	size_t done;
	ssize_t got;

	/* Loops until all requested bytes are read or EOF/error occurs. */
	bytes = buf;
	done = 0U;
	while (done < count) {
		got = pread(fd, bytes + done, count - done, (off_t)(offset + (uint64_t)done));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (got == 0)
			return EIO;
		done += (size_t)got;
	}

	/* Succeeded: count bytes were read. */
	return 0;
}

/* Writes exactly count bytes at offset, retrying signals and short writes. */
static int
db_pwrite_all(
	int fd,
	const void *buf,
	size_t count,
	uint64_t offset)
{
	const unsigned char *bytes;
	size_t done;
	ssize_t written;

	/* Loops until all bytes are written or a write failure occurs. */
	bytes = buf;
	done = 0U;
	while (done < count) {
		written = db_sys_pwrite(fd, bytes + done, count - done, (off_t)(offset + (uint64_t)done));
		if (written < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (written == 0)
			return EIO;
		done += (size_t)written;
	}

	/* Succeeded: count bytes were written. */
	return 0;
}

/* Flushes a directory's metadata after file creation, rename or unlink. */
static int
db_fsync_dir(
	const char *dir_path)
{
	int dir_fd;
	int result;
	int error;

	/* Opens the directory read-only with close-on-exec. */
	dir_fd = open(dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir_fd < 0)
		return errno;

	/* Flushes directory entries to durable storage. */
	result = db_sys_fsync(dir_fd);
	error = 0;
	if (result != 0)
		error = errno;
	(void)close(dir_fd);

	/* Reports a failed directory fsync. */
	if (error != 0)
		return error;

	/* Succeeded: directory entry changes are durable. */
	return 0;
}

/* Splits a file path into allocated parent directory and base file name copies. */
static int
db_split_path(
	const char *path,
	char **dir_out,
	char **base_out)
{
	const char *slash;
	const char *base;
	size_t dir_len;
	char *dir_copy;
	char *base_copy;
	int is_dot;
	int is_dotdot;

	/* Finds the final path separator. */
	slash = strrchr(path, '/');
	if (slash == NULL) {
		dir_copy = strdup(".");
		base = path;
	} else if (slash == path) {
		dir_copy = strdup("/");
		base = slash + 1;
	} else {
		dir_len = (size_t)(slash - path);
		dir_copy = malloc(dir_len + 1U);
		if (dir_copy != NULL) {
			memcpy(dir_copy, path, dir_len);
			dir_copy[dir_len] = '\0';
		}
		base = slash + 1;
	}
	if (dir_copy == NULL)
		return ENOMEM;

	/* Rejects paths that do not end with a normal file name. */
	is_dot = strcmp(base, ".");
	is_dotdot = strcmp(base, "..");
	if (base[0] == '\0' || is_dot == 0 || is_dotdot == 0) {
		free(dir_copy);
		return EINVAL;
	}

	/* Copies the base name. */
	base_copy = strdup(base);
	if (base_copy == NULL) {
		free(dir_copy);
		return ENOMEM;
	}

	*dir_out = dir_copy;
	*base_out = base_copy;

	/* Succeeded: caller owns both strings. */
	return 0;
}

/* Concatenates a prefix path and a suffix into a newly allocated string. */
static char *
db_join_suffix(
	const char *prefix,
	const char *suffix)
{
	size_t a_len;
	size_t b_len;
	char *joined;

	/* Allocates exact room for both parts and the terminating NUL. */
	a_len = strlen(prefix);
	b_len = strlen(suffix);
	joined = malloc(a_len + b_len + 1U);
	if (joined == NULL)
		return NULL;

	/* Copies both parts consecutively. */
	memcpy(joined, prefix, a_len);
	memcpy(joined + a_len, suffix, b_len + 1U);

	/* Succeeded: caller owns the joined string. */
	return joined;
}

/* Formats the 32-byte duplicated file header from an 8-byte nonce. */
static void
db_build_header(
	unsigned char header[DB_HEADER_LEN],
	const unsigned char nonce[DB_NONCE_LEN])
{
	/* Writes the first copy of magic and nonce. */
	memcpy(header, db_header_magic, DB_HEADER_MAGIC_LEN);
	memcpy(header + DB_HEADER_MAGIC_LEN, nonce, DB_NONCE_LEN);

	/* Duplicates the first copy into the second 16 bytes. */
	memcpy(header + DB_HEADER_COPY_LEN, header, DB_HEADER_COPY_LEN);
}

/* Tells whether every byte in bytes[0..length-1] is zero. */
static int
db_bytes_all_zero(
	const unsigned char *bytes,
	size_t length)
{
	size_t i;

	/* Scans every byte for any nonzero value. */
	for (i = 0U; i < length; i++) {
		if (bytes[i] != 0U)
			return 0;
	}

	/* All bytes are zero. */
	return 1;
}

/* Tells whether 8 bytes have the form "OLDB" followed by four ASCII digits. */
static int
db_is_version_magic(
	const unsigned char magic[DB_HEADER_MAGIC_LEN])
{
	size_t i;

	/* Checks the fixed 4-byte ASCII prefix. */
	if (magic[0] != 'O' || magic[1] != 'L' || magic[2] != 'D' || magic[3] != 'B')
		return 0;

	/* Checks that the trailing four version bytes are ASCII digits. */
	for (i = 4U; i < DB_HEADER_MAGIC_LEN; i++) {
		if (magic[i] < '0' || magic[i] > '9')
			return 0;
	}

	/* Matches the versioned header magic pattern. */
	return 1;
}

/*
 * Tells whether a file header belongs to a format version other than OLDB0001.
 *
 * For files of 8 to 31 bytes only the leading 8 bytes are inspected; for files
 * of 32 bytes or more both 16-byte copies are checked.  If neither copy is
 * OLDB0001 and at least one copy is "OLDB" plus four digits, returns 1 so the
 * caller refuses the file with ENOTSUP without modifying it.
 */
static int
db_header_is_newer_version(
	const unsigned char *bytes,
	size_t length)
{
	int c0_v1;
	int c1_v1;
	int c0_ver;
	int c1_ver;
	int cmp;

	/* Files shorter than the 8-byte magic cannot identify a format version. */
	if (length < DB_HEADER_MAGIC_LEN)
		return 0;

	/* Inspects the first copy's 8-byte magic. */
	cmp = memcmp(bytes, db_header_magic, DB_HEADER_MAGIC_LEN);
	c0_v1 = 0;
	if (cmp == 0)
		c0_v1 = 1;
	c0_ver = db_is_version_magic(bytes);

	/* For 8..31 byte files, inspects only the leading 8 bytes. */
	if (length < DB_HEADER_LEN) {
		if (c0_v1 != 0)
			return 0;
		if (c0_ver != 0)
			return 1;
		return 0;
	}

	/* Inspects the second copy's 8-byte magic for full 32-byte headers. */
	cmp = memcmp(bytes + DB_HEADER_COPY_LEN, db_header_magic, DB_HEADER_MAGIC_LEN);
	c1_v1 = 0;
	if (cmp == 0)
		c1_v1 = 1;
	c1_ver = db_is_version_magic(bytes + DB_HEADER_COPY_LEN);

	/* Any OLDB0001 copy means this file is our version (possibly damaged). */
	if (c0_v1 != 0 || c1_v1 != 0)
		return 0;

	/* Another OLDBdddd version with no OLDB0001 copy must be left untouched. */
	if (c0_ver != 0 || c1_ver != 0)
		return 1;

	/* Not a recognized newer format version. */
	return 0;
}

/* Tells whether a short file (< 32 bytes) looks like an unfinished initial header. */
static int
db_header_is_truncated_prefix(
	const unsigned char *bytes,
	size_t length)
{
	size_t i;
	size_t magic_check;
	int all_zero;
	int second_zero;

	/* Accepts an all-zero partial header. */
	all_zero = db_bytes_all_zero(bytes, length);
	if (all_zero != 0)
		return 1;

	/* Verifies bytes 0..min(length, 8) match the header magic prefix. */
	magic_check = length;
	if (magic_check > DB_HEADER_MAGIC_LEN)
		magic_check = DB_HEADER_MAGIC_LEN;
	for (i = 0U; i < magic_check; i++) {
		if (bytes[i] != db_header_magic[i])
			return 0;
	}

	/* Verifies any bytes present in the second copy match the first copy or are zero. */
	if (length > DB_HEADER_COPY_LEN) {
		second_zero = db_bytes_all_zero(bytes + DB_HEADER_COPY_LEN, length - DB_HEADER_COPY_LEN);
		if (second_zero == 0) {
			for (i = DB_HEADER_COPY_LEN; i < length; i++) {
				if (bytes[i] != bytes[i - DB_HEADER_COPY_LEN])
					return 0;
			}
		}
	}

	/* Succeeded: bytes are consistent with truncation before the first commit. */
	return 1;
}

/* Checks with lstat whether "<path>.damaged" exists, failing on errors other than ENOENT. */
static int
db_check_damaged_marker(
	const struct ol_db *db,
	int *exists_out)
{
	struct stat st;
	char *dmg_path;
	int stat_result;
	int error;

	/* Initializes the output flag before checking the filesystem. */
	*exists_out = 0;

	/* Builds the sibling marker path "<path>.damaged". */
	dmg_path = db_join_suffix(db->path, ".damaged");
	if (dmg_path == NULL)
		return ENOMEM;

	/* Probes marker existence without following symbolic links. */
	stat_result = lstat(dmg_path, &st);
	error = 0;
	if (stat_result != 0)
		error = errno;
	free(dmg_path);
	if (stat_result == 0) {
		*exists_out = 1;
		return 0;
	}
	if (error == ENOENT)
		return 0;

	/* Propagates unexpected filesystem errors so open refuses the table. */
	return error;
}

/* Creates and durably flushes the empty "<path>.damaged" marker and its directory. */
static int
db_create_damaged_marker(
	const struct ol_db *db)
{
	char *dmg_path;
	int dmg_fd;
	int sync_result;
	int close_result;
	int error;

	/* Builds the sibling marker path "<path>.damaged". */
	dmg_path = db_join_suffix(db->path, ".damaged");
	if (dmg_path == NULL)
		return ENOMEM;

	/* Opens or creates the empty 0600 marker without truncating an existing one. */
	dmg_fd = db_sys_open(dmg_path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	error = 0;
	if (dmg_fd < 0)
		error = errno;
	free(dmg_path);
	if (dmg_fd < 0)
		return error;

	/* Flushes the marker file and checks both fsync and close. */
	sync_result = db_sys_fsync(dmg_fd);
	if (sync_result != 0)
		error = errno;
	close_result = close(dmg_fd);
	if (error == 0 && close_result != 0)
		error = errno;
	if (error != 0)
		return error;

	/* Flushes the parent directory so the marker survives power loss before rename. */
	error = db_fsync_dir(db->dir_path);
	if (error != 0)
		return error;

	/* Succeeded: the persistent damage marker is durable on disk. */
	return 0;
}

/* Frees a live index and its keys, and leaves it empty. */
static void
db_index_clear(
	struct db_index *index)
{
	/* Releases the entries and the one buffer of keys. */
	free(index->entries);
	free(index->keys.bytes);
	memset(index, 0, sizeof(*index));
}

/*
 * Copies the live keys into a new buffer once the dead bytes are more than half
 * of the buffer and more than DB_KEYS_PACK_MIN.  Without the memory for the new
 * buffer nothing changes, and a later commit tries again.
 */
static void
db_index_pack(
	struct db_index *index)
{
	char *packed;
	const char *key;
	size_t size;
	size_t length;
	size_t i;
	uint32_t at;
#ifdef OL_DB_TEST_PACK_HOOK
	int refused;
#endif

	/* Leaves the keys alone until the dead bytes are worth a copy. */
	if (index->keys.waste <= index->keys.used / 2U)
		return;
	if (index->keys.waste <= DB_KEYS_PACK_MIN)
		return;

#ifdef OL_DB_TEST_PACK_HOOK
	/* A test may refuse the pack, as a lack of memory would. */
	refused = ol_db_test_pack(index->keys.used, index->keys.waste);
	if (refused != 0)
		return;
#endif

	/* Takes the whole new buffer first, so nothing can fail part way; an index with no keys needs none. */
	size = index->keys.used - index->keys.waste;
	packed = NULL;
	if (size > 0U) {
		packed = malloc(size);
		if (packed == NULL)
			return;
	}

	/* Copies the keys in the order of the index and repoints each entry. */
	at = 0U;
	for (i = 0U; i < index->count; i++) {
		key = db_index_key(index, i, &length);
		memcpy(packed + at, key - DB_KEY_LENGTH_LEN, length + DB_KEY_EXTRA);
		index->entries[i].key_at = at;
		at += (uint32_t)(length + DB_KEY_EXTRA);
	}

	/* Publishes the new buffer, which holds no dead bytes. */
	free(index->keys.bytes);
	index->keys.bytes = packed;
	index->keys.used = size;
	index->keys.size = size;
	index->keys.waste = 0U;
}

/* Returns the key of the entry at a place in the index, and its length. */
static const char *
db_index_key(
	const struct db_index *index,
	size_t at,
	size_t *length)
{
	const char *key;

	/* Reads the key where the entry names it. */
	key = db_keys_read(&index->keys, index->entries[at].key_at, length);

	/* The key, good until the buffer moves. */
	return key;
}

/* Returns the key stored at a position in a key buffer, and its length. */
static const char *
db_keys_read(
	const struct db_keys *keys,
	uint32_t at,
	size_t *length)
{
	const char *record;

	/* The two bytes of length come first, at a position that need not be even. */
	record = keys->bytes + at;
	*length = db_get16((const unsigned char *)record);

	/* The key itself, which a NUL follows. */
	return record + DB_KEY_LENGTH_LEN;
}

/*
 * Makes room for more bytes of keys.  Returns ENOSPC if their positions would
 * not fit in 32 bits, or ENOMEM; either leaves the buffer as it was.
 */
static int
db_keys_reserve(
	struct db_keys *keys,
	size_t more)
{
	char *grown;
	size_t need;
	size_t size;

	/* Does nothing when the room is there already. */
	if (more <= keys->size - keys->used)
		return 0;

	/* A position past 32 bits could not be named by an entry. */
	if (more > UINT32_MAX - keys->used)
		return ENOSPC;
	need = keys->used + more;

	/* Grows by an eighth at least, so the dead room stays small. */
	size = keys->size + keys->size / 8U;
	if (size < need)
		size = need;
	if (size < DB_KEYS_SIZE_MIN)
		size = DB_KEYS_SIZE_MIN;
	grown = realloc(keys->bytes, size);
	if (grown == NULL)
		return ENOMEM;
	keys->bytes = grown;
	keys->size = size;

	/* Succeeded: more bytes fit. */
	return 0;
}

/* Appends a key to a buffer that has room for it, and returns its position. */
static uint32_t
db_keys_push(
	struct db_keys *keys,
	const char *key,
	size_t length)
{
	char *record;
	uint32_t at;

	/* Writes the length, the key and its NUL after what is there. */
	at = (uint32_t)keys->used;
	record = keys->bytes + at;
	db_put16((unsigned char *)record, (uint16_t)length);
	memcpy(record + DB_KEY_LENGTH_LEN, key, length);
	record[DB_KEY_LENGTH_LEN + length] = '\0';
	keys->used += length + DB_KEY_EXTRA;

	/* Where the key is. */
	return at;
}

/* Frees a temporary load list and any keys still owned by it. */
static void
db_load_list_free(
	struct db_load_list *list)
{
	/* Frees the records and the keys, and empties the list. */
	free(list->items);
	free(list->keys.bytes);
	memset(list, 0, sizeof(*list));
}

/* Points every record of a load list at its key, once no more keys will be added. */
static void
db_load_list_point(
	struct db_load_list *list)
{
	size_t length;
	size_t i;

	/* The buffer has stopped moving, so the pointers stay good. */
	for (i = 0U; i < list->count; i++)
		list->items[i].key = db_keys_read(&list->keys, list->items[i].key_at, &length);
}

/* Appends one decoded record to a load list with an increasing file order tag. */
static int
db_load_list_push(
	struct db_load_list *list,
	unsigned op,
	const unsigned char *key,
	uint16_t key_len,
	uint64_t val_offset,
	uint32_t val_len)
{
	struct db_load_rec *grown;
	size_t new_cap;
	int error;

	/* Grows the backing array when full. */
	if (list->count == list->capacity) {
		new_cap = 64U;
		if (list->capacity > 0U)
			new_cap = list->capacity * 2U;
		grown = realloc(list->items, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		list->items = grown;
		list->capacity = new_cap;
	}

	/* Keeps the key in the list's buffer. */
	error = db_keys_reserve(&list->keys, (size_t)key_len + DB_KEY_EXTRA);
	if (error != 0)
		return error;

	/* Records the operation, value location and monotonic order tag. */
	list->items[list->count].key = NULL;
	list->items[list->count].key_at = db_keys_push(&list->keys, (const char *)key, key_len);
	list->items[list->count].key_len = key_len;
	list->items[list->count].val_offset = val_offset;
	list->items[list->count].val_len = val_len;
	list->items[list->count].op = op;
	list->items[list->count].order = list->next_order;
	list->count++;
	list->next_order++;

	/* Succeeded: record is stored in the load list. */
	return 0;
}

/* qsort comparator ordering load records by key ascending, then file order ascending. */
static int
db_load_rec_cmp(
	const void *a,
	const void *b)
{
	const struct db_load_rec *ra;
	const struct db_load_rec *rb;
	int cmp;

	/* Compares keys first. */
	ra = a;
	rb = b;
	cmp = db_key_cmp(ra->key, ra->key_len, rb->key, rb->key_len);
	if (cmp != 0)
		return cmp;

	/* Breaks equal-key ties by original file order so the last record sits last. */
	if (ra->order < rb->order)
		return -1;
	if (ra->order > rb->order)
		return 1;

	/* Identical order. */
	return 0;
}

/* qsort comparator ordering batch item pointers by key ascending, then batch order ascending. */
static int
db_batch_ptr_cmp(
	const void *a,
	const void *b)
{
	const struct db_batch_item *const *pa;
	const struct db_batch_item *const *pb;
	int cmp;

	/* Compares keys first. */
	pa = a;
	pb = b;
	cmp = db_key_cmp((*pa)->key, (*pa)->key_len, (*pb)->key, (*pb)->key_len);
	if (cmp != 0)
		return cmp;

	/* Breaks equal-key ties by insertion order so the later operation wins. */
	if ((*pa)->order < (*pb)->order)
		return -1;
	if ((*pa)->order > (*pb)->order)
		return 1;

	/* Identical order. */
	return 0;
}

/* qsort comparator ordering backup entries newest-first so excess tails can be unlinked. */
static int
db_bad_entry_cmp(
	const void *a,
	const void *b)
{
	const struct db_bad_entry *ea;
	const struct db_bad_entry *eb;
	int cmp;

	/* Orders larger timestamps first. */
	ea = a;
	eb = b;
	if (ea->sec > eb->sec)
		return -1;
	if (ea->sec < eb->sec)
		return 1;

	/* Orders larger same-second collision suffixes first. */
	if (ea->sub > eb->sub)
		return -1;
	if (ea->sub < eb->sub)
		return 1;

	/* Breaks remaining ties deterministically by name descending. */
	cmp = strcmp(eb->name, ea->name);
	if (cmp < 0)
		return -1;
	if (cmp > 0)
		return 1;

	/* Equal entries. */
	return 0;
}

/* Validates every record header and UTF-8 key within a frame payload. */
static int
db_validate_payload(
	const unsigned char *payload,
	size_t payload_len)
{
	size_t pos;
	unsigned op;
	uint16_t key_len;
	uint32_t val_len;
	size_t rec_body;
	int valid;

	/* Walks every record to verify structure reaches payload_len exactly. */
	pos = 0U;
	while (pos < payload_len) {
		if (payload_len - pos < DB_RECORD_HEADER_LEN)
			return EBADMSG;
		op = payload[pos];
		if (op != DB_OP_PUT && op != DB_OP_DELETE)
			return EBADMSG;
		if (payload[pos + 1U] != 0U)
			return EBADMSG;
		key_len = db_get16(payload + pos + 2U);
		val_len = db_get32(payload + pos + 4U);
		if (key_len == 0U || key_len > OL_DB_KEY_MAX)
			return EBADMSG;
		if (op == DB_OP_PUT && val_len > OL_DB_VALUE_MAX)
			return EBADMSG;
		if (op == DB_OP_DELETE && val_len != 0U)
			return EBADMSG;

		/* Verifies the key and value fit within the remaining payload. */
		pos += DB_RECORD_HEADER_LEN;
		rec_body = (size_t)key_len + (size_t)val_len;
		if (rec_body > payload_len - pos)
			return EBADMSG;

		/* Verifies the key is valid UTF-8 with no NUL or control characters. */
		valid = db_key_valid(payload + pos, (size_t)key_len);
		if (valid == 0)
			return EBADMSG;

		pos += rec_body;
	}

	/* Succeeded: all records in the payload are well-formed. */
	return 0;
}

/* Appends all records from a validated frame payload into a load list. */
static int
db_decode_frame_into(
	const unsigned char *payload,
	size_t payload_len,
	uint64_t payload_offset,
	struct db_load_list *list)
{
	size_t pos;
	unsigned op;
	uint16_t key_len;
	uint32_t val_len;
	uint64_t val_offset;
	int error;

	/* Walks every validated record and records its value offset in the file. */
	pos = 0U;
	while (pos < payload_len) {
		op = payload[pos];
		key_len = db_get16(payload + pos + 2U);
		val_len = db_get32(payload + pos + 4U);
		pos += DB_RECORD_HEADER_LEN;
		val_offset = payload_offset + (uint64_t)pos + (uint64_t)key_len;
		error = db_load_list_push(list, op, payload + pos, key_len, val_offset, val_len);
		if (error != 0)
			return error;
		pos += (size_t)key_len + (size_t)val_len;
	}

	/* Succeeded: every record in the frame is appended to list. */
	return 0;
}

/*
 * Reads and fully validates one frame starting at pos.
 *
 * Returns 0 if magic, length, reserved word, serial > min_serial, nonce-keyed
 * CRC-32 and every record in the payload are valid, EBADMSG if the frame does
 * not match, or ENOMEM/errno on allocation or I/O failure.
 */
static int
db_read_valid_frame(
	int fd,
	uint64_t pos,
	uint64_t file_size,
	const unsigned char nonce[DB_NONCE_LEN],
	uint64_t min_serial,
	uint32_t *payload_len_out,
	uint64_t *serial_out,
	unsigned char **buf_ptr,
	size_t *buf_cap)
{
	unsigned char hdr[DB_FRAME_HEADER_LEN];
	unsigned char *grown;
	uint32_t magic;
	uint32_t payload_len;
	uint64_t serial;
	uint32_t stored_crc;
	uint32_t reserved;
	uint32_t computed_crc;
	int error;

	/* Requires enough bytes left for at least the 24-byte frame header. */
	if (pos > file_size || file_size - pos < DB_FRAME_HEADER_LEN)
		return EBADMSG;

	/* Reads the 24-byte frame header. */
	error = db_pread_all(fd, hdr, DB_FRAME_HEADER_LEN, pos);
	if (error != 0)
		return error;

	/* Decodes and validates every header field before reading the payload. */
	magic = db_get32(hdr);
	payload_len = db_get32(hdr + 4U);
	serial = db_get64(hdr + 8U);
	stored_crc = db_get32(hdr + 16U);
	reserved = db_get32(hdr + 20U);
	if (magic != DB_FRAME_MAGIC)
		return EBADMSG;
	if (reserved != 0U)
		return EBADMSG;
	if (payload_len > OL_DB_PAYLOAD_MAX)
		return EBADMSG;
	if ((uint64_t)DB_FRAME_HEADER_LEN + (uint64_t)payload_len > file_size - pos)
		return EBADMSG;
	if (serial <= min_serial)
		return EBADMSG;

	/* Ensures the reusable payload scratch buffer can hold this payload. */
	if ((size_t)payload_len > *buf_cap) {
		grown = realloc(*buf_ptr, (size_t)payload_len);
		if (grown == NULL)
			return ENOMEM;
		*buf_ptr = grown;
		*buf_cap = (size_t)payload_len;
	}

	/* Reads the payload bytes when non-empty. */
	if (payload_len > 0U) {
		error = db_pread_all(fd, *buf_ptr, (size_t)payload_len, pos + DB_FRAME_HEADER_LEN);
		if (error != 0)
			return error;
	}

	/* Verifies the CRC-32 covering this file's nonce, length, serial and payload. */
	computed_crc = db_frame_crc(nonce, hdr, *buf_ptr, (size_t)payload_len);
	if (computed_crc != stored_crc)
		return EBADMSG;

	/* Verifies every record inside the payload is well-formed. */
	error = db_validate_payload(*buf_ptr, (size_t)payload_len);
	if (error != 0)
		return error;

	*payload_len_out = payload_len;
	*serial_out = serial;

	/* Succeeded: *buf_ptr holds the validated payload. */
	return 0;
}

/*
 * Scans forward byte-by-byte from start_pos for the next valid frame matching
 * nonce and serial > min_serial.
 *
 * Returns 0 with the matched offset and payload in *buf_ptr, ENOENT if no
 * valid frame exists in the remainder of the file, or an I/O or memory errno.
 */
static int
db_find_next_frame(
	int fd,
	uint64_t start_pos,
	uint64_t file_size,
	const unsigned char nonce[DB_NONCE_LEN],
	uint64_t min_serial,
	uint64_t *found_pos,
	uint32_t *payload_len_out,
	uint64_t *serial_out,
	unsigned char **buf_ptr,
	size_t *buf_cap)
{
	unsigned char *scan_buf;
	const unsigned char *hit;
	uint64_t chunk_pos;
	uint64_t candidate;
	size_t chunk_len;
	size_t search_limit;
	size_t idx;
	int error;

	/* Stops immediately if fewer than 24 bytes remain in the file. */
	if (start_pos > file_size || file_size - start_pos < DB_FRAME_HEADER_LEN)
		return ENOENT;

	/* Allocates one 64 KiB scan window on the heap. */
	scan_buf = malloc(DB_IO_CHUNK);
	if (scan_buf == NULL)
		return ENOMEM;

	/* Scans overlapping chunks looking for the 4-byte frame magic. */
	chunk_pos = start_pos;
	while (chunk_pos + DB_FRAME_HEADER_LEN <= file_size) {
		chunk_len = DB_IO_CHUNK;
		if (file_size - chunk_pos < (uint64_t)chunk_len)
			chunk_len = (size_t)(file_size - chunk_pos);
		error = db_pread_all(fd, scan_buf, chunk_len, chunk_pos);
		if (error != 0) {
			free(scan_buf);
			return error;
		}

		/* Searches up to the last byte where a 4-byte magic can begin in this chunk. */
		if (chunk_len < 4U)
			break;
		search_limit = chunk_len - 3U;
		idx = 0U;
		while (idx < search_limit) {
			hit = memchr(scan_buf + idx, 0x4f, search_limit - idx);
			if (hit == NULL)
				break;
			idx = (size_t)(hit - scan_buf);
			if (scan_buf[idx + 1U] == 0x46U &&
			    scan_buf[idx + 2U] == 0x52U &&
			    scan_buf[idx + 3U] == 0x4dU) {
				candidate = chunk_pos + (uint64_t)idx;
				if (candidate + DB_FRAME_HEADER_LEN <= file_size) {
					error = db_read_valid_frame(fd,
								    candidate,
								    file_size,
								    nonce,
								    min_serial,
								    payload_len_out,
								    serial_out,
								    buf_ptr,
								    buf_cap);
					if (error == 0) {
						*found_pos = candidate;
						free(scan_buf);
						return 0;
					}
					if (error != EBADMSG) {
						free(scan_buf);
						return error;
					}
				}
			}
			idx++;
		}

		/* Advances with a 3-byte overlap so a magic straddling chunks is not missed. */
		if (chunk_pos + (uint64_t)chunk_len >= file_size)
			break;
		chunk_pos += (uint64_t)(chunk_len - 3U);
	}

	free(scan_buf);

	/* Reports that no valid frame follows start_pos. */
	return ENOENT;
}

/*
 * Checks whether a corrupted frame at pos has a readable header whose declared
 * end lies strictly before file_size, proving further frames followed it.
 */
static int
db_bad_tail_shows_more(
	int fd,
	uint64_t pos,
	uint64_t file_size,
	uint64_t prev_serial,
	int *more_out)
{
	unsigned char hdr[DB_FRAME_HEADER_LEN];
	uint32_t magic;
	uint32_t payload_len;
	uint64_t serial;
	uint32_t reserved;
	uint64_t frame_end;
	int error;

	/* Defaults to false when fewer than 24 header bytes remain. */
	*more_out = 0;
	if (pos > file_size || file_size - pos < DB_FRAME_HEADER_LEN)
		return 0;

	/* Reads the candidate frame header at pos. */
	error = db_pread_all(fd, hdr, DB_FRAME_HEADER_LEN, pos);
	if (error != 0)
		return error;

	/* Requires a valid magic, zero reserved word, bounded length and next serial. */
	magic = db_get32(hdr);
	payload_len = db_get32(hdr + 4U);
	serial = db_get64(hdr + 8U);
	reserved = db_get32(hdr + 20U);
	if (magic != DB_FRAME_MAGIC || reserved != 0U || payload_len > OL_DB_PAYLOAD_MAX)
		return 0;
	if (prev_serial == UINT64_MAX || serial != prev_serial + 1U)
		return 0;

	/* Sets *more_out when bytes remain past this frame's declared end. */
	frame_end = pos + (uint64_t)DB_FRAME_HEADER_LEN + (uint64_t)payload_len;
	if (frame_end < file_size)
		*more_out = 1;

	/* Succeeded: header inspection completed. */
	return 0;
}

/*
 * Re-verifies every frame from the header to file_size before compaction.
 *
 * Returns 0 when all frames match their nonce-keyed CRC-32 and end at
 * file_size with expected_serial, ENOMEM on scratch allocation failure, or
 * EBADMSG/errno if any frame or size check fails.
 */
static int
db_verify_frames(
	int fd,
	uint64_t file_size,
	const unsigned char nonce[DB_NONCE_LEN],
	uint64_t expected_serial)
{
	struct stat st;
	unsigned char *buf;
	size_t buf_cap;
	uint64_t pos;
	uint64_t serial;
	uint64_t frame_serial;
	uint32_t payload_len;
	int stat_result;
	int error;

	/* Confirms the on-disk file length still matches file_size. */
	stat_result = fstat(fd, &st);
	if (stat_result != 0)
		return errno;
	if (st.st_size < 0 || (uint64_t)st.st_size != file_size)
		return EBADMSG;
	if (file_size < DB_HEADER_LEN)
		return EBADMSG;

	/* Walks every frame in sequence and checks its CRC-32 and record layout. */
	buf = NULL;
	buf_cap = 0U;
	pos = DB_HEADER_LEN;
	serial = 0U;
	while (pos < file_size) {
		error = db_read_valid_frame(fd,
					    pos,
					    file_size,
					    nonce,
					    serial,
					    &payload_len,
					    &frame_serial,
					    &buf,
					    &buf_cap);
		if (error != 0) {
			free(buf);
			return error;
		}
		serial = frame_serial;
		pos += (uint64_t)DB_FRAME_HEADER_LEN + (uint64_t)payload_len;
	}
	free(buf);

	/* Requires exact coverage up to file_size and the expected final serial. */
	if (pos != file_size || serial != expected_serial)
		return EBADMSG;

	/* Succeeded: every frame on disk passed verification. */
	return 0;
}

/* Sorts a load list once and builds the deduplicated live sorted index. */
static int
db_build_index_from_list(
	struct db_load_list *list,
	struct db_index *index,
	uint64_t *live_bytes_out)
{
	struct db_entry *entries;
	size_t i;
	size_t live_count;
	size_t out;
	size_t waste;
	uint64_t live_bytes;
	int cmp;

	/* Handles an empty load list without allocating. */
	memset(index, 0, sizeof(*index));
	*live_bytes_out = 0U;
	if (list->count == 0U)
		return 0;

	/* Sorts all loaded records once by key and file order. */
	db_load_list_point(list);
	qsort(list->items, list->count, sizeof(*list->items), db_load_rec_cmp);

	/* Counts how many keys survive as live puts after deduplication. */
	live_count = 0U;
	for (i = 0U; i < list->count; i++) {
		if (i + 1U < list->count) {
			cmp = db_key_cmp(list->items[i].key,
					 list->items[i].key_len,
					 list->items[i + 1U].key,
					 list->items[i + 1U].key_len);
			if (cmp == 0)
				continue;
		}
		if (list->items[i].op == DB_OP_PUT)
			live_count++;
	}

	/* Enforces the table entry ceiling. */
	if (live_count > OL_DB_ENTRIES_MAX)
		return ENOSPC;

	/* Allocates the compacted sorted index array. */
	entries = NULL;
	if (live_count > 0U) {
		entries = malloc(live_count * sizeof(*entries));
		if (entries == NULL)
			return ENOMEM;
	}

	/* Names the winning put keys in entries and counts the shadowed or deleted ones as dead. */
	out = 0U;
	waste = 0U;
	live_bytes = 0U;
	for (i = 0U; i < list->count; i++) {
		if (i + 1U < list->count) {
			cmp = db_key_cmp(list->items[i].key,
					 list->items[i].key_len,
					 list->items[i + 1U].key,
					 list->items[i + 1U].key_len);
			if (cmp == 0) {
				waste += (size_t)list->items[i].key_len + DB_KEY_EXTRA;
				continue;
			}
		}
		if (list->items[i].op == DB_OP_PUT) {
			entries[out].key_at = list->items[i].key_at;
			entries[out].val_offset = list->items[i].val_offset;
			entries[out].val_len = list->items[i].val_len;
			live_bytes += DB_RECORD_HEADER_LEN +
				      (uint64_t)list->items[i].key_len +
				      (uint64_t)entries[out].val_len;
			out++;
		} else {
			waste += (size_t)list->items[i].key_len + DB_KEY_EXTRA;
		}
	}

	/* The index takes over the key buffer; the list keeps none. */
	index->entries = entries;
	index->count = out;
	index->keys = list->keys;
	index->keys.waste = waste;
	memset(&list->keys, 0, sizeof(list->keys));
	db_index_pack(index);
	*live_bytes_out = live_bytes;

	/* Succeeded: caller owns the sorted live index. */
	return 0;
}

/* Merges newly loaded frames into an existing sorted index in one pass. */
static int
db_merge_list_into_index(
	struct ol_db *db,
	struct db_load_list *list)
{
	struct db_load_rec **uniq;
	struct db_entry *new_entries;
	const char *found;
	size_t found_len;
	size_t new_key_bytes;
	size_t uniq_count;
	size_t new_count;
	size_t i;
	size_t j;
	size_t out;
	uint64_t new_live_bytes;
	int cmp;
	int error;

	/* Sorts the incremental records by key and order. */
	db_load_list_point(list);
	qsort(list->items, list->count, sizeof(*list->items), db_load_rec_cmp);

	/* Collects the last record per key from the incremental list. */
	uniq = malloc(list->count * sizeof(*uniq));
	if (uniq == NULL)
		return ENOMEM;
	uniq_count = 0U;
	for (i = 0U; i < list->count; i++) {
		if (i + 1U < list->count) {
			cmp = db_key_cmp(list->items[i].key,
					 list->items[i].key_len,
					 list->items[i + 1U].key,
					 list->items[i + 1U].key_len);
			if (cmp == 0)
				continue;
		}
		uniq[uniq_count] = &list->items[i];
		uniq_count++;
	}

	/* Dry-run merge computes the new entry count, live bytes and room for new keys. */
	i = 0U;
	j = 0U;
	new_count = 0U;
	new_live_bytes = 0U;
	new_key_bytes = 0U;
	while (i < db->index.count && j < uniq_count) {
		found = db_index_key(&db->index, i, &found_len);
		cmp = db_key_cmp(found, found_len, uniq[j]->key, uniq[j]->key_len);
		if (cmp < 0) {
			new_count++;
			new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)found_len + (uint64_t)db->index.entries[i].val_len;
			i++;
		} else if (cmp == 0) {
			if (uniq[j]->op == DB_OP_PUT) {
				new_count++;
				new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)uniq[j]->key_len + (uint64_t)uniq[j]->val_len;
			}
			i++;
			j++;
		} else {
			if (uniq[j]->op == DB_OP_PUT) {
				new_count++;
				new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)uniq[j]->key_len + (uint64_t)uniq[j]->val_len;
				new_key_bytes += (size_t)uniq[j]->key_len + DB_KEY_EXTRA;
			}
			j++;
		}
	}
	while (i < db->index.count) {
		(void)db_index_key(&db->index, i, &found_len);
		new_count++;
		new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)found_len + (uint64_t)db->index.entries[i].val_len;
		i++;
	}
	while (j < uniq_count) {
		if (uniq[j]->op == DB_OP_PUT) {
			new_count++;
			new_live_bytes += DB_RECORD_HEADER_LEN + (uint64_t)uniq[j]->key_len + (uint64_t)uniq[j]->val_len;
			new_key_bytes += (size_t)uniq[j]->key_len + DB_KEY_EXTRA;
		}
		j++;
	}

	/* Allocates the merged index array and the room for new keys before mutating the index. */
	new_entries = NULL;
	if (new_count > 0U) {
		new_entries = malloc(new_count * sizeof(*new_entries));
		if (new_entries == NULL) {
			free(uniq);
			return ENOMEM;
		}
	}
	error = db_keys_reserve(&db->index.keys, new_key_bytes);
	if (error != 0) {
		free(new_entries);
		free(uniq);
		return error;
	}

	/* Merges the old index and incremental records in one linear pass. */
	i = 0U;
	j = 0U;
	out = 0U;
	while (i < db->index.count && j < uniq_count) {
		found = db_index_key(&db->index, i, &found_len);
		cmp = db_key_cmp(found, found_len, uniq[j]->key, uniq[j]->key_len);
		if (cmp < 0) {
			new_entries[out] = db->index.entries[i];
			out++;
			i++;
		} else if (cmp == 0) {
			if (uniq[j]->op == DB_OP_PUT) {
				new_entries[out].key_at = db->index.entries[i].key_at;
				new_entries[out].val_offset = uniq[j]->val_offset;
				new_entries[out].val_len = uniq[j]->val_len;
				out++;
			} else {
				db->index.keys.waste += found_len + DB_KEY_EXTRA;
			}
			i++;
			j++;
		} else {
			if (uniq[j]->op == DB_OP_PUT) {
				new_entries[out].key_at = db_keys_push(&db->index.keys, uniq[j]->key, uniq[j]->key_len);
				new_entries[out].val_offset = uniq[j]->val_offset;
				new_entries[out].val_len = uniq[j]->val_len;
				out++;
			}
			j++;
		}
	}
	while (i < db->index.count) {
		new_entries[out] = db->index.entries[i];
		out++;
		i++;
	}
	while (j < uniq_count) {
		if (uniq[j]->op == DB_OP_PUT) {
			new_entries[out].key_at = db_keys_push(&db->index.keys, uniq[j]->key, uniq[j]->key_len);
			new_entries[out].val_offset = uniq[j]->val_offset;
			new_entries[out].val_len = uniq[j]->val_len;
			out++;
		}
		j++;
	}

	/* Publishes the merged index. */
	free(db->index.entries);
	db->index.entries = new_entries;
	db->index.count = out;
	db->live_bytes = new_live_bytes;
	free(uniq);

	/* Packs the keys once enough of them are dead. */
	db_index_pack(&db->index);

	/* Succeeded: db->index.entries incorporates the new frames. */
	return 0;
}

/*
 * Selects the valid nonce from a header whose two 16-byte copies differ.
 *
 * Tries each copy carrying the "OLDB0001" magic in order against the first
 * frame at offset 32 (and, if that frame is also damaged, any later frame).
 */
static int
db_choose_damaged_nonce(
	int fd,
	uint64_t file_size,
	const unsigned char header[DB_HEADER_LEN],
	unsigned char nonce_out[DB_NONCE_LEN],
	int *found_out)
{
	const unsigned char *candidates[2];
	unsigned char *buf;
	size_t buf_cap;
	size_t cand_count;
	size_t c;
	uint32_t payload_len;
	uint64_t serial;
	uint64_t found_pos;
	int cmp;
	int error;

	/* Collects every copy whose leading 8 bytes match the header magic. */
	*found_out = 0;
	cand_count = 0U;
	cmp = memcmp(header, db_header_magic, DB_HEADER_MAGIC_LEN);
	if (cmp == 0) {
		candidates[cand_count] = header + DB_HEADER_MAGIC_LEN;
		cand_count++;
	}
	cmp = memcmp(header + DB_HEADER_COPY_LEN, db_header_magic, DB_HEADER_MAGIC_LEN);
	if (cmp == 0) {
		candidates[cand_count] = header + DB_HEADER_COPY_LEN + DB_HEADER_MAGIC_LEN;
		cand_count++;
	}
	if (cand_count == 0U || file_size <= DB_HEADER_LEN)
		return 0;

	/* Tests each candidate against the first frame at offset 32 first. */
	buf = NULL;
	buf_cap = 0U;
	for (c = 0U; c < cand_count; c++) {
		error = db_read_valid_frame(fd,
					    DB_HEADER_LEN,
					    file_size,
					    candidates[c],
					    0U,
					    &payload_len,
					    &serial,
					    &buf,
					    &buf_cap);
		if (error == 0) {
			memcpy(nonce_out, candidates[c], DB_NONCE_LEN);
			*found_out = 1;
			free(buf);
			return 0;
		}
		if (error != EBADMSG) {
			free(buf);
			return error;
		}
	}

	/* Falls back to scanning forward in case the first frame was also damaged. */
	for (c = 0U; c < cand_count; c++) {
		error = db_find_next_frame(fd,
					   DB_HEADER_LEN + 1U,
					   file_size,
					   candidates[c],
					   0U,
					   &found_pos,
					   &payload_len,
					   &serial,
					   &buf,
					   &buf_cap);
		if (error == 0) {
			memcpy(nonce_out, candidates[c], DB_NONCE_LEN);
			*found_out = 1;
			free(buf);
			return 0;
		}
		if (error != ENOENT) {
			free(buf);
			return error;
		}
	}

	free(buf);

	/* Succeeded: neither candidate matched any valid frame. */
	return 0;
}

/* Reads contiguous valid frames for a reader, stopping at the first bad frame. */
static int
db_scan_reader(
	int fd,
	uint64_t start_pos,
	uint64_t file_size,
	const unsigned char nonce[DB_NONCE_LEN],
	uint64_t start_serial,
	struct db_load_list *list,
	uint64_t *end_pos_out,
	uint64_t *end_serial_out)
{
	unsigned char *buf;
	size_t buf_cap;
	uint64_t pos;
	uint64_t serial;
	uint64_t frame_serial;
	uint32_t payload_len;
	int error;

	/* Advances frame by frame until EOF or the first incomplete or invalid frame. */
	buf = NULL;
	buf_cap = 0U;
	pos = start_pos;
	serial = start_serial;
	while (pos < file_size) {
		error = db_read_valid_frame(fd,
					    pos,
					    file_size,
					    nonce,
					    serial,
					    &payload_len,
					    &frame_serial,
					    &buf,
					    &buf_cap);
		if (error == EBADMSG)
			break;
		if (error != 0) {
			free(buf);
			return error;
		}

		/* Records every entry of the validated frame. */
		error = db_decode_frame_into(buf, (size_t)payload_len, pos + DB_FRAME_HEADER_LEN, list);
		if (error != 0) {
			free(buf);
			return error;
		}
		serial = frame_serial;
		pos += (uint64_t)DB_FRAME_HEADER_LEN + (uint64_t)payload_len;
	}

	free(buf);
	*end_pos_out = pos;
	*end_serial_out = serial;

	/* Succeeded: all contiguous valid frames have been decoded. */
	return 0;
}

/*
 * Copies the damaged source file into "<path>.bad-<seconds>" without modifying
 * the original file.
 *
 * Returns ENOSPC or another errno on failure after removing any partial copy.
 */
static int
db_backup_bad_file(
	const struct ol_db *db,
	int src_fd,
	uint64_t file_size,
	char **created_path_out)
{
	unsigned char *buf;
	char suffix[64];
	char *bad_path;
	time_t now_time;
	int64_t sec;
	unsigned attempt;
	int bad_fd;
	uint64_t pos;
	size_t chunk;
	int sync_result;
	int close_result;
	int error;

	/* Samples the current wall-clock second for the backup name. */
	*created_path_out = NULL;
	now_time = time(NULL);
	sec = 0;
	if (now_time > 0)
		sec = (int64_t)now_time;

	/* Creates an exclusive backup file, adding a suffix on same-second collisions. */
	bad_path = NULL;
	bad_fd = -1;
	for (attempt = 0U; attempt < DB_BAD_SUFFIX_MAX; attempt++) {
		if (attempt == 0U)
			(void)snprintf(suffix, sizeof(suffix), ".bad-%lld", (long long)sec);
		else
			(void)snprintf(suffix, sizeof(suffix), ".bad-%lld-%u", (long long)sec, attempt);
		bad_path = db_join_suffix(db->path, suffix);
		if (bad_path == NULL)
			return ENOMEM;
		bad_fd = open(bad_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (bad_fd >= 0)
			break;
		error = errno;
		free(bad_path);
		bad_path = NULL;
		if (error != EEXIST)
			return error;
	}
	if (bad_fd < 0)
		return EEXIST;

	/* Allocates one 64 KiB buffer for streaming the copy. */
	buf = malloc(DB_IO_CHUNK);
	if (buf == NULL) {
		(void)close(bad_fd);
		(void)unlink(bad_path);
		free(bad_path);
		return ENOMEM;
	}

	/* Copies the entire original file byte-for-byte into the backup file. */
	pos = 0U;
	error = 0;
	while (pos < file_size) {
		chunk = DB_IO_CHUNK;
		if (file_size - pos < (uint64_t)chunk)
			chunk = (size_t)(file_size - pos);
		error = db_pread_all(src_fd, buf, chunk, pos);
		if (error != 0)
			break;
		error = db_pwrite_all(bad_fd, buf, chunk, pos);
		if (error != 0)
			break;
		pos += (uint64_t)chunk;
	}
	free(buf);

	/* Flushes and closes the backup file before flushing its directory. */
	if (error == 0) {
		sync_result = db_sys_fsync(bad_fd);
		if (sync_result != 0)
			error = errno;
	}
	close_result = close(bad_fd);
	if (error == 0 && close_result != 0)
		error = errno;
	if (error == 0)
		error = db_fsync_dir(db->dir_path);

	/* Removes any incomplete backup file if the copy could not be made durable. */
	if (error != 0) {
		(void)unlink(bad_path);
		free(bad_path);
		return error;
	}

	*created_path_out = bad_path;

	/* Succeeded: caller owns the path of the durable backup file. */
	return 0;
}

/* Retains keep_name (if present) and the two newest other "<base>.bad-*" backups. */
static void
db_prune_bad_files(
	const struct ol_db *db,
	const char *keep_name)
{
	DIR *dir;
	struct dirent *ent;
	struct db_bad_entry *list;
	struct db_bad_entry *grown;
	char *prefix;
	char *full_path;
	char *end_ptr;
	char *sub_end;
	size_t prefix_len;
	size_t path_len;
	size_t count;
	size_t cap;
	size_t i;
	size_t other_kept;
	size_t other_limit;
	long long parsed_sec;
	unsigned long parsed_sub;
	int alloc_failed;
	int keep_found;
	int cmp;
	int unlink_result;
	int removed;

	/* Builds the exact "<base>.bad-" filename prefix to match. */
	prefix = db_join_suffix(db->base_name, ".bad-");
	if (prefix == NULL)
		return;
	prefix_len = strlen(prefix);

	/* Opens the parent directory to enumerate existing backups. */
	dir = opendir(db->dir_path);
	if (dir == NULL) {
		free(prefix);
		return;
	}

	/* Collects every matching backup name and its parsed timestamp. */
	list = NULL;
	count = 0U;
	cap = 0U;
	alloc_failed = 0;
	for (;;) {
		ent = readdir(dir);
		if (ent == NULL)
			break;
		cmp = strncmp(ent->d_name, prefix, prefix_len);
		if (cmp != 0)
			continue;
		if (count == cap) {
			if (cap == 0U)
				cap = 8U;
			else
				cap *= 2U;
			grown = realloc(list, cap * sizeof(*grown));
			if (grown == NULL) {
				alloc_failed = 1;
				break;
			}
			list = grown;
		}
		list[count].name = strdup(ent->d_name);
		if (list[count].name == NULL) {
			alloc_failed = 1;
			break;
		}
		errno = 0;
		parsed_sec = strtoll(ent->d_name + prefix_len, &end_ptr, 10);
		if (errno != 0 || end_ptr == ent->d_name + prefix_len)
			parsed_sec = 0;
		parsed_sub = 0UL;
		if (*end_ptr == '-') {
			errno = 0;
			parsed_sub = strtoul(end_ptr + 1, &sub_end, 10);
			if (errno != 0 || sub_end == end_ptr + 1)
				parsed_sub = 0UL;
		}
		list[count].sec = (int64_t)parsed_sec;
		list[count].sub = (unsigned)parsed_sub;
		count++;
	}
	(void)closedir(dir);
	free(prefix);

	/* Unlinks excess backups while always preserving keep_name. */
	removed = 0;
	if (alloc_failed == 0 && count > DB_BAD_KEEP_MAX) {
		qsort(list, count, sizeof(*list), db_bad_entry_cmp);
		keep_found = 0;
		if (keep_name != NULL) {
			for (i = 0U; i < count; i++) {
				cmp = strcmp(list[i].name, keep_name);
				if (cmp == 0) {
					keep_found = 1;
					break;
				}
			}
		}
		other_limit = DB_BAD_KEEP_MAX;
		if (keep_found != 0)
			other_limit = DB_BAD_KEEP_MAX - 1U;
		other_kept = 0U;
		for (i = 0U; i < count; i++) {
			if (keep_found != 0) {
				cmp = strcmp(list[i].name, keep_name);
				if (cmp == 0)
					continue;
			}
			if (other_kept < other_limit) {
				other_kept++;
				continue;
			}
			path_len = strlen(db->dir_path) + 1U + strlen(list[i].name) + 1U;
			full_path = malloc(path_len);
			if (full_path != NULL) {
				(void)snprintf(full_path,
					       path_len,
					       "%s/%s",
					       db->dir_path,
					       list[i].name);
				unlink_result = unlink(full_path);
				if (unlink_result == 0)
					removed = 1;
				free(full_path);
			}
		}
	}

	/* Frees the temporary backup list and flushes the directory if any were unlinked. */
	for (i = 0U; i < count; i++)
		free(list[i].name);
	free(list);
	if (removed != 0)
		(void)db_fsync_dir(db->dir_path);
}

/*
 * Writes all live entries in sorted key order into "<path>.new" in roughly
 * 1 MiB frames, flushes the new file, renames it over db->path, and flushes
 * the parent directory.
 */
static int
db_write_compacted(
	struct ol_db *db,
	int src_fd,
	const struct db_index *index,
	uint64_t start_serial,
	int write_empty_serial,
	int *new_fd_out,
	struct stat *new_st_out,
	unsigned char new_nonce_out[DB_NONCE_LEN],
	uint64_t *new_size_out,
	uint64_t *new_serial_out,
	uint64_t **new_offsets_out)
{
	const struct db_entry *entries;
	const char *key;
	size_t key_len;
	unsigned char header[DB_HEADER_LEN];
	unsigned char empty_frame[DB_FRAME_HEADER_LEN];
	unsigned char *frame_buf;
	unsigned char *grown;
	uint64_t *offsets;
	char *new_path;
	size_t count;
	size_t buf_cap;
	size_t frame_start;
	size_t frame_end;
	size_t payload_len;
	size_t rec_size;
	size_t k;
	size_t pos;
	uint64_t file_pos;
	uint64_t serial;
	uint32_t crc;
	int new_fd;
	int first_frame_done;
	int sync_result;
	int rename_result;
	int stat_result;
	int error;

	/* The entries written, in key order, and how many. */
	entries = index->entries;
	count = index->count;

	/* Initializes outputs and temporary allocations. */
	*new_fd_out = -1;
	*new_size_out = 0U;
	*new_serial_out = start_serial;
	*new_offsets_out = NULL;
	frame_buf = NULL;
	buf_cap = 0U;
	offsets = NULL;
	new_fd = -1;

	/* Builds the sibling temporary path "<path>.new". */
	new_path = db_join_suffix(db->path, ".new");
	if (new_path == NULL)
		return ENOMEM;

	/* Generates a fresh 8-byte random nonce for the rewritten file. */
	error = db_random_bytes(new_nonce_out, DB_NONCE_LEN);
	if (error != 0)
		goto fail;

	/* Allocates the array that will hold each entry's value offset in the new file. */
	if (count > 0U) {
		offsets = malloc(count * sizeof(*offsets));
		if (offsets == NULL) {
			error = ENOMEM;
			goto fail;
		}
	}

	/* Opens "<path>.new" freshly with mode 0600, discarding any stale remnant. */
	(void)unlink(new_path);
	new_fd = open(new_path, O_RDWR | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (new_fd < 0) {
		error = errno;
		goto fail;
	}

	/* Enforces the file size limit before writing the header. */
	if (DB_HEADER_LEN > OL_DB_FILE_MAX) {
		error = ENOSPC;
		goto fail;
	}

	/* Writes the duplicated 32-byte header at offset 0. */
	db_build_header(header, new_nonce_out);
	error = db_pwrite_all(new_fd, header, DB_HEADER_LEN, 0U);
	if (error != 0)
		goto fail;
	file_pos = DB_HEADER_LEN;
	serial = start_serial;
	db_compact_hook(1);

	/* Packs live entries in key order into roughly 1 MiB frames. */
	first_frame_done = 0;
	frame_start = 0U;
	while (frame_start < count) {
		payload_len = 0U;
		frame_end = frame_start;
		while (frame_end < count) {
			(void)db_index_key(index, frame_end, &key_len);
			rec_size = DB_RECORD_HEADER_LEN +
				   key_len +
				   (size_t)entries[frame_end].val_len;
			if (frame_end > frame_start && payload_len + rec_size > DB_COMPACT_FRAME_TARGET)
				break;
			payload_len += rec_size;
			frame_end++;
		}

		/* Refuses to write a compacted file that exceeds OL_DB_FILE_MAX. */
		if (file_pos >= OL_DB_FILE_MAX ||
		    (uint64_t)(DB_FRAME_HEADER_LEN + payload_len) > OL_DB_FILE_MAX - file_pos) {
			error = ENOSPC;
			goto fail;
		}

		/* Ensures the scratch buffer holds the complete frame. */
		if (DB_FRAME_HEADER_LEN + payload_len > buf_cap) {
			grown = realloc(frame_buf, DB_FRAME_HEADER_LEN + payload_len);
			if (grown == NULL) {
				error = ENOMEM;
				goto fail;
			}
			frame_buf = grown;
			buf_cap = DB_FRAME_HEADER_LEN + payload_len;
		}

		/* Serializes the frame's records and copies values from src_fd. */
		pos = DB_FRAME_HEADER_LEN;
		for (k = frame_start; k < frame_end; k++) {
			key = db_index_key(index, k, &key_len);
			frame_buf[pos] = DB_OP_PUT;
			frame_buf[pos + 1U] = 0U;
			db_put16(frame_buf + pos + 2U, (uint16_t)key_len);
			db_put32(frame_buf + pos + 4U, entries[k].val_len);
			pos += DB_RECORD_HEADER_LEN;
			memcpy(frame_buf + pos, key, key_len);
			pos += key_len;
			offsets[k] = file_pos + (uint64_t)pos;
			if (entries[k].val_len > 0U) {
				error = db_pread_all(src_fd,
						     frame_buf + pos,
						     (size_t)entries[k].val_len,
						     entries[k].val_offset);
				if (error != 0)
					goto fail;
				pos += (size_t)entries[k].val_len;
			}
		}

		/* Encodes the frame header and CRC-32 with the new file nonce. */
		serial++;
		db_put32(frame_buf, DB_FRAME_MAGIC);
		db_put32(frame_buf + 4U, (uint32_t)payload_len);
		db_put64(frame_buf + 8U, serial);
		db_put32(frame_buf + 16U, 0U);
		db_put32(frame_buf + 20U, 0U);
		crc = db_frame_crc(new_nonce_out, frame_buf, frame_buf + DB_FRAME_HEADER_LEN, payload_len);
		db_put32(frame_buf + 16U, crc);

		/* Appends the compacted frame to "<path>.new". */
		error = db_pwrite_all(new_fd, frame_buf, DB_FRAME_HEADER_LEN + payload_len, file_pos);
		if (error != 0)
			goto fail;
		file_pos += (uint64_t)(DB_FRAME_HEADER_LEN + payload_len);
		frame_start = frame_end;
		if (first_frame_done == 0) {
			first_frame_done = 1;
			db_compact_hook(2);
		}
	}

	/* Preserves monotonic serial progression when all live entries were deleted. */
	if (count == 0U && write_empty_serial != 0 && serial > 0U) {
		if (file_pos >= OL_DB_FILE_MAX ||
		    (uint64_t)DB_FRAME_HEADER_LEN > OL_DB_FILE_MAX - file_pos) {
			error = ENOSPC;
			goto fail;
		}
		serial++;
		db_put32(empty_frame, DB_FRAME_MAGIC);
		db_put32(empty_frame + 4U, 0U);
		db_put64(empty_frame + 8U, serial);
		db_put32(empty_frame + 16U, 0U);
		db_put32(empty_frame + 20U, 0U);
		crc = db_frame_crc(new_nonce_out, empty_frame, NULL, 0U);
		db_put32(empty_frame + 16U, crc);
		error = db_pwrite_all(new_fd, empty_frame, DB_FRAME_HEADER_LEN, file_pos);
		if (error != 0)
			goto fail;
		file_pos += DB_FRAME_HEADER_LEN;
		db_compact_hook(2);
	}
	db_compact_hook(3);

	/* Flushes the rewritten file before replacing the live path. */
	sync_result = db_sys_fsync(new_fd);
	if (sync_result != 0) {
		error = errno;
		goto fail;
	}
	db_compact_hook(4);

	/* Captures the new file's device and inode before rename. */
	stat_result = fstat(new_fd, new_st_out);
	if (stat_result != 0) {
		error = errno;
		goto fail;
	}

	/* Atomically replaces db->path with "<path>.new". */
	rename_result = db_sys_rename(new_path, db->path);
	if (rename_result != 0) {
		error = errno;
		goto fail;
	}
	db_compact_hook(5);

	/* Flushes the directory so the rename survives power loss. */
	error = db_fsync_dir(db->dir_path);
	if (error != 0) {
		/* The rename already succeeded, so hand back the new fd and report failure. */
		free(frame_buf);
		free(new_path);
		*new_fd_out = new_fd;
		*new_size_out = file_pos;
		*new_serial_out = serial;
		*new_offsets_out = offsets;
		return error;
	}
	db_compact_hook(6);

	free(frame_buf);
	free(new_path);
	*new_fd_out = new_fd;
	*new_size_out = file_pos;
	*new_serial_out = serial;
	*new_offsets_out = offsets;

	/* Succeeded: the compacted file is live and durable. */
	return 0;

fail:
	if (new_fd >= 0)
		(void)close(new_fd);
	(void)unlink(new_path);
	free(new_path);
	free(frame_buf);
	free(offsets);

	/* Reports why the compacted file could not be produced. */
	return error;
}

/*
 * Compacts the open writer handle under its exclusive lock.
 *
 * On failure before rename, cleans up ".new", continues using the current file,
 * and postpones the next compaction attempt until the file grows by 4 MiB.
 */
static int
db_compact_locked(
	struct ol_db *db)
{
	struct stat new_st;
	unsigned char new_nonce[DB_NONCE_LEN];
	uint64_t *new_offsets;
	uint64_t new_size;
	uint64_t new_serial;
	size_t i;
	int new_fd;
	int error;

	/* Re-verifies every existing frame's CRC before rewriting the live table. */
	error = db_verify_frames(db->fd, db->file_size, db->nonce, db->serial);
	if (error == ENOMEM) {
		db->compact_retry_at = db->file_size + DB_COMPACT_MIN_SIZE;
		return ENOMEM;
	}
	if (error != 0) {
		db_mark_broken_locked(db);
		return EIO;
	}

	/* Rewrites live entries into "<path>.new" and swaps it into place. */
	new_fd = -1;
	new_offsets = NULL;
	error = db_write_compacted(db,
				   db->fd,
				   &db->index,
				   db->serial,
				   1,
				   &new_fd,
				   &new_st,
				   new_nonce,
				   &new_size,
				   &new_serial,
				   &new_offsets);
	if (error != 0) {
		if (new_fd >= 0) {
			/* Rename succeeded but directory fsync failed; switch fd and mark handle broken. */
			for (i = 0U; i < db->index.count; i++)
				db->index.entries[i].val_offset = new_offsets[i];
			free(new_offsets);
			(void)close(db->fd);
			db->fd = new_fd;
			db->dev = new_st.st_dev;
			db->ino = new_st.st_ino;
			db->file_size = new_size;
			db->read_offset = new_size;
			db->serial = new_serial;
			memcpy(db->nonce, new_nonce, DB_NONCE_LEN);
			db_mark_broken_locked(db);
			return EIO;
		}

		/* Rename did not happen; keep current file and back off by 4 MiB. */
		db->compact_retry_at = db->file_size + DB_COMPACT_MIN_SIZE;
		return error;
	}

	/* Switches the handle to the compacted descriptor and updated offsets. */
	for (i = 0U; i < db->index.count; i++)
		db->index.entries[i].val_offset = new_offsets[i];
	free(new_offsets);
	(void)close(db->fd);
	db->fd = new_fd;
	db->dev = new_st.st_dev;
	db->ino = new_st.st_ino;
	db->file_size = new_size;
	db->read_offset = new_size;
	db->serial = new_serial;
	db->compact_retry_at = 0U;
	memcpy(db->nonce, new_nonce, DB_NONCE_LEN);

	/* Succeeded: handle now serves from the compacted file. */
	return 0;
}

/* Opens a database file in writer mode, handling creation, truncation and repair. */
static int
db_open_writer(
	struct ol_db *db,
	unsigned *damaged_out)
{
	unsigned char header[DB_HEADER_LEN];
	unsigned char new_nonce[DB_NONCE_LEN];
	struct stat st;
	struct stat new_st;
	struct db_load_list list;
	struct db_index index;
	struct db_index empty;
	uint64_t *new_offsets;
	unsigned char *buf;
	char *new_path;
	char *bad_path;
	const char *keep_base;
	size_t buf_cap;
	size_t head_len;
	size_t i;
	uint64_t file_size;
	uint64_t pos;
	uint64_t good_end;
	uint64_t last_serial;
	uint64_t found_pos;
	uint64_t frame_serial;
	uint64_t live_bytes;
	uint64_t new_size;
	uint64_t new_serial;
	uint32_t payload_len;
	int fd;
	int new_fd;
	int is_newer;
	int had_damaged_marker;
	int needs_init_header;
	int header_damaged;
	int found_corruption;
	int nonce_found;
	int cmp_magic;
	int cmp_copy;
	int is_prefix;
	int all_zero;
	int tail_more;
	int stat_result;
	int trunc_result;
	int sync_result;
	int write_empty_serial;
	int error;

	/* Nothing has been read yet, and a file of nothing holds no entries. */
	memset(&empty, 0, sizeof(empty));

	/* Opens or creates the database file without deleting anything yet. */
	*damaged_out = 0U;
	fd = open(db->path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;

	/* Verifies the opened path is a regular file within the size limit. */
	stat_result = fstat(fd, &st);
	if (stat_result != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	if (!S_ISREG(st.st_mode)) {
		(void)close(fd);
		return EINVAL;
	}
	if (st.st_size < 0 || (uint64_t)st.st_size > OL_DB_FILE_MAX) {
		(void)close(fd);
		return EFBIG;
	}
	file_size = (uint64_t)st.st_size;

	/* Reads header bytes and refuses newer format versions before touching anything. */
	head_len = 0U;
	if (file_size > 0U) {
		head_len = DB_HEADER_LEN;
		if (file_size < DB_HEADER_LEN)
			head_len = (size_t)file_size;
		error = db_pread_all(fd, header, head_len, 0U);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
		is_newer = db_header_is_newer_version(header, head_len);
		if (is_newer != 0) {
			(void)close(fd);
			return ENOTSUP;
		}
	}

	/* Removes any leftover ".new" file from an interrupted compaction. */
	new_path = db_join_suffix(db->path, ".new");
	if (new_path == NULL) {
		(void)close(fd);
		return ENOMEM;
	}
	(void)unlink(new_path);
	free(new_path);

	/* Checks whether a persistent ".damaged" marker remains from an earlier open. */
	had_damaged_marker = 0;
	error = db_check_damaged_marker(db, &had_damaged_marker);
	if (error != 0) {
		(void)close(fd);
		return error;
	}

	/* Treats empty, partial-header, or 32-byte all-zero files as unfinished creation. */
	needs_init_header = 0;
	if (file_size == 0U) {
		needs_init_header = 1;
	} else if (file_size < DB_HEADER_LEN) {
		is_prefix = db_header_is_truncated_prefix(header, head_len);
		if (is_prefix != 0)
			needs_init_header = 1;
	} else if (file_size == DB_HEADER_LEN) {
		all_zero = db_bytes_all_zero(header, DB_HEADER_LEN);
		if (all_zero != 0)
			needs_init_header = 1;
	}
	if (needs_init_header != 0) {
		error = db_random_bytes(db->nonce, DB_NONCE_LEN);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
		db_build_header(header, db->nonce);
		error = db_pwrite_all(fd, header, DB_HEADER_LEN, 0U);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
		sync_result = db_sys_fsync(fd);
		if (sync_result != 0) {
			error = errno;
			(void)close(fd);
			return error;
		}
		error = db_fsync_dir(db->dir_path);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
		db->fd = fd;
		db->dev = st.st_dev;
		db->ino = st.st_ino;
		db->has_header = 1;
		db->file_size = DB_HEADER_LEN;
		db->read_offset = DB_HEADER_LEN;
		db->serial = 0U;
		if (had_damaged_marker != 0)
			*damaged_out = 1U;
		return 0;
	}

	/* Non-header garbage shorter than 32 bytes is marked damaged, backed up and replaced. */
	if (file_size < DB_HEADER_LEN) {
		error = db_create_damaged_marker(db);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
		bad_path = NULL;
		error = db_backup_bad_file(db, fd, file_size, &bad_path);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
		new_fd = -1;
		new_offsets = NULL;
		error = db_write_compacted(db,
					   fd,
					   &empty,
					   0U,
					   0,
					   &new_fd,
					   &new_st,
					   new_nonce,
					   &new_size,
					   &new_serial,
					   &new_offsets);
		free(new_offsets);
		if (error != 0) {
			if (new_fd >= 0)
				(void)close(new_fd);
			else
				(void)unlink(bad_path);
			free(bad_path);
			(void)close(fd);
			return error;
		}
		keep_base = strrchr(bad_path, '/');
		if (keep_base != NULL)
			keep_base++;
		else
			keep_base = bad_path;
		(void)close(fd);
		db_prune_bad_files(db, keep_base);
		free(bad_path);
		db->fd = new_fd;
		db->dev = new_st.st_dev;
		db->ino = new_st.st_ino;
		db->has_header = 1;
		db->file_size = new_size;
		db->read_offset = new_size;
		db->serial = new_serial;
		memcpy(db->nonce, new_nonce, DB_NONCE_LEN);
		*damaged_out = 1U;
		return 0;
	}

	/* Checks the 32-byte duplicated header already read during version detection. */
	cmp_magic = memcmp(header, db_header_magic, DB_HEADER_MAGIC_LEN);
	cmp_copy = memcmp(header, header + DB_HEADER_COPY_LEN, DB_HEADER_COPY_LEN);
	header_damaged = 0;
	nonce_found = 1;
	if (cmp_magic == 0 && cmp_copy == 0) {
		memcpy(db->nonce, header + DB_HEADER_MAGIC_LEN, DB_NONCE_LEN);
	} else {
		header_damaged = 1;
		error = db_choose_damaged_nonce(fd, file_size, header, db->nonce, &nonce_found);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
	}

	/* Scans frames, distinguishing an incomplete final frame from mid-file damage. */
	memset(&list, 0, sizeof(list));
	buf = NULL;
	buf_cap = 0U;
	pos = DB_HEADER_LEN;
	good_end = DB_HEADER_LEN;
	last_serial = 0U;
	found_corruption = header_damaged;
	if (nonce_found != 0) {
		while (pos < file_size) {
			error = db_read_valid_frame(fd,
						    pos,
						    file_size,
						    db->nonce,
						    last_serial,
						    &payload_len,
						    &frame_serial,
						    &buf,
						    &buf_cap);
			if (error == 0) {
				error = db_decode_frame_into(buf, (size_t)payload_len, pos + DB_FRAME_HEADER_LEN, &list);
				if (error != 0) {
					free(buf);
					db_load_list_free(&list);
					(void)close(fd);
					return error;
				}
				last_serial = frame_serial;
				pos += (uint64_t)DB_FRAME_HEADER_LEN + (uint64_t)payload_len;
				if (found_corruption == 0)
					good_end = pos;
				continue;
			}
			if (error != EBADMSG) {
				free(buf);
				db_load_list_free(&list);
				(void)close(fd);
				return error;
			}

			/* Looks for any later valid frame to distinguish mid-file damage from a cut tail. */
			error = db_find_next_frame(fd,
						   pos + 1U,
						   file_size,
						   db->nonce,
						   last_serial,
						   &found_pos,
						   &payload_len,
						   &frame_serial,
						   &buf,
						   &buf_cap);
			if (error == ENOENT) {
				if (found_corruption == 0) {
					tail_more = 0;
					error = db_bad_tail_shows_more(fd,
								       pos,
								       file_size,
								       last_serial,
								       &tail_more);
					if (error != 0) {
						free(buf);
						db_load_list_free(&list);
						(void)close(fd);
						return error;
					}
					if (tail_more != 0)
						found_corruption = 1;
				}
				break;
			}
			if (error != 0) {
				free(buf);
				db_load_list_free(&list);
				(void)close(fd);
				return error;
			}

			/* A valid frame exists past the bad bytes, so the file is damaged. */
			found_corruption = 1;
			error = db_decode_frame_into(buf, (size_t)payload_len, found_pos + DB_FRAME_HEADER_LEN, &list);
			if (error != 0) {
				free(buf);
				db_load_list_free(&list);
				(void)close(fd);
				return error;
			}
			last_serial = frame_serial;
			pos = found_pos + (uint64_t)DB_FRAME_HEADER_LEN + (uint64_t)payload_len;
		}
	}
	free(buf);

	/* Builds the sorted live index from all valid frames collected. */
	memset(&index, 0, sizeof(index));
	live_bytes = 0U;
	error = db_build_index_from_list(&list, &index, &live_bytes);
	db_load_list_free(&list);
	if (error != 0) {
		(void)close(fd);
		return error;
	}

	/* Clean path: truncates any incomplete tail, then always flushes file and directory. */
	if (found_corruption == 0) {
		if (good_end < file_size) {
			trunc_result = db_sys_ftruncate(fd, (off_t)good_end);
			if (trunc_result != 0) {
				error = errno;
				db_index_clear(&index);
				(void)close(fd);
				return error;
			}
		}
		sync_result = db_sys_fsync(fd);
		if (sync_result != 0) {
			error = errno;
			db_index_clear(&index);
			(void)close(fd);
			return error;
		}
		error = db_fsync_dir(db->dir_path);
		if (error != 0) {
			db_index_clear(&index);
			(void)close(fd);
			return error;
		}
		db->fd = fd;
		db->dev = st.st_dev;
		db->ino = st.st_ino;
		db->has_header = 1;
		db->file_size = good_end;
		db->read_offset = good_end;
		db->serial = last_serial;
		db->live_bytes = live_bytes;
		db->index = index;
		if (had_damaged_marker != 0)
			*damaged_out = 1U;
		return 0;
	}

	/* Damaged path: persists ".damaged", copies to ".bad-<seconds>", then rewrites. */
	error = db_create_damaged_marker(db);
	if (error != 0) {
		db_index_clear(&index);
		(void)close(fd);
		return error;
	}
	bad_path = NULL;
	error = db_backup_bad_file(db, fd, file_size, &bad_path);
	if (error != 0) {
		db_index_clear(&index);
		(void)close(fd);
		return error;
	}

	/* Rewrites all recovered entries into a clean file with a fresh nonce. */
	new_fd = -1;
	new_offsets = NULL;
	write_empty_serial = 0;
	if (last_serial > 0U)
		write_empty_serial = 1;
	error = db_write_compacted(db,
				   fd,
				   &index,
				   last_serial,
				   write_empty_serial,
				   &new_fd,
				   &new_st,
				   new_nonce,
				   &new_size,
				   &new_serial,
				   &new_offsets);
	if (error != 0) {
		if (new_fd >= 0)
			(void)close(new_fd);
		else
			(void)unlink(bad_path);
		free(bad_path);
		free(new_offsets);
		db_index_clear(&index);
		(void)close(fd);
		return error;
	}
	keep_base = strrchr(bad_path, '/');
	if (keep_base != NULL)
		keep_base++;
	else
		keep_base = bad_path;

	/* Updates entry value offsets to point into the freshly written file. */
	for (i = 0U; i < index.count; i++)
		index.entries[i].val_offset = new_offsets[i];
	free(new_offsets);
	(void)close(fd);
	db_prune_bad_files(db, keep_base);
	free(bad_path);

	/* Publishes the repaired state and signals damage to the caller. */
	db->fd = new_fd;
	db->dev = new_st.st_dev;
	db->ino = new_st.st_ino;
	db->has_header = 1;
	db->file_size = new_size;
	db->read_offset = new_size;
	db->serial = new_serial;
	db->live_bytes = live_bytes;
	db->index = index;
	memcpy(db->nonce, new_nonce, DB_NONCE_LEN);
	*damaged_out = 1U;

	/* Succeeded: damaged file was preserved and replaced with recoverable frames. */
	return 0;
}

/* Opens a database file in read-only mode without ever writing or truncating. */
static int
db_open_reader(
	struct ol_db *db)
{
	unsigned char header[DB_HEADER_LEN];
	struct stat st;
	struct db_load_list list;
	struct db_index index;
	size_t head_len;
	uint64_t file_size;
	uint64_t end_pos;
	uint64_t end_serial;
	uint64_t live_bytes;
	int fd;
	int is_newer;
	int cmp_magic;
	int cmp_copy;
	int nonce_found;
	int stat_result;
	int error;

	/* Opens the existing file read-only with close-on-exec. */
	fd = open(db->path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return errno;

	/* Verifies the opened descriptor is a regular file. */
	stat_result = fstat(fd, &st);
	if (stat_result != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	if (!S_ISREG(st.st_mode)) {
		(void)close(fd);
		return EINVAL;
	}
	if (st.st_size < 0 || (uint64_t)st.st_size > OL_DB_FILE_MAX) {
		(void)close(fd);
		return EFBIG;
	}
	file_size = (uint64_t)st.st_size;

	/* Checks the header version before exposing any empty or partial file. */
	if (file_size >= DB_HEADER_MAGIC_LEN) {
		head_len = DB_HEADER_LEN;
		if (file_size < DB_HEADER_LEN)
			head_len = (size_t)file_size;
		error = db_pread_all(fd, header, head_len, 0U);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
		is_newer = db_header_is_newer_version(header, head_len);
		if (is_newer != 0) {
			(void)close(fd);
			return ENOTSUP;
		}
	}

	/* Keeps an empty or partial-header file open as an empty table for later refresh. */
	db->fd = fd;
	db->dev = st.st_dev;
	db->ino = st.st_ino;
	if (file_size < DB_HEADER_LEN) {
		db->has_header = 0;
		db->file_size = 0U;
		db->read_offset = 0U;
		db->serial = 0U;
		return 0;
	}

	/* Selects a matching nonce from the 32-byte header already read above. */
	cmp_magic = memcmp(header, db_header_magic, DB_HEADER_MAGIC_LEN);
	cmp_copy = memcmp(header, header + DB_HEADER_COPY_LEN, DB_HEADER_COPY_LEN);
	nonce_found = 0;
	if (cmp_magic == 0 && cmp_copy == 0) {
		memcpy(db->nonce, header + DB_HEADER_MAGIC_LEN, DB_NONCE_LEN);
		nonce_found = 1;
	} else {
		error = db_choose_damaged_nonce(fd, file_size, header, db->nonce, &nonce_found);
		if (error != 0)
			return error;
	}

	/* Bytes past a header nobody can read are a damaged table, which an empty one is not: the writer mends it, and the reader tries again. */
	if (nonce_found == 0 && file_size > DB_HEADER_LEN)
		return EBADMSG;
	if (nonce_found == 0) {
		db->has_header = 0;
		db->file_size = 0U;
		db->read_offset = 0U;
		db->serial = 0U;
		return 0;
	}

	/* Reads contiguous valid frames, stopping at the first mismatch. */
	memset(&list, 0, sizeof(list));
	end_pos = DB_HEADER_LEN;
	end_serial = 0U;
	error = db_scan_reader(fd, DB_HEADER_LEN, file_size, db->nonce, 0U, &list, &end_pos, &end_serial);
	if (error != 0) {
		db_load_list_free(&list);
		return error;
	}

	/* Builds the sorted live index from the validated prefix. */
	memset(&index, 0, sizeof(index));
	live_bytes = 0U;
	error = db_build_index_from_list(&list, &index, &live_bytes);
	db_load_list_free(&list);
	if (error != 0)
		return error;

	db->has_header = 1;
	db->file_size = end_pos;
	db->read_offset = end_pos;
	db->serial = end_serial;
	db->live_bytes = live_bytes;
	db->index = index;

	/* Succeeded: reader handle is ready. */
	return 0;
}

/* Reopens a reader's path from scratch and swaps its state atomically on success. */
static int
db_refresh_reopen_locked(
	struct ol_db *db)
{
	struct ol_db temp;
	int error;

	/* Opens the new path into a temporary handle so the old handle stays usable on error. */
	memset(&temp, 0, sizeof(temp));
	temp.fd = -1;
	temp.path = db->path;
	error = db_open_reader(&temp);
	if (error != 0) {
		if (temp.fd >= 0)
			(void)close(temp.fd);
		db_index_clear(&temp.index);
		return error;
	}

	/* Replaces the old descriptor and index with the freshly read state. */
	if (db->fd >= 0)
		(void)close(db->fd);
	db_index_clear(&db->index);
	db->fd = temp.fd;
	db->dev = temp.dev;
	db->ino = temp.ino;
	db->has_header = temp.has_header;
	memcpy(db->nonce, temp.nonce, DB_NONCE_LEN);
	db->file_size = temp.file_size;
	db->read_offset = temp.read_offset;
	db->serial = temp.serial;
	db->live_bytes = temp.live_bytes;
	db->index = temp.index;

	/* Succeeded: handle now reflects the replaced file. */
	return 0;
}

/* Returns the first index in entries whose key is greater than or equal to key. */
static size_t
db_lower_bound(
	const struct db_index *index,
	const char *key,
	size_t key_len)
{
	size_t lo;
	size_t hi;
	size_t mid;
	size_t found_len;
	const char *found;
	int cmp;

	/* Binary searches for the insertion point of key. */
	lo = 0U;
	hi = index->count;
	while (lo < hi) {
		mid = lo + (hi - lo) / 2U;
		found = db_index_key(index, mid, &found_len);
		cmp = db_key_cmp(found, found_len, key, key_len);
		if (cmp < 0)
			lo = mid + 1U;
		else
			hi = mid;
	}

	/* Returns the first index >= key. */
	return lo;
}

/* Returns the first index in entries whose key is strictly greater than key. */
static size_t
db_upper_bound(
	const struct db_index *index,
	const char *key,
	size_t key_len)
{
	size_t lo;
	size_t hi;
	size_t mid;
	size_t found_len;
	const char *found;
	int cmp;

	/* Binary searches for the first entry strictly past key. */
	lo = 0U;
	hi = index->count;
	while (lo < hi) {
		mid = lo + (hi - lo) / 2U;
		found = db_index_key(index, mid, &found_len);
		cmp = db_key_cmp(found, found_len, key, key_len);
		if (cmp <= 0)
			lo = mid + 1U;
		else
			hi = mid;
	}

	/* Returns the first index > key. */
	return lo;
}

/* Computes a 64-bit FNV-1a hash of a key for O(1) watcher deduplication. */
static uint64_t
db_hash_key(
	const char *key,
	size_t key_len)
{
	uint64_t hash;
	size_t i;

	/* Folds every byte of the key using the standard 64-bit FNV-1a constants. */
	hash = 14695981039346656037ULL;
	for (i = 0U; i < key_len; i++) {
		hash ^= (uint64_t)(unsigned char)key[i];
		hash *= 1099511628211ULL;
	}

	/* Returns the 64-bit key hash. */
	return hash;
}

/* Frees all queued key strings and hash buckets held by a watcher. */
static void
db_watch_discard_keys_locked(
	struct ol_db_watch *watch)
{
	size_t i;

	/* Frees every owned key string before freeing the pointer and bucket arrays. */
	if (watch->keys != NULL) {
		for (i = 0U; i < watch->key_count; i++)
			free(watch->keys[i]);
		free(watch->keys);
	}
	free(watch->buckets);
	watch->keys = NULL;
	watch->key_count = 0U;
	watch->key_cap = 0U;
	watch->key_bytes = 0U;
	watch->buckets = NULL;
	watch->bucket_cap = 0U;
}

/* Switches a watcher to full-rescan mode and discards individual queued keys. */
static void
db_watch_set_all_locked(
	struct ol_db_watch *watch)
{
	/* Releases queued per-key state and records that a full rescan is needed. */
	db_watch_discard_keys_locked(watch);
	watch->all = 1;
	watch->has_changes = 1;
}

/* Allocates a larger power-of-two bucket table and rehashes all queued keys. */
static int
db_watch_grow_buckets_locked(
	struct ol_db_watch *watch,
	size_t need_entries)
{
	size_t *new_buckets;
	size_t new_cap;
	size_t mask;
	size_t slot;
	size_t i;
	uint64_t hash;

	/* Picks the smallest power of two >= 64 keeping load factor at or below 0.5. */
	new_cap = 64U;
	while (new_cap < need_entries * 2U)
		new_cap *= 2U;

	/* Allocates zero-initialized empty buckets (0 marks an unoccupied slot). */
	new_buckets = calloc(new_cap, sizeof(*new_buckets));
	if (new_buckets == NULL)
		return ENOMEM;

	/* Reinserts every currently queued key into the new table. */
	mask = new_cap - 1U;
	for (i = 0U; i < watch->key_count; i++) {
		hash = db_hash_key(watch->keys[i], strlen(watch->keys[i]));
		slot = (size_t)(hash & (uint64_t)mask);
		while (new_buckets[slot] != 0U)
			slot = (slot + 1U) & mask;
		new_buckets[slot] = i + 1U;
	}

	free(watch->buckets);
	watch->buckets = new_buckets;
	watch->bucket_cap = new_cap;

	/* Succeeded: bucket table has room for need_entries without crowding. */
	return 0;
}

/* Adds one distinct key to a watcher, falling back to all = 1 on limit or OOM. */
static void
db_watch_add_key_locked(
	struct ol_db_watch *watch,
	const char *key,
	size_t key_len)
{
	char **grown;
	char *key_copy;
	size_t mask;
	size_t slot;
	size_t idx;
	size_t new_cap;
	uint64_t hash;
	int cmp;
	int error;

	/* Already in full-rescan mode: no per-key tracking is needed. */
	if (watch->all != 0)
		return;

	/* Probes the open-addressed hash table for an existing entry in O(1). */
	hash = db_hash_key(key, key_len);
	if (watch->bucket_cap > 0U) {
		mask = watch->bucket_cap - 1U;
		slot = (size_t)(hash & (uint64_t)mask);
		while (watch->buckets[slot] != 0U) {
			idx = watch->buckets[slot] - 1U;
			cmp = strcmp(watch->keys[idx], key);
			if (cmp == 0)
				return;
			slot = (slot + 1U) & mask;
		}
	}

	/* Switches to full-rescan mode when adding this key would exceed the caps. */
	if (watch->key_count >= DB_WATCH_KEYS_MAX ||
	    key_len > DB_WATCH_BYTES_MAX - watch->key_bytes) {
		db_watch_set_all_locked(watch);
		return;
	}

	/* Ensures the dense key pointer array has room for one more entry. */
	if (watch->key_count == watch->key_cap) {
		new_cap = 32U;
		if (watch->key_cap > 0U)
			new_cap = watch->key_cap * 2U;
		grown = realloc(watch->keys, new_cap * sizeof(*grown));
		if (grown == NULL) {
			db_watch_set_all_locked(watch);
			return;
		}
		watch->keys = grown;
		watch->key_cap = new_cap;
	}

	/* Ensures the bucket table stays at or below 50% load factor. */
	if ((watch->key_count + 1U) * 2U > watch->bucket_cap) {
		error = db_watch_grow_buckets_locked(watch, watch->key_count + 1U);
		if (error != 0) {
			db_watch_set_all_locked(watch);
			return;
		}
	}

	/* Copies the key string into watcher-owned memory. */
	key_copy = malloc(key_len + 1U);
	if (key_copy == NULL) {
		db_watch_set_all_locked(watch);
		return;
	}
	memcpy(key_copy, key, key_len);
	key_copy[key_len] = '\0';

	/* Appends the key and records its index in the bucket table. */
	idx = watch->key_count;
	watch->keys[idx] = key_copy;
	watch->key_count++;
	watch->key_bytes += key_len;
	mask = watch->bucket_cap - 1U;
	slot = (size_t)(hash & (uint64_t)mask);
	while (watch->buckets[slot] != 0U)
		slot = (slot + 1U) & mask;
	watch->buckets[slot] = idx + 1U;
}

/* Records all keys of a committed batch into every open watcher under db->lock. */
static void
db_watches_notify_locked(
	struct ol_db *db,
	const struct db_batch_item *const *uniq,
	size_t uniq_count,
	uint64_t serial)
{
	struct ol_db_watch *watch;
	size_t j;
	int error;

	/* Notifies each watcher atomically under its own inner mutex. */
	for (watch = db->watches; watch != NULL; watch = watch->next) {
		error = pthread_mutex_lock(&watch->lock);
		if (error != 0)
			continue;

		watch->serial = serial;
		if (watch->all == 0) {
			for (j = 0U; j < uniq_count; j++) {
				db_watch_add_key_locked(watch,
							uniq[j]->key,
							(size_t)uniq[j]->key_len);
				if (watch->all != 0)
					break;
			}
		}
		watch->has_changes = 1;
		(void)pthread_cond_broadcast(&watch->cond);

		(void)pthread_mutex_unlock(&watch->lock);
	}
}

/* Marks a writer handle permanently broken and wakes every open watcher with EIO. */
static void
db_mark_broken_locked(
	struct ol_db *db)
{
	struct ol_db_watch *watch;
	int error;

	/* Records permanent EIO state on the database handle under its write lock. */
	db->broken = 1;

	/* Propagates broken state to every open watcher under its inner mutex. */
	for (watch = db->watches; watch != NULL; watch = watch->next) {
		/* Sets the watcher broken flag and wakes blocked waiters under watch->lock. */
		error = pthread_mutex_lock(&watch->lock);
		if (error != 0)
			continue;

		watch->broken = 1;
		(void)pthread_cond_broadcast(&watch->cond);

		(void)pthread_mutex_unlock(&watch->lock);
	}
}
