/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The values an entry point's overrides make, worked out before the
 * translation: the value the page gives an override, else the value of its
 * expression, and then every override expression the shader takes, the counts
 * of its workgroup arrays and the arguments of workgroup_size.  What the
 * values make wrong is refused here, with the same texts as in constant
 * expressions.
 *
 * The values are kept in a table of their own, so the module's are not
 * changed and one module may be translated with different values at once.  An
 * override's value or error is kept when it is worked out, and the error is
 * reported only if the shader takes that value.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/builtin.h"
#include "wgsl/check-internal.h"
#include "wgsl/evaluate.h"
#include "wgsl/names.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals; those of the operations are the same as in constant expressions. */
#define OVERRIDE_NOT_FIT	"the value given for an override does not fit its type"
#define OVERRIDE_NO_VALUE	"an override has no value"
#define OVERRIDE_NO_ELEMENT	"the element count of an array must be positive"
#define OVERRIDE_HUGE		"the array is too large"
#define OVERRIDE_NOT_POSITIVE	"the value must be positive"
#define OVERRIDE_OUTSIDE	"the index is out of range"

/* The letters of a vector's components, two sets of four. */
#define OVERRIDE_LETTERS	"xyzwrgba"
#define OVERRIDE_SET		4U

/* Where a value's scalars are collected: most are few, and a long one is allocated. */
#define OVERRIDE_SLOTS		WGSL_MAX_LANES

/* The most arguments of a built-in function. */
#define OVERRIDE_ARGUMENTS	WGSL_BUILTIN_MOST

/* The state of one evaluation. */
struct override_state {
	const struct wgsl_emit_request *request;
	const struct wgsl_checked *checked;
	const struct wgsl_module *module;
	struct wgsl_overridden *overridden;
	uint32_t *copies;		/* by value number of the module: its copy, or 0 */
	uint8_t *reached;		/* by place in names.order: the entry point takes it */
	uint8_t *skipped;		/* by node: not evaluated, or below a value worked out */
	const char **failures;		/* by place in names.order: why an override has no value */
	const char *why;
};

/* What a scalar, a vector or a matrix type is made of; kind 0 for the others. */
struct override_shape {
	uint32_t kind;
	uint32_t columns;
	uint32_t rows;
	uint32_t vector;
	uint32_t matrix;
};

static int override_run(struct override_state *state);
static void override_reach(struct override_state *state);
static int override_any(const struct override_state *state);
static int override_settings(struct override_state *state);
static int override_setting(struct override_state *state, uint32_t node, double given);
static int override_declarations(struct override_state *state);
static int override_counts(struct override_state *state);
static int override_length(struct override_state *state, uint32_t type, uint32_t *count);
static int override_walk(struct override_state *state);
static int override_node(struct override_state *state, uint32_t node);
static void override_skip(struct override_state *state, uint32_t node);
static void override_mark(struct override_state *state, uint32_t first);
static int override_short(struct override_state *state, uint32_t node);
static int override_partial(struct override_state *state, uint32_t node);
static int override_operand(struct override_state *state, uint32_t operator, uint32_t right);
static int override_bounds(struct override_state *state, uint32_t node);
static int override_arguments(struct override_state *state, uint32_t node);
static int override_value(struct override_state *state, uint32_t node, uint32_t *number);
static int override_compute(struct override_state *state, uint32_t node, uint32_t *number);
static int override_copy(struct override_state *state, uint32_t from, uint32_t *number);
static int override_name(struct override_state *state, uint32_t node, uint32_t *number);
static int override_unary(struct override_state *state, uint32_t node, uint32_t *number);
static int override_binary(struct override_state *state, uint32_t node, uint32_t *number);
static int override_index(struct override_state *state, uint32_t node, uint32_t *number);
static int override_access(struct override_state *state, uint32_t node, uint32_t *number);
static uint32_t override_member(const struct override_state *state, uint32_t node, uint32_t type);
static int override_call(struct override_state *state, uint32_t node, uint32_t *number);
static int override_construct(struct override_state *state, uint32_t node, uint32_t *number);
static int override_join(struct override_state *state, uint32_t first, uint32_t type, uint32_t repeat, uint32_t *number);
static int override_part(struct override_state *state, uint32_t base, uint32_t index, uint32_t *number);
static int override_builtin(struct override_state *state, uint32_t node, uint32_t name, uint32_t *number);
static int override_bitcast(struct override_state *state, uint32_t node, uint32_t *number);
static void override_shape(const struct override_state *state, uint32_t type, struct override_shape *shape);
static uint32_t override_type_of(const struct override_state *state, uint32_t number);
static void override_read(const struct override_state *state, uint32_t number, uint32_t count, union wgsl_slot *slots);
static int override_width(struct override_state *state, uint32_t type, uint32_t *width);
static union wgsl_slot *override_room(union wgsl_slot *stack, uint32_t width);
static int override_make(struct override_state *state, uint32_t type, const union wgsl_slot *slots, uint32_t *number);
static int override_refuse(struct override_state *state, const char *why);
static int override_refuse_status(struct override_state *state, int status, const char *why);
static int override_unavailable(struct override_state *state);

/*
 * Works out the values the overrides of a request's entry point make.
 *
 * Gives 0; EINVAL for the page's mistake or ENOTSUP, each with a static text
 * in *why; or ENOMEM.  The caller releases overridden with
 * wgsl_overridden_release, whatever the status.
 */
