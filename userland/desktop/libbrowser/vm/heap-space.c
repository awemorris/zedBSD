/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The heap of vm/cell.h as a whole: making and destroying it, the
 * allocation of the cells that may move, running a collection, and when to.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * A new cell is the next bytes of the nursery, and that is all an allocation
 * does as a rule.  Everything else goes the long way (space_new_slow): a
 * nursery that is full, a cell too large for it, the modes that look for
 * errors, and threads beside this one that must not make a cell.  The last two
 * close the nursery, so that every allocation comes there; what they look for
 * costs the others nothing.
 *
 * The long way for a full nursery is a copy, after which it is empty.  A
 * copy needs its spare chunks before it begins; where there is no memory for
 * them, the cell is made among the tenured ones, and so it is where nothing
 * may collect.  Only when there is no place there either are the old cells
 * collected, which also tells how much of the young ones is reached, so that
 * a copy may begin with less.  The last place is a spare chunk.  When that is
 * not there either the allocation fails; the heap is whole then, and the next
 * one may succeed.
 *
 * A heap that is out of memory must not spend its time collecting.  A copy
 * that did not begin is not tried again before some more has been made, and
 * the old cells are not collected again before a fair part of the heap has
 * been made or asked for, unless the last time emptied the nursery.  For a
 * large cell, which an empty nursery is no help for, they are after some time
 * too, and once more right after that: a script that is refused may let go of
 * something and ask again at once.  What it asks for in vain brings that no
 * nearer.
 *
 * A cell that is not made in the nursery is in the remember set from the
 * start, for its maker fills it without telling of each store.
 *
 * The young cells are collected when the nursery is full and whenever the
 * engine comes out of a callback, which it tells of each time: the heap alone
 * leaves that out, and only when no cell was made since the last copy.  The old
 * ones are collected for one of a few reasons, which space->due keeps apart, and
 * as a rule not where the reason comes up but at the next place where the engine
 * lets fixed cells be freed: a loop, the entry of a function, the end of a
 * callback, or the end of a round.  At the last two it is done a little before
 * there is a reason, too.  An allocation cannot free them, for it does not know
 * what the C functions that called it hold.
 *
 * Every collection of the old cells sets anew how far the heap may grow until
 * the next one (heap_soft_set).  What counts for that is all the heap keeps,
 * the memory outside it that its bodies own included.  The limit is one of the
 * cells alone, and has two steps: past the first the heap collects sooner and
 * asks the engine to drop its caches, and an eighth above it an allocation
 * fails.  As with memory, one that keeps failing does not collect every time.
 * A copy never fails, and may take the heap past that by the young cells there
 * are; so the nursery is closed from there on, and what a program that never
 * fills it keeps in each callback comes to an end, too.
 */

#if VM_HEAP_NEW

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

/* What is made elsewhere after a copy that found no memory, before another is tried. */
#define SPACE_COPY_WAIT		((size_t)64U * 1024U)

/* The old cells are collected again for want of memory after this part of the heap was made: one in so many bytes. */
#define SPACE_SHORT_PART	32U

/* For a large cell they are too, after this many times as long as the last collection of them took. */
#define SPACE_SHORT_REST	10U

/* An allocation fails when the cells would pass the limit by more than this part of it. */
#define SPACE_LIMIT_OVER	8U

/* What the cells grow by after a collection that left them near or past the limit, before that is a reason for another: this part of it. */
#define SPACE_LIMIT_STEP	64U

/* The least room to grow that much live memory leaves a heap: this part of the limit. */
#define SPACE_SOFT_STEP		16U

/* The fixed cells that nothing reaches are worth a collection of their own when they are more than this part of all, */
#define SPACE_HELD_PART		32U

/* and more than this part of the least use at which the old cells are collected. */
#define SPACE_HELD_FLOOR	4U

/* A wait at the end of a round in which the old cells may be collected early, in microseconds. */
#define SPACE_WAIT_LONG		30000

/* The largest number VM_GC_YOUNG takes, in KiB: 1 GiB. */
#define SPACE_KIB_MOST		((uint64_t)1024U * 1024U)

/*
 * Whether the calling thread is one that must not make a cell: a thread that
 * works beside others on data that is the heap's for all of them.  Each thread
 * has its own.
 *
 * In a shared library it takes a call to read it, about as long as all else an
 * allocation in the nursery does.  So that one does not look at it, and who
 * wants it looked at closes the nursery.
 */
static PORTABLE_THREAD_LOCAL int space_forbidden;

