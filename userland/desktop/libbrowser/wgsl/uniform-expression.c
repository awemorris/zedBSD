/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expressions of the uniformity analysis (15.2.7, 15.2.8): the node of each
 * expression's value, what a load of memory depends on, the built-in functions
 * that need the flow or their arguments to be uniform, and the calls of the
 * module's functions, which apply the summary of the function called.
 *
 * Every function takes the node of the flow the expression is met in and gives
 * the node of its value.  An expression of memory that is not loaded gives where
 * it points: the flow, and what chooses the place.  The expressions are walked by
 * recursion, whose depth the parser bounds by their height, so no frame holds a
 * list: the arguments of a call wait on the run's own stack.
 */

#include "wgsl/uniform.h"

#include <errno.h>

static int uniform_value(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *value);
static int uniform_name(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *value);
static int uniform_load(struct wgsl_uniform_run *run, uint32_t type, uint32_t root, uint32_t path, uint32_t *value);
static int uniform_index(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *value);
static int uniform_access(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *value);
static int uniform_binary(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *value);
static int uniform_right_side(struct wgsl_uniform_run *run, size_t base);
static int uniform_call(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *value);
static int uniform_parts(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *value);
static int uniform_builtin(struct wgsl_uniform_run *run, uint32_t node, uint32_t number, uint32_t flow, uint32_t *value);
static int uniform_derivative(uint32_t number);
static int uniform_atomic(uint32_t number);
static int uniform_read_write_texture(const struct wgsl_uniform_run *run, uint32_t argument);
static int uniform_declared_call(struct wgsl_uniform_run *run, uint32_t node, uint32_t function, uint32_t flow, uint32_t *value);
static int uniform_arguments(struct wgsl_uniform_run *run, uint32_t node, uint32_t function, uint32_t flow, uint32_t *count);
static int uniform_asks(struct wgsl_uniform_run *run, const struct wgsl_uniform_summary *summary, size_t values, size_t contents, uint32_t flow);
static int uniform_result(struct wgsl_uniform_run *run, const struct wgsl_uniform_summary *summary, size_t values, size_t contents, uint32_t flow, uint32_t *value);
static int uniform_writes(struct wgsl_uniform_run *run, uint32_t node, const struct wgsl_uniform_summary *summary, size_t values, size_t contents, uint32_t flow);
static int uniform_left(struct wgsl_uniform_run *run, const struct wgsl_uniform_parameter *parameter, size_t values, size_t contents, uint32_t index, uint32_t flow, uint32_t before, uint32_t *made);
static uint32_t uniform_held(const struct wgsl_uniform_run *run, size_t at);

/*
 * Walks an expression met in the flow of a node, and gives the node of its value;
 * for an expression of memory that is not loaded, where it points.
 */
int
wgsl_uniform_expression(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_checked *checked;
	uint32_t path;
	uint8_t stage;
	int loaded;
	int status;

	/* A value known before the shader runs is the same in every invocation that gets here. */
	checked = run->validator->checked;
	stage = checked->node_stages[node];
	if (checked->node_constants[node] != 0U || stage == (uint8_t)WGSL_STAGE_CONST || stage == (uint8_t)WGSL_STAGE_OVERRIDE) {
		*value = flow;
		return 0;
	}

	/* What the expression is made of. */
	status = uniform_value(run, node, flow, value);
	if (status != 0)
		return status;

	/* A reference that is taken as a value reads its memory. */
	loaded = wgsl_memory_loaded(checked, node);
	if (loaded != 0) {
		path = *value;
		status = uniform_load(run, checked->node_types[node], run->validator->validated->roots[node], path, value);
		if (status != 0)
			return status;
	}

	/* Succeeded: the expression's node is known. */
	return 0;
}

