/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A media element's bytes fetched by ranges: the block cache a media
 * engine reads through and the requests it asks of the page's thread
 * (page/media-range.h).
 *
 * The engine's thread (media_range_read_at) and the page's thread (every
 * other call) meet in one record guarded by a mutex.  A block of the
 * resource is named by its index (its first byte divided by
 * MEDIA_RANGE_BLOCK).  An index is held (a block with its bytes), wanted
 * (asked, not yet taken by the page's thread) or being fetched (taken, its
 * answer not yet delivered).  A read that waits for blocks keeps a pin on
 * each index it still needs, which keeps the block from being let go once
 * it came and carries the mark of a failed fetch for the read to see.
 */

#include "page/media-range.h"
#include "base/thread.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most blocks asked ahead of the reading. */
#define MEDIA_RANGE_AHEAD_MAX		16U

/* A size or an offset at or past this is not a size of a resource (the numbers of RFC 9110 are read below it). */
#define MEDIA_RANGE_LIMIT		((uint64_t)1U << 63)

/*
 * One block the cache holds: its index, its bytes (a whole block, or the
 * short last block of the resource), when it was last read (the cache's
 * clock at that time, so that the smallest is the least recently read),
 * and the next block held.
 */
struct media_range_block {
	uint64_t index;
	unsigned char *bytes;
	size_t length;
	uint64_t used;
	struct media_range_block *next;
};

/*
 * One index in the list of the blocks wanted, or of the blocks being
 * fetched; a list is kept in the order the blocks were asked.
 */
struct media_range_item {
	uint64_t index;
	struct media_range_item *next;
};

/*
 * The pin of an index: how many reads wait for its block and have not
 * copied it yet, and whether the fetch of the block failed meanwhile (the
 * reads then end with EIO).  The pin is there from the moment a read asked
 * for the block, so that a block that comes is kept until they copied it.
 */
struct media_range_pin {
	uint64_t index;
	unsigned count;
	int failed;
	struct media_range_pin *next;
};

/*
 * One reader of a resource fetched by ranges: the blocks held, the blocks
 * asked and being fetched, the pins of the reads that wait, and the mutex
 * that guards them all.  It lives from the element's start of fetching to
 * the element's end, longer than the engine that reads through it.
 */
struct media_range {
	struct wb_mutex lock;
	struct wb_cond arrived;
	size_t budget;
	size_t bytes;
	unsigned ahead;
	uint64_t size;
	int stopped;
	void (*ring)(void *context);
	void *ring_context;
	struct media_range_block *blocks;
	uint64_t clock;
	struct media_range_item *wanted;
	struct media_range_item *fetching;
	struct media_range_pin *pins;
};

static struct media_range_block *range_find_block(const struct media_range *range, uint64_t index);
static struct media_range_pin *range_find_pin(const struct media_range *range, uint64_t index);
static int range_item_has(const struct media_range_item *list, uint64_t index);
static void range_item_remove(struct media_range_item **list, uint64_t index);
static void range_item_free_all(struct media_range_item **list);
static int range_wanted_add(struct media_range *range, uint64_t index, int front);
static int range_pin_add(struct media_range *range, uint64_t index);
static void range_pin_release(struct media_range *range, uint64_t index);
static unsigned range_pin_count(const struct media_range *range);
static int range_copy_block(const struct media_range_block *block, uint64_t offset, unsigned char *out, size_t size);
static void range_trim(struct media_range *range, uint64_t keep_first, uint64_t keep_end);
static int range_read_locked(struct media_range *range, uint64_t offset, unsigned char *out, size_t size, uint64_t first_block, uint64_t count, unsigned char *pending);
static int range_begin_read(struct media_range *range, uint64_t offset, unsigned char *out, size_t size, uint64_t first_block, uint64_t count, unsigned char *pending, uint64_t *missing);
static int range_queue_ahead(struct media_range *range, uint64_t last_block);
static void range_release_pins(struct media_range *range, uint64_t first_block, uint64_t count, const unsigned char *pending);
static int range_parse_number(const char *value, size_t length, size_t *position, uint64_t *number);
static void range_skip_blanks(const char *value, size_t length, size_t *position);

/*
 * Makes an empty reader.
 *
 * It starts with the default read-ahead and no size, and refuses a budget
 * under two blocks (a read that spans two blocks must fit).
 */
int
media_range_create(
	size_t budget,
	void (*ring)(void *context),
	void *ring_context,
	struct media_range **range)
{
	struct media_range *made;
	int ready;
	int error;

	/* Refuses what cannot make a reader. */
	if (range == NULL)
		return EINVAL;
	*range = NULL;
	if (ring == NULL)
		return EINVAL;
	if (budget < (size_t)2U * MEDIA_RANGE_BLOCK)
		return EINVAL;

