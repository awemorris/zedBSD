/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How what the variables of a function hold comes together where the ways of a
 * parting statement meet (15.2.5): the statement after an if or a switch, the
 * target of the breaks or the continues of a loop, and the start of each
 * iteration of a loop.
 *
 * A statement that parts the flow notes how long the list of changes is.  Each
 * way that reaches the join records the contents of the variables changed since
 * then, and the changes are taken back before the next way is walked.  Only
 * those variables are joined, so the work does not grow with the number of
 * variables times the number of statements.
 */

#include "wgsl/uniform.h"

#include <errno.h>
#include <stdlib.h>

/* The text of the refusal of a function with too many arrivals. */
#define JOIN_TOO_COMPLEX	"the function is too complex to check"

static int join_compare(const void *left, const void *right);
static int join_contents(struct wgsl_uniform_run *run, const struct wgsl_uniform_arrival *arrivals, size_t count, uint32_t before, uint32_t *made);

/* Makes a join with no way yet, from what the variables hold here. */
void
wgsl_uniform_join_open(
	const struct wgsl_uniform_run *run,
	struct wgsl_uniform_join *join)
{
	join->first = 0;
	join->ways = 0;
	join->base = run->changes.count;
}

/*
 * Records one way into a join: the contents of each variable changed since the
 * ways parted, once each.
 */
int
wgsl_uniform_arrive(
	struct wgsl_uniform_run *run,
	struct wgsl_uniform_join *join)
{
	const struct wgsl_node *nodes;
	const struct wgsl_uniform_change *change;
	struct wgsl_uniform_arrival arrival;
	size_t index;
	uint32_t root;
	int status;

	/* The way is counted, and the changes looked at are work of the module. */
	join->ways++;
	status = wgsl_validate_steps(run->validator, (uint32_t)(run->changes.count - join->base));
	if (status != 0)
		return status;

	/* A variable changed more than once is recorded once, as the last change left it. */
	run->merge_number++;
	for (index = join->base; index < run->changes.count; index++) {
		change = wb_vector_at(&run->changes, index);
		root = change->root;
		if (run->merged[root] == run->merge_number)
			continue;
		run->merged[root] = run->merge_number;

		/* Refuses a function whose arrivals would pass the bound of its edges. */
		if (run->arrivals.count >= WGSL_MAX_UNIFORM_EDGES) {
			nodes = run->validator->module->nodes;
			status = wgsl_validate_refuse_token(run->validator, nodes[run->function].token, JOIN_TOO_COMPLEX);
			return status;
		}

		/* The arrival joins the chain of its join. */
		arrival.next = join->first;
		arrival.root = root;
		arrival.contents = run->values[root];
		status = wb_vector_push(&run->arrivals, &arrival);
		if (status != 0)
			return status;
		join->first = (uint32_t)run->arrivals.count - 1U;
	}

	/* Succeeded: the way is recorded. */
	return 0;
}

/* Takes back every change made since the list of changes was base long. */
void
wgsl_uniform_rewind(
	struct wgsl_uniform_run *run,
	size_t base)
{
	const struct wgsl_uniform_change *change;
	size_t index;

	/* The latest first, so that each variable ends as it was at base. */
	for (index = run->changes.count; index > base; index--) {
		change = wb_vector_at(&run->changes, index - 1U);
		run->values[change->root] = change->before;
	}
	run->changes.count = base;
}

/*
 * Gives each variable changed on any way the contents it has after the join,
 * with the changes of the ways taken back already.  A variable a way did not
 * change keeps what it held where the ways parted on that way.  A variable that
 * did not exist there was declared on one of the ways: it is only joined when
 * declared is set, for the continuing block, which sees those of the loop's
 * body.
 */
int
wgsl_uniform_join_close(
	struct wgsl_uniform_run *run,
	const struct wgsl_uniform_join *join,
	int declared)
{
	const struct wgsl_uniform_arrival *arrivals;
	const struct wgsl_uniform_arrival *arrival;
	uint32_t next;
	uint32_t root;
	uint32_t before;
	uint32_t made;
	uint32_t kept;
	size_t first;
	size_t end;
	size_t count;
	int status;

	/* No way reaches the join, so nothing after it is walked. */
	if (join->ways == 0U)
		return 0;

	/* The arrivals of this join, brought together by variable. */
	wb_vector_clear(&run->closing);
	for (next = join->first; next != 0U; next = arrival->next) {
		arrival = wb_vector_at(&run->arrivals, next);
		status = wb_vector_push(&run->closing, arrival);
		if (status != 0)
			return status;
	}
	count = run->closing.count;
	if (count == 0U)
		return 0;
	qsort(run->closing.items, count, sizeof(struct wgsl_uniform_arrival), join_compare);

	/* One run of the sorted list for each variable. */
	arrivals = run->closing.items;
	for (first = 0; first < count; first = end) {
		root = arrivals[first].root;
		for (end = first + 1U; end < count; end++) {
			if (arrivals[end].root != root)
				break;
		}

		/* A variable declared on a way does not exist after the statement. */
		before = run->values[root];
		if (before == WGSL_UNIFORM_NOWHERE && declared == 0)
			continue;

		/* The ways that did not change it leave it as it was where they parted. */
		kept = WGSL_UNIFORM_NOWHERE;
		if (end - first < (size_t)join->ways)
			kept = before;
		status = join_contents(run, &arrivals[first], end - first, kept, &made);
		if (status != 0)
			return status;
		if (made == before)
			continue;
		status = wgsl_uniform_write(run, root, made);
		if (status != 0)
			return status;
	}

	/* Succeeded: each variable holds what comes out of the join. */
	return 0;
}

