/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Running the programs over the subject and over a window.
 *
 * Both runs keep the set of instructions where the automaton can be at one
 * position and move the whole set one character at a time, so that no choice
 * is ever tried twice.  The instructions that take no character are followed
 * with a stack of its own, and each instruction is marked with the turn of
 * the position at which it was first reached, so that it enters a set once and
 * the marks need no clearing from one position to the next.
 */

#include "src/libc/regex/rx-nfa.h"

#include <stdlib.h>
#include <string.h>

/* No instruction of a pool: a run that ends only at a MATCH asks for this. */
#define NO_TARGET 0xffffffffU

/* What the assertions can see of one position of a subject or a window. */
struct position_context {
	/* The characters before and after the position, or ZED_RX_CODE_NONE. */
	zed_rx_code previous;
	zed_rx_code next;

	/* 1 if the position is the subject's start, and if it is its end. */
	int at_start;
	int at_end;
};

/*
 * The tables one closure fills: the marks that keep an instruction from being
 * taken twice in one turn, the instructions still to follow, and the list that
 * receives those that take a character.  All are borrowed from the run.
 */
struct closure {
	uint32_t *taken;
	uint32_t turn;
	uint32_t *pending;
	uint32_t *list;
	size_t count;
};

/*
 * The threads of the scan at one position, in the order of their starts, which
 * is the order in which they claim the instructions.
 */
struct scan_list {
	/* The instruction each thread stands at. */
	uint32_t *inst;

	/* The byte offset at which each thread began. */
	size_t *start;

	/* The character before that offset. */
	zed_rx_code *before;

	/* How many threads. */
	size_t count;
};

/* The tables of one scan, all carved from one allocation that the scan owns. */
struct scan_tables {
	void *block;
	size_t room;
	struct scan_list now;
	struct scan_list next;
	struct closure closure;
};

/* The best match the scan has seen so far. */
struct scan_match {
	/* 1 when a match that ends later from the same start is not wanted. */
	int shortest;

	int found;
	size_t start;
	size_t end;
	zed_rx_code before;
};

/* Forward declarations of the static functions. */
static void turn_next(uint32_t *turn, uint32_t *taken, size_t room);
static void push_once(struct closure *closure, uint32_t at, size_t *depth);
static int close_over(const struct zed_rx_pool *pool, uint32_t from, uint32_t target, const struct position_context *context, const struct zed_rx_subject *subject, struct closure *closure);
static int inst_takes(const struct zed_rx_inst *inst, const struct zed_rx_set *sets, zed_rx_code code);
static int scan_tables_init(struct scan_tables *tables, size_t count);
static void scan_add(const struct zed_rx_pool *pool, struct scan_tables *tables, struct scan_list *list, uint32_t from, size_t start, zed_rx_code before, size_t position, const struct position_context *context, const struct zed_rx_subject *subject, struct scan_match *match);
static void window_context(const struct zed_rx_window *window, const struct zed_rx_subject *subject, size_t position, struct position_context *context);
static int sweep_reserve(struct zed_rx_sweep_work *work, size_t count);
static int sweep_next_seed(const struct zed_rx_bits *seeds, size_t position, size_t last, int backward, size_t *index);
static void sweep_clear_between(struct zed_rx_bits *accept, size_t position, size_t next_position, int backward);

/*
 * Finds the leftmost match of a program in the subject.
 *
 * A thread is an instruction and the byte offset where it began.  At each
 * position the threads that are alive have taken the characters so far, a new
 * one starting there joins them last while no match has been seen, and a
 * thread at MATCH records the match.  Because the list stays in the order of
 * the starts, the first thread to claim an instruction is the one with the
 * leftmost start, and its future is the same as that of any later thread
 * there, so the later one is dropped.  With ZED_RX_FIND_SHORTEST the first
 * end found from the leftmost start is kept, not the longest.
 *
 * Procedure referenced: Ken Thompson, "Programming Techniques: Regular
 * expression search algorithm", Communications of the ACM 11(6), June 1968,
 * pp. 419-422 (the set of states carried over the input); POSIX.1-2024 XBD
 * 9.1 (the match that begins earliest, and then the longest one).
 */
