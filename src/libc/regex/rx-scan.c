/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of places and the scan that runs over it.
 *
 * A place is an instruction of the forward program that takes a character.
 * The table holds, for each place, the places and the end that can come after
 * its character without another character being taken.  A scan over it keeps
 * only the places that took the last character, so that no instruction that
 * takes none is followed while the subject is read.  Positions where no match
 * can begin, and runs of characters that leave the one thread where it is, are
 * passed over without a step of the automaton.  The answer is the one that
 * __zed_rx_leftmost gives.
 */

#include "src/libc/regex/rx-scan.h"

#include <stdlib.h>
#include <string.h>

/* The bits of the two line assertions in the needs of an edge. */
#define LINE_NEEDS ((1U << (ZED_RX_AT_LINE_START - 1)) | (1U << (ZED_RX_AT_LINE_END - 1)))

/* How many assertions there are, so that the needs of an edge fit in that many bits. */
#define ASSERTIONS ZED_RX_AT_LINE_END

/* How far back a place looks for one that tests the same, to copy its characters. */
#define SAME_TEST_REACH 16

/* The most entry edges, and edges of one place, that a covering place is looked for among. */
#define COVER_ENTRY_MAX 64
#define COVER_EDGE_MAX 32

/* The most edges of a table: so many for each place, and so many besides. */
#define EDGES_PER_PLACE 16U
#define EDGES_BESIDES 1024U

/* The most states waiting to be followed, and instructions marked, in the walk from one origin. */
#define WALK_STACK_MAX 4096U

/* The most steps of all the walks: so many for each instruction, and so many besides. */
#define STEPS_PER_INST 32U
#define STEPS_BESIDES 65536U

/* How many edges there is room for at first. */
#define EDGES_ROOM_FIRST 16U

/* A way of the walk not followed yet: an instruction and the assertions passed to it. */
struct walk_state {
	uint32_t inst;
	uint32_t needs;
};

/*
 * What making a table works with, owned by __zed_rx_scan_make.  An instruction
 * has in mark one bit for each set of assertions it has been reached with.
 */
struct scan_builder {
	const struct zed_rx_pool *pool;
	uint32_t *mark;
	struct walk_state *stack;
	uint32_t *touched;
	size_t depth;
	size_t touched_count;
	size_t steps;
	size_t steps_max;

	/* The edges gathered so far, which the table takes over. */
	struct zed_rx_scan_edge *edge;
	size_t edge_count;
	size_t edge_room;
	size_t edge_max;

	/* 1 when the expression is too large for a table. */
	int too_large;
};

/* The threads at one position: the place each took its last character at, and where it began. */
struct thread_list {
	uint32_t *place;
	size_t *start;
	size_t count;
};

/* One scan.  All of it lives on the stack of __zed_rx_scan_run but the lists of a large table. */
struct scan_state {
	const struct zed_rx_scan *scan;
	const struct zed_rx_pool *pool;
	const struct zed_rx_set *sets;
	const struct zed_rx_subject *subject;
	enum zed_rx_find find;

	/* The position, the character before it and the one at it (ZED_RX_CODE_NONE and size 0 at the end). */
	size_t position;
	zed_rx_code previous;
	zed_rx_code code;
	size_t size;

	/* The assertions that hold at the position, once an edge has asked for them. */
	uint32_t holds;
	int holds_known;

	/* The threads at the position, those of the next one, and the turn each place was taken in at. */
	struct thread_list now;
	struct thread_list next;
	uint32_t *taken;
	uint32_t turn;

	/*
	 * The earliest start of a thread that an edge brought to a place at this
	 * position, whether or not the place takes the character; (size_t)-1 when
	 * no edge did.  A thread the list drops because its place refuses the
	 * character still waits there, as in __zed_rx_leftmost, so that the
	 * scans stop at the same position and give the same end.
	 */
	size_t waiting;

	/* The best match seen: the leftmost start, and the end from it that find asks for. */
	int found;
	size_t match_start;
	size_t match_end;
};

/* Forward declarations of the static functions. */
static int make_places(struct zed_rx_scan *scan, struct zed_rx_pool *pool, const struct zed_rx_set *sets, size_t count);
static void make_characters(struct zed_rx_scan *scan, const struct zed_rx_pool *pool, const struct zed_rx_set *sets);
static void add_ascii(uint32_t *ascii, unsigned int character);
static int same_test(const struct zed_rx_inst *left, const struct zed_rx_inst *right);
static void folded_characters(uint32_t *ascii, zed_rx_code code, const zed_rx_code *lower, const zed_rx_code *upper);
static int builder_init(struct scan_builder *builder, const struct zed_rx_scan *scan, const struct zed_rx_pool *pool);
static void builder_free(struct scan_builder *builder);
static int make_edges(struct zed_rx_scan *scan, struct scan_builder *builder);
static int walk_from(struct scan_builder *builder, uint32_t from);
static void walk_push(struct scan_builder *builder, uint32_t inst, uint32_t needs);
static int walk_add_edge(struct scan_builder *builder, uint32_t to, uint32_t needs);
static void make_summaries(struct zed_rx_scan *scan, const struct zed_rx_pool *pool, int newline);
static void make_covers(struct zed_rx_scan *scan, const struct zed_rx_pool *pool);
static int edges_include(const struct zed_rx_scan *scan, uint32_t outer, uint32_t inner);
static void make_stays(struct zed_rx_scan *scan, int newline);
static int never_passes(uint32_t needs, int newline);
static void stay_without(uint32_t *stay, const uint32_t *characters);
static void shrink_edges(struct zed_rx_scan *scan);
static void scan_read(struct scan_state *state);
static void scan_step(struct scan_state *state);
static void scan_follow(struct scan_state *state, uint32_t first, uint32_t count, size_t start, int from_start);
static int scan_passes(struct scan_state *state, uint32_t needs);
static void scan_record(struct scan_state *state, size_t start);
static int scan_may_begin(const struct scan_state *state);
static int scan_done(const struct scan_state *state);
static void scan_skip_to_start(struct scan_state *state);
static void scan_skip_stay(struct scan_state *state);
static void scan_previous(struct scan_state *state);