/*
 * Gives each variable declared outside the loop that the loop writes a node for
 * what it holds at the start of an iteration, which leads to what it held
 * before the loop; wgsl_uniform_carry_end leads it to the end of an iteration.
 * The writes of the loop are those of the nodes below it in the part that
 * repeats, which begins at the token start.
 */
int
wgsl_uniform_carry(
	struct wgsl_uniform_run *run,
	uint32_t loop,
	uint32_t start)
{
	const struct wgsl_validated *validated;
	const struct wgsl_node *nodes;
	const struct wgsl_write *write;
	struct wgsl_uniform_carried carried;
	size_t low;
	size_t high;
	size_t middle;
	size_t index;
	uint32_t root;
	uint32_t made;
	uint32_t examined;
	int status;

	/* The writes are by node: those below the loop end where its number would stand. */
	validated = run->validator->validated;
	nodes = run->validator->module->nodes;
	low = 0;
	high = validated->writes.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		write = wb_vector_at(&validated->writes, middle);
		if (write->node < loop)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Backwards, as far as the writes of the part that repeats go. */
	run->merge_number++;
	examined = 0;
	for (index = low; index > 0U; index--) {
		write = wb_vector_at(&validated->writes, index - 1U);
		if (nodes[write->node].first < start)
			break;
		examined++;

		/* A variable declared inside is new in each iteration. */
		root = write->root;
		if (nodes[root].first >= start)
			continue;
		if (run->merged[root] == run->merge_number)
			continue;
		run->merged[root] = run->merge_number;

		/* The node joins what was before with what an iteration leaves. */
		status = wgsl_uniform_node(run, &made);
		if (status != 0)
			return status;
		status = wgsl_uniform_edge(run, made, run->values[root]);
		if (status != 0)
			return status;
		status = wgsl_uniform_write(run, root, made);
		if (status != 0)
			return status;
		carried.root = root;
		carried.node = made;
		status = wb_vector_push(&run->carried, &carried);
		if (status != 0)
			return status;
	}

	/* A loop inside a loop looks at the same writes again, so they are counted. */
	status = wgsl_validate_steps(run->validator, examined);
	if (status != 0)
		return status;

	/* Succeeded: each variable written has its node. */
	return 0;
}

/* Leads the nodes of the loop whose carried variables begin at base to what the variables hold now. */
int
wgsl_uniform_carry_end(
	struct wgsl_uniform_run *run,
	size_t base)
{
	const struct wgsl_uniform_carried *carried;
	size_t index;
	int status;

	/* What each holds after the continuing block reaches the next iteration. */
	for (index = base; index < run->carried.count; index++) {
		carried = wb_vector_at(&run->carried, index);
		status = wgsl_uniform_edge(run, carried->node, run->values[carried->root]);
		if (status != 0)
			return status;
	}

	/* Succeeded: the nodes lead to the end of an iteration too. */
	return 0;
}

/* Orders two arrivals by the variable. */
static int
join_compare(
	const void *left,
	const void *right)
{
	const struct wgsl_uniform_arrival *first;
	const struct wgsl_uniform_arrival *second;

	/* The variables are compared; the order among one variable's does not matter. */
	first = left;
	second = right;
	if (first->root < second->root)
		return -1;
	if (first->root > second->root)
		return 1;

	/* Succeeded: they are of one variable. */
	return 0;
}

/*
 * The node of the contents that come out of a join: the one every way gives, or
 * a new node leading to all of them.  before is what the ways that did not
 * change the variable leave, or nowhere when every way changed it.
 */
static int
join_contents(
	struct wgsl_uniform_run *run,
	const struct wgsl_uniform_arrival *arrivals,
	size_t count,
	uint32_t before,
	uint32_t *made)
{
	uint32_t first;
	uint32_t contents;
	uint32_t joined;
	size_t index;
	int same;
	int status;

	/* Whether every way gives one node, and whether one of them may not be uniform. */
	first = arrivals[0].contents;
	same = 1;
	for (index = 0; index < count; index++) {
		contents = arrivals[index].contents;
		if (contents == WGSL_UNIFORM_MAYBE) {
			*made = WGSL_UNIFORM_MAYBE;
			return 0;
		}
		if (contents != first)
			same = 0;
	}
	if (before == WGSL_UNIFORM_MAYBE) {
		*made = WGSL_UNIFORM_MAYBE;
		return 0;
	}
	if (before != WGSL_UNIFORM_NOWHERE && before != first)
		same = 0;
	if (same != 0) {
		*made = first;
		return 0;
	}

	/* A node leading to what each way gives. */
	status = wgsl_uniform_node(run, &joined);
	if (status != 0)
		return status;
	for (index = 0; index < count; index++) {
		status = wgsl_uniform_edge(run, joined, arrivals[index].contents);
		if (status != 0)
			return status;
	}
	status = wgsl_uniform_edge(run, joined, before);
	if (status != 0)
		return status;
	*made = joined;

	/* Succeeded: the node leads to every way's contents. */
	return 0;
}