int
wgsl_override_evaluate(
	const struct wgsl_emit_request *request,
	struct wgsl_overridden *overridden,
	const char **why)
{
	struct override_state state;
	size_t nodes;
	size_t order;
	size_t values;
	int status;

	/* The table and the values by node are the caller's from the start. */
	memset(overridden, 0, sizeof(*overridden));
	wgsl_values_init(&overridden->values);
	memset(&state, 0, sizeof(state));
	state.request = request;
	state.checked = request->validated->checked;
	state.module = state.checked->module;
	state.overridden = overridden;

	/* One entry for each node, each declaration and each value of the module; one more, so that none is empty. */
	nodes = (size_t)state.module->node_count + 1U;
	order = (size_t)state.checked->names.order_count + 1U;
	values = state.checked->values.values.count + 1U;
	overridden->numbers = calloc(nodes, sizeof(*overridden->numbers));
	state.copies = calloc(values, sizeof(*state.copies));
	state.reached = calloc(order, sizeof(*state.reached));
	state.failures = calloc(order, sizeof(*state.failures));
	state.skipped = calloc(nodes, sizeof(*state.skipped));
	status = ENOMEM;
	if (overridden->numbers != NULL && state.copies != NULL && state.reached != NULL && state.failures != NULL && state.skipped != NULL)
		status = override_run(&state);
	free(state.copies);
	free(state.reached);
	free(state.failures);
	free(state.skipped);
	if (status != 0) {
		if (status != ENOMEM)
			*why = state.why;
		return status;
	}

	/* Succeeded: every value the shader takes of its overrides is known. */
	return 0;
}

/*
 * Frees what wgsl_override_evaluate gave.
 */
void
wgsl_overridden_release(
	struct wgsl_overridden *overridden)
{
	/* The table's arrays and the values by node. */
	wgsl_values_release(&overridden->values);
	free(overridden->numbers);
	overridden->numbers = NULL;
}

/* The steps of an evaluation, in the order the errors are reported in. */
static int
override_run(
	struct override_state *state)
{
	int status;
	int any;

	/* A shader that takes no override has no value to work out. */
	override_reach(state);
	any = override_any(state);
	if (any == 0)
		return 0;

	/* The page's values first, then each override's own. */
	status = override_settings(state);
	if (status != 0)
		return status;
	status = override_declarations(state);
	if (status != 0)
		return status;

	/* The counts of the workgroup arrays and of the workgroup, then the expressions of the code. */
	status = override_counts(state);
	if (status != 0)
		return status;
	status = override_walk(state);
	if (status != 0)
		return status;

	/* Succeeded: the values are worked out. */
	return 0;
}

/* Marks the declarations the entry point takes, by their places in names.order. */
static void
override_reach(
	struct override_state *state)
{
	const struct wgsl_validated *validated;
	const struct wgsl_run *run;
	const uint32_t *named;
	uint32_t function;
	uint32_t place;
	uint32_t index;
	uint32_t which;

	/* A declaration comes after all it depends on, so one walk down from the last has each one's users first. */
	validated = state->request->validated;
	function = state->request->entry->function;
	state->reached[validated->positions[function] - 1U] = 1U;
	for (index = state->checked->names.order_count; index > 0U; index--) {
		place = index - 1U;
		if (state->reached[place] == 0U)
			continue;
		run = &validated->use_runs[place];
		if (run->count == 0U)
			continue;
		named = wb_vector_at(&validated->uses, run->first);
		for (which = 0U; which < run->count; which++)
			state->reached[validated->positions[named[which]] - 1U] = 1U;
	}
}

/* Whether the entry point takes any override. */
static int
override_any(
	const struct override_state *state)
{
	const struct wgsl_declared *order;
	uint32_t place;

	/* One is enough. */
	order = state->checked->names.order;
	for (place = 0U; place < state->checked->names.order_count; place++) {
		if (state->reached[place] != 0U && state->module->nodes[order[place].node].kind == WGSL_NODE_OVERRIDE)
			return 1;
	}

	/* None is taken. */
	return 0;
}

/* The value the page gives each override the shader takes, converted to its type. */
static int
override_settings(
	struct override_state *state)
{
	const struct wgsl_setting *setting;
	const uint32_t *positions;
	uint32_t index;
	uint32_t node;
	int status;

	/* A value for what the shader does not take is not looked at. */
	positions = state->request->validated->positions;
	for (index = 0U; index < state->request->setting_count; index++) {
		setting = &state->request->settings[index];
		node = setting->override;
		if (node == 0U || node >= state->module->node_count || state->module->nodes[node].kind != WGSL_NODE_OVERRIDE)
			continue;
		if (state->reached[positions[node] - 1U] == 0U || state->overridden->numbers[node] != 0U)
			continue;
		status = override_setting(state, node, setting->value);
		if (status != 0)
			return status;
	}

	/* Succeeded: each has its value. */
	return 0;
}

/* One override's value from the page: WebGPU converts the number as WebIDL does to the type. */
static int
override_setting(
	struct override_state *state,
	uint32_t node,
	double given)
{
	const struct wgsl_type *found;
	union wgsl_slot slot;
	const char *why;
	double whole;
	double low;
	double high;
	int finite;
	int not_a_number;
	int status;

	/* A bool is false for 0 and NaN; an integer takes the truncated number in range; a float the rounded finite one. */
	found = wgsl_type_at(&state->checked->types, state->checked->node_types[node]);
	memset(&slot, 0, sizeof(slot));
	why = NULL;
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
		not_a_number = isnan(given);
		if (given != 0.0 && not_a_number == 0)
			slot.integer = 1;
		break;
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
		finite = isfinite(given);
		if (finite == 0) {
			status = override_refuse(state, OVERRIDE_NOT_FIT);
			return status;
		}
		whole = trunc(given);
		low = 0.0;
		high = 4294967295.0;
		if (found->kind == WGSL_TYPE_I32) {
			low = -2147483648.0;
			high = 2147483647.0;
		}
		if (whole < low || whole > high) {
			status = override_refuse(state, OVERRIDE_NOT_FIT);
			return status;
		}
		slot.integer = (int64_t)whole;
		break;
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
		status = wgsl_scalar_round(found->kind, given, &slot, &why);
		if (status != 0) {
			status = override_refuse(state, OVERRIDE_NOT_FIT);
			return status;
		}
		break;
	default:
		status = override_unavailable(state);
		return status;
	}
	status = override_make(state, state->checked->node_types[node], &slot, &state->overridden->numbers[node]);
	if (status != 0)
		return status;

	/* Succeeded: the override has the page's value. */
	return 0;
}

/*
 * The value of each override the page gave none, from its expression, the
 * ones it depends on coming first.  A refusal is kept for who takes the value.
 */
