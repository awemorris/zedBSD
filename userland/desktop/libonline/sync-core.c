/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Core sync mark, item header and key helpers (sync.h).
 *
 * Contains all sync functions that do not depend on ol_cancel or
 * ol_outcome_clear so non-network desktop callers link only CORE sources.
 */

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Item header layout: tag ('L' or 'X'), 10-digit decimal generation, and '\n'. */
#define SYNC_ITEM_HEAD_LEN	12U

/* Batch size when forgetting a stream's items. */
#define SYNC_FORGET_BATCH_MAX	1000U

static int sync_key_cmp_ptr(const void *a, const void *b);
static int sync_parse_uint64_decimal(const char *buf, size_t len, uint64_t *val_out);
static int sync_read_mark_gen(struct ol_db *db, const char *mark_key, uint64_t *gen_out, char **scope_out, int *first_out, int64_t *win_start_out, uint64_t *reset_count_out);
static int sync_max_item_gen(struct ol_db *db, const char *item_prefix, uint64_t *max_gen_out);

/*
 * Encodes a stream item key "i/<stream>/<id>" into key with %XX escaping for
 * '%', '/' and ASCII control bytes.  Returns EMSGSIZE if longer than 512 bytes
 * or if room is insufficient.
 */
int
ol_key(
	char *key,
	size_t room,
	const char *stream,
	const char *id)
{
	size_t pos;
	char enc_stream[OL_DB_KEY_MAX + 1U];
	char enc_id[OL_DB_KEY_MAX + 1U];
	size_t slen;
	size_t ilen;
	int error;

	/* Rejects missing buffers or empty stream/id components. */
	if (key == NULL || room == 0U || stream == NULL || stream[0] == '\0' || id == NULL || id[0] == '\0')
		return EINVAL;

	/* Percent-encodes stream and id independently so '/' stays a separator. */
	error = ol_sync_encode_component(stream, enc_stream, sizeof(enc_stream));
	if (error != 0)
		return error;
	error = ol_sync_encode_component(id, enc_id, sizeof(enc_id));
	if (error != 0)
		return error;

	/* Checks combined length against both OL_DB_KEY_MAX and caller room. */
	slen = strlen(enc_stream);
	ilen = strlen(enc_id);
	pos = 2U + slen + 1U + ilen;
	if (pos > OL_DB_KEY_MAX || pos + 1U > room)
		return EMSGSIZE;

	/* Formats the normalized key string. */
	(void)snprintf(key, room, "i/%s/%s", enc_stream, enc_id);

	/* Succeeded: key holds the encoded item key. */
	return 0;
}

/*
 * Reads an item value without its 12-byte header and reports whether the item
 * is marked 'X' (deleted at the service while local changes wait).
 */
int
ol_item_get(
	struct ol_db *db,
	const char *key,
	void **value,
	size_t *length,
	int *gone)
{
	void *raw;
	size_t raw_len;
	size_t body_len;
	char tag;
	uint64_t gen;
	unsigned char *copy;
	int error;

	/* Clears output pointers before reading. */
	if (value != NULL)
		*value = NULL;
	if (length != NULL)
		*length = 0U;
	if (gone != NULL)
		*gone = 0;
	if (db == NULL || key == NULL || value == NULL)
		return EINVAL;

	/* Fetches the raw value including the 12-byte item header. */
	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, key, &raw, &raw_len);
	if (error != 0)
		return error;

	/* Validates the 12-byte header format. */
	error = ol_sync_parse_item_head((const unsigned char *)raw, raw_len, &tag, &gen);
	if (error != 0) {
		free(raw);
		return error;
	}

	/* Copies the payload bytes into a NUL-terminated buffer for the caller. */
	body_len = raw_len - SYNC_ITEM_HEAD_LEN;
	copy = malloc(body_len + 1U);
	if (copy == NULL) {
		free(raw);
		return ENOMEM;
	}
	if (body_len > 0U)
		memcpy(copy, (const unsigned char *)raw + SYNC_ITEM_HEAD_LEN, body_len);
	copy[body_len] = '\0';
	free(raw);

	/* Publishes the stripped item payload and gone flag. */
	*value = copy;
	if (length != NULL)
		*length = body_len;
	if (gone != NULL)
		*gone = (tag == 'X') ? 1 : 0;

	/* Succeeded: caller owns *value and frees it with free. */
	return 0;
}

