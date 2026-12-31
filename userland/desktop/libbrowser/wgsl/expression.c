/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The walk over the expressions of a WGSL module: the type, the stage and the
 * value of each node, the right sides of && and || that are not evaluated, the
 * load of a reference, the conversion a parent asks of a part, the choice of
 * one scalar kind for several parts, literals and names.
 *
 * The nodes are taken one at a time, each after its parts.  A node gets its
 * own type, and the type its parent takes it as is written when the parent is
 * reached.  The parts of values and of memory are in access.c, and the calls
 * in call.c.  An expression the checking does not work out yet (a call of a
 * built-in function, and what has one in it) gets the unknown stage and no
 * type, and makes no error.
 */

#include "wgsl/check-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals. */
#define EXPRESSION_NOT_VALUE	"this is not a value"
#define EXPRESSION_NOT_READ	"this cannot be read as a value"
#define EXPRESSION_NOT_TYPE	"the value does not have the type needed here"

/* What has been decided of the right side of a && or ||. */
#define EXPRESSION_EVALUATED	1U
#define EXPRESSION_QUIET	2U

/* The most arrays one inside another that an abstract value may have. */
#define EXPRESSION_DEPTH	16U

/* The kinds that are concrete scalars, a bit for each. */
#define EXPRESSION_CONCRETE	((1U << WGSL_TYPE_BOOL) | (1U << WGSL_TYPE_I32) | (1U << WGSL_TYPE_U32) | (1U << WGSL_TYPE_F32) | (1U << WGSL_TYPE_F16))

static void expression_guard(struct wgsl_checker *checker, uint32_t child, uint32_t guard);
static uint8_t expression_decide(struct wgsl_checker *checker, uint32_t guard);
static void expression_unknown(struct wgsl_checker *checker, uint32_t node);
static int expression_literal(struct wgsl_checker *checker, uint32_t node);
static void expression_name(struct wgsl_checker *checker, uint32_t node);

/*
 * Makes what the walk needs: for each node the innermost && or || whose right
 * side holds it, and room for what is decided of each of those.
 *
 * The caller frees checker->guards and checker->quiet.
 */
int
wgsl_expression_prepare(
	struct wgsl_checker *checker)
{
	const struct wgsl_module *module;
	const struct wgsl_node *nodes;
	const struct wgsl_node *node;
	uint32_t index;
	uint32_t child;
	uint32_t guard;

	/* One entry for each node of each table. */
	module = checker->checked->module;
	checker->guards = calloc(module->node_count, sizeof(*checker->guards));
	checker->quiet = calloc(module->node_count, sizeof(*checker->quiet));
	if (checker->guards == NULL || checker->quiet == NULL)
		return ENOMEM;

	/*
	 * A parent has a larger number than its parts, so one walk from the last
	 * node down has each node's answer before its parts need it.  The
	 * template arguments of a NAME are not part of the expression around it.
	 */
	nodes = module->nodes;
	for (index = module->node_count - 1U; index >= 1U; index--) {
		node = &nodes[index];
		guard = checker->guards[index];
		switch (node->kind) {
		case WGSL_NODE_BINARY:
			expression_guard(checker, node->a, guard);
			if (node->detail == WGSL_TOKEN_AND_AND || node->detail == WGSL_TOKEN_OR_OR)
				expression_guard(checker, node->b, index);
			else
				expression_guard(checker, node->b, guard);
			break;
		case WGSL_NODE_UNARY:
		case WGSL_NODE_ACCESS:
			expression_guard(checker, node->a, guard);
			break;
		case WGSL_NODE_INDEX:
			expression_guard(checker, node->a, guard);
			expression_guard(checker, node->b, guard);
			break;
		case WGSL_NODE_CALL:
			expression_guard(checker, node->a, guard);
			for (child = node->b; child != 0U; child = nodes[child].next)
				expression_guard(checker, child, guard);
			break;
		default:
			break;
		}
	}

	/* Succeeded: the walk may start. */
	return 0;
}

/*
 * Works out one expression node, whose parts have been worked out.
 */