static int
override_declarations(
	struct override_state *state)
{
	const struct wgsl_declared *order;
	uint32_t place;
	uint32_t node;
	uint32_t initializer;
	uint32_t number;
	int status;

	/* In the order of dependency. */
	order = state->checked->names.order;
	for (place = 0U; place < state->checked->names.order_count; place++) {
		node = order[place].node;
		if (state->reached[place] == 0U || state->module->nodes[node].kind != WGSL_NODE_OVERRIDE)
			continue;
		if (state->overridden->numbers[node] != 0U)
			continue;
		initializer = state->module->nodes[node].c;
		if (initializer == 0U) {
			state->failures[place] = OVERRIDE_NO_VALUE;
			continue;
		}
		number = 0U;
		status = override_value(state, initializer, &number);
		if (status == EINVAL) {
			state->failures[place] = state->why;
			state->why = NULL;
			continue;
		}
		if (status != 0)
			return status;
		state->overridden->numbers[node] = number;
	}

	/* Succeeded: each has its value or the reason it has none. */
	return 0;
}

/* The counts of the workgroup arrays that overrides size, and the workgroup's own. */
static int
override_counts(
	struct override_state *state)
{
	const struct wgsl_declared *order;
	const struct wgsl_type *found;
	union wgsl_slot slot;
	uint32_t place;
	uint32_t node;
	uint32_t type;
	uint32_t count;
	uint32_t number;
	uint32_t index;
	int status;

	/* Only a workgroup variable's store type may be sized by an override. */
	order = state->checked->names.order;
	for (place = 0U; place < state->checked->names.order_count; place++) {
		node = order[place].node;
		if (state->reached[place] == 0U || state->module->nodes[node].kind != WGSL_NODE_VAR)
			continue;
		found = wgsl_type_at(&state->checked->types, state->checked->node_types[node]);
		type = found->element;
		found = wgsl_type_at(&state->checked->types, type);
		if (found->kind != WGSL_TYPE_ARRAY || found->detail != WGSL_COUNT_OVERRIDE)
			continue;
		status = override_length(state, type, &count);
		if (status != 0)
			return status;
	}

	/* Each argument of workgroup_size is at least 1. */
	for (index = 0U; index < 3U; index++) {
		node = state->request->entry->size[index];
		if (node == 0U || state->checked->node_stages[node] != WGSL_STAGE_OVERRIDE)
			continue;
		status = override_value(state, node, &number);
		if (status != 0)
			return status;
		slot = wgsl_value_slot(&state->overridden->values, number, 0U);
		if (slot.integer < 1) {
			status = override_refuse(state, OVERRIDE_NOT_POSITIVE);
			return status;
		}
	}

	/* Succeeded: the counts fit. */
	return 0;
}

/* The count of an array type an override sizes: at least 1, and the array no more than 4 GiB. */
static int
override_length(
	struct override_state *state,
	uint32_t type,
	uint32_t *count)
{
	const struct wgsl_type *found;
	union wgsl_slot slot;
	uint32_t counted;
	uint32_t place;
	uint32_t number;
	int status;

	/* A bare override's name counts by its declaration, any other expression by its node. */
	found = wgsl_type_at(&state->checked->types, type);
	counted = found->count;
	if (state->module->nodes[counted].kind == WGSL_NODE_OVERRIDE) {
		number = state->overridden->numbers[counted];
		if (number == 0U) {
			place = state->request->validated->positions[counted] - 1U;
			status = override_refuse(state, state->failures[place]);
			return status;
		}
	} else {
		status = override_value(state, counted, &number);
		if (status != 0)
			return status;
	}

	/* The count is a positive one whose array fits. */
	slot = wgsl_value_slot(&state->overridden->values, number, 0U);
	if (slot.integer < 1) {
		status = override_refuse(state, OVERRIDE_NO_ELEMENT);
		return status;
	}
	if (found->stride != 0U && (uint64_t)slot.integer > WGSL_MAX_TYPE_BYTES / found->stride) {
		status = override_refuse(state, OVERRIDE_HUGE);
		return status;
	}
	*count = (uint32_t)slot.integer;

	/* Succeeded: the count. */
	return 0;
}

/*
 * The override expressions of the code the entry point takes, and what an
 * override value alone makes wrong in an expression the shader runs.  The
 * nodes of a declaration are walked from the last, so a node comes before its
 * parts.
 */
static int
override_walk(
	struct override_state *state)
{
	const struct wgsl_declared *declared;
	uint32_t place;
	uint32_t node;
	uint32_t kind;
	int status;