/*
 * Makes the table of the forward program.
 *
 * Procedure referenced: V. M. Glushkov, "The abstract theory of automata",
 * Russian Mathematical Surveys 16(5), 1961, pp. 1-53; R. McNaughton and
 * H. Yamada, "Regular Expressions and State Graphs for Automata", IRE
 * Transactions on Electronic Computers EC-9(1), 1960, pp. 39-47.
 */
int
__zed_rx_scan_make(
	struct zed_rx_scan *scan,
	struct zed_rx_pool *pool,
	const struct zed_rx_set *sets,
	int newline)
{
	struct scan_builder builder;
	const struct zed_rx_program *program;
	size_t count;
	size_t i;
	int status;

	/* Starts with no table, which is what a failure or an expression too large leaves. */
	memset(scan, 0, sizeof *scan);

	/* Counts the places: the instructions of the forward program that take a character. */
	program = &pool->program[ZED_RX_FORWARD];
	count = 0;
	for (i = program->first; i < program->first + program->count; i++) {
		if (pool->inst[i].op <= ZED_RX_OP_SET)
			count++;
	}

	/* An expression with too many places is scanned without a table. */
	if (count > ZED_RX_SCAN_PLACES_MAX)
		return REG_OK;

	/* Numbers the places and works out what characters each takes. */
	status = make_places(scan, pool, sets, count);
	if (status != REG_OK)
		return status;

	/* Makes the tables the walks of the program work with. */
	status = builder_init(&builder, scan, pool);
	if (status != REG_OK) {
		__zed_rx_scan_free(scan);
		return status;
	}

	/* Gathers the edges of every place and of the start. */
	status = make_edges(scan, &builder);
	builder_free(&builder);
	if (status != REG_OK) {
		__zed_rx_scan_free(scan);
		return status;
	}

	/* An expression with too many ways is scanned without a table. */
	if (builder.too_large != 0) {
		__zed_rx_scan_free(scan);
		return REG_OK;
	}

	/* Works out what the scan can leave out, and gives back the room the edges did not take. */
	make_summaries(scan, pool, newline);
	make_covers(scan, pool);
	make_stays(scan, newline);
	shrink_edges(scan);

	/* Succeeded: the table is ready. */
	return REG_OK;
}

/*
 * Frees a table; it is then empty.
 */
void
__zed_rx_scan_free(
	struct zed_rx_scan *scan)
{
	/* Gives the two arrays back; an empty table has none, which free allows. */
	free(scan->place);
	free(scan->edge);

	/* Leaves nothing behind, so that a second call finds nothing to free. */
	memset(scan, 0, sizeof *scan);
}

/*
 * Finds the leftmost match with the table.
 *
 * The threads are kept in the order of their starts, as __zed_rx_leftmost
 * keeps them; a thread is the place that took the last character and the
 * offset where it began.  A thread goes on by the edges of its place to the
 * places that take the next character, and to the end of the program, where
 * it records a match.  A new thread begins at each position while no match is
 * known.
 *
 * Procedure referenced: Ken Thompson, "Programming Techniques: Regular
 * expression search algorithm", Communications of the ACM 11(6), June 1968,
 * pp. 419-422 (the set of states carried over the input); POSIX.1-2024 XBD
 * 9.1 (the match that begins earliest, and then the longest one).
 */
