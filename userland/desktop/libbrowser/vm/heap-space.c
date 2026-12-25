/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The heap of vm/cell.h as a whole: making and destroying it, the
 * allocation of the cells that may move, and running a collection.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * A new cell is the next bytes of the nursery, and that is all an allocation
 * does as a rule.  Everything else goes the long way (space_new_slow): a
 * nursery that is full, a cell too large for it, and the modes that look for
 * errors, which close the nursery so that every allocation comes there.
 *
 * The long way for a full nursery is a copy, after which it is empty.  A
 * copy needs its spare chunks before it begins; where there is no memory for
 * them, the cell is made among the tenured ones, and so it is where nothing
 * may collect.  Only when there is no place there either are the old cells
 * collected, and only when that helps nothing does the allocation fail; the
 * heap is whole then, and the next one may succeed.
 *
 * A cell that is not made in the nursery is in the remember set from the
 * start, for its maker fills it without telling of each store.
 */

#include "vm/heap-space.h"
#include "base/os-time.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The sizes a heap has unless its maker says otherwise (struct heap_config). */
#define SPACE_NURSERY		((size_t)4U * 1024U * 1024U)
#define SPACE_GRADUATE		((size_t)1024U * 1024U)
#define SPACE_CHUNK		((size_t)1024U * 1024U)
#define SPACE_LARGE		((size_t)32U * 1024U)
#define SPACE_OLD_FLOOR		((size_t)16U * 1024U * 1024U)
#define SPACE_LIMIT		((size_t)1024U * 1024U * 1024U)
#define SPACE_TENURE_AGE	2U

/* The largest number VM_GC_YOUNG takes, in KiB: 1 GiB. */
#define SPACE_KIB_MOST		((uint64_t)1024U * 1024U)

/* Forward declarations. */
static void space_config_default(struct heap_config *config);
static int space_mode_read(const char *name, uint64_t most, uint64_t *number);
static void space_young_read(struct heap_config *config);
static uint64_t space_number(const char *name, const char *text, const char **end, uint64_t most);
static void space_finalize(struct heap_space *space, struct vm_cell *cell, void *context);
static PORTABLE_ALWAYS_INLINE struct vm_cell *space_new_next(struct heap_space *space, const struct vm_cell_type *type, size_t bytes);
static struct vm_cell *space_new_slow(struct heap_space *space, const struct vm_cell_type *type, size_t bytes);
static int space_may_collect(const struct heap_space *space);
static int space_fits(const struct heap_space *space, size_t bytes);
static struct vm_cell *space_place(struct heap_space *space, size_t bytes);
static void space_unwritten(struct vm_cell *cell);
static void space_nursery_open(struct heap_space *space);

/*
 * Makes an empty heap with the sizes of config, a zero of which takes the
 * default, and the functions of hooks; the environment may change the sizes
 * and ask for the modes (heap_modes_read).
 *
 * space is the caller's memory, whatever it holds.  Returns 0, EINVAL for
 * sizes that do not fit one another, or ENOMEM; after an error space holds
 * nothing.
 */
int
heap_space_create(
	struct heap_space *space,
	const struct heap_config *config,
	const struct heap_hooks *hooks)
{
	int error;

	/* Nothing is there yet, which heap_space_destroy can take as it is. */
	memset(space, 0, sizeof(*space));
	space->config = *config;
	space->hooks = *hooks;

	/* Settles the sizes and the modes. */
	space_config_default(&space->config);
	heap_modes_read(&space->modes, &space->config);

	/* A new cell says that it was reached and visited; no bit of that is 0, so that a header written without them shows. */
	space->head.color = VM_GC_COLOR | VM_GC_SCANNED;

	/* The places of the cells. */
	error = heap_region_create(space);
	if (error != 0) {
		heap_space_destroy(space);
		return error;
	}

	/* What the collections begin from. */
	error = heap_root_create(space);
	if (error != 0) {
		heap_space_destroy(space);
		return error;
	}

	/* The use at which something is to be done about it first. */
	space->soft = space->config.old_floor_bytes;
	space->limit_next = space->config.limit_bytes;

	/* Succeeded: the heap takes its first cell. */
	space_nursery_open(space);
	return 0;
}

/*
 * Destroys a heap and every cell in it, of one whose creation failed too.
 *
 * Every body is finalized before the first is freed, for one may read the C
 * fields of another.  Nothing may be allocated meanwhile.
 */
