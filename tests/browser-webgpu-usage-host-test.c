/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the record of how WebGPU's buffers and textures are used
 * (libbrowser/webgpu/usage.c) linked alone: which uses can be together in a
 * scope, what a refusal reports, which barriers entering a scope lists and
 * how they are joined, and that a large texture in one state is handled
 * without a record for each part.
 *
 * The expected answers below are written by hand from the rules of the
 * uses, not taken from a run of the code.
 */

#include "webgpu/usage.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The number of single uses. */
#define USE_COUNT	13U

/* A resource of the test: a field of its own, then what the record needs to find in it. */
struct resource {
	unsigned tag;
	struct webgpu_track track;
};

/* The checks that failed, the allocations made, and the allocation that is to fail next (0 for none). */
static int failures;
static long allocations;
static long allocation_countdown;

/* The scope and the barriers the checks share, and what the last refusal reported. */
static struct webgpu_scope *scope;
static struct wb_vector barriers;
static struct webgpu_conflict last_conflict;

/* The single uses, in the order of their bits. */
static const uint16_t all_uses[USE_COUNT] = {
	WEBGPU_USE_COPY_SRC,
	WEBGPU_USE_INDEX,
	WEBGPU_USE_VERTEX,
	WEBGPU_USE_INDIRECT,
	WEBGPU_USE_UNIFORM,
	WEBGPU_USE_STORAGE_READ,
	WEBGPU_USE_SAMPLED,
	WEBGPU_USE_DEPTH_READ,
	WEBGPU_USE_COPY_DST,
	WEBGPU_USE_STORAGE,
	WEBGPU_USE_STORAGE_WRITE,
	WEBGPU_USE_STORAGE_BOTH,
	WEBGPU_USE_ATTACHMENT
};

/*
 * Which use (the column) can join which use (the row) on one part, in the
 * order of all_uses: the eight reads join each other; the storage writes
 * join only themselves; the copy destination and the attachment join none.
 */
static const char *const joins_table[USE_COUNT] = {
	"1111111100000",
	"1111111100000",
	"1111111100000",
	"1111111100000",
	"1111111100000",
	"1111111100000",
	"1111111100000",
	"1111111100000",
	"0000000000000",
	"0000000001000",
	"0000000000100",
	"0000000000010",
	"0000000000000"
};

static void check(const char *label, int condition);
static struct webgpu_track *track_of(void *resource);
static void make_buffer(struct resource *resource);
static void make_texture(struct resource *resource, uint32_t levels, uint32_t layers, uint32_t aspects);
static struct webgpu_range box(uint32_t base_level, uint32_t levels, uint32_t base_layer, uint32_t layers, uint32_t aspects);
static struct webgpu_range whole_of(const struct resource *resource);
static int add(struct resource *resource, struct webgpu_range range, uint16_t use);
static int enter(void);
static long single(struct resource *resource, struct webgpu_range range, uint16_t use);
static int barrier_is(size_t index, const struct resource *resource, struct webgpu_range range, uint16_t before, uint16_t after);
static uint16_t state_of(const struct resource *resource, uint32_t aspect, uint32_t level, uint32_t layer);
static void check_lists(void);
static void check_together(void);
static void check_same_write(void);
static void check_refusal(void);
static void check_parts(void);
static void check_new_record(void);
static void check_enter(void);
static void check_needed(void);
static void check_reads(void);
static void check_write_again(void);
static void check_joined(void);
static void check_large(void);
static void check_matrix(void);

void *webgpu_test_malloc(size_t size);
void *webgpu_test_calloc(size_t count, size_t size);
void *webgpu_test_realloc(void *pointer, size_t size);