int
__zed_rx_scan_run(
	const struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool,
	const struct zed_rx_set *sets,
	const struct zed_rx_subject *subject,
	enum zed_rx_find find,
	size_t *start,
	size_t *end,
	zed_rx_code *before)
{
	struct scan_state state;
	struct thread_list swap;
	uint32_t local_words[3 * ZED_RX_SCAN_LOCAL];
	size_t local_starts[2 * ZED_RX_SCAN_LOCAL];
	uint32_t *words;
	size_t *starts;
	void *block;
	size_t places;
	int may_begin;
	int done;

	/* Keeps the lists on the stack unless the table has many places. */
	places = scan->count;
	block = NULL;
	starts = local_starts;
	words = local_words;
	if (places > ZED_RX_SCAN_LOCAL) {
		/* One block holds the two lists and the marks; the offsets come first, as they are the widest. */
		block = malloc(places * (2 * sizeof *starts + 3 * sizeof *words));
		if (block == NULL)
			return REG_ESPACE;
		starts = (size_t *)block;
		words = (uint32_t *)(starts + 2 * places);
	}

	/* Cuts the two lists and the marks out of the room, and starts with no mark and no thread. */
	state.now.start = starts;
	state.next.start = starts + places;
	state.now.place = words;
	state.next.place = words + places;
	state.taken = words + 2 * places;
	memset(state.taken, 0, places * sizeof *state.taken);
	state.now.count = 0;
	state.next.count = 0;
	state.turn = 0;

	/* Records what is scanned. */
	state.scan = scan;
	state.pool = pool;
	state.sets = sets;
	state.subject = subject;
	state.find = find;
	state.found = 0;
	state.match_start = 0;
	state.match_end = 0;

	/* Begins at the start of the subject, after the character that is before it. */
	state.position = subject->start;
	state.previous = subject->before_start;

	/* Moves the threads one character at a time until the answer is known. */
	for (;;) {
		/* Reads the character at the position and takes a new turn for it. */
		scan_read(&state);

		/* Lets every thread follow its edges with that character, in the order of the starts. */
		state.turn++;
		if (state.turn == 0) {
			memset(state.taken, 0, places * sizeof *state.taken);
			state.turn = 1;
		}
		state.next.count = 0;
		state.waiting = (size_t)-1;
		scan_step(&state);

		/* A new thread begins here, after the older ones, while no match is known. */
		if (state.found == 0) {
			may_begin = scan_may_begin(&state);
			if (may_begin != 0)
				scan_follow(&state, scan->entry_first, scan->entry_count, state.position, 1);
		}

		/* The threads that took the character become the ones to move next. */
		swap = state.now;
		state.now = state.next;
		state.next = swap;

		/* A match settles the answer once nothing alive could better it. */
		if (state.found != 0) {
			done = scan_done(&state);
			if (done != 0)
				break;
		}

		/* Nothing follows the end of the subject. */
		if (state.position == subject->end)
			break;

		/* Moves past the character. */
		state.previous = state.code;
		state.position += state.size;

		/* With no thread and no match, goes on at the next place a match can begin. */
		if (state.found == 0 && state.now.count == 0 && scan->always == 0) {
			scan_skip_to_start(&state);
			continue;
		}

		/* A thread alone at a place that keeps it goes over the characters that do. */
		if (state.now.count == 1)
			scan_skip_stay(&state);
	}

	/* Gives back the room of a large table. */
	free(block);

	/* Reports that no start matched. */
	if (state.found == 0)
		return REG_NOMATCH;

	/* Stores the match. */
	*start = state.match_start;
	*end = state.match_end;

	/* The character before the match is given only past the subject's start. */
	*before = ZED_RX_CODE_NONE;
	if (state.match_start != subject->start)
		(void)__zed_rx_decode_before(subject->bytes, subject->start, state.match_start, before);

	/* Succeeded: the leftmost match is stored. */
	return REG_OK;
}

/*
 * Numbers the places in the order of their instructions, writes each number
 * into the other field of its instruction, and works out the characters below
 * 128 that each takes.
 */
static int
make_places(
	struct zed_rx_scan *scan,
	struct zed_rx_pool *pool,
	const struct zed_rx_set *sets,
	size_t count)
{
	const struct zed_rx_program *program;
	struct zed_rx_scan_place *place;
	size_t room;
	size_t i;
	size_t number;

	/* Allocates at least one place, so that a table with none is still a table. */
	room = count;
	if (room == 0)
		room = 1;
	scan->place = (struct zed_rx_scan_place *)calloc(room, sizeof *scan->place);
	if (scan->place == NULL)
		return REG_ESPACE;
	scan->count = count;

	/* Gives each instruction that takes a character the next number. */
	program = &pool->program[ZED_RX_FORWARD];
	number = 0;
	for (i = program->first; i < program->first + program->count; i++) {
		if (pool->inst[i].op > ZED_RX_OP_SET)
			continue;

		place = &scan->place[number];
		place->inst = (uint32_t)i;
		place->covered_by = ZED_RX_SCAN_MATCH;
		pool->inst[i].other = (uint32_t)number;
		number++;
	}

	/* Works out the characters each place takes. */
	make_characters(scan, pool, sets);

	/* Succeeded: the places are numbered. */
	return REG_OK;
}

/* Sets the ascii bits of every place. */
static void
make_characters(
	struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool,
	const struct zed_rx_set *sets)
{
	const struct zed_rx_inst *inst;
	struct zed_rx_scan_place *place;
	zed_rx_code lower[128];
	zed_rx_code upper[128];
	size_t i;
	size_t back;
	unsigned int c;
	int folded;
	int same;
	int takes;
	int found;

	/* Works out each place from an earlier one that tests the same, or by asking the instruction. */
	folded = 0;
	for (i = 0; i < scan->count; i++) {
		place = &scan->place[i];
		inst = &pool->inst[place->inst];

		/* A place that tests the same as an earlier one close by takes the same characters. */
		found = 0;
		for (back = 1; back <= SAME_TEST_REACH && back <= i; back++) {
			same = same_test(inst, &pool->inst[scan->place[i - back].inst]);
			if (same != 0) {
				memcpy(place->ascii, scan->place[i - back].ascii, sizeof place->ascii);
				found = 1;
				break;
			}
		}
		if (found != 0)
			continue;

		/* A character compared with its case takes just itself. */
		if (inst->op == ZED_RX_OP_CHAR && inst->icase == 0 && inst->arg < 128U) {
			add_ascii(place->ascii, inst->arg);
			continue;
		}

		/* A character compared without case is looked up in the folds of the 128 characters, made once. */
		if (inst->op == ZED_RX_OP_CHAR && inst->icase != 0) {
			if (folded == 0) {
				/* Folds each character once. */
				for (c = 0; c < 128U; c++) {
					lower[c] = __zed_rx_fold_lower((zed_rx_code)c);
					upper[c] = __zed_rx_fold_upper((zed_rx_code)c);
				}
				folded = 1;
			}
			folded_characters(place->ascii, (zed_rx_code)inst->arg, lower, upper);
			continue;
		}

		/* Every other instruction is asked about each character. */
		for (c = 0; c < 128U; c++) {
			takes = __zed_rx_inst_takes(inst, sets, (zed_rx_code)c);
			if (takes != 0)
				add_ascii(place->ascii, c);
		}
	}
}