int
wgsl_expression_node(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *expression;
	int status;

	/*
	 * Whether this node is evaluated is decided now, while the left side that
	 * decides it has its value and before anything can change it.
	 */
	(void)wgsl_expression_quiet(checker, node);

	/* Each kind of expression is worked out its own way. */
	expression = &checker->checked->module->nodes[node];
	status = 0;
	switch (expression->kind) {
	case WGSL_NODE_LITERAL:
		status = expression_literal(checker, node);
		break;
	case WGSL_NODE_NAME:
		expression_name(checker, node);
		break;
	case WGSL_NODE_UNARY:
		if (expression->detail == WGSL_TOKEN_STAR)
			status = wgsl_access_indirection(checker, node);
		else if (expression->detail == WGSL_TOKEN_AND)
			status = wgsl_access_address(checker, node);
		else
			status = wgsl_operator_unary(checker, node);
		break;
	case WGSL_NODE_BINARY:
		status = wgsl_operator_binary(checker, node);
		break;
	case WGSL_NODE_INDEX:
		status = wgsl_access_index(checker, node);
		break;
	case WGSL_NODE_ACCESS:
		status = wgsl_access_member(checker, node);
		break;
	case WGSL_NODE_CALL:
		status = wgsl_call_node(checker, node);
		break;
	default:
		expression_unknown(checker, node);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the node has what it is. */
	return 0;
}

/*
 * Whether a node is in the right side of a && or || that is not evaluated: a
 * false left side of &&, or a true one of ||, when it is a constant.
 */
int
wgsl_expression_quiet(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t guard;

	/* A node in no right side is evaluated. */
	guard = checker->guards[node];
	if (guard == 0U)
		return 0;

	/* The first node of a right side to ask decides it for all of them. */
	if (checker->quiet[guard] == 0U)
		checker->quiet[guard] = expression_decide(checker, guard);

	return checker->quiet[guard] == EXPRESSION_QUIET;
}

/*
 * Gives the type of a value that a parent takes: a reference's is loaded from.
 *
 * *type is 0 when the value is not known, and nothing else is then to be done
 * with the node.  What is no value and what cannot be read are refused.
 */
int
wgsl_expression_value(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t *type)
{
	const struct wgsl_type *found;
	const struct wgsl_type *store;
	uint32_t stage;
	uint32_t held;
	int readable;
	int status;

	/* A type, a function or an enumerant is no value. */
	*type = 0;
	stage = checker->checked->node_stages[node];
	if (stage == WGSL_STAGE_NONE) {
		status = wgsl_check_refuse(checker, node, EXPRESSION_NOT_VALUE);
		return status;
	}
	if (stage == WGSL_STAGE_UNKNOWN)
		return 0;

	/* A value that is not a reference is taken as it is. */
	held = checker->checked->node_types[node];
	found = wgsl_type_at(&checker->checked->types, held);
	if (found->kind != WGSL_TYPE_REFERENCE) {
		*type = held;
		return 0;
	}

	/* A load needs a type that can be copied (or a handle) and the right to read. */
	store = wgsl_type_at(&checker->checked->types, found->element);
	readable = 0;
	if ((store->flags & WGSL_TYPE_CONSTRUCTIBLE) != 0 || store->kind >= WGSL_TYPE_SAMPLER)
		readable = 1;
	if (found->detail != WGSL_ACCESS_READ && found->detail != WGSL_ACCESS_READ_WRITE)
		readable = 0;
	if (readable == 0) {
		status = wgsl_check_refuse(checker, node, EXPRESSION_NOT_READ);
		return status;
	}
	*type = found->element;

	/* Succeeded: the store's type. */
	return 0;
}

/*
 * Takes a node as a type, converting it automatically where that is allowed;
 * its value, if it has one, becomes the converted one.
 */
int
wgsl_expression_use(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_type *found;
	const char *why;
	uint32_t from;
	uint32_t number;
	uint32_t made;
	int converts;
	int status;

	/* What is not known is not checked. */
	if (checker->checked->node_stages[node] == WGSL_STAGE_UNKNOWN)
		return 0;

	/* A reference is taken as what it holds. */
	from = checker->checked->node_types[node];
	found = wgsl_type_at(&checker->checked->types, from);
	if (found->kind == WGSL_TYPE_REFERENCE)
		from = found->element;
	converts = wgsl_type_converts(&checker->checked->types, from, type);
	if (converts == 0) {
		status = wgsl_check_refuse(checker, node, EXPRESSION_NOT_TYPE);
		return status;
	}
	checker->checked->node_uses[node] = type;

	/* A value converts with its type; one that does not fit is refused here. */
	number = checker->checked->node_constants[node];
	if (number == 0U)
		return 0;
	made = 0;
	why = NULL;
	status = wgsl_value_convert(&checker->checked->values, &checker->checked->types, number, type, &made, &why);
	if (status == EINVAL)
		status = wgsl_check_refuse(checker, node, why);
	if (status != 0)
		return status;
	checker->checked->node_constants[node] = made;

	/* Succeeded: the node is taken as the type. */
	return 0;
}

/*
 * Gives the concrete type that an abstract type becomes: an abstract integer
 * becomes an i32 and an abstract float an f32, in a vector, matrix or array as
 * alone.  A concrete type is given as it is.
 */
int
wgsl_expression_concrete(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type,
	uint32_t *concrete)
{
	const struct wgsl_type *found;
	const char *why;
	uint32_t counts[EXPRESSION_DEPTH];
	uint32_t depth;
	uint32_t made;
	uint32_t columns;
	uint32_t rows;
	uint32_t component;
	enum wgsl_type_kind kind;
	int status;

	/* The arrays around the abstract part are counted on the way down to it. */
	*concrete = type;
	found = wgsl_type_at(&checker->checked->types, type);
	depth = 0;
	while (found->kind == WGSL_TYPE_ARRAY && depth < EXPRESSION_DEPTH) {
		counts[depth] = found->count;
		depth++;
		type = found->element;
		found = wgsl_type_at(&checker->checked->types, type);
	}

	/* The kind and the shape are read before a new type moves the table. */
	kind = (enum wgsl_type_kind)found->kind;
	component = found->element;
	columns = found->count;
	rows = found->detail;
	if (kind != WGSL_TYPE_VECTOR && kind != WGSL_TYPE_MATRIX)
		component = type;
	if (component != WGSL_TYPE_ABSTRACT_INT && component != WGSL_TYPE_ABSTRACT_FLOAT)
		return 0;
	if (component == WGSL_TYPE_ABSTRACT_INT)
		component = WGSL_TYPE_I32;
	else
		component = WGSL_TYPE_F32;

	/* The same shape of the concrete component. */
	made = component;
	why = NULL;
	status = 0;
	if (kind == WGSL_TYPE_VECTOR)
		status = wgsl_type_vector(&checker->checked->types, component, columns, &made, &why);
	else if (kind == WGSL_TYPE_MATRIX)
		status = wgsl_type_matrix(&checker->checked->types, component, columns, rows, &made, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* And the arrays of it again, from the innermost. */
	while (depth > 0U) {
		depth--;
		status = wgsl_type_array(&checker->checked->types, made, WGSL_COUNT_FIXED, counts[depth], &made, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}
	*concrete = made;

	/* Succeeded: the concrete type. */
	return 0;
}

/*
 * Writes what an expression node is; a node that is not evaluated gets no
 * value.
 */
void
wgsl_expression_give(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type,
	enum wgsl_stage stage,
	uint32_t value)
{
	int quiet;

	/* A value in a part that is not evaluated is never worked out. */
	quiet = wgsl_expression_quiet(checker, node);
	if (quiet != 0)
		value = 0;

	checker->checked->node_types[node] = type;
	checker->checked->node_stages[node] = (uint8_t)stage;
	checker->checked->node_constants[node] = value;
}

/*
 * Refuses, with text, a node whose value is known later than most.
 */
int
wgsl_expression_need(
	struct wgsl_checker *checker,
	uint32_t node,
	enum wgsl_stage most,
	const char *text)
{
	uint32_t stage;
	int status;

	/* What is not known is not checked. */
	stage = checker->checked->node_stages[node];
	if (stage == WGSL_STAGE_UNKNOWN)
		return 0;

	/* The stages are in the order in which the values become known. */
	if (stage > (uint32_t)most) {
		status = wgsl_check_refuse(checker, node, text);
		return status;
	}

	/* Succeeded: the value is known early enough. */
	return 0;
}

/* Starts the choice of one scalar kind among those that allowed has a bit for. */
void
wgsl_share_begin(
	struct wgsl_share *share,
	uint32_t allowed)
{
	share->allowed = allowed;
	share->kinds = 0;
}

/* Adds the scalar kind of one argument to the choice. */
void
wgsl_share_add(
	struct wgsl_share *share,
	uint32_t kind)
{
	share->kinds |= 1U << kind;
}

/*
 * Chooses the kind the arguments all convert to, or 0 when there is none.
 *
 * A concrete argument decides; abstract arguments alone give the first kind of
 * the order that is allowed, an abstract one only when every part is a
 * constant.
 */
uint32_t
wgsl_share_choose(
	const struct wgsl_share *share,
	int constant)
{
	static const uint8_t floats[] = { WGSL_TYPE_ABSTRACT_FLOAT, WGSL_TYPE_F32 };
	static const uint8_t integers[] = {
		WGSL_TYPE_ABSTRACT_INT, WGSL_TYPE_I32, WGSL_TYPE_U32, WGSL_TYPE_ABSTRACT_FLOAT, WGSL_TYPE_F32
	};
	const uint8_t *order;
	uint32_t concrete;
	uint32_t kind;
	uint32_t count;
	uint32_t index;

	/* One concrete kind among the arguments is the kind of all of them. */
	concrete = share->kinds & EXPRESSION_CONCRETE;
	if (concrete != 0U) {
		if ((concrete & (concrete - 1U)) != 0U)
			return 0;
		for (kind = WGSL_TYPE_BOOL; (concrete >> kind) != 1U; kind++)
			;
		if (kind == WGSL_TYPE_BOOL && (share->kinds & (1U << WGSL_TYPE_ABSTRACT_INT)) != 0U)
			return 0;
		if (kind != WGSL_TYPE_F32 && kind != WGSL_TYPE_F16 && (share->kinds & (1U << WGSL_TYPE_ABSTRACT_FLOAT)) != 0U)
			return 0;
		if ((share->allowed & (1U << kind)) == 0U)
			return 0;
		return kind;
	}

	/* All the arguments are abstract. */
	order = integers;
	count = (uint32_t)(sizeof(integers) / sizeof(integers[0]));
	if ((share->kinds & (1U << WGSL_TYPE_ABSTRACT_FLOAT)) != 0U) {
		order = floats;
		count = (uint32_t)(sizeof(floats) / sizeof(floats[0]));
	}
	for (index = 0; index < count; index++) {
		kind = order[index];
		if ((share->allowed & (1U << kind)) == 0U)
			continue;
		if (constant == 0 && (kind == WGSL_TYPE_ABSTRACT_INT || kind == WGSL_TYPE_ABSTRACT_FLOAT))
			continue;
		return kind;
	}
	return 0;
}

/* Gives a part of a node the right side that the node is in, if it has that part. */
static void
expression_guard(
	struct wgsl_checker *checker,
	uint32_t child,
	uint32_t guard)
{
	if (child != 0U)
		checker->guards[child] = guard;
}

/*
 * Whether the right side of a && or || node is evaluated, from its left side's
 * value and else from the right side the node itself is in.
 */
static uint8_t
expression_decide(
	struct wgsl_checker *checker,
	uint32_t guard)
{
	const struct wgsl_node *node;
	union wgsl_slot slot;
	uint32_t left;
	uint32_t number;
	uint32_t outer;
	int decides;

	/* A constant left side that settles the answer leaves the right one unevaluated. */
	node = &checker->checked->module->nodes[guard];
	left = node->a;
	number = checker->checked->node_constants[left];
	if (checker->checked->node_stages[left] == WGSL_STAGE_CONST &&
	    checker->checked->node_types[left] == WGSL_TYPE_BOOL && number != 0U) {
		slot = wgsl_value_slot(&checker->checked->values, number, 0U);
		decides = 0;
		if (node->detail == WGSL_TOKEN_AND_AND && slot.integer == 0)
			decides = 1;
		if (node->detail == WGSL_TOKEN_OR_OR && slot.integer != 0)
			decides = 1;
		if (decides != 0)
			return EXPRESSION_QUIET;
	}

	/*
	 * Otherwise it is as the node is.  The outer side has been decided: the
	 * first node of this node's left side asked about it.
	 */
	outer = checker->guards[guard];
	if (outer != 0U && checker->quiet[outer] == EXPRESSION_QUIET)
		return EXPRESSION_QUIET;
	return EXPRESSION_EVALUATED;
}

/* Marks a node the checking does not work out yet. */
static void
expression_unknown(
	struct wgsl_checker *checker,
	uint32_t node)
{
	wgsl_expression_give(checker, node, 0U, WGSL_STAGE_UNKNOWN, 0U);
}

/* A literal is a constant of the type its suffix names, abstract without one. */
static int
expression_literal(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_module *module;
	const struct wgsl_token *token;
	union wgsl_slot slot;
	const char *why;
	uint32_t type;
	uint32_t number;
	int status;

	/* The token's kind and suffix name the type; the value was read with them. */
	module = checker->checked->module;
	token = &module->tokens[module->nodes[node].token];
	memset(&slot, 0, sizeof(slot));
	switch (token->kind) {
	case WGSL_TOKEN_TRUE:
	case WGSL_TOKEN_FALSE:
		type = WGSL_TYPE_BOOL;
		if (token->kind == WGSL_TOKEN_TRUE)
			slot.integer = 1;
		break;
	case WGSL_TOKEN_INTEGER:
		type = WGSL_TYPE_ABSTRACT_INT;
		if (token->suffix == WGSL_SUFFIX_I)
			type = WGSL_TYPE_I32;
		if (token->suffix == WGSL_SUFFIX_U)
			type = WGSL_TYPE_U32;
		slot.integer = token->value.integer;
		break;
	default:
		/* A float was rounded to its suffix's type when it was read. */
		type = WGSL_TYPE_ABSTRACT_FLOAT;
		if (token->suffix == WGSL_SUFFIX_F)
			type = WGSL_TYPE_F32;
		if (token->suffix == WGSL_SUFFIX_H)
			type = WGSL_TYPE_F16;
		slot.number = token->value.number;
		break;
	}

	number = 0;
	why = NULL;
	status = wgsl_value_make(&checker->checked->values, &checker->checked->types, type, &slot, &number, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);
	wgsl_expression_give(checker, node, type, WGSL_STAGE_CONST, number);

	/* Succeeded: the literal has its value. */
	return 0;
}

/*
 * A NAME is a value when it denotes a constant, an override, a let, a
 * parameter or a variable; a type name and the rest are left as they are.
 */
static void
expression_name(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_checked *checked;
	enum wgsl_stage stage;
	uint32_t target;
	uint32_t type;
	uint32_t number;

	/* A predeclared name denotes a type, a space, a format or a function. */
	checked = checker->checked;
	target = checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		return;

	type = checked->node_types[target];
	number = 0;
	switch (checked->module->nodes[target].kind) {
	case WGSL_NODE_CONST:
		/* A const whose value is not known has no type to give either. */
		number = checked->node_constants[target];
		stage = WGSL_STAGE_CONST;
		if (number == 0U)
			stage = WGSL_STAGE_UNKNOWN;
		break;
	case WGSL_NODE_OVERRIDE:
		stage = WGSL_STAGE_OVERRIDE;
		break;
	case WGSL_NODE_LET:
	case WGSL_NODE_PARAMETER:
	case WGSL_NODE_VAR:
		stage = WGSL_STAGE_RUNTIME;
		break;
	default:
		return;
	}

	/* A declaration without a type yet makes a value that is not known. */
	if (type == 0U || stage == WGSL_STAGE_UNKNOWN) {
		expression_unknown(checker, node);
		return;
	}
	wgsl_expression_give(checker, node, type, stage, number);
}
