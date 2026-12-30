/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Durable local change queue, incoming spool and open recovery (queue.h).
 *
 * Holds all queue functions that do not require ol_cancel or ol_outcome_clear
 * so desktop apps and Settings link only LIBONLINE_CORE_SOURCES.
 */

#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/words.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Spool, cleanup and sequence constants. */
#define QUEUE_OPEN_PRUNE_MAX	1000U
#define QUEUE_STALE_SEC		86400LL
#define QUEUE_U_EXPIRE_SEC	(30LL * 86400LL)
#define QUEUE_JOIN_HOP_MAX	8U
#define QUEUE_SEQ_MAX_SAFE	(1ULL << 53)
#define QUEUE_DAMAGE_JUMP	(1ULL << 32)
#define QUEUE_IO_CHUNK		65536U
#define QUEUE_STREAM_LENGTH	16U
#define QUEUE_STREAM_NEW_LENGTH	(2U + QUEUE_STREAM_LENGTH + 1U + 4U + 36U)	/* "i/<stream>/new-<uuid>" */

/*
 * Parsed directory entry used to sort incoming files chronologically.
 */
struct queue_dir_name {
	char *name;
	char uuid[37];
	uint64_t stamp;
};

static int queue_is_hex(char ch);
static int queue_is_valid_uuid(const char *uuid);
static int queue_is_lower_uuid(const char *text);
static int queue_gen_uuid(char uuid_out[37]);
static int queue_mkdir_if_missing(const char *path);
static int queue_fsync_dir(const char *dir_path);
static int queue_write_temp_and_rename(const char *dir_path, const char *final_name, const void *data, size_t len);
static int queue_copy_fd_and_rename(const char *dir_path, const char *final_name, int src_fd, uint64_t expected_size, int check_size);
static int queue_copy_file_and_rename(const char *src_path, const char *dst_dir, const char *final_name);
static int queue_read_file_bounded(const char *path, size_t max_bytes, void **out_buf, size_t *out_len);
static int queue_parse_incoming_name(const char *name, uint64_t *stamp_out, char uuid_out[37]);
static int queue_parse_bad_name(const char *name, char uuid_out[37]);
static int queue_dir_name_cmp(const void *a, const void *b);
static int queue_parse_q_key(const char *key, uint64_t *seq_out);
static void queue_format_q_key(uint64_t seq, char *buf, size_t room);
static int queue_read_n_last(struct ol_db *db, uint64_t *last_out, int *found_out);
static int queue_put_n_last(struct ol_batch *batch, uint64_t last);
static int queue_read_u_record(struct ol_db *db, const char *uuid, char *state_buf, size_t state_room, char to_uuid[37], int64_t *time_out, int *found_out);
static int queue_resolve_u_seq(struct ol_db *db, const char *uuid, uint64_t *seq_out);
static struct mj_value *queue_clone_mj(const struct mj_value *src);
static int queue_check_patch_size(const struct mj_value *patch);
static int queue_serialize_change(const struct ol_change *ch, char **out_json, size_t *out_len);
static int queue_parse_change_json(const void *bytes, size_t len, struct ol_change *ch, int require_object, int *unreadable_out);
static void queue_copy_change_fields(struct ol_change *dst, const struct ol_change *src);
static int queue_is_payload_referenced(struct ol_db *db, const char *incoming_dir, const char *payload_name);
static int queue_find_last_for_object(struct ol_db *db, const char *resolved_obj, struct ol_change *last_out, int *found_out);
static int queue_add_internal_locked(struct ol_queue *queue, const struct ol_change *change, int check_payload_file, uint64_t *seq_out);
static int queue_recover_bad_files(struct ol_queue *queue, const char *inc_dir, uint64_t *current_last);
static int queue_cleanup_incoming_stale(const char *inc_dir, int64_t wall_now);
static int queue_cleanup_payload_dir(struct ol_queue *queue, const char *inc_dir, const char *pay_dir, int effective_damaged, int has_unreadable_q, uint64_t *current_last, int64_t wall_now);
static int queue_prune_u_records(struct ol_db *db, int64_t wall_now);
static int queue_list_contains(char *const *list, size_t count, const char *target);
static void queue_free_str_list(char **list, size_t count);
static int queue_str_list_add(char ***list, size_t *count, size_t *cap, const char *item);
static int queue_scan_refs(struct ol_db *db, const char *inc_dir, char ***pay_refs, size_t *pay_count, char ***after_refs, size_t *after_count, int64_t *oldest_added_out, int *has_q_out);
static int queue_ends_with(const char *str, const char *suffix);
static int queue_starts_with(const char *str, const char *prefix);
static int queue_join_path(char *out, size_t room, const char *dir, const char *name, const char *ext);

/*
 * Releases all heap memory owned by change and zeroes the struct.
 */
void
ol_change_clear(
	struct ol_change *change)
{
	/* Ignores a NULL change pointer. */
	if (change == NULL)
		return;

	free(change->object);
	mj_free(change->patch);
	free(change->base);
	free(change->payload);
	free(change->detail);
	memset(change, 0, sizeof(*change));
}

/*
 * Writes a change (and optional payload descriptor) durably into incoming/.
 */
int
ol_incoming_put(
	const char *directory,
	const struct ol_change *change,
	int payload,
	char uuid[37])
{
	char inc_dir[PATH_MAX];
	struct stat st;
	struct ol_change copy;
	char chosen_uuid[37];
	DIR *dp;
	struct dirent *ent;
	uint64_t max_ns;
	struct timespec ts;
	uint64_t now_ns;
	uint64_t stamp_ns;
	char base_name[128];
	char json_name[144];
	char data_name[144];
	char json_path[PATH_MAX];
	char *json_text;
	size_t json_len;
	int error;

	/* Validates required inputs. */
	if (directory == NULL || directory[0] == '\0' || change == NULL)
		return EINVAL;
	if (change->object == NULL || change->object[0] == '\0')
		return EINVAL;

	/* Verifies that the account's incoming directory still exists. */
	(void)snprintf(inc_dir, sizeof(inc_dir), "%s/incoming", directory);
	if (stat(inc_dir, &st) != 0)
		return errno;
	if (!S_ISDIR(st.st_mode))
		return ENOTDIR;

	/* Selects caller-supplied UUID or generates a fresh random UUIDv4. */
	if (change->uuid[0] != '\0') {
		if (queue_is_valid_uuid(change->uuid) == 0)
			return EINVAL;
		memcpy(chosen_uuid, change->uuid, 37U);
	} else {
		error = queue_gen_uuid(chosen_uuid);
		if (error != 0)
			return error;
	}

	/* Validates patch and full change JSON before touching disk. */
	error = queue_check_patch_size(change->patch);
	if (error != 0)
		return error;

	memset(&copy, 0, sizeof(copy));
	queue_copy_change_fields(&copy, change);
	memcpy(copy.uuid, chosen_uuid, 37U);
	if (copy.added == 0)
		copy.added = ol_queue_wall_now();
	copy.state = OL_CHANGE_WAITING;
	if (payload >= 0 && (copy.payload == NULL || copy.payload[0] == '\0'))
		copy.payload = chosen_uuid;

	json_text = NULL;
	json_len = 0U;
	error = queue_serialize_change(&copy, &json_text, &json_len);
	if (error != 0)
		return error;
	if (json_len > OL_QUEUE_JSON_MAX) {
		free(json_text);
		return EMSGSIZE;
	}

	/* Scans incoming/ for the highest existing nanosecond timestamp. */
	max_ns = 0U;
	dp = opendir(inc_dir);
	if (dp == NULL) {
		error = errno;
		free(json_text);
		return error;
	}
	for (;;) {
		uint64_t s;
		char u[37];

		ent = readdir(dp);
		if (ent == NULL)
			break;
		if (queue_parse_incoming_name(ent->d_name, &s, u) == 0) {
			if (s > max_ns)
				max_ns = s;
		}
	}
	(void)closedir(dp);

	/* Picks a strictly monotonic nanosecond stamp even if the wall clock jumped back. */
	if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
		free(json_text);
		return errno;
	}
	now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
	stamp_ns = (now_ns > max_ns) ? now_ns : (max_ns + 1ULL);
	(void)snprintf(base_name, sizeof(base_name), "%020llu-%s", (unsigned long long)stamp_ns, chosen_uuid);
	(void)snprintf(json_name, sizeof(json_name), "%s.json", base_name);
	(void)snprintf(data_name, sizeof(data_name), "%s.data", base_name);

	/* Streams and fsyncs the payload file first when provided. */
	if (payload >= 0) {
		error = queue_copy_fd_and_rename(inc_dir, data_name, payload, change->payload_size, change->payload_size > 0U ? 1 : 0);
		if (error != 0) {
			free(json_text);
			return error;
		}
	}

	/* Writes, fsyncs and renames the change JSON file. */
	error = queue_write_temp_and_rename(inc_dir, json_name, json_text, json_len);
	free(json_text);
	if (error != 0)
		return error;

	/* Flushes the directory entry updates before verifying visibility. */
	error = queue_fsync_dir(inc_dir);
	if (error != 0)
		return error;

	/* Verifies the json file is still reachable under directory (handles account removal races). */
	error = queue_join_path(json_path, sizeof(json_path), inc_dir, json_name, NULL);
	if (error != 0)
		return error;
	if (stat(json_path, &st) != 0) {
		error = errno;
		if (error == ENOENT)
			return ENOENT;
		return error;
	}

	if (uuid != NULL)
		memcpy(uuid, chosen_uuid, 37U);

	/* Succeeded: change is durable in incoming/. */
	return 0;
}

/*
 * Iterates incoming JSON spool entries in chronological name order for app readers.
 */
int
ol_incoming_each(
	const char *directory,
	int (*each)(void *context, const struct ol_change *change),
	void *context)
{
	char inc_dir[PATH_MAX];
	DIR *dp;
	struct dirent *ent;
	struct queue_dir_name *items;
	size_t count;
	size_t cap;
	size_t i;
	int result;
	int error;

	/* Validates arguments. */
	if (directory == NULL || directory[0] == '\0' || each == NULL)
		return EINVAL;

	/* Opens incoming/; missing directory means nothing is pending. */
	(void)snprintf(inc_dir, sizeof(inc_dir), "%s/incoming", directory);
	dp = opendir(inc_dir);
	if (dp == NULL) {
		error = errno;
		if (error == ENOENT)
			return 0;
		return error;
	}

	/* Collects and sorts valid *.json spool names. */
	items = NULL;
	count = 0U;
	cap = 0U;
	for (;;) {
		uint64_t stamp;
		char u[37];

		ent = readdir(dp);
		if (ent == NULL)
			break;
		if (queue_ends_with(ent->d_name, ".json") == 0)
			continue;
		if (queue_parse_incoming_name(ent->d_name, &stamp, u) != 0)
			continue;
		if (count == cap) {
			size_t new_cap;
			struct queue_dir_name *grown;

			new_cap = (cap == 0U) ? 16U : cap * 2U;
			grown = realloc(items, new_cap * sizeof(*grown));
			if (grown == NULL) {
				(void)closedir(dp);
				for (i = 0U; i < count; i++)
					free(items[i].name);
				free(items);
				return ENOMEM;
			}
			items = grown;
			cap = new_cap;
		}
		items[count].name = strdup(ent->d_name);
		if (items[count].name == NULL) {
			(void)closedir(dp);
			for (i = 0U; i < count; i++)
				free(items[i].name);
			free(items);
			return ENOMEM;
		}
		items[count].stamp = stamp;
		memcpy(items[count].uuid, u, 37U);
		count++;
	}
	(void)closedir(dp);

	if (count > 1U)
		qsort(items, count, sizeof(*items), queue_dir_name_cmp);

	/* Reads and passes each entry to the callback, ignoring concurrent ENOENT. */
	result = 0;
	for (i = 0U; i < count; i++) {
		char path[PATH_MAX];
		void *buf;
		size_t len;
		struct ol_change ch;
		int unreadable;

		if (queue_join_path(path, sizeof(path), inc_dir, items[i].name, NULL) != 0)
			continue;
		buf = NULL;
		len = 0U;
		error = queue_read_file_bounded(path, OL_QUEUE_JSON_MAX, &buf, &len);
		if (error == ENOENT)
			continue;
		if (error != 0)
			continue;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = queue_parse_change_json(buf, len, &ch, 1, &unreadable);
		free(buf);
		if (error != 0 || unreadable != 0) {
			ol_change_clear(&ch);
			continue;
		}

		result = each(context, &ch);
		ol_change_clear(&ch);
		if (result != 0)
			break;
	}

	for (i = 0U; i < count; i++)
		free(items[i].name);
	free(items);

	/* Returns callback stop code or 0 on complete scan. */
	return result;
}

/*
 * Opens a change queue handle (writer when ops != NULL, reader when ops == NULL).
 */
int
ol_queue_open(
	struct ol_db *db,
	const char *directory,
	unsigned damaged,
	const struct ol_queue_ops *ops,
	void *context,
	struct ol_queue **queue)
{
	struct ol_queue *handle;
	char inc_dir[PATH_MAX];
	char pay_dir[PATH_MAX];
	struct ol_batch *step1_batch;
	uint64_t n_last;
	int has_n_last;
	uint64_t max_seen;
	int effective_damaged;
	int has_unreadable_q;
	char qkey[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	int has_after;
	uint64_t current_last;
	int64_t wall_now;
	int lock_init;
	int error;

	/* Validates arguments and clears output handle. */
	if (queue == NULL)
		return EINVAL;
	*queue = NULL;
	if (db == NULL || directory == NULL || directory[0] == '\0')
		return EINVAL;

	/* Allocates and initializes the queue handle. */
	handle = calloc(1U, sizeof(*handle));
	if (handle == NULL)
		return ENOMEM;

	lock_init = 0;
	error = pthread_mutex_init(&handle->lock, NULL);
	if (error != 0) {
		free(handle);
		return error;
	}
	lock_init = 1;

	handle->db = db;
	handle->dir = strdup(directory);
	if (handle->dir == NULL) {
		error = ENOMEM;
		goto fail;
	}
	handle->context = context;
	if (ops != NULL) {
		handle->ops = *ops;
		handle->has_ops = 1;
	}

	/* Reader handles perform no spool recovery or disk mutations. */
	if (handle->has_ops == 0) {
		*queue = handle;
		return 0;
	}

	/* Ensures incoming/ and payload/ subdirectories exist for writer handles. */
	(void)snprintf(inc_dir, sizeof(inc_dir), "%s/incoming", handle->dir);
	(void)snprintf(pay_dir, sizeof(pay_dir), "%s/payload", handle->dir);
	error = queue_mkdir_if_missing(inc_dir);
	if (error != 0)
		goto fail;
	error = queue_mkdir_if_missing(pay_dir);
	if (error != 0)
		goto fail;

	/* Step 1: inspects n/last and all q/ records for sending/damaged recovery. */
	n_last = 0U;
	has_n_last = 0;
	error = queue_read_n_last(db, &n_last, &has_n_last);
	if (error != 0)
		goto fail;

	effective_damaged = (damaged != 0U || has_n_last == 0) ? 1 : 0;
	max_seen = n_last;
	has_unreadable_q = 0;

	error = ol_batch_new(&step1_batch);
	if (error != 0)
		goto fail;

	has_after = 0;
	for (;;) {
		struct ol_change ch;
		uint64_t key_seq;
		int unreadable;
		int dirty;

		error = ol_db_next(db, "q/", has_after != 0 ? after : NULL, qkey, sizeof(qkey));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0) {
			ol_batch_free(step1_batch);
			goto fail;
		}
		(void)snprintf(after, sizeof(after), "%s", qkey);
		has_after = 1;

		key_seq = 0U;
		if (queue_parse_q_key(qkey, &key_seq) == 0 && key_seq > max_seen)
			max_seen = key_seq;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(db, qkey, &ch, &unreadable);
		if (error != 0) {
			ol_batch_free(step1_batch);
			goto fail;
		}
		if (unreadable != 0) {
			has_unreadable_q = 1;
			ol_change_clear(&ch);
			continue;
		}

		if (ch.seq > max_seen && ch.seq <= QUEUE_SEQ_MAX_SAFE)
			max_seen = ch.seq;
		if (ch.touched > max_seen && ch.touched <= QUEUE_SEQ_MAX_SAFE)
			max_seen = ch.touched;

		dirty = 0;
		if (effective_damaged != 0) {
			if (ch.state == OL_CHANGE_SENDING) {
				ch.state = OL_CHANGE_WAITING;
				dirty = 1;
			}
			if (ch.unsure == 0 || ch.first_sent != 0 || ch.twice != 0 || ch.tried == 0) {
				ch.unsure = 1;
				ch.first_sent = 0;
				ch.twice = 0;
				ch.tried = 1;
				dirty = 1;
			}
		} else if (ch.state == OL_CHANGE_SENDING) {
			ch.state = OL_CHANGE_WAITING;
			ch.unsure = 1;
			dirty = 1;
		}

		if (dirty != 0) {
			error = ol_queue_db_put_change(step1_batch, &ch);
			if (error != 0) {
				ol_change_clear(&ch);
				ol_batch_free(step1_batch);
				goto fail;
			}
		}
		ol_change_clear(&ch);
	}