/* Adds a character below 128 to a set of characters. */
static void
add_ascii(
	uint32_t *ascii,
	unsigned int character)
{
	/* The sets are four words of 32 characters. */
	ascii[character >> 5] |= (uint32_t)1U << (character & 31U);
}

/* Tells whether two instructions take the same characters. */
static int
same_test(
	const struct zed_rx_inst *left,
	const struct zed_rx_inst *right)
{
	/* The kind, its argument and the case rule decide what is taken. */
	if (left->op != right->op)
		return 0;
	if (left->arg != right->arg)
		return 0;
	if (left->icase != right->icase)
		return 0;

	/* Succeeded: they are the same test. */
	return 1;
}

/*
 * Sets the characters below 128 that a character instruction ignoring case
 * takes: the character itself, and those with the same lower or upper form,
 * as __zed_rx_same compares them.
 */
static void
folded_characters(
	uint32_t *ascii,
	zed_rx_code code,
	const zed_rx_code *lower,
	const zed_rx_code *upper)
{
	zed_rx_code code_lower;
	zed_rx_code code_upper;
	unsigned int c;

	/* Folds the character of the instruction once. */
	code_lower = __zed_rx_fold_lower(code);
	code_upper = __zed_rx_fold_upper(code);

	/* Takes each character equal to it, or equal to it in one of the two forms. */
	for (c = 0; c < 128U; c++) {
		if ((zed_rx_code)c == code || lower[c] == code_lower || upper[c] == code_upper)
			add_ascii(ascii, c);
	}
}

/* Allocates the tables of the walks; the edges grow as they are gathered. */
static int
builder_init(
	struct scan_builder *builder,
	const struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool)
{
	/* Starts with nothing owned, so that builder_free is harmless after a failure. */
	memset(builder, 0, sizeof *builder);
	builder->pool = pool;
	builder->edge_max = (size_t)EDGES_PER_PLACE * scan->count + EDGES_BESIDES;
	builder->steps_max = (size_t)STEPS_PER_INST * pool->program[ZED_RX_FORWARD].count + STEPS_BESIDES;

	/* Allocates two words of marks for each instruction, all clear. */
	builder->mark = (uint32_t *)calloc(pool->count, 2 * sizeof *builder->mark);
	if (builder->mark == NULL)
		return REG_ESPACE;

	/* Allocates the stack of the states still to follow. */
	builder->stack = (struct walk_state *)malloc(WALK_STACK_MAX * sizeof *builder->stack);
	if (builder->stack == NULL) {
		builder_free(builder);
		return REG_ESPACE;
	}

	/* Allocates the list of the instructions whose marks must be cleared. */
	builder->touched = (uint32_t *)malloc(WALK_STACK_MAX * sizeof *builder->touched);
	if (builder->touched == NULL) {
		builder_free(builder);
		return REG_ESPACE;
	}

	/* Succeeded: the walks can run. */
	return REG_OK;
}

/* Frees what the walks used; the edges, which the table took, are left. */
static void
builder_free(
	struct scan_builder *builder)
{
	/* A table never made is NULL, which free allows. */
	free(builder->mark);
	free(builder->stack);
	free(builder->touched);
	builder->mark = NULL;
	builder->stack = NULL;
	builder->touched = NULL;
}

/*
 * Walks from after each place and from the start of the program, and stores the
 * edges found in the table.  Leaves builder->too_large set when the edges are
 * too many to keep.
 */
static int
make_edges(
	struct zed_rx_scan *scan,
	struct scan_builder *builder)
{
	const struct zed_rx_pool *pool;
	struct zed_rx_scan_place *place;
	size_t i;
	size_t first;
	int status;

	/* Gathers the edges after each place. */
	pool = builder->pool;
	status = REG_OK;
	for (i = 0; i < scan->count; i++) {
		place = &scan->place[i];
		first = builder->edge_count;
		status = walk_from(builder, pool->inst[place->inst].next);
		if (status != REG_OK || builder->too_large != 0)
			break;

		place->first = (uint32_t)first;
		place->count = (uint32_t)(builder->edge_count - first);
	}

	/* Gathers the edges from the start of the program, after those of the places. */
	if (status == REG_OK && builder->too_large == 0) {
		first = builder->edge_count;
		status = walk_from(builder, (uint32_t)pool->program[ZED_RX_FORWARD].start);
		scan->entry_first = (uint32_t)first;
		scan->entry_count = (uint32_t)(builder->edge_count - first);
	}

	/* The table takes the edges, so that freeing it frees them. */
	scan->edge = builder->edge;
	scan->edge_count = builder->edge_count;

	/* Reports a failed allocation. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the edges are gathered, or too many. */
	return REG_OK;
}

/*
 * Follows the instructions that take no character from one of them, adding an
 * edge at each place and at the end of the program.  Each instruction is
 * followed once for each set of assertions, and not again once reached without
 * any.
 */