/*
 * Resets a stream's sync mark to FULL with an incremented generation while
 * keeping existing items and the mark record key.
 */
int
ol_sync_reset(
	struct ol_db *db,
	const char *stream)
{
	char enc_stream[OL_DB_KEY_MAX + 1U];
	char mark_key[OL_DB_KEY_MAX + 1U];
	char item_prefix[OL_DB_KEY_MAX + 1U];
	size_t slen;
	uint64_t mark_gen;
	uint64_t item_gen;
	uint64_t next_gen;
	char *scope;
	int first;
	int64_t win_start;
	uint64_t reset_count;
	struct mj_value *root;
	char *json_text;
	size_t json_len;
	struct ol_batch *batch;
	int error;

	/* Rejects invalid handles or empty stream names. */
	if (db == NULL || stream == NULL || stream[0] == '\0')
		return EINVAL;

	/* Builds encoded mark and item prefix keys. */
	error = ol_sync_encode_component(stream, enc_stream, sizeof(enc_stream));
	if (error != 0)
		return error;
	slen = strlen(enc_stream);
	if (slen + 3U > OL_DB_KEY_MAX)
		return EMSGSIZE;
	memcpy(mark_key, "m/", 2U);
	memcpy(mark_key + 2U, enc_stream, slen + 1U);
	memcpy(item_prefix, "i/", 2U);
	memcpy(item_prefix + 2U, enc_stream, slen);
	item_prefix[2U + slen] = '/';
	item_prefix[3U + slen] = '\0';

	/* Computes the next generation strictly above both m/ and all i/ headers. */
	mark_gen = 0U;
	scope = NULL;
	first = 0;
	win_start = 0;
	reset_count = 0U;
	error = sync_read_mark_gen(db, mark_key, &mark_gen, &scope, &first, &win_start, &reset_count);
	if (error != 0)
		return error;

	item_gen = 0U;
	error = sync_max_item_gen(db, item_prefix, &item_gen);
	if (error != 0) {
		free(scope);
		return error;
	}
	next_gen = (mark_gen > item_gen ? mark_gen : item_gen) + 1ULL;

	/* Serializes the reset FULL mark record without removing m/. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL) {
		free(scope);
		return ENOMEM;
	}

	error = ol_json_set_text(root, "scope", scope != NULL ? scope : "");
	free(scope);
	if (error == 0)
		error = ol_json_set_integer(root, "generation", (int64_t)next_gen);
	if (error == 0)
		error = ol_json_set_text(root, "phase", "FULL");
	if (error == 0)
		error = ol_json_set_boolean(root, "first", first);
	if (error == 0)
		error = ol_json_set_integer(root, "time", ol_queue_wall_now());
	if (error == 0)
		error = ol_json_set_integer(root, "skipped", 0);
	if (error == 0 && win_start != 0)
		error = ol_json_set_integer(root, "reset_win_start", win_start);
	if (error == 0 && reset_count != 0U)
		error = ol_json_set_integer(root, "reset_count", (int64_t)reset_count);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	json_text = NULL;
	json_len = 0U;
	error = ol_json_write(root, &json_text, &json_len);
	mj_free(root);
	if (error != 0)
		return error;

	/* Commits the reset mark atomically. */
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0) {
		free(json_text);
		return error;
	}
	error = ol_batch_put(batch, mark_key, json_text, json_len);
	free(json_text);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0)
		return error;

	/* Succeeded: the next ol_sync_run starts a fresh FULL sync. */
	return 0;
}

/*
 * Removes a gone stream's mark and unqueued items while preserving any item
 * touched by a pending queue change as an 'X' placeholder.
 */