	/* Advances n/last past all previously reported numbers when damaged or empty. */
	if (effective_damaged != 0) {
		struct timespec ts;
		uint64_t now_us;
		uint64_t base_seq;
		uint64_t jump_last;

		if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
			ol_batch_free(step1_batch);
			error = errno;
			goto fail;
		}
		now_us = (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
		base_seq = max_seen + QUEUE_DAMAGE_JUMP;
		jump_last = (now_us > base_seq) ? now_us : base_seq;
		if (jump_last > QUEUE_SEQ_MAX_SAFE)
			jump_last = QUEUE_SEQ_MAX_SAFE;
		error = queue_put_n_last(step1_batch, jump_last);
		if (error != 0) {
			ol_batch_free(step1_batch);
			goto fail;
		}
		current_last = jump_last;
	} else {
		current_last = n_last;
	}

	OL_STOP("open_step1_before");
	error = ol_db_commit(db, step1_batch);
	ol_batch_free(step1_batch);
	if (error != 0)
		goto fail;
	OL_STOP("open_step1_after");

	/* Step 2: drains incoming/ before cleaning unreferenced payloads. */
	error = ol_queue_take(handle, NULL);
	if (error != 0 && error != ENOSPC)
		goto fail;
	OL_STOP("open_step2_after");

	/* Re-reads n/last after take may have advanced it. */
	error = queue_read_n_last(db, &current_last, &has_n_last);
	if (error != 0)
		goto fail;

	/* Step 3: recovers any .bad incoming files and sweeps stale/orphaned files. */
	error = queue_recover_bad_files(handle, inc_dir, &current_last);
	if (error != 0)
		goto fail;

	wall_now = ol_queue_wall_now();
	error = queue_cleanup_incoming_stale(inc_dir, wall_now);
	if (error != 0)
		goto fail;

	error = queue_cleanup_payload_dir(handle, inc_dir, pay_dir, effective_damaged, has_unreadable_q, &current_last, wall_now);
	if (error != 0)
		goto fail;
	OL_STOP("open_step3_after");

	/* Step 4: expires completed u/ records past 30 days once safe. */
	error = queue_prune_u_records(db, wall_now);
	if (error != 0)
		goto fail;
	OL_STOP("open_step4_after");

	*queue = handle;

	/* Succeeded: queue handle is open and recovered. */
	return 0;

fail:
	if (lock_init != 0)
		(void)pthread_mutex_destroy(&handle->lock);
	free(handle->dir);
	free(handle);
	return error;
}

/*
 * Releases a queue handle and all in-memory tracking buffers.
 */
void
ol_queue_close(
	struct ol_queue *queue)
{
	size_t i;

	/* Accepts a NULL queue safely. */
	if (queue == NULL)
		return;

	for (i = 0U; i < queue->in_flight_count; i++)
		free(queue->in_flight[i].resolved_object);
	free(queue->in_flight);

	for (i = 0U; i < queue->save_pending_count; i++) {
		free(queue->save_pending[i].resolved_object);
		ol_change_clear(queue->save_pending[i].change);
		free(queue->save_pending[i].change);
		if (queue->save_pending[i].settle != NULL) {
			free(queue->save_pending[i].settle->key);
			free(queue->save_pending[i].settle->value);
			free(queue->save_pending[i].settle);
		}
		free(queue->save_pending[i].old_payload_unlink);
	}
	free(queue->save_pending);

	for (i = 0U; i < OL_SETTLED_RING_MAX; i++)
		free(queue->settled_ring[i].key);

	for (i = 0U; i < queue->page_touched_count; i++)
		free(queue->page_touched[i].key);
	free(queue->page_touched);

	free(queue->apart_waits);
	free(queue->seq_mem);
	free(queue->dir);
	(void)pthread_mutex_destroy(&queue->lock);
	free(queue);
}

/*
 * Adds a change from inside the daemon, deduplicating against u/ and joining
 * an eligible waiting or stuck change when permitted.
 */
int
ol_queue_add(
	struct ol_queue *queue,
	const struct ol_change *change,
	uint64_t *seq)
{
	int error;

	/* Clears optional output sequence number before checking inputs. */
	if (seq != NULL)
		*seq = 0U;
	if (queue == NULL || change == NULL)
		return EINVAL;
	if (queue->has_ops == 0)
		return EROFS;

	ol_queue_lock(queue);
	error = queue_add_internal_locked(queue, change, 1, seq);
	ol_queue_unlock(queue);

	return error;
}

/*
 * Imports pending incoming JSON and data spool files in chronological order.
 */
int
ol_queue_take(
	struct ol_queue *queue,
	unsigned *taken)
{
	char inc_dir[PATH_MAX];
	char pay_dir[PATH_MAX];
	DIR *dp;
	struct dirent *ent;
	struct queue_dir_name *items;
	size_t count;
	size_t cap;
	size_t i;
	unsigned imported;
	int inc_dirty;
	int pay_dirty;
	int error;

	/* Clears optional count before locking. */
	if (taken != NULL)
		*taken = 0U;
	if (queue == NULL)
		return EINVAL;
	if (queue->has_ops == 0)
		return EROFS;

	ol_queue_lock(queue);

	(void)snprintf(inc_dir, sizeof(inc_dir), "%s/incoming", queue->dir);
	(void)snprintf(pay_dir, sizeof(pay_dir), "%s/payload", queue->dir);

	dp = opendir(inc_dir);
	if (dp == NULL) {
		error = errno;
		ol_queue_unlock(queue);
		if (error == ENOENT)
			return 0;
		return error;
	}

	items = NULL;
	count = 0U;
	cap = 0U;
	for (;;) {
		uint64_t stamp;
		char u[37];

		ent = readdir(dp);
		if (ent == NULL)
			break;
		if (queue_ends_with(ent->d_name, ".json") == 0)
			continue;
		if (queue_parse_incoming_name(ent->d_name, &stamp, u) != 0)
			continue;
		if (count == cap) {
			size_t new_cap;
			struct queue_dir_name *grown;

			new_cap = (cap == 0U) ? 16U : cap * 2U;
			grown = realloc(items, new_cap * sizeof(*grown));
			if (grown == NULL) {
				(void)closedir(dp);
				for (i = 0U; i < count; i++)
					free(items[i].name);
				free(items);
				ol_queue_unlock(queue);
				return ENOMEM;
			}
			items = grown;
			cap = new_cap;
		}
		items[count].name = strdup(ent->d_name);
		if (items[count].name == NULL) {
			(void)closedir(dp);
			for (i = 0U; i < count; i++)
				free(items[i].name);
			free(items);
			ol_queue_unlock(queue);
			return ENOMEM;
		}
		items[count].stamp = stamp;
		memcpy(items[count].uuid, u, 37U);
		count++;
	}
	(void)closedir(dp);

	if (count > 1U)
		qsort(items, count, sizeof(*items), queue_dir_name_cmp);

	imported = 0U;
	inc_dirty = 0;
	pay_dirty = 0;
	error = 0;

	for (i = 0U; i < count; i++) {
		char json_path[PATH_MAX];
		char data_path[PATH_MAX];
		char bad_path[PATH_MAX];
		char pay_path[PATH_MAX];
		char base_no_ext[144];
		size_t nlen;
		char u_state[32];
		char u_to[37];
		int64_t u_time;
		int u_found;
		void *buf;
		size_t len;
		struct ol_change ch;
		int unreadable;
		struct stat st_data;
		struct stat st_pay;
		int has_data;
		int need_payload;
		int bad_record;
		uint64_t assigned_seq;

		if (queue_join_path(json_path, sizeof(json_path), inc_dir, items[i].name, NULL) != 0)
			continue;
		nlen = strlen(items[i].name);
		if (nlen <= 5U || nlen - 5U >= sizeof(base_no_ext))
			continue;
		memcpy(base_no_ext, items[i].name, nlen - 5U);
		base_no_ext[nlen - 5U] = '\0';
		if (queue_join_path(data_path, sizeof(data_path), inc_dir, base_no_ext, ".data") != 0 ||
		    queue_join_path(bad_path, sizeof(bad_path), inc_dir, items[i].uuid, ".bad") != 0)
			continue;

		/* Discards already-recorded spool files without re-queuing (T6/T7/T10). */
		u_found = 0;
		error = queue_read_u_record(queue->db, items[i].uuid, u_state, sizeof(u_state), u_to, &u_time, &u_found);
		if (error != 0)
			break;
		if (u_found != 0) {
			(void)unlink(json_path);
			(void)unlink(data_path);
			inc_dirty = 1;
			continue;
		}

		/* Reads and validates the incoming change JSON within OL_QUEUE_JSON_MAX. */
		buf = NULL;
		len = 0U;
		bad_record = 0;
		error = queue_read_file_bounded(json_path, OL_QUEUE_JSON_MAX, &buf, &len);
		if (error == EMSGSIZE || error == EINVAL) {
			bad_record = 1;
			error = 0;
		} else if (error != 0) {
			break;
		}

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		if (bad_record == 0) {
			error = queue_parse_change_json(buf, len, &ch, 1, &unreadable);
			free(buf);
			if (error != 0)
				break;
			if (unreadable != 0 || queue_check_patch_size(ch.patch) != 0)
				bad_record = 1;
		}

		/* Validates payload presence and byte size when payload metadata is set. */
		if (bad_record == 0) {
			need_payload = (ch.payload != NULL && ch.payload[0] != '\0') || ch.payload_size > 0U;
			has_data = (stat(data_path, &st_data) == 0);
			if (need_payload != 0 || has_data != 0) {
				error = queue_join_path(pay_path, sizeof(pay_path), pay_dir, items[i].uuid, NULL);
				if (error != 0) {
					ol_change_clear(&ch);
					break;
				}
				if (has_data != 0) {
					if ((uint64_t)st_data.st_size != ch.payload_size) {
						bad_record = 1;
					} else {
						int link_rc;

						link_rc = link(data_path, pay_path);
						if (link_rc != 0 && errno == EEXIST) {
							if (stat(pay_path, &st_pay) == 0 &&
							    st_pay.st_dev == st_data.st_dev &&
							    st_pay.st_ino == st_data.st_ino) {
								link_rc = 0;
							} else {
								(void)unlink(pay_path);
								link_rc = link(data_path, pay_path);
							}
						}
						if (link_rc != 0 && (errno == EPERM || errno == EOPNOTSUPP)) {
							error = queue_copy_file_and_rename(data_path, pay_dir, items[i].uuid);
							if (error != 0) {
								ol_change_clear(&ch);
								break;
							}
							link_rc = 0;
						} else if (link_rc != 0) {
							error = errno;
							ol_change_clear(&ch);
							break;
						}
						pay_dirty = 1;
						OL_STOP("take_after_link");
					}
				} else {
					/* T9: accepts an already-linked payload/<uuid> if size matches. */
					if (stat(pay_path, &st_pay) != 0 || (uint64_t)st_pay.st_size != ch.payload_size)
						bad_record = 1;
				}
				if (bad_record == 0) {
					free(ch.payload);
					ch.payload = strdup(items[i].uuid);
					if (ch.payload == NULL) {
						error = ENOMEM;
						ol_change_clear(&ch);
						break;
					}
				}
			}
		}

		/* Converts unreadable or size-mismatched incoming entries via .bad -> blocked(unreadable). */
		if (bad_record != 0) {
			ol_change_clear(&ch);
			if (rename(json_path, bad_path) != 0) {
				error = errno;
				break;
			}
			error = queue_fsync_dir(inc_dir);
			if (error != 0)
				break;
			OL_STOP("take_after_bad_rename");

			memset(&ch, 0, sizeof(ch));
			memcpy(ch.uuid, items[i].uuid, 37U);
			ch.object = strdup("");
			ch.state = OL_CHANGE_BLOCKED;
			(void)snprintf(ch.error, sizeof(ch.error), "unreadable");
			ch.added = ol_queue_wall_now();
			if (ch.object == NULL) {
				error = ENOMEM;
				break;
			}
			assigned_seq = 0U;
			error = queue_add_internal_locked(queue, &ch, 0, &assigned_seq);
			ol_change_clear(&ch);
			if (error != 0)
				break;

			(void)unlink(bad_path);
			(void)unlink(data_path);
			inc_dirty = 1;
			imported++;
			continue;
		}

		/* Flushes payload/ before committing q/ so T4/T5 crashes never lose data. */
		if (pay_dirty != 0) {
			error = queue_fsync_dir(pay_dir);
			if (error != 0) {
				ol_change_clear(&ch);
				break;
			}
			pay_dirty = 0;
		}

		assigned_seq = 0U;
		error = queue_add_internal_locked(queue, &ch, 0, &assigned_seq);
		ol_change_clear(&ch);
		if (error != 0)
			break;

		OL_STOP("take_after_commit");
		(void)unlink(json_path);
		(void)unlink(data_path);
		inc_dirty = 1;
		imported++;
	}

	if (inc_dirty != 0) {
		int sync_err;

		sync_err = queue_fsync_dir(inc_dir);
		if (error == 0 && sync_err != 0)
			error = sync_err;
	}

	for (i = 0U; i < count; i++)
		free(items[i].name);
	free(items);
	ol_queue_unlock(queue);

	if (taken != NULL)
		*taken = imported;

	/* Reports any fatal take error while leaving remaining files in order. */
	if (error != 0)
		return error;

	/* Succeeded: all available incoming entries were imported. */
	return 0;
}

/*
 * Clears transient session/account/apart/FULL wait gates in memory.
 */
void
ol_queue_wake(
	struct ol_queue *queue)
{
	size_t i;

	/* Ignores a NULL handle. */
	if (queue == NULL)
		return;

	ol_queue_lock(queue);
	queue->session_blocked = 0;
	queue->session_wait_until = 0;
	queue->full_until_mono = 0;
	queue->apart_count = 0U;
	for (i = 0U; i < queue->seq_mem_count; i++) {
		queue->seq_mem[i].probe_next_mono = 0;
		queue->seq_mem[i].waits_next_mono = 0;
	}
	ol_queue_unlock(queue);
}

/*
 * Reads the next queued change with seq > after (optionally filtered by object).
 */