void
heap_space_destroy(
	struct heap_space *space)
{
	/* A finalize that made a cell would leave it to be freed without its own. */
	assert(!space->collecting);
	space->collecting = 1;

	/* What the bodies own outside the heap. */
	heap_fixed_each(space, space_finalize, NULL);

	/* The cells of every kind, and then the lists that had their addresses. */
	heap_fixed_destroy(space);
	heap_region_destroy(space);
	heap_root_destroy(space);

	/* The heap is as before it was made. */
	space->collecting = 0;
}

/*
 * Reads from the environment the modes that look for errors, and the sizes of
 * the young region that go with them:
 *
 * VM_GC_MOVE=n: a copy at every n-th allocation, with the old places poisoned.
 * VM_GC_VERIFY=1 or 2: a check around each collection, which ends the program
 * at an error or reports it.
 * VM_GC_BODIES=n: the fixed cells freed at every n-th place that may, and
 * poisoned.
 * VM_GC_FAIL=n: no memory for the n-th request.
 * VM_GC_YOUNG=n[,m]: a nursery of n KiB, and halves of m KiB.
 * VM_GC_AGE=n: the copy that tenures a cell.
 *
 * What is not set, or 0, stays as it is; something else than a number ends
 * the program, which would not look for what it was started for.
 */
void
heap_modes_read(
	struct heap_modes *modes,
	struct heap_config *config)
{
	uint64_t number;
	int given;

	/* Every young cell moves, all the time. */
	given = space_mode_read("VM_GC_MOVE", UINT_MAX, &number);
	if (given) {
		modes->move = (unsigned)number;
		modes->poison = 1U;
	}

	/* The heap is walked and compared with what its lists say. */
	given = space_mode_read("VM_GC_VERIFY", 2U, &number);
	if (given)
		modes->verify = (unsigned)number;

	/* The fixed cells are freed as early as they may be. */
	given = space_mode_read("VM_GC_BODIES", UINT_MAX, &number);
	if (given) {
		modes->bodies = (unsigned)number;
		modes->poison = 1U;
	}

	/* One request for memory fails. */
	given = space_mode_read("VM_GC_FAIL", UINT64_MAX, &number);
	if (given)
		modes->fail = number;

	/* The young region, small as a rule, for more copies. */
	space_young_read(config);

	/* How long a cell stays young. */
	given = space_mode_read("VM_GC_AGE", UINT_MAX, &number);
	if (given)
		config->tenure_age = (unsigned)number;
}

/*
 * Runs a collection: of the young cells, or of all of them when old is set,
 * which begins with the other.
 *
 * release: with old, whether the bodies nothing reaches may be freed; else
 * they are kept.  A copy that finds too little memory to begin moves nothing,
 * which the caller sees by the room in the nursery.  Nothing may be running
 * that must not collect.
 */
void
heap_collect(
	struct heap_space *space,
	int old,
	int release)
{
	uint64_t began;
	int error;

	assert(space->no_gc == 0U);
	assert(space->lent == 0U);
	assert(!space->collecting);

	/* From here on an allocation is an error: a visit or a finalize has made it. */
	space->collecting = 1;

	/* What the program did since the last collection. */
	if (space->modes.verify != 0U)
		heap_verify(space, "before a collection");

	/* Collects, and counts it and the time it took. */
	began = wb_os_monotonic_ns();
	if (old) {
		heap_old(space, release);
		space->counts.olds++;
		space->counts.old_time += wb_os_monotonic_ns() - began;
	} else {
		error = heap_copy(space);
		space->counts.copy_time += wb_os_monotonic_ns() - began;

		/* One that did not begin is none. */
		if (error == 0)
			space->counts.copies++;
	}

	/* What the collection did. */
	if (space->modes.verify != 0U)
		heap_verify(space, "after a collection");

	/* The cells are made where the collection left the nursery. */
	space->collecting = 0;
	space_nursery_open(space);
}

/*
 * Makes a cell of bytes bytes, the header included, whose maker writes all
 * that follows the header before anything that may collect.
 *
 * It may collect first.  Returns NULL without memory.
 */
