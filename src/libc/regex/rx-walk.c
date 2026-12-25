/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table that divides a match into its groups when there is only one way.
 *
 * For each place of the scan table (and for the start) the ways to the next
 * place or to the end are written down with what they do to the groups, the
 * assertions on them ignored.  Given where a match starts and ends, the places
 * from which the end can still be reached are found from the end backwards,
 * and then the ways are chosen from the start forwards.  Ignoring assertions
 * only adds ways, and the match itself is one of them; so when exactly one way
 * is left at every step, it is the match's own, and the rules of the tree can
 * choose nothing else.  Whenever there are two or more, the walk gives up and
 * the caller finds the groups in the general way.  An expression in which one
 * origin reaches an instruction twice without taking a character (as in
 * (a*)*) gets no table, as the two ways write the groups differently.
 */

#include "src/libc/regex/rx-walk.h"

#include "src/libc/regex/rx-resolve.h"

#include <stdlib.h>
#include <string.h>

/* An instruction waiting to be followed, with how much of the path led to it. */
struct walk_frame {
	uint32_t inst;
	size_t depth;
};

/* What the building of a table works with. */
struct walk_builder {
	const struct zed_rx_pool *pool;
	const struct zed_rx_scan *scan;

	/* For each instruction, the last origin that reached it (origin + 1). */
	uint32_t *seen;

	/* The instructions waiting. */
	struct walk_frame *stack;

	/* The marked instructions on the way being followed. */
	uint32_t *path;

	/* Where the edges and operations go: NULL while only counting. */
	struct zed_rx_walk_edge *edge;
	struct zed_rx_walk_op *op;

	size_t edges;
	size_t ops;

	/* 1: the expression cannot have a table. */
	int refused;
};

static void walk_from(struct walk_builder *builder, uint32_t origin, uint32_t inst);
static void walk_add(struct walk_builder *builder, uint32_t to, size_t depth);
static void walk_all(struct walk_builder *builder, uint32_t *first);
static int make_sets(struct zed_rx_walk *walk, const struct zed_rx_scan *scan);
static int find_alive(const struct zed_rx_walk *walk, const struct zed_rx_scan *scan, const struct zed_rx_pool *pool, const struct zed_rx_set *sets, const struct zed_rx_subject *subject, size_t start, size_t end, struct zed_rx_places *alive);
static int choose_forward(const struct zed_rx_walk *walk, size_t start, size_t end, const struct zed_rx_places *alive, size_t *group_start, size_t *group_end);
static int has_place(const struct zed_rx_places *places, uint32_t place);
static void apply_ops(const struct zed_rx_walk *walk, const struct zed_rx_walk_edge *edge, size_t position, size_t *group_start, size_t *group_end);

/*
 * Makes the table from the forward program that scan's table was made of.
 *
 * The edges and operations are counted in a first pass and written in a second
 * one, so that the table holds no spare room.
 *
 * The marked instructions passed between two places become the operations of
 * the edge, and are applied when that edge is the way chosen.  A new
 * iteration first clears the groups within it, so that what is left at the end
 * is of the last iteration.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 and XSH regcomp (a subexpression
 * that took part in a match several times is reported for its last one).
 */
int
__zed_rx_walk_make(
	struct zed_rx_walk *walk,
	const struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool)
{
	struct walk_builder builder;
	uint32_t *first;
	int status;

	/* Starts with no table, which is what a failure or a refusal leaves. */
	memset(walk, 0, sizeof *walk);

	/* A table is made only of a scan table that fits the sets of places. */
	if (scan->place == NULL || scan->count == 0 || scan->count > ZED_RX_WALK_PLACES_MAX)
		return REG_OK;

	/* Makes the memory the walk over the program works with. */
	memset(&builder, 0, sizeof builder);
	builder.pool = pool;
	builder.scan = scan;
	builder.seen = (uint32_t *)calloc(pool->count, sizeof *builder.seen);
	builder.stack = (struct walk_frame *)malloc((pool->count + 1) * 2 * sizeof *builder.stack);
	builder.path = (uint32_t *)malloc(pool->count * sizeof *builder.path);
	first = (uint32_t *)calloc(scan->count + 2, sizeof *first);
	status = REG_OK;
	if (builder.seen == NULL || builder.stack == NULL || builder.path == NULL || first == NULL)
		status = REG_ESPACE;

	/* Counts the edges and operations, then writes them into arrays of that size. */
	if (status == REG_OK) {
		walk_all(&builder, first);
		if (builder.refused == 0) {
			builder.edge = (struct zed_rx_walk_edge *)malloc((builder.edges + 1) * sizeof *builder.edge);
			builder.op = (struct zed_rx_walk_op *)malloc((builder.ops + 1) * sizeof *builder.op);
			if (builder.edge == NULL || builder.op == NULL) {
				status = REG_ESPACE;
			} else {
				memset(builder.seen, 0, pool->count * sizeof *builder.seen);
				walk_all(&builder, first);
			}
		}
	}

	/* Gives the working memory back. */
	free(builder.seen);
	free(builder.stack);
	free(builder.path);

	/* Keeps the table only when one was written. */
	if (status == REG_OK && builder.refused == 0) {
		walk->edge = builder.edge;
		walk->op = builder.op;
		walk->first = first;
		walk->count = scan->count;
		status = make_sets(walk, scan);
		if (status != REG_OK)
			__zed_rx_walk_free(walk);
	} else {
		free(builder.edge);
		free(builder.op);
		free(first);
	}
	if (status != REG_OK)
		return status;

	/* Succeeded: the table is made, or the expression has none. */
	return REG_OK;
}