int
__zed_rx_leftmost(const struct zed_rx_pool *pool, size_t number,
		const struct zed_rx_set *sets, const struct zed_rx_subject *subject,
		size_t from, enum zed_rx_find find, size_t *start, size_t *end,
		zed_rx_code *before)
{
	struct scan_tables tables;
	struct scan_match match;
	struct scan_list swap;
	struct position_context context;
	const struct zed_rx_inst *inst;
	zed_rx_code previous;
	zed_rx_code code;
	size_t position;
	size_t size;
	size_t i;
	uint32_t entry;
	int status;
	int takes;

	/* The threads of the scan begin where the program does. */
	entry = (uint32_t)pool->program[number].start;

	/* Allocates the tables of the scan, one place for each instruction of the pool. */
	status = scan_tables_init(&tables, pool->count);
	if (status != REG_OK)
		return status;

	/* Reads up to the first start, to know the character before it. */
	previous = subject->before_start;
	position = subject->start;
	while (position < from) {
		size = __zed_rx_decode(subject->bytes + position, subject->end - position, &previous);
		position += size;
	}

	/* Reads the character at the first start, which the assertions there look at. */
	code = ZED_RX_CODE_NONE;
	size = 0;
	if (position < subject->end)
		size = __zed_rx_decode(subject->bytes + position, subject->end - position, &code);

	/* Describes the first position by the characters around it. */
	context.previous = previous;
	context.next = code;

	/* Notes whether the position is the subject's start. */
	context.at_start = 0;
	if (position == subject->start)
		context.at_start = 1;

	/* Notes whether the position is the subject's end. */
	context.at_end = 0;
	if (position == subject->end)
		context.at_end = 1;

	/* Starts the first thread, which may already match the empty string. */
	match.shortest = 0;
	if (find == ZED_RX_FIND_SHORTEST)
		match.shortest = 1;
	match.found = 0;
	match.start = 0;
	match.end = 0;
	match.before = ZED_RX_CODE_NONE;
	turn_next(&tables.closure.turn, tables.closure.taken, tables.room);
	scan_add(pool, &tables, &tables.now, entry, position, previous, position, &context, subject, &match);

	/* Moves the threads one character at a time until the answer is known. */
	for (;;) {
		/* A match settles the answer once nothing alive could better it. */
		if (match.found != 0) {
			/* Any match will do when only its existence is asked. */
			if (find == ZED_RX_FIND_ANY)
				break;

			/* No thread is left to make the match longer or earlier. */
			if (tables.now.count == 0)
				break;

			/* The start is settled when no thread began before it, and with SHORTEST the end too. */
			if ((find == ZED_RX_FIND_START || find == ZED_RX_FIND_SHORTEST) && tables.now.start[0] >= match.start)
				break;
		}

		/* Nothing follows the end of the subject. */
		if (position == subject->end)
			break;

		/* Moves to the next position and reads the character there. */
		previous = code;
		position += size;
		code = ZED_RX_CODE_NONE;
		size = 0;
		if (position < subject->end)
			size = __zed_rx_decode(subject->bytes + position, subject->end - position, &code);

		/* Describes that position, which is past the subject's start. */
		context.previous = previous;
		context.next = code;
		context.at_start = 0;

		/* Notes whether the position is the subject's end. */
		context.at_end = 0;
		if (position == subject->end)
			context.at_end = 1;

		/* Lets every thread that can take the character move past it, in the order of the starts. */
		turn_next(&tables.closure.turn, tables.closure.taken, tables.room);
		tables.next.count = 0;
		for (i = 0;
		     i < tables.now.count;
		     i++) {
			/* A thread that began after a match already seen, and those after it, can better nothing. */
			if (match.found != 0 && tables.now.start[i] > match.start)
				break;

			/* A thread whose instruction refuses the character ends here. */
			inst = &pool->inst[tables.now.inst[i]];
			takes = inst_takes(inst, sets, previous);
			if (takes == 0)
				continue;

			/* Follows the thread on from the instruction after the character. */
			scan_add(pool, &tables, &tables.next, inst->next, tables.now.start[i], tables.now.before[i], position, &context, subject, &match);
		}

		/* A new thread starts here, after the older ones, while no match is known. */
		if (match.found == 0)
			scan_add(pool, &tables, &tables.next, entry, position, previous, position, &context, subject, &match);

		/* The threads at this position become the ones to move next. */
		swap = tables.now;
		tables.now = tables.next;
		tables.next = swap;
	}

	/* Gives the tables back. */
	free(tables.block);

	/* Reports that no start matched. */
	if (match.found == 0)
		return REG_NOMATCH;

	/* Stores the match; at the subject's start there is no character before. */
	*start = match.start;
	*end = match.end;

	/* The character before the match is given only past the subject's start. */
	*before = match.before;
	if (match.start == subject->start)
		*before = ZED_RX_CODE_NONE;

	/* Succeeded: the leftmost match is stored. */
	return REG_OK;
}