/* The node of an expression before a load, by its kind. */
static int
uniform_value(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_node *nodes;
	int status;

	/* A literal is a constant; the others have parts. */
	nodes = run->validator->module->nodes;
	status = 0;
	switch (nodes[node].kind) {
	case WGSL_NODE_NAME:
		status = uniform_name(run, node, flow, value);
		break;
	case WGSL_NODE_UNARY:
		/* "&e" and "*e" name the same memory as e, and the others give e's value on. */
		status = wgsl_uniform_expression(run, nodes[node].a, flow, value);
		break;
	case WGSL_NODE_INDEX:
		status = uniform_index(run, node, flow, value);
		break;
	case WGSL_NODE_ACCESS:
		status = uniform_access(run, node, flow, value);
		break;
	case WGSL_NODE_BINARY:
		status = uniform_binary(run, node, flow, value);
		break;
	case WGSL_NODE_CALL:
		status = uniform_call(run, node, flow, value);
		break;
	default:
		*value = flow;
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the node before a load is known. */
	return 0;
}

/* The node of a name: a variable's place, or what a let, a parameter or a pointer of one holds. */
static int
uniform_name(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_checked *checked;
	const struct wgsl_type *found;
	uint32_t target;
	uint32_t held;
	uint32_t kind;
	int status;

	/* A predeclared name, such as an enumerant, is the same everywhere. */
	checked = run->validator->checked;
	target = checked->names.targets[node];
	*value = flow;
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		return 0;

	/* A variable is where it is, which the flow alone decides; a constant and an override are the same everywhere. */
	kind = run->validator->module->nodes[target].kind;
	if (kind != WGSL_NODE_LET && kind != WGSL_NODE_PARAMETER)
		return 0;

	/* A pointer is where it points; a value is what it holds. */
	found = wgsl_type_at(&checked->types, checked->node_types[target]);
	held = run->values[target];
	if (found->kind == WGSL_TYPE_POINTER)
		held = run->paths[target];
	status = wgsl_uniform_either(run, flow, held, value);
	if (status != 0)
		return status;

	/* Succeeded: the name is as the declaration is, in this flow. */
	return 0;
}

/* What a load of memory gives: where it was read, and what is there now. */
static int
uniform_load(
	struct wgsl_uniform_run *run,
	uint32_t type,
	uint32_t root,
	uint32_t path,
	uint32_t *value)
{
	const struct wgsl_type *found;
	uint32_t contents;
	int status;

	/*
	 * The memory of a function is followed; other memory that can be written may
	 * differ between invocations, and what cannot is the same in all of them.
	 */
	found = wgsl_type_at(&run->validator->checked->types, type);
	contents = WGSL_UNIFORM_NOWHERE;
	if (found->count == (uint32_t)WGSL_SPACE_FUNCTION)
		contents = run->values[root];
	else if (found->detail == (uint32_t)WGSL_ACCESS_WRITE || found->detail == (uint32_t)WGSL_ACCESS_READ_WRITE)
		contents = WGSL_UNIFORM_MAYBE;

	/* The value depends on both. */
	status = wgsl_uniform_either(run, path, contents, value);
	if (status != 0)
		return status;

	/* Succeeded: the loaded value is known. */
	return 0;
}

/* An element: of memory, the place chosen by the base and the index; of a value, both parts. */
static int
uniform_index(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_node *nodes;
	uint32_t base;
	uint32_t index;
	int status;

	/* The base and then the index. */
	nodes = run->validator->module->nodes;
	status = wgsl_uniform_expression(run, nodes[node].a, flow, &base);
	if (status != 0)
		return status;
	status = wgsl_uniform_expression(run, nodes[node].b, flow, &index);
	if (status != 0)
		return status;

	/* Both decide. */
	status = wgsl_uniform_either(run, base, index, value);
	if (status != 0)
		return status;

	/* Succeeded: the element is known. */
	return 0;
}

/*
 * A member or components: as the base is, except that "p.xy" reads what a
 * pointer p points at without being a reference.
 */
static int
uniform_access(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	uint32_t base;
	uint32_t part;
	int status;

	/* The base, which a pointer gives as where it points. */
	checked = run->validator->checked;
	nodes = run->validator->module->nodes;
	part = nodes[node].a;
	status = wgsl_uniform_expression(run, part, flow, &base);
	if (status != 0)
		return status;
	*value = base;

	/* Components taken through a pointer load it. */
	found = wgsl_type_at(&checked->types, checked->node_types[part]);
	if (found->kind != WGSL_TYPE_POINTER)
		return 0;
	found = wgsl_type_at(&checked->types, checked->node_types[node]);
	if (found->kind == WGSL_TYPE_REFERENCE)
		return 0;
	status = uniform_load(run, checked->node_types[part], run->validator->validated->roots[part], base, value);
	if (status != 0)
		return status;

	/* Succeeded: the components are loaded. */
	return 0;
}

/*
 * An operator.  The right side of "&&" and "||" is met only where the left side
 * lets it be, so its flow is the left side's value, and what it writes is joined
 * with what was there before it.
 */
static int
uniform_binary(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_node *nodes;
	uint32_t left;
	uint32_t right;
	size_t base;
	int status;

	/* The left side. */
	nodes = run->validator->module->nodes;
	status = wgsl_uniform_expression(run, nodes[node].a, flow, &left);
	if (status != 0)
		return status;

	/* A short-circuiting operator gives the right side's value, met in the left side's. */
	if (nodes[node].detail == WGSL_TOKEN_AND_AND || nodes[node].detail == WGSL_TOKEN_OR_OR) {
		base = run->changes.count;
		status = wgsl_uniform_expression(run, nodes[node].b, left, value);
		if (status != 0)
			return status;
		status = uniform_right_side(run, base);
		if (status != 0)
			return status;
		return 0;
	}

	/* Another one depends on both sides. */
	status = wgsl_uniform_expression(run, nodes[node].b, flow, &right);
	if (status != 0)
		return status;
	status = wgsl_uniform_either(run, left, right, value);
	if (status != 0)
		return status;

	/* Succeeded: the operator's value is known. */
	return 0;
}

/*
 * Joins what each variable written since base holds with what it held before:
 * the right side may or may not have run.  The first change of a variable since
 * base holds what it was before the right side.
 */
static int
uniform_right_side(
	struct wgsl_uniform_run *run,
	size_t base)
{
	const struct wgsl_uniform_change *change;
	uint32_t root;
	uint32_t before;
	uint32_t made;
	size_t index;
	size_t count;
	int status;

	/* Nothing was written. */
	count = run->changes.count;
	if (count == base)
		return 0;
	status = wgsl_validate_steps(run->validator, (uint32_t)(count - base));
	if (status != 0)
		return status;

	/* The joins of this side mark the variables with a number of their own. */
	run->merge_number++;

	/* The writes of the joins go after the ones read, which are copied out as the list grows. */
	for (index = base; index < count; index++) {
		change = wb_vector_at(&run->changes, index);
		root = change->root;
		before = change->before;
		if (run->merged[root] == run->merge_number)
			continue;
		run->merged[root] = run->merge_number;

		/* A variable declared inside has no contents outside. */
		if (before == WGSL_UNIFORM_NOWHERE)
			continue;
		status = wgsl_uniform_either(run, run->values[root], before, &made);
		if (status != 0)
			return status;
		status = wgsl_uniform_write(run, root, made);
		if (status != 0)
			return status;
	}

	/* Succeeded: each variable holds either. */
	return 0;
}

/* A call: a built-in function, a constructor, or a function of the module. */
static int
uniform_call(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_node *nodes;
	const struct wgsl_predeclared_name *named;
	uint32_t target;
	uint32_t number;
	uint32_t kind;
	int status;

	/* What is called. */
	nodes = run->validator->module->nodes;
	target = run->validator->checked->names.targets[nodes[node].a];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		number = target & ~WGSL_TARGET_PREDECLARED;
		named = wgsl_predeclared_at(number);
		kind = named->kind;
		if (kind == (uint32_t)WGSL_PREDECLARED_FUNCTION) {
			status = uniform_builtin(run, node, number, flow, value);
			if (status != 0)
				return status;
			return 0;
		}
	} else if (nodes[target].kind == WGSL_NODE_FUNCTION) {
		status = uniform_declared_call(run, node, target, flow, value);
		if (status != 0)
			return status;
		return 0;
	}

	/* A constructor puts its arguments together. */
	status = uniform_parts(run, node, flow, value);
	if (status != 0)
		return status;

	/* Succeeded: the value made of the parts. */
	return 0;
}