void *
vm_cell_new(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t bytes)
{
	struct heap_space *space;
	struct vm_cell *cell;

	/* The next bytes of the nursery, as a rule. */
	space = heap_space_of(heap);
	cell = space_new_next(space, type, bytes);
	if (cell != NULL)
		return cell;

	/* Another place, perhaps after a collection. */
	cell = space_new_slow(space, type, bytes);
	if (cell == NULL)
		return NULL;

	/* Succeeded: the rest is the maker's to write. */
	return cell;
}

/*
 * Makes a cell as vm_cell_new does, and keeps the count values from first on
 * through what it may collect; they are read again afterwards, for their
 * cells may have moved.
 */
void *
vm_cell_new_keeping(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t bytes,
	vm_value *first,
	size_t count)
{
	struct heap_space *space;
	struct vm_cell *cell;
	size_t mark;

	/* The next bytes of the nursery, as a rule: nothing collects, and the values need no pin. */
	space = heap_space_of(heap);
	cell = space_new_next(space, type, bytes);
	if (cell != NULL)
		return cell;

	/* The pin is on for as long as something may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local_values(heap, first, count);
	cell = space_new_slow(space, type, bytes);
	vm_pin_leave(heap, mark);

	/* There is no memory. */
	if (cell == NULL)
		return NULL;

	/* Succeeded: the rest is the maker's to write. */
	return cell;
}

/* Puts the default in place of each size that is 0. */
static void
space_config_default(
	struct heap_config *config)
{
	/* The nursery. */
	if (config->nursery_bytes == 0U)
		config->nursery_bytes = SPACE_NURSERY;

	/* One of the two halves. */
	if (config->graduate_bytes == 0U)
		config->graduate_bytes = SPACE_GRADUATE;

	/* What the tenured cells grow by. */
	if (config->chunk_bytes == 0U)
		config->chunk_bytes = SPACE_CHUNK;

	/* The first size that is large. */
	if (config->large_bytes == 0U)
		config->large_bytes = SPACE_LARGE;

	/* The least use that is worth a collection of the old cells. */
	if (config->old_floor_bytes == 0U)
		config->old_floor_bytes = SPACE_OLD_FLOOR;

	/* The most the heap is to use. */
	if (config->limit_bytes == 0U)
		config->limit_bytes = SPACE_LIMIT;

	/* The copy that tenures a cell. */
	if (config->tenure_age == 0U)
		config->tenure_age = SPACE_TENURE_AGE;
}

/* Reads a variable of the environment that is a number up to most: 1, or 0 when it is not set, empty or 0. */
static int
space_mode_read(
	const char *name,
	uint64_t most,
	uint64_t *number)
{
	const char *text;
	const char *end;

	/* Nothing is asked for. */
	text = getenv(name);
	if (text == NULL || text[0] == '\0')
		return 0;

	/* The whole of it is the number. */
	*number = space_number(name, text, &end, most);
	if (*end != '\0') {
		fprintf(stderr, "browser: %s is not a number: %s\n", name, text);
		abort();
	}

	/* 0 turns a mode off. */
	if (*number == 0U)
		return 0;

	/* The number is the caller's. */
	return 1;
}

/* Reads the sizes of the young region, in KiB: the nursery, and after a comma one half. */
static void
space_young_read(
	struct heap_config *config)
{
	const char *text;
	const char *end;
	uint64_t nursery;
	uint64_t graduate;

	/* Nothing is asked for. */
	text = getenv("VM_GC_YOUNG");
	if (text == NULL || text[0] == '\0')
		return;

	/* The nursery, and the half when it is there. */
	graduate = 0;
	nursery = space_number("VM_GC_YOUNG", text, &end, SPACE_KIB_MOST);
	if (*end == ',')
		graduate = space_number("VM_GC_YOUNG", end + 1, &end, SPACE_KIB_MOST);

	/* Refuses what follows them. */
	if (*end != '\0') {
		fprintf(stderr, "browser: VM_GC_YOUNG is not one or two sizes: %s\n", text);
		abort();
	}

	/* A size that is 0 stays the heap's. */
	if (nursery != 0U)
		config->nursery_bytes = (size_t)nursery * 1024U;

	/* The half likewise. */
	if (graduate != 0U)
		config->graduate_bytes = (size_t)graduate * 1024U;
}

