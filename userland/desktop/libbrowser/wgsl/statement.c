/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the statements of a WGSL function ask of their expressions: the place
 * an assignment, a ++ or a -- writes to, the value it takes, the bool of a
 * condition, the one integer type of a switch and of its cases, whose values
 * are all different, the value a return gives, and whether a call may stand
 * alone.
 *
 * Where a value is not known yet (a call of a built-in function, for now),
 * what depends on it is not judged.  Whether every way through a function
 * returns, and what a statement may follow, are not judged here.
 */

#include "wgsl/check-internal.h"

#include <errno.h>
#include <stdlib.h>

/* The texts of the refusals. */
#define STATEMENT_NOT_ASSIGNABLE	"this cannot be assigned to"
#define STATEMENT_NOT_COUNTER		"this must be an i32 or a u32 that can be read and written"
#define STATEMENT_NOT_BOOL		"a condition must be a bool"
#define STATEMENT_NOT_SWITCH		"a switch takes an i32 or a u32"
#define STATEMENT_NOT_CONSTANT		"this must be a constant expression"
#define STATEMENT_IN_SWITCH		"the value is already in this switch"
#define STATEMENT_RETURNS_NOTHING	"this function returns no value"
#define STATEMENT_MUST_RETURN		"this function must return a value"

/* One value of a case, and the node that writes it. */
struct statement_value {
	int64_t value;
	uint32_t node;
};

static int statement_discard(struct wgsl_checker *checker, uint32_t node);
static int statement_assign(struct wgsl_checker *checker, uint32_t left, uint32_t right);
static int statement_compound(struct wgsl_checker *checker, uint32_t node);
static int statement_step(struct wgsl_checker *checker, uint32_t node);
static int statement_place(struct wgsl_checker *checker, uint32_t node, int read, const char *text, uint32_t *store);
static int statement_condition(struct wgsl_checker *checker, uint32_t node);
static int statement_switch(struct wgsl_checker *checker, uint32_t node);
static int statement_selector(struct wgsl_checker *checker, uint32_t node, uint32_t *selected);
static int statement_cases(struct wgsl_checker *checker, uint32_t node, uint32_t selected, uint32_t *type);
static int statement_distinct(struct wgsl_checker *checker, uint32_t node, uint32_t type);
static int statement_values(struct wgsl_checker *checker, uint32_t node, uint32_t type, struct wb_vector *values);
static int statement_compare(const void *first, const void *second);
static int statement_return(struct wgsl_checker *checker, uint32_t node);

/*
 * Checks the expressions a statement takes, which have been worked out.  What
 * is no statement of those is left as it is.
 */