/* Forward declarations. */
static void space_config_default(struct heap_config *config);
static int space_mode_read(const char *name, uint64_t most, uint64_t *number);
static void space_young_read(struct heap_config *config);
static uint64_t space_number(const char *name, const char *text, const char **end, uint64_t most);
static void space_finalize(struct heap_space *space, struct vm_cell *cell, void *context);
static PORTABLE_ALWAYS_INLINE struct vm_cell *space_new_next(struct heap_space *space, const struct vm_cell_type *type, size_t bytes);
static struct vm_cell *space_new_slow(struct heap_space *space, const struct vm_cell_type *type, size_t bytes);
static int space_may_collect(const struct heap_space *space);
static int space_collect(struct heap_space *space, int old, int release);
static int space_grown(const struct heap_space *space);
static void space_verify(struct heap_space *space, const char *when, int marked);
static int space_collect_counted(struct heap_space *space, int old, int release);
static void space_short_collect(struct heap_space *space, size_t bytes, int small);
static void space_short_settle(struct heap_space *space, uint64_t before);
static struct vm_cell *space_place_short(struct heap_space *space, size_t bytes, int small);
static int space_short_worth(struct heap_space *space, unsigned kind);
static int space_rested(const struct heap_space *space);
static void space_short_count(struct heap_space *space, size_t bytes, int made);
static int space_limit_keep(struct heap_space *space, size_t bytes, int small, int may_collect);
static uint64_t space_limit_most(const struct heap_space *space);
static int space_limit_near(const struct heap_space *space);
static int space_made(const struct heap_space *space);
static void space_grown_look(struct heap_space *space);
static int space_old_wanted(const struct heap_space *space, int release, int64_t wait_us);
static uint64_t space_early(const struct heap_space *space, int64_t wait_us);
static int space_wait_brief(const struct heap_space *space, int64_t wait_us);
static int space_pressure(struct heap_space *space);
static int space_may_release(const struct heap_space *space);
static uint64_t space_outside(const struct heap_space *space);
static uint64_t space_use(const struct heap_space *space);
static int space_fits(const struct heap_space *space, size_t bytes);
static struct vm_cell *space_place(struct heap_space *space, size_t bytes);
static struct vm_cell *space_place_last(struct heap_space *space, size_t bytes, int small);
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
	if (error == EINVAL) {
		fprintf(stderr, "browser: gc: a nursery of %lu bytes, halves of %lu and chunks of %lu do not go with large cells from %lu on\n",
			(unsigned long)space->config.nursery_bytes,
			(unsigned long)space->config.graduate_bytes,
			(unsigned long)space->config.chunk_bytes,
			(unsigned long)space->config.large_bytes);
	}

	/* Without them there is no heap. */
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
	heap_soft_set(space);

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

	/* Nor does a thread read it any more. */
	assert(space->closed == 0U);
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
 * It tenures only what does not fit the half, whatever VM_GC_AGE says: a run
 * that is to tenure much sets VM_GC_YOUNG small and VM_GC_AGE=1, without it.
 * VM_GC_VERIFY=1 or 2: a check around each collection, which ends the program
 * at an error or reports it.
 * VM_GC_BODIES=n: the fixed cells freed at every n-th place that may, and
 * poisoned.
 * VM_GC_FAIL=n: no memory for the n-th request.
 * VM_GC_YOUNG=n[,m]: a nursery of n KiB, and halves of m KiB.
 * VM_GC_AGE=n: the copy that tenures a cell.  Up to 65535, which is as far as
 * a cell counts its copies; with more no number of them tenures it.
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
 *
 * With release a heap that is still near its limit asks the engine to drop its
 * caches, and collects once more when there were any: what they kept comes free
 * only here.
 */
void
heap_collect(
	struct heap_space *space,
	int old,
	int release)
{
	uint64_t before;
	int dropped;
	int near;
	int error;

	assert(!space->young_counted);
	assert(!space_forbidden);

	/* The program goes on after it, and what a marking counted is not so any more then. */
	before = space_outside(space);
	error = space_collect(space, old, release);
	space->young_counted = 0;

	/* The caches go before the limit is there. */
	near = space_limit_near(space);
	if (old && release && near) {
		dropped = space_pressure(space);
		if (dropped) {
			(void)space_collect(space, old, release);
			space->young_counted = 0;
		}
	}

	/* What an old one frees may end the waiting for memory. */
	if (old) {
		space_short_settle(space, before);
		return;
	}

	/* A copy that emptied the nursery ends it for the cells that are made there; it frees nothing for a large one. */
	if (error == 0)
		space->short_of &= ~HEAP_SHORT_SMALL;
}

/*
 * Collects where the engine comes out of a callback, when few of the young
 * cells are in use as a rule: those, and the old ones when that is wanted or
 * will be soon.
 *
 * The caller comes here at the end of every callback, and the heap decides
 * whether to skip the young cells: only when none was made since the last copy,
 * in the nursery or elsewhere.  Such an end leaves the ages of the cells as they
 * are.  All the rest is done every time.
 *
 * release: whether fixed cells may be freed.  It does nothing where the heap
 * must not collect, or within a collection.
 */
void
heap_callback_end(
	struct heap_space *space,
	int release)
{
	uint64_t before;
	int may_collect;
	int wanted;
	int made;

	/* No callback runs while other threads read the heap. */
	assert(space->closed == 0U);

	/* The caller of the callback may be in a stretch that must not collect. */
	may_collect = space_may_collect(space);
	if (!may_collect || space->collecting)
		return;

	/* It is counted, whatever comes of it. */
	space->counts.callbacks++;

	/* The table of pins grows here, where a refusal ends nothing. */
	(void)vm_pin_ready((struct vm_heap *)(void *)space);

	/* This is one of the places a test counts. */
	if (release)
		heap_place_count(space);

	/*
	 * The young cells.  Without a new one the nursery is empty, as after a
	 * copy, and the use may have changed all the same, by what the cells own
	 * outside the heap.
	 */
	before = space->counts.copies;
	made = space_made(space);
	if (made) {
		heap_collect(space, 0, 0);
	} else {
		space->short_of &= ~HEAP_SHORT_SMALL;
		space_grown_look(space);
	}

	/* The next round may be long in coming, and this one may go on for many callbacks. */
	wanted = space_old_wanted(space, release, 0);
	if (!wanted)
		return;

	/* The old ones, for which the young ones are not copied again. */
	if (space->counts.copies != before)
		space->just_copied = 1;
	heap_collect(space, 1, release);
}

/*
 * Collects the young cells, whether any was made since the last time or not.
 *
 * It does nothing where the heap must not collect, or within a collection.
 */
void
heap_young_collect(
	struct heap_space *space)
{
	int may_collect;

	/* Nobody asks while other threads read the heap. */
	assert(space->closed == 0U);

	/* A later place does it. */
	may_collect = space_may_collect(space);
	if (!may_collect || space->collecting)
		return;

	/* The table of pins grows here, where a refusal ends nothing. */
	(void)vm_pin_ready((struct vm_heap *)(void *)space);
	heap_collect(space, 0, 0);
}

/*
 * Counts bytes outside the heap that a cell of it keeps from now on, or, when
 * bytes is below 0, no longer keeps.
 *
 * It never collects.  More of them may ask for a collection at the next place
 * for one, but not from within one: a finalize that gives them back is part of
 * what was asked for.
 */