int
ol_queue_next(
	struct ol_queue *queue,
	const char *object,
	uint64_t after,
	struct ol_change *change)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	int error;

	/* Clears output struct before locking. */
	if (change == NULL)
		return EINVAL;
	memset(change, 0, sizeof(*change));
	if (queue == NULL)
		return EINVAL;

	if (after > 0U) {
		queue_format_q_key(after, cursor, sizeof(cursor));
		has_cursor = 1;
	} else {
		has_cursor = 0;
	}

	/* Scans q/ in sequence order for the first matching change. */
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change cand;
		int unreadable;

		error = ol_db_next(queue->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error != 0)
			return error;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		memset(&cand, 0, sizeof(cand));
		unreadable = 0;
		error = ol_queue_db_read_change(queue->db, qkey, &cand, &unreadable);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;

		if (unreadable != 0) {
			uint64_t key_seq;

			if (object != NULL && object[0] != '\0') {
				ol_change_clear(&cand);
				continue;
			}
			key_seq = 0U;
			(void)queue_parse_q_key(qkey, &key_seq);
			cand.seq = key_seq;
			cand.touched = key_seq;
			cand.object = strdup("");
			cand.state = OL_CHANGE_BLOCKED;
			(void)snprintf(cand.error, sizeof(cand.error), "unreadable");
			if (cand.object == NULL)
				return ENOMEM;
			*change = cand;
			return 0;
		}

		if (object != NULL) {
			if (cand.object == NULL || strcmp(cand.object, object) != 0) {
				ol_change_clear(&cand);
				continue;
			}
		}

		*change = cand;
		return 0;
	}
}

/*
 * Requests a user retry of seq (with twice == 1 valid only for blocked/unknown).
 */
int
ol_queue_retry(
	struct ol_queue *queue,
	uint64_t seq,
	int twice)
{
	char qkey[OL_DB_KEY_MAX + 1U];
	struct ol_change ch;
	int unreadable;
	int was_blocked_unknown;
	int was_full;
	int was_needs;
	struct ol_batch *batch;
	size_t i;
	int error;

	/* Validates arguments. */
	if (queue == NULL || seq == 0U)
		return EINVAL;
	if (queue->has_ops == 0)
		return EROFS;

	ol_queue_lock(queue);

	/* U5: leaves an actively running or save-pending change untouched and returns 0. */
	if (ol_queue_is_in_flight_locked(queue, seq) != 0) {
		ol_queue_unlock(queue);
		return 0;
	}

	queue_format_q_key(seq, qkey, sizeof(qkey));
	memset(&ch, 0, sizeof(ch));
	unreadable = 0;
	error = ol_queue_db_read_change(queue->db, qkey, &ch, &unreadable);
	if (error != 0) {
		ol_queue_unlock(queue);
		return error;
	}
	if (unreadable != 0 || ch.object == NULL || ch.object[0] == '\0') {
		ol_change_clear(&ch);
		ol_queue_unlock(queue);
		return EINVAL;
	}

	was_blocked_unknown = (ch.state == OL_CHANGE_BLOCKED && strcmp(ch.error, "unknown") == 0);
	was_full = (strcmp(ch.error, "full") == 0);
	was_needs = (strcmp(ch.error, "needs") == 0);

	ch.state = OL_CHANGE_WAITING;
	ch.restart = 1;
	ch.twice = (twice != 0 && was_blocked_unknown != 0) ? 1 : 0;
	ch.attempts = 0U;
	ch.next_time = 0;
	ch.error[0] = '\0';
	ch.status = 0;
	free(ch.detail);
	ch.detail = NULL;
	if (was_needs != 0)
		memset(ch.after, 0, sizeof(ch.after));

	error = ol_batch_new(&batch);
	if (error == 0) {
		error = ol_queue_db_put_change(batch, &ch);
		if (error == 0)
			error = ol_db_commit(queue->db, batch);
		ol_batch_free(batch);
	}

	if (error == 0) {
		queue->state_epoch++;
		if (was_full != 0)
			queue->full_until_mono = 0;
		/* Releases any apart pause on this op (U3b). */
		for (i = 0U; i < queue->apart_count; i++) {
			if (queue->apart_waits[i].op == ch.op) {
				queue->apart_waits[i] = queue->apart_waits[queue->apart_count - 1U];
				queue->apart_count--;
				break;
			}
		}
		for (i = 0U; i < queue->seq_mem_count; i++) {
			if (queue->seq_mem[i].seq == seq) {
				queue->seq_mem[i].waits_bad_count = 0U;
				queue->seq_mem[i].waits_next_mono = 0;
				queue->seq_mem[i].probe_start_mono = 0;
				queue->seq_mem[i].probe_next_mono = 0;
				break;
			}
		}
		ol_queue_note_db_commit_locked(queue);
	}

	ol_change_clear(&ch);
	ol_queue_unlock(queue);

	/* Reports any commit failure. */
	if (error != 0)
		return error;

	/* Succeeded: change is queued for fresh retry. */
	return 0;
}

/*
 * Discards seq (and any uncreated followers for the same new- object), marks
 * dependent after[] changes blocked with "needs", and removes unreferenced 'X'
 * items and payload files.
 */
int
ol_queue_discard(
	struct ol_queue *queue,
	uint64_t seq)
{
	char target_key[OL_DB_KEY_MAX + 1U];
	struct ol_change target_ch;
	int target_unreadable;
	int is_uncreated_create;
	int is_new;
	uint64_t *disc_seqs;
	char (*disc_uuids)[37];
	char **disc_payloads;
	size_t disc_count;
	size_t disc_cap;
	char *target_resolved;
	int target_resolved_still_used;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	struct ol_batch *batch;
	int64_t wall_now;
	size_t i;
	int error;

	/* Validates arguments. */
	if (queue == NULL || seq == 0U)
		return EINVAL;
	if (queue->has_ops == 0)
		return EROFS;

	ol_queue_lock(queue);

	/* U5/U5a: refuses discard while the change is in flight or save-pending. */
	if (ol_queue_is_in_flight_locked(queue, seq) != 0) {
		ol_queue_unlock(queue);
		return EBUSY;
	}

	queue_format_q_key(seq, target_key, sizeof(target_key));
	memset(&target_ch, 0, sizeof(target_ch));
	target_unreadable = 0;
	error = ol_queue_db_read_change(queue->db, target_key, &target_ch, &target_unreadable);
	if (error != 0) {
		ol_queue_unlock(queue);
		return error;
	}
	if (target_unreadable != 0) {
		target_ch.seq = seq;
		target_ch.object = strdup("");
	}

	/* Detects whether seq is an uncreated object's initial create change. */
	is_uncreated_create = 0;
	target_resolved = NULL;
	if (target_ch.object != NULL && target_ch.object[0] != '\0') {
		target_resolved = ol_queue_resolve_object(queue->db, target_ch.object);
		if (target_resolved == NULL) {
			ol_change_clear(&target_ch);
			ol_queue_unlock(queue);
			return ENOMEM;
		}
		is_new = ol_object_is_new(target_ch.object);
		if (is_new != 0 && strcmp(target_resolved, target_ch.object) == 0) {
			struct ol_change earliest_new;
			char qkey[OL_DB_KEY_MAX + 1U];
			int has_q;

			is_uncreated_create = 1;
			has_q = 0;
			for (;;) {
				int unreadable;

				error = ol_db_next(queue->db, "q/", has_q != 0 ? qkey : NULL, qkey, sizeof(qkey));
				if (error == ENOENT)
					break;
				if (error != 0) {
					free(target_resolved);
					ol_change_clear(&target_ch);
					ol_queue_unlock(queue);
					return error;
				}
				has_q = 1;
				memset(&earliest_new, 0, sizeof(earliest_new));
				unreadable = 0;
				error = ol_queue_db_read_change(queue->db, qkey, &earliest_new, &unreadable);
				if (error != 0) {
					free(target_resolved);
					ol_change_clear(&target_ch);
					ol_queue_unlock(queue);
					return error;
				}
				if (unreadable == 0 && earliest_new.object != NULL && strcmp(earliest_new.object, target_ch.object) == 0) {
					if (earliest_new.seq < seq)
						is_uncreated_create = 0;
					ol_change_clear(&earliest_new);
					break;
				}
				ol_change_clear(&earliest_new);
			}
		}
	}

	/* Collects the target change plus any followers of the same uncreated object. */
	disc_seqs = NULL;
	disc_uuids = NULL;
	disc_payloads = NULL;
	disc_count = 0U;
	disc_cap = 0U;

	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		int include;
		uint64_t key_seq;

		error = ol_db_next(queue->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error == ENOENT)
			break;
		if (error != 0) {
			free(disc_seqs);
			free(disc_uuids);
			queue_free_str_list(disc_payloads, disc_count);
			free(target_resolved);
			ol_change_clear(&target_ch);
			ol_queue_unlock(queue);
			return error;
		}
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		key_seq = 0U;
		(void)queue_parse_q_key(qkey, &key_seq);
		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(queue->db, qkey, &ch, &unreadable);
		if (error != 0) {
			free(disc_seqs);
			free(disc_uuids);
			queue_free_str_list(disc_payloads, disc_count);
			free(target_resolved);
			ol_change_clear(&target_ch);
			ol_queue_unlock(queue);
			return error;
		}

		include = 0;
		if (key_seq == seq) {
			include = 1;
		} else if (is_uncreated_create != 0 && unreadable == 0 && ch.object != NULL &&
		    strcmp(ch.object, target_ch.object) == 0 && key_seq > seq) {
			if (ol_queue_is_in_flight_locked(queue, key_seq) != 0) {
				ol_change_clear(&ch);
				free(disc_seqs);
				free(disc_uuids);
				queue_free_str_list(disc_payloads, disc_count);
				free(target_resolved);
				ol_change_clear(&target_ch);
				ol_queue_unlock(queue);
				return EBUSY;
			}
			include = 1;
		}

		if (include != 0) {
			if (disc_count == disc_cap) {
				size_t new_cap;
				uint64_t *nseqs;
				char (*nuuids)[37];
				char **npays;

				new_cap = (disc_cap == 0U) ? 4U : disc_cap * 2U;
				nseqs = realloc(disc_seqs, new_cap * sizeof(*nseqs));
				nuuids = realloc(disc_uuids, new_cap * sizeof(*nuuids));
				npays = realloc(disc_payloads, new_cap * sizeof(*npays));
				if (nseqs == NULL || nuuids == NULL || npays == NULL) {
					free(nseqs != NULL ? nseqs : disc_seqs);
					free(nuuids != NULL ? nuuids : disc_uuids);
					if (npays != NULL)
						disc_payloads = npays;
					queue_free_str_list(disc_payloads, disc_count);
					ol_change_clear(&ch);
					free(target_resolved);
					ol_change_clear(&target_ch);
					ol_queue_unlock(queue);
					return ENOMEM;
				}
				disc_seqs = nseqs;
				disc_uuids = nuuids;
				disc_payloads = npays;
				disc_cap = new_cap;
			}
			disc_seqs[disc_count] = key_seq;
			if (unreadable == 0) {
				memcpy(disc_uuids[disc_count], ch.uuid, 37U);
				disc_payloads[disc_count] = (ch.payload != NULL && ch.payload[0] != '\0') ? strdup(ch.payload) : NULL;
			} else {
				disc_uuids[disc_count][0] = '\0';
				disc_payloads[disc_count] = NULL;
			}
			disc_count++;
		}
		ol_change_clear(&ch);
	}

	/* Builds one atomic batch deleting discarded q/ and k/send/, blocking dependents, and cleaning X. */
	error = ol_batch_new(&batch);
	if (error != 0) {
		free(disc_seqs);
		free(disc_uuids);
		queue_free_str_list(disc_payloads, disc_count);
		free(target_resolved);
		ol_change_clear(&target_ch);
		ol_queue_unlock(queue);
		return error;
	}

	wall_now = ol_queue_wall_now();
	for (i = 0U; i < disc_count; i++) {
		char qk[OL_DB_KEY_MAX + 1U];
		char kk[OL_DB_KEY_MAX + 1U];

		queue_format_q_key(disc_seqs[i], qk, sizeof(qk));
		error = ol_batch_delete(batch, qk);
		if (error == 0 && disc_uuids[i][0] != '\0') {
			(void)snprintf(kk, sizeof(kk), "k/send/%s", disc_uuids[i]);
			error = ol_batch_delete(batch, kk);
			if (error == 0)
				error = ol_queue_db_put_u_record(batch, disc_uuids[i], "discarded", NULL, wall_now);
		}
		if (error != 0) {
			ol_batch_free(batch);
			free(disc_seqs);
			free(disc_uuids);
			queue_free_str_list(disc_payloads, disc_count);
			free(target_resolved);
			ol_change_clear(&target_ch);
			ol_queue_unlock(queue);
			return error;
		}
	}

	/* Marks remaining changes with after[] pointing to any discarded uuid as blocked("needs"), and checks remaining refs to target_resolved. */
	target_resolved_still_used = 0;
	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		uint64_t key_seq;
		int skip;
		int needs_block;
		size_t a;
		size_t d;

		error = ol_db_next(queue->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		key_seq = 0U;
		(void)queue_parse_q_key(qkey, &key_seq);
		skip = 0;
		for (d = 0U; d < disc_count; d++) {
			if (disc_seqs[d] == key_seq) {
				skip = 1;
				break;
			}
		}
		if (skip != 0)
			continue;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(queue->db, qkey, &ch, &unreadable);
		if (error != 0)
			break;
		if (unreadable != 0) {
			ol_change_clear(&ch);
			continue;
		}

		if (target_resolved != NULL && ch.object != NULL && ch.object[0] != '\0') {
			char *r;

			r = ol_queue_resolve_object(queue->db, ch.object);
			if (r != NULL) {
				if (strcmp(r, target_resolved) == 0)
					target_resolved_still_used = 1;
				free(r);
			}
		}

		needs_block = 0;
		for (a = 0U; a < 4U; a++) {
			if (ch.after[a][0] == '\0')
				continue;
			for (d = 0U; d < disc_count; d++) {
				if (disc_uuids[d][0] != '\0' && strcmp(ch.after[a], disc_uuids[d]) == 0) {
					needs_block = 1;
					break;
				}
			}
			if (needs_block != 0)
				break;
		}

		if (needs_block != 0) {
			ch.state = OL_CHANGE_BLOCKED;
			ch.twice = 0;
			ch.next_time = 0;
			(void)snprintf(ch.error, sizeof(ch.error), "needs");
			error = ol_queue_db_put_change(batch, &ch);
		}
		ol_change_clear(&ch);
		if (error != 0)
			break;
	}

	/* Deletes an 'X' item placeholder if this was the last change touching it. */
	if (error == 0 && target_resolved != NULL && target_resolved_still_used == 0) {
		void *ival;
		size_t ilen;
		int igone;

		ival = NULL;
		ilen = 0U;
		igone = 0;
		if (ol_item_get(queue->db, target_resolved, &ival, &ilen, &igone) == 0) {
			if (igone != 0)
				error = ol_batch_delete(batch, target_resolved);
			free(ival);
		}
	}

	if (error == 0) {
		OL_STOP("discard_before_commit");
		error = ol_db_commit(queue->db, batch);
		OL_STOP("discard_after_commit");
	}
	ol_batch_free(batch);

	if (error == 0) {
		queue->state_epoch++;
		ol_queue_note_db_commit_locked(queue);
		for (i = 0U; i < disc_count; i++) {
			if (disc_payloads[i] != NULL)
				ol_queue_unlink_unused_payload(queue->db, queue->dir, disc_payloads[i]);
		}
	}

	free(disc_seqs);
	free(disc_uuids);
	queue_free_str_list(disc_payloads, disc_count);
	free(target_resolved);
	ol_change_clear(&target_ch);
	ol_queue_unlock(queue);

	if (error != 0)
		return error;

	/* Succeeded: change discarded atomically. */
	return 0;
}