/* Reads the digits at the start of text as a number up to most, and reports what follows them; anything else ends the program. */
static uint64_t
space_number(
	const char *name,
	const char *text,
	const char **end,
	uint64_t most)
{
	uint64_t number;
	unsigned digit;

	/* Refuses a text without a number. */
	if (*text < '0' || *text > '9') {
		fprintf(stderr, "browser: %s is not a number: %s\n", name, text);
		abort();
	}

	/* Takes one digit after the other, as long as the number does not pass the most. */
	number = 0;
	for (; *text >= '0' && *text <= '9'; text++) {
		digit = (unsigned)(*text - '0');
		if (digit > most || number > (most - digit) / 10U) {
			fprintf(stderr, "browser: %s is more than %llu\n", name, (unsigned long long)most);
			abort();
		}

		/* The digits before it are worth ten times as much. */
		number = number * 10U + digit;
	}

	/* The number, and where it ends. */
	*end = text;
	return number;
}

/* Finalizes a fixed cell that is a body, for heap_fixed_each. */
static void
space_finalize(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	(void)context;

	/* A fixed cell of another type owns nothing outside the heap. */
	if ((cell->type->flags & VM_CELL_NATIVE) == 0U)
		return;

	/* The body's class frees what the body owns. */
	heap_native_finalize(space, (struct vm_native *)(void *)cell);
}

/*
 * Makes a cell of the next bytes of the nursery, or reports NULL where that is
 * not to be: without room, for a large cell, and while a mode has the nursery
 * closed.  It never collects.
 */
static PORTABLE_ALWAYS_INLINE struct vm_cell *
space_new_next(
	struct heap_space *space,
	const struct vm_cell_type *type,
	size_t bytes)
{
	struct vm_cell *cell;
	size_t room;

	/* A visit or a finalize makes no cell. */
	assert(!space->collecting);
	assert(bytes >= HEAP_CELL_MIN);

	/* The room and the least large size are multiples of 8, so that the size does as it is given. */
	room = (size_t)(space->head.nursery_end - space->head.nursery_next);
	if (bytes > room || bytes > space->config.large_bytes - 8U)
		return NULL;

	/* The next bytes are the cell's. */
	bytes = (bytes + 7U) & ~(size_t)7U;
	cell = (struct vm_cell *)(void *)space->head.nursery_next;
	space->head.nursery_next += bytes;

	/* Its header. */
	cell->type = type;
	cell->size = (uint32_t)(bytes / 8U);
	cell->gc = space->head.color;

	/* Succeeded: the cell is a young one. */
	return cell;
}

/*
 * Makes a cell where space_new_next made none.
 *
 * It asks for memory in this order, and stops at the first that has a place:
 * the nursery (or, for a large cell, the C library), the nursery after a
 * copy, the tenured cells, and all of them after the old cells were collected.
 */
static struct vm_cell *
space_new_slow(
	struct heap_space *space,
	const struct vm_cell_type *type,
	size_t bytes)
{
	struct vm_cell *cell;
	int may_collect;
	int small;
	int fits;
	int young;
	int fail;

	/* Refuses a size that would wrap when it is rounded up. */
	if (bytes > SIZE_MAX - 7U)
		return NULL;

	/* The size the header can say, and whether that is a large one. */
	bytes = (bytes + 7U) & ~(size_t)7U;
	small = 0;
	if (bytes < space->config.large_bytes)
		small = 1;

	/* A test may have the allocation itself fail, wherever its place would be. */
	fail = heap_fail_now(space);
	if (fail)
		return NULL;

	/* The test of moving collects at an allocation of any size, but not where the program may not. */
	may_collect = space_may_collect(space);
	if (may_collect && space->modes.move != 0U) {
		space->move_count++;
		if (space->move_count >= space->modes.move) {
			space->move_count = 0;
			heap_collect(space, 0, 0);
		}
	}

	/* A full nursery is emptied by a copy. */
	fits = space_fits(space, bytes);
	if (small && !fits && may_collect)
		heap_collect(space, 0, 0);

	/* Takes the place there is; only without any are the old cells collected, and what that freed may let a copy begin. */
	cell = space_place(space, bytes);
	if (cell == NULL && may_collect) {
		heap_collect(space, 1, 0);
		fits = space_fits(space, bytes);
		if (small && !fits)
			heap_collect(space, 0, 0);

		/* The last try. */
		cell = space_place(space, bytes);
	}

	/* There is no memory, and nothing was changed. */
	if (cell == NULL)
		return NULL;

	/* The header has its size, and says whether the cell is large. */
	cell->type = type;
	cell->gc |= space->head.color;

	/* The next copy looks for the young cells its maker puts in one that is not young. */
	young = vm_cell_is_young((struct vm_heap *)(void *)space, cell);
	if (!young && (type->flags & VM_CELL_LEAF) == 0U)
		heap_remember_cell(space, cell);

	/* A slot the maker forgets is found by the next marking. */
	if (space->modes.poison != 0U)
		space_unwritten(cell);

	/* Succeeded: the rest is the maker's to write. */
	return cell;
}