static int
walk_from(
	struct scan_builder *builder,
	uint32_t from)
{
	const struct zed_rx_inst *inst;
	struct walk_state state;
	uint32_t touched;
	size_t i;
	int status;

	/* Starts with the one instruction, having passed no assertion. */
	builder->depth = 0;
	walk_push(builder, from, 0);

	/* Follows one state after another until none is left or the table is too large. */
	status = REG_OK;
	while (builder->depth != 0 && builder->too_large == 0 && status == REG_OK) {
		builder->depth--;
		state = builder->stack[builder->depth];

		/* The walks of an expression full of empty ways would grow with its square. */
		builder->steps++;
		if (builder->steps > builder->steps_max) {
			builder->too_large = 1;
			break;
		}

		/* Acts on the instruction; the way taken first is pushed last. */
		inst = &builder->pool->inst[state.inst];
		switch (inst->op) {
		case ZED_RX_OP_JUMP:
			walk_push(builder, inst->next, state.needs);
			break;
		case ZED_RX_OP_SPLIT:
			walk_push(builder, inst->other, state.needs);
			walk_push(builder, inst->next, state.needs);
			break;
		case ZED_RX_OP_ASSERT:
			walk_push(builder, inst->next, state.needs | (1U << (inst->arg - 1)));
			break;
		case ZED_RX_OP_MATCH:
			status = walk_add_edge(builder, ZED_RX_SCAN_MATCH, state.needs);
			break;
		default:
			status = walk_add_edge(builder, inst->other, state.needs);
			break;
		}
	}

	/* Clears the marks of the instructions this walk reached, and only those. */
	for (i = 0; i < builder->touched_count; i++) {
		touched = builder->touched[i];
		builder->mark[2 * (size_t)touched] = 0;
		builder->mark[2 * (size_t)touched + 1] = 0;
	}
	builder->touched_count = 0;

	/* Reports a failed allocation. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the edges of this origin are added. */
	return REG_OK;
}

/* Puts a state on the stack of the walk unless it, or the instruction without conditions, was reached. */
static void
walk_push(
	struct scan_builder *builder,
	uint32_t inst,
	uint32_t needs)
{
	uint32_t *mark;
	uint32_t bit;
	size_t word;

	/* An instruction reached without any assertion covers every other way to it. */
	mark = &builder->mark[2 * (size_t)inst];
	if ((mark[0] & 1U) != 0)
		return;

	/* A set of assertions is one bit of the 64 of the instruction. */
	word = needs >> 5;
	bit = (uint32_t)1U << (needs & 31U);
	if ((mark[word] & bit) != 0)
		return;

	/* An instruction marked for the first time is remembered, to be cleared. */
	if (mark[0] == 0 && mark[1] == 0) {
		if (builder->touched_count == WALK_STACK_MAX) {
			builder->too_large = 1;
			return;
		}
		builder->touched[builder->touched_count] = inst;
		builder->touched_count++;
	}
	mark[word] |= bit;

	/* A stack too deep means too many ways for a table. */
	if (builder->depth == WALK_STACK_MAX) {
		builder->too_large = 1;
		return;
	}

	/* Keeps the state to be followed. */
	builder->stack[builder->depth].inst = inst;
	builder->stack[builder->depth].needs = needs;
	builder->depth++;
}

/* Appends one edge, growing the array, and notes a table with too many edges. */
static int
walk_add_edge(
	struct scan_builder *builder,
	uint32_t to,
	uint32_t needs)
{
	struct zed_rx_scan_edge *list;
	size_t room;

	/* A table with more edges than this is not made. */
	if (builder->edge_count == builder->edge_max) {
		builder->too_large = 1;
		return REG_OK;
	}

	/* Doubles the room when it is full, never past the most. */
	if (builder->edge_count == builder->edge_room) {
		room = builder->edge_room * 2;
		if (room == 0)
			room = EDGES_ROOM_FIRST;
		if (room > builder->edge_max)
			room = builder->edge_max;

		/* The old array stays when this fails. */
		list = (struct zed_rx_scan_edge *)realloc(builder->edge, room * sizeof *list);
		if (list == NULL)
			return REG_ESPACE;
		builder->edge = list;
		builder->edge_room = room;
	}

	/* Appends the edge. */
	builder->edge[builder->edge_count].to = to;
	builder->edge[builder->edge_count].needs = needs;
	builder->edge_count++;

	/* Succeeded: the edge is kept. */
	return REG_OK;
}

/*
 * Works out, from the edges of the start, the assertions any edge needs, the
 * characters a match can begin with, and whether an empty match can be found
 * anywhere.  An edge of the start that no position within the subject can pass
 * does not count for the last three, as the ends of the subject are always
 * tried.
 */
static void
make_summaries(
	struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool,
	int newline)
{
	const struct zed_rx_scan_edge *edge;
	const struct zed_rx_inst *inst;
	const struct zed_rx_scan_place *place;
	size_t i;
	int word;
	int never;

	/* Gathers every assertion an edge needs. */
	for (i = 0; i < scan->edge_count; i++)
		scan->kinds |= scan->edge[i].needs;

	/* Gathers what the edges of the start can begin a match with. */
	for (i = 0; i < scan->entry_count; i++) {
		edge = &scan->edge[scan->entry_first + i];
		never = never_passes(edge->needs, newline);
		if (never != 0)
			continue;

		/* An edge to the end lets an empty match begin at any position. */
		if (edge->to == ZED_RX_SCAN_MATCH) {
			scan->always = 1;
			continue;
		}

		/* A match can begin with what the place takes. */
		place = &scan->place[edge->to];
		for (word = 0; word < 4; word++)
			scan->first[word] |= place->ascii[word];

		/* Only a character below 128 compared with its case cannot take a character above. */
		inst = &pool->inst[place->inst];
		if (inst->op != ZED_RX_OP_CHAR || inst->icase != 0 || inst->arg >= 128U)
			scan->first_wide = 1;
	}
}