/*
 * Transitions every waiting, sending or save-pending change to blocked with
 * error word (preserving already-blocked words, clearing twice, and setting
 * unsure = 1 on save-pending items).
 */
int
ol_queue_hold(
	struct ol_queue *queue,
	const char *word)
{
	const struct ol_word *w;
	char eff_word[17];
	struct ol_batch *batch;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	size_t i;
	int error;

	/* Validates arguments and normalizes the vocabulary word. */
	if (queue == NULL || word == NULL || word[0] == '\0')
		return EINVAL;
	if (queue->has_ops == 0)
		return EROFS;

	w = ol_word_find(word);
	(void)snprintf(eff_word, sizeof(eff_word), "%s", w->word);

	ol_queue_lock(queue);

	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_queue_unlock(queue);
		return error;
	}

	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		int is_sp;
		uint64_t key_seq;

		error = ol_db_next(queue->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		key_seq = 0U;
		(void)queue_parse_q_key(qkey, &key_seq);
		is_sp = ol_queue_is_save_pending_locked(queue, key_seq);

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(queue->db, qkey, &ch, &unreadable);
		if (error != 0)
			break;
		if (unreadable != 0) {
			ol_change_clear(&ch);
			continue;
		}

		if (ch.state != OL_CHANGE_BLOCKED || ch.twice != 0) {
			if (ch.state != OL_CHANGE_BLOCKED) {
				ch.state = OL_CHANGE_BLOCKED;
				(void)snprintf(ch.error, sizeof(ch.error), "%s", eff_word);
				ch.next_time = 0;
			}
			ch.twice = 0;
			if (is_sp != 0)
				ch.unsure = 1;
			error = ol_queue_db_put_change(batch, &ch);
		}
		ol_change_clear(&ch);
		if (error != 0)
			break;
	}

	if (error == 0)
		error = ol_db_commit(queue->db, batch);
	ol_batch_free(batch);

	if (error == 0) {
		queue->state_epoch++;
		for (i = 0U; i < queue->save_pending_count; i++) {
			size_t j;
			uint64_t sp_seq;

			sp_seq = queue->save_pending[i].seq;
			for (j = 0U; j < queue->in_flight_count; j++) {
				if (queue->in_flight[j].seq == sp_seq) {
					free(queue->in_flight[j].resolved_object);
					queue->in_flight[j] = queue->in_flight[queue->in_flight_count - 1U];
					queue->in_flight_count--;
					break;
				}
			}
			free(queue->save_pending[i].resolved_object);
			ol_change_clear(queue->save_pending[i].change);
			free(queue->save_pending[i].change);
			if (queue->save_pending[i].settle != NULL) {
				free(queue->save_pending[i].settle->key);
				free(queue->save_pending[i].settle->value);
				free(queue->save_pending[i].settle);
			}
			free(queue->save_pending[i].old_payload_unlink);
		}
		queue->save_pending_count = 0U;
		if (queue->in_flight_count == 0U) {
			for (i = 0U; i < queue->page_touched_count; i++)
				free(queue->page_touched[i].key);
			queue->page_touched_count = 0U;
		}
		ol_queue_note_db_commit_locked(queue);
	}

	ol_queue_unlock(queue);

	if (error != 0)
		return error;

	/* Succeeded: all non-blocked changes are held. */
	return 0;
}

/*
 * Reports whether key was settled after database serial, or if the 4,096-entry
 * ring overflowed past serial.
 */
int
ol_queue_settled_after(
	struct ol_queue *queue,
	const char *key,
	uint64_t serial)
{
	size_t i;

	if (queue == NULL || key == NULL)
		return 0;

	/* Checks the bounded ring buffer under the queue lock when needed. */
	if (serial < queue->settled_overflow_serial)
		return 1;

	for (i = 0U; i < queue->settled_count; i++) {
		if (queue->settled_ring[i].serial > serial &&
		    queue->settled_ring[i].key != NULL &&
		    strcmp(queue->settled_ring[i].key, key) == 0) {
			return 1;
		}
	}

	return 0;
}

/*
 * Counts waiting changes and blocked changes (including AUTO-retry items still
 * carrying an automatic error word while retrying).
 */
void
ol_queue_counts(
	struct ol_queue *queue,
	size_t *waiting,
	size_t *blocked)
{
	size_t w_cnt;
	size_t b_cnt;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	int error;

	w_cnt = 0U;
	b_cnt = 0U;
	if (queue == NULL) {
		if (waiting != NULL)
			*waiting = 0U;
		if (blocked != NULL)
			*blocked = 0U;
		return;
	}

	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		const struct ol_word *w;

		error = ol_db_next(queue->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		if (ol_queue_db_read_change(queue->db, qkey, &ch, &unreadable) != 0)
			continue;
		if (unreadable != 0) {
			b_cnt++;
			ol_change_clear(&ch);
			continue;
		}

		if (ch.state == OL_CHANGE_BLOCKED) {
			b_cnt++;
		} else if (ch.error[0] != '\0') {
			w = ol_word_find(ch.error);
			if ((w->flags & OL_WORD_AUTO) != 0U)
				b_cnt++;
			else
				w_cnt++;
		} else {
			w_cnt++;
		}
		ol_change_clear(&ch);
	}

	if (waiting != NULL)
		*waiting = w_cnt;
	if (blocked != NULL)
		*blocked = b_cnt;
}

/*
 * Tells whether a change with this uuid was added before, so that adding it
 * again does nothing.  A table that cannot be read tells 0.
 */
int
ol_queue_knows(
	struct ol_queue *queue,
	const char *uuid)
{
	char state[64];
	char to[37];
	int64_t when;
	int found;
	int error;

	if (queue == NULL || uuid == NULL)
		return 0;

	/* The record under u/ stays after the change itself has gone. */
	found = 0;
	error = queue_read_u_record(queue->db, uuid, state, sizeof(state), to, &when, &found);
	if (error != 0)
		return 0;

	/* Succeeded: found tells whether the record is there. */
	return found;
}

/*
 * Tells what became of a change from its record, kept 30 days after it ended:
 * OL_RECORD_NONE when there is none, else what the record says.  db may be a
 * reader's, as its last refresh saw the table.
 */
int
ol_queue_record(
	struct ol_db *db,
	const char *uuid,
	unsigned *record)
{
	static const char *const states[] = { "queued", "done", "discarded", "joined" };
	static const unsigned records[] = { OL_RECORD_QUEUED, OL_RECORD_DONE, OL_RECORD_DISCARDED, OL_RECORD_JOINED };
	char state[16];
	unsigned at;
	int found;
	int differs;
	int error;

	if (db == NULL || uuid == NULL || record == NULL)
		return EINVAL;
	*record = OL_RECORD_NONE;

	found = 0;
	error = queue_read_u_record(db, uuid, state, sizeof(state), NULL, NULL, &found);
	if (error != 0)
		return error;
	if (found == 0)
		return 0;
	for (at = 0U; at < 4U; at++) {
		differs = strcmp(state, states[at]);
		if (differs == 0)
			*record = records[at];
	}

	/* Succeeded: the record is told. */
	return 0;
}

/*
 * Returns the highest sequence number ever assigned (persisted in n/last).
 */
uint64_t
ol_queue_last(
	struct ol_queue *queue)
{
	uint64_t val;
	int found;

	if (queue == NULL)
		return 0U;

	val = 0U;
	found = 0;
	if (queue_read_n_last(queue->db, &val, &found) != 0 || found == 0)
		return 0U;

	return val;
}

/*
 * Takes incoming/ first and reports whether any change (or untakeable spool)
 * exists beyond sequence number through.
 */
int
ol_queue_beyond(
	struct ol_queue *queue,
	uint64_t through,
	int *beyond)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	int found_beyond;
	int error;

	/* Validates arguments and sets conservative default on error. */
	if (beyond == NULL)
		return EINVAL;
	*beyond = 1;
	if (queue == NULL)
		return EINVAL;
	if (queue->has_ops == 0)
		return EROFS;

	/* Imports incoming/ first; any remaining untakeable file keeps beyond == 1. */
	error = ol_queue_take(queue, NULL);
	if (error != 0)
		return error;

	ol_queue_lock(queue);

	found_beyond = 0;
	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		uint64_t key_seq;
		struct ol_change ch;
		int unreadable;
		uint64_t eff;

		error = ol_db_next(queue->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		key_seq = 0U;
		(void)queue_parse_q_key(qkey, &key_seq);
		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(queue->db, qkey, &ch, &unreadable);
		if (error != 0)
			break;

		if (unreadable != 0) {
			eff = key_seq;
		} else {
			eff = (ch.touched > ch.seq) ? ch.touched : ch.seq;
			if (key_seq > eff)
				eff = key_seq;
		}
		ol_change_clear(&ch);

		if (eff > through) {
			found_beyond = 1;
			break;
		}
	}

	ol_queue_unlock(queue);

	if (error != 0)
		return error;

	*beyond = found_beyond;

	/* Succeeded: *beyond reflects whether any change is newer than through. */
	return 0;
}

/* Acquires the queue mutex. */
void
ol_queue_lock(
	struct ol_queue *queue)
{
	(void)pthread_mutex_lock(&queue->lock);
}

/* Releases the queue mutex. */
void
ol_queue_unlock(
	struct ol_queue *queue)
{
	(void)pthread_mutex_unlock(&queue->lock);
}

/* Reports whether any change is currently in flight (caller holds queue->lock). */
int
ol_queue_has_in_flight_locked(
	struct ol_queue *queue)
{
	if (queue->in_flight_count > 0U)
		return 1;
	return 0;
}

/* Reserves capacity in page_touched before committing a sync page (caller holds queue->lock). */
int
ol_queue_reserve_page_keys_locked(
	struct ol_queue *queue,
	size_t count)
{
	size_t need;
	size_t new_cap;
	struct ol_page_touch_entry *grown;

	if (count == 0U)
		return 0;
	if (count > SIZE_MAX - queue->page_touched_count)
		return ENOMEM;
	need = queue->page_touched_count + count;
	if (need <= queue->page_touched_cap)
		return 0;

	new_cap = (queue->page_touched_cap == 0U) ? 64U : queue->page_touched_cap;
	while (new_cap < need) {
		if (new_cap > SIZE_MAX / 2U) {
			new_cap = need;
			break;
		}
		new_cap *= 2U;
	}
	grown = realloc(queue->page_touched, new_cap * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	queue->page_touched = grown;
	queue->page_touched_cap = new_cap;
	return 0;
}

/* Records committed page item keys and serial into page_touched (caller holds queue->lock). */
void
ol_queue_commit_page_keys_locked(
	struct ol_queue *queue,
	const char *const *keys,
	size_t count,
	uint64_t serial)
{
	size_t i;

	for (i = 0U; i < count; i++) {
		char *copy;

		if (keys[i] == NULL)
			continue;
		copy = strdup(keys[i]);
		if (copy == NULL)
			continue;
		if (queue->page_touched_count < queue->page_touched_cap) {
			queue->page_touched[queue->page_touched_count].key = copy;
			queue->page_touched[queue->page_touched_count].serial = serial;
			queue->page_touched_count++;
		} else {
			free(copy);
		}
	}
}

/* Checks whether a sync page touched key after serial_before (caller holds queue->lock). */
int
ol_queue_was_page_touched_after_locked(
	struct ol_queue *queue,
	const char *key,
	uint64_t serial_before)
{
	size_t i;

	if (key == NULL)
		return 0;
	for (i = 0U; i < queue->page_touched_count; i++) {
		if (queue->page_touched[i].serial > serial_before &&
		    queue->page_touched[i].key != NULL &&
		    strcmp(queue->page_touched[i].key, key) == 0) {
			return 1;
		}
	}
	return 0;
}

/* Marks that a database commit succeeded so save-pending results may retry. */
void
ol_queue_note_db_commit_locked(
	struct ol_queue *queue)
{
	if (queue->save_pending_count > 0U)
		queue->save_pending_dirty = 1;
}

/* Records a settled key and commit serial into the 4,096-entry ring buffer. */
void
ol_queue_record_settled_locked(
	struct ol_queue *queue,
	const char *key,
	uint64_t serial)
{
	char *copy;
	size_t idx;

	if (key == NULL || key[0] == '\0')
		return;
	copy = strdup(key);
	if (copy == NULL) {
		if (serial > queue->settled_overflow_serial)
			queue->settled_overflow_serial = serial;
		return;
	}

	if (queue->settled_count < OL_SETTLED_RING_MAX) {
		idx = (queue->settled_head + queue->settled_count) % OL_SETTLED_RING_MAX;
		queue->settled_ring[idx].key = copy;
		queue->settled_ring[idx].serial = serial;
		queue->settled_count++;
	} else {
		idx = queue->settled_head;
		if (queue->settled_ring[idx].serial > queue->settled_overflow_serial)
			queue->settled_overflow_serial = queue->settled_ring[idx].serial;
		free(queue->settled_ring[idx].key);
		queue->settled_ring[idx].key = copy;
		queue->settled_ring[idx].serial = serial;
		queue->settled_head = (queue->settled_head + 1U) % OL_SETTLED_RING_MAX;
	}
}

/* Reports whether seq is currently in flight (caller holds queue->lock). */
int
ol_queue_is_in_flight_locked(
	const struct ol_queue *queue,
	uint64_t seq)
{
	size_t i;

	for (i = 0U; i < queue->in_flight_count; i++) {
		if (queue->in_flight[i].seq == seq)
			return 1;
	}
	return 0;
}

/* Reports whether seq is currently waiting to save in memory (caller holds queue->lock). */
int
ol_queue_is_save_pending_locked(
	const struct ol_queue *queue,
	uint64_t seq)
{
	size_t i;

	for (i = 0U; i < queue->save_pending_count; i++) {
		if (queue->save_pending[i].seq == seq)
			return 1;
	}
	return 0;
}

/*
 * Tells whether an object's name is one made up before the service made the
 * object: "new-..." of Mail and Files, or Calendar's "i/<stream>/new-<uuid>".
 * A name of the second form must end with a whole UUID, so that a name the
 * service gave (such as "new-party.ics") is not taken for a temporary one.
 */
int
ol_object_is_new(
	const char *object)
{
	const char *slash;
	const char *rest;
	size_t length;
	int different;
	int valid;

	if (object == NULL)
		return 0;

	/* The short form: anything that starts with "new-". */
	different = strncmp(object, "new-", 4U);
	if (different == 0)
		return 1;

	/* The form under a stream starts with "i/", 16 characters and '/'. */
	length = strlen(object);
	if (length != QUEUE_STREAM_NEW_LENGTH)
		return 0;
	different = strncmp(object, "i/", 2U);
	if (different != 0)
		return 0;
	slash = strchr(object + 2, '/');
	if (slash != object + 2U + QUEUE_STREAM_LENGTH)
		return 0;

	/* Then "new-" and a UUID in lower case, and nothing after it. */
	rest = slash + 1;
	different = strncmp(rest, "new-", 4U);
	if (different != 0)
		return 0;
	valid = queue_is_lower_uuid(rest + 4);

	/* Succeeded: valid tells whether it is a temporary name. */
	return valid;
}

/* Resolves temporary names via a/<name>, or duplicates object. */
char *
ol_queue_resolve_object(
	struct ol_db *db,
	const char *object)
{
	char akey[OL_DB_KEY_MAX + 1U];
	void *val;
	size_t len;
	int is_new;

	if (object == NULL)
		return strdup("");
	is_new = ol_object_is_new(object);
	if (is_new != 0 && strlen(object) + 3U <= OL_DB_KEY_MAX) {
		(void)snprintf(akey, sizeof(akey), "a/%s", object);
		val = NULL;
		len = 0U;
		if (ol_db_get(db, akey, &val, &len) == 0) {
			if (len > 0U && ((char *)val)[0] != '\0')
				return (char *)val;
			free(val);
		}
	}
	return strdup(object);
}

/* Reads and parses one q/<seq> entry; marks unreadable_out on corrupt records. */
int
ol_queue_db_read_change(
	struct ol_db *db,
	const char *key,
	struct ol_change *change,
	int *unreadable_out)
{
	void *raw;
	size_t raw_len;
	int error;

	if (unreadable_out != NULL)
		*unreadable_out = 0;
	memset(change, 0, sizeof(*change));

	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, key, &raw, &raw_len);
	if (error != 0)
		return error;

	error = queue_parse_change_json(raw, raw_len, change, 0, unreadable_out);
	free(raw);
	return error;
}