int
main(void)
{
	int error;

	/* The scope and the barrier list every check uses. */
	wb_vector_init(&barriers, sizeof(struct webgpu_barrier));
	error = webgpu_scope_create(&scope);
	check("a scope is made", error == 0);
	if (error != 0) {
		printf("browser-webgpu-usage-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Each rule in turn. */
	check_lists();
	check_together();
	check_same_write();
	check_refusal();
	check_parts();
	check_new_record();
	check_enter();
	check_needed();
	check_reads();
	check_write_again();
	check_joined();
	check_large();
	check_matrix();

	/* Frees what the checks shared, so that the leak check sees only real leaks. */
	webgpu_scope_free(scope);
	wb_vector_release(&barriers);

	/* Reports the outcome. */
	if (failures != 0) {
		printf("browser-webgpu-usage-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("browser-webgpu-usage-host-test: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* The test's allocator: fails the allocation the countdown reaches. */
void *
webgpu_test_malloc(
	size_t size)
{
	/* Counts the request and fails it when it is the chosen one. */
	allocations++;
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Passes the request on. */
	return malloc(size);
}

/* The test's calloc, as webgpu_test_malloc. */
void *
webgpu_test_calloc(
	size_t count,
	size_t size)
{
	/* Counts the request and fails it when it is the chosen one. */
	allocations++;
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Passes the request on. */
	return calloc(count, size);
}

/* The test's realloc, as webgpu_test_malloc. */
void *
webgpu_test_realloc(
	void *pointer,
	size_t size)
{
	/* Counts the request and fails it when it is the chosen one. */
	allocations++;
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Passes the request on. */
	return realloc(pointer, size);
}

/* Counts a check and prints the ones that fail. */
static void
check(
	const char *label,
	int condition)
{
	/* A check that does not hold is counted. */
	if (condition == 0) {
		printf("FAIL %s\n", label);
		failures++;
		return;
	}

	printf("ok %s\n", label);
}

/* Finds the record of a resource of the test. */
static struct webgpu_track *
track_of(
	void *resource)
{
	struct resource *found;

	/* The record is the resource's own. */
	found = resource;
	return &found->track;
}

/* Makes a buffer: one part. */
static void
make_buffer(
	struct resource *resource)
{
	struct webgpu_shape shape;

	/* A buffer is one level, one layer and one aspect. */
	shape.levels = 1U;
	shape.layers = 1U;
	shape.aspects = 1U;
	shape.texture = 0;
	resource->tag = 0U;
	webgpu_track_init(&resource->track, &shape);
}

/* Makes a texture of the given size. */
static void
make_texture(
	struct resource *resource,
	uint32_t levels,
	uint32_t layers,
	uint32_t aspects)
{
	struct webgpu_shape shape;

	/* A texture has as many parts as the product of the three. */
	shape.levels = levels;
	shape.layers = layers;
	shape.aspects = aspects;
	shape.texture = 1;
	resource->tag = 1U;
	webgpu_track_init(&resource->track, &shape);
}

/* Makes a box of parts. */
static struct webgpu_range
box(
	uint32_t base_level,
	uint32_t levels,
	uint32_t base_layer,
	uint32_t layers,
	uint32_t aspects)
{
	struct webgpu_range range;

	/* The box as given. */
	range.base_level = base_level;
	range.levels = levels;
	range.base_layer = base_layer;
	range.layers = layers;
	range.aspects = aspects;

	/* Reports the box. */
	return range;
}

/* Makes the box of every part of a resource. */
static struct webgpu_range
whole_of(
	const struct resource *resource)
{
	struct webgpu_range range;
	uint32_t aspects;

	/* Both aspects' bits, or the one. */
	aspects = 1U;
	if (resource->track.shape.aspects == 2U)
		aspects = 3U;

	/* Reports the box of everything. */
	range = box(0U, resource->track.shape.levels, 0U, resource->track.shape.layers, aspects);
	return range;
}

/* Records one use in the shared scope. */
static int
add(
	struct resource *resource,
	struct webgpu_range range,
	uint16_t use)
{
	int error;

	/* Records the use and keeps what a refusal reports. */
	memset(&last_conflict, 0, sizeof(last_conflict));
	error = webgpu_scope_add(scope, resource, &resource->track.shape, &range, use, &last_conflict);

	/* Reports the outcome of the call. */
	return error;
}

/* Enters the shared scope into an empty barrier list. */
static int
enter(void)
{
	int error;

	/* Lists the barriers of this scope only. */
	wb_vector_clear(&barriers);
	error = webgpu_scope_enter(scope, track_of, &barriers);

	/* Reports the outcome of the call. */
	return error;
}

/* Enters a scope of one use, and reports how many barriers it listed, or -1 when something failed. */
static long
single(
	struct resource *resource,
	struct webgpu_range range,
	uint16_t use)
{
	int error;

	/* The scope holds just this use. */
	webgpu_scope_clear(scope);
	error = add(resource, range, use);
	if (error != 0)
		return -1;

	/* Enters it. */
	error = enter();
	if (error != 0)
		return -1;

	/* Reports the number of barriers. */
	return (long)barriers.count;
}

/* Reports whether the barrier at a number is exactly the one given. */
static int
barrier_is(
	size_t index,
	const struct resource *resource,
	struct webgpu_range range,
	uint16_t before,
	uint16_t after)
{
	const struct webgpu_barrier *barrier;

	/* There is no such barrier. */
	if (index >= barriers.count)
		return 0;

	/* Each field in turn. */
	barrier = wb_vector_at(&barriers, index);
	if (barrier->resource != resource)
		return 0;
	if (barrier->range.base_level != range.base_level)
		return 0;
	if (barrier->range.levels != range.levels)
		return 0;
	if (barrier->range.base_layer != range.base_layer)
		return 0;
	if (barrier->range.layers != range.layers)
		return 0;
	if (barrier->range.aspects != range.aspects)
		return 0;
	if (barrier->before != before)
		return 0;
	if (barrier->after != after)
		return 0;

	/* Every field is as given. */
	return 1;
}

/* Reads the recorded use of one part. */
static uint16_t
state_of(
	const struct resource *resource,
	uint32_t aspect,
	uint32_t level,
	uint32_t layer)
{
	const struct webgpu_track *track;
	size_t part;

	/* One state for every part. */
	track = &resource->track;
	if (track->parts == NULL)
		return track->whole;

	/* The part of its own, by [aspect][level][layer]. */
	part = ((size_t)aspect * track->shape.levels + level) * track->shape.layers + layer;
	return track->parts[part];
}

/* The reads and the writes of buffers and textures, and their names. */
static void
check_lists(void)
{
	const char *name;
	const char *other;
	unsigned reads;
	unsigned writes;
	size_t index;
	size_t previous;
	int sorted;
	int named;

	/* A buffer's reads are reads and its writes are writes. */
	reads = WEBGPU_USE_INDEX | WEBGPU_USE_VERTEX | WEBGPU_USE_INDIRECT | WEBGPU_USE_UNIFORM | WEBGPU_USE_STORAGE_READ | WEBGPU_USE_COPY_SRC;
	writes = WEBGPU_USE_STORAGE | WEBGPU_USE_COPY_DST;
	check("row 1: buffer reads and writes", (WEBGPU_USE_READS & reads) == reads && (WEBGPU_USE_WRITES & writes) == writes);

	/* The same for a texture's. */
	reads = WEBGPU_USE_SAMPLED | WEBGPU_USE_STORAGE_READ | WEBGPU_USE_DEPTH_READ | WEBGPU_USE_COPY_SRC;
	writes = WEBGPU_USE_STORAGE_WRITE | WEBGPU_USE_STORAGE_BOTH | WEBGPU_USE_ATTACHMENT | WEBGPU_USE_COPY_DST;
	check("row 2: texture reads and writes", (WEBGPU_USE_READS & reads) == reads && (WEBGPU_USE_WRITES & writes) == writes);

	/* Each single use is a read or a write, never both. */
	sorted = 1;
	for (index = 0; index < USE_COUNT; index++) {
		if ((all_uses[index] & WEBGPU_USE_READS) != 0 && (all_uses[index] & WEBGPU_USE_WRITES) != 0)
			sorted = 0;
		if ((all_uses[index] & (WEBGPU_USE_READS | WEBGPU_USE_WRITES)) == 0)
			sorted = 0;
	}
	check("every use is a read or a write", sorted != 0);

	/* Every use has a name of its own. */
	named = 1;
	for (index = 0; index < USE_COUNT; index++) {
		name = webgpu_use_name(all_uses[index]);
		for (previous = 0; previous < index; previous++) {
			other = webgpu_use_name(all_uses[previous]);
			if (strcmp(name, other) == 0)
				named = 0;
		}
	}
	name = webgpu_use_name(WEBGPU_USE_NONE);
	check("use names", named != 0 && strcmp(name, "none") == 0);
	name = webgpu_use_name(WEBGPU_USE_STORAGE_WRITE);
	check("name of storage-write", strcmp(name, "storage-write") == 0);
}

/* Reads join each other; a write joins no read and no other write. */
static void
check_together(void)
{
	struct resource buffer;
	uint32_t count;
	size_t index;
	int together;
	int error;

	/* All eight reads on one buffer. */
	make_buffer(&buffer);
	webgpu_scope_clear(scope);
	together = 1;
	for (index = 0; index < 8U; index++) {
		error = add(&buffer, whole_of(&buffer), all_uses[index]);
		if (error != 0)
			together = 0;
	}
	count = webgpu_scope_count(scope);
	check("row 3: all reads together", together != 0 && count == 1U);

	/* A write after a read. */
	error = add(&buffer, whole_of(&buffer), WEBGPU_USE_STORAGE);
	check("row 3: a write does not join reads", error == EINVAL);

	/* A read after a write. */
	webgpu_scope_clear(scope);
	error = add(&buffer, whole_of(&buffer), WEBGPU_USE_COPY_DST);
	check("row 3: a write alone", error == 0);
	error = add(&buffer, whole_of(&buffer), WEBGPU_USE_VERTEX);
	check("row 3: a read does not join a write", error == EINVAL);

	/* Two different writes. */
	webgpu_scope_clear(scope);
	error = add(&buffer, whole_of(&buffer), WEBGPU_USE_STORAGE);
	check("row 3: the first of two writes", error == 0);
	error = add(&buffer, whole_of(&buffer), WEBGPU_USE_STORAGE_WRITE);
	check("row 3: two different writes", error == EINVAL);

	webgpu_track_release(&buffer.track);
}

/* The storage writes may be repeated; the copy destination and the attachment may not. */
static void
check_same_write(void)
{
	static const uint16_t writes[5] = {
		WEBGPU_USE_STORAGE,
		WEBGPU_USE_STORAGE_WRITE,
		WEBGPU_USE_STORAGE_BOTH,
		WEBGPU_USE_ATTACHMENT,
		WEBGPU_USE_COPY_DST
	};
	static const int repeats[5] = {0, 0, 0, EINVAL, EINVAL};
	static const char *const labels[5] = {
		"row 4: storage twice",
		"row 4: write-only storage twice",
		"row 4: read-write storage twice",
		"row 4: attachment twice is refused",
		"row 4: copy destination twice is refused"
	};
	struct resource texture;
	size_t index;
	int first;
	int second;

	/* Each write twice on the same part. */
	make_texture(&texture, 1U, 1U, 1U);
	for (index = 0; index < 5U; index++) {
		webgpu_scope_clear(scope);
		first = add(&texture, whole_of(&texture), writes[index]);
		second = add(&texture, whole_of(&texture), writes[index]);
		check(labels[index], first == 0 && second == repeats[index]);
	}

	webgpu_track_release(&texture.track);
}

/* A refusal names the part and the two uses, records nothing of the call, and leaves the scope usable. */
static void
check_refusal(void)
{
	struct resource texture;
	struct resource buffer;
	uint32_t count;
	void *first;
	void *second;
	int failed;
	int error;

	/* One part is written. */
	make_texture(&texture, 4U, 3U, 2U);
	make_buffer(&buffer);
	webgpu_scope_clear(scope);
	error = add(&texture, box(2U, 1U, 1U, 1U, 2U), WEBGPU_USE_STORAGE_WRITE);
	failed = webgpu_scope_failed(scope);
	check("row 5: a part is written", error == 0 && failed == 0);

	/* A sample of the whole texture hits it. */
	error = add(&texture, whole_of(&texture), WEBGPU_USE_SAMPLED);
	failed = webgpu_scope_failed(scope);
	check("row 5: a conflict is refused", error == EINVAL && failed != 0);
	check("row 5: the conflict names the part",
	      last_conflict.resource == &texture && last_conflict.level == 2U && last_conflict.layer == 1U && last_conflict.aspect == 1U);
	check("row 5: the conflict names the uses",
	      last_conflict.before == WEBGPU_USE_STORAGE_WRITE && last_conflict.added == WEBGPU_USE_SAMPLED);

	/* The refused call recorded nothing: level 0 can still be a copy destination. */
	error = add(&texture, box(0U, 1U, 0U, 3U, 3U), WEBGPU_USE_COPY_DST);
	check("row 5: nothing of the refused call is recorded", error == 0);

	/* A later use of another resource is recorded, and the mark stays. */
	error = add(&buffer, whole_of(&buffer), WEBGPU_USE_UNIFORM);
	failed = webgpu_scope_failed(scope);
	count = webgpu_scope_count(scope);
	check("row 5: the scope is still usable", error == 0 && failed != 0 && count == 2U);
	first = webgpu_scope_resource(scope, 0U);
	second = webgpu_scope_resource(scope, 1U);
	check("row 5: the order of the resources", first == &texture && second == &buffer);

	/* A later use is still checked. */
	error = add(&buffer, whole_of(&buffer), WEBGPU_USE_COPY_DST);
	check("row 5: a later conflict is refused too", error == EINVAL);

	/* Emptying the scope takes the mark away. */
	webgpu_scope_clear(scope);
	failed = webgpu_scope_failed(scope);
	count = webgpu_scope_count(scope);
	check("row 5: an emptied scope has no mark", failed == 0 && count == 0U);

	/* The same refusal when every part had one state. */
	error = add(&texture, whole_of(&texture), WEBGPU_USE_SAMPLED);
	check("row 5: the whole is sampled", error == 0);
	error = add(&texture, box(1U, 1U, 2U, 1U, 2U), WEBGPU_USE_STORAGE_WRITE);
	check("row 5: a conflict inside one state", error == EINVAL);
	check("row 5: the first part of the box",
	      last_conflict.level == 1U && last_conflict.layer == 2U && last_conflict.aspect == 1U &&
	      last_conflict.before == WEBGPU_USE_SAMPLED && last_conflict.added == WEBGPU_USE_STORAGE_WRITE);

	webgpu_track_release(&texture.track);
	webgpu_track_release(&buffer.track);
}

/* Each level, layer and aspect is checked on its own. */
static void
check_parts(void)
{
	struct resource texture;
	int error;

	/* One level is drawn while the others are sampled. */
	make_texture(&texture, 4U, 2U, 2U);
	webgpu_scope_clear(scope);
	error = add(&texture, box(0U, 1U, 0U, 2U, 3U), WEBGPU_USE_ATTACHMENT);
	error |= add(&texture, box(1U, 3U, 0U, 2U, 3U), WEBGPU_USE_SAMPLED);
	check("row 6: different levels", error == 0);

	/* One layer is written while another is read. */
	webgpu_scope_clear(scope);
	error = add(&texture, box(0U, 4U, 0U, 1U, 3U), WEBGPU_USE_STORAGE_BOTH);
	error |= add(&texture, box(0U, 4U, 1U, 1U, 3U), WEBGPU_USE_SAMPLED);
	check("row 6: different layers", error == 0);

	/* The depth is read while the stencil is written. */
	webgpu_scope_clear(scope);
	error = add(&texture, box(0U, 1U, 0U, 1U, 1U), WEBGPU_USE_DEPTH_READ);
	error |= add(&texture, box(0U, 1U, 0U, 1U, 1U), WEBGPU_USE_SAMPLED);
	error |= add(&texture, box(0U, 1U, 0U, 1U, 2U), WEBGPU_USE_ATTACHMENT);
	check("row 6: different aspects", error == 0);

	webgpu_track_release(&texture.track);
}

/* A new resource has no use. */
static void
check_new_record(void)
{
	struct resource texture;

	/* The record of a new texture. */
	make_texture(&texture, 3U, 3U, 2U);
	check("row 7: a new record is unused", texture.track.whole == WEBGPU_USE_NONE && texture.track.parts == NULL);

	webgpu_track_release(&texture.track);
}

/* Entering a scope lists the barriers and records the new uses. */
static void
check_enter(void)
{
	struct resource texture;
	long count;
	int error;

	/* Level 0 is drawn while level 1 is sampled. */
	make_texture(&texture, 4U, 1U, 1U);
	webgpu_scope_clear(scope);
	error = add(&texture, box(0U, 1U, 0U, 1U, 1U), WEBGPU_USE_ATTACHMENT);
	error |= add(&texture, box(1U, 1U, 0U, 1U, 1U), WEBGPU_USE_SAMPLED);
	check("row 8: the first pass", error == 0);

	/* Both leave the unused state. */
	error = enter();
	check("row 8: the first barriers",
	      error == 0 && barriers.count == 2U &&
	      barrier_is(0U, &texture, box(0U, 1U, 0U, 1U, 1U), WEBGPU_USE_NONE, WEBGPU_USE_ATTACHMENT) &&
	      barrier_is(1U, &texture, box(1U, 1U, 0U, 1U, 1U), WEBGPU_USE_NONE, WEBGPU_USE_SAMPLED));
	check("row 8: the state is the new use",
	      state_of(&texture, 0U, 0U, 0U) == WEBGPU_USE_ATTACHMENT && state_of(&texture, 0U, 1U, 0U) == WEBGPU_USE_SAMPLED &&
	      state_of(&texture, 0U, 2U, 0U) == WEBGPU_USE_NONE);

	/* The next pass samples levels 0 and 1: only level 0 needs a barrier. */
	count = single(&texture, box(0U, 2U, 0U, 1U, 1U), WEBGPU_USE_SAMPLED);
	check("row 8: the second pass moves level 0 only",
	      count == 1 && barrier_is(0U, &texture, box(0U, 1U, 0U, 1U, 1U), WEBGPU_USE_ATTACHMENT, WEBGPU_USE_SAMPLED));
	check("row 8: the other levels are untouched",
	      state_of(&texture, 0U, 0U, 0U) == WEBGPU_USE_SAMPLED && state_of(&texture, 0U, 1U, 0U) == WEBGPU_USE_SAMPLED &&
	      state_of(&texture, 0U, 3U, 0U) == WEBGPU_USE_NONE);

	webgpu_track_release(&texture.track);
}

/* When a barrier is needed. */
static void
check_needed(void)
{
	struct resource buffer;
	struct resource texture;
	struct webgpu_range part;
	long count;

	/* An unused buffer needs no barrier, whatever comes first. */
	make_buffer(&buffer);
	part = whole_of(&buffer);
	count = single(&buffer, part, WEBGPU_USE_COPY_DST);
	check("row 9: an unused buffer needs none", count == 0 && state_of(&buffer, 0U, 0U, 0U) == WEBGPU_USE_COPY_DST);

	/* A write before, or after, needs one. */
	count = single(&buffer, part, WEBGPU_USE_VERTEX);
	check("row 9: a write before", count == 1 && barrier_is(0U, &buffer, part, WEBGPU_USE_COPY_DST, WEBGPU_USE_VERTEX));
	count = single(&buffer, part, WEBGPU_USE_STORAGE);
	check("row 9: a write after", count == 1 && barrier_is(0U, &buffer, part, WEBGPU_USE_VERTEX, WEBGPU_USE_STORAGE));

	/* An unused texture needs one. */
	make_texture(&texture, 1U, 1U, 1U);
	part = whole_of(&texture);
	count = single(&texture, part, WEBGPU_USE_SAMPLED);
	check("row 9: an unused texture", count == 1 && barrier_is(0U, &texture, part, WEBGPU_USE_NONE, WEBGPU_USE_SAMPLED));

	/* So does a read that changes the layout. */
	count = single(&texture, part, WEBGPU_USE_COPY_SRC);
	check("row 9: sample to copy source", count == 1 && barrier_is(0U, &texture, part, WEBGPU_USE_SAMPLED, WEBGPU_USE_COPY_SRC));
	count = single(&texture, part, WEBGPU_USE_STORAGE_READ);
	check("row 9: copy source to storage read", count == 1 && barrier_is(0U, &texture, part, WEBGPU_USE_COPY_SRC, WEBGPU_USE_STORAGE_READ));
	count = single(&texture, part, WEBGPU_USE_SAMPLED);
	check("row 9: storage read to sample", count == 1 && barrier_is(0U, &texture, part, WEBGPU_USE_STORAGE_READ, WEBGPU_USE_SAMPLED));

	/* A depth read has a layout of its own, which also allows sampling. */
	count = single(&texture, part, WEBGPU_USE_DEPTH_READ);
	check("row 9: sample to depth read", count == 1 && barrier_is(0U, &texture, part, WEBGPU_USE_SAMPLED, WEBGPU_USE_DEPTH_READ));
	count = single(&texture, part, WEBGPU_USE_SAMPLED);
	check("row 9: depth read to sample needs none",
	      count == 0 && state_of(&texture, 0U, 0U, 0U) == (WEBGPU_USE_DEPTH_READ | WEBGPU_USE_SAMPLED));

	webgpu_track_release(&buffer.track);
	webgpu_track_release(&texture.track);
}

/* Reads after reads are added to the state, so that a later write waits for all of them. */
static void
check_reads(void)
{
	struct resource buffer;
	struct resource texture;
	struct webgpu_range part;
	long count;
	long more;
	int error;

	/* A buffer collects its reads. */
	make_buffer(&buffer);
	part = whole_of(&buffer);
	count = single(&buffer, part, WEBGPU_USE_INDEX);
	more = single(&buffer, part, WEBGPU_USE_VERTEX);
	check("row 10: the first reads need no barrier", count == 0 && more == 0);
	count = single(&buffer, part, WEBGPU_USE_UNIFORM);
	check("row 10: the reads are added",
	      count == 0 && state_of(&buffer, 0U, 0U, 0U) == (WEBGPU_USE_INDEX | WEBGPU_USE_VERTEX | WEBGPU_USE_UNIFORM));
	count = single(&buffer, part, WEBGPU_USE_COPY_DST);
	check("row 10: the write waits for all reads",
	      count == 1 && barrier_is(0U, &buffer, part, WEBGPU_USE_INDEX | WEBGPU_USE_VERTEX | WEBGPU_USE_UNIFORM, WEBGPU_USE_COPY_DST));

	/* A texture read in two layouts at once is in the common one. */
	make_texture(&texture, 1U, 1U, 1U);
	part = whole_of(&texture);
	webgpu_scope_clear(scope);
	error = add(&texture, part, WEBGPU_USE_SAMPLED);
	error |= add(&texture, part, WEBGPU_USE_COPY_SRC);
	error |= enter();
	check("row 10: two layouts in one scope",
	      error == 0 && barriers.count == 1U &&
	      barrier_is(0U, &texture, part, WEBGPU_USE_NONE, WEBGPU_USE_SAMPLED | WEBGPU_USE_COPY_SRC));

	/* It stays in it when one of its reads comes again. */
	count = single(&texture, part, WEBGPU_USE_SAMPLED);
	check("row 10: a read in the common layout needs none",
	      count == 0 && state_of(&texture, 0U, 0U, 0U) == (WEBGPU_USE_SAMPLED | WEBGPU_USE_COPY_SRC));

	/* After a write, the same read again keeps the layout. */
	count = single(&texture, part, WEBGPU_USE_STORAGE_WRITE);
	check("row 10: a write leaves the reads behind", count == 1);
	count = single(&texture, part, WEBGPU_USE_SAMPLED);
	more = single(&texture, part, WEBGPU_USE_SAMPLED);
	check("row 10: sample again needs none", count == 1 && more == 0 && state_of(&texture, 0U, 0U, 0U) == WEBGPU_USE_SAMPLED);

	webgpu_track_release(&buffer.track);
	webgpu_track_release(&texture.track);
}

/* The same write again needs a barrier. */
static void
check_write_again(void)
{
	static const uint16_t writes[5] = {
		WEBGPU_USE_STORAGE,
		WEBGPU_USE_STORAGE_WRITE,
		WEBGPU_USE_STORAGE_BOTH,
		WEBGPU_USE_ATTACHMENT,
		WEBGPU_USE_COPY_DST
	};
	static const char *const labels[5] = {
		"row 11: storage after storage",
		"row 11: write-only storage after itself",
		"row 11: read-write storage after itself",
		"row 11: attachment after attachment",
		"row 11: copy after copy"
	};
	struct resource resource;
	struct webgpu_range part;
	size_t index;
	long first;
	long second;

	/* STORAGE belongs to buffers and the others are tried on a texture. */
	for (index = 0; index < 5U; index++) {
		if (writes[index] == WEBGPU_USE_STORAGE) {
			make_buffer(&resource);
		} else {
			make_texture(&resource, 1U, 1U, 1U);
		}

		/* Enters the write twice; the second entry is the one looked at. */
		part = whole_of(&resource);
		first = single(&resource, part, writes[index]);
		second = single(&resource, part, writes[index]);
		check(labels[index], first >= 0 && second == 1 && barrier_is(0U, &resource, part, writes[index], writes[index]));
		webgpu_track_release(&resource.track);
	}
}

/* Neighbouring parts with the same change are joined into one barrier. */
static void
check_joined(void)
{
	struct resource texture;
	struct resource gapped;
	struct resource depth;
	long count;
	int error;
	uint32_t layer;

	/* The whole of a new texture moves with one barrier. */
	make_texture(&texture, 3U, 4U, 1U);
	count = single(&texture, whole_of(&texture), WEBGPU_USE_ATTACHMENT);
	check("row 12: the whole in one barrier",
	      count == 1 && barrier_is(0U, &texture, box(0U, 3U, 0U, 4U, 1U), WEBGPU_USE_NONE, WEBGPU_USE_ATTACHMENT) &&
	      texture.track.parts == NULL);

	/* Levels 0 and 1, the first layer by layer, join into one box. */
	webgpu_scope_clear(scope);
	error = 0;
	for (layer = 0; layer < 4U; layer++)
		error |= add(&texture, box(0U, 1U, layer, 1U, 1U), WEBGPU_USE_SAMPLED);
	error |= add(&texture, box(1U, 1U, 0U, 4U, 1U), WEBGPU_USE_SAMPLED);
	error |= enter();
	check("row 12: layers, then levels, are joined",
	      error == 0 && barriers.count == 1U &&
	      barrier_is(0U, &texture, box(0U, 2U, 0U, 4U, 1U), WEBGPU_USE_ATTACHMENT, WEBGPU_USE_SAMPLED));

	/* Levels with another state before stay apart. */
	webgpu_scope_clear(scope);
	error = add(&texture, box(0U, 3U, 0U, 2U, 1U), WEBGPU_USE_COPY_SRC);
	error |= enter();
	check("row 12: different changes stay apart",
	      error == 0 && barriers.count == 2U &&
	      barrier_is(0U, &texture, box(0U, 2U, 0U, 2U, 1U), WEBGPU_USE_SAMPLED, WEBGPU_USE_COPY_SRC) &&
	      barrier_is(1U, &texture, box(2U, 1U, 0U, 2U, 1U), WEBGPU_USE_ATTACHMENT, WEBGPU_USE_COPY_SRC));

	/* Layers that are not neighbours stay apart. */
	webgpu_scope_clear(scope);
	error = add(&texture, box(0U, 1U, 0U, 1U, 1U), WEBGPU_USE_COPY_DST);
	error |= add(&texture, box(0U, 1U, 2U, 1U, 1U), WEBGPU_USE_COPY_DST);
	error |= add(&texture, box(2U, 1U, 0U, 1U, 1U), WEBGPU_USE_COPY_DST);
	error |= enter();
	check("row 12: layers apart",
	      error == 0 && barriers.count == 3U &&
	      barrier_is(0U, &texture, box(0U, 1U, 0U, 1U, 1U), WEBGPU_USE_COPY_SRC, WEBGPU_USE_COPY_DST) &&
	      barrier_is(1U, &texture, box(0U, 1U, 2U, 1U, 1U), WEBGPU_USE_SAMPLED, WEBGPU_USE_COPY_DST) &&
	      barrier_is(2U, &texture, box(2U, 1U, 0U, 1U, 1U), WEBGPU_USE_COPY_SRC, WEBGPU_USE_COPY_DST));

	/* Levels that are not neighbours stay apart, even with the same change. */
	make_texture(&gapped, 3U, 4U, 1U);
	webgpu_scope_clear(scope);
	error = add(&gapped, box(0U, 1U, 0U, 4U, 1U), WEBGPU_USE_SAMPLED);
	error |= add(&gapped, box(2U, 1U, 0U, 4U, 1U), WEBGPU_USE_SAMPLED);
	error |= enter();
	check("row 12: levels apart",
	      error == 0 && barriers.count == 2U &&
	      barrier_is(0U, &gapped, box(0U, 1U, 0U, 4U, 1U), WEBGPU_USE_NONE, WEBGPU_USE_SAMPLED) &&
	      barrier_is(1U, &gapped, box(2U, 1U, 0U, 4U, 1U), WEBGPU_USE_NONE, WEBGPU_USE_SAMPLED));

	/* The whole is brought back to one state. */
	webgpu_scope_clear(scope);
	error = add(&texture, box(0U, 3U, 0U, 4U, 1U), WEBGPU_USE_ATTACHMENT);
	error |= enter();
	check("row 12: everything becomes an attachment", error == 0 && texture.track.parts == NULL);

	/* Parts added one at a time, all to one use, still move as one and leave one state. */
	webgpu_scope_clear(scope);
	for (layer = 0; layer < 4U; layer++)
		error |= add(&texture, box(0U, 3U, layer, 1U, 1U), WEBGPU_USE_SAMPLED);
	error |= enter();
	check("row 12: one state again is one barrier",
	      error == 0 && barriers.count == 1U &&
	      barrier_is(0U, &texture, box(0U, 3U, 0U, 4U, 1U), WEBGPU_USE_ATTACHMENT, WEBGPU_USE_SAMPLED) &&
	      texture.track.parts == NULL && texture.track.whole == WEBGPU_USE_SAMPLED);

	/* Two aspects that change alike share a barrier. */
	make_texture(&depth, 2U, 2U, 2U);
	count = single(&depth, whole_of(&depth), WEBGPU_USE_ATTACHMENT);
	check("row 12: both aspects in one barrier",
	      count == 1 && barrier_is(0U, &depth, box(0U, 2U, 0U, 2U, 3U), WEBGPU_USE_NONE, WEBGPU_USE_ATTACHMENT));

	/* Two that do not have one each. */
	webgpu_scope_clear(scope);
	error = add(&depth, box(0U, 2U, 0U, 2U, 1U), WEBGPU_USE_DEPTH_READ);
	error |= add(&depth, box(0U, 2U, 0U, 2U, 2U), WEBGPU_USE_ATTACHMENT);
	error |= enter();
	check("row 12: the aspects that differ",
	      error == 0 && barriers.count == 2U &&
	      barrier_is(0U, &depth, box(0U, 2U, 0U, 2U, 1U), WEBGPU_USE_ATTACHMENT, WEBGPU_USE_DEPTH_READ) &&
	      barrier_is(1U, &depth, box(0U, 2U, 0U, 2U, 2U), WEBGPU_USE_ATTACHMENT, WEBGPU_USE_ATTACHMENT));
	count = single(&depth, box(0U, 2U, 0U, 2U, 2U), WEBGPU_USE_COPY_SRC);
	check("row 12: the second aspect alone",
	      count == 1 && barrier_is(0U, &depth, box(0U, 2U, 0U, 2U, 2U), WEBGPU_USE_ATTACHMENT, WEBGPU_USE_COPY_SRC));

	webgpu_track_release(&texture.track);
	webgpu_track_release(&gapped.track);
	webgpu_track_release(&depth.track);
}

/* A large texture in one state is moved a thousand times without a record for each part. */
static void
check_large(void)
{
	struct resource texture;
	struct webgpu_range part;
	uint16_t use;
	uint16_t previous;
	long count;
	long baseline;
	long round;
	int held;

	/* 256 layers, 14 levels and 2 aspects, written and read by turns. */
	make_texture(&texture, 14U, 256U, 2U);
	part = whole_of(&texture);
	previous = WEBGPU_USE_NONE;
	baseline = 0;
	held = 1;
	for (round = 0; round < 1000; round++) {
		use = WEBGPU_USE_SAMPLED;
		if (round % 2 == 0)
			use = WEBGPU_USE_STORAGE_WRITE;

		/* One barrier over everything, and no record for each part. */
		count = single(&texture, part, use);
		if (count != 1)
			held = 0;
		if (!barrier_is(0U, &texture, part, previous, use))
			held = 0;
		if (texture.track.parts != NULL)
			held = 0;
		previous = use;

		/* After the first round the scope and the list have all the room they need. */
		if (round == 0)
			baseline = allocations;
	}
	check("row 13: a large texture moves in one barrier", held != 0);
	check("row 13: no record for each part is made", allocations == baseline);

	webgpu_track_release(&texture.track);
}

/* Every pair of uses, on a buffer and on a texture, against the table written by hand. */
static void
check_matrix(void)
{
	struct resource resources[2];
	size_t which;
	size_t first;
	size_t second;
	int expected;
	int error;
	int agreed;

	/* The same table holds for both kinds of resource. */
	make_buffer(&resources[0]);
	make_texture(&resources[1], 2U, 2U, 2U);
	agreed = 1;
	for (which = 0; which < 2U; which++) {
		for (first = 0; first < USE_COUNT; first++) {
			for (second = 0; second < USE_COUNT; second++) {
				webgpu_scope_clear(scope);
				error = add(&resources[which], whole_of(&resources[which]), all_uses[first]);
				if (error != 0)
					agreed = 0;

				/* The second use answers as the table says. */
				expected = 0;
				if (joins_table[first][second] != '1')
					expected = EINVAL;
				error = add(&resources[which], whole_of(&resources[which]), all_uses[second]);
				if (error != expected) {
					printf("pair %zu %zu on resource %zu: %d\n", first, second, which, error);
					agreed = 0;
				}
			}
		}
	}
	check("every pair of uses agrees with the table", agreed != 0);

	webgpu_track_release(&resources[0].track);
	webgpu_track_release(&resources[1].track);
}