/* The value made of all the arguments of a call; the flow when there are none. */
static int
uniform_parts(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_node *nodes;
	uint32_t argument;
	uint32_t part;
	uint32_t all;
	int status;

	/* Each argument in order, all walked even once one may not be uniform. */
	nodes = run->validator->module->nodes;
	all = WGSL_UNIFORM_NOWHERE;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		status = wgsl_uniform_expression(run, argument, flow, &part);
		if (status != 0)
			return status;
		status = wgsl_uniform_either(run, all, part, &all);
		if (status != 0)
			return status;
	}
	if (all == WGSL_UNIFORM_NOWHERE)
		all = flow;
	*value = all;

	/* Succeeded: the value of the parts. */
	return 0;
}

/*
 * A built-in function.  The derivatives and textureSample, textureSampleBias and
 * textureSampleCompare need the flow to be uniform and give what may not be; the
 * synchronization functions need it too, and workgroupUniformLoad needs its
 * pointer to be uniform.
 */
static int
uniform_builtin(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t number,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_node *nodes;
	uint32_t argument;
	uint32_t part;
	uint32_t all;
	uint32_t first;
	int derivative;
	int atomic;
	int read_write;
	int status;

	/* Every argument once, keeping the first one's value for a pointer. */
	nodes = run->validator->module->nodes;
	first = flow;
	all = WGSL_UNIFORM_NOWHERE;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		status = wgsl_uniform_expression(run, argument, flow, &part);
		if (status != 0)
			return status;
		if (argument == nodes[node].b)
			first = part;
		status = wgsl_uniform_either(run, all, part, &all);
		if (status != 0)
			return status;
	}
	if (all == WGSL_UNIFORM_NOWHERE)
		all = flow;
	*value = all;

	/* A derivative needs the flow, at the severity that holds here. */
	derivative = uniform_derivative(number);
	if (derivative != 0) {
		if (run->severity != (uint8_t)WGSL_SEVERITY_OFF) {
			status = wgsl_uniform_need(run, flow, node, run->severity, (uint8_t)WGSL_RULE_DERIVATIVE_UNIFORMITY);
			if (status != 0)
				return status;
		}
		*value = WGSL_UNIFORM_MAYBE;
		return 0;
	}

	/* A barrier needs the flow, and nothing can turn that off. */
	if (number >= WGSL_NAME_STORAGE_BARRIER && number <= WGSL_NAME_WORKGROUP_UNIFORM_LOAD) {
		status = wgsl_uniform_need(run, flow, node, (uint8_t)WGSL_SEVERITY_ERROR, (uint8_t)WGSL_RULE_UNNAMED);
		if (status != 0)
			return status;
		*value = flow;
		if (number != WGSL_NAME_WORKGROUP_UNIFORM_LOAD)
			return 0;

		/* And the pointer it loads through, whose value the result depends on. */
		status = wgsl_uniform_need(run, first, node, (uint8_t)WGSL_SEVERITY_ERROR, (uint8_t)WGSL_UNIFORM_RULE_POINTER);
		if (status != 0)
			return status;
		status = wgsl_uniform_either(run, flow, first, value);
		if (status != 0)
			return status;
		return 0;
	}

	/* What an atomic function reads may differ; so may a texel of a storage texture that is written. */
	atomic = uniform_atomic(number);
	if (atomic != 0) {
		*value = WGSL_UNIFORM_MAYBE;
		return 0;
	}
	if (number == WGSL_NAME_TEXTURE_LOAD) {
		read_write = uniform_read_write_texture(run, nodes[node].b);
		if (read_write != 0)
			*value = WGSL_UNIFORM_MAYBE;
	}

	/* Succeeded: the others depend on their arguments. */
	return 0;
}