/* Serializes change and adds it under q/<seq> into batch. */
int
ol_queue_db_put_change(
	struct ol_batch *batch,
	const struct ol_change *change)
{
	char qkey[OL_DB_KEY_MAX + 1U];
	char *text;
	size_t len;
	int error;

	text = NULL;
	len = 0U;
	error = queue_serialize_change(change, &text, &len);
	if (error != 0)
		return error;
	if (len > OL_QUEUE_JSON_MAX) {
		free(text);
		return EMSGSIZE;
	}

	queue_format_q_key(change->seq, qkey, sizeof(qkey));
	error = ol_batch_put(batch, qkey, text, len);
	free(text);
	return error;
}

/* Serializes and writes a u/<uuid> outcome record into batch. */
int
ol_queue_db_put_u_record(
	struct ol_batch *batch,
	const char *uuid,
	const char *state_str,
	const char *to_uuid,
	int64_t wall_now)
{
	char ukey[OL_DB_KEY_MAX + 1U];
	struct mj_value *root;
	char *text;
	size_t len;
	int error;

	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "state", state_str);
	if (error == 0 && to_uuid != NULL && to_uuid[0] != '\0')
		error = ol_json_set_text(root, "to", to_uuid);
	if (error == 0)
		error = ol_json_set_integer(root, "time", wall_now);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	text = NULL;
	len = 0U;
	error = ol_json_write(root, &text, &len);
	mj_free(root);
	if (error != 0)
		return error;

	(void)snprintf(ukey, sizeof(ukey), "u/%s", uuid);
	error = ol_batch_put(batch, ukey, text, len);
	free(text);
	return error;
}

/* Builds a sanitized ol_detail JSON string from an outcome. */
int
ol_queue_build_detail_json(
	const struct ol_outcome *outcome,
	unsigned attempts,
	int64_t wall_now,
	char **json_out)
{
	struct ol_detail det;

	*json_out = NULL;
	if (outcome == NULL)
		return 0;
	if (outcome->status == 0 && outcome->word[0] == '\0' &&
	    outcome->text[0] == '\0' && outcome->request[0] == '\0') {
		return 0;
	}

	memset(&det, 0, sizeof(det));
	det.time = wall_now;
	det.status = outcome->status;
	ol_detail_code(outcome->word, det.code, sizeof(det.code));
	ol_detail_clean(outcome->text, NULL, 0U, det.text, sizeof(det.text));
	ol_detail_code(outcome->request, det.request, sizeof(det.request));
	det.attempts = attempts;

	return ol_detail_store(&det, json_out);
}

/* Unlinks payload/<payload_name> if no remaining q/ entry points to it. */
void
ol_queue_unlink_unused_payload(
	struct ol_db *db,
	const char *dir,
	const char *payload_name)
{
	char inc_dir[PATH_MAX];
	char pay_path[PATH_MAX];

	if (db == NULL || dir == NULL || payload_name == NULL || payload_name[0] == '\0')
		return;
	if (queue_join_path(inc_dir, sizeof(inc_dir), dir, "incoming", NULL) != 0)
		return;
	if (queue_is_payload_referenced(db, inc_dir, payload_name) != 0)
		return;
	if (queue_join_path(pay_path, sizeof(pay_path), dir, "payload", NULL) != 0)
		return;
	if (queue_join_path(pay_path, sizeof(pay_path), pay_path, payload_name, NULL) != 0)
		return;
	(void)unlink(pay_path);
}

/* Checks whether a blocked change may be joined by a later change on the same object. */
int
ol_queue_can_join_blocked_locked(
	struct ol_queue *queue,
	const struct ol_change *earlier)
{
	unsigned raw_how;
	unsigned mode;
	int has_joins;

	if (earlier == NULL || earlier->object == NULL || earlier->object[0] == '\0')
		return 0;
	if (earlier->after[0][0] != '\0')
		return 0;
	if (strcmp(earlier->error, "needs") == 0 ||
	    strcmp(earlier->error, "returned") == 0 ||
	    strcmp(earlier->error, "unknown") == 0) {
		return 0;
	}

	raw_how = queue->ops.how(queue->context, earlier);
	mode = raw_how & 3U;
	has_joins = (mode == OL_HOW_REPEAT && (raw_how & OL_HOW_JOINS) != 0U) ? 1 : 0;

	if (earlier->unsure == 0) {
		if (strcmp(earlier->error, "conflict") == 0 && has_joins == 0)
			return 0;
		return 1;
	}

	if (has_joins != 0)
		return 1;

	return 0;
}

/* Deep-duplicates a struct ol_change for join trial or save-pending storage. */
struct ol_change *
ol_queue_dup_change(
	const struct ol_change *src)
{
	struct ol_change *dst;

	dst = calloc(1U, sizeof(*dst));
	if (dst == NULL)
		return NULL;

	*dst = *src;
	dst->object = NULL;
	dst->patch = NULL;
	dst->base = NULL;
	dst->payload = NULL;
	dst->detail = NULL;

	if (src->object != NULL) {
		dst->object = strdup(src->object);
		if (dst->object == NULL)
			goto fail;
	}
	if (src->patch != NULL) {
		dst->patch = queue_clone_mj(src->patch);
		if (dst->patch == NULL)
			goto fail;
	}
	if (src->base != NULL) {
		dst->base = strdup(src->base);
		if (dst->base == NULL)
			goto fail;
	}
	if (src->payload != NULL) {
		dst->payload = strdup(src->payload);
		if (dst->payload == NULL)
			goto fail;
	}
	if (src->detail != NULL) {
		dst->detail = strdup(src->detail);
		if (dst->detail == NULL)
			goto fail;
	}
	return dst;

fail:
	ol_change_clear(dst);
	free(dst);
	return NULL;
}

/* Returns wall-clock seconds since the Unix epoch. */
int64_t
ol_queue_wall_now(
	void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
		return (int64_t)time(NULL);
	return (int64_t)ts.tv_sec;
}

/* Returns monotonic clock milliseconds without calling tls.c. */
int64_t
ol_queue_mono_now(
	void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

/* Commits a join of later into earlier (used by queue_add and U11). */
int
ol_queue_commit_join_changes(
	struct ol_queue *queue,
	struct ol_change *earlier,
	const struct ol_change *later,
	uint64_t new_seq,
	int is_u8_or_u11,
	int64_t wall_now,
	int delete_later_q,
	const char *later_u_uuid)
{
	struct ol_change *trial;
	unsigned orig_how;
	unsigned orig_mode;
	int orig_joins;
	int joined;
	struct ol_batch *batch;
	char *old_payload;
	char *later_payload;
	int error;

	if (queue->ops.join == NULL)
		return 1;
	if (earlier->after[0][0] != '\0' || later->after[0][0] != '\0')
		return 1;

	trial = ol_queue_dup_change(earlier);
	if (trial == NULL)
		return ENOMEM;

	orig_how = queue->ops.how(queue->context, earlier);
	orig_mode = orig_how & 3U;
	orig_joins = (orig_mode == OL_HOW_REPEAT && (orig_how & OL_HOW_JOINS) != 0U) ? 1 : 0;

	joined = queue->ops.join(queue->context, trial, later);
	if (joined == 0) {
		ol_change_clear(trial);
		free(trial);
		return 1;
	}

	/* Keeps OL_HOW_JOINS invariant when joining an unsure blocked change. */
	if (earlier->unsure != 0 && orig_joins != 0) {
		unsigned post_how;

		post_how = queue->ops.how(queue->context, trial);
		if ((post_how & 3U) != OL_HOW_REPEAT || (post_how & OL_HOW_JOINS) == 0U) {
			ol_change_clear(trial);
			free(trial);
			return 1;
		}
	}

	/* Verifies joined patch and JSON stay within size ceilings; otherwise do not join. */
	if (queue_check_patch_size(trial->patch) != 0) {
		ol_change_clear(trial);
		free(trial);
		return 1;
	}

	/* Preserves immutable identity fields from earlier. */
	trial->seq = earlier->seq;
	memcpy(trial->uuid, earlier->uuid, 37U);
	free(trial->object);
	trial->object = strdup(earlier->object);
	memcpy(trial->after, earlier->after, sizeof(trial->after));
	trial->unsure = earlier->unsure;
	trial->first_sent = earlier->first_sent;
	trial->tried = earlier->tried;
	trial->added = earlier->added;

	if (is_u8_or_u11 != 0) {
		trial->state = OL_CHANGE_WAITING;
		trial->restart = 1;
		trial->twice = 0;
		trial->attempts = 0U;
		trial->next_time = 0;
		trial->error[0] = '\0';
		trial->status = 0;
		free(trial->detail);
		trial->detail = NULL;
	}

	if (delete_later_q != 0) {
		uint64_t t_max;

		t_max = (earlier->touched > earlier->seq) ? earlier->touched : earlier->seq;
		if (later->touched > t_max)
			t_max = later->touched;
		if (later->seq > t_max)
			t_max = later->seq;
		trial->touched = t_max;
	} else {
		trial->touched = new_seq;
	}

	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_change_clear(trial);
		free(trial);
		return error;
	}

	error = ol_queue_db_put_change(batch, trial);
	if (error == EMSGSIZE) {
		ol_batch_free(batch);
		ol_change_clear(trial);
		free(trial);
		return 1;
	}
	if (error == 0 && delete_later_q != 0) {
		char lq[OL_DB_KEY_MAX + 1U];

		queue_format_q_key(later->seq, lq, sizeof(lq));
		error = ol_batch_delete(batch, lq);
	}
	if (error == 0 && later_u_uuid != NULL && later_u_uuid[0] != '\0')
		error = ol_queue_db_put_u_record(batch, later_u_uuid, "joined", earlier->uuid, wall_now);
	if (error == 0 && delete_later_q == 0)
		error = queue_put_n_last(batch, new_seq);

	if (error == 0) {
		OL_STOP("join_before_commit");
		error = ol_db_commit(queue->db, batch);
		OL_STOP("join_after_commit");
	}
	ol_batch_free(batch);

	if (error != 0) {
		ol_change_clear(trial);
		free(trial);
		return error;
	}

	old_payload = (earlier->payload != NULL && earlier->payload[0] != '\0') ? strdup(earlier->payload) : NULL;
	later_payload = (later->payload != NULL && later->payload[0] != '\0') ? strdup(later->payload) : NULL;
	if (old_payload != NULL && (trial->payload == NULL || strcmp(old_payload, trial->payload) != 0))
		ol_queue_unlink_unused_payload(queue->db, queue->dir, old_payload);
	if (later_payload != NULL && (trial->payload == NULL || strcmp(later_payload, trial->payload) != 0))
		ol_queue_unlink_unused_payload(queue->db, queue->dir, later_payload);
	free(old_payload);
	free(later_payload);

	queue->state_epoch++;
	ol_queue_note_db_commit_locked(queue);
	ol_change_clear(trial);
	free(trial);
	return 0;
}

/* Internal add implementation (caller holds queue->lock). */
static int
queue_add_internal_locked(
	struct ol_queue *queue,
	const struct ol_change *change,
	int check_payload_file,
	uint64_t *seq_out)
{
	char chosen_uuid[37];
	char u_state[32];
	char u_to[37];
	int64_t u_time;
	int u_found;
	struct ol_change prepared;
	char *resolved_obj;
	struct ol_change last_ch;
	int found_last;
	uint64_t current_last;
	int has_n_last;
	uint64_t new_seq;
	int64_t wall_now;
	struct ol_batch *batch;
	int error;

	if (seq_out != NULL)
		*seq_out = 0U;

	if (change->object == NULL)
		return EINVAL;

	if (change->uuid[0] != '\0') {
		if (queue_is_valid_uuid(change->uuid) == 0)
			return EINVAL;
		memcpy(chosen_uuid, change->uuid, 37U);
	} else {
		error = queue_gen_uuid(chosen_uuid);
		if (error != 0)
			return error;
	}

	/* Deduplicates against u/ before checking payload/size or adding. */
	u_found = 0;
	error = queue_read_u_record(queue->db, chosen_uuid, u_state, sizeof(u_state), u_to, &u_time, &u_found);
	if (error != 0)
		return error;
	if (u_found != 0) {
		uint64_t existing_seq;

		existing_seq = 0U;
		error = queue_resolve_u_seq(queue->db, chosen_uuid, &existing_seq);
		if (error != 0)
			return error;
		if (seq_out != NULL)
			*seq_out = existing_seq;
		ol_queue_unlink_unused_payload(queue->db, queue->dir, chosen_uuid);
		return 0;
	}

	/* Validates payload file existence and size when added from inside daemon. */
	if (check_payload_file != 0 && change->payload != NULL && change->payload[0] != '\0') {
		char pay_path[PATH_MAX];
		struct stat st;

		if (queue_join_path(pay_path, sizeof(pay_path), queue->dir, "payload", NULL) != 0 ||
		    queue_join_path(pay_path, sizeof(pay_path), pay_path, change->payload, NULL) != 0)
			return ENAMETOOLONG;
		if (stat(pay_path, &st) != 0)
			return errno;
		if ((uint64_t)st.st_size != change->payload_size)
			return EINVAL;
	}

	error = queue_check_patch_size(change->patch);
	if (error != 0)
		return error;

	wall_now = ol_queue_wall_now();
	memset(&prepared, 0, sizeof(prepared));
	queue_copy_change_fields(&prepared, change);
	memcpy(prepared.uuid, chosen_uuid, 37U);
	if (prepared.added == 0)
		prepared.added = wall_now;

	current_last = 0U;
	has_n_last = 0;
	error = queue_read_n_last(queue->db, &current_last, &has_n_last);
	if (error != 0)
		return error;
	new_seq = current_last + 1ULL;

	/* Attempts join against the latest change on the same object when eligible. */
	if (prepared.object[0] != '\0' && prepared.after[0][0] == '\0' && queue->ops.join != NULL) {
		resolved_obj = ol_queue_resolve_object(queue->db, prepared.object);
		if (resolved_obj == NULL)
			return ENOMEM;
		memset(&last_ch, 0, sizeof(last_ch));
		found_last = 0;
		error = queue_find_last_for_object(queue->db, resolved_obj, &last_ch, &found_last);
		free(resolved_obj);
		if (error != 0)
			return error;

		if (found_last != 0 && ol_queue_is_in_flight_locked(queue, last_ch.seq) == 0 && last_ch.after[0][0] == '\0') {
			int try_join;
			int is_u8;

			try_join = 0;
			is_u8 = 0;
			if (last_ch.state == OL_CHANGE_WAITING && last_ch.tried == 0) {
				try_join = 1;
			} else if (last_ch.state == OL_CHANGE_BLOCKED && ol_queue_can_join_blocked_locked(queue, &last_ch) != 0) {
				try_join = 1;
				is_u8 = 1;
			}

			if (try_join != 0) {
				int jrc;

				jrc = ol_queue_commit_join_changes(queue, &last_ch, &prepared, new_seq, is_u8, wall_now, 0, chosen_uuid);
				if (jrc == 0) {
					if (seq_out != NULL)
						*seq_out = last_ch.seq;
					ol_change_clear(&last_ch);
					return 0;
				}
				if (jrc < 0 || jrc > 1) {
					ol_change_clear(&last_ch);
					return jrc;
				}
			}
		}
		ol_change_clear(&last_ch);
	}

	/* Enforces the 100,000-entry queue ceiling before appending a new slot. */
	if (ol_db_count(queue->db, "q/") >= OL_QUEUE_MAX)
		return ENOSPC;

	prepared.seq = new_seq;
	prepared.touched = new_seq;
	if (prepared.object[0] == '\0')
		prepared.state = OL_CHANGE_BLOCKED;
	else
		prepared.state = OL_CHANGE_WAITING;

	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_queue_db_put_change(batch, &prepared);
	if (error == 0)
		error = ol_queue_db_put_u_record(batch, chosen_uuid, "queued", NULL, wall_now);
	if (error == 0)
		error = queue_put_n_last(batch, new_seq);
	if (error == 0) {
		OL_STOP("add_before_commit");
		error = ol_db_commit(queue->db, batch);
		OL_STOP("add_after_commit");
	}
	ol_batch_free(batch);
	if (error != 0)
		return error;

	queue->state_epoch++;
	ol_queue_note_db_commit_locked(queue);
	if (seq_out != NULL)
		*seq_out = new_seq;
	return 0;
}