/* Frees a table; it is then empty. */
void
__zed_rx_walk_free(
	struct zed_rx_walk *walk)
{
	/* Gives every array back. */
	free(walk->takes);
	free(walk->previous);
	free(walk->first);
	free(walk->edge);
	free(walk->op);

	/* Leaves nothing behind, so that a second call finds nothing to free. */
	memset(walk, 0, sizeof *walk);
}

/*
 * Writes the byte offsets of the groups of the match from start to end, when
 * there is only one way to divide it.
 *
 * Procedure referenced: Alain Frisch, Luca Cardelli, "Greedy Regular
 * Expression Matching", ICALP 2004, Lecture Notes in Computer Science,
 * pp. 618-629, doi:10.1007/978-3-540-27836-8_53 (the positions reachable from
 * the end are found backwards, then the way is chosen forwards).
 */
int
__zed_rx_walk_run(
	const struct zed_rx_walk *walk,
	const struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool,
	const struct zed_rx_set *sets,
	const struct zed_rx_subject *subject,
	size_t start,
	size_t end,
	size_t *group_start,
	size_t *group_end,
	size_t group_count,
	int *decided)
{
	struct zed_rx_places local[ZED_RX_WALK_LOCAL + 1];
	struct zed_rx_places *alive;
	size_t length;
	size_t i;
	int found;

	/* Nothing is decided until the way is found. */
	*decided = 0;
	length = end - start;

	/* A short match keeps its sets on the stack. */
	alive = local;
	if (length > ZED_RX_WALK_LOCAL) {
		if (length >= (size_t)-1 / sizeof *alive)
			return REG_ESPACE;
		alive = (struct zed_rx_places *)malloc((length + 1) * sizeof *alive);
		if (alive == NULL)
			return REG_ESPACE;
	}
	memset(alive, 0, (length + 1) * sizeof *alive);

	/* Every group takes no part until the way says otherwise. */
	for (i = 1; i <= group_count; i++) {
		group_start[i] = ZED_RX_UNSET;
		group_end[i] = ZED_RX_UNSET;
	}

	/* Finds the places that reach the end, then chooses the way from the start. */
	found = find_alive(walk, scan, pool, sets, subject, start, end, alive);
	if (found != 0)
		*decided = choose_forward(walk, start, end, alive, group_start, group_end);

	/* Gives back the sets of a long match. */
	if (alive != local)
		free(alive);

	/* Succeeded: decided tells whether the groups were written. */
	return REG_OK;
}

/* Walks from every place and then from the start, filling the list of each. */
static void
walk_all(
	struct walk_builder *builder,
	uint32_t *first)
{
	const struct zed_rx_program *program;
	uint32_t origin;
	uint32_t count;
	uint32_t inst;

	/* Counts from nothing in each pass. */
	builder->edges = 0;
	builder->ops = 0;
	program = &builder->pool->program[ZED_RX_FORWARD];
	count = (uint32_t)builder->scan->count;

	/* The start is the origin after the last place. */
	for (origin = 0; origin <= count && builder->refused == 0; origin++) {
		first[origin] = (uint32_t)builder->edges;
		if (origin < count) {
			inst = builder->pool->inst[builder->scan->place[origin].inst].next;
		} else {
			inst = (uint32_t)program->start;
		}
		walk_from(builder, origin, inst);
	}
	first[count + 1] = (uint32_t)builder->edges;
}

/*
 * Follows every way from one instruction that takes no character, to the
 * instructions that take one and to the end.  A second arrival at any
 * instruction refuses the table.
 */