/* Whether a built-in function computes a derivative, its own or an implicit one. */
static int
uniform_derivative(
	uint32_t number)
{
	/* The nine derivative functions. */
	if (number >= WGSL_NAME_DPDX && number <= WGSL_NAME_FWIDTH_FINE)
		return 1;

	/* The samplings that choose a mip level by a derivative. */
	if (number == WGSL_NAME_TEXTURE_SAMPLE)
		return 1;
	if (number == WGSL_NAME_TEXTURE_SAMPLE_BIAS)
		return 1;
	if (number == WGSL_NAME_TEXTURE_SAMPLE_COMPARE)
		return 1;

	/* Succeeded: it computes none. */
	return 0;
}

/* Whether a built-in function reads or writes an atomic. */
static int
uniform_atomic(
	uint32_t number)
{
	/* The atomic functions stand together, but for the two of two words. */
	if (number >= WGSL_NAME_ATOMIC_LOAD && number <= WGSL_NAME_ATOMIC_COMPARE_EXCHANGE_WEAK)
		return 1;
	if (number == WGSL_NAME_ATOMIC_STORE_MIN || number == WGSL_NAME_ATOMIC_STORE_MAX)
		return 1;

	/* Succeeded: it is none of them. */
	return 0;
}

/* Whether the texture a textureLoad reads is a storage texture that is read and written. */
static int
uniform_read_write_texture(
	const struct wgsl_uniform_run *run,
	uint32_t argument)
{
	const struct wgsl_checked *checked;
	const struct wgsl_type *found;

	/* The first argument is the texture, perhaps as a reference to its variable. */
	checked = run->validator->checked;
	found = wgsl_type_at(&checked->types, checked->node_types[argument]);
	if (found->kind == WGSL_TYPE_REFERENCE)
		found = wgsl_type_at(&checked->types, found->element);
	if (found->kind != WGSL_TYPE_TEXTURE_STORAGE || found->count != (uint32_t)WGSL_ACCESS_READ_WRITE)
		return 0;

	/* Succeeded: it can be written while it is read. */
	return 1;
}