static int
queue_is_hex(
	char ch)
{
	if (ch >= '0' && ch <= '9')
		return 1;
	if (ch >= 'a' && ch <= 'f')
		return 1;
	if (ch >= 'A' && ch <= 'F')
		return 1;
	return 0;
}

static int
queue_is_valid_uuid(
	const char *uuid)
{
	size_t i;

	if (uuid == NULL || strlen(uuid) != 36U)
		return 0;
	for (i = 0U; i < 36U; i++) {
		if (i == 8U || i == 13U || i == 18U || i == 23U) {
			if (uuid[i] != '-')
				return 0;
		} else if (queue_is_hex(uuid[i]) == 0) {
			return 0;
		}
	}
	return 1;
}

/* Tells whether text is a UUID written with lower-case hex digits. */
static int
queue_is_lower_uuid(
	const char *text)
{
	size_t i;
	int valid;

	valid = queue_is_valid_uuid(text);
	if (valid == 0)
		return 0;
	for (i = 0U; text[i] != '\0'; i++) {
		if (text[i] >= 'A' && text[i] <= 'F')
			return 0;
	}

	/* Succeeded: every digit is in lower case. */
	return 1;
}

static int
queue_gen_uuid(
	char uuid_out[37])
{
	unsigned char rnd[16];
	size_t done;

	done = 0U;
	while (done < sizeof(rnd)) {
		ssize_t got;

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

static int
queue_mkdir_if_missing(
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

static int
queue_fsync_dir(
	const char *dir_path)
{
	int dfd;
	int err;

	dfd = open(dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0)
		return errno;
	err = 0;
	if (fsync(dfd) != 0)
		err = errno;
	(void)close(dfd);
	return err;
}

static int
queue_write_temp_and_rename(
	const char *dir_path,
	const char *final_name,
	const void *data,
	size_t len)
{
	char tmp_name[192];
	char tmp_path[PATH_MAX];
	char dst_path[PATH_MAX];
	char rnd_uuid[37];
	int fd;
	size_t off;
	int err;

	err = queue_gen_uuid(rnd_uuid);
	if (err != 0)
		return err;
	(void)snprintf(tmp_name, sizeof(tmp_name), ".tmp-%s", rnd_uuid);
	err = queue_join_path(tmp_path, sizeof(tmp_path), dir_path, tmp_name, NULL);
	if (err == 0)
		err = queue_join_path(dst_path, sizeof(dst_path), dir_path, final_name, NULL);
	if (err != 0)
		return err;

	fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return errno;

	off = 0U;
	err = 0;
	while (off < len) {
		ssize_t nw;

		nw = write(fd, (const unsigned char *)data + off, len - off);
		if (nw < 0) {
			if (errno == EINTR)
				continue;
			err = errno;
			break;
		}
		off += (size_t)nw;
	}
	if (err == 0 && fsync(fd) != 0)
		err = errno;
	(void)close(fd);
	if (err != 0) {
		(void)unlink(tmp_path);
		return err;
	}
	OL_STOP("incoming_before_rename");
	if (rename(tmp_path, dst_path) != 0) {
		err = errno;
		(void)unlink(tmp_path);
		return err;
	}
	return 0;
}

static int
queue_copy_fd_and_rename(
	const char *dir_path,
	const char *final_name,
	int src_fd,
	uint64_t expected_size,
	int check_size)
{
	char tmp_name[192];
	char tmp_path[PATH_MAX];
	char dst_path[PATH_MAX];
	char rnd_uuid[37];
	unsigned char buf[QUEUE_IO_CHUNK];
	int fd;
	uint64_t total;
	int use_pread;
	int err;

	err = queue_gen_uuid(rnd_uuid);
	if (err != 0)
		return err;
	(void)snprintf(tmp_name, sizeof(tmp_name), ".tmp-%s", rnd_uuid);
	err = queue_join_path(tmp_path, sizeof(tmp_path), dir_path, tmp_name, NULL);
	if (err == 0)
		err = queue_join_path(dst_path, sizeof(dst_path), dir_path, final_name, NULL);
	if (err != 0)
		return err;

	fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return errno;

	total = 0U;
	use_pread = 1;
	err = 0;
	for (;;) {
		ssize_t nr;
		size_t off;

		if (use_pread != 0) {
			nr = pread(src_fd, buf, sizeof(buf), (off_t)total);
			if (nr < 0 && errno == ESPIPE) {
				use_pread = 0;
				continue;
			}
		} else {
			nr = read(src_fd, buf, sizeof(buf));
		}
		if (nr < 0) {
			if (errno == EINTR)
				continue;
			err = errno;
			break;
		}
		if (nr == 0)
			break;

		off = 0U;
		while (off < (size_t)nr) {
			ssize_t nw;

			nw = write(fd, buf + off, (size_t)nr - off);
			if (nw < 0) {
				if (errno == EINTR)
					continue;
				err = errno;
				break;
			}
			off += (size_t)nw;
		}
		if (err != 0)
			break;
		total += (uint64_t)nr;
		OL_STOP("incoming_mid_data");
	}

	if (err == 0 && check_size != 0 && total != expected_size)
		err = EINVAL;
	if (err == 0 && fsync(fd) != 0)
		err = errno;
	(void)close(fd);
	if (err != 0) {
		(void)unlink(tmp_path);
		return err;
	}
	if (rename(tmp_path, dst_path) != 0) {
		err = errno;
		(void)unlink(tmp_path);
		return err;
	}
	OL_STOP("incoming_after_data_rename");
	return 0;
}

static int
queue_copy_file_and_rename(
	const char *src_path,
	const char *dst_dir,
	const char *final_name)
{
	int sfd;
	int err;

	sfd = open(src_path, O_RDONLY | O_CLOEXEC);
	if (sfd < 0)
		return errno;
	err = queue_copy_fd_and_rename(dst_dir, final_name, sfd, 0U, 0);
	(void)close(sfd);
	return err;
}

static int
queue_read_file_bounded(
	const char *path,
	size_t max_bytes,
	void **out_buf,
	size_t *out_len)
{
	int fd;
	struct stat st;
	unsigned char *buf;
	size_t off;
	int err;

	*out_buf = NULL;
	*out_len = 0U;

	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	if (fstat(fd, &st) != 0) {
		err = errno;
		(void)close(fd);
		return err;
	}
	if (!S_ISREG(st.st_mode)) {
		(void)close(fd);
		return EINVAL;
	}
	if ((uint64_t)st.st_size > max_bytes) {
		(void)close(fd);
		return EMSGSIZE;
	}

	buf = malloc((size_t)st.st_size + 1U);
	if (buf == NULL) {
		(void)close(fd);
		return ENOMEM;
	}
	off = 0U;
	err = 0;
	while (off < (size_t)st.st_size) {
		ssize_t nr;

		nr = read(fd, buf + off, (size_t)st.st_size - off);
		if (nr < 0) {
			if (errno == EINTR)
				continue;
			err = errno;
			break;
		}
		if (nr == 0)
			break;
		off += (size_t)nr;
	}
	(void)close(fd);
	if (err != 0) {
		free(buf);
		return err;
	}
	buf[off] = '\0';
	*out_buf = buf;
	*out_len = off;
	return 0;
}

static int
queue_parse_incoming_name(
	const char *name,
	uint64_t *stamp_out,
	char uuid_out[37])
{
	size_t i;
	uint64_t acc;
	size_t len;

	if (name == NULL || name[0] == '.')
		return -1;
	len = strlen(name);
	if (len != 20U + 1U + 36U + 5U)
		return -1;
	if (strcmp(name + 57U, ".json") != 0 && strcmp(name + 57U, ".data") != 0)
		return -1;
	acc = 0U;
	for (i = 0U; i < 20U; i++) {
		if (name[i] < '0' || name[i] > '9')
			return -1;
		acc = acc * 10ULL + (uint64_t)(name[i] - '0');
	}
	if (name[20] != '-')
		return -1;
	memcpy(uuid_out, name + 21U, 36U);
	uuid_out[36] = '\0';
	if (queue_is_valid_uuid(uuid_out) == 0)
		return -1;
	*stamp_out = acc;
	return 0;
}

static int
queue_parse_bad_name(
	const char *name,
	char uuid_out[37])
{
	size_t len;

	uuid_out[0] = '\0';
	if (name == NULL || queue_ends_with(name, ".bad") == 0)
		return -1;
	len = strlen(name);
	if (len == 40U) {
		memcpy(uuid_out, name, 36U);
		uuid_out[36] = '\0';
		if (queue_is_valid_uuid(uuid_out) == 0)
			uuid_out[0] = '\0';
	}
	return 0;
}

static int
queue_dir_name_cmp(
	const void *a,
	const void *b)
{
	const struct queue_dir_name *da;
	const struct queue_dir_name *db;

	da = a;
	db = b;
	return strcmp(da->name, db->name);
}

static int
queue_parse_q_key(
	const char *key,
	uint64_t *seq_out)
{
	size_t i;
	uint64_t acc;

	if (key == NULL || strncmp(key, "q/", 2) != 0)
		return -1;
	if (strlen(key) != 22U)
		return -1;
	acc = 0U;
	for (i = 2U; i < 22U; i++) {
		unsigned d;

		if (key[i] < '0' || key[i] > '9')
			return -1;
		d = (unsigned)(key[i] - '0');
		if (acc > (UINT64_MAX - d) / 10ULL)
			return -1;
		acc = acc * 10ULL + d;
	}
	*seq_out = acc;
	return 0;
}

static void
queue_format_q_key(
	uint64_t seq,
	char *buf,
	size_t room)
{
	(void)snprintf(buf, room, "q/%020llu", (unsigned long long)seq);
}

static int
queue_read_n_last(
	struct ol_db *db,
	uint64_t *last_out,
	int *found_out)
{
	void *raw;
	size_t len;
	uint64_t acc;
	size_t i;
	int error;

	*last_out = 0U;
	*found_out = 0;
	raw = NULL;
	len = 0U;
	error = ol_db_get(db, "n/last", &raw, &len);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	if (len == 0U) {
		free(raw);
		return 0;
	}
	acc = 0U;
	for (i = 0U; i < len; i++) {
		unsigned char c;

		c = ((const unsigned char *)raw)[i];
		if (c < '0' || c > '9') {
			free(raw);
			return 0;
		}
		if (acc > (UINT64_MAX - (uint64_t)(c - '0')) / 10ULL) {
			free(raw);
			return 0;
		}
		acc = acc * 10ULL + (uint64_t)(c - '0');
	}
	free(raw);
	*last_out = acc;
	*found_out = 1;
	return 0;
}

static int
queue_put_n_last(
	struct ol_batch *batch,
	uint64_t last)
{
	char buf[32];

	(void)snprintf(buf, sizeof(buf), "%llu", (unsigned long long)last);
	return ol_batch_put(batch, "n/last", buf, strlen(buf));
}

static int
queue_read_u_record(
	struct ol_db *db,
	const char *uuid,
	char *state_buf,
	size_t state_room,
	char to_uuid[37],
	int64_t *time_out,
	int *found_out)
{
	char ukey[OL_DB_KEY_MAX + 1U];
	void *raw;
	size_t raw_len;
	struct mj_value *root;
	const char *st;
	const char *to;
	int64_t tm;
	int error;

	*found_out = 0;
	if (state_buf != NULL && state_room > 0U)
		state_buf[0] = '\0';
	if (to_uuid != NULL)
		to_uuid[0] = '\0';
	if (time_out != NULL)
		*time_out = 0;

	(void)snprintf(ukey, sizeof(ukey), "u/%s", uuid);
	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, ukey, &raw, &raw_len);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	root = NULL;
	error = ol_json_parse(raw, raw_len, &root);
	free(raw);
	if (error != 0)
		return 0;
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return 0;
	}

	st = ol_json_text(root, "state");
	if (st != NULL) {
		*found_out = 1;
		if (state_buf != NULL && state_room > 0U)
			(void)snprintf(state_buf, state_room, "%s", st);
	}
	to = ol_json_text(root, "to");
	if (to != NULL && to_uuid != NULL)
		(void)snprintf(to_uuid, 37U, "%s", to);
	if (ol_json_integer(root, "time", &tm) == 0 && time_out != NULL)
		*time_out = tm;

	mj_free(root);
	return 0;
}

static int
queue_resolve_u_seq(
	struct ol_db *db,
	const char *uuid,
	uint64_t *seq_out)
{
	char cur[37];
	unsigned hops;
	int error;

	*seq_out = 0U;
	(void)snprintf(cur, sizeof(cur), "%s", uuid);
	for (hops = 0U; hops <= QUEUE_JOIN_HOP_MAX; hops++) {
		char st[32];
		char to[37];
		int64_t tm;
		int found;

		error = queue_read_u_record(db, cur, st, sizeof(st), to, &tm, &found);
		if (error != 0)
			return error;
		if (found == 0)
			return 0;
		if (strcmp(st, "queued") == 0) {
			char qkey[OL_DB_KEY_MAX + 1U];
			char after[OL_DB_KEY_MAX + 1U];
			int has_after;

			has_after = 0;
			for (;;) {
				struct ol_change ch;
				int unreadable;

				error = ol_db_next(db, "q/", has_after != 0 ? after : NULL, qkey, sizeof(qkey));
				if (error == ENOENT)
					return 0;
				if (error != 0)
					return error;
				(void)snprintf(after, sizeof(after), "%s", qkey);
				has_after = 1;

				memset(&ch, 0, sizeof(ch));
				unreadable = 0;
				error = ol_queue_db_read_change(db, qkey, &ch, &unreadable);
				if (error != 0)
					return error;
				if (unreadable == 0 && strcmp(ch.uuid, cur) == 0) {
					*seq_out = ch.seq;
					ol_change_clear(&ch);
					return 0;
				}
				ol_change_clear(&ch);
			}
		} else if (strcmp(st, "joined") == 0 && to[0] != '\0') {
			(void)snprintf(cur, sizeof(cur), "%s", to);
		} else {
			return 0;
		}
	}
	return 0;
}

static struct mj_value *
queue_clone_mj(
	const struct mj_value *src)
{
	struct mj_value *copy;
	struct mj_value *child;

	if (src == NULL)
		return NULL;
	copy = mj_new(src->type);
	if (copy == NULL)
		return NULL;
	if (src->text != NULL) {
		copy->text = strdup(src->text);
		if (copy->text == NULL) {
			mj_free(copy);
			return NULL;
		}
	}
	for (child = src->child; child != NULL; child = child->next) {
		struct mj_value *cclone;

		cclone = queue_clone_mj(child);
		if (cclone == NULL) {
			mj_free(copy);
			return NULL;
		}
		if (src->type == MJ_OBJECT) {
			if (mj_attach(copy, child->key != NULL ? child->key : "", cclone) != 0) {
				mj_free(cclone);
				mj_free(copy);
				return NULL;
			}
		} else {
			mj_append(copy, cclone);
		}
	}
	return copy;
}

static int
queue_check_patch_size(
	const struct mj_value *patch)
{
	char *text;
	size_t len;
	int error;

	if (patch == NULL)
		return 0;
	text = NULL;
	len = 0U;
	error = ol_json_write(patch, &text, &len);
	free(text);
	if (error != 0)
		return error;
	if (len > OL_QUEUE_PATCH_MAX)
		return EMSGSIZE;
	return 0;
}

static int
queue_serialize_change(
	const struct ol_change *ch,
	char **out_json,
	size_t *out_len)
{
	struct mj_value *root;
	const char *st_str;
	size_t i;
	int has_after;
	int error;

	*out_json = NULL;
	*out_len = 0U;

	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;

	error = 0;
	if (ch->seq > 0U)
		error = ol_json_set_integer(root, "seq", (int64_t)ch->seq);
	if (error == 0 && ch->touched > 0U)
		error = ol_json_set_integer(root, "touched", (int64_t)ch->touched);
	if (error == 0)
		error = ol_json_set_text(root, "uuid", ch->uuid);
	if (error == 0)
		error = ol_json_set_text(root, "object", ch->object != NULL ? ch->object : "");
	if (error == 0)
		error = ol_json_set_integer(root, "op", (int64_t)ch->op);

	if (error == 0 && ch->patch != NULL) {
		struct mj_value *pclone;

		pclone = queue_clone_mj(ch->patch);
		if (pclone == NULL)
			error = ENOMEM;
		else if (mj_attach(root, "patch", pclone) != 0) {
			mj_free(pclone);
			error = ENOMEM;
		}
	}

	if (error == 0 && ch->base != NULL && ch->base[0] != '\0')
		error = ol_json_set_text(root, "base", ch->base);
	if (error == 0 && ch->payload != NULL && ch->payload[0] != '\0')
		error = ol_json_set_text(root, "payload", ch->payload);
	if (error == 0 && ch->payload_size > 0U) {
		if (ch->payload_size <= (uint64_t)INT64_MAX) {
			error = ol_json_set_integer(root, "payload_size", (int64_t)ch->payload_size);
		} else {
			char sbuf[32];

			(void)snprintf(sbuf, sizeof(sbuf), "%llu", (unsigned long long)ch->payload_size);
			error = ol_json_set_text(root, "payload_size", sbuf);
		}
	}
	if (error == 0 && ch->payload_hash[0] != '\0')
		error = ol_json_set_text(root, "payload_hash", ch->payload_hash);

	has_after = 0;
	for (i = 0U; i < 4U; i++) {
		if (ch->after[i][0] != '\0') {
			has_after = 1;
			break;
		}
	}
	if (error == 0 && has_after != 0) {
		struct mj_value *arr;

		arr = mj_new(MJ_ARRAY);
		if (arr == NULL) {
			error = ENOMEM;
		} else {
			for (i = 0U; i < 4U; i++) {
				struct mj_value *elem;

				if (ch->after[i][0] == '\0')
					continue;
				elem = mj_new(MJ_STRING);
				if (elem == NULL) {
					error = ENOMEM;
					break;
				}
				elem->text = strdup(ch->after[i]);
				if (elem->text == NULL) {
					mj_free(elem);
					error = ENOMEM;
					break;
				}
				mj_append(arr, elem);
			}
			if (error != 0 || mj_attach(root, "after", arr) != 0) {
				mj_free(arr);
				error = ENOMEM;
			}
		}
	}

	if (ch->state == OL_CHANGE_SENDING)
		st_str = "sending";
	else if (ch->state == OL_CHANGE_BLOCKED)
		st_str = "blocked";
	else
		st_str = "waiting";

	if (error == 0)
		error = ol_json_set_text(root, "state", st_str);
	if (error == 0 && ch->unsure != 0)
		error = ol_json_set_boolean(root, "unsure", 1);
	if (error == 0 && ch->restart != 0)
		error = ol_json_set_boolean(root, "restart", 1);
	if (error == 0 && ch->twice != 0)
		error = ol_json_set_boolean(root, "twice", 1);
	if (error == 0 && ch->tried != 0)
		error = ol_json_set_boolean(root, "tried", 1);
	if (error == 0 && ch->attempts > 0U)
		error = ol_json_set_integer(root, "attempts", (int64_t)ch->attempts);
	if (error == 0 && ch->added != 0)
		error = ol_json_set_integer(root, "added", ch->added);
	if (error == 0 && ch->next_time != 0)
		error = ol_json_set_integer(root, "next_time", ch->next_time);
	if (error == 0 && ch->first_sent != 0)
		error = ol_json_set_integer(root, "first_sent", ch->first_sent);
	if (error == 0 && ch->error[0] != '\0')
		error = ol_json_set_text(root, "error", ch->error);
	if (error == 0 && ch->status != 0)
		error = ol_json_set_integer(root, "status", (int64_t)ch->status);
	if (error == 0 && ch->detail != NULL && ch->detail[0] != '\0')
		error = ol_json_set_text(root, "detail", ch->detail);

	if (error == 0)
		error = ol_json_write(root, out_json, out_len);
	mj_free(root);
	return error;
}

static int
queue_parse_change_json(
	const void *bytes,
	size_t len,
	struct ol_change *ch,
	int require_object,
	int *unreadable_out)
{
	struct mj_value *root;
	const char *uuid_str;
	const char *obj_str;
	const char *st_str;
	const char *text;
	int64_t num;
	int bval;
	struct mj_value *pnode;
	struct mj_value *arr;
	size_t i;
	int error;

	if (unreadable_out != NULL)
		*unreadable_out = 0;
	memset(ch, 0, sizeof(*ch));

	root = NULL;
	error = ol_json_parse(bytes, len, &root);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		if (unreadable_out != NULL)
			*unreadable_out = 1;
		return 0;
	}
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		if (unreadable_out != NULL)
			*unreadable_out = 1;
		return 0;
	}

	uuid_str = ol_json_text(root, "uuid");
	obj_str = ol_json_text(root, "object");
	if (uuid_str == NULL || queue_is_valid_uuid(uuid_str) == 0 ||
	    obj_str == NULL || (require_object != 0 && obj_str[0] == '\0') ||
	    ol_json_integer(root, "op", &num) != 0 || num < 0) {
		mj_free(root);
		if (unreadable_out != NULL)
			*unreadable_out = 1;
		return 0;
	}

	memcpy(ch->uuid, uuid_str, 37U);
	ch->op = (unsigned)num;
	ch->object = strdup(obj_str);
	if (ch->object == NULL) {
		mj_free(root);
		return ENOMEM;
	}

	st_str = ol_json_text(root, "state");
	if (st_str != NULL) {
		if (strcmp(st_str, "waiting") == 0) {
			ch->state = OL_CHANGE_WAITING;
		} else if (strcmp(st_str, "sending") == 0) {
			ch->state = OL_CHANGE_SENDING;
		} else if (strcmp(st_str, "blocked") == 0) {
			ch->state = OL_CHANGE_BLOCKED;
		} else {
			mj_free(root);
			ol_change_clear(ch);
			if (unreadable_out != NULL)
				*unreadable_out = 1;
			return 0;
		}
	} else if (require_object == 0) {
		mj_free(root);
		ol_change_clear(ch);
		if (unreadable_out != NULL)
			*unreadable_out = 1;
		return 0;
	}

	if (ol_json_integer(root, "seq", &num) == 0 && num > 0)
		ch->seq = (uint64_t)num;
	if (ol_json_integer(root, "touched", &num) == 0 && num > 0)
		ch->touched = (uint64_t)num;

	pnode = mj_get(root, "patch");
	if (pnode != NULL) {
		ch->patch = queue_clone_mj(pnode);
		if (ch->patch == NULL) {
			mj_free(root);
			ol_change_clear(ch);
			return ENOMEM;
		}
	}

	text = ol_json_text(root, "base");
	if (text != NULL) {
		ch->base = strdup(text);
		if (ch->base == NULL) {
			mj_free(root);
			ol_change_clear(ch);
			return ENOMEM;
		}
	}
	text = ol_json_text(root, "payload");
	if (text != NULL) {
		ch->payload = strdup(text);
		if (ch->payload == NULL) {
			mj_free(root);
			ol_change_clear(ch);
			return ENOMEM;
		}
	}
	if (ol_json_integer(root, "payload_size", &num) == 0 && num >= 0)
		ch->payload_size = (uint64_t)num;
	text = ol_json_text(root, "payload_hash");
	if (text != NULL)
		(void)snprintf(ch->payload_hash, sizeof(ch->payload_hash), "%s", text);

	arr = ol_json_array(root, "after");
	if (arr != NULL) {
		struct mj_value *el;

		i = 0U;
		for (el = arr->child; el != NULL && i < 4U; el = el->next) {
			if (el->type == MJ_STRING && el->text != NULL && queue_is_valid_uuid(el->text) != 0) {
				memcpy(ch->after[i], el->text, 37U);
				i++;
			}
		}
	}

	if (ol_json_boolean(root, "unsure", &bval) == 0)
		ch->unsure = bval;
	if (ol_json_boolean(root, "restart", &bval) == 0)
		ch->restart = bval;
	if (ol_json_boolean(root, "twice", &bval) == 0)
		ch->twice = bval;
	if (ol_json_boolean(root, "tried", &bval) == 0)
		ch->tried = bval;
	if (ol_json_integer(root, "attempts", &num) == 0 && num >= 0)
		ch->attempts = (unsigned)num;
	if (ol_json_integer(root, "added", &num) == 0)
		ch->added = num;
	if (ol_json_integer(root, "next_time", &num) == 0)
		ch->next_time = num;
	if (ol_json_integer(root, "first_sent", &num) == 0)
		ch->first_sent = num;
	text = ol_json_text(root, "error");
	if (text != NULL)
		(void)snprintf(ch->error, sizeof(ch->error), "%s", text);
	if (ol_json_integer(root, "status", &num) == 0)
		ch->status = (int)num;
	text = ol_json_text(root, "detail");
	if (text != NULL) {
		ch->detail = strdup(text);
		if (ch->detail == NULL) {
			mj_free(root);
			ol_change_clear(ch);
			return ENOMEM;
		}
	}

	mj_free(root);
	return 0;
}