int
ol_sync_forget(
	struct ol_db *db,
	const char *stream)
{
	char enc_stream[OL_DB_KEY_MAX + 1U];
	char mark_key[OL_DB_KEY_MAX + 1U];
	char item_prefix[OL_DB_KEY_MAX + 1U];
	size_t slen;
	char **pending_keys;
	size_t pending_count;
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	struct ol_batch *batch;
	size_t ops_in_batch;
	int done;
	int error;

	/* Rejects invalid handles or empty stream names. */
	if (db == NULL || stream == NULL || stream[0] == '\0')
		return EINVAL;

	/* Builds encoded mark and item prefix keys. */
	error = ol_sync_encode_component(stream, enc_stream, sizeof(enc_stream));
	if (error != 0)
		return error;
	slen = strlen(enc_stream);
	if (slen + 3U > OL_DB_KEY_MAX)
		return EMSGSIZE;
	memcpy(mark_key, "m/", 2U);
	memcpy(mark_key + 2U, enc_stream, slen + 1U);
	memcpy(item_prefix, "i/", 2U);
	memcpy(item_prefix + 2U, enc_stream, slen);
	item_prefix[2U + slen] = '/';
	item_prefix[3U + slen] = '\0';

	/* Collects every item key currently referenced by queued local changes. */
	pending_keys = NULL;
	pending_count = 0U;
	error = ol_sync_collect_pending_keys(db, &pending_keys, &pending_count);
	if (error != 0)
		return error;

	/* Deletes unqueued items and converts pending items to 'X' in bounded batches. */
	has_cursor = 0;
	done = 0;
	while (done == 0) {
		char key_buf[OL_DB_KEY_MAX + 1U];

		batch = NULL;
		error = ol_batch_new(&batch);
		if (error != 0) {
			ol_sync_free_key_list(pending_keys, pending_count);
			return error;
		}
		ops_in_batch = 0U;

		while (ops_in_batch < SYNC_FORGET_BATCH_MAX) {
			int next_err;

			next_err = ol_db_next(db, item_prefix, has_cursor != 0 ? cursor : NULL, key_buf, sizeof(key_buf));
			if (next_err == ENOENT) {
				done = 1;
				break;
			}
			if (next_err != 0) {
				ol_batch_free(batch);
				ol_sync_free_key_list(pending_keys, pending_count);
				return next_err;
			}

			(void)snprintf(cursor, sizeof(cursor), "%s", key_buf);
			has_cursor = 1;

			if (ol_sync_has_pending_key(pending_keys, pending_count, key_buf) != 0) {
				void *raw;
				size_t raw_len;
				char tag;
				uint64_t gen;
				unsigned char *xbuf;
				size_t xlen;

				raw = NULL;
				raw_len = 0U;
				error = ol_db_get(db, key_buf, &raw, &raw_len);
				if (error == 0) {
					if (ol_sync_parse_item_head((const unsigned char *)raw, raw_len, &tag, &gen) == 0 && tag != 'X') {
						error = ol_sync_format_item('X', gen, (const unsigned char *)raw + SYNC_ITEM_HEAD_LEN, raw_len - SYNC_ITEM_HEAD_LEN, &xbuf, &xlen);
						if (error == 0) {
							error = ol_batch_put(batch, key_buf, xbuf, xlen);
							free(xbuf);
							ops_in_batch++;
						}
					}
					free(raw);
				}
				if (error != 0) {
					ol_batch_free(batch);
					ol_sync_free_key_list(pending_keys, pending_count);
					return error;
				}
			} else {
				error = ol_batch_delete(batch, key_buf);
				if (error != 0) {
					ol_batch_free(batch);
					ol_sync_free_key_list(pending_keys, pending_count);
					return error;
				}
				ops_in_batch++;
			}
		}

		/* Removes the stream mark once all items have been visited. */
		if (done != 0) {
			error = ol_batch_delete(batch, mark_key);
			if (error != 0) {
				ol_batch_free(batch);
				ol_sync_free_key_list(pending_keys, pending_count);
				return error;
			}
		}

		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_sync_free_key_list(pending_keys, pending_count);
			return error;
		}
	}

	ol_sync_free_key_list(pending_keys, pending_count);

	/* Succeeded: stream mark and unqueued items have been removed. */
	return 0;
}

