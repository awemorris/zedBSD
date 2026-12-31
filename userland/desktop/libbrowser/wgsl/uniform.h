/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The uniformity analysis of a WGSL module (15.2): which functions may only be
 * called where every invocation goes the same way, and which values are the
 * same in all of them.
 *
 * Each function is made into a graph whose edges say "what the first node needs
 * to be uniform needs the second to be uniform too".  A requirement is a need
 * on a node; it fails when the node MAYBE, which may not be uniform, can be
 * reached from it.  What a caller must know of a function is kept in a summary,
 * made after those of the functions it calls, so no function is walked twice.
 */

#ifndef KEILAND_BROWSER_WGSL_UNIFORM_H
#define KEILAND_BROWSER_WGSL_UNIFORM_H

#include "wgsl/validate-internal.h"

/* The fixed nodes of a graph; those of a function follow. */
#define WGSL_UNIFORM_NOWHERE	0U	/* no node */
#define WGSL_UNIFORM_MAYBE	1U	/* what may not be uniform */
#define WGSL_UNIFORM_START	2U	/* the flow at the start of the function */
#define WGSL_UNIFORM_FIXED	3U	/* how many fixed nodes there are: a parameter's two nodes follow */

/* The bounds of one function's graph. */
#define WGSL_MAX_UNIFORM_NODES	(2U * 1024U * 1024U)
#define WGSL_MAX_UNIFORM_EDGES	(4U * 1024U * 1024U)

/*
 * The rule of the need that asks a pointer to be the same in every invocation.
 * It takes the place of the unnamed rule in a need, only to choose the text of
 * the refusal; such a need is always an error, so it never makes a notice.
 */
#define WGSL_UNIFORM_RULE_POINTER	3U

/* One edge of a graph. */
struct wgsl_uniform_edge {
	uint32_t from;
	uint32_t to;
};

/* Something that must be uniform, and the call of a built-in function that asks for it. */
struct wgsl_uniform_need {
	uint32_t target;	/* the node that must be uniform */
	uint32_t at;		/* the CALL node of the built-in function */
	uint8_t severity;	/* enum wgsl_severity */
	uint8_t rule;		/* enum wgsl_rule, or WGSL_UNIFORM_RULE_POINTER */
};

/* What a caller must know of a parameter; at is 0 when nothing is asked. */
struct wgsl_uniform_ask {
	uint32_t at;
	uint8_t severity;
	uint8_t rule;
};

/* What a caller must know of one parameter of a function. */
struct wgsl_uniform_parameter {
	struct wgsl_uniform_ask value;		/* what is asked of the value, or of where a pointer points */
	struct wgsl_uniform_ask contents;	/* of what is there before the call */
	uint8_t returned;			/* whether the result depends on the value */
	uint8_t returned_contents;		/* whether it depends on the contents */
	uint8_t written;			/* whether the function writes there */
	uint8_t maybe;				/* whether it may leave there what is not uniform */
	struct wgsl_run sources;		/* in the sources of the run: what its contents come from */
};

/* A parameter's value or contents that reach the contents of another one. */
struct wgsl_uniform_source {
	uint32_t parameter;	/* its place among the parameters, from 0 */
	uint32_t contents;	/* 0 for the value, 1 for the contents */
};

/* What a caller must know of a function. */
struct wgsl_uniform_summary {
	struct wgsl_uniform_ask call;	/* what is asked of the flow the call is made in */
	uint32_t maybe;			/* whether the result may not be uniform */
	struct wgsl_run parameters;	/* in the parameters of the run */
};

/* One variable's contents replaced, so that a branch can be taken back. */
struct wgsl_uniform_change {
	uint32_t root;
	uint32_t before;
};

/*
 * The contents a variable has on one way into a join.  The arrivals of one join
 * are a chain through the run's list, so that those of an inner join do not
 * move those of an outer one.
 */
struct wgsl_uniform_arrival {
	uint32_t next;		/* the arrival before it in the same join, or 0 */
	uint32_t root;
	uint32_t contents;
};

/*
 * Ways of a parting statement that come together: the statement after an if or
 * a switch, the target of the breaks of a loop, or of its continues.
 */
struct wgsl_uniform_join {
	uint32_t first;		/* the last arrival, or 0 */
	uint32_t ways;		/* how many ways arrived */
	size_t base;		/* how long the list of changes was where the ways parted */
};

/* A variable a loop writes, and the node that joins what it holds at the start of each iteration. */
struct wgsl_uniform_carried {
	uint32_t root;
	uint32_t node;
};

/*
 * One run of the analysis over a module: the graph of the function being walked
 * and the summaries of those walked before it.  It owns its arrays until
 * wgsl_uniform_release frees them; the graph's arrays are used again from one
 * function to the next.
 */