static void
walk_from(
	struct walk_builder *builder,
	uint32_t origin,
	uint32_t inst)
{
	const struct zed_rx_inst *here;
	struct walk_frame frame;
	size_t waiting;
	size_t depth;

	/* Follows the instructions, the path of each kept up to its depth. */
	builder->stack[0].inst = inst;
	builder->stack[0].depth = 0;
	waiting = 1;
	while (waiting > 0 && builder->refused == 0) {
		frame = builder->stack[--waiting];
		if (builder->seen[frame.inst] == origin + 1) {
			builder->refused = 1;
			break;
		}
		builder->seen[frame.inst] = origin + 1;
		here = &builder->pool->inst[frame.inst];
		depth = frame.depth;

		/* The ways go on until a character or the end. */
		switch (here->op) {
		case ZED_RX_OP_CHAR:
		case ZED_RX_OP_ANY:
		case ZED_RX_OP_ANY_ALL:
		case ZED_RX_OP_SET:
			walk_add(builder, here->other, depth);
			break;
		case ZED_RX_OP_MATCH:
			walk_add(builder, ZED_RX_SCAN_MATCH, depth);
			break;
		case ZED_RX_OP_SPLIT:
			builder->stack[waiting].inst = here->other;
			builder->stack[waiting].depth = depth;
			waiting++;
			builder->stack[waiting].inst = here->next;
			builder->stack[waiting].depth = depth;
			waiting++;
			break;
		case ZED_RX_OP_JUMP:
			if (here->mark != ZED_RX_MARK_NONE)
				builder->path[depth++] = frame.inst;
			builder->stack[waiting].inst = here->next;
			builder->stack[waiting].depth = depth;
			waiting++;
			break;
		default:
			/* An assertion is passed as if it held: it can only remove ways. */
			builder->stack[waiting].inst = here->next;
			builder->stack[waiting].depth = depth;
			waiting++;
			break;
		}
	}
}

/* Adds an edge with the operations of the path to it, or only counts it. */
static void
walk_add(
	struct walk_builder *builder,
	uint32_t to,
	size_t depth)
{
	const struct zed_rx_inst *mark;
	struct zed_rx_walk_edge *edge;
	struct zed_rx_walk_op *op;
	size_t i;

	/* A table has a most of both. */
	if (builder->edges >= ZED_RX_WALK_EDGES_MAX || depth > ZED_RX_WALK_OPS_MAX - builder->ops) {
		builder->refused = 1;
		return;
	}

	/* The second pass writes what the first counted. */
	if (builder->edge != NULL) {
		edge = &builder->edge[builder->edges];
		edge->to = to;
		edge->op_first = (uint32_t)builder->ops;
		edge->op_count = (uint32_t)depth;
		/* One operation for each marked instruction of the path, in order. */
		for (i = 0; i < depth; i++) {
			mark = &builder->pool->inst[builder->path[i]];
			op = &builder->op[builder->ops + i];
			op->mark = mark->mark;
			op->low = mark->arg;
			op->high = mark->other;
		}
	}

	/* Counts the edge and its operations. */
	builder->edges++;
	builder->ops += depth;
}

/* Makes the sets of places a run uses: what takes each character, what leads where, what can end. */
static int
make_sets(
	struct zed_rx_walk *walk,
	const struct zed_rx_scan *scan)
{
	const struct zed_rx_walk_edge *edge;
	uint32_t place;
	uint32_t i;
	unsigned c;

	/* Makes the two tables. */
	walk->takes = (struct zed_rx_places *)calloc(128, sizeof *walk->takes);
	walk->previous = (struct zed_rx_places *)calloc(walk->count, sizeof *walk->previous);
	if (walk->takes == NULL || walk->previous == NULL)
		return REG_ESPACE;

	/* Every place puts itself in the sets of the characters it takes and of where it leads. */
	for (place = 0; place < (uint32_t)walk->count; place++) {
		/* The characters below 128 it takes. */
		for (c = 0; c < 128; c++) {
			if (((scan->place[place].ascii[c >> 5] >> (c & 31U)) & 1U) != 0)
				walk->takes[c].word[place >> 5] |= (uint32_t)1U << (place & 31U);
		}

		/* The end makes it a last place; another place makes it one of those before. */
		for (i = walk->first[place]; i < walk->first[place + 1]; i++) {
			edge = &walk->edge[i];
			if (edge->to == ZED_RX_SCAN_MATCH) {
				walk->last.word[place >> 5] |= (uint32_t)1U << (place & 31U);
			} else {
				walk->previous[edge->to].word[place >> 5] |= (uint32_t)1U << (place & 31U);
			}
		}
	}

	/* Succeeded: the sets are made. */
	return REG_OK;
}

/*
 * Finds, for each character position of the match, the places that take the
 * character there and from which the end is reached exactly.  Returns 0 when
 * there is none somewhere.  The positions inside a character keep an empty set.
 */
static int
find_alive(
	const struct zed_rx_walk *walk,
	const struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool,
	const struct zed_rx_set *sets,
	const struct zed_rx_subject *subject,
	size_t start,
	size_t end,
	struct zed_rx_places *alive)
{
	struct zed_rx_places candidates;
	struct zed_rx_places live;
	struct zed_rx_places previous;
	zed_rx_code code;
	size_t position;
	size_t width;
	uint32_t place;
	int candidate;
	int takes;