/* Tells whether an allocation may collect: it may not in a stretch that must not, nor while the heap is lent. */
static int
space_may_collect(
	const struct heap_space *space)
{
	/* The running code holds the address of a cell that may move. */
	if (space->no_gc != 0U)
		return 0;

	/* The thread that has the heap does not know what the lender's functions hold. */
	if (space->lent != 0U)
		return 0;

	/* Every cell in use is in a slot the heap knows. */
	return 1;
}

/* Tells whether the nursery has room for bytes bytes, closed or not. */
static int
space_fits(
	const struct heap_space *space,
	size_t bytes)
{
	size_t room;

	/* The end it has when it is open. */
	room = (size_t)(space->nursery_limit - space->head.nursery_next);
	if (bytes <= room)
		return 1;

	/* It has less. */
	return 0;
}

/*
 * Takes a place for a cell of bytes bytes, a multiple of 8, without
 * collecting: of the C library for a large one, else in the nursery, and
 * among the tenured cells when it is full.
 *
 * The header has the size, and VM_GC_LARGE or nothing in its gc word.
 * Returns NULL when there is no memory.
 */
static struct vm_cell *
space_place(
	struct heap_space *space,
	size_t bytes)
{
	struct vm_cell *cell;
	int fits;

	/* A large cell has an allocation of its own, with every mark set. */
	if (bytes >= space->config.large_bytes) {
		cell = heap_large_take(space, bytes);
		return cell;
	}

	/* The next bytes of the nursery; a mode that closes it keeps it closed. */
	fits = space_fits(space, bytes);
	if (fits) {
		cell = (struct vm_cell *)(void *)space->head.nursery_next;
		space->head.nursery_next += bytes;
		space_nursery_open(space);

		/* The copy that emptied the nursery has poisoned it. */
		if (space->modes.poison != 0U)
			heap_unpoison(cell, bytes);

		/* The header, as the other places come with it. */
		cell->size = (uint32_t)(bytes / 8U);
		cell->gc = 0;
		return cell;
	}

	/* The spare chunks stay a copy's: with them it would get no further, for want of the others. */
	cell = heap_tenure_take(space, bytes, 0);
	if (cell == NULL)
		return NULL;

	/* Succeeded: the place has its size already, which may be 8 bytes more. */
	cell->gc = 0;
	return cell;
}

/* Fills a new cell with values that no maker writes, and that end the program when they are read as cells. */
static void
space_unwritten(
	struct vm_cell *cell)
{
	const vm_value value = HEAP_UNWRITTEN;
	unsigned char *contents;
	size_t left;
	size_t part;

	/* What follows the header may be written, wherever the place was before. */
	contents = (unsigned char *)cell + sizeof(*cell);
	left = (size_t)cell->size * 8U - sizeof(*cell);
	heap_unpoison(contents, left);

	/* One value after the other; the slots follow the header, whatever its size. */
	while (left != 0U) {
		part = sizeof(value);
		if (part > left)
			part = left;

		/* The bytes need not be aligned. */
		memcpy(contents, &value, part);
		contents += part;
		left -= part;
	}
}

/*
 * Lets the cells be made in what is left of the nursery, or keeps it closed
 * while a mode has something to do at each allocation: the inline functions
 * look at nothing but the room.
 */
static void
space_nursery_open(
	struct heap_space *space)
{
	/* The modes that count the allocations, or fill the new cells. */
	if (space->modes.move != 0U ||
	    space->modes.fail != 0U ||
	    space->modes.poison != 0U) {
		space->head.nursery_end = space->head.nursery_next;
		return;
	}

	/* All of it may be used without a further look. */
	space->head.nursery_end = space->nursery_limit;
}