static void
queue_copy_change_fields(
	struct ol_change *dst,
	const struct ol_change *src)
{
	*dst = *src;
}

static int
queue_is_payload_referenced(
	struct ol_db *db,
	const char *incoming_dir,
	const char *payload_name)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	DIR *dp;
	struct dirent *ent;

	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;

		if (ol_db_next(db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey)) != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		if (ol_queue_db_read_change(db, qkey, &ch, &unreadable) != 0)
			return 1;
		if (unreadable == 0 && ch.payload != NULL && strcmp(ch.payload, payload_name) == 0) {
			ol_change_clear(&ch);
			return 1;
		}
		ol_change_clear(&ch);
	}

	dp = opendir(incoming_dir);
	if (dp == NULL)
		return 0;
	for (;;) {
		char path[PATH_MAX];
		void *buf;
		size_t len;
		struct ol_change ch;
		int unreadable;

		ent = readdir(dp);
		if (ent == NULL)
			break;
		if (queue_ends_with(ent->d_name, ".json") == 0)
			continue;
		if (queue_join_path(path, sizeof(path), incoming_dir, ent->d_name, NULL) != 0)
			continue;
		buf = NULL;
		len = 0U;
		if (queue_read_file_bounded(path, OL_QUEUE_JSON_MAX, &buf, &len) != 0)
			continue;
		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		if (queue_parse_change_json(buf, len, &ch, 1, &unreadable) == 0 && unreadable == 0) {
			if (ch.payload != NULL && strcmp(ch.payload, payload_name) == 0) {
				ol_change_clear(&ch);
				free(buf);
				(void)closedir(dp);
				return 1;
			}
		}
		ol_change_clear(&ch);
		free(buf);
	}
	(void)closedir(dp);
	return 0;
}

static int
queue_find_last_for_object(
	struct ol_db *db,
	const char *resolved_obj,
	struct ol_change *last_out,
	int *found_out)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	int error;

	*found_out = 0;
	memset(last_out, 0, sizeof(*last_out));
	has_cursor = 0;

	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		char *res;

		error = ol_db_next(db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error == ENOENT)
			return 0;
		if (error != 0) {
			ol_change_clear(last_out);
			return error;
		}
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(db, qkey, &ch, &unreadable);
		if (error != 0) {
			ol_change_clear(last_out);
			return error;
		}
		if (unreadable != 0 || ch.object == NULL || ch.object[0] == '\0') {
			ol_change_clear(&ch);
			continue;
		}

		res = ol_queue_resolve_object(db, ch.object);
		if (res == NULL) {
			ol_change_clear(&ch);
			ol_change_clear(last_out);
			return ENOMEM;
		}
		if (strcmp(res, resolved_obj) == 0) {
			ol_change_clear(last_out);
			*last_out = ch;
			*found_out = 1;
		} else {
			ol_change_clear(&ch);
		}
		free(res);
	}
}

static int
queue_recover_bad_files(
	struct ol_queue *queue,
	const char *inc_dir,
	uint64_t *current_last)
{
	DIR *dp;
	struct dirent *ent;
	char **bad_files;
	size_t count;
	size_t cap;
	size_t i;
	int error;

	dp = opendir(inc_dir);
	if (dp == NULL) {
		if (errno == ENOENT)
			return 0;
		return errno;
	}

	bad_files = NULL;
	count = 0U;
	cap = 0U;
	for (;;) {
		ent = readdir(dp);
		if (ent == NULL)
			break;
		if (queue_ends_with(ent->d_name, ".bad") == 0)
			continue;
		error = queue_str_list_add(&bad_files, &count, &cap, ent->d_name);
		if (error != 0) {
			(void)closedir(dp);
			queue_free_str_list(bad_files, count);
			return error;
		}
	}
	(void)closedir(dp);

	error = 0;
	for (i = 0U; i < count; i++) {
		char uuid_buf[37];
		char u_state[32];
		char u_to[37];
		int64_t u_time;
		int u_found;
		char bad_path[PATH_MAX];

		if (queue_join_path(bad_path, sizeof(bad_path), inc_dir, bad_files[i], NULL) != 0)
			continue;
		(void)queue_parse_bad_name(bad_files[i], uuid_buf);
		if (uuid_buf[0] == '\0') {
			error = queue_gen_uuid(uuid_buf);
			if (error != 0)
				break;
		}

		u_found = 0;
		error = queue_read_u_record(queue->db, uuid_buf, u_state, sizeof(u_state), u_to, &u_time, &u_found);
		if (error != 0)
			break;

		if (u_found == 0) {
			struct ol_change ch;
			struct ol_batch *batch;

			memset(&ch, 0, sizeof(ch));
			(*current_last)++;
			ch.seq = *current_last;
			ch.touched = *current_last;
			memcpy(ch.uuid, uuid_buf, 37U);
			ch.object = strdup("");
			ch.state = OL_CHANGE_BLOCKED;
			(void)snprintf(ch.error, sizeof(ch.error), "unreadable");
			ch.added = ol_queue_wall_now();
			if (ch.object == NULL) {
				error = ENOMEM;
				break;
			}

			error = ol_batch_new(&batch);
			if (error == 0) {
				error = ol_queue_db_put_change(batch, &ch);
				if (error == 0)
					error = ol_queue_db_put_u_record(batch, uuid_buf, "queued", NULL, ch.added);
				if (error == 0)
					error = queue_put_n_last(batch, *current_last);
				if (error == 0)
					error = ol_db_commit(queue->db, batch);
				ol_batch_free(batch);
			}
			ol_change_clear(&ch);
			if (error != 0)
				break;
		}
		(void)unlink(bad_path);
	}

	queue_free_str_list(bad_files, count);
	return error;
}

