/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of WGSL: what a call calls, bitcast, the functions a module
 * declares, and what a call written as a statement may throw away.  The value
 * constructors are in construct.c, and the other built-in functions in
 * builtin.c and builtin-texture.c.
 */

#include "wgsl/builtin.h"
#include "wgsl/check-internal.h"

#include <errno.h>

/* The texts of the refusals. */
#define CALL_NOT_CALLED		"this cannot be called"
#define CALL_WRONG_COUNT	"the wrong number of arguments"
#define CALL_MUST_USE		"the value of this call must be used"
#define CALL_BITCAST_TYPE	"bitcast needs a type in '<' and '>'"
#define CALL_BITCAST_GIVES	"a bitcast gives an i32, a u32, an f32 or a vector of them"
#define CALL_TEMPLATE_COUNT	"the wrong number of arguments in '<' and '>'"
#define CALL_ARGUMENTS		"these arguments cannot make this type"

/* The most components a vector has. */
#define CALL_COMPONENTS		4U

/* The scalar kinds a bitcast gives, a bit for each, and those it takes. */
#define CALL_BITS		((1U << WGSL_TYPE_I32) | (1U << WGSL_TYPE_U32) | (1U << WGSL_TYPE_F32))
#define CALL_BITS_TAKEN		(CALL_BITS | (1U << WGSL_TYPE_ABSTRACT_INT) | (1U << WGSL_TYPE_ABSTRACT_FLOAT))

static int call_predeclared(struct wgsl_checker *checker, uint32_t node, uint32_t number);
static int call_declared(struct wgsl_checker *checker, uint32_t node, uint32_t target);
static int call_function(struct wgsl_checker *checker, uint32_t node, uint32_t function);
static int call_bitcast(struct wgsl_checker *checker, uint32_t node);
static int call_bitcast_target(struct wgsl_checker *checker, uint32_t list, uint32_t *type, uint32_t *kind, uint32_t *rows);
static int call_bitcast_source(struct wgsl_checker *checker, uint32_t node, uint32_t argument, uint32_t kind, uint32_t rows, uint32_t *taken_kind);
static int call_bitcast_constant(struct wgsl_checker *checker, uint32_t node, uint32_t argument, uint32_t type, uint32_t *made);
static uint32_t call_count(const struct wgsl_module *module, uint32_t first);

/*
 * Works out a CALL node, whose callee and arguments have been worked out.
 */
int
wgsl_call_node(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t callee;
	uint32_t target;
	int status;

	/* The callee denotes a declaration or a predeclared object. */
	callee = checker->checked->module->nodes[node].a;
	target = checker->checked->names.targets[callee];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		status = call_predeclared(checker, node, target & ~WGSL_TARGET_PREDECLARED);
	else
		status = call_declared(checker, node, target);
	if (status != 0)
		return status;

	/* Succeeded: the call is worked out. */
	return 0;
}

/*
 * Refuses a call written as a statement that throws away a value that must be
 * used: that of a constructor, of bitcast, of a built-in function that says so
 * or of a function marked must_use.
 */
int
wgsl_call_statement(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const struct wgsl_predeclared_name *row;
	uint32_t call;
	uint32_t target;
	uint32_t number;
	int used;
	int status;

	/* What the call of the statement calls. */
	nodes = checker->checked->module->nodes;
	call = nodes[node].a;
	target = checker->checked->names.targets[nodes[call].a];
	used = 0;
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		number = target & ~WGSL_TARGET_PREDECLARED;
		row = wgsl_predeclared_at(number);
		if (row->kind == WGSL_PREDECLARED_TYPE ||
		    row->kind == WGSL_PREDECLARED_ALIAS ||
		    row->kind == WGSL_PREDECLARED_GENERATOR ||
		    number == WGSL_NAME_BITCAST)
			used = 1;
		else
			used = wgsl_builtin_must_use(number);
	} else if (nodes[target].kind == WGSL_NODE_ALIAS || nodes[target].kind == WGSL_NODE_STRUCT) {
		used = 1;
	} else {
		used = checker->must_use[target];
	}

	/* A value that must be used may not be thrown away. */
	if (used != 0) {
		status = wgsl_check_refuse(checker, call, CALL_MUST_USE);
		return status;
	}

	/* Succeeded: the call may stand alone. */
	return 0;
}