/*
 * Makes empty tables for sweeps.
 */
void
__zed_rx_sweep_work_init(struct zed_rx_sweep_work *work)
{
	/* Empty tables have no room, and no turn has been taken. */
	memset(work, 0, sizeof *work);
}

/*
 * Frees the tables of sweeps; they are then empty.
 */
void
__zed_rx_sweep_work_free(struct zed_rx_sweep_work *work)
{
	/* Gives the four tables back; a table never made is NULL, which free allows. */
	free(work->taken);
	free(work->alive);
	free(work->alive_next);
	free(work->pending);

	/* Leaves nothing behind, so that a second call finds nothing to free. */
	__zed_rx_sweep_work_init(work);
}

/*
 * Finds the positions of a window that the part of a program from an entry to
 * an exit can reach from the seed positions.
 *
 * A thread starts at every seed position, takes characters upward for a
 * forward program and downward for a backward one, and accepts the position
 * where it arrives at the exit, where it stops.  The work done follows the
 * positions passed and the threads alive, not the number of instructions.
 *
 * Procedure referenced: Ken Thompson, "Programming Techniques: Regular
 * expression search algorithm", Communications of the ACM 11(6), June 1968,
 * pp. 419-422 (the set of states carried over the input).
 */
int
__zed_rx_sweep(const struct zed_rx_pool *pool, size_t number, size_t entry,
		size_t leave, const struct zed_rx_set *sets,
		const struct zed_rx_window *window, const struct zed_rx_subject *subject,
		const struct zed_rx_bits *seeds, size_t low, size_t high,
		struct zed_rx_bits *accept, size_t *reached,
		struct zed_rx_sweep_work *work)
{
	struct closure closure;
	struct position_context context;
	const struct zed_rx_inst *inst;
	uint32_t *spare;
	uint32_t *current;
	size_t current_count;
	size_t position;
	size_t last;
	size_t next_seed;
	size_t i;
	zed_rx_code code;
	int backward;
	int accepted;
	int seeded;
	int hit;
	int takes;
	int found;
	int status;

	/* Sizes the tables to the pool; a sweep after the first allocates nothing. */
	status = sweep_reserve(work, pool->count);
	if (status != REG_OK)
		return status;

	/* A backward program is run from high down to low. */
	backward = pool->program[number].backward;
	position = low;
	last = high;
	if (backward != 0) {
		position = high;
		last = low;
	}

	/* Lends the tables to the closure; the list of the current position is alive. */
	closure.taken = work->taken;
	closure.pending = work->pending;
	closure.list = work->alive;
	closure.count = 0;
	spare = work->alive_next;

	/* Takes a new turn for the first position and describes it. */
	turn_next(&work->turn, work->taken, work->room);
	closure.turn = work->turn;
	window_context(window, subject, position, &context);
	accepted = 0;