	/* Walks the characters from the end of the match back to its start. */
	candidates = walk->last;
	memset(&previous, 0, sizeof previous);
	for (position = end; position > start; position -= width) {
		/* Reads the character that ends at the position. */
		width = __zed_rx_decode_before(subject->bytes, start, position, &code);

		/* Keeps the candidates that take the character. */
		if (code < 128U) {
			live.word[0] = candidates.word[0] & walk->takes[code].word[0];
			live.word[1] = candidates.word[1] & walk->takes[code].word[1];
		} else {
			/* A character above 127 is asked of each candidate's instruction. */
			memset(&live, 0, sizeof live);
			for (place = 0; place < (uint32_t)walk->count; place++) {
				candidate = has_place(&candidates, place);
				if (candidate == 0)
					continue;
				takes = __zed_rx_inst_takes(&pool->inst[scan->place[place].inst], sets, code);
				if (takes != 0)
					live.word[place >> 5] |= (uint32_t)1U << (place & 31U);
			}
		}

		/* A character no candidate takes means the walk cannot follow the match. */
		if (live.word[0] == 0 && live.word[1] == 0)
			return 0;
		alive[position - width - start] = live;

		/* The candidates before are those that lead to a live place; the same set gives the same ones. */
		if (live.word[0] == previous.word[0] && live.word[1] == previous.word[1])
			continue;
		previous = live;
		memset(&candidates, 0, sizeof candidates);

		/* Joins what leads to each live place. */
		for (place = 0; place < (uint32_t)walk->count; place++) {
			candidate = has_place(&live, place);
			if (candidate == 0)
				continue;
			candidates.word[0] |= walk->previous[place].word[0];
			candidates.word[1] |= walk->previous[place].word[1];
		}
	}

	/* Succeeded: every character of the match has places. */
	return 1;
}

/*
 * Chooses the way from the start through the live places, writing the groups.
 * Returns 0 as soon as there is not exactly one.
 */
static int
choose_forward(
	const struct zed_rx_walk *walk,
	size_t start,
	size_t end,
	const struct zed_rx_places *alive,
	size_t *group_start,
	size_t *group_end)
{
	const struct zed_rx_walk_edge *edge;
	const struct zed_rx_walk_edge *chosen;
	size_t position;
	uint32_t current;
	uint32_t i;
	int matches;
	int usable;

	/* Goes from the start of the program over one character at a time. */
	current = (uint32_t)walk->count;
	position = start;
	for (;;) {
		/* The ways that can still reach the end. */
		matches = 0;
		chosen = NULL;
		for (i = walk->first[current]; i < walk->first[current + 1]; i++) {
			edge = &walk->edge[i];
			if (position == end) {
				usable = edge->to == ZED_RX_SCAN_MATCH;
			} else {
				usable = 0;
				if (edge->to != ZED_RX_SCAN_MATCH)
					usable = has_place(&alive[position - start], edge->to);
			}
			if (usable == 0)
				continue;
			matches++;
			chosen = edge;
		}

		/* Two ways, or none, and the walk cannot tell. */
		if (matches != 1)
			return 0;

		/* Does what the way does to the groups. */
		apply_ops(walk, chosen, position, group_start, group_end);
		if (position == end)
			break;

		/* Moves over the character, to the next position that has places. */
		current = chosen->to;
		for (position++; position < end; position++) {
			if (alive[position - start].word[0] != 0 || alive[position - start].word[1] != 0)
				break;
		}
	}

	/* Succeeded: the way is the only one. */
	return 1;
}

/* Tells whether a set holds a place. */
static int
has_place(
	const struct zed_rx_places *places,
	uint32_t place)
{
	/* The bit of the place in its word. */
	return (int)((places->word[place >> 5] >> (place & 31U)) & 1U);
}

/* Does the operations of an edge at a position. */
static void
apply_ops(
	const struct zed_rx_walk *walk,
	const struct zed_rx_walk_edge *edge,
	size_t position,
	size_t *group_start,
	size_t *group_end)
{
	const struct zed_rx_walk_op *op;
	uint32_t group;
	uint32_t i;

	/* Each in the order the way passes them. */
	for (i = 0; i < edge->op_count; i++) {
		op = &walk->op[edge->op_first + i];
		if (op->mark == ZED_RX_MARK_OPEN) {
			group_start[op->low] = position;
			group_end[op->low] = ZED_RX_UNSET;
		} else if (op->mark == ZED_RX_MARK_CLOSE) {
			group_end[op->low] = position;
		} else {
			for (group = op->low; group < op->high; group++) {
				group_start[group] = ZED_RX_UNSET;
				group_end[group] = ZED_RX_UNSET;
			}
		}
	}
}