/*
 * Notes for a place reached from the start the place after it that takes the
 * same characters and can go on to everything the first can.  A thread that
 * arrives at such a place while an earlier one is at the covering place adds
 * nothing.
 */
static void
make_covers(
	struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool)
{
	struct zed_rx_scan_place *inner;
	const struct zed_rx_scan_place *outer;
	uint32_t from;
	uint32_t to;
	size_t i;
	size_t k;
	int same;
	int included;

	/* The search would cost too much for a start with many ways. */
	if (scan->entry_count > COVER_ENTRY_MAX)
		return;

	/* Looks among the places each place reached from the start goes on to. */
	for (i = 0; i < scan->entry_count; i++) {
		from = scan->edge[scan->entry_first + i].to;
		if (from == ZED_RX_SCAN_MATCH)
			continue;

		inner = &scan->place[from];
		if (inner->covered_by != ZED_RX_SCAN_MATCH || inner->count > COVER_EDGE_MAX)
			continue;

		/* Looks for a place after it that does all it does. */
		for (k = 0; k < inner->count; k++) {
			to = scan->edge[inner->first + k].to;
			if (to == ZED_RX_SCAN_MATCH || to == from)
				continue;

			/* The covering place takes the same characters and has few edges. */
			outer = &scan->place[to];
			same = same_test(&pool->inst[inner->inst], &pool->inst[outer->inst]);
			if (same == 0 || outer->count > COVER_EDGE_MAX)
				continue;

			included = edges_include(scan, to, from);
			if (included != 0) {
				inner->covered_by = to;
				break;
			}
		}
	}
}

/* Tells whether every edge of the inner place is also an edge of the outer one. */
static int
edges_include(
	const struct zed_rx_scan *scan,
	uint32_t outer,
	uint32_t inner)
{
	const struct zed_rx_scan_place *large;
	const struct zed_rx_scan_place *small;
	const struct zed_rx_scan_edge *wanted;
	const struct zed_rx_scan_edge *held;
	size_t i;
	size_t k;
	int found;

	/* Looks for each edge of the inner place among those of the outer one. */
	large = &scan->place[outer];
	small = &scan->place[inner];
	for (i = 0; i < small->count; i++) {
		wanted = &scan->edge[small->first + i];
		/* The same target under the same assertions. */
		found = 0;
		for (k = 0; k < large->count; k++) {
			held = &scan->edge[large->first + k];
			if (held->to == wanted->to && held->needs == wanted->needs) {
				found = 1;
				break;
			}
		}
		if (found == 0)
			return 0;
	}

	/* Succeeded: nothing of the inner place is missing. */
	return 1;
}

/*
 * Works out for each place whether it matches as it is, and the characters a
 * thread that is alone at it can take again and again without anything else
 * becoming possible: those no other place it, or the start, goes to can take.
 */
static void
make_stays(
	struct zed_rx_scan *scan,
	int newline)
{
	struct zed_rx_scan_place *place;
	const struct zed_rx_scan_edge *edge;
	uint32_t to;
	size_t i;
	size_t k;
	int self;
	int conditional_end;
	int never;

	/* Looks at the edges of each place. */
	for (i = 0; i < scan->count; i++) {
		place = &scan->place[i];
		self = 0;
		conditional_end = 0;
		/* Finds whether it keeps a thread and how it matches. */
		for (k = 0; k < place->count; k++) {
			edge = &scan->edge[place->first + k];

			/* The place keeps a thread when it can follow itself at any position. */
			if (edge->to == i && edge->needs == 0)
				self = 1;

			if (edge->to != ZED_RX_SCAN_MATCH)
				continue;

			/* A match that needs nothing is taken at every position of the run. */
			if (edge->needs == 0) {
				place->matches = 1;
				continue;
			}

			/* A match that needs something may come at some positions of a run and not at others. */
			never = never_passes(edge->needs, newline);
			if (never == 0)
				conditional_end = 1;
		}

		/* A place that does not keep its thread, or whose matches vary, has no run. */
		if (self == 0 || conditional_end != 0)
			continue;
		if (scan->always != 0 && place->matches == 0)
			continue;

		/* A start with very many ways is not looked through for each place; no place has a run. */
		if (scan->entry_count > ZED_RX_SCAN_STAY_ENTRIES_MAX)
			continue;

		/* Starts from the characters the place takes, and drops those another way takes. */
		memcpy(place->stay, place->ascii, sizeof place->stay);
		for (k = 0; k < place->count; k++) {
			edge = &scan->edge[place->first + k];
			to = edge->to;
			never = never_passes(edge->needs, newline);
			if (to != ZED_RX_SCAN_MATCH && to != i && never == 0)
				stay_without(place->stay, scan->place[to].ascii);
		}

		/* Drops those a new thread takes, until none is left. */
		for (k = 0; k < scan->entry_count; k++) {
			edge = &scan->edge[scan->entry_first + k];
			to = edge->to;
			never = never_passes(edge->needs, newline);
			if (to != ZED_RX_SCAN_MATCH && to != i && never == 0 && scan->place[to].covered_by != i)
				stay_without(place->stay, scan->place[to].ascii);
			if ((place->stay[0] | place->stay[1] | place->stay[2] | place->stay[3]) == 0)
				break;
		}
	}
}