	/* The program's threads are needed for the mutex and the condition. */
	ready = wb_threads_ready();
	if (!ready)
		return ENOTSUP;

	/* The record. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The mutex that guards it. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The condition the waiting reads sleep on. */
	error = wb_cond_init(&made->arrived);
	if (error != 0) {
		wb_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* The settings: no size, nothing held or asked yet. */
	made->budget = budget;
	made->ahead = MEDIA_RANGE_AHEAD;
	made->ring = ring;
	made->ring_context = ring_context;

	/* Succeeded: the reader is made. */
	*range = made;
	return 0;
}

/*
 * Frees a reader and its blocks.
 */
void
media_range_destroy(
	struct media_range *range)
{
	struct media_range_block *block;
	struct media_range_block *next_block;
	struct media_range_pin *pin;
	struct media_range_pin *next_pin;

	/* Nothing to free. */
	if (range == NULL)
		return;

	/* The blocks held. */
	block = range->blocks;
	while (block != NULL) {
		next_block = block->next;
		free(block->bytes);
		free(block);
		block = next_block;
	}

	/* The pins left (none, when no read waits). */
	pin = range->pins;
	while (pin != NULL) {
		next_pin = pin->next;
		free(pin);
		pin = next_pin;
	}

	/* The lists of the blocks asked. */
	range_item_free_all(&range->wanted);
	range_item_free_all(&range->fetching);