/*
 * Normalizes a persisted wall-clock timestamp in seconds by clamping any
 * value ahead of now down to now.
 */
int64_t
ol_time_read(
	int64_t saved,
	int64_t now)
{
	/* Treats non-positive timestamps as unset. */
	if (saved <= 0)
		return 0;

	/* Clamps future wall-clock timestamps back to now. */
	if (saved > now)
		return now;

	/* Succeeded: returns the bounded saved timestamp. */
	return saved;
}

/*
 * Normalizes a persisted future deadline (such as next_time or retry_at) by
 * clamping values further than max_ahead seconds past now down to now.
 */
int64_t
ol_time_read_ahead(
	int64_t saved,
	int64_t now,
	int64_t max_ahead)
{
	/* Treats non-positive timestamps as unset. */
	if (saved <= 0)
		return 0;

	/* Rejects values beyond now + max_ahead as clock-jump artifacts. */
	if (saved > now && (saved - now) > max_ahead)
		return now;

	/* Succeeded: returns the bounded deadline timestamp. */
	return saved;
}

/*
 * Percent-encodes '%', '/' and ASCII control bytes in src into dst.
 */
int
ol_sync_encode_component(
	const char *src,
	char *dst,
	size_t room)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t i;
	size_t out;
	unsigned char ch;

	/* Validates inputs before writing. */
	if (src == NULL || dst == NULL || room == 0U)
		return EINVAL;

	/* Encodes disallowed characters while preserving all other UTF-8 bytes. */
	out = 0U;
	for (i = 0U; src[i] != '\0'; i++) {
		ch = (unsigned char)src[i];
		if (ch < 0x20U || ch == 0x7fU || ch == '%' || ch == '/') {
			if (out + 3U >= room)
				return EMSGSIZE;
			dst[out++] = '%';
			dst[out++] = hex[(ch >> 4) & 0x0fU];
			dst[out++] = hex[ch & 0x0fU];
		} else {
			if (out + 1U >= room)
				return EMSGSIZE;
			dst[out++] = (char)ch;
		}
	}
	dst[out] = '\0';

	/* Succeeded: dst holds the encoded key component. */
	return 0;
}

/*
 * Formats a 12-byte item header followed by body_len payload bytes.
 */
int
ol_sync_format_item(
	char tag,
	uint64_t generation,
	const void *body,
	size_t body_len,
	unsigned char **out_buf,
	size_t *out_len)
{
	unsigned char *buf;
	char head[SYNC_ITEM_HEAD_LEN + 1U];
	uint64_t clamped_gen;

	/* Validates arguments and output storage. */
	if (out_buf == NULL || out_len == NULL)
		return EINVAL;
	*out_buf = NULL;
	*out_len = 0U;
	if ((tag != 'L' && tag != 'X') || (body_len > 0U && body == NULL))
		return EINVAL;
	if (body_len > OL_DB_VALUE_MAX - SYNC_ITEM_HEAD_LEN)
		return EMSGSIZE;

	/* Clamps generation display to 10 decimal digits as defined by the format. */
	clamped_gen = generation % 10000000000ULL;
	(void)snprintf(head, sizeof(head), "%c%010llu\n", tag, (unsigned long long)clamped_gen);

	/* Allocates and populates the combined item record. */
	buf = malloc(SYNC_ITEM_HEAD_LEN + body_len);
	if (buf == NULL)
		return ENOMEM;
	memcpy(buf, head, SYNC_ITEM_HEAD_LEN);
	if (body_len > 0U)
		memcpy(buf + SYNC_ITEM_HEAD_LEN, body, body_len);

	*out_buf = buf;
	*out_len = SYNC_ITEM_HEAD_LEN + body_len;

	/* Succeeded: caller owns *out_buf. */
	return 0;
}