int
wgsl_statement_node(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *statement;
	int status;

	/* Each kind of statement takes its expressions its own way. */
	statement = &checker->checked->module->nodes[node];
	status = 0;
	switch (statement->kind) {
	case WGSL_NODE_ASSIGN:
		if (statement->a == 0U)
			status = statement_discard(checker, statement->b);
		else if (statement->detail == WGSL_TOKEN_ASSIGN)
			status = statement_assign(checker, statement->a, statement->b);
		else
			status = statement_compound(checker, node);
		break;
	case WGSL_NODE_STEP:
		status = statement_step(checker, node);
		break;
	case WGSL_NODE_BRANCH:
		/* An else has no condition. */
		if (statement->a != 0U)
			status = statement_condition(checker, statement->a);
		break;
	case WGSL_NODE_WHILE:
	case WGSL_NODE_BREAK_IF:
		status = statement_condition(checker, statement->a);
		break;
	case WGSL_NODE_FOR:
		if (statement->b != 0U)
			status = statement_condition(checker, statement->b);
		break;
	case WGSL_NODE_SWITCH:
		status = statement_switch(checker, node);
		break;
	case WGSL_NODE_RETURN:
		status = statement_return(checker, node);
		break;
	case WGSL_NODE_CALL_STATEMENT:
		status = wgsl_call_statement(checker, node);
		break;
	default:
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the statement takes what it may. */
	return 0;
}

/* "_ = e" takes any value, an abstract one in its concrete type. */
static int
statement_discard(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t type;
	int status;

	/* The value is loaded. */
	status = wgsl_expression_value(checker, node, &type);
	if (status != 0)
		return status;
	if (type == 0U)
		return 0;

	/* It is taken as a concrete type. */
	status = wgsl_expression_concrete(checker, node, type, &type);
	if (status != 0)
		return status;
	status = wgsl_expression_use(checker, node, type);
	if (status != 0)
		return status;

	/* Succeeded: the value may be thrown away. */
	return 0;
}

/* "a = e" writes to a place whose values can be copied a value of its type. */
static int
statement_assign(
	struct wgsl_checker *checker,
	uint32_t left,
	uint32_t right)
{
	const struct wgsl_type *found;
	uint32_t store;
	uint32_t type;
	int status;

	/* The left side is a reference that can be written. */
	status = statement_place(checker, left, 0, STATEMENT_NOT_ASSIGNABLE, &store);
	if (status != 0)
		return status;
	if (store != 0U) {
		found = wgsl_type_at(&checker->checked->types, store);
		if ((found->flags & WGSL_TYPE_CONSTRUCTIBLE) == 0) {
			status = wgsl_check_refuse(checker, left, STATEMENT_NOT_ASSIGNABLE);
			return status;
		}
	}

	/* The right side is taken as what the place holds. */
	status = wgsl_expression_value(checker, right, &type);
	if (status != 0)
		return status;
	if (type == 0U || store == 0U)
		return 0;
	status = wgsl_expression_use(checker, right, store);
	if (status != 0)
		return status;

	/* Succeeded: the value may be stored. */
	return 0;
}

/* "a op= e" reads and writes a place, the operator giving what the place holds. */
static int
statement_compound(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *statement;
	uint32_t store;
	uint32_t type;
	int status;

	/* The left side is a reference that can be read and written. */
	statement = &checker->checked->module->nodes[node];
	status = statement_place(checker, statement->a, 1, STATEMENT_NOT_ASSIGNABLE, &store);
	if (status != 0)
		return status;

	/* A place that is not known leaves only the right side to check. */
	if (store == 0U) {
		status = wgsl_expression_value(checker, statement->b, &type);
		return status;
	}
	status = wgsl_operator_compound(checker, node, store);
	if (status != 0)
		return status;

	/* Succeeded: the operator fits the place. */
	return 0;
}

/* "a++" and "a--" take an i32 or u32 place that can be read and written. */
static int
statement_step(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t target;
	uint32_t store;
	int status;

	/* The place. */
	target = checker->checked->module->nodes[node].a;
	status = statement_place(checker, target, 1, STATEMENT_NOT_COUNTER, &store);
	if (status != 0)
		return status;

	/* Only the integers count. */
	if (store != 0U && store != WGSL_TYPE_I32 && store != WGSL_TYPE_U32) {
		status = wgsl_check_refuse(checker, target, STATEMENT_NOT_COUNTER);
		return status;
	}

	/* Succeeded: the place can be counted. */
	return 0;
}

/*
 * Gives what the reference a statement writes to holds, refusing with text what
 * is no reference that can be written (and, when read is set, read); *store is
 * 0 when the place is not known.
 */
static int
statement_place(
	struct wgsl_checker *checker,
	uint32_t node,
	int read,
	const char *text,
	uint32_t *store)
{
	const struct wgsl_type *found;
	uint32_t stage;
	int writable;
	int status;

	/* What is not known is not judged. */
	*store = 0;
	stage = checker->checked->node_stages[node];
	if (stage == WGSL_STAGE_UNKNOWN)
		return 0;

	/* Only a reference is a place, and its access says what may be done. */
	writable = 0;
	found = NULL;
	if (stage != WGSL_STAGE_NONE) {
		found = wgsl_type_at(&checker->checked->types, checker->checked->node_types[node]);
		if (found->kind == WGSL_TYPE_REFERENCE && found->detail == WGSL_ACCESS_READ_WRITE)
			writable = 1;
		if (found->kind == WGSL_TYPE_REFERENCE && found->detail == WGSL_ACCESS_WRITE && read == 0)
			writable = 1;
	}
	if (writable == 0) {
		status = wgsl_check_refuse(checker, node, text);
		return status;
	}
	*store = found->element;

	/* Succeeded: what the place holds. */
	return 0;
}

/* The condition of if, while, for and break if is a bool. */
static int
statement_condition(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t type;
	int status;

	/* The value is loaded. */
	status = wgsl_expression_value(checker, node, &type);
	if (status != 0)
		return status;
	if (type == 0U)
		return 0;

	/* It must be a single bool. */
	if (type != WGSL_TYPE_BOOL) {
		status = wgsl_check_refuse(checker, node, STATEMENT_NOT_BOOL);
		return status;
	}
	status = wgsl_expression_use(checker, node, type);
	if (status != 0)
		return status;

	/* Succeeded: the condition may be tested. */
	return 0;
}

/*
 * A switch and its cases take one i32 or u32 type, and each case is a constant
 * whose value no other case of the switch has.
 */
static int
statement_switch(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t selector;
	uint32_t selected;
	uint32_t type;
	int status;

	/* The value switched on, and then each value of the cases. */
	selector = checker->checked->module->nodes[node].a;
	status = statement_selector(checker, selector, &selected);
	if (status != 0)
		return status;
	status = statement_cases(checker, node, selected, &type);
	if (status != 0)
		return status;

	/* A value that is not known leaves the type and the values unjudged. */
	if (type == 0U)
		return 0;
	status = wgsl_expression_use(checker, selector, type);
	if (status != 0)
		return status;
	status = statement_distinct(checker, node, type);
	if (status != 0)
		return status;

	/* Succeeded: the switch may choose. */
	return 0;
}

/* The value switched on is an integer; *selected is its type, or 0 when it is not known. */
static int
statement_selector(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t *selected)
{
	uint32_t type;
	int status;

	/* The value is loaded. */
	status = wgsl_expression_value(checker, node, selected);
	if (status != 0)
		return status;
	type = *selected;
	if (type == 0U)
		return 0;

	/* Only the integers are switched on. */
	if (type != WGSL_TYPE_I32 && type != WGSL_TYPE_U32 && type != WGSL_TYPE_ABSTRACT_INT) {
		status = wgsl_check_refuse(checker, node, STATEMENT_NOT_SWITCH);
		return status;
	}

	/* Succeeded: the value may be switched on. */
	return 0;
}

/*
 * Loads each value of the cases, which must be a constant, and chooses the one
 * type of the switch: that of the value switched on when it is concrete, else
 * that of the first concrete case, else i32.  *type is 0 when a value is not
 * known.
 */
static int
statement_cases(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t selected,
	uint32_t *type)
{
	const struct wgsl_node *nodes;
	uint32_t body;
	uint32_t clause;
	uint32_t value;
	uint32_t held;
	uint32_t concrete;
	int known;
	int status;

	/* The type the value switched on already has. */
	known = 1;
	concrete = selected;
	if (selected == 0U)
		known = 0;
	if (selected == WGSL_TYPE_ABSTRACT_INT)
		concrete = 0;

	/* The values of the clauses, but for "default", which is none. */
	nodes = checker->checked->module->nodes;
	body = nodes[node].b;
	for (clause = nodes[body].a; clause != 0U; clause = nodes[clause].next) {
		for (value = nodes[clause].a; value != 0U; value = nodes[value].next) {
			if (nodes[value].kind == WGSL_NODE_DEFAULT)
				continue;
			status = wgsl_expression_value(checker, value, &held);
			if (status != 0)
				return status;
			if (held == 0U) {
				known = 0;
				continue;
			}
			status = wgsl_expression_need(checker, value, WGSL_STAGE_CONST, STATEMENT_NOT_CONSTANT);
			if (status != 0)
				return status;
			if (concrete == 0U && (held == WGSL_TYPE_I32 || held == WGSL_TYPE_U32))
				concrete = held;
		}
	}

	/* What no value says is i32. */
	if (concrete == 0U)
		concrete = WGSL_TYPE_I32;
	if (known == 0)
		concrete = 0;
	*type = concrete;

	/* Succeeded: the type is chosen. */
	return 0;
}

/*
 * Takes each value of the cases as the switch's type and refuses one that
 * appears again, at the earliest of the second appearances.
 */
static int
statement_distinct(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type)
{
	const struct statement_value *items;
	struct wb_vector values;
	uint32_t repeated;
	size_t index;
	int status;

	/* The values are gathered and put in order, equal ones by their places. */
	wb_vector_init(&values, sizeof(struct statement_value));
	status = statement_values(checker, node, type, &values);
	if (status != 0) {
		wb_vector_release(&values);
		return status;
	}
	items = values.items;
	if (values.count > 1U)
		qsort(values.items, values.count, sizeof(struct statement_value), statement_compare);

	/* The second of each run of equal values is one that appears again. */
	repeated = 0;
	for (index = 1; index < values.count; index++) {
		if (items[index].value != items[index - 1U].value)
			continue;
		if (index >= 2U && items[index - 2U].value == items[index].value)
			continue;
		if (repeated == 0U || items[index].node < repeated)
			repeated = items[index].node;
	}
	wb_vector_release(&values);
	if (repeated != 0U) {
		status = wgsl_check_refuse(checker, repeated, STATEMENT_IN_SWITCH);
		return status;
	}

	/* Succeeded: the values are different. */
	return 0;
}

/* Gathers the values of the cases, each taken as the switch's type. */
static int
statement_values(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type,
	struct wb_vector *values)
{
	const struct wgsl_node *nodes;
	struct statement_value item;
	union wgsl_slot slot;
	uint32_t body;
	uint32_t clause;
	uint32_t value;
	uint32_t number;
	int status;

	/* Every clause, in the order written. */
	nodes = checker->checked->module->nodes;
	body = nodes[node].b;
	for (clause = nodes[body].a; clause != 0U; clause = nodes[clause].next) {
		for (value = nodes[clause].a; value != 0U; value = nodes[value].next) {
			if (nodes[value].kind == WGSL_NODE_DEFAULT)
				continue;
			status = wgsl_expression_use(checker, value, type);
			if (status != 0)
				return status;

			/* A value that was not worked out has nothing to compare. */
			number = checker->checked->node_constants[value];
			if (number == 0U)
				continue;
			slot = wgsl_value_slot(&checker->checked->values, number, 0U);
			item.value = slot.integer;
			item.node = value;
			status = wb_vector_push(values, &item);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: the values are gathered. */
	return 0;
}

/* Orders two values of cases by value and then by place. */
static int
statement_compare(
	const void *first,
	const void *second)
{
	const struct statement_value *left;
	const struct statement_value *right;

	left = first;
	right = second;
	if (left->value != right->value)
		return left->value < right->value ? -1 : 1;
	if (left->node != right->node)
		return left->node < right->node ? -1 : 1;

	/* Succeeded: they are the same. */
	return 0;
}

/* A return gives the function's result, or nothing to a function with none. */
static int
statement_return(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t value;
	uint32_t type;
	int status;

	/* A return without a value is for a function without a result. */
	value = checker->checked->module->nodes[node].a;
	if (value == 0U) {
		if (checker->result != 0U) {
			status = wgsl_check_refuse(checker, node, STATEMENT_MUST_RETURN);
			return status;
		}
		return 0;
	}

	/* The value is loaded. */
	status = wgsl_expression_value(checker, value, &type);
	if (status != 0)
		return status;
	if (type == 0U)
		return 0;

	/* It is taken as the result's type. */
	if (checker->result == 0U) {
		status = wgsl_check_refuse(checker, value, STATEMENT_RETURNS_NOTHING);
		return status;
	}
	status = wgsl_expression_use(checker, value, checker->result);
	if (status != 0)
		return status;

	/* Succeeded: the value may be returned. */
	return 0;
}