	/* The mutex, the condition and the record. */
	wb_cond_destroy(&range->arrived);
	wb_mutex_destroy(&range->lock);
	free(range);
}

/*
 * Sets the resource's whole size, once.
 *
 * A size of zero, or of 2^63 and more, is no size of a resource.
 */
int
media_range_set_size(
	struct media_range *range,
	uint64_t size)
{
	int error;

	/* Refuses what is no size. */
	if (range == NULL)
		return EINVAL;
	if (size == 0U || size >= MEDIA_RANGE_LIMIT)
		return EINVAL;

	/* The size is kept the first time; the same size again is accepted. */
	error = 0;
	wb_mutex_lock(&range->lock);

	if (range->size == 0U)
		range->size = size;
	else if (range->size != size)
		error = EINVAL;

	wb_mutex_unlock(&range->lock);

	/* Refuses another size than the one kept. */
	if (error != 0)
		return error;

	/* Succeeded: the size is kept. */
	return 0;
}

/*
 * Reports the size set.
 *
 * Only the page's thread sets it, and the engine reads it after it was
 * set, so the page's thread reads it without the mutex.
 */
uint64_t
media_range_size(
	const struct media_range *range)
{
	/* A missing reader has no size. */
	if (range == NULL)
		return 0;

	/* The size set (0 before). */
	return range->size;
}

/*
 * Sets how many blocks are asked ahead of the reading.
 */
void
media_range_set_ahead(
	struct media_range *range,
	unsigned blocks)
{
	/* No reader, no setting. */
	if (range == NULL)
		return;

	/* More than the most is taken as the most. */
	if (blocks > MEDIA_RANGE_AHEAD_MAX)
		blocks = MEDIA_RANGE_AHEAD_MAX;

	/* The setting is read by the engine's thread. */
	wb_mutex_lock(&range->lock);

	range->ahead = blocks;

	wb_mutex_unlock(&range->lock);
}

/*
 * Reads bytes at an offset, waiting for the blocks it lacks.
 *
 * The bytes the cache holds are copied at once; the blocks it lacks are
 * pinned, asked of the page's thread (which is rung), and copied as they
 * come.
 */
int
media_range_read_at(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	struct media_range *range;
	unsigned char *pending;
	uint64_t first_block;
	uint64_t last_block;
	uint64_t count;
	size_t budget_blocks;
	int result;

	/* Nothing to read. */
	range = context;
	if (size == 0U)
		return 0;

	/* Refuses a read that has nowhere to go or runs past the largest offset. */
	if (range == NULL || data == NULL)
		return EINVAL;
	if (offset > UINT64_MAX - (uint64_t)size)
		return EINVAL;

	/* The blocks the read spans, which must fit the budget together. */
	first_block = offset / MEDIA_RANGE_BLOCK;
	last_block = (offset + (uint64_t)size - 1U) / MEDIA_RANGE_BLOCK;
	count = last_block - first_block + 1U;
	budget_blocks = range->budget / MEDIA_RANGE_BLOCK;
	if (count > (uint64_t)budget_blocks)
		return EFBIG;

	/* The record of which blocks this read still waits for. */
	pending = calloc((size_t)count, 1);
	if (pending == NULL)
		return EIO;

	/* The read, under the mutex. */
	wb_mutex_lock(&range->lock);

	result = range_read_locked(range, offset, data, size, first_block, count, pending);

	wb_mutex_unlock(&range->lock);

	/* The record was the read's own. */
	free(pending);

	/* Reports why the bytes could not be had. */
	if (result != 0)
		return result;

	/* Succeeded: the bytes are copied. */
	return 0;
}

/*
 * Asks for the blocks that hold some bytes, without waiting.
 *
 * At most a budget's worth of blocks is asked at once (more could not be
 * held together).
 */
int
media_range_want(
	struct media_range *range,
	uint64_t offset,
	uint64_t length)
{
	struct media_range_block *block;
	uint64_t first_block;
	uint64_t last_block;
	uint64_t last_byte;
	uint64_t index;
	uint64_t added;
	uint64_t limit;
	int error;

	/* No reader, nothing asked. */
	if (range == NULL)
		return EINVAL;

	/* At least the byte at the offset is meant. */
	if (length == 0U)
		length = 1U;

	/* The last byte asked, which does not run past the largest offset. */
	if (length - 1U > UINT64_MAX - offset)
		last_byte = UINT64_MAX;
	else
		last_byte = offset + (length - 1U);

	/* The blocks that hold the bytes, under the mutex. */
	error = 0;
	wb_mutex_lock(&range->lock);

	if (range->size != 0U && offset >= range->size) {
		/* An offset past the end of the resource. */
		error = EINVAL;
	} else {
		/* The bytes are clipped to the size once it is known. */
		if (range->size != 0U && last_byte >= range->size)
			last_byte = range->size - 1U;
		first_block = offset / MEDIA_RANGE_BLOCK;
		last_block = last_byte / MEDIA_RANGE_BLOCK;
		limit = (uint64_t)(range->budget / MEDIA_RANGE_BLOCK);

		/* Each block of them that is not held, asked or being fetched yet, in order. */
		added = 0;
		for (index = first_block;
		     index <= last_block && added < limit && error == 0;
		     index++) {
			block = range_find_block(range, index);
			if (block != NULL)
				continue;
			if (range_item_has(range->wanted, index))
				continue;
			if (range_item_has(range->fetching, index))
				continue;
			error = range_wanted_add(range, index, 0);
			added++;
		}
	}

	wb_mutex_unlock(&range->lock);

	/* Reports an offset past the size, or a lack of memory. */
	if (error != 0)
		return error;

	/* Succeeded: the blocks are asked. */
	return 0;
}

/*
 * Takes the next block to fetch.
 */
int
media_range_next(
	struct media_range *range,
	uint64_t *first,
	uint64_t *last)
{
	struct media_range_item *item;
	struct media_range_block *block;
	uint64_t start;
	uint64_t end;
	int found;

	/* Refuses a call without places for the answer. */
	if (range == NULL || first == NULL || last == NULL)
		return EINVAL;

	/* The first block asked that still needs fetching, under the mutex. */
	found = 0;
	wb_mutex_lock(&range->lock);

	while (!found && !range->stopped && range->wanted != NULL) {
		item = range->wanted;
		range->wanted = item->next;
		start = item->index * (uint64_t)MEDIA_RANGE_BLOCK;
		block = range_find_block(range, item->index);

		/* A block that came meanwhile, or one past the end, is not fetched. */
		if (block != NULL || (range->size != 0U && start >= range->size)) {
			free(item);
			continue;
		}

		/* The block is being fetched from now on; its node moves to that list. */
		item->next = range->fetching;
		range->fetching = item;
		found = 1;

		/* The block's last byte: the block's end, or the resource's when that is sooner. */
		end = start + MEDIA_RANGE_BLOCK;
		if (range->size != 0U && end > range->size)
			end = range->size;
		*first = start;
		*last = end - 1U;
	}

	wb_mutex_unlock(&range->lock);

	/* Reports that nothing is wanted. */
	if (!found)
		return ENOENT;

	/* Succeeded: a block to fetch is taken. */
	return 0;
}

/*
 * Delivers the body of a 206 answer.
 *
 * Each whole block of the body is stored; the block the answer was asked
 * for, when it did not come whole, is asked again.
 */
int
media_range_deliver(
	struct media_range *range,
	uint64_t first,
	const unsigned char *bytes,
	size_t length)
{
	struct media_range_block *block;
	struct media_range_block *held;
	struct media_range_pin *pin;
	uint64_t index;
	uint64_t first_index;
	uint64_t block_start;
	uint64_t block_end;
	uint64_t block_length;
	size_t position;
	int partial;
	int error;

	/* Refuses an answer that does not start at a block's start. */
	if (range == NULL)
		return EINVAL;
	if ((first % MEDIA_RANGE_BLOCK) != 0U)
		return EINVAL;
	if (length != 0U && bytes == NULL)
		return EINVAL;

	/* The blocks the body holds, under the mutex. */
	error = 0;
	partial = 0;
	first_index = first / MEDIA_RANGE_BLOCK;
	index = first_index;
	wb_mutex_lock(&range->lock);

	if (range->size != 0U && first >= range->size) {
		/* An answer past the end of the resource. */
		error = EINVAL;
	} else if (range->stopped) {
		/* Nothing is kept for a reader that was stopped. */
		range_item_remove(&range->fetching, first_index);
	} else {
		/* Each whole block of the body, in order. */
		position = 0;
		while (error == 0 && position < length) {
			block_start = index * (uint64_t)MEDIA_RANGE_BLOCK;
			block_end = block_start + MEDIA_RANGE_BLOCK;
			if (range->size != 0U && block_end > range->size)
				block_end = range->size;
			block_length = block_end - block_start;

			/* What is left of the body is part of a block only: it is dropped. */
			if ((uint64_t)(length - position) < block_length) {
				partial = 1;
				break;
			}

			/* A block held already is not replaced; either way it is no longer asked for. */
			held = range_find_block(range, index);
			range_item_remove(&range->wanted, index);
			range_item_remove(&range->fetching, index);
			if (held != NULL) {
				position += (size_t)block_length;
				index++;
				continue;
			}

			/* The block's own copy. */
			block = calloc(1, sizeof(*block));
			if (block != NULL) {
				block->bytes = malloc((size_t)block_length);
				if (block->bytes == NULL) {
					free(block);
					block = NULL;
				}
			}
			if (block == NULL) {
				/* The reads that wait for the block end with EIO. */
				pin = range_find_pin(range, index);
				if (pin != NULL)
					pin->failed = 1;
				error = ENOMEM;
				break;
			}

			/* The block is held, the newest of all. */
			memcpy(block->bytes, bytes + position, (size_t)block_length);
			block->index = index;
			block->length = (size_t)block_length;
			range->clock++;
			block->used = range->clock;
			block->next = range->blocks;
			range->blocks = block;
			range->bytes += block->length;
			position += (size_t)block_length;
			index++;
		}

		/* The block the answer was asked for is no longer being fetched. */
		range_item_remove(&range->fetching, first_index);

		/* The block the answer was asked for did not come whole: it is asked again, first when a read waits for it. */
		held = range_find_block(range, first_index);
		if (held == NULL && error == 0) {
			pin = range_find_pin(range, first_index);
			error = range_wanted_add(range, first_index, pin != NULL);
			if (error != 0 && pin != NULL)
				pin->failed = 1;
		}

		/* The block the body ended in, when it came in part, is asked again unless it is already asked or being fetched. */
		held = range_find_block(range, index);
		if (partial && error == 0 && index != first_index && held == NULL) {
			if (!range_item_has(range->fetching, index)) {
				pin = range_find_pin(range, index);
				error = range_wanted_add(range, index, pin != NULL);
				if (error != 0 && pin != NULL)
					pin->failed = 1;
			}
		}

		/* The blocks the cache holds beyond its budget go, the least recently read first. */
		range_trim(range, first_index, index);
	}

	/* The reads that wait look again. */
	wb_cond_broadcast(&range->arrived);

	wb_mutex_unlock(&range->lock);

	/* Reports a body past the size, or a lack of memory. */
	if (error != 0)
		return error;

	/* Succeeded: the whole blocks of the body are held. */
	return 0;
}

/*
 * Tells that the fetch of a block failed.
 */
void
media_range_fail(
	struct media_range *range,
	uint64_t first)
{
	struct media_range_pin *pin;
	uint64_t index;

	/* No reader, no reads to tell. */
	if (range == NULL)
		return;

	/* The block is no longer being fetched; the reads that wait for it end. */
	index = first / MEDIA_RANGE_BLOCK;
	wb_mutex_lock(&range->lock);

	range_item_remove(&range->fetching, index);
	pin = range_find_pin(range, index);
	if (pin != NULL)
		pin->failed = 1;
	wb_cond_broadcast(&range->arrived);

	wb_mutex_unlock(&range->lock);
}

/*
 * Stops the reader.
 */
void
media_range_stop(
	struct media_range *range)
{
	/* No reader, nothing to stop. */
	if (range == NULL)
		return;