/*
 * A call of a function of the module: its summary says what it asks of the flow
 * and of the arguments, what its result depends on and what it leaves where its
 * pointers point.
 */
static int
uniform_declared_call(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t function,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_uniform_summary *found;
	struct wgsl_uniform_summary summary;
	uint32_t place;
	uint32_t count;
	size_t values;
	size_t contents;
	int status;

	/* The arguments' values first, then what the pointers point at before the call. */
	values = run->arguments.count;
	status = uniform_arguments(run, node, function, flow, &count);
	if (status != 0)
		return status;
	contents = values + count;

	/* The callee's summary, which is made before this function is walked. */
	place = run->validator->validated->positions[function] - 1U;
	found = wb_vector_at(&run->summaries, place);
	summary = *found;
	status = wgsl_validate_steps(run->validator, count);
	if (status != 0)
		return status;

	/* What it asks, what it gives and what it leaves behind. */
	status = uniform_asks(run, &summary, values, contents, flow);
	if (status != 0)
		return status;
	status = uniform_result(run, &summary, values, contents, flow, value);
	if (status != 0)
		return status;
	status = uniform_writes(run, node, &summary, values, contents, flow);
	if (status != 0)
		return status;

	/* The arguments' places are taken back. */
	run->arguments.count = values;

	/* Succeeded: the call is applied. */
	return 0;
}