/*
 * Parses and validates the 12-byte header at the start of an item value.
 */
int
ol_sync_parse_item_head(
	const unsigned char *raw,
	size_t raw_len,
	char *tag_out,
	uint64_t *gen_out)
{
	uint64_t gen;
	int error;

	/* Validates input slice length and leading tag byte. */
	if (raw == NULL || raw_len < SYNC_ITEM_HEAD_LEN)
		return EIO;
	if (raw[0] != 'L' && raw[0] != 'X')
		return EIO;
	if (raw[11] != '\n')
		return EIO;

	/* Parses the 10-digit decimal generation field. */
	gen = 0U;
	error = sync_parse_uint64_decimal((const char *)(raw + 1), 10U, &gen);
	if (error != 0)
		return EIO;

	if (tag_out != NULL)
		*tag_out = (char)raw[0];
	if (gen_out != NULL)
		*gen_out = gen;

	/* Succeeded: header tag and generation decoded cleanly. */
	return 0;
}

/*
 * Collects a sorted, deduplicated list of resolved item keys referenced by
 * all remaining q/ entries in db.
 */
int
ol_sync_collect_pending_keys(
	struct ol_db *db,
	char ***keys_out,
	size_t *count_out)
{
	char **keys;
	size_t count;
	size_t cap;
	char qkey[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	int has_after;
	int error;

	/* Clears output parameters. */
	*keys_out = NULL;
	*count_out = 0U;
	keys = NULL;
	count = 0U;
	cap = 0U;
	has_after = 0;

	/* Scans every q/ entry and resolves new- placeholders through a/. */
	for (;;) {
		struct ol_change ch;
		int unreadable;
		char *resolved;

		error = ol_db_next(db, "q/", has_after != 0 ? after : NULL, qkey, sizeof(qkey));
		if (error == ENOENT)
			break;
		if (error != 0) {
			ol_sync_free_key_list(keys, count);
			return error;
		}
		(void)snprintf(after, sizeof(after), "%s", qkey);
		has_after = 1;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(db, qkey, &ch, &unreadable);
		if (error != 0) {
			ol_sync_free_key_list(keys, count);
			return error;
		}
		if (unreadable != 0 || ch.object == NULL || ch.object[0] == '\0') {
			ol_change_clear(&ch);
			continue;
		}

		resolved = ol_queue_resolve_object(db, ch.object);
		if (resolved == NULL) {
			ol_change_clear(&ch);
			ol_sync_free_key_list(keys, count);
			return ENOMEM;
		}

		/* Records the resolved object key (and raw new- key if distinct). */
		if (count == cap) {
			size_t new_cap;
			char **grown;

			new_cap = (cap == 0U) ? 16U : cap * 2U;
			grown = realloc(keys, new_cap * sizeof(*grown));
			if (grown == NULL) {
				free(resolved);
				ol_change_clear(&ch);
				ol_sync_free_key_list(keys, count);
				return ENOMEM;
			}
			keys = grown;
			cap = new_cap;
		}
		keys[count++] = resolved;
		ol_change_clear(&ch);
	}

	/* Sorts the collected keys for O(log N) binary lookup. */
	if (count > 1U)
		qsort(keys, count, sizeof(*keys), sync_key_cmp_ptr);

	*keys_out = keys;
	*count_out = count;

	/* Succeeded: caller releases list with ol_sync_free_key_list. */
	return 0;
}

/*
 * Tests whether key exists in the sorted pending-key array.
 */
int
ol_sync_has_pending_key(
	char *const *keys,
	size_t count,
	const char *key)
{
	size_t lo;
	size_t hi;

	/* Handles an empty key list quickly. */
	if (keys == NULL || count == 0U || key == NULL)
		return 0;

	/* Binary searches the sorted array. */
	lo = 0U;
	hi = count;
	while (lo < hi) {
		size_t mid;
		int cmp;

		mid = lo + (hi - lo) / 2U;
		cmp = strcmp(keys[mid], key);
		if (cmp == 0)
			return 1;
		if (cmp < 0)
			lo = mid + 1U;
		else
			hi = mid;
	}

	/* Reports that no queued change touches key. */
	return 0;
}

/*
 * Releases a key array allocated by ol_sync_collect_pending_keys.
 */
void
ol_sync_free_key_list(
	char **keys,
	size_t count)
{
	size_t i;

	if (keys == NULL)
		return;
	for (i = 0U; i < count; i++)
		free(keys[i]);
	free(keys);
}

/* Comparator for qsort on char * arrays. */
static int
sync_key_cmp_ptr(
	const void *a,
	const void *b)
{
	const char *sa;
	const char *sb;

	sa = *(const char *const *)a;
	sb = *(const char *const *)b;
	return strcmp(sa, sb);
}

/* Parses an exact-width ASCII decimal unsigned integer. */
static int
sync_parse_uint64_decimal(
	const char *buf,
	size_t len,
	uint64_t *val_out)
{
	uint64_t acc;
	size_t i;

	if (buf == NULL || len == 0U || val_out == NULL)
		return EINVAL;

	acc = 0U;
	for (i = 0U; i < len; i++) {
		unsigned digit;

		if (buf[i] < '0' || buf[i] > '9')
			return EINVAL;
		digit = (unsigned)(buf[i] - '0');
		if (acc > (UINT64_MAX - digit) / 10ULL)
			return ERANGE;
		acc = acc * 10ULL + digit;
	}

	*val_out = acc;
	return 0;
}

/* Reads generation and preserved fields from an existing m/<stream> record. */
static int
sync_read_mark_gen(
	struct ol_db *db,
	const char *mark_key,
	uint64_t *gen_out,
	char **scope_out,
	int *first_out,
	int64_t *win_start_out,
	uint64_t *reset_count_out)
{
	void *raw;
	size_t raw_len;
	struct mj_value *root;
	int64_t num;
	const char *sc;
	int flag;
	int error;

	*gen_out = 0U;
	*scope_out = NULL;
	*first_out = 0;
	*win_start_out = 0;
	*reset_count_out = 0U;

	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, mark_key, &raw, &raw_len);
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

	if (ol_json_integer(root, "generation", &num) == 0 && num > 0)
		*gen_out = (uint64_t)num;
	sc = ol_json_text(root, "scope");
	if (sc != NULL)
		*scope_out = strdup(sc);
	if (ol_json_boolean(root, "first", &flag) == 0)
		*first_out = flag;
	if (ol_json_integer(root, "reset_win_start", &num) == 0)
		*win_start_out = num;
	if (ol_json_integer(root, "reset_count", &num) == 0 && num > 0)
		*reset_count_out = (uint64_t)num;

	mj_free(root);
	return 0;
}

/* Scans i/<stream>/ to find the maximum item header generation present. */
static int
sync_max_item_gen(
	struct ol_db *db,
	const char *item_prefix,
	uint64_t *max_gen_out)
{
	char key_buf[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	int has_after;
	uint64_t max_gen;
	int error;

	max_gen = 0U;
	has_after = 0;

	/* Reads each item header in the stream to locate the highest generation. */
	for (;;) {
		void *raw;
		size_t raw_len;
		char tag;
		uint64_t gen;

		error = ol_db_next(db, item_prefix, has_after != 0 ? after : NULL, key_buf, sizeof(key_buf));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(after, sizeof(after), "%s", key_buf);
		has_after = 1;

		raw = NULL;
		raw_len = 0U;
		error = ol_db_get(db, key_buf, &raw, &raw_len);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;
		if (ol_sync_parse_item_head((const unsigned char *)raw, raw_len, &tag, &gen) == 0) {
			if (gen > max_gen)
				max_gen = gen;
		}
		free(raw);
	}

	*max_gen_out = max_gen;
	return 0;
}