	/* Nothing more is asked, and the reads that wait end. */
	wb_mutex_lock(&range->lock);

	range->stopped = 1;
	range_item_free_all(&range->wanted);
	wb_cond_broadcast(&range->arrived);

	wb_mutex_unlock(&range->lock);
}

/*
 * Reports the bytes the cache holds.
 *
 * The mutex is taken through the const record: it guards the count and
 * does not change what the reader stands for.
 */
size_t
media_range_bytes(
	const struct media_range *range)
{
	struct media_range *guarded;
	size_t bytes;

	/* No reader holds nothing. */
	if (range == NULL)
		return 0;

	/* The count, under the mutex. */
	guarded = (struct media_range *)range;
	wb_mutex_lock(&guarded->lock);

	bytes = range->bytes;

	wb_mutex_unlock(&guarded->lock);

	/* The bytes held now. */
	return bytes;
}

/*
 * Reads a Content-Range header's value.
 */
int
media_range_parse_content_range(
	const char *value,
	size_t length,
	uint64_t *first,
	uint64_t *last,
	uint64_t *total)
{
	static const char unit[] = "bytes";
	size_t position;
	size_t index;
	uint64_t first_number;
	uint64_t last_number;
	uint64_t total_number;
	char letter;
	int unknown_total;
	int error;

	/* Refuses a call without a value or places for the answer. */
	if (value == NULL || first == NULL || last == NULL || total == NULL)
		return EINVAL;

	/* The unit, "bytes" in any case. */
	position = 0;
	range_skip_blanks(value, length, &position);
	for (index = 0;
	     index < sizeof(unit) - 1U;
	     index++) {
		if (position >= length)
			return EINVAL;
		letter = value[position];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		if (letter != unit[index])
			return EINVAL;
		position++;
	}

	/* At least one blank separates the unit from the range. */
	if (position >= length || (value[position] != ' ' && value[position] != '\t'))
		return EINVAL;
	range_skip_blanks(value, length, &position);

	/* The first byte, a hyphen, the last byte. */
	error = range_parse_number(value, length, &position, &first_number);
	if (error != 0)
		return EINVAL;
	range_skip_blanks(value, length, &position);
	if (position >= length || value[position] != '-')
		return EINVAL;
	position++;
	range_skip_blanks(value, length, &position);
	error = range_parse_number(value, length, &position, &last_number);
	if (error != 0)
		return EINVAL;

	/* A slash, then the total or an asterisk. */
	range_skip_blanks(value, length, &position);
	if (position >= length || value[position] != '/')
		return EINVAL;
	position++;
	range_skip_blanks(value, length, &position);
	unknown_total = 0;
	total_number = 0;
	if (position < length && value[position] == '*') {
		unknown_total = 1;
		position++;
	} else {
		error = range_parse_number(value, length, &position, &total_number);
		if (error != 0)
			return EINVAL;
	}

	/* Nothing but blanks follows. */
	range_skip_blanks(value, length, &position);
	if (position != length)
		return EINVAL;

	/* The range runs forward, and lies inside a known total. */
	if (last_number < first_number)
		return EINVAL;
	if (!unknown_total && last_number >= total_number)
		return EINVAL;

	/* The range is read; the total may be unknown. */
	*first = first_number;
	*last = last_number;
	*total = total_number;
	if (unknown_total)
		return ENOENT;

	/* Succeeded: the range and the total are read. */
	return 0;
}

/*
 * Writes the header lines of a range request.
 */
int
media_range_request_headers(
	uint64_t first,
	uint64_t last,
	const char *validator,
	char *out,
	size_t size)
{
	size_t written;
	size_t index;
	int count;

	/* Refuses a range that runs backward. */
	if (last < first)
		return EINVAL;

	/* An empty validator is none; a weak one, or one that holds a line break, is refused. */
	if (validator != NULL && validator[0] == '\0')
		validator = NULL;
	if (validator != NULL) {
		if (validator[0] == 'W' && validator[1] == '/')
			return EINVAL;
		for (index = 0;
		     validator[index] != '\0';
		     index++) {
			if (validator[index] == '\r' || validator[index] == '\n')
				return EINVAL;
		}
	}

	/* Without a place to write, the text cannot be held. */
	if (out == NULL || size == 0U)
		return ENOBUFS;

	/* The range and the identity coding. */
	count = snprintf(out, size, "Range: bytes=%llu-%llu\r\nAccept-Encoding: identity\r\n",
	    (unsigned long long)first, (unsigned long long)last);
	if (count < 0 || (size_t)count >= size) {
		out[0] = '\0';
		return ENOBUFS;
	}
	written = (size_t)count;

	/* The validator the range is conditional on, when there is one. */
	if (validator != NULL) {
		count = snprintf(out + written, size - written, "If-Range: %s\r\n", validator);
		if (count < 0 || (size_t)count >= size - written) {
			out[0] = '\0';
			return ENOBUFS;
		}
	}

	/* Succeeded: the lines are written. */
	return 0;
}

/* Finds the block held with an index, or NULL. */
static struct media_range_block *
range_find_block(
	const struct media_range *range,
	uint64_t index)
{
	struct media_range_block *block;

	/* Each block held. */
	for (block = range->blocks;
	     block != NULL;
	     block = block->next) {
		if (block->index == index)
			return block;
	}

	/* Not held. */
	return NULL;
}

/* Finds the pin of an index, or NULL. */
static struct media_range_pin *
range_find_pin(
	const struct media_range *range,
	uint64_t index)
{
	struct media_range_pin *pin;

	/* Each pin. */
	for (pin = range->pins;
	     pin != NULL;
	     pin = pin->next) {
		if (pin->index == index)
			return pin;
	}

	/* No read waits for the index. */
	return NULL;
}

/* Tells whether a list of indexes holds one. */
static int
range_item_has(
	const struct media_range_item *list,
	uint64_t index)
{
	const struct media_range_item *item;

	/* Each index of the list. */
	for (item = list;
	     item != NULL;
	     item = item->next) {
		if (item->index == index)
			return 1;
	}

	/* Not in the list. */
	return 0;
}

/* Takes an index out of a list of indexes (nothing when it is not there). */
static void
range_item_remove(
	struct media_range_item **list,
	uint64_t index)
{
	struct media_range_item **link;
	struct media_range_item *item;

	/* The node that holds it, found through the link that points to it. */
	link = list;
	while (*link != NULL) {
		item = *link;
		if (item->index == index) {
			*link = item->next;
			free(item);
			return;
		}
		link = &item->next;
	}
}

/* Frees every node of a list of indexes. */
static void
range_item_free_all(
	struct media_range_item **list)
{
	struct media_range_item *item;
	struct media_range_item *next;

