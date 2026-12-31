/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The index keys a record holds, storage/indexed-back.h.
 */

#include "storage/indexed-back.h"

#include "storage/indexed-bytes.h"
#include "storage/indexed-key.h"
#include "storage/indexed-value.h"

#include <errno.h>

static int back_keys_check(const struct wb_idb_key_list *keys);
static int back_run_write(struct wb_buffer *out, uint32_t index, const struct wb_idb_key_list *keys);
static void back_take_back(struct wb_buffer *out, size_t start);
static int back_run_keys_check(const struct wb_idb_back_run *run);

/*
 * Appends the run of one index.
 */
int
wb_idb_back_append(
	struct wb_buffer *out,
	uint32_t index,
	const struct wb_idb_key_list *keys)
{
	size_t start;
	int error;

	/* Index numbers start at 1. */
	if (out == NULL || keys == NULL || index == 0)
		return EINVAL;

	/* An index with no keys has no run. */
	if (keys->count == 0)
		return 0;

	/* Refuses keys that are not whole, ascending and each once. */
	error = back_keys_check(keys);
	if (error != 0)
		return error;

	/* Writes the run; a half-made one is taken out again. */
	start = out->length;
	error = back_run_write(out, index, keys);
	if (error != 0) {
		back_take_back(out, start);
		return error;
	}

	/* Succeeded: the run is at the end. */
	return 0;
}

/*
 * Checks a whole list once.
 */
int
wb_idb_back_check(
	const unsigned char *bytes,
	size_t length)
{
	struct wb_idb_back_run run;
	uint32_t previous;
	size_t at;
	int present;
	int error;

	/* There is no empty list. */
	if (bytes == NULL || length == 0)
		return EINVAL;

	/* Every run, in ascending order of the index numbers, and its keys. */
	at = 0;
	previous = 0;
	for (;;) {
		/* Takes the next run, which measures its keys. */
		error = wb_idb_back_next(bytes, length, &at, &run, &present);
		if (error != 0)
			return error;

		/* The end of the list. */
		if (!present)
			break;

		/* An index has one run, after the runs of smaller numbers. */
		if (run.index <= previous)
			return EINVAL;
		previous = run.index;

		/* The keys of the run ascend. */
		error = back_run_keys_check(&run);
		if (error != 0)
			return error;
	}

	/* Succeeded: the list is well formed. */
	return 0;
}

/*
 * Gives the next run of a list.
 */
int
wb_idb_back_next(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	struct wb_idb_back_run *run,
	int *present)
{
	uint64_t index;
	uint64_t count;
	uint64_t key;
	size_t place;
	size_t first;
	size_t used;
	int error;

	/* Refuses a missing argument. */
	if (at == NULL || run == NULL || present == NULL || (bytes == NULL && length != 0))
		return EINVAL;
	*present = 0;

	/* The end of the list. */
	if (*at > length)
		return EINVAL;
	if (*at == length)
		return 0;

	/* The index number, 1 or more and of 32 bits. */
	place = *at;
	error = wb_idb_varint_read(bytes, length, &place, &index);
	if (error != 0)
		return error;
	if (index == 0 || index > UINT32_MAX)
		return EINVAL;

	/* The count of keys, each of at least a byte. */
	error = wb_idb_varint_read(bytes, length, &place, &count);
	if (error != 0)
		return error;
	if (count == 0 || count > length - place)
		return EINVAL;

	/* Finds where the keys end, one whole key after another. */
	first = place;
	for (key = 0; key < count; key++) {
		error = wb_idb_key_measure(bytes + place, length - place, 0, &used);
		if (error != 0)
			return EINVAL;
		place += used;
	}

	/* Succeeded: the run, and the place of the next. */
	run->index = (uint32_t)index;
	run->count = count;
	run->keys = bytes + first;
	run->length = place - first;
	*at = place;
	*present = 1;
	return 0;
}

/*
 * Gives the next key of a run.
 */
int
wb_idb_back_key(
	const struct wb_idb_back_run *run,
	size_t *at,
	const unsigned char **key,
	size_t *key_length,
	int *present)
{
	size_t used;
	int error;

	/* Refuses a missing argument. */
	if (run == NULL || at == NULL || key == NULL || key_length == NULL || present == NULL)
		return EINVAL;
	*present = 0;

	/* The end of the run. */
	if (*at > run->length)
		return EINVAL;
	if (*at == run->length)
		return 0;

	/* One whole key. */
	error = wb_idb_key_measure(run->keys + *at, run->length - *at, 0, &used);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the key, and the place of the next. */
	*key = run->keys + *at;
	*key_length = used;
	*at += used;
	*present = 1;
	return 0;
}

/* Reports whether each key of a list is one whole key and they ascend. */
static int
back_keys_check(
	const struct wb_idb_key_list *keys)
{
	const struct wb_buffer *key;
	const struct wb_buffer *before;
	size_t used;
	size_t at;
	int order;
	int error;

	before = NULL;
	for (at = 0; at < keys->count; at++) {
		/* One whole comparison key and nothing more. */
		key = &keys->items[at].key;
		error = wb_idb_key_measure(key->data, key->length, 0, &used);
		if (error != 0 || used != key->length)
			return EINVAL;

		/* After the key before it. */
		if (before != NULL) {
			order = wb_idb_key_compare(before->data, before->length, key->data, key->length);
			if (order >= 0)
				return EINVAL;
		}

		before = key;
	}

	/* Succeeded: the keys can be a run. */
	return 0;
}

/* Writes the head of a run and its keys one after another. */
static int
back_run_write(
	struct wb_buffer *out,
	uint32_t index,
	const struct wb_idb_key_list *keys)
{
	const struct wb_buffer *key;
	size_t at;
	int error;

	/* The index number. */
	error = wb_idb_varint_append(out, index);
	if (error != 0)
		return error;

	/* The count of keys. */
	error = wb_idb_varint_append(out, keys->count);
	if (error != 0)
		return error;

	/* The keys, which end by themselves. */
	for (at = 0; at < keys->count; at++) {
		key = &keys->items[at].key;
		error = wb_buffer_append(out, key->data, key->length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the run is written. */
	return 0;
}

/* Cuts a buffer back to a length it had. */
static void
back_take_back(
	struct wb_buffer *out,
	size_t start)
{
	/* Keeps the NUL the buffer keeps past its end. */
	out->length = start;
	if (out->data != NULL)
		out->data[start] = '\0';
}

/* Reports whether the keys of a run ascend, each once. */
static int
back_run_keys_check(
	const struct wb_idb_back_run *run)
{
	const unsigned char *key;
	const unsigned char *before;
	size_t key_length;
	size_t before_length;
	size_t at;
	int present;
	int order;
	int error;

	at = 0;
	before = NULL;
	before_length = 0;
	for (;;) {
		/* Takes the next key. */
		error = wb_idb_back_key(run, &at, &key, &key_length, &present);
		if (error != 0)
			return error;

		/* The end of the run. */
		if (!present)
			break;

		/* After the key before it. */
		if (before != NULL) {
			order = wb_idb_key_compare(before, before_length, key, key_length);
			if (order >= 0)
				return EINVAL;
		}

		before = key;
		before_length = key_length;
	}

	/* Succeeded: the keys ascend. */
	return 0;
}