/* Tells whether no position within the subject can pass an edge that needs these. */
static int
never_passes(
	uint32_t needs,
	int newline)
{
	/* Without REG_NEWLINE a line begins and ends only at the ends of the subject. */
	if (newline == 0 && (needs & LINE_NEEDS) != 0)
		return 1;

	/* The edge can be passed somewhere. */
	return 0;
}

/* Removes a set of characters from the characters of a run. */
static void
stay_without(
	uint32_t *stay,
	const uint32_t *characters)
{
	int word;

	/* The sets are four words of 32 characters. */
	for (word = 0; word < 4; word++)
		stay[word] &= ~characters[word];
}

/* Gives back the room of the edges that no edge took. */
static void
shrink_edges(
	struct zed_rx_scan *scan)
{
	struct zed_rx_scan_edge *list;

	/* A table with no edge owns no array worth shrinking. */
	if (scan->edge_count == 0)
		return;

	/* The old array stays in use when the smaller one cannot be made. */
	list = (struct zed_rx_scan_edge *)realloc(scan->edge, scan->edge_count * sizeof *list);
	if (list != NULL)
		scan->edge = list;
}

/* Reads the character at the position; the assertions there are not known yet. */
static void
scan_read(
	struct scan_state *state)
{
	const struct zed_rx_subject *subject;
	unsigned char first;

	subject = state->subject;
	state->holds_known = 0;

	/* Nothing is at the end of the subject. */
	if (state->position == subject->end) {
		state->code = ZED_RX_CODE_NONE;
		state->size = 0;
		return;
	}

	/* An ASCII byte is its own character, without a call. */
	first = (unsigned char)subject->bytes[state->position];
	if (first < 0x80U) {
		state->code = (zed_rx_code)first;
		state->size = 1;
		return;
	}

	/* Any other byte begins a character to be decoded, or is a byte that begins none. */
	state->size = __zed_rx_decode(subject->bytes + state->position, subject->end - state->position, &state->code);
}

/* Follows the threads at the position, stopping at one that began after a match already seen. */
static void
scan_step(
	struct scan_state *state)
{
	const struct zed_rx_scan_place *place;
	size_t i;

	/* The threads come in the order of their starts. */
	for (i = 0; i < state->now.count; i++) {
		/* A thread that began after a match already seen, and those after it, can better nothing. */
		if (state->found != 0 && state->now.start[i] > state->match_start)
			break;

		place = &state->scan->place[state->now.place[i]];
		scan_follow(state, place->first, place->count, state->now.start[i], 0);
	}
}

/*
 * Follows a run of edges for a thread that began at start: records the matches
 * they reach, and puts in the next list the places that take the character at
 * the position and are not in it yet.  from_start says that the edges are
 * those of the start of the program.
 */
static void
scan_follow(
	struct scan_state *state,
	uint32_t first,
	uint32_t count,
	size_t start,
	int from_start)
{
	const struct zed_rx_scan *scan;
	const struct zed_rx_scan_edge *edge;
	const struct zed_rx_scan_place *place;
	uint32_t i;
	uint32_t to;
	int passes;
	int takes;

	/* Tries each edge in turn. */
	scan = state->scan;
	for (i = 0; i < count; i++) {
		edge = &scan->edge[first + i];

		/* An edge that asks for something passes only where it holds. */
		if (edge->needs != 0) {
			passes = scan_passes(state, edge->needs);
			if (passes == 0)
				continue;
		}

		/* The end of the program is a match ending here. */
		to = edge->to;
		if (to == ZED_RX_SCAN_MATCH) {
			scan_record(state, start);
			continue;
		}

		/* The thread waits at the place, even if the place refuses the character. */
		if (start < state->waiting)
			state->waiting = start;

		/* An earlier thread at the same place has the same future and begins no later. */
		if (state->taken[to] == state->turn)
			continue;

		/* A new thread whose work an earlier one already does adds nothing. */
		place = &scan->place[to];
		if (from_start != 0 && place->covered_by != ZED_RX_SCAN_MATCH && state->taken[place->covered_by] == state->turn)
			continue;

		/* The place must take the character; nothing is taken at the end of the subject. */
		if (state->code < 128U) {
			takes = (int)((place->ascii[state->code >> 5] >> (state->code & 31U)) & 1U);
		} else if (state->size == 0) {
			takes = 0;
		} else {
			takes = __zed_rx_inst_takes(&state->pool->inst[place->inst], state->sets, state->code);
		}
		if (takes == 0)
			continue;

		/* The thread has taken the character at the place. */
		state->taken[to] = state->turn;
		state->next.place[state->next.count] = to;
		state->next.start[state->next.count] = start;
		state->next.count++;
	}
}

/*
 * Tells whether the assertions an edge needs all hold at the position, asking
 * about those of the whole table once for each position.
 */