/*
 * Walks the arguments of a call from left to right and puts their values on the
 * run's stack, then the contents of those that are pointers of the function
 * space, as they are once every argument has been walked.
 */
static int
uniform_arguments(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t function,
	uint32_t flow,
	uint32_t *count)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	uint32_t argument;
	uint32_t parameter;
	uint32_t value;
	uint32_t root;
	int status;

	/* The values. */
	checked = run->validator->checked;
	nodes = run->validator->module->nodes;
	*count = 0;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		status = wgsl_uniform_expression(run, argument, flow, &value);
		if (status != 0)
			return status;
		status = wb_vector_push(&run->arguments, &value);
		if (status != 0)
			return status;
		(*count)++;
	}

	/* The contents, in the order of the parameters. */
	parameter = nodes[function].a;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		value = WGSL_UNIFORM_NOWHERE;
		found = wgsl_type_at(&checked->types, checked->node_types[parameter]);
		if (found->kind == WGSL_TYPE_POINTER && found->count == (uint32_t)WGSL_SPACE_FUNCTION) {
			root = run->validator->validated->roots[argument];
			value = run->values[root];
		}
		status = wb_vector_push(&run->arguments, &value);
		if (status != 0)
			return status;
		parameter = nodes[parameter].next;
	}

	/* Succeeded: both are on the stack. */
	return 0;
}