/* Calls a predeclared object: a type or a generator constructs, and bitcast and the functions compute. */
static int
call_predeclared(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t number)
{
	const struct wgsl_predeclared_name *row;
	uint32_t callee;
	uint32_t type;
	int inferred;
	int status;

	/* A generator with its list, a type and an alias have a type; a few generators do without their list. */
	row = wgsl_predeclared_at(number);
	callee = checker->checked->module->nodes[node].a;
	type = checker->checked->node_types[callee];
	switch (row->kind) {
	case WGSL_PREDECLARED_TYPE:
	case WGSL_PREDECLARED_ALIAS:
		status = wgsl_construct_typed(checker, node, type);
		break;
	case WGSL_PREDECLARED_GENERATOR:
		inferred = 0;
		if (number == WGSL_NAME_ARRAY || (number >= WGSL_NAME_VEC2 && number <= WGSL_NAME_MAT4X4))
			inferred = 1;
		if (type != 0U)
			status = wgsl_construct_typed(checker, node, type);
		else if (inferred != 0)
			status = wgsl_construct_inferred(checker, node, number);
		else
			status = wgsl_type_required(checker, callee, &type);
		break;
	case WGSL_PREDECLARED_FUNCTION:
		if (number == WGSL_NAME_BITCAST)
			status = call_bitcast(checker, node);
		else if (number >= WGSL_NAME_TEXTURE_DIMENSIONS && number <= WGSL_NAME_TEXTURE_STORE)
			status = wgsl_builtin_texture(checker, node, number);
		else
			status = wgsl_builtin_call(checker, node, number);
		break;
	default:
		/* An address space, an access mode or a format is nothing to call. */
		status = wgsl_check_refuse(checker, callee, CALL_NOT_CALLED);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the call is worked out. */
	return 0;
}

/* Calls a declaration: a structure or an alias constructs, and a function is called. */
static int
call_declared(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t target)
{
	const struct wgsl_node *nodes;
	uint32_t callee;
	int status;

	/* A value is nothing to call, whatever type it has. */
	nodes = checker->checked->module->nodes;
	callee = nodes[node].a;
	switch (nodes[target].kind) {
	case WGSL_NODE_ALIAS:
	case WGSL_NODE_STRUCT:
		status = wgsl_construct_typed(checker, node, checker->checked->node_types[callee]);
		break;
	case WGSL_NODE_FUNCTION:
		status = call_function(checker, node, target);
		break;
	default:
		status = wgsl_check_refuse(checker, callee, CALL_NOT_CALLED);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the call is worked out. */
	return 0;
}

/*
 * A call of a function takes one argument for each parameter, converted to its
 * type, and gives the function's result, known only when the shader runs, or
 * nothing.
 */
static int
call_function(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t function)
{
	const struct wgsl_module *module;
	const struct wgsl_node *nodes;
	uint32_t argument;
	uint32_t parameter;
	uint32_t type;
	uint32_t arguments;
	uint32_t parameters;
	int status;

	/* One argument for each parameter. */
	module = checker->checked->module;
	nodes = module->nodes;
	arguments = call_count(module, nodes[node].b);
	parameters = call_count(module, nodes[function].a);
	if (arguments != parameters) {
		status = wgsl_check_refuse(checker, node, CALL_WRONG_COUNT);
		return status;
	}

	/* Each argument is taken as its parameter's type. */
	parameter = nodes[function].a;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		status = wgsl_expression_value(checker, argument, &type);
		if (status != 0)
			return status;
		status = wgsl_expression_use(checker, argument, checker->checked->node_types[parameter]);
		if (status != 0)
			return status;
		parameter = nodes[parameter].next;
	}

	/* A function without a result gives no value. */
	type = checker->checked->node_types[function];
	if (type == 0U) {
		wgsl_expression_give(checker, node, 0U, WGSL_STAGE_NONE, 0U);
		return 0;
	}
	wgsl_expression_give(checker, node, type, WGSL_STAGE_RUNTIME, 0U);

	/* Succeeded: the function's result. */
	return 0;
}

/*
 * bitcast<T>(e) reads the bits of an i32, a u32 or an f32, or of a vector of
 * them, as T; an abstract argument is first made concrete.
 */
static int
call_bitcast(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_module *module;
	const struct wgsl_node *nodes;
	uint32_t callee;
	uint32_t list;
	uint32_t argument;
	uint32_t type;
	uint32_t kind;
	uint32_t rows;
	uint32_t taken;
	uint32_t stage;
	uint32_t count;
	uint32_t made;
	int status;

	/* The template list is one type. */
	module = checker->checked->module;
	nodes = module->nodes;
	callee = nodes[node].a;
	list = nodes[callee].a;
	if (list == 0U) {
		status = wgsl_check_refuse(checker, callee, CALL_BITCAST_TYPE);
		return status;
	}
	if (nodes[list].next != 0U) {
		status = wgsl_check_refuse(checker, callee, CALL_TEMPLATE_COUNT);
		return status;
	}
	status = call_bitcast_target(checker, list, &type, &kind, &rows);
	if (status != 0)
		return status;

	/* The one value, of the shape of the type. */
	argument = nodes[node].b;
	count = call_count(module, argument);
	if (count != 1U) {
		status = wgsl_check_refuse(checker, node, CALL_ARGUMENTS);
		return status;
	}
	status = call_bitcast_source(checker, node, argument, kind, rows, &taken);
	if (status != 0)
		return status;

	/* A constant argument that is evaluated gives a value. */
	stage = checker->checked->node_stages[argument];
	status = call_bitcast_constant(checker, node, argument, type, &made);
	if (status != 0)
		return status;
	wgsl_expression_give(checker, node, type, (enum wgsl_stage)stage, made);

	/* Succeeded: the value's bits as the type. */
	return 0;
}

/* Reads the type a bitcast gives: its scalar kind and its components, 1 for a scalar. */
static int
call_bitcast_target(
	struct wgsl_checker *checker,
	uint32_t list,
	uint32_t *type,
	uint32_t *kind,
	uint32_t *rows)
{
	const struct wgsl_type *found;
	int status;

	/* The argument of the list is a type. */
	status = wgsl_type_required(checker, list, type);
	if (status != 0)
		return status;
	found = wgsl_type_at(&checker->checked->types, *type);
	*kind = *type;
	*rows = 1;
	if (found->kind == WGSL_TYPE_VECTOR) {
		*kind = found->element;
		*rows = found->count;
	}

	/* Only the 32-bit numbers, alone or in a vector, are read from bits. */
	if (*kind > WGSL_TYPE_ABSTRACT_FLOAT || (CALL_BITS & (1U << *kind)) == 0U) {
		status = wgsl_check_refuse(checker, list, CALL_BITCAST_GIVES);
		return status;
	}

	/* Succeeded: the type is read. */
	return 0;
}

/*
 * Takes the argument of a bitcast to rows components of kind: an abstract
 * integer becomes a u32 for a u32 and else an i32, and an abstract float an f32.
 */
static int
call_bitcast_source(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t argument,
	uint32_t kind,
	uint32_t rows,
	uint32_t *taken_kind)
{
	const struct wgsl_type *found;
	const char *why;
	uint32_t type;
	uint32_t from;
	uint32_t count;
	uint32_t taken;
	int status;

	/* The value is loaded; it has the shape of the result. */
	status = wgsl_expression_value(checker, argument, &type);
	if (status != 0)
		return status;
	found = wgsl_type_at(&checker->checked->types, type);
	from = type;
	count = 1;
	if (found->kind == WGSL_TYPE_VECTOR) {
		from = found->element;
		count = found->count;
	}
	if (from > WGSL_TYPE_ABSTRACT_FLOAT || (CALL_BITS_TAKEN & (1U << from)) == 0U || count != rows) {
		status = wgsl_check_refuse(checker, node, CALL_ARGUMENTS);
		return status;
	}

	/* An abstract component is made concrete. */
	*taken_kind = from;
	if (from == WGSL_TYPE_ABSTRACT_INT) {
		*taken_kind = WGSL_TYPE_I32;
		if (kind == WGSL_TYPE_U32)
			*taken_kind = WGSL_TYPE_U32;
	}
	if (from == WGSL_TYPE_ABSTRACT_FLOAT)
		*taken_kind = WGSL_TYPE_F32;
	taken = *taken_kind;
	if (rows > 1U) {
		why = NULL;
		status = wgsl_type_vector(&checker->checked->types, *taken_kind, rows, &taken, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}
	status = wgsl_expression_use(checker, argument, taken);
	if (status != 0)
		return status;

	/* Succeeded: the argument is concrete. */
	return 0;
}

/* Gives the value of a bitcast of a constant, or 0 when there is none. */
static int
call_bitcast_constant(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t argument,
	uint32_t type,
	uint32_t *made)
{
	const char *why;
	uint32_t number;
	int quiet;
	int status;

	/* A part that is not evaluated has no value. */
	*made = 0;
	quiet = wgsl_expression_quiet(checker, node);
	number = checker->checked->node_constants[argument];
	if (checker->checked->node_stages[argument] != WGSL_STAGE_CONST || quiet != 0 || number == 0U)
		return 0;
	why = NULL;
	status = wgsl_call_bitcast_value(&checker->checked->values, &checker->checked->types, number, type, made, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* Succeeded: the value. */
	return 0;
}

/*
 * Makes the value of a scalar's or a vector's bits read as a type of as many
 * components; components of the same kind keep their values.
 */
int
wgsl_call_bitcast_value(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t argument,
	uint32_t type,
	uint32_t *number,
	const char **why)
{
	const struct wgsl_value *value;
	const struct wgsl_type *source;
	const struct wgsl_type *target;
	union wgsl_slot slots[CALL_COMPONENTS];
	union wgsl_slot slot;
	uint32_t from;
	uint32_t to;
	uint32_t rows;
	uint32_t index;
	uint32_t bits;
	int status;

	/* The kinds of the two, and how many components the type has. */
	value = wgsl_value_at(values, argument);
	source = wgsl_type_at(types, value->type);
	from = source->kind;
	if (source->kind == WGSL_TYPE_VECTOR)
		from = source->element;
	target = wgsl_type_at(types, type);
	to = target->kind;
	rows = 1U;
	if (target->kind == WGSL_TYPE_VECTOR) {
		to = target->element;
		rows = target->count;
	}

	/* Each component's bits are read as the new kind. */
	for (index = 0; index < rows; index++) {
		slot = wgsl_value_slot(values, argument, index);
		slots[index] = slot;
		if (from == to)
			continue;
		bits = wgsl_scalar_bits(from, slot);
		status = wgsl_scalar_from_bits(to, bits, &slots[index], why);
		if (status != 0)
			return status;
	}
	status = wgsl_value_make(values, types, type, slots, number, why);
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* Counts the nodes of a list. */
static uint32_t
call_count(
	const struct wgsl_module *module,
	uint32_t first)
{
	uint32_t node;
	uint32_t count;

	/* The nodes of a list follow one another. */
	count = 0;
	for (node = first; node != 0U; node = module->nodes[node].next)
		count++;

	/* Succeeded: how many there are. */
	return count;
}