static int
scan_passes(
	struct scan_state *state,
	uint32_t needs)
{
	const struct zed_rx_subject *subject;
	int assertion;
	int holds;
	int at_start;
	int at_end;

	/* Works out what holds here when nothing has asked before. */
	if (state->holds_known == 0) {
		subject = state->subject;
		at_start = 0;
		if (state->position == subject->start)
			at_start = 1;
		at_end = 0;
		if (state->position == subject->end)
			at_end = 1;

		state->holds = 0;
		for (assertion = 1; assertion <= ASSERTIONS; assertion++) {
			if ((state->scan->kinds & (1U << (assertion - 1))) == 0)
				continue;

			holds = __zed_rx_assert_holds(assertion, state->previous, state->code, at_start, at_end, subject);
			if (holds != 0)
				state->holds |= 1U << (assertion - 1);
		}
		state->holds_known = 1;
	}

	/* An edge passes when nothing it needs is missing. */
	if ((needs & ~state->holds) != 0)
		return 0;

	/* Succeeded: everything it needs holds. */
	return 1;
}

/* Records a match from start to the position when it is better than the one kept. */
static void
scan_record(
	struct scan_state *state,
	size_t start)
{
	/* A match is better when it begins earlier, or, unless the shortest is wanted, at the same place and ends later. */
	if (state->found != 0) {
		if (start > state->match_start)
			return;
		if (start == state->match_start) {
			if (state->position <= state->match_end || state->find == ZED_RX_FIND_SHORTEST)
				return;
		}
	}

	state->found = 1;
	state->match_start = start;
	state->match_end = state->position;
}

/* Tells whether a match can begin at the position, so that a new thread is worth following. */
static int
scan_may_begin(
	const struct scan_state *state)
{
	const struct zed_rx_scan *scan;

	/* An empty match may be anywhere, and the ends of the subject have assertions of their own. */
	scan = state->scan;
	if (scan->always != 0)
		return 1;
	if (state->position == state->subject->start || state->position == state->subject->end)
		return 1;

	/* Elsewhere the character must be one a match can begin with. */
	if (state->code < 128U)
		return (int)((scan->first[state->code >> 5] >> (state->code & 31U)) & 1U);

	/* A character above 127, or a byte that begins none. */
	return scan->first_wide;
}

/* Tells whether nothing alive could better the match found. */
static int
scan_done(
	const struct scan_state *state)
{
	/* Any match will do when only its existence is asked. */
	if (state->find == ZED_RX_FIND_ANY)
		return 1;

	/* No thread is left to make the match longer or earlier. */
	if (state->now.count == 0)
		return 1;

	/* The start is settled when no thread waits that began before it, and with SHORTEST the end too. */
	if ((state->find == ZED_RX_FIND_START || state->find == ZED_RX_FIND_SHORTEST) && state->waiting >= state->match_start)
		return 1;

	/* A thread may still do better. */
	return 0;
}

/*
 * Moves the position on to the next byte that can begin a match, or to the end
 * of the subject.  Every byte passed over is a whole character below 128, or,
 * when a match cannot begin above 127, part of a character or a byte that
 * begins none; a byte below 128 is never inside a character, so where the move
 * stops is the start of one.
 */
static void
scan_skip_to_start(
	struct scan_state *state)
{
	const struct zed_rx_scan *scan;
	const char *bytes;
	size_t position;
	size_t end;
	unsigned char byte;

	scan = state->scan;
	bytes = state->subject->bytes;
	end = state->subject->end;

	/* Passes over the bytes no match begins with. */
	for (position = state->position; position < end; position++) {
		byte = (unsigned char)bytes[position];
		if (byte < 0x80U) {
			if (((scan->first[byte >> 5] >> (byte & 31U)) & 1U) != 0)
				break;
		} else if (scan->first_wide != 0) {
			break;
		}
	}

	/* The character before the new position is looked at by the assertions. */
	if (position != state->position) {
		state->position = position;
		scan_previous(state);
	}
}

/*
 * Moves the one thread alone at a place over the characters that keep it there.
 * With find other than LONGEST the place must not match on the way, as the
 * first of those matches would be the answer.
 */
static void
scan_skip_stay(
	struct scan_state *state)
{
	const struct zed_rx_scan_place *place;
	const char *bytes;
	size_t position;
	size_t end;
	unsigned char byte;

	place = &state->scan->place[state->now.place[0]];
	if (state->find != ZED_RX_FIND_LONGEST && place->matches != 0)
		return;

	/* The characters of the run are all below 128. */
	bytes = state->subject->bytes;
	end = state->subject->end;
	for (position = state->position; position < end; position++) {
		byte = (unsigned char)bytes[position];
		if (byte >= 0x80U)
			break;
		if (((place->stay[byte >> 5] >> (byte & 31U)) & 1U) == 0)
			break;
	}

	/* The thread stays at the place, further on. */
	if (position != state->position) {
		state->position = position;
		scan_previous(state);
	}
}

/* Finds the character before a position the scan has moved over to (it is past the subject's start). */
static void
scan_previous(
	struct scan_state *state)
{
	const char *bytes;
	unsigned char last;

	/* The character is wanted only by the assertions. */
	if (state->scan->kinds == 0)
		return;

	/* An ASCII byte is the character; another one is read from its start. */
	bytes = state->subject->bytes;
	last = (unsigned char)bytes[state->position - 1];
	if (last < 0x80U) {
		state->previous = (zed_rx_code)last;
		return;
	}
	(void)__zed_rx_decode_before(bytes, state->subject->start, state->position, &state->previous);
}