	/* Visits the positions one after another, carrying the threads alive. */
	for (;;) {
		/* A seed starts a thread here, which may already be at the exit. */
		seeded = __zed_rx_bits_test(seeds, position);
		if (seeded != 0) {
			hit = close_over(pool, (uint32_t)entry, (uint32_t)leave, &context, subject, &closure);
			if (hit != 0)
				accepted = 1;
		}

		/* Records whether a thread accepted here, over whatever was there before. */
		__zed_rx_bits_clear_range(accept, position, position);
		if (accepted != 0)
			__zed_rx_bits_set(accept, position);

		/* The last position of the range ends the run. */
		if (position == last)
			break;

		/* With no thread alive the run goes on only at a later seed. */
		if (closure.count == 0) {
			found = sweep_next_seed(seeds, position, last, backward, &next_seed);
			if (found == 0)
				break;

			/* The positions passed over accept nothing. */
			sweep_clear_between(accept, position, next_seed, backward);
			position = next_seed;
			accepted = 0;

			/* Takes a turn for the seed and describes it. */
			turn_next(&work->turn, work->taken, work->room);
			closure.turn = work->turn;
			window_context(window, subject, position, &context);
			continue;
		}

		/* Takes the character between this position and the next in the direction of the run. */
		if (backward != 0) {
			position--;
			code = window->code[position];
		} else {
			code = window->code[position];
			position++;
		}

		/* Takes a turn for the new position and describes it. */
		turn_next(&work->turn, work->taken, work->room);
		closure.turn = work->turn;
		window_context(window, subject, position, &context);

		/* The threads alive become the ones to move; the other table receives them. */
		current = closure.list;
		current_count = closure.count;
		closure.list = spare;
		closure.count = 0;
		spare = current;
		accepted = 0;

		/* Moves every thread that takes the character, following it to its next instructions. */
		for (i = 0;
		     i < current_count;
		     i++) {
			/* A thread whose instruction refuses the character ends here. */
			inst = &pool->inst[current[i]];
			takes = inst_takes(inst, sets, code);
			if (takes == 0)
				continue;

			/* Follows the thread on; it may arrive at the exit. */
			hit = close_over(pool, inst->next, (uint32_t)leave, &context, subject, &closure);
			if (hit != 0)
				accepted = 1;
		}
	}

	/* The last position processed bounds what the caller looks at. */
	*reached = position;

	/* Succeeded: the accepted positions are set. */
	return REG_OK;
}

/* Moves to the next turn, clearing the marks only when the numbers come round. */
static void
turn_next(uint32_t *turn, uint32_t *taken, size_t room)
{
	/* A new turn makes every mark of an earlier one stale. */
	(*turn)++;

	/* After the last number the old marks would read as new, so they are cleared and counting restarts. */
	if (*turn == 0) {
		memset(taken, 0, room * sizeof *taken);
		*turn = 1;
	}
}

/* Puts an instruction on the stack unless this turn has reached it already. */
static void
push_once(struct closure *closure, uint32_t at, size_t *depth)
{
	/* An instruction is followed once in a turn, which bounds the stack and stops empty loops. */
	if (closure->taken[at] == closure->turn)
		return;

	/* Marks it before it goes on the stack, so that it cannot be put there twice. */
	closure->taken[at] = closure->turn;
	closure->pending[*depth] = at;
	(*depth)++;
}

/*
 * Follows the instructions that take no character from one instruction,
 * appending to the list those that take one, and reports whether the target
 * or a MATCH was reached for the first time in this turn.
 */
static int
close_over(const struct zed_rx_pool *pool, uint32_t from, uint32_t target,
		const struct position_context *context,
		const struct zed_rx_subject *subject, struct closure *closure)
{
	const struct zed_rx_inst *inst;
	size_t depth;
	uint32_t at;
	int holds;
	int reached;

	/* Starts with the one instruction to follow. */
	reached = 0;
	depth = 0;
	push_once(closure, from, &depth);

	/* Follows one instruction after another until the stack is empty. */
	while (depth != 0) {
		depth--;
		at = closure->pending[depth];

		/* A thread at the target is accepted and goes no further. */
		if (at == target) {
			reached = 1;
			continue;
		}

		/* Acts on the instruction. */
		inst = &pool->inst[at];
		switch (inst->op) {
		case ZED_RX_OP_JUMP:
			push_once(closure, inst->next, &depth);
			break;
		case ZED_RX_OP_SPLIT:
			push_once(closure, inst->next, &depth);
			push_once(closure, inst->other, &depth);
			break;
		case ZED_RX_OP_ASSERT:
			/* The way goes on only when the assertion holds at this position. */
			holds = __zed_rx_assert_holds((int)inst->arg, context->previous, context->next, context->at_start, context->at_end, subject);
			if (holds != 0)
				push_once(closure, inst->next, &depth);
			break;
		case ZED_RX_OP_MATCH:
			reached = 1;
			break;
		default:
			/* The instruction takes a character: it waits in the list for the next one. */
			closure->list[closure->count] = at;
			closure->count++;
			break;
		}
	}

	/* Succeeded: reports whether the thread arrived. */
	return reached;
}