struct wgsl_uniform_run {
	struct wgsl_validator *validator;

	/* The graph of the function being walked. */
	uint32_t node_count;
	struct wb_vector edges;			/* struct wgsl_uniform_edge */
	struct wb_vector needs;			/* struct wgsl_uniform_need */
	struct wb_vector changes;		/* struct wgsl_uniform_change */
	uint32_t *values;			/* by node of the tree: a let's or a parameter's value, a variable's contents now */
	uint32_t *paths;			/* by node of the tree: where a pointer let or parameter points */
	uint32_t function;			/* the FUNCTION node */
	uint32_t result;			/* the node of what the function returns, or 0 */
	uint8_t severity;			/* of derivative_uniformity where the walk is */
	uint8_t first_severity;			/* of derivative_uniformity as the directives give it */
	struct wb_vector outs;			/* uint32_t: the nodes of what the written pointer parameters hold at the end */
	struct wb_vector arguments;		/* uint32_t: the nodes of the arguments of the calls being walked */
	uint32_t *merged;			/* by node of the tree: the number of the last joining that took the root */
	uint32_t merge_number;

	/* The parting statements around the walk. */
	struct wb_vector arrivals;		/* struct wgsl_uniform_arrival, from place 1 */
	struct wb_vector closing;		/* struct wgsl_uniform_arrival: those of the join being closed */
	struct wb_vector carried;		/* struct wgsl_uniform_carried, those of the loops around */
	struct wgsl_uniform_join *breaks;	/* where a break goes, or NULL */
	struct wgsl_uniform_join *continues;	/* where a continue goes, or NULL */

	/* The summaries of the functions walked. */
	struct wb_vector summaries;		/* struct wgsl_uniform_summary, by place in names.order */
	struct wb_vector parameters;		/* struct wgsl_uniform_parameter */
	struct wb_vector sources;		/* struct wgsl_uniform_source */

	/* What the traversal keeps. */
	uint32_t *heads;			/* by graph node: where its edges begin in targets */
	uint32_t *targets;			/* the targets of the edges, by their source */
	uint32_t *marks;			/* by graph node: the number of the traversal that reached it */
	uint32_t *stack;			/* the nodes a traversal reached */
	size_t heads_capacity;
	size_t targets_capacity;
	size_t marks_capacity;
	size_t stack_capacity;
	uint32_t mark_number;
};

/* The step of the validation (uniform.c), and the making of every summary for one who looks at them. */
int wgsl_uniform_validate(struct wgsl_validator *validator);
int wgsl_uniform_summarize_all(struct wgsl_uniform_run *run, struct wgsl_validator *validator);
void wgsl_uniform_release(struct wgsl_uniform_run *run);

/* Making the graph (uniform.c). */
int wgsl_uniform_node(struct wgsl_uniform_run *run, uint32_t *made);
int wgsl_uniform_edge(struct wgsl_uniform_run *run, uint32_t from, uint32_t to);
int wgsl_uniform_either(struct wgsl_uniform_run *run, uint32_t first, uint32_t second, uint32_t *made);
int wgsl_uniform_need(struct wgsl_uniform_run *run, uint32_t target, uint32_t at, uint8_t severity, uint8_t rule);
int wgsl_uniform_write(struct wgsl_uniform_run *run, uint32_t root, uint32_t contents);
int wgsl_uniform_written(const struct wgsl_uniform_run *run, uint32_t parameter);
int wgsl_uniform_exits(struct wgsl_uniform_run *run);
int wgsl_uniform_attributes(struct wgsl_uniform_run *run, uint32_t node);

/* Bringing the ways of a parting statement together (uniform-join.c). */
void wgsl_uniform_join_open(const struct wgsl_uniform_run *run, struct wgsl_uniform_join *join);
int wgsl_uniform_arrive(struct wgsl_uniform_run *run, struct wgsl_uniform_join *join);
void wgsl_uniform_rewind(struct wgsl_uniform_run *run, size_t base);
int wgsl_uniform_join_close(struct wgsl_uniform_run *run, const struct wgsl_uniform_join *join, int declared);
int wgsl_uniform_carry(struct wgsl_uniform_run *run, uint32_t loop, uint32_t start);
int wgsl_uniform_carry_end(struct wgsl_uniform_run *run, size_t base);

/* The expressions (uniform-expression.c). */
int wgsl_uniform_expression(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *value);

/* A block and a list of statements (uniform-statement.c): *after is the flow once they have gone on. */
int wgsl_uniform_block(struct wgsl_uniform_run *run, uint32_t block, uint32_t flow, uint32_t *after);
int wgsl_uniform_statements(struct wgsl_uniform_run *run, uint32_t first, uint32_t flow, uint32_t *after);

#endif