	/* Each node. */
	item = *list;
	while (item != NULL) {
		next = item->next;
		free(item);
		item = next;
	}
	*list = NULL;
}

/*
 * Asks for a block: at the head of the wanted list (a read waits for it)
 * or after the last; an index asked already moves to the head, or stays.
 * Returns 0, or ENOMEM.
 */
static int
range_wanted_add(
	struct media_range *range,
	uint64_t index,
	int front)
{
	struct media_range_item **link;
	struct media_range_item *item;
	int has;

	/* An index asked already is moved to the head when a read waits for it, and otherwise stays. */
	has = range_item_has(range->wanted, index);
	if (has && !front)
		return 0;
	if (has)
		range_item_remove(&range->wanted, index);

	/* The node. */
	item = calloc(1, sizeof(*item));
	if (item == NULL)
		return ENOMEM;
	item->index = index;

	/* At the head, or after the last. */
	if (front) {
		item->next = range->wanted;
		range->wanted = item;
	} else {
		link = &range->wanted;
		while (*link != NULL)
			link = &(*link)->next;
		*link = item;
	}

	/* Succeeded: the block is asked. */
	return 0;
}

/*
 * Pins an index for a read that waits for it (a failure noted before is
 * forgotten: the read asks again).  Returns 0, or ENOMEM.
 */
static int
range_pin_add(
	struct media_range *range,
	uint64_t index)
{
	struct media_range_pin *pin;

	/* An index other reads wait for already has its pin. */
	pin = range_find_pin(range, index);
	if (pin != NULL) {
		pin->count++;
		pin->failed = 0;
		return 0;
	}

	/* A new pin. */
	pin = calloc(1, sizeof(*pin));
	if (pin == NULL)
		return ENOMEM;
	pin->index = index;
	pin->count = 1;
	pin->next = range->pins;
	range->pins = pin;

	/* Succeeded: the index is pinned. */
	return 0;
}

/* Lets go of a read's pin on an index; the last one frees the pin. */
static void
range_pin_release(
	struct media_range *range,
	uint64_t index)
{
	struct media_range_pin **link;
	struct media_range_pin *pin;

	/* The pin of the index, found through the link that points to it. */
	link = &range->pins;
	while (*link != NULL) {
		pin = *link;
		if (pin->index == index) {
			pin->count--;
			if (pin->count == 0U) {
				*link = pin->next;
				free(pin);
			}
			return;
		}
		link = &pin->next;
	}
}

/* Counts the indexes pinned (the blocks the waiting reads still need). */
static unsigned
range_pin_count(
	const struct media_range *range)
{
	const struct media_range_pin *pin;
	unsigned count;

	/* Each pin. */
	count = 0;
	for (pin = range->pins;
	     pin != NULL;
	     pin = pin->next)
		count++;

	/* The pins now. */
	return count;
}

/*
 * Copies the part of a read that lies in a block (the read is of size
 * bytes at offset, into out).  Returns 0, or EIO when the block does not
 * hold what the read needs of it.
 */
static int
range_copy_block(
	const struct media_range_block *block,
	uint64_t offset,
	unsigned char *out,
	size_t size)
{
	uint64_t block_start;
	uint64_t block_end;
	uint64_t read_end;
	uint64_t from;
	uint64_t to;

	/* The part of the read that is in the block. */
	block_start = block->index * (uint64_t)MEDIA_RANGE_BLOCK;
	block_end = block_start + (uint64_t)block->length;
	read_end = offset + (uint64_t)size;
	from = offset;
	if (block_start > from)
		from = block_start;
	to = read_end;
	if (block_end < to)
		to = block_end;
	if (to <= from)
		return EIO;

	/* The bytes. */
	memcpy(out + (from - offset), block->bytes + (from - block_start), (size_t)(to - from));

	/* Succeeded: the part is copied. */
	return 0;
}

/*
 * Lets blocks go until the cache is within its budget, the least recently
 * read first, but never one a waiting read pins or one of the blocks just
 * delivered (the indexes keep_first up to keep_end); what cannot go stays.
 */
static void
range_trim(
	struct media_range *range,
	uint64_t keep_first,
	uint64_t keep_end)
{
	struct media_range_block **link;
	struct media_range_block **oldest;
	struct media_range_block *block;
	struct media_range_pin *pin;

	/* One block at a time while the cache is over its budget. */
	while (range->bytes > range->budget) {
		oldest = NULL;
		for (link = &range->blocks;
		     *link != NULL;
		     link = &(*link)->next) {
			block = *link;
			if (block->index >= keep_first && block->index < keep_end)
				continue;
			pin = range_find_pin(range, block->index);
			if (pin != NULL)
				continue;
			if (oldest == NULL || block->used < (*oldest)->used)
				oldest = link;
		}

		/* Every block left is kept: the cache stays over its budget. */
		if (oldest == NULL)
			return;

		/* The block goes. */
		block = *oldest;
		*oldest = block->next;
		range->bytes -= block->length;
		free(block->bytes);
		free(block);
	}
}

/*
 * Reads with the mutex held (it is let go while waiting, and while the
 * page is rung).  pending holds one byte per block of the read, set for
 * those the read still waits for.
 */
static int
range_read_locked(
	struct media_range *range,
	uint64_t offset,
	unsigned char *out,
	size_t size,
	uint64_t first_block,
	uint64_t count,
	unsigned char *pending)
{
	struct media_range_block *block;
	struct media_range_pin *pin;
	uint64_t missing;
	uint64_t i;
	uint64_t index;
	int ring_needed;
	int added;
	int result;
	int error;

	/* Refuses a stopped reader, a size not set, and bytes past the end. */
	if (range->stopped)
		return ECANCELED;
	if (range->size == 0U)
		return EINVAL;
	if (offset > range->size || (uint64_t)size > range->size - offset)
		return EINVAL;

	/* Copies the blocks held, and pins the blocks lacking. */
	missing = 0;
	error = range_begin_read(range, offset, out, size, first_block, count, pending, &missing);
	if (error != 0) {
		range_release_pins(range, first_block, count, pending);
		return error;
	}

	/* The lacking blocks are asked, the first of the read at the head of the list. */
	ring_needed = 0;
	for (i = count;
	     i > 0U;
	     i--) {
		if (!pending[i - 1U])
			continue;
		index = first_block + (i - 1U);
		if (range_item_has(range->fetching, index))
			continue;
		error = range_wanted_add(range, index, 1);
		if (error != 0) {
			range_release_pins(range, first_block, count, pending);
			return EIO;
		}
		ring_needed = 1;
	}

	/* The blocks after the read are asked when it ends in the second half of its last block. */
	if ((offset + (uint64_t)size - 1U) % MEDIA_RANGE_BLOCK >= MEDIA_RANGE_BLOCK / 2U) {
		added = range_queue_ahead(range, first_block + (count - 1U));
		if (added < 0) {
			range_release_pins(range, first_block, count, pending);
			return EIO;
		}
		if (added > 0)
			ring_needed = 1;
	}

	/* The page's thread is told of the blocks asked, without the mutex held. */
	if (ring_needed) {
		wb_mutex_unlock(&range->lock);

		range->ring(range->ring_context);

		wb_mutex_lock(&range->lock);
	}

	/* Waits for the blocks lacking, copying each as it comes. */
	result = 0;
	while (result == 0 && missing > 0U) {
		if (range->stopped) {
			result = ECANCELED;
			break;
		}

		/* The blocks that came are copied, and their pins let go. */
		for (i = 0;
		     i < count;
		     i++) {
			if (!pending[i])
				continue;
			index = first_block + i;
			block = range_find_block(range, index);
			if (block == NULL)
				continue;
			error = range_copy_block(block, offset, out, size);
			if (error != 0) {
				result = error;
				break;
			}
			range->clock++;
			block->used = range->clock;
			pending[i] = 0;
			missing--;
			range_pin_release(range, index);
		}
		if (result != 0 || missing == 0U)
			break;

		/* A block whose fetch failed ends the read. */
		for (i = 0;
		     i < count;
		     i++) {
			if (!pending[i])
				continue;
			pin = range_find_pin(range, first_block + i);
			if (pin != NULL && pin->failed)
				result = EIO;
		}
		if (result != 0)
			break;

		/* Sleeps until a block comes, looking now and then whether the reader was stopped. */
		wb_cond_wait_for(&range->arrived, &range->lock, MEDIA_RANGE_WAIT_MS);
	}

	/* The pins of the blocks not copied (an ended read) are let go. */
	range_release_pins(range, first_block, count, pending);

	/* Reports why the bytes could not be had. */
	if (result != 0)
		return result;

	/* Succeeded: every block is copied. */
	return 0;
}

/*
 * Copies the blocks of a read that are held, and pins the others (the
 * indexes marked in pending, counted in *missing).  Returns 0, ENOMEM, or
 * EIO.
 */
static int
range_begin_read(
	struct media_range *range,
	uint64_t offset,
	unsigned char *out,
	size_t size,
	uint64_t first_block,
	uint64_t count,
	unsigned char *pending,
	uint64_t *missing)
{
	struct media_range_block *block;
	uint64_t i;
	int error;

	/* Each block of the read. */
	for (i = 0;
	     i < count;
	     i++) {
		block = range_find_block(range, first_block + i);
		if (block != NULL) {
			error = range_copy_block(block, offset, out, size);
			if (error != 0)
				return error;
			range->clock++;
			block->used = range->clock;
			continue;
		}

		/* A block lacking is pinned, so that it stays once it came. */
		error = range_pin_add(range, first_block + i);
		if (error != 0)
			return error;
		pending[i] = 1;
		(*missing)++;
	}

	/* Succeeded: the blocks held are copied and the others pinned. */
	return 0;
}

/*
 * Asks for the blocks after the last block of a read, as many as the
 * read-ahead says and the budget leaves beside the blocks pinned.  Returns
 * how many were asked, or -1 when memory ran out.
 */
static int
range_queue_ahead(
	struct media_range *range,
	uint64_t last_block)
{
	struct media_range_block *block;
	unsigned pinned;
	unsigned room;
	unsigned limit;
	unsigned added;
	unsigned step;
	uint64_t index;
	size_t budget_blocks;
	int error;

	/* No read-ahead, no blocks. */
	if (range->ahead == 0U)
		return 0;

	/* What the budget leaves beside the blocks the waiting reads pin. */
	budget_blocks = range->budget / MEDIA_RANGE_BLOCK;
	pinned = range_pin_count(range);
	room = 0;
	if ((size_t)pinned < budget_blocks)
		room = (unsigned)(budget_blocks - (size_t)pinned);
	limit = range->ahead;
	if (room < limit)
		limit = room;

	/* The blocks after the last one, up to the end of the resource, that are not held or asked yet. */
	added = 0;
	for (step = 1;
	     step <= range->ahead && added < limit;
	     step++) {
		index = last_block + step;
		if (index * (uint64_t)MEDIA_RANGE_BLOCK >= range->size)
			break;
		block = range_find_block(range, index);
		if (block != NULL)
			continue;
		if (range_item_has(range->wanted, index))
			continue;
		if (range_item_has(range->fetching, index))
			continue;
		error = range_wanted_add(range, index, 0);
		if (error != 0)
			return -1;
		added++;
	}

	/* How many blocks were asked. */
	return (int)added;
}

/* Lets go of the pins of the blocks a read still waits for. */
static void
range_release_pins(
	struct media_range *range,
	uint64_t first_block,
	uint64_t count,
	const unsigned char *pending)
{
	uint64_t i;

	/* Each block marked as still waited for. */
	for (i = 0;
	     i < count;
	     i++) {
		if (pending[i])
			range_pin_release(range, first_block + i);
	}
}

/* Reads a run of decimal digits at a position into a number below 2^63; EINVAL for none or more. */
static int
range_parse_number(
	const char *value,
	size_t length,
	size_t *position,
	uint64_t *number)
{
	uint64_t result;
	unsigned digit;
	size_t start;

	/* The digits. */
	start = *position;
	result = 0;
	while (*position < length && value[*position] >= '0' && value[*position] <= '9') {
		digit = (unsigned)(value[*position] - '0');

		/* A number of 2^63 or more is not a size. */
		if (result > (MEDIA_RANGE_LIMIT - 1U - digit) / 10U)
			return EINVAL;
		result = result * 10U + digit;
		(*position)++;
	}

	/* A number has at least one digit. */
	if (*position == start)
		return EINVAL;

	/* Succeeded: the number is read. */
	*number = result;
	return 0;
}

/* Moves a position past spaces and tabs. */
static void
range_skip_blanks(
	const char *value,
	size_t length,
	size_t *position)
{
	/* The blanks. */
	while (*position < length && (value[*position] == ' ' || value[*position] == '\t'))
		(*position)++;
}