/* Tells whether an instruction that takes a character takes this one. */
static int
inst_takes(const struct zed_rx_inst *inst, const struct zed_rx_set *sets,
		zed_rx_code code)
{
	int answer;

	/* Each kind of instruction decides for itself which characters it takes. */
	switch (inst->op) {
	case ZED_RX_OP_CHAR:
		/* A byte that begins no character equals nothing. */
		if (code > ZED_RX_CHAR_MAX)
			return 0;

		/* The same character is taken at once, without folding. */
		if (code == (zed_rx_code)inst->arg)
			return 1;

		/* Another character is taken only when case is ignored and the two differ in case alone. */
		if (inst->icase == 0)
			return 0;

		/* Compares the two ignoring case. */
		answer = __zed_rx_same(code, (zed_rx_code)inst->arg, 1);
		return answer;
	case ZED_RX_OP_ANY:
		/* Any character, but not a byte that begins none. */
		if (code > ZED_RX_CHAR_MAX)
			return 0;

		/* With REG_NEWLINE a newline is not any character. */
		if (inst->arg == 1 && code == (zed_rx_code)'\n')
			return 0;

		/* Any other character is taken. */
		return 1;
	case ZED_RX_OP_ANY_ALL:
		/* Everything, bytes that begin no character included. */
		return 1;
	case ZED_RX_OP_SET:
		/* The set answers for its own characters. */
		answer = __zed_rx_set_has(&sets[inst->arg], code);
		return answer;
	default:
		/* The other instructions take no character and are never asked. */
		break;
	}

	/* An instruction that takes no character takes none. */
	return 0;
}

/* Allocates the tables of a scan of a pool of count instructions, with every mark clear. */
static int
scan_tables_init(struct scan_tables *tables, size_t count)
{
	size_t *offsets;
	uint32_t *words;
	size_t each;

	/* Two offsets and six words go to each instruction. */
	each = 2 * sizeof *offsets + 6 * sizeof *words;

	/* Refuses tables whose size in bytes would not fit in memory. */
	if (count > SIZE_MAX / each)
		return REG_ESPACE;

	/* Allocates all the tables as one block; the offsets come first, as they are the widest. */
	tables->block = malloc(count * each);
	if (tables->block == NULL)
		return REG_ESPACE;

	/* Cuts the offsets of the two lists from the front of the block. */
	offsets = (size_t *)tables->block;
	tables->now.start = offsets;
	tables->next.start = offsets + count;

	/* Cuts the word tables, one place for each instruction, from what follows. */
	words = (uint32_t *)(offsets + 2 * count);
	tables->closure.taken = words;
	tables->closure.pending = words + count;
	tables->now.inst = words + 2 * count;
	tables->next.inst = words + 3 * count;
	tables->now.before = words + 4 * count;
	tables->next.before = words + 5 * count;

	/* Starts with no mark, no turn and no thread. */
	memset(tables->closure.taken, 0, count * sizeof *words);
	tables->closure.turn = 0;
	tables->now.count = 0;
	tables->next.count = 0;
	tables->room = count;

	/* Succeeded: the tables are ready for a scan. */
	return REG_OK;
}

/*
 * Follows a thread of the scan from an instruction at a position, adding to the
 * list the threads it becomes and recording a match it arrives at.
 */
static void
scan_add(const struct zed_rx_pool *pool, struct scan_tables *tables,
		struct scan_list *list, uint32_t from, size_t start, zed_rx_code before,
		size_t position, const struct position_context *context,
		const struct zed_rx_subject *subject, struct scan_match *match)
{
	size_t first;
	size_t i;
	int better;
	int hit;

	/* Follows the instructions, appending to the list after the threads already there. */
	first = list->count;
	tables->closure.list = list->inst;
	tables->closure.count = list->count;
	hit = close_over(pool, from, NO_TARGET, context, subject, &tables->closure);
	list->count = tables->closure.count;

	/* The new threads carry the start of the one they come from. */
	for (i = first;
	     i < list->count;
	     i++) {
		list->start[i] = start;
		list->before[i] = before;
	}

	/* A thread that has not arrived records nothing. */
	if (hit == 0)
		return;

	/* A match is better when it begins earlier, or, unless the shortest is wanted, at the same place and ends later. */
	better = 0;
	if (match->found == 0) {
		better = 1;
	} else if (start < match->start) {
		better = 1;
	} else if (start == match->start && position > match->end && match->shortest == 0) {
		better = 1;
	}

	/* Records the better match. */
	if (better != 0) {
		match->found = 1;
		match->start = start;
		match->end = position;
		match->before = before;
	}
}