void
vm_heap_external(
	struct vm_heap *heap,
	ptrdiff_t bytes)
{
	struct heap_space *space;
	size_t given;

	assert(!space_forbidden);

	/* Less is no reason for anything; the next collection sets by it how far the heap may grow. */
	space = heap_space_of(heap);
	if (bytes < 0) {
		given = (size_t)0U - (size_t)bytes;
		assert(given <= space->external_used);

		/* More than there were would count as nearly all there can be. */
		if (given > space->external_used)
			given = space->external_used;

		/* The rest is what is still kept. */
		space->external_used -= given;
		return;
	}

	/* They count like the bytes of the cells. */
	assert((size_t)bytes <= SIZE_MAX - space->external_used);
	space->external_used += (size_t)bytes;

	/* The collection that runs looks at them at its end. */
	if (space->collecting)
		return;

	/* The heap may have come to the size it was to grow to. */
	heap_size_look(space);
}

/*
 * Asks for a collection at the next place that may free fixed cells, for a
 * reason (HEAP_DUE_); 0 says once more what was asked for before, after the
 * engine may have lost it.
 *
 * While the heap is lent the engine is not told: who has it then may hold a
 * lock.  The lender calls this with 0 when it has the heap back.
 */
void
heap_due_raise(
	struct heap_space *space,
	unsigned reason)
{
	/* The reason stays until a collection has seen to it. */
	space->due |= reason;
	if (space->due == 0U || space->lent != 0U)
		return;

	/* The engine makes its running code look. */
	if (space->hooks.due != NULL)
		space->hooks.due(space->hooks.context, 1);
}

/*
 * Takes back the reasons for a collection that one has seen to; the engine is
 * told when none is left.
 */
void
heap_due_clear(
	struct heap_space *space,
	unsigned reasons)
{
	unsigned before;

	/* The others stay. */
	before = space->due;
	space->due &= ~reasons;
	if (before == 0U || space->due != 0U)
		return;

	/* The running code need not look any more. */
	if (space->hooks.due != NULL)
		space->hooks.due(space->hooks.context, 0);
}

/*
 * Tells whether the old cells are to be collected at a place where the engine
 * looks; the caller does it, by heap_collect with the same release.  It changes
 * nothing.
 *
 * release: whether fixed cells may be freed here.  Where they may not, those
 * that nothing reaches are no reason to collect: they would only be kept again.
 * Where the heap must not collect at all the answer is 0, and what is wanted
 * stays so.
 */
int
heap_due_look(
	const struct heap_space *space,
	int release)
{
	unsigned reasons;
	int may_collect;

	/* Nothing comes to such a place while other threads read the heap. */
	assert(space->closed == 0U);

	/* A later place does it. */
	may_collect = space_may_collect(space);
	if (!may_collect || space->collecting)
		return 0;

	/* What is worth it here. */
	reasons = space->due;
	if (!release)
		reasons &= ~HEAP_DUE_BODY;

	/* Nothing is wanted. */
	if (reasons == 0U)
		return 0;

	/* The collection clears what it has seen to. */
	return 1;
}

/*
 * Counts a place that may free fixed cells, for the test that has them freed at
 * one such place in so many (modes.bodies): there it asks for that itself, before
 * the engine looks.
 */
void
heap_place_count(
	struct heap_space *space)
{
	/* As a rule the heap knows what is worth it. */
	if (space->modes.bodies == 0U)
		return;

	/* Not every place, for a large page. */
	space->place_count++;
	if (space->place_count < space->modes.bodies)
		return;

	/* This one frees them. */
	space->place_count = 0;
	heap_due_raise(space, HEAP_DUE_BODY);
}

/*
 * Collects the old cells at the end of a round, where little is in use, when
 * that is wanted or will be soon.
 *
 * release: whether fixed cells may be freed.  wait_us: how long nothing is to
 * be done, in microseconds, or less than 0 for ever.  Within a wait that is too
 * short for a collection only what was asked for is done, so that a heap that
 * grows on is still collected at its soft limit.  It does nothing where the heap
 * must not collect.
 */
void
heap_turn_end(
	struct heap_space *space,
	int release,
	int64_t wait_us)
{
	int may_collect;
	int wanted;

	/* A round ends after all that it handed out. */
	assert(space->closed == 0U);

	/* The heap is lent, or this is within a stretch that must not collect. */
	may_collect = space_may_collect(space);
	if (!may_collect || space->collecting)
		return;

	/* The table of pins grows here, where a refusal ends nothing. */
	(void)vm_pin_ready((struct vm_heap *)(void *)space);

	/* This is one of the places a test counts. */
	if (release)
		heap_place_count(space);

	/* Here it costs the least. */
	wanted = space_old_wanted(space, release, wait_us);
	if (wanted)
		heap_collect(space, 1, release);
}

/*
 * Sets how far the heap may grow before the old cells are collected again,
 * after a collection of them and for a new heap.
 *
 * It may grow to twice what lives, and to the least that is worth a collection;
 * but with much that lives only by a half of what is left to the limit, so that
 * something is done before the limit is there, and never by less than a small
 * part of the limit, for else the collections would follow one another there.
 */
void
heap_soft_set(
	struct heap_space *space)
{
	uint64_t limit;
	uint64_t inside;
	uint64_t used;
	uint64_t held;
	uint64_t live;
	uint64_t soft;
	uint64_t step;
	uint64_t room;
	int worth;

	/* What lives is what is there without the fixed cells that were kept though nothing reaches them, nor what only they reach. */
	used = space_use(space);
	held = (uint64_t)space->counts.held_bytes + (uint64_t)space->held_reached;
	live = 0;
	if (held < used)
		live = used - held;

	/* Twice as much, or the least. */
	soft = 2U * live;
	if (soft < space->config.old_floor_bytes)
		soft = space->config.old_floor_bytes;