/* What the callee asks of the flow of the call and of its arguments. */
static int
uniform_asks(
	struct wgsl_uniform_run *run,
	const struct wgsl_uniform_summary *summary,
	size_t values,
	size_t contents,
	uint32_t flow)
{
	const struct wgsl_uniform_parameter *parameter;
	uint32_t index;
	uint32_t held;
	int status;

	/* The flow. */
	if (summary->call.at != 0U) {
		status = wgsl_uniform_need(run, flow, summary->call.at, summary->call.severity, summary->call.rule);
		if (status != 0)
			return status;
	}

	/* Each argument's value and what it points at. */
	for (index = 0; index < summary->parameters.count; index++) {
		parameter = wb_vector_at(&run->parameters, summary->parameters.first + index);
		if (parameter->value.at != 0U) {
			held = uniform_held(run, values + index);
			status = wgsl_uniform_need(run, held, parameter->value.at, parameter->value.severity, parameter->value.rule);
			if (status != 0)
				return status;
		}
		if (parameter->contents.at != 0U) {
			held = uniform_held(run, contents + index);
			status = wgsl_uniform_need(run, held, parameter->contents.at, parameter->contents.severity, parameter->contents.rule);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: the asks are needs of this function. */
	return 0;
}

/* The node of the result: the flow, and what the callee says it depends on. */
static int
uniform_result(
	struct wgsl_uniform_run *run,
	const struct wgsl_uniform_summary *summary,
	size_t values,
	size_t contents,
	uint32_t flow,
	uint32_t *value)
{
	const struct wgsl_uniform_parameter *parameter;
	uint32_t made;
	uint32_t index;
	uint32_t held;
	int status;

	/* A result the callee may make differ is what may not be uniform. */
	made = flow;
	if (summary->maybe != 0U)
		made = WGSL_UNIFORM_MAYBE;

	/* The arguments it comes from. */
	for (index = 0; index < summary->parameters.count; index++) {
		parameter = wb_vector_at(&run->parameters, summary->parameters.first + index);
		if (parameter->returned != 0U) {
			held = uniform_held(run, values + index);
			status = wgsl_uniform_either(run, made, held, &made);
			if (status != 0)
				return status;
		}
		if (parameter->returned_contents != 0U) {
			held = uniform_held(run, contents + index);
			status = wgsl_uniform_either(run, made, held, &made);
			if (status != 0)
				return status;
		}
	}
	*value = made;

	/* Succeeded: the result's node is known. */
	return 0;
}

/*
 * Gives what the callee leaves where its pointers point.  Every new contents is
 * made before any is written, so that one that comes from another reads it as it
 * was before the call.
 */
static int
uniform_writes(
	struct wgsl_uniform_run *run,
	uint32_t node,
	const struct wgsl_uniform_summary *summary,
	size_t values,
	size_t contents,
	uint32_t flow)
{
	const struct wgsl_node *nodes;
	const struct wgsl_uniform_parameter *parameter;
	const uint32_t *stored;
	uint32_t argument;
	uint32_t index;
	uint32_t made;
	uint32_t before;
	uint32_t root;
	size_t start;
	size_t at;
	int status;

	/* The new contents, in the order of the parameters. */
	nodes = run->validator->module->nodes;
	start = run->arguments.count;
	argument = nodes[node].b;
	for (index = 0; index < summary->parameters.count; index++) {
		parameter = wb_vector_at(&run->parameters, summary->parameters.first + index);
		if (parameter->written != 0U) {
			/* A part written keeps the rest of what was there. */
			before = WGSL_UNIFORM_NOWHERE;
			if (run->validator->validated->wholes[argument] == 0U)
				before = uniform_held(run, contents + index);
			status = uniform_left(run, parameter, values, contents, index, flow, before, &made);
			if (status != 0)
				return status;
			status = wb_vector_push(&run->arguments, &made);
			if (status != 0)
				return status;
		}
		argument = nodes[argument].next;
	}

	/* Then each is written to its root. */
	argument = nodes[node].b;
	at = start;
	for (index = 0; index < summary->parameters.count; index++) {
		parameter = wb_vector_at(&run->parameters, summary->parameters.first + index);
		if (parameter->written != 0U) {
			stored = wb_vector_at(&run->arguments, at);
			root = run->validator->validated->roots[argument];
			status = wgsl_uniform_write(run, root, *stored);
			if (status != 0)
				return status;
			at++;
		}
		argument = nodes[argument].next;
	}

	/* Succeeded: the pointers hold what the callee left. */
	return 0;
}

/* The contents one written parameter leaves: the flow, its value, what its sources give and what stays. */
static int
uniform_left(
	struct wgsl_uniform_run *run,
	const struct wgsl_uniform_parameter *parameter,
	size_t values,
	size_t contents,
	uint32_t index,
	uint32_t flow,
	uint32_t before,
	uint32_t *made)
{
	const struct wgsl_uniform_source *source;
	uint32_t held;
	uint32_t from;
	uint32_t found;
	size_t at;
	int status;

	/* The flow of the call and where the pointer points, unless the callee may leave what differs. */
	found = flow;
	if (parameter->maybe != 0U)
		found = WGSL_UNIFORM_MAYBE;
	held = uniform_held(run, values + index);
	status = wgsl_uniform_either(run, found, held, &found);
	if (status != 0)
		return status;

	/* What the sources give. */
	status = wgsl_validate_steps(run->validator, parameter->sources.count);
	if (status != 0)
		return status;
	for (from = 0; from < parameter->sources.count; from++) {
		source = wb_vector_at(&run->sources, parameter->sources.first + from);
		at = values + source->parameter;
		if (source->contents != 0U)
			at = contents + source->parameter;
		held = uniform_held(run, at);
		status = wgsl_uniform_either(run, found, held, &found);
		if (status != 0)
			return status;
	}

	/* What a part written keeps. */
	status = wgsl_uniform_either(run, found, before, &found);
	if (status != 0)
		return status;
	*made = found;

	/* Succeeded: the new contents are made. */
	return 0;
}

/* The node at one place of the arguments' stack. */
static uint32_t
uniform_held(
	const struct wgsl_uniform_run *run,
	size_t at)
{
	const uint32_t *held;

	held = wb_vector_at(&run->arguments, at);

	/* Succeeded: the node there. */
	return *held;
}