/* Describes one position of a window for the assertions. */
static void
window_context(const struct zed_rx_window *window,
		const struct zed_rx_subject *subject, size_t position,
		struct position_context *context)
{
	/* The window knows whether it begins where the subject does. */
	context->at_start = 0;
	if (position == 0 && window->at_start != 0)
		context->at_start = 1;

	/* It also knows whether it ends where the subject does. */
	context->at_end = 0;
	if (position == window->count && window->at_end != 0)
		context->at_end = 1;

	/*
	 * The character before is inside the window, or else the caller's; at the
	 * subject's start it is the one regexec found before the range.
	 */
	if (position > 0) {
		context->previous = window->code[position - 1];
	} else if (context->at_start != 0) {
		context->previous = subject->before_start;
	} else {
		context->previous = window->before;
	}

	/* The character after is inside the window, or else the one that follows it. */
	if (position < window->count) {
		context->next = window->code[position];
	} else {
		context->next = window->after;
	}
}

/*
 * Makes the tables of sweeps hold count instructions.  Tables large enough are
 * left as they are, so that a sweep costs nothing that grows with the pool.
 */
static int
sweep_reserve(struct zed_rx_sweep_work *work, size_t count)
{
	/* The tables are large enough. */
	if (work->room >= count)
		return REG_OK;

	/* The old tables are dropped; their marks say nothing about a larger pool. */
	__zed_rx_sweep_work_free(work);

	/* Refuses tables whose size in bytes would not fit in memory. */
	if (count > SIZE_MAX / sizeof *work->taken)
		return REG_ESPACE;

	/* Allocates the marks, all clear. */
	work->taken = calloc(count, sizeof *work->taken);
	if (work->taken == NULL)
		return REG_ESPACE;

	/* Allocates the list of the current position. */
	work->alive = malloc(count * sizeof *work->alive);
	if (work->alive == NULL) {
		__zed_rx_sweep_work_free(work);
		return REG_ESPACE;
	}

	/* Allocates the list of the next position. */
	work->alive_next = malloc(count * sizeof *work->alive_next);
	if (work->alive_next == NULL) {
		__zed_rx_sweep_work_free(work);
		return REG_ESPACE;
	}

	/* Allocates the stack of the instructions still to follow. */
	work->pending = malloc(count * sizeof *work->pending);
	if (work->pending == NULL) {
		__zed_rx_sweep_work_free(work);
		return REG_ESPACE;
	}

	/* The tables now have room for the pool. */
	work->room = count;

	/* Succeeded: the tables can be used. */
	return REG_OK;
}

/* Finds the nearest seed beyond a position in the direction of the run, up to the last position. */
static int
sweep_next_seed(const struct zed_rx_bits *seeds, size_t position, size_t last,
		int backward, size_t *index)
{
	int found;

	/* A backward run looks for the highest seed below the position. */
	if (backward != 0) {
		found = __zed_rx_bits_highest(seeds, last, position - 1, index);
		return found;
	}

	/* A forward run looks for the lowest seed above it. */
	found = __zed_rx_bits_lowest(seeds, position + 1, last, index);

	/* Succeeded: reports whether a seed lies ahead. */
	return found;
}

/* Removes the accepted positions strictly between two positions of a run. */
static void
sweep_clear_between(struct zed_rx_bits *accept, size_t position,
		size_t next_position, int backward)
{
	size_t low;
	size_t high;

	/* Puts the two positions in order. */
	low = position;
	high = next_position;
	if (backward != 0) {
		low = next_position;
		high = position;
	}

	/* Neighbouring positions have none between them. */
	if (high - low < 2)
		return;

	/* Clears the positions in between. */
	__zed_rx_bits_clear_range(accept, low + 1, high - 1);
}