static int
queue_cleanup_incoming_stale(
	const char *inc_dir,
	int64_t wall_now)
{
	DIR *dp;
	struct dirent *ent;
	char **names;
	size_t count;
	size_t cap;
	size_t i;
	int error;

	dp = opendir(inc_dir);
	if (dp == NULL) {
		if (errno == ENOENT)
			return 0;
		return errno;
	}

	names = NULL;
	count = 0U;
	cap = 0U;
	for (;;) {
		ent = readdir(dp);
		if (ent == NULL)
			break;
		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
			continue;
		error = queue_str_list_add(&names, &count, &cap, ent->d_name);
		if (error != 0) {
			(void)closedir(dp);
			queue_free_str_list(names, count);
			return error;
		}
	}
	(void)closedir(dp);

	for (i = 0U; i < count; i++) {
		int is_temp;
		int is_orphan_data;
		char path[PATH_MAX];
		struct stat st;

		is_temp = queue_starts_with(names[i], ".tmp-");
		is_orphan_data = 0;
		if (queue_ends_with(names[i], ".data") != 0 && is_temp == 0) {
			char json_name[PATH_MAX];
			size_t nlen;

			nlen = strlen(names[i]);
			if (nlen > 5U && nlen - 5U + 6U < sizeof(json_name)) {
				memcpy(json_name, names[i], nlen - 5U);
				(void)snprintf(json_name + (nlen - 5U), sizeof(json_name) - (nlen - 5U), ".json");
				if (queue_list_contains(names, count, json_name) == 0)
					is_orphan_data = 1;
			}
		}

		if (is_temp == 0 && is_orphan_data == 0)
			continue;

		if (queue_join_path(path, sizeof(path), inc_dir, names[i], NULL) != 0)
			continue;
		if (lstat(path, &st) != 0)
			continue;
		/* Never delete files with future mtimes (O4/T1/T2). */
		if ((int64_t)st.st_mtime <= wall_now && (wall_now - (int64_t)st.st_mtime) > QUEUE_STALE_SEC)
			(void)unlink(path);
	}

	queue_free_str_list(names, count);
	return 0;
}

static int
queue_cleanup_payload_dir(
	struct ol_queue *queue,
	const char *inc_dir,
	const char *pay_dir,
	int effective_damaged,
	int has_unreadable_q,
	uint64_t *current_last,
	int64_t wall_now)
{
	char **pay_refs;
	size_t pay_count;
	char **after_refs;
	size_t after_count;
	int64_t oldest_added;
	int has_q;
	DIR *dp;
	struct dirent *ent;
	char **files;
	size_t file_count;
	size_t file_cap;
	size_t handled;
	size_t i;
	int error;

	pay_refs = NULL;
	pay_count = 0U;
	after_refs = NULL;
	after_count = 0U;
	oldest_added = 0;
	has_q = 0;
	error = queue_scan_refs(queue->db, inc_dir, &pay_refs, &pay_count, &after_refs, &after_count, &oldest_added, &has_q);
	queue_free_str_list(after_refs, after_count);
	if (error != 0) {
		queue_free_str_list(pay_refs, pay_count);
		return error;
	}

	dp = opendir(pay_dir);
	if (dp == NULL) {
		queue_free_str_list(pay_refs, pay_count);
		if (errno == ENOENT)
			return 0;
		return errno;
	}

	files = NULL;
	file_count = 0U;
	file_cap = 0U;
	for (;;) {
		ent = readdir(dp);
		if (ent == NULL)
			break;
		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
			continue;
		error = queue_str_list_add(&files, &file_count, &file_cap, ent->d_name);
		if (error != 0) {
			(void)closedir(dp);
			queue_free_str_list(files, file_count);
			queue_free_str_list(pay_refs, pay_count);
			return error;
		}
	}
	(void)closedir(dp);

	handled = 0U;
	error = 0;
	for (i = 0U; i < file_count && handled < QUEUE_OPEN_PRUNE_MAX; i++) {
		char path[PATH_MAX];
		struct stat st;

		if (queue_join_path(path, sizeof(path), pay_dir, files[i], NULL) != 0)
			continue;
		if (lstat(path, &st) != 0)
			continue;

		if (queue_starts_with(files[i], ".tmp-") != 0) {
			if ((int64_t)st.st_mtime <= wall_now && (wall_now - (int64_t)st.st_mtime) > QUEUE_STALE_SEC) {
				(void)unlink(path);
				handled++;
			}
			continue;
		}

		if (queue_list_contains(pay_refs, pay_count, files[i]) != 0)
			continue;

		if (effective_damaged == 0 && has_unreadable_q == 0) {
			(void)unlink(path);
			handled++;
			continue;
		}

		/* Damaged DB or unreadable q/: preserve un-finished payload as blocked("damaged"). */
		if (queue_is_valid_uuid(files[i]) != 0) {
			char u_state[32];
			char u_to[37];
			int64_t u_time;
			int u_found;

			u_found = 0;
			error = queue_read_u_record(queue->db, files[i], u_state, sizeof(u_state), u_to, &u_time, &u_found);
			if (error != 0)
				break;
			if (u_found != 0 && (strcmp(u_state, "done") == 0 || strcmp(u_state, "discarded") == 0 || strcmp(u_state, "joined") == 0)) {
				(void)unlink(path);
				handled++;
				continue;
			}
		}

		{
			struct ol_change ch;
			struct ol_batch *batch;
			char chosen_uuid[37];
			int u_found;
			char u_state[32];
			char u_to[37];
			int64_t u_time;

			memset(&ch, 0, sizeof(ch));
			if (queue_is_valid_uuid(files[i]) != 0) {
				u_found = 0;
				error = queue_read_u_record(queue->db, files[i], u_state, sizeof(u_state), u_to, &u_time, &u_found);
				if (error != 0)
					break;
				if (u_found == 0)
					memcpy(chosen_uuid, files[i], 37U);
				else
					error = queue_gen_uuid(chosen_uuid);
			} else {
				error = queue_gen_uuid(chosen_uuid);
			}
			if (error != 0)
				break;

			(*current_last)++;
			ch.seq = *current_last;
			ch.touched = *current_last;
			memcpy(ch.uuid, chosen_uuid, 37U);
			ch.object = strdup("");
			ch.payload = strdup(files[i]);
			ch.payload_size = (uint64_t)st.st_size;
			ch.state = OL_CHANGE_BLOCKED;
			ch.unsure = 1;
			ch.tried = 1;
			(void)snprintf(ch.error, sizeof(ch.error), "damaged");
			ch.added = wall_now;
			if (ch.object == NULL || ch.payload == NULL) {
				ol_change_clear(&ch);
				error = ENOMEM;
				break;
			}

			error = ol_batch_new(&batch);
			if (error == 0) {
				error = ol_queue_db_put_change(batch, &ch);
				if (error == 0)
					error = ol_queue_db_put_u_record(batch, chosen_uuid, "queued", NULL, wall_now);
				if (error == 0)
					error = queue_put_n_last(batch, *current_last);
				if (error == 0)
					error = ol_db_commit(queue->db, batch);
				ol_batch_free(batch);
			}
			ol_change_clear(&ch);
			if (error != 0)
				break;
			handled++;
		}
	}

	queue_free_str_list(files, file_count);
	queue_free_str_list(pay_refs, pay_count);
	return error;
}

static int
queue_prune_u_records(
	struct ol_db *db,
	int64_t wall_now)
{
	char **pay_refs;
	size_t pay_count;
	char **after_refs;
	size_t after_count;
	int64_t oldest_added;
	int has_q;
	struct ol_batch *batch;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	size_t pruned;
	int error;

	pay_refs = NULL;
	pay_count = 0U;
	after_refs = NULL;
	after_count = 0U;
	oldest_added = 0;
	has_q = 0;
	error = queue_scan_refs(db, NULL, &pay_refs, &pay_count, &after_refs, &after_count, &oldest_added, &has_q);
	queue_free_str_list(pay_refs, pay_count);
	if (error != 0) {
		queue_free_str_list(after_refs, after_count);
		return error;
	}

	error = ol_batch_new(&batch);
	if (error != 0) {
		queue_free_str_list(after_refs, after_count);
		return error;
	}

	has_cursor = 0;
	pruned = 0U;
	while (pruned < QUEUE_OPEN_PRUNE_MAX) {
		char ukey[OL_DB_KEY_MAX + 1U];
		const char *uuid;
		char st[32];
		char to[37];
		int64_t utime;
		int found;

		error = ol_db_next(db, "u/", has_cursor != 0 ? cursor : NULL, ukey, sizeof(ukey));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", ukey);
		has_cursor = 1;

		uuid = ukey + 2;
		found = 0;
		error = queue_read_u_record(db, uuid, st, sizeof(st), to, &utime, &found);
		if (error != 0)
			break;
		if (found == 0)
			continue;
		if (strcmp(st, "done") != 0 && strcmp(st, "discarded") != 0 && strcmp(st, "joined") != 0)
			continue;
		if (utime <= 0 || utime > wall_now || (wall_now - utime) <= QUEUE_U_EXPIRE_SEC)
			continue;
		if (queue_list_contains(after_refs, after_count, uuid) != 0)
			continue;
		if (has_q != 0 && utime >= oldest_added)
			continue;

		error = ol_batch_delete(batch, ukey);
		if (error != 0)
			break;
		pruned++;
	}

	if (error == 0 && pruned > 0U)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	queue_free_str_list(after_refs, after_count);
	return error;
}

static int
queue_scan_refs(
	struct ol_db *db,
	const char *inc_dir,
	char ***pay_refs,
	size_t *pay_count,
	char ***after_refs,
	size_t *after_count,
	int64_t *oldest_added_out,
	int *has_q_out)
{
	size_t pay_cap;
	size_t after_cap;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	int64_t oldest;
	int has_q;
	int64_t wall_now;
	int error;

	*pay_refs = NULL;
	*pay_count = 0U;
	*after_refs = NULL;
	*after_count = 0U;
	pay_cap = 0U;
	after_cap = 0U;
	oldest = 0;
	has_q = 0;
	wall_now = ol_queue_wall_now();

	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		size_t a;
		int64_t eff_added;

		error = ol_db_next(db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(db, qkey, &ch, &unreadable);
		if (error != 0)
			return error;
		if (unreadable != 0) {
			ol_change_clear(&ch);
			continue;
		}

		eff_added = ol_time_read(ch.added, wall_now);
		if (has_q == 0 || eff_added < oldest) {
			oldest = eff_added;
			has_q = 1;
		}

		if (ch.payload != NULL && ch.payload[0] != '\0') {
			error = queue_str_list_add(pay_refs, pay_count, &pay_cap, ch.payload);
			if (error != 0) {
				ol_change_clear(&ch);
				return error;
			}
		}

		for (a = 0U; a < 4U; a++) {
			if (ch.after[a][0] != '\0') {
				error = queue_str_list_add(after_refs, after_count, &after_cap, ch.after[a]);
				if (error != 0) {
					ol_change_clear(&ch);
					return error;
				}
			}
		}
		ol_change_clear(&ch);
	}

	if (inc_dir != NULL) {
		DIR *dp;
		struct dirent *ent;

		dp = opendir(inc_dir);
		if (dp != NULL) {
			for (;;) {
				char path[PATH_MAX];
				void *buf;
				size_t len;
				struct ol_change ch;
				int unreadable;

				ent = readdir(dp);
				if (ent == NULL)
					break;
				if (queue_ends_with(ent->d_name, ".json") == 0)
					continue;
				if (queue_join_path(path, sizeof(path), inc_dir, ent->d_name, NULL) != 0)
					continue;
				buf = NULL;
				len = 0U;
				if (queue_read_file_bounded(path, OL_QUEUE_JSON_MAX, &buf, &len) != 0)
					continue;
				memset(&ch, 0, sizeof(ch));
				unreadable = 0;
				if (queue_parse_change_json(buf, len, &ch, 1, &unreadable) == 0 && unreadable == 0) {
					if (ch.payload != NULL && ch.payload[0] != '\0')
						(void)queue_str_list_add(pay_refs, pay_count, &pay_cap, ch.payload);
				}
				ol_change_clear(&ch);
				free(buf);
			}
			(void)closedir(dp);
		}
	}

	*oldest_added_out = oldest;
	*has_q_out = has_q;
	return 0;
}

static int
queue_list_contains(
	char *const *list,
	size_t count,
	const char *target)
{
	size_t i;

	for (i = 0U; i < count; i++) {
		if (strcmp(list[i], target) == 0)
			return 1;
	}
	return 0;
}

static void
queue_free_str_list(
	char **list,
	size_t count)
{
	size_t i;

	if (list == NULL)
		return;
	for (i = 0U; i < count; i++)
		free(list[i]);
	free(list);
}

static int
queue_str_list_add(
	char ***list,
	size_t *count,
	size_t *cap,
	const char *item)
{
	char *copy;

	copy = strdup(item);
	if (copy == NULL)
		return ENOMEM;
	if (*count == *cap) {
		size_t new_cap;
		char **grown;

		new_cap = (*cap == 0U) ? 16U : (*cap) * 2U;
		grown = realloc(*list, new_cap * sizeof(*grown));
		if (grown == NULL) {
			free(copy);
			return ENOMEM;
		}
		*list = grown;
		*cap = new_cap;
	}
	(*list)[*count] = copy;
	(*count)++;
	return 0;
}

static int
queue_ends_with(
	const char *str,
	const char *suffix)
{
	size_t slen;
	size_t xlen;

	if (str == NULL || suffix == NULL)
		return 0;
	slen = strlen(str);
	xlen = strlen(suffix);
	if (slen < xlen)
		return 0;
	return strcmp(str + (slen - xlen), suffix) == 0;
}

static int
queue_starts_with(
	const char *str,
	const char *prefix)
{
	size_t plen;

	if (str == NULL || prefix == NULL)
		return 0;
	plen = strlen(prefix);
	return strncmp(str, prefix, plen) == 0;
}

static int
queue_join_path(
	char *out,
	size_t room,
	const char *dir,
	const char *name,
	const char *ext)
{
	size_t dlen;
	size_t nlen;
	size_t elen;
	size_t pos;

	if (out == NULL || dir == NULL || name == NULL)
		return EINVAL;
	dlen = strlen(dir);
	nlen = strlen(name);
	elen = (ext != NULL) ? strlen(ext) : 0U;
	if (dlen > room || nlen > room - dlen || elen + 2U > room - dlen - nlen)
		return ENAMETOOLONG;

	memcpy(out, dir, dlen);
	pos = dlen;
	out[pos++] = '/';
	memcpy(out + pos, name, nlen);
	pos += nlen;
	if (elen > 0U) {
		memcpy(out + pos, ext, elen);
		pos += elen;
	}
	out[pos] = '\0';
	return 0;
}