	/* Half of what is left to the limit, or the small part of it. */
	limit = space->config.limit_bytes;
	step = limit / SPACE_SOFT_STEP;
	room = step;
	if (live < limit && (limit - live) / 2U > step)
		room = (limit - live) / 2U;

	/* The memory outside the heap has no limit: where only that is past it, twice as much is right. */
	inside = space_outside(space);
	if ((live <= limit || inside > limit) && soft > live + room)
		soft = live + room;

	/* What was kept is there all the same, and leaves room to grow besides. */
	if (held != 0U) {
		/* Little of it is no reason of its own (HEAP_DUE_BODY), and need not put this one off by much. */
		room = step;
		worth = heap_held_worth(space) ||
		    (held > space->config.old_floor_bytes / SPACE_HELD_FLOOR && held > used / SPACE_HELD_PART);
		if (!worth && room > live / 4U)
			room = live / 4U;

		/* The use is not past it from the start. */
		if (soft < used + room)
			soft = used + room;
	}

	/* A program of 32 bits cannot use more anyway. */
	if (soft > SIZE_MAX)
		soft = SIZE_MAX;

	/* A round's end goes by the part of the way that was made from here to there. */
	space->soft = (size_t)soft;
	space->soft_from = used;

	/* The limit itself, or as little past what is there. */
	space->limit_next = space->config.limit_bytes;
	if (inside + limit / SPACE_LIMIT_STEP > limit)
		space->limit_next = (size_t)(inside + limit / SPACE_LIMIT_STEP);
}

/*
 * Tells whether the fixed cells that the last collection kept, though nothing
 * reached them, are so many that they are worth another one.
 */
int
heap_held_worth(
	const struct heap_space *space)
{
	uint64_t used;

	/* For a few the old cells would be collected twice each time. */
	if (space->counts.held_bytes <= space->config.old_floor_bytes / SPACE_HELD_FLOOR)
		return 0;

	/* So they would for a small part of a large heap. */
	used = space_use(space);
	if (space->counts.held_bytes <= used / SPACE_HELD_PART)
		return 0;

	/* They are. */
	return 1;
}

/*
 * Asks for a collection of the old cells when the heap has grown past what the
 * last one left it: for whoever makes it larger, and does not collect.
 */
void
heap_size_look(
	struct heap_space *space)
{
	int grown;

	/* There is room to grow. */
	grown = space_grown(space);
	if (!grown)
		return;

	/* The next place for it sees to that. */
	heap_due_raise(space, HEAP_DUE_SIZE);
}

/*
 * Tells whether the cells may grow by bytes bytes: as long as that is not far
 * past the limit.
 */
int
heap_limit_allows(
	const struct heap_space *space,
	size_t bytes)
{
	uint64_t used;
	uint64_t most;

	/* What there is, and the new ones, whose size may be any. */
	most = space_limit_most(space);
	used = space_outside(space);
	if (bytes > most || used > most - bytes)
		return 0;

	/* They may. */
	return 1;
}

/*
 * Asks for a collection of the old cells at the next place that may free
 * fixed cells, for an allocation that found no memory and may not collect
 * itself.  One that comes soon after the last such collection does not ask: a
 * program that is refused again and again must not spend its time collecting.
 */
void
heap_short_raise(
	struct heap_space *space)
{
	int rested;

	/* The last one was tried in vain, or the program has let nothing go since, as far as the time tells. */
	rested = space_rested(space);
	if (!rested)
		return;

	/* The fixed cells nothing refers to are freed by that collection alone; a copy is none, whatever it frees. */
	heap_due_raise(space, HEAP_DUE_SHORT);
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

/*
 * Forbids (1) or allows (0) the calling thread to make a cell of any kind, in
 * whatever heap: an assertion stops one that does.  Reports what it was, to be
 * put back.
 */
int
vm_cell_forbid(
	int forbid)
{
	int before;

	/* What it was, for a stretch within another one. */
	before = space_forbidden;
	space_forbidden = 0;
	if (forbid)
		space_forbidden = 1;

	/* The caller puts it back. */
	return before;
}

/*
 * Closes the nursery, for the thread that has the heap, until vm_nursery_open
 * was called as often as this: every allocation goes the long way, where an
 * assertion stops it, whoever makes it.
 */
void
vm_nursery_close(
	struct vm_heap *heap)
{
	struct heap_space *space;

	/* The others only read. */
	assert(!space_forbidden);

	/* No allocation finds room. */
	space = heap_space_of(heap);
	space->closed++;
	space_nursery_open(space);
}

/*
 * Ends what vm_nursery_close began last, when nobody else reads the heap any
 * more.
 */
void
vm_nursery_open(
	struct vm_heap *heap)
{
	struct heap_space *space;

	/* The others only read. */
	assert(!space_forbidden);

	/* An end without its beginning would end a caller's. */
	space = heap_space_of(heap);
	assert(space->closed != 0U);