	/* Functions, variables and aliases hold code; a constant's value is known and an override's is made. */
	for (place = 0U; place < state->checked->names.order_count; place++) {
		if (state->reached[place] == 0U)
			continue;
		declared = &state->checked->names.order[place];
		kind = state->module->nodes[declared->node].kind;
		if (kind != WGSL_NODE_FUNCTION && kind != WGSL_NODE_VAR && kind != WGSL_NODE_ALIAS)
			continue;
		for (node = declared->node + 1U; node > declared->start;) {
			node--;
			if (state->skipped[node] != 0U) {
				override_skip(state, node);
				continue;
			}
			status = override_node(state, node);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: every override expression has its value. */
	return 0;
}

/* One node of the walk. */
static int
override_node(
	struct override_state *state,
	uint32_t node)
{
	const struct wgsl_node *expression;
	uint32_t stage;
	uint32_t number;
	int status;

	/* A constant has its value in the module; an override expression is worked out, with all below it. */
	expression = &state->module->nodes[node];
	stage = state->checked->node_stages[node];
	if (stage == WGSL_STAGE_CONST) {
		override_skip(state, node);
		return 0;
	}
	if (stage == WGSL_STAGE_OVERRIDE) {
		status = override_value(state, node, &number);
		if (status != 0)
			return status;
		override_skip(state, node);
		return 0;
	}

	/* A && or || may not evaluate its right side; other nodes may have an override operand to check. */
	if (expression->kind == WGSL_NODE_BINARY && (expression->detail == WGSL_TOKEN_AND_AND || expression->detail == WGSL_TOKEN_OR_OR)) {
		status = override_short(state, node);
		if (status != 0)
			return status;
		return 0;
	}
	status = override_partial(state, node);
	if (status != 0)
		return status;

	/* Succeeded: the node is checked. */
	return 0;
}

/* Marks what is directly below a node as not to be walked. */
static void
override_skip(
	struct override_state *state,
	uint32_t node)
{
	const struct wgsl_node *found;

	/* Each of the four places below, which may hold a list. */
	found = &state->module->nodes[node];
	override_mark(state, found->a);
	override_mark(state, found->b);
	override_mark(state, found->c);
	override_mark(state, found->d);
}

/* Marks the nodes of a list, or one node. */
static void
override_mark(
	struct override_state *state,
	uint32_t first)
{
	uint32_t node;

	/* The nodes of a list follow one another. */
	for (node = first; node != 0U; node = state->module->nodes[node].next)
		state->skipped[node] = 1U;
}

/* A && or || the shader runs: a known left side that settles it keeps the right side from being evaluated. */
static int
override_short(
	struct override_state *state,
	uint32_t node)
{
	const struct wgsl_node *expression;
	union wgsl_slot slot;
	uint32_t stage;
	uint32_t number;
	int settles;
	int status;

	/* Only a constant or an override left side is known. */
	expression = &state->module->nodes[node];
	stage = state->checked->node_stages[expression->a];
	if (stage != WGSL_STAGE_CONST && stage != WGSL_STAGE_OVERRIDE)
		return 0;
	status = override_value(state, expression->a, &number);
	if (status != 0)
		return status;
	slot = wgsl_value_slot(&state->overridden->values, number, 0U);
	settles = 0;
	if ((slot.integer != 0) == (expression->detail == WGSL_TOKEN_OR_OR))
		settles = 1;
	if (settles != 0)
		state->skipped[expression->b] = 1U;

	/* Succeeded: the right side is walked or not. */
	return 0;
}

/* What a value an override makes can already make wrong in an expression the shader runs. */
static int
override_partial(
	struct override_state *state,
	uint32_t node)
{
	const struct wgsl_node *expression;
	uint32_t operator;
	int status;

	/* A divisor or a shift of an operator, an index, or the arguments of a built-in function. */
	expression = &state->module->nodes[node];
	status = 0;
	switch (expression->kind) {
	case WGSL_NODE_BINARY:
		status = override_operand(state, expression->detail, expression->b);
		break;
	case WGSL_NODE_ASSIGN:
		operator = 0U;
		if (expression->detail == WGSL_TOKEN_SLASH_ASSIGN)
			operator = WGSL_TOKEN_SLASH;
		if (expression->detail == WGSL_TOKEN_PERCENT_ASSIGN)
			operator = WGSL_TOKEN_PERCENT;
		if (expression->detail == WGSL_TOKEN_SHIFT_LEFT_ASSIGN)
			operator = WGSL_TOKEN_SHIFT_LEFT;
		if (expression->detail == WGSL_TOKEN_SHIFT_RIGHT_ASSIGN)
			operator = WGSL_TOKEN_SHIFT_RIGHT;
		if (operator != 0U)
			status = override_operand(state, operator, expression->b);
		break;
	case WGSL_NODE_INDEX:
		status = override_bounds(state, node);
		break;
	case WGSL_NODE_CALL:
		status = override_arguments(state, node);
		break;
	default:
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: nothing is wrong. */
	return 0;
}

/* The right side of an operator whose left side the shader computes: no integer divisor of 0, no shift of 32 or more. */
static int
override_operand(
	struct override_state *state,
	uint32_t operator,
	uint32_t right)
{
	const char *why;
	uint32_t number;
	int judged;
	int status;

	/* Only an override's value is new; a constant one the check has judged. */
	judged = 0;
	if (operator == WGSL_TOKEN_SHIFT_LEFT || operator == WGSL_TOKEN_SHIFT_RIGHT)
		judged = 1;
	if (operator == WGSL_TOKEN_SLASH || operator == WGSL_TOKEN_PERCENT)
		judged = 1;
	if (judged == 0 || state->checked->node_stages[right] != WGSL_STAGE_OVERRIDE)
		return 0;
	status = override_value(state, right, &number);
	if (status != 0)
		return status;
	why = NULL;
	status = wgsl_operator_right_value(&state->overridden->values, &state->checked->types, operator, number, &why);
	if (status != 0) {
		status = override_refuse_status(state, status, why);
		return status;
	}

	/* Succeeded: the operand is allowed. */
	return 0;
}

/*
 * An index an override gives must be within what it indexes, and so must a
 * constant one into an array whose count an override gives.
 */
static int
override_bounds(
	struct override_state *state,
	uint32_t node)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	union wgsl_slot slot;
	uint32_t type;
	uint32_t stage;
	uint32_t count;
	uint32_t number;
	int bounded;
	int sized;
	int status;

	/* What is indexed, through a reference or a pointer. */
	expression = &state->module->nodes[node];
	type = state->checked->node_types[expression->a];
	found = wgsl_type_at(&state->checked->types, type);
	if (found->kind == WGSL_TYPE_REFERENCE || found->kind == WGSL_TYPE_POINTER) {
		type = found->element;
		found = wgsl_type_at(&state->checked->types, type);
	}

	/* Its count, when it has one before the shader runs. */
	if (found->kind != WGSL_TYPE_VECTOR && found->kind != WGSL_TYPE_MATRIX && found->kind != WGSL_TYPE_ARRAY)
		return 0;
	bounded = 1;
	sized = 0;
	count = found->count;
	if (found->kind == WGSL_TYPE_ARRAY && found->detail == WGSL_COUNT_RUNTIME)
		bounded = 0;
	if (found->kind == WGSL_TYPE_ARRAY && found->detail == WGSL_COUNT_OVERRIDE)
		sized = 1;

	/* An override index, or a constant one into an override's count; the check judged the rest. */
	stage = state->checked->node_stages[expression->b];
	if (stage != WGSL_STAGE_OVERRIDE && !(stage == WGSL_STAGE_CONST && sized != 0))
		return 0;
	if (sized != 0) {
		status = override_length(state, type, &count);
		if (status != 0)
			return status;
	}
	status = override_value(state, expression->b, &number);
	if (status != 0)
		return status;
	slot = wgsl_value_slot(&state->overridden->values, number, 0U);
	if (slot.integer < 0 || (bounded != 0 && slot.integer >= (int64_t)count)) {
		status = override_refuse(state, OVERRIDE_OUTSIDE);
		return status;
	}

	/* Succeeded: the index is in range. */
	return 0;
}

/* The arguments of a built-in function the shader runs: the ones overrides give can already be wrong. */
static int
override_arguments(
	struct override_state *state,
	uint32_t node)
{
	const struct wgsl_node *expression;
	const struct wgsl_builtin *row;
	const struct wgsl_type *found;
	struct override_shape shape;
	struct wgsl_operand operands[OVERRIDE_ARGUMENTS];
	union wgsl_slot slots[OVERRIDE_ARGUMENTS][OVERRIDE_SLOTS];
	const char *why;
	uint32_t target;
	uint32_t argument;
	uint32_t type;
	uint32_t stage;
	uint32_t number;
	uint32_t count;
	int overridden;
	int status;

	/* Only a function of constants has values to judge. */
	expression = &state->module->nodes[node];
	target = state->checked->names.targets[expression->a];
	if ((target & WGSL_TARGET_PREDECLARED) == 0U)
		return 0;
	target &= ~WGSL_TARGET_PREDECLARED;
	row = wgsl_builtin_find(target);
	if (row == NULL || (row->flags & WGSL_BUILTIN_CONST) == 0U)
		return 0;

	/* And only when an override gives some argument. */
	overridden = 0;
	for (argument = expression->b; argument != 0U; argument = state->module->nodes[argument].next) {
		if (state->checked->node_stages[argument] == WGSL_STAGE_OVERRIDE)
			overridden = 1;
	}
	if (overridden == 0)
		return 0;

	/* Each argument as its function takes it, with its scalars when they are known. */
	count = 0U;
	for (argument = expression->b; argument != 0U && count < OVERRIDE_ARGUMENTS; argument = state->module->nodes[argument].next) {
		type = state->checked->node_uses[argument];
		if (type == 0U)
			type = state->checked->node_types[argument];
		found = wgsl_type_at(&state->checked->types, type);
		if (found->kind == WGSL_TYPE_REFERENCE)
			type = found->element;
		override_shape(state, type, &shape);
		operands[count].kind = shape.kind;
		operands[count].columns = shape.columns;
		operands[count].rows = shape.rows;
		operands[count].slots = NULL;
		stage = state->checked->node_stages[argument];
		if (stage == WGSL_STAGE_CONST || stage == WGSL_STAGE_OVERRIDE) {
			status = override_value(state, argument, &number);
			if (status != 0)
				return status;
			override_read(state, number, shape.columns * shape.rows, slots[count]);
			operands[count].slots = slots[count];
		}
		count++;
	}
	why = NULL;
	status = wgsl_evaluate_check(target, operands, count, &why);
	if (status != 0) {
		status = override_refuse(state, why);
		return status;
	}

	/* Succeeded: nothing is wrong. */
	return 0;
}

/*
 * The value of a constant or override expression, converted as its parent
 * takes it.  The same node is worked out once.
 */
static int
override_value(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	const char *why;
	uint32_t constant;
	uint32_t computed;
	uint32_t uses;
	int status;

	/* Worked out before, or a constant the module has the value of. */
	if (state->overridden->numbers[node] != 0U) {
		*number = state->overridden->numbers[node];
		return 0;
	}
	constant = state->checked->node_constants[node];
	if (constant != 0U) {
		status = override_copy(state, constant, number);
		if (status != 0)
			return status;
		state->overridden->numbers[node] = *number;
		return 0;
	}

	/* The expression, then the conversion its parent asks. */
	computed = 0U;
	status = override_compute(state, node, &computed);
	if (status != 0)
		return status;
	uses = state->checked->node_uses[node];
	*number = computed;
	if (uses != 0U) {
		why = NULL;
		status = wgsl_value_convert(&state->overridden->values, &state->checked->types, computed, uses, number, &why);
		if (status == EINVAL)
			status = override_refuse(state, why);
		if (status != 0)
			return status;
	}
	state->overridden->numbers[node] = *number;

	/* Succeeded: the value. */
	return 0;
}

/* Each kind of override expression, worked out from the values of its parts. */
static int
override_compute(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	const struct wgsl_node *expression;
	int status;

	/* A literal and a constant's name have their value in the module already. */
	expression = &state->module->nodes[node];
	switch (expression->kind) {
	case WGSL_NODE_NAME:
		status = override_name(state, node, number);
		break;
	case WGSL_NODE_UNARY:
		status = override_unary(state, node, number);
		break;
	case WGSL_NODE_BINARY:
		status = override_binary(state, node, number);
		break;
	case WGSL_NODE_INDEX:
		status = override_index(state, node, number);
		break;
	case WGSL_NODE_ACCESS:
		status = override_access(state, node, number);
		break;
	case WGSL_NODE_CALL:
		status = override_call(state, node, number);
		break;
	default:
		status = override_unavailable(state);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* A copy of a value of the module, made once. */
static int
override_copy(
	struct override_state *state,
	uint32_t from,
	uint32_t *number)
{
	const struct wgsl_value *value;
	union wgsl_slot stack[OVERRIDE_SLOTS];
	union wgsl_slot *slots;
	uint32_t type;
	uint32_t first;
	uint32_t width;
	uint32_t index;
	int status;

	/* Copied before. */
	if (state->copies[from] != 0U) {
		*number = state->copies[from];
		return 0;
	}

	/* A zero value stays one; else each scalar is copied. */
	value = wgsl_value_at(&state->checked->values, from);
	type = value->type;
	first = value->first;
	if (first == WGSL_VALUE_ZERO) {
		status = wgsl_value_zero(&state->overridden->values, &state->checked->types, type, number);
		if (status != 0)
			return status;
		state->copies[from] = *number;
		return 0;
	}
	status = override_width(state, type, &width);
	if (status != 0)
		return status;
	memset(stack, 0, sizeof(stack));
	slots = override_room(stack, width);
	if (slots == NULL)
		return ENOMEM;
	for (index = 0U; index < width; index++)
		slots[index] = wgsl_value_slot(&state->checked->values, from, index);
	status = override_make(state, type, slots, number);
	if (slots != stack)
		free(slots);
	if (status != 0)
		return status;
	state->copies[from] = *number;

	/* Succeeded: the copy. */
	return 0;
}

/* An override's name is its value; its error, if it has none. */
static int
override_name(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	uint32_t target;
	uint32_t place;
	int status;

	/* Only an override is a name whose value the module does not have. */
	target = state->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U || state->module->nodes[target].kind != WGSL_NODE_OVERRIDE) {
		status = override_unavailable(state);
		return status;
	}
	*number = state->overridden->numbers[target];
	if (*number == 0U) {
		place = state->request->validated->positions[target] - 1U;
		status = override_refuse(state, state->failures[place]);
		return status;
	}

	/* Succeeded: the override's value. */
	return 0;
}

/* A unary operator, computed as a constant expression computes it. */
static int
override_unary(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	const struct wgsl_node *expression;
	const char *why;
	uint32_t operand;
	int status;

	/* The operand. */
	expression = &state->module->nodes[node];
	status = override_value(state, expression->a, &operand);
	if (status != 0)
		return status;
	why = NULL;
	status = wgsl_operator_unary_value(&state->overridden->values, &state->checked->types, expression->detail, operand,
					   state->checked->node_types[node], number, &why);
	if (status != 0) {
		status = override_refuse_status(state, status, why);
		return status;
	}

	/* Succeeded: the value of the operator. */
	return 0;
}

/* A binary operator, computed as a constant expression computes it; && and || may not evaluate the right side. */
static int
override_binary(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	const struct wgsl_node *expression;
	union wgsl_slot slot;
	const char *why;
	uint32_t left;
	uint32_t right;
	int settles;
	int status;

	/* The left side. */
	expression = &state->module->nodes[node];
	status = override_value(state, expression->a, &left);
	if (status != 0)
		return status;

	/* A left side of && or || that settles the answer is the answer, and the right side is not evaluated. */
	if (expression->detail == WGSL_TOKEN_AND_AND || expression->detail == WGSL_TOKEN_OR_OR) {
		slot = wgsl_value_slot(&state->overridden->values, left, 0U);
		settles = 0;
		if ((slot.integer != 0) == (expression->detail == WGSL_TOKEN_OR_OR))
			settles = 1;
		if (settles != 0) {
			*number = left;
			return 0;
		}
		status = override_value(state, expression->b, number);
		if (status != 0)
			return status;
		return 0;
	}

	/* The right side, then the operator on the two. */
	status = override_value(state, expression->b, &right);
	if (status != 0)
		return status;
	why = NULL;
	status = wgsl_operator_binary_value(&state->overridden->values, &state->checked->types, expression->detail, left, right,
					    state->checked->node_types[node], number, &why);
	if (status != 0) {
		status = override_refuse_status(state, status, why);
		return status;
	}

	/* Succeeded: the value of the operator. */
	return 0;
}

/* The part of a vector, matrix or array value at an index in range. */
static int
override_index(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	union wgsl_slot slot;
	uint32_t base;
	uint32_t index;
	uint32_t type;
	int status;

	/* The value and the index. */
	expression = &state->module->nodes[node];
	status = override_value(state, expression->a, &base);
	if (status != 0)
		return status;
	status = override_value(state, expression->b, &index);
	if (status != 0)
		return status;

	/* The index must be one of the parts. */
	type = override_type_of(state, base);
	found = wgsl_type_at(&state->checked->types, type);
	slot = wgsl_value_slot(&state->overridden->values, index, 0U);
	if (slot.integer < 0 || slot.integer >= (int64_t)found->count) {
		status = override_refuse(state, OVERRIDE_OUTSIDE);
		return status;
	}
	status = override_part(state, base, (uint32_t)slot.integer, number);
	if (status != 0)
		return status;

	/* Succeeded: the part. */
	return 0;
}

/* A member of a structure's value, or the components of a vector's value that the letters name. */
static int
override_access(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	union wgsl_slot slots[OVERRIDE_SLOTS];
	const char *text;
	const char *at;
	size_t length;
	uint32_t base;
	uint32_t type;
	uint32_t index;
	int status;

	/* The whole. */
	expression = &state->module->nodes[node];
	status = override_value(state, expression->a, &base);
	if (status != 0)
		return status;
	type = override_type_of(state, base);
	found = wgsl_type_at(&state->checked->types, type);

	/* A member of a structure. */
	if (found->kind == WGSL_TYPE_STRUCT) {
		index = override_member(state, node, type);
		if (index >= found->member_count) {
			status = override_unavailable(state);
			return status;
		}
		status = override_part(state, base, index, number);
		if (status != 0)
			return status;
		return 0;
	}

	/* A vector's components by their letters. */
	text = wgsl_module_text(state->module, expression->token, &length);
	if (found->kind != WGSL_TYPE_VECTOR || length > OVERRIDE_SET) {
		status = override_unavailable(state);
		return status;
	}
	for (index = 0U; index < length; index++) {
		at = strchr(OVERRIDE_LETTERS, text[index]);
		if (at == NULL) {
			status = override_unavailable(state);
			return status;
		}
		slots[index] = wgsl_value_slot(&state->overridden->values, base, (uint32_t)(at - OVERRIDE_LETTERS) % OVERRIDE_SET);
	}
	status = override_make(state, state->checked->node_types[node], slots, number);
	if (status != 0)
		return status;

	/* Succeeded: the components. */
	return 0;
}

/* The number of the member a name after '.' says, or the count of the members when none does. */
static uint32_t
override_member(
	const struct override_state *state,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	const char *text;
	size_t length;
	uint32_t token;
	uint32_t name;
	uint32_t index;
	int known;

	/* A structure a built-in function gives names its members by words. */
	found = wgsl_type_at(&state->checked->types, type);
	token = state->module->nodes[node].token;
	if (found->count >= WGSL_BUILTIN_RESULT_NAME) {
		text = wgsl_module_text(state->module, token, &length);
		known = wgsl_builtin_member(found->count, text, length, &index);
		if (known == 0)
			index = found->member_count;
		return index;
	}

	/* A declared structure's members are known by the numbers of their names. */
	name = state->checked->names.symbols[token];
	for (index = 0U; index < found->member_count; index++) {
		member = wgsl_member_at(&state->checked->types, type, index);
		if (member->name == name)
			break;
	}

	/* Succeeded: the member, or the count of them. */
	return index;
}

/* One component, column, element or member of a value, which the value has. */
static int
override_part(
	struct override_state *state,
	uint32_t base,
	uint32_t index,
	uint32_t *number)
{
	struct wgsl_types *types;
	const char *why;
	int status;

	/*
	 * The one type this can make is a matrix's column, which the check has made
	 * while typing the index, so the module's table of types is left as it is.
	 */
	types = (struct wgsl_types *)&state->checked->types;
	why = NULL;
	status = wgsl_value_part(&state->overridden->values, types, base, index, number, &why);
	if (status != 0) {
		status = override_refuse_status(state, status, why);
		return status;
	}

	/* Succeeded: the part. */
	return 0;
}

/* A call: a built-in function, a bit reinterpretation or a value constructor. */
static int
override_call(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	const struct wgsl_predeclared_name *predeclared;
	uint32_t target;
	uint32_t name;
	int status;

	/* A declared structure or alias, or a type the language names, constructs a value. */
	target = state->checked->names.targets[state->module->nodes[node].a];
	name = 0U;
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		name = target & ~WGSL_TARGET_PREDECLARED;
		predeclared = wgsl_predeclared_at(name);
		if (name != WGSL_NAME_BITCAST && predeclared->kind != WGSL_PREDECLARED_FUNCTION)
			name = 0U;
	}
	if (name == WGSL_NAME_BITCAST)
		status = override_bitcast(state, node, number);
	else if (name != 0U)
		status = override_builtin(state, node, name, number);
	else
		status = override_construct(state, node, number);
	if (status != 0)
		return status;

	/* Succeeded: the value of the call. */
	return 0;
}

/* A value constructor: the zero value, a conversion, a splat, or the parts of the arguments in order. */
static int
override_construct(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	const struct wgsl_type *found;
	struct override_shape whole;
	struct override_shape part;
	const char *why;
	uint32_t type;
	uint32_t first;
	uint32_t argument;
	uint32_t value;
	uint32_t source;
	uint32_t count;
	int status;

	/* Each argument's value. */
	type = state->checked->node_types[node];
	first = state->module->nodes[node].b;
	count = 0U;
	for (argument = first; argument != 0U; argument = state->module->nodes[argument].next) {
		status = override_value(state, argument, &value);
		if (status != 0)
			return status;
		count++;
	}

	/* No argument is the zero value. */
	if (count == 0U) {
		status = wgsl_value_zero(&state->overridden->values, &state->checked->types, type, number);
		if (status != 0)
			return status;
		return 0;
	}

	/* One argument of the same shape converts its components; one scalar fills a vector. */
	found = wgsl_type_at(&state->checked->types, type);
	override_shape(state, type, &whole);
	if (count == 1U && whole.kind != 0U) {
		value = state->overridden->numbers[first];
		source = override_type_of(state, value);
		override_shape(state, source, &part);
		if (part.kind != 0U && part.columns == whole.columns && part.rows == whole.rows && part.matrix == whole.matrix) {
			why = NULL;
			status = wgsl_construct_cast_value(&state->overridden->values, &state->checked->types, value, type, number, &why);
			if (status != 0) {
				status = override_refuse_status(state, status, why);
				return status;
			}
			return 0;
		}
		if (found->kind == WGSL_TYPE_VECTOR && part.kind != 0U && part.vector == 0U && part.matrix == 0U) {
			status = override_join(state, first, type, found->count, number);
			if (status != 0)
				return status;
			return 0;
		}
	}
	status = override_join(state, first, type, 1U, number);
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* The arguments' values, each taken a number of times, put together. */
static int
override_join(
	struct override_state *state,
	uint32_t first,
	uint32_t type,
	uint32_t repeat,
	uint32_t *number)
{
	const char *why;
	uint32_t *parts;
	uint32_t argument;
	uint32_t count;
	uint32_t width;
	uint32_t source;
	uint32_t part;
	uint64_t total;
	uint32_t at;
	uint32_t time;
	int status;

	/* The parts, each argument's value repeat times, must make up the whole. */
	count = 0U;
	for (argument = first; argument != 0U; argument = state->module->nodes[argument].next)
		count++;
	parts = calloc((size_t)count * repeat + 1U, sizeof(*parts));
	if (parts == NULL)
		return ENOMEM;
	at = 0U;
	total = 0U;
	status = 0;
	for (argument = first; argument != 0U && status == 0; argument = state->module->nodes[argument].next) {
		source = override_type_of(state, state->overridden->numbers[argument]);
		status = override_width(state, source, &part);
		for (time = 0U; time < repeat && status == 0; time++) {
			parts[at] = state->overridden->numbers[argument];
			total += part;
			at++;
		}
	}
	if (status == 0)
		status = override_width(state, type, &width);
	if (status == 0 && total != width)
		status = override_unavailable(state);

	/* Joined as a constant expression joins them. */
	why = NULL;
	if (status == 0) {
		status = wgsl_value_join(&state->overridden->values, &state->checked->types, type, parts, at, number, &why);
		if (status != 0)
			status = override_refuse_status(state, status, why);
	}
	free(parts);
	if (status != 0)
		return status;

	/* Succeeded: the whole. */
	return 0;
}

/* A built-in function of constants, computed as a constant expression computes it. */
static int
override_builtin(
	struct override_state *state,
	uint32_t node,
	uint32_t name,
	uint32_t *number)
{
	struct override_shape shape;
	struct wgsl_operand operands[OVERRIDE_ARGUMENTS];
	union wgsl_slot slots[OVERRIDE_ARGUMENTS][OVERRIDE_SLOTS];
	union wgsl_slot result[OVERRIDE_SLOTS];
	const char *why;
	uint32_t argument;
	uint32_t value;
	uint32_t type;
	uint32_t count;
	uint32_t result_count;
	int status;

	/* Each argument's value and shape. */
	count = 0U;
	for (argument = state->module->nodes[node].b; argument != 0U; argument = state->module->nodes[argument].next) {
		if (count >= OVERRIDE_ARGUMENTS) {
			status = override_unavailable(state);
			return status;
		}
		status = override_value(state, argument, &value);
		if (status != 0)
			return status;
		type = override_type_of(state, value);
		override_shape(state, type, &shape);
		override_read(state, value, shape.columns * shape.rows, slots[count]);
		operands[count].kind = shape.kind;
		operands[count].columns = shape.columns;
		operands[count].rows = shape.rows;
		operands[count].slots = slots[count];
		count++;
	}

	/* The function. */
	why = NULL;
	result_count = 0U;
	status = wgsl_evaluate(name, operands, count, result, &result_count, &why);
	if (status != 0) {
		status = override_refuse(state, why);
		return status;
	}
	status = override_make(state, state->checked->node_types[node], result, number);
	if (status != 0)
		return status;

	/* Succeeded: the value of the function. */
	return 0;
}

/* bitcast<T>(e): each component's bits read as the new kind. */
static int
override_bitcast(
	struct override_state *state,
	uint32_t node,
	uint32_t *number)
{
	struct override_shape from;
	struct override_shape to;
	const char *why;
	uint32_t value;
	uint32_t type;
	int status;

	/* The argument. */
	status = override_value(state, state->module->nodes[node].b, &value);
	if (status != 0)
		return status;
	type = override_type_of(state, value);
	override_shape(state, type, &from);
	override_shape(state, state->checked->node_types[node], &to);
	if (from.rows != to.rows) {
		status = override_unavailable(state);
		return status;
	}
	why = NULL;
	status = wgsl_call_bitcast_value(&state->overridden->values, &state->checked->types, value,
					 state->checked->node_types[node], number, &why);
	if (status != 0) {
		status = override_refuse_status(state, status, why);
		return status;
	}

	/* Succeeded: the reinterpreted value. */
	return 0;
}

/* What a type is made of: a scalar, a vector or a matrix, or none of them. */
static void
override_shape(
	const struct override_state *state,
	uint32_t type,
	struct override_shape *shape)
{
	const struct wgsl_type *found;

	/* What is no scalar, vector or matrix has no kind. */
	found = wgsl_type_at(&state->checked->types, type);
	memset(shape, 0, sizeof(*shape));
	shape->columns = 1U;
	shape->rows = 1U;
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_INT:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		shape->kind = found->kind;
		break;
	case WGSL_TYPE_VECTOR:
		shape->kind = found->element;
		shape->rows = found->count;
		shape->vector = 1U;
		break;
	case WGSL_TYPE_MATRIX:
		shape->kind = found->element;
		shape->columns = found->count;
		shape->rows = found->detail;
		shape->matrix = 1U;
		break;
	default:
		break;
	}
}

/* The type of a value of the table. */
static uint32_t
override_type_of(
	const struct override_state *state,
	uint32_t number)
{
	const struct wgsl_value *value;

	/* Read at once: the next value made may move the table. */
	value = wgsl_value_at(&state->overridden->values, number);

	/* Succeeded: the type. */
	return value->type;
}

/* The first scalars of a value, of a scalar, a vector or a matrix. */
static void
override_read(
	const struct override_state *state,
	uint32_t number,
	uint32_t count,
	union wgsl_slot *slots)
{
	uint32_t index;

	/* Each in order. */
	for (index = 0U; index < count && index < OVERRIDE_SLOTS; index++)
		slots[index] = wgsl_value_slot(&state->overridden->values, number, index);
}

/* How many scalars a value of a type takes. */
static int
override_width(
	struct override_state *state,
	uint32_t type,
	uint32_t *width)
{
	int status;

	/* The table keeps the widths it has worked out. */
	status = wgsl_value_width(&state->overridden->values, &state->checked->types, type, width);
	if (status != 0)
		return status;

	/* Succeeded: the width. */
	return 0;
}

/* Where the scalars of a value are collected: the stack's room, or a longer one the caller frees. */
static union wgsl_slot *
override_room(
	union wgsl_slot *stack,
	uint32_t width)
{
	union wgsl_slot *slots;

	/* Most values are a few scalars. */
	if (width <= OVERRIDE_SLOTS)
		return stack;
	slots = calloc(width, sizeof(*slots));

	/* Succeeded: the longer room, or NULL. */
	return slots;
}

/* A new value of a type from its scalars; the table's refusal is kept. */
static int
override_make(
	struct override_state *state,
	uint32_t type,
	const union wgsl_slot *slots,
	uint32_t *number)
{
	const char *why;
	int status;

	/* The table refuses more scalars than it holds. */
	why = NULL;
	status = wgsl_value_make(&state->overridden->values, &state->checked->types, type, slots, number, &why);
	if (status == EINVAL)
		state->why = why;
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* The page's mistake, with its static text. */
static int
override_refuse(
	struct override_state *state,
	const char *why)
{
	/* Kept for wgsl_override_evaluate's caller. */
	state->why = why;

	/* Succeeded: the refusal. */
	return EINVAL;
}

/* The status of a computation of the check: a refusal is told with its text, anything else as it is. */
static int
override_refuse_status(
	struct override_state *state,
	int status,
	const char *why)
{
	/* A refusal has its text. */
	if (status == EINVAL) {
		status = override_refuse(state, why);
		return status;
	}

	/* Succeeded: the computation's status. */
	return status;
}

/* What no override expression should be; refused as a feature not available. */
static int
override_unavailable(
	struct override_state *state)
{
	/* The same text as the translation's. */
	state->why = WGSL_EMIT_UNAVAILABLE;

	/* Succeeded: the refusal. */
	return ENOTSUP;
}