	/* The last one opens what is left of the nursery. */
	space->closed--;
	space_nursery_open(space);
}

/* Tells whether the calling thread must not make a cell (vm_cell_forbid). */
int
heap_is_forbidden(void)
{
	/* The mark is the thread's own. */
	return space_forbidden;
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

	/* The class of a body frees what the body owns, and another type what its cell does. */
	if ((cell->type->flags & VM_CELL_NATIVE) != 0U) {
		heap_native_finalize(space, (struct vm_native *)(void *)cell);
	} else if (cell->type->finalize != NULL) {
		cell->type->finalize((struct vm_heap *)(void *)space, cell);
	}
}

/*
 * Makes a cell of the next bytes of the nursery, or reports NULL where that is
 * not to be: without room, for a large cell, and while the nursery is closed.
 * It never collects.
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
	assert(!space->young_counted);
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
 * copy, the tenured cells, all of them after the old cells were collected,
 * and the spare chunks.
 */
static struct vm_cell *
space_new_slow(
	struct heap_space *space,
	const struct vm_cell_type *type,
	size_t bytes)
{
	struct vm_cell *cell;
	uint64_t most;
	unsigned kind;
	int may_collect;
	int allowed;
	int small;
	int fits;
	int over;
	int worth;
	int young;
	int fail;

	/* A thread that only reads makes no cell, and who has ephemerons is visited for them. */
	assert(!space_forbidden);
	assert(type->weak == NULL || (type->flags & (VM_CELL_LEAF | VM_CELL_NATIVE)) == 0U);

	/* Nor does the one that has the heap while others read it, for a copy would move what they look at. */
	assert(space->closed == 0U);

	/* Refuses a size that would wrap when it is rounded up. */
	if (bytes > SIZE_MAX - 7U)
		return NULL;

	/* The size the header can say, and whether that is a large one. */
	bytes = (bytes + 7U) & ~(size_t)7U;
	small = 0;
	kind = HEAP_SHORT_LARGE;
	if (bytes < space->config.large_bytes) {
		small = 1;
		kind = HEAP_SHORT_SMALL;
	}

	/* No collection makes a place for a size the header cannot say. */
	if ((uint64_t)bytes / 8U > (uint64_t)UINT32_MAX)
		return NULL;

	/* Nor for one that would be past the limit in a heap without any other cell. */
	most = space_limit_most(space);
	if (bytes > most)
		return NULL;

	/* A test may have the allocation itself fail, wherever its place would be. */
	fail = heap_fail_now(space);
	if (fail)
		return NULL;

	/* Nothing is collected where the program may not; elsewhere the test of moving does at an allocation of any size. */
	may_collect = space_may_collect(space);

	/* The test of moving. */
	if (may_collect && space->modes.move != 0U) {
		space->move_count++;
		if (space->move_count >= space->modes.move) {
			space->move_count = 0;
			heap_collect(space, 0, 0);
		}
	}

	/*
	 * The limit is looked at where the cell, or what a copy tenures to make
	 * room for it, makes the heap larger; and for every cell in a heap that
	 * a copy has taken past it.
	 */
	allowed = 1;
	fits = space_fits(space, bytes);
	over = !heap_limit_allows(space, 0);
	if (!small || !fits || over)
		allowed = space_limit_keep(space, bytes, small, may_collect);

	/* A full nursery is emptied by a copy, unless one has just found too little memory; the table of pins grows here, where a refusal ends nothing. */
	fits = space_fits(space, bytes);
	if (allowed && small && !fits && may_collect && space->copy_wait == 0U) {
		(void)vm_pin_ready((struct vm_heap *)(void *)space);
		heap_collect(space, 0, 0);
	}

	/* Takes the place there is; only without any are the old cells collected. */
	cell = NULL;
	if (allowed)
		cell = space_place(space, bytes);

	/* That is not done for each cell that finds none. */
	if (allowed && cell == NULL && may_collect) {
		worth = space_short_worth(space, kind);
		if (worth)
			cell = space_place_short(space, bytes, small);
	}

	/* What is kept for a copy is memory too. */
	if (allowed && cell == NULL)
		cell = space_place_last(space, bytes, small);

	/* There is none, and the heap is whole; what was asked for counts no more than a cell that is not large. */
	if (cell == NULL) {
		space->counts.cells_refused++;
		if (small)
			space_short_count(space, bytes, 0);
		else
			space_short_count(space, space->config.large_bytes, 0);

		/* The caller goes on without the cell. */
		return NULL;
	}

	/* The header has its size, and says whether the cell is large. */
	cell->type = type;
	cell->gc |= space->head.color;

	/* The next copy looks for the young cells its maker puts in one that is not young. */
	young = vm_cell_is_young((struct vm_heap *)(void *)space, cell);
	if (!young && (type->flags & VM_CELL_LEAF) == 0U)
		heap_remember_cell(space, cell);

	/* What is made outside the nursery brings the next try of a collection nearer, and may be all the heap was to grow by. */
	if (!young) {
		space->made_outside++;
		space_short_count(space, bytes, 1);
		heap_size_look(space);
	}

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

/*
 * Runs a collection, as heap_collect does, for a caller that may run another
 * right after it: what a marking counted (young_counted) stays for that one.
 *
 * Returns 0, or ENOMEM for a copy that did not begin.
 */
static int
space_collect(
	struct heap_space *space,
	int old,
	int release)
{
	int error;

	assert(space->no_gc == 0U);
	assert(space->lent == 0U);
	assert(space->closed == 0U);
	assert(!space->collecting);

	/* From here on an allocation is an error: a visit or a finalize has made it. */
	space->collecting = 1;

	/* The collection, or between two checks: of what the program did since the last one, and of what this one did. */
	if (space->modes.verify == 0U) {
		error = space_collect_counted(space, old, release);
	} else {
		space_verify(space, "before a collection", 0);
		error = space_collect_counted(space, old, release);
		space_verify(space, "after a collection", old);
	}

	/* The cells are made where the collection left the nursery. */
	space->collecting = 0;
	space_nursery_open(space);

	/* What is left tells when the old cells are collected again. */
	if (old) {
		/* Unreached fixed cells that retain a large moving subgraph (such as detached realms) still merit a covered body collection. */
		if (!release && space->held_reached != 0U) {
			uint64_t held;

			held = (uint64_t)space->counts.held_bytes + (uint64_t)space->held_reached;
			if (held > space->config.old_floor_bytes / SPACE_HELD_FLOOR &&
			    held > space_use(space) / SPACE_HELD_PART)
				heap_due_raise(space, HEAP_DUE_BODY);
		}
		heap_soft_set(space);
		return error;
	}

	/* What a copy tenured may be reason enough for that, and what died with the young cells, or they owned outside the heap, may have been all the reason there was. */
	space_grown_look(space);

	/* Succeeded, or the copy found no memory. */
	return error;
}

/* Tells whether a cell was made since the last copy; the test of moving has the cells move as if one were each time. */
static int
space_made(
	const struct heap_space *space)
{
	/* The nursery begins anew at each copy. */
	if (space->head.nursery_next != space->young)
		return 1;

	/* One that is large, fixed, or made among the tenured ones. */
	if (space->made_outside != 0U)
		return 1;

	/* The test looks for addresses that a copy makes wrong. */
	if (space->modes.move != 0U)
		return 1;

	/* None was. */
	return 0;
}

/* Has the old cells collected for the size of the heap, or no longer, by what it uses now. */
static void
space_grown_look(
	struct heap_space *space)
{
	int grown;

	/* The next place does it, and the other reasons stay. */
	grown = space_grown(space);
	if (grown)
		heap_due_raise(space, HEAP_DUE_SIZE);
	else
		heap_due_clear(space, HEAP_DUE_SIZE);
}

/*
 * Tells whether to collect the old cells at a place where little is in use:
 * when that was asked for, or will be soon, in the middle of a script perhaps.
 *
 * release and wait_us are those of heap_turn_end.  After a collection it says so
 * again only when the heap has grown by a part of what was left to it, whatever
 * that collection had to keep.
 */
static int
space_old_wanted(
	const struct heap_space *space,
	int release,
	int64_t wait_us)
{
	uint64_t early;
	uint64_t used;
	int wanted;
	int brief;

	/* What was asked for. */
	wanted = heap_due_look(space, release);
	if (wanted)
		return 1;

	/* It is far from that. */
	early = space_early(space, wait_us);
	used = space_use(space);
	if (used <= early)
		return 0;

	/* A wait that ends before the collection would is not used for it. */
	brief = space_wait_brief(space, wait_us);
	if (brief)
		return 0;

	/* It is near. */
	return 1;
}

/* Tells whether the heap has grown past what the last collection of the old cells left it. */
static int
space_grown(
	const struct heap_space *space)
{
	uint64_t used;

	/* All that it keeps. */
	used = space_use(space);
	if (used > space->soft)
		return 1;

	/* The cells alone, at the limit. */
	used = space_outside(space);
	if (used > space->limit_next)
		return 1;

	/* It has not. */
	return 0;
}

/* Checks the heap, as heap_verify does, and leaves the time that takes out of what has gone by since the last collection of the old cells and any active task deadline. */
static void
space_verify(
	struct heap_space *space,
	const char *when,
	int marked)
{
	uint64_t began;
	uint64_t took;

	/* When to collect again or end a task is not to depend on the check. */
	began = wb_os_monotonic_ns();
	heap_verify(space, when, marked);
	took = wb_os_monotonic_ns() - began;
	space->old_ended += took;
	if (space->verify_deadline != NULL && *space->verify_deadline != 0U)
		*space->verify_deadline += took;
}

/* Runs a collection, and counts it and the time it took: 0, or ENOMEM for a copy that did not begin. */
static int
space_collect_counted(
	struct heap_space *space,
	int old,
	int release)
{
	uint64_t began;
	uint64_t took;
	int error;

	/* The time is that of the collection alone. */
	began = wb_os_monotonic_ns();
	error = 0;
	if (old) {
		heap_old(space, release);
		space->old_ended = wb_os_monotonic_ns();
		space->old_took = space->old_ended - began;
		space->counts.olds++;
		space->counts.old_time += space->old_took;
		if (space->old_took > space->counts.old_most)
			space->counts.old_most = space->old_took;

		/* A copy may find what it freed. */
		space->copy_wait = 0;
	} else {
		error = heap_copy(space);
		took = wb_os_monotonic_ns() - began;
		space->counts.copy_time += took;
		if (took > space->counts.copy_most)
			space->counts.copy_most = took;

		/* One that did not begin is none, and is not tried again at once. */
		if (error == 0) {
			space->counts.copies++;
			space->copy_wait = 0;
		} else {
			space->counts.copies_refused++;
			space->copy_wait = SPACE_COPY_WAIT;
		}
	}

	/* Succeeded, or the copy found no memory. */
	return error;
}

/* Collects the old cells for want of memory for a cell of bytes bytes, and then, for a small one, the young ones with what that has told of them. */
static void
space_short_collect(
	struct heap_space *space,
	size_t bytes,
	int small)
{
	int fits;

	/* What the marking counted is for the copy that follows it at once. */
	(void)space_collect(space, 1, 0);
	fits = space_fits(space, bytes);
	if (small && !fits)
		(void)space_collect(space, 0, 0);

	/* The program goes on, and the count is not so any more. */
	space->young_counted = 0;

	/* What is made from here on tells whether to do it again. */
	space->short_since = 0;
	space->short_asked = 0;

	/* A large cell is not made in the nursery, whatever became of that. */
	if (!small) {
		space->short_of |= HEAP_SHORT_LARGE;
		return;
	}

	/* A nursery that is empty again is worth it every time; else there is nothing for a large cell either. */
	fits = space_fits(space, bytes);
	if (fits)
		space->short_of &= ~HEAP_SHORT_SMALL;
	else
		space->short_of |= HEAP_SHORT_SMALL | HEAP_SHORT_LARGE;
}

/*
 * Takes a place for a cell of bytes bytes after a collection of the old cells
 * for want of memory; when that is not enough the engine drops its caches, and
 * if it had any it is done once more.
 *
 * Returns NULL when there is no memory all the same.
 */
static struct vm_cell *
space_place_short(
	struct heap_space *space,
	size_t bytes,
	int small)
{
	struct vm_cell *cell;
	int dropped;

	/* What nothing reaches is enough, as a rule. */
	space_short_collect(space, bytes, small);
	cell = space_place(space, bytes);
	if (cell != NULL)
		return cell;

	/* The memory of the caches may be all that it takes, or what they kept in the heap. */
	dropped = space_pressure(space);
	if (dropped) {
		space->short_of = 0;
		cell = space_place(space, bytes);
		if (cell == NULL) {
			space_short_collect(space, bytes, small);
			cell = space_place(space, bytes);
		}
	}

	/* No fixed cell was freed, nor what only such a one refers to; the next place that may does that. */
	heap_due_raise(space, HEAP_DUE_BODY);
	return cell;
}

/*
 * Settles for which cells there may be memory after a collection of the old
 * ones that no allocation asked for.  before: what was outside the nursery
 * when it began.
 */
static void
space_short_settle(
	struct heap_space *space,
	uint64_t before)
{
	uint64_t after;

	/* A fair part of the heap is free: every cell may find a place, or is worth another collection. */
	after = space_outside(space);
	if (after < before && before - after >= before / SPACE_SHORT_PART) {
		space->short_of = 0;
		return;
	}

	/* The cells of the nursery have a place when it is empty. */
	if (space->head.nursery_next == space->young)
		space->short_of &= ~HEAP_SHORT_SMALL;

	/* For the others it is one more collection that did not help. */
	space->short_since = 0;
	space->short_asked = 0;
}

/*
 * Tells whether to collect the old cells for want of a place for a cell of a
 * kind (HEAP_SHORT_): not when that did not help and little was made since.
 *
 * A cell that is not small gets one more at once after each that this grants
 * it: a script that was refused may have let go of enough, which nothing but a
 * collection shows.
 */
static int
space_short_worth(
	struct heap_space *space,
	unsigned kind)
{
	uint64_t used;
	uint64_t since;
	int rested;

	/* What it would look at, the young cells included. */
	used = space_outside(space);
	used += (uint64_t)(space->head.nursery_next - space->young);

	/* It was not done for a small cell yet, or it helped, or a fair part of that was made since, or asked for in vain. */
	since = space->short_since;
	if (kind == HEAP_SHORT_SMALL) {
		since += space->short_asked;
		if ((space->short_of & kind) == 0U || since >= used / SPACE_SHORT_PART)
			return 1;

		/* It would find what it found, as far as a small cell can tell. */
		return 0;
	}

	/* The same for the others, but for what was asked for; and large ones may have been let go since, which only the time says. */
	rested = space_rested(space);
	if ((space->short_of & kind) == 0U || since >= used / SPACE_SHORT_PART || rested) {
		space->short_again = 1;
		return 1;
	}

	/* The one more there is. */
	if (space->short_again) {
		space->short_again = 0;
		return 1;
	}

	/* Not yet. */
	return 0;
}

/* Tells whether the last collection of the old cells is so long ago that another one costs a small part of the time. */
static int
space_rested(
	const struct heap_space *space)
{
	uint64_t now;

	/* The time since is many times what it took. */
	now = wb_os_monotonic_ns();
	if ((now - space->old_ended) / SPACE_SHORT_REST > space->old_took)
		return 1;

	/* It is not. */
	return 0;
}

/* Counts bytes that were made outside the nursery, or else asked for in vain. */
static void
space_short_count(
	struct heap_space *space,
	size_t bytes,
	int made)
{
	/* Until the old cells may be collected again for want of memory. */
	if (made)
		space->short_since += bytes;
	else
		space->short_asked += bytes;

	/* Until a copy may be tried again. */
	if (space->copy_wait > bytes)
		space->copy_wait -= bytes;
	else
		space->copy_wait = 0;
}

/*
 * Sees to the limit before a cell of bytes bytes, small or not, makes the heap
 * larger, and tells whether it may.
 *
 * Where a place that may free fixed cells comes soon the collection is left to
 * it; else it is made here, and keeps those.  A cell that is refused is worth
 * one no more often than a cell without memory, and only after the engine was
 * asked for its caches.
 */
static int
space_limit_keep(
	struct heap_space *space,
	size_t bytes,
	int small,
	int may_collect)
{
	uint64_t used;
	int allowed;
	int release;
	int dropped;
	int before;
	int worth;
	int near;

	/* The limit is far away, or not as far behind as to look at it again. */
	used = space_outside(space);
	allowed = heap_limit_allows(space, bytes);
	if (allowed && used + bytes <= space->limit_next)
		return 1;

	/* A later place sees to it: a cell that is made asks for one (heap_size_look), and one that is refused not so soon after the last. */
	if (!may_collect) {
		if (!allowed)
			heap_short_raise(space);

		/* It is made, or not. */
		return allowed;
	}

	/* That place is near, when no function waits for which it could not free all: the cell asks for it. */
	release = space_may_release(space);
	if (allowed && release)
		return 1;

	/* One that is refused is not collected for again soon, nor is a large one that is not: there may be no memory for it, and then the heap does not grow and the next is here again. */
	before = allowed;
	if (before) {
		worth = 1;
		if (!small)
			worth = space_short_worth(space, HEAP_SHORT_LARGE);
	} else {
		worth = space_short_worth(space, HEAP_SHORT_LIMIT);
	}

	/* What nothing reaches goes, but for the fixed cells; the copy has tenured some, too. */
	if (worth) {
		space_short_collect(space, bytes, small);
		allowed = heap_limit_allows(space, bytes);

		/* Near the limit the caches are asked for at each place that may free what they kept; for one cell that is most of the limit, here. */
		near = space_limit_near(space);
		if (!allowed && !near) {
			dropped = space_pressure(space);
			if (dropped)
				space_short_collect(space, bytes, small);
		}

		/* The caches go at the first step, too; what they kept comes free where fixed cells may. */
		used = space_outside(space);
		if (before && used > space->config.limit_bytes)
			(void)space_pressure(space);

		/* There may be enough room now, or less than before: who drops the caches may have made a cell. */
		used = space_outside(space);
		allowed = heap_limit_allows(space, bytes);

		/* That place is asked for. */
		if (!allowed || used > space->config.limit_bytes)
			heap_due_raise(space, HEAP_DUE_BODY);
	}

	/* The cell is made. */
	if (allowed) {
		space->short_of &= ~HEAP_SHORT_LIMIT;
		return 1;
	}

	/* The next one waits. */
	space->short_of |= HEAP_SHORT_LIMIT;
	return 0;
}

/* Reports the bytes that the cells never pass by an allocation: an eighth more than the limit. */
static uint64_t
space_limit_most(
	const struct heap_space *space)
{
	uint64_t limit;

	/* A program of 32 bits could not say it in its sizes. */
	limit = space->config.limit_bytes;
	return limit + limit / SPACE_LIMIT_OVER;
}

/* Tells whether the cells are near the limit, or past it: over three quarters of it. */
static int
space_limit_near(
	const struct heap_space *space)
{
	uint64_t limit;
	uint64_t used;

	/* A fourth of it is left to grow by until it is there. */
	limit = space->config.limit_bytes;
	used = space_outside(space);
	if (used > limit - limit / 4U)
		return 1;

	/* It is far away. */
	return 0;
}

/*
 * Reports the use past which the end of a round, or of a callback, collects the
 * old cells without having been asked: three quarters of the soft limit, or a
 * half when nothing is to be done for a while.
 *
 * Near the limit that is less than what the last collection left; so it is never
 * less than a part of the way from there to the soft limit, too.
 */
static uint64_t
space_early(
	const struct heap_space *space,
	int64_t wait_us)
{
	uint64_t early;
	uint64_t way;

	/* A collection leaves room to grow, but a size may be too small to say it. */
	early = space->soft;
	way = 0;
	if (early > space->soft_from)
		way = early - space->soft_from;

	/* The time costs nobody anything. */
	if (wait_us < 0 || wait_us >= SPACE_WAIT_LONG) {
		early /= 2U;
		way /= 4U;
	} else {
		early -= early / 4U;
		way /= 2U;
	}

	/* The later of the two. */
	if (early < space->soft_from + way)
		early = space->soft_from + way;

	/* The heap was smaller after the last collection. */
	return early;
}

/*
 * Tells whether a wait with an end is over before a collection of the old cells
 * would be: before as long as the last one took, or before a long wait when there
 * was none yet.  The end of a round (0) is no wait, and one without an end (less
 * than 0) is as long as any.
 */
static int
space_wait_brief(
	const struct heap_space *space,
	int64_t wait_us)
{
	/* It has no end, or is none. */
	if (wait_us <= 0)
		return 0;

	/* Nothing tells how long the first one will take. */
	if (space->counts.olds == 0U) {
		if (wait_us < SPACE_WAIT_LONG)
			return 1;
		return 0;
	}

	/* The next one takes about as long as the last. */
	if ((uint64_t)wait_us <= space->old_took / 1000U)
		return 1;

	/* It fits. */
	return 0;
}

/* Has the engine drop its caches, and tells whether there were any; nothing collects meanwhile. */
static int
space_pressure(
	struct heap_space *space)
{
	int dropped;

	/* The engine has none. */
	if (space->hooks.pressure == NULL)
		return 0;

	/* An allocation in there would come back here. */
	space->no_gc++;
	dropped = space->hooks.pressure(space->hooks.context);
	space->no_gc--;

	/* There was nothing to drop. */
	if (!dropped)
		return 0;

	/* What they kept may be freed. */
	return 1;
}

/* Tells whether the engine says that its next place to look may free fixed cells. */
static int
space_may_release(
	const struct heap_space *space)
{
	int release;

	/* It does not say. */
	if (space->hooks.may_release == NULL)
		return 0;

	/* A function that waits may hold the address of one. */
	release = space->hooks.may_release(space->hooks.context);
	if (!release)
		return 0;

	/* None does. */
	return 1;
}

/* Reports the bytes of the cells that are not in the young region. */
static uint64_t
space_outside(
	const struct heap_space *space)
{
	/* The three other kinds of places. */
	return (uint64_t)space->tenure_used + space->large_used + space->fixed_used;
}

/* Reports all the bytes the heap keeps, but for the young region: what the soft limit is one of. */
static uint64_t
space_use(
	const struct heap_space *space)
{
	uint64_t used;

	/* The cells, and what they own outside the heap. */
	used = space_outside(space);
	return used + space->external_used;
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

/*
 * Takes the last place for a cell of bytes bytes: a small one in a spare
 * chunk, a large one with as much of the memory the heap has and does not use
 * as it takes.  The next copy has to find other chunks, or to do without.
 *
 * The header is as space_place leaves it.  Returns NULL when there is no
 * memory.
 */
static struct vm_cell *
space_place_last(
	struct heap_space *space,
	size_t bytes,
	int small)
{
	struct vm_cell *cell;
	size_t kept;
	int given;

	/* The C library gets a large one from the system, like the chunks: they go back one after the other, until there is room for it. */
	if (!small) {
		/* All of them would not make room. */
		kept = heap_kept_bytes(space);
		if (bytes > kept)
			return NULL;

		/* Asks again after each. */
		do {
			given = heap_kept_give(space, bytes);
			if (!given)
				return NULL;

			/* What is left stays for the next copy. */
			cell = heap_large_take(space, bytes);
		} while (cell == NULL);

		/* Succeeded: the cell has an allocation of its own. */
		return cell;
	}

	/* The heap keeps no chunk. */
	if (space->spare == NULL)
		return NULL;

	/* One is there, so that this does not fail; the rest of it is for the cells that follow. */
	cell = heap_tenure_take(space, bytes, HEAP_TAKE_SPARE);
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
 * Lets the cells be made in what is left of the nursery, or closes it while
 * there is something to do at each allocation: the inline functions look at
 * nothing but the room.
 */
static void
space_nursery_open(
	struct heap_space *space)
{
	int allowed;

	/* The modes that count the allocations, or fill the new cells, the threads that must not make any, and a heap past its limit. */
	allowed = heap_limit_allows(space, 0);
	if (!allowed ||
	    space->closed != 0U ||
	    space->modes.move != 0U ||
	    space->modes.fail != 0U ||
	    space->modes.poison != 0U) {
		space->head.nursery_end = space->head.nursery_next;
		return;
	}

	/* All of it may be used without a further look. */
	space->head.nursery_end = space->nursery_limit;
}

#endif
