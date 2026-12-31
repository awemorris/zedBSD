/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memory of a WGSL module (11.4.1): which variable or pointer parameter
 * each expression of memory begins at (its root identifier), what each
 * function reads and writes of the module's variables and of its pointer
 * parameters, the refusal of a call that reaches one memory by two names while
 * writing to it, and the statements that write the memory of a function.
 *
 * The functions are taken in the order of names.order, so each one's lists are
 * made before a function that calls it looks at them.  A function's list of
 * the module's variables holds those of the functions it calls, sorted by the
 * number of their nodes.
 */

#include "wgsl/validate-internal.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals. */
#define MEMORY_SAME_VARIABLE	"two arguments point at the same variable, and the function writes to it"
#define MEMORY_BY_NAME		"the function also uses this variable by its name"
#define MEMORY_TOO_LARGE	"the module is too large to check"

/* The most elements of callees' lists a module may make its functions merge. */
#define MEMORY_MAX_MERGED	(4U * 1024U * 1024U)

/* A variable of the module and what a function does with it, as WGSL_MEMORY_* bits. */
struct memory_use {
	uint32_t variable;
	uint32_t bits;
};

/* The last call that passed a root, and whether one of its arguments of that root is written. */
struct memory_passed {
	uint32_t call;
	uint32_t written;
};

/* The work of the step: the lists of the functions read and of the one being read. */
struct memory_walk {
	struct wgsl_validator *validator;
	struct wb_vector lists;		/* struct memory_use: the lists of the functions, one run each */
	struct wb_vector found;		/* struct memory_use: the list of the function being read */
	struct wb_vector writes;	/* struct wgsl_write: one run for each function */
	struct wgsl_run *runs;		/* by place in names.order: a function's run of lists */
	struct wgsl_run *write_runs;	/* by place in names.order: a function's run of writes */
	uint32_t *merged;		/* by place: one more than the place of the last function that merged it */
	uint32_t *listed;		/* by node: one more than the place of the function whose found list holds the variable */
	uint32_t *slots;		/* by node: where that list holds it */
	struct memory_passed *passed;	/* by node: the last call that passed the root */
	uint32_t total;			/* how many elements of callees' lists were merged */
	uint32_t place;			/* the function being read */
};

static void memory_roots(struct wgsl_validator *validator);
static void memory_name(struct wgsl_validator *validator, uint32_t node);
static int memory_holds(const struct wgsl_checked *checked, uint32_t node);
static int memory_walk_make(struct memory_walk *walk);
static void memory_walk_release(struct memory_walk *walk);
static int memory_functions(struct memory_walk *walk);
static int memory_function(struct memory_walk *walk, uint32_t place);
static int memory_node(struct memory_walk *walk, uint32_t node);
static int memory_call(struct memory_walk *walk, uint32_t node);
static int memory_builtin(struct memory_walk *walk, uint32_t node, uint32_t number);
static int memory_declared_call(struct memory_walk *walk, uint32_t node, uint32_t function);
static int memory_merge(struct memory_walk *walk, uint32_t callee);
static int memory_argument(struct memory_walk *walk, uint32_t node, uint32_t argument, uint32_t parameter, uint32_t callee);
static uint32_t memory_search(const struct memory_walk *walk, uint32_t callee, uint32_t variable);
static int memory_access(struct memory_walk *walk, uint32_t node, uint32_t root, uint32_t bits);
static int memory_add(struct memory_walk *walk, uint32_t variable, uint32_t bits);
static int memory_close(struct memory_walk *walk, uint32_t place);
static int memory_order_writes(struct memory_walk *walk);
static int memory_compare(const void *left, const void *right);

/*
 * Finds the root of every expression of memory, what each function does with
 * the module's variables and its pointer parameters, and refuses a call that
 * reaches one memory by two names while writing to it.
 */
int
wgsl_memory_validate(
	struct wgsl_validator *validator)
{
	struct wgsl_validated *validated;
	struct memory_walk walk;
	uint32_t count;
	int status;

	/* The roots, the marks of whole memory and what the pointer parameters do, by node. */
	validated = validator->validated;
	count = validator->module->node_count;
	validated->roots = calloc(count, sizeof(*validated->roots));
	if (validated->roots == NULL)
		return ENOMEM;
	validated->wholes = calloc(count, sizeof(*validated->wholes));
	if (validated->wholes == NULL)
		return ENOMEM;
	validator->parameter_uses = calloc(count, sizeof(*validator->parameter_uses));
	if (validator->parameter_uses == NULL)
		return ENOMEM;

	/* Every expression's root, before any function is read. */
	memory_roots(validator);

	/* The functions, each after those it calls. */
	memset(&walk, 0, sizeof(walk));
	walk.validator = validator;
	status = memory_walk_make(&walk);
	if (status == 0)
		status = memory_functions(&walk);
	memory_walk_release(&walk);
	if (status != 0)
		return status;

	/* Succeeded: no call reaches one memory by two names while writing to it. */
	return 0;
}

/*
 * Whether the value of an expression of memory is loaded where it stands: a
 * reference that its parent takes a value of.
 *
 * Components taken through a pointer, "p.xy", load what p points at without
 * being a reference; the caller handles them where it looks at the ACCESS.
 */
int
wgsl_memory_loaded(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_type *found;

	/* Only a reference that is taken as a type is loaded. */
	if (checked->node_uses[node] == 0U)
		return 0;
	found = wgsl_type_at(&checked->types, checked->node_types[node]);
	if (found->kind != WGSL_TYPE_REFERENCE)
		return 0;

	/* Succeeded: it is loaded. */
	return 1;
}

/* Finds the root and whether it is the whole of it, for every node; parts and lets come before their users. */
static void
memory_roots(
	struct wgsl_validator *validator)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	uint32_t *roots;
	uint8_t *wholes;
	uint32_t node;
	uint32_t part;

	/* One pass in the order of the numbers. */
	checked = validator->checked;
	nodes = validator->module->nodes;
	roots = validator->validated->roots;
	wholes = validator->validated->wholes;
	for (node = 1U; node < validator->module->node_count; node++) {
		/* A name, & and *, a part and a let take their root from what they name or take it from. */
		switch (nodes[node].kind) {
		case WGSL_NODE_NAME:
			memory_name(validator, node);
			break;
		case WGSL_NODE_UNARY:
			/* & and * name the same memory. */
			if (nodes[node].detail != WGSL_TOKEN_STAR && nodes[node].detail != WGSL_TOKEN_AND)
				break;
			part = nodes[node].a;
			roots[node] = roots[part];
			wholes[node] = wholes[part];
			break;
		case WGSL_NODE_INDEX:
		case WGSL_NODE_ACCESS:
			/* A part of memory is not the whole of it; a part of a value is no memory. */
			found = wgsl_type_at(&checked->types, checked->node_types[node]);
			if (found->kind == WGSL_TYPE_REFERENCE)
				roots[node] = roots[nodes[node].a];
			break;
		case WGSL_NODE_LET:
			/* A let of a pointer is another name of its value. */
			found = wgsl_type_at(&checked->types, checked->node_types[node]);
			if (found->kind != WGSL_TYPE_POINTER)
				break;
			part = nodes[node].c;
			roots[node] = roots[part];
			wholes[node] = wholes[part];
			break;
		default:
			break;
		}
	}
}

/* The root of a name: that of the variable, the parameter or the let it denotes. */
static void
memory_name(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t *roots;
	uint8_t *wholes;
	uint32_t target;
	int holds;

	/* A predeclared name is no memory. */
	target = validator->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		return;

	/* Only a name of memory or of a handle has a root. */
	holds = memory_holds(validator->checked, node);
	if (holds == 0)
		return;

	/* A variable or a parameter is its own root, and all of it; a let is as its value. */
	nodes = validator->module->nodes;
	roots = validator->validated->roots;
	wholes = validator->validated->wholes;
	switch (nodes[target].kind) {
	case WGSL_NODE_VAR:
	case WGSL_NODE_PARAMETER:
		roots[node] = target;
		wholes[node] = 1U;
		break;
	case WGSL_NODE_LET:
		roots[node] = roots[target];
		wholes[node] = wholes[target];
		break;
	default:
		break;
	}
}

/* Whether a node is memory or a handle: a reference, a pointer, a texture or a sampler. */
static int
memory_holds(
	const struct wgsl_checked *checked,
	uint32_t node)
{
	const struct wgsl_type *found;

	/* The kinds from the pointer to the external texture are these. */
	found = wgsl_type_at(&checked->types, checked->node_types[node]);
	if (found->kind < WGSL_TYPE_POINTER)
		return 0;

	/* Succeeded: it is one of them. */
	return 1;
}

/* Makes the arrays of the walk; memory_walk_release frees what there is of them. */
static int
memory_walk_make(
	struct memory_walk *walk)
{
	size_t nodes;
	size_t places;

	/* One more than the places, so that a module of none still has them. */
	nodes = walk->validator->module->node_count;
	places = (size_t)walk->validator->checked->names.order_count + 1U;
	wb_vector_init(&walk->lists, sizeof(struct memory_use));
	wb_vector_init(&walk->found, sizeof(struct memory_use));
	wb_vector_init(&walk->writes, sizeof(struct wgsl_write));

	/* The runs and the marks by place. */
	walk->runs = calloc(places, sizeof(*walk->runs));
	if (walk->runs == NULL)
		return ENOMEM;
	walk->write_runs = calloc(places, sizeof(*walk->write_runs));
	if (walk->write_runs == NULL)
		return ENOMEM;
	walk->merged = calloc(places, sizeof(*walk->merged));
	if (walk->merged == NULL)
		return ENOMEM;

	/* The marks by node. */
	walk->listed = calloc(nodes, sizeof(*walk->listed));
	if (walk->listed == NULL)
		return ENOMEM;
	walk->slots = calloc(nodes, sizeof(*walk->slots));
	if (walk->slots == NULL)
		return ENOMEM;
	walk->passed = calloc(nodes, sizeof(*walk->passed));
	if (walk->passed == NULL)
		return ENOMEM;

	/* Succeeded: the walk may start. */
	return 0;
}

/* Frees the arrays of the walk. */
static void
memory_walk_release(
	struct memory_walk *walk)
{
	/* The lists and then the arrays; a NULL one is nothing. */
	wb_vector_release(&walk->lists);
	wb_vector_release(&walk->found);
	wb_vector_release(&walk->writes);
	free(walk->runs);
	free(walk->write_runs);
	free(walk->merged);
	free(walk->listed);
	free(walk->slots);
	free(walk->passed);
}

/* Reads every function in the order of names.order, then puts the writes in the order of the source. */
static int
memory_functions(
	struct memory_walk *walk)
{
	const struct wgsl_declared *order;
	uint32_t count;
	uint32_t place;
	int status;

	/* Each function, after all the functions it calls. */
	order = walk->validator->checked->names.order;
	count = walk->validator->checked->names.order_count;
	for (place = 0; place < count; place++) {
		if (walk->validator->module->nodes[order[place].node].kind != WGSL_NODE_FUNCTION)
			continue;
		status = memory_function(walk, place);
		if (status != 0)
			return status;
	}

	/* The writes of the whole module, by node. */
	status = memory_order_writes(walk);
	if (status != 0)
		return status;

	/* Succeeded: every function is read. */
	return 0;
}

/* Reads the nodes of one function in the order of their numbers and closes its lists. */
static int
memory_function(
	struct memory_walk *walk,
	uint32_t place)
{
	const struct wgsl_declared *declared;
	uint32_t node;
	int status;

	/* The lists of this function begin empty. */
	walk->place = place;
	wb_vector_clear(&walk->found);
	walk->write_runs[place].first = (uint32_t)walk->writes.count;

	/* What each node reads and writes. */
	declared = &walk->validator->checked->names.order[place];
	for (node = declared->start; node <= declared->node; node++) {
		status = memory_node(walk, node);
		if (status != 0)
			return status;
	}
	walk->write_runs[place].count = (uint32_t)walk->writes.count - walk->write_runs[place].first;

	/* The list of the module's variables is kept for the callers. */
	status = memory_close(walk, place);
	if (status != 0)
		return status;

	/* Succeeded: the function is read. */
	return 0;
}

/* Notes what one node reads and writes of memory. */
static int
memory_node(
	struct memory_walk *walk,
	uint32_t node)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	const uint32_t *roots;
	uint32_t part;
	uint32_t bits;
	int loaded;
	int status;

	/* The statements that write, the calls, and components taken through a pointer. */
	checked = walk->validator->checked;
	nodes = walk->validator->module->nodes;
	roots = walk->validator->validated->roots;
	status = 0;
	switch (nodes[node].kind) {
	case WGSL_NODE_ASSIGN:
		/* "_ = e" writes nothing; a compound assignment reads what it writes. */
		if (nodes[node].a == 0U)
			break;
		bits = WGSL_MEMORY_WRITTEN;
		if (nodes[node].detail != WGSL_TOKEN_ASSIGN)
			bits = WGSL_MEMORY_READ | WGSL_MEMORY_WRITTEN;
		status = memory_access(walk, node, roots[nodes[node].a], bits);
		break;
	case WGSL_NODE_STEP:
		status = memory_access(walk, node, roots[nodes[node].a], WGSL_MEMORY_READ | WGSL_MEMORY_WRITTEN);
		break;
	case WGSL_NODE_CALL:
		status = memory_call(walk, node);
		break;
	case WGSL_NODE_ACCESS:
		/* "p.xy" loads the vector p points at without being a reference. */
		part = nodes[node].a;
		found = wgsl_type_at(&checked->types, checked->node_types[part]);
		if (found->kind != WGSL_TYPE_POINTER)
			break;
		found = wgsl_type_at(&checked->types, checked->node_types[node]);
		if (found->kind != WGSL_TYPE_REFERENCE)
			status = memory_access(walk, node, roots[part], WGSL_MEMORY_READ);
		break;
	default:
		break;
	}
	if (status != 0)
		return status;

	/* A reference that is loaded is read. */
	loaded = wgsl_memory_loaded(checked, node);
	if (loaded != 0) {
		status = memory_access(walk, node, roots[node], WGSL_MEMORY_READ);
		if (status != 0)
			return status;
	}

	/* Succeeded: the node is noted. */
	return 0;
}

/* A call: a built-in function on an atomic or a workgroup pointer, or a function of the module. */
static int
memory_call(
	struct memory_walk *walk,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t target;
	uint32_t callee;
	int status;

	/* What is called. */
	nodes = walk->validator->module->nodes;
	callee = nodes[node].a;
	target = walk->validator->checked->names.targets[callee];
	status = 0;
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		status = memory_builtin(walk, node, target & ~WGSL_TARGET_PREDECLARED);
	else if (nodes[target].kind == WGSL_NODE_FUNCTION)
		status = memory_declared_call(walk, node, target);
	if (status != 0)
		return status;

	/* Succeeded: the call is noted. */
	return 0;
}

/*
 * The built-in functions that reach memory through their first argument, a
 * pointer; arrayLength reads none of the memory, and the others take no
 * pointer.
 */
static int
memory_builtin(
	struct memory_walk *walk,
	uint32_t node,
	uint32_t number)
{
	uint32_t argument;
	uint32_t bits;
	int status;

	/* What the function does with the memory. */
	bits = 0;
	if (number == WGSL_NAME_ATOMIC_LOAD || number == WGSL_NAME_WORKGROUP_UNIFORM_LOAD)
		bits = WGSL_MEMORY_READ;
	else if (number == WGSL_NAME_ATOMIC_STORE || number == WGSL_NAME_ATOMIC_STORE_MIN || number == WGSL_NAME_ATOMIC_STORE_MAX)
		bits = WGSL_MEMORY_WRITTEN;
	else if (number > WGSL_NAME_ATOMIC_STORE && number <= WGSL_NAME_ATOMIC_COMPARE_EXCHANGE_WEAK)
		bits = WGSL_MEMORY_READ | WGSL_MEMORY_WRITTEN;
	if (bits == 0U)
		return 0;

	/* The first argument is the pointer. */
	argument = walk->validator->module->nodes[node].b;
	status = memory_access(walk, node, walk->validator->validated->roots[argument], bits);
	if (status != 0)
		return status;

	/* Succeeded: the memory of the pointer is noted. */
	return 0;
}

/*
 * A call of a function of the module: its variables are the caller's too, and
 * each pointer argument is read or written as its parameter is, unless the
 * memory is reached by another name as well.
 */
static int
memory_declared_call(
	struct memory_walk *walk,
	uint32_t node,
	uint32_t function)
{
	const struct wgsl_node *nodes;
	uint32_t callee;
	uint32_t argument;
	uint32_t parameter;
	int status;

	/* The callee's variables of the module. */
	nodes = walk->validator->module->nodes;
	callee = walk->validator->validated->positions[function] - 1U;
	status = memory_merge(walk, callee);
	if (status != 0)
		return status;

	/* Each argument of a pointer, in order. */
	parameter = nodes[function].a;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		status = memory_argument(walk, node, argument, parameter, callee);
		if (status != 0)
			return status;
		parameter = nodes[parameter].next;
	}

	/* Succeeded: the call reaches no memory by two names while writing to it. */
	return 0;
}

/* Adds the list of a callee to that of the function being read, once for each callee. */
static int
memory_merge(
	struct memory_walk *walk,
	uint32_t callee)
{
	const struct wgsl_run *run;
	const struct memory_use *use;
	uint32_t index;
	uint32_t variable;
	uint32_t bits;
	int status;

	/* A callee merged already adds nothing. */
	if (walk->merged[callee] == walk->place + 1U)
		return 0;
	walk->merged[callee] = walk->place + 1U;

	/* A module whose lists grow too long as they are passed up is refused. */
	run = &walk->runs[callee];
	if (run->count > MEMORY_MAX_MERGED - walk->total) {
		status = wgsl_validate_refuse(walk->validator, walk->validator->module->root, MEMORY_TOO_LARGE);
		return status;
	}
	walk->total += run->count;
	status = wgsl_validate_steps(walk->validator, run->count);
	if (status != 0)
		return status;

	/* Each variable of the callee; the list is read by index as the found list grows. */
	for (index = 0; index < run->count; index++) {
		use = wb_vector_at(&walk->lists, run->first + index);
		variable = use->variable;
		bits = use->bits;
		status = memory_add(walk, variable, bits);
		if (status != 0)
			return status;
	}

	/* Succeeded: the callee's variables are the function's too. */
	return 0;
}

/*
 * Notes what one pointer argument of a call does, and refuses it when the
 * callee writes to memory it reaches by another name, or reaches by another
 * name what it writes to.
 */
static int
memory_argument(
	struct memory_walk *walk,
	uint32_t node,
	uint32_t argument,
	uint32_t parameter,
	uint32_t callee)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	struct memory_passed *passed;
	uint32_t root;
	uint32_t bits;
	uint32_t held;
	uint32_t written;
	int status;

	/* Only a pointer reaches memory of the caller. */
	checked = walk->validator->checked;
	nodes = walk->validator->module->nodes;
	found = wgsl_type_at(&checked->types, checked->node_types[parameter]);
	if (found->kind != WGSL_TYPE_POINTER)
		return 0;
	root = walk->validator->validated->roots[argument];
	bits = walk->validator->parameter_uses[parameter];
	written = bits & WGSL_MEMORY_WRITTEN;

	/* Two arguments of one root may not be passed when either is written. */
	passed = &walk->passed[root];
	if (passed->call == node) {
		if (written != 0U || passed->written != 0U) {
			status = wgsl_validate_refuse(walk->validator, argument, MEMORY_SAME_VARIABLE);
			return status;
		}
	} else {
		passed->call = node;
		passed->written = written;
	}

	/* A variable of the module the callee also uses by its name. */
	if (nodes[root].kind == WGSL_NODE_VAR && walk->validator->validated->positions[root] != 0U) {
		held = memory_search(walk, callee, root);
		if ((written != 0U && held != 0U) ||
		    ((bits & WGSL_MEMORY_READ) != 0U && (held & WGSL_MEMORY_WRITTEN) != 0U)) {
			status = wgsl_validate_refuse(walk->validator, argument, MEMORY_BY_NAME);
			return status;
		}
	}

	/* The argument's memory is used as the parameter is. */
	status = memory_access(walk, node, root, bits);
	if (status != 0)
		return status;

	/* Succeeded: the argument is noted. */
	return 0;
}

/* What a callee does with a variable of the module by its name, 0 when nothing; its list is sorted. */
static uint32_t
memory_search(
	const struct memory_walk *walk,
	uint32_t callee,
	uint32_t variable)
{
	const struct wgsl_run *run;
	const struct memory_use *use;
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* The callee's run, halved until the variable is found. */
	run = &walk->runs[callee];
	low = run->first;
	high = run->first + run->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		use = wb_vector_at(&walk->lists, middle);
		if (use->variable == variable)
			return use->bits;
		if (use->variable < variable)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Succeeded: the callee does not use the variable. */
	return 0;
}

/*
 * Notes that the function being read reads or writes, at a node, the memory of
 * a root: a variable of the module goes to its list, a pointer parameter is
 * marked, and a write of the memory of a function is listed.
 */
static int
memory_access(
	struct memory_walk *walk,
	uint32_t node,
	uint32_t root,
	uint32_t bits)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	struct wgsl_write write;
	int status;

	/* No memory, or memory left alone. */
	if (root == 0U || bits == 0U)
		return 0;

	/* A parameter: only a pointer reaches memory, and only that of the function space is written here. */
	checked = walk->validator->checked;
	nodes = walk->validator->module->nodes;
	if (nodes[root].kind == WGSL_NODE_PARAMETER) {
		found = wgsl_type_at(&checked->types, checked->node_types[root]);
		if (found->kind != WGSL_TYPE_POINTER)
			return 0;
		walk->validator->parameter_uses[root] |= (uint8_t)bits;
		if (found->count != (uint32_t)WGSL_SPACE_FUNCTION)
			return 0;
	} else if (walk->validator->validated->positions[root] != 0U) {
		status = memory_add(walk, root, bits);
		return status;
	}

	/* A variable or a pointer parameter of the function: the writes are listed. */
	if ((bits & WGSL_MEMORY_WRITTEN) == 0U)
		return 0;
	write.node = node;
	write.root = root;
	status = wb_vector_push(&walk->writes, &write);
	if (status != 0)
		return status;

	/* Succeeded: the write is listed. */
	return 0;
}

/* Adds what a function does with a variable of the module to its list, once for each variable. */
static int
memory_add(
	struct memory_walk *walk,
	uint32_t variable,
	uint32_t bits)
{
	struct memory_use *held;
	struct memory_use use;
	int status;

	/* A variable already in the list takes the new bits. */
	if (walk->listed[variable] == walk->place + 1U) {
		held = wb_vector_at(&walk->found, walk->slots[variable]);
		held->bits |= bits;
		return 0;
	}

	/* A new one is added. */
	use.variable = variable;
	use.bits = bits;
	walk->listed[variable] = walk->place + 1U;
	walk->slots[variable] = (uint32_t)walk->found.count;
	status = wb_vector_push(&walk->found, &use);
	if (status != 0)
		return status;

	/* Succeeded: the variable is in the list. */
	return 0;
}

/* Sorts the list of the function read and puts it after the others. */
static int
memory_close(
	struct memory_walk *walk,
	uint32_t place)
{
	const struct memory_use *use;
	size_t index;
	int status;

	/* Sorted by variable, so that a caller can search it. */
	if (walk->found.count > 1U)
		qsort(walk->found.items, walk->found.count, sizeof(struct memory_use), memory_compare);

	/* The run follows those of the functions read before. */
	walk->runs[place].first = (uint32_t)walk->lists.count;
	walk->runs[place].count = (uint32_t)walk->found.count;
	for (index = 0; index < walk->found.count; index++) {
		use = wb_vector_at(&walk->found, index);
		status = wb_vector_push(&walk->lists, use);
		if (status != 0)
			return status;
	}

	/* Succeeded: the function's list is kept. */
	return 0;
}

/* Lists the writes of the functions in the order of the source, so that they go by node. */
static int
memory_order_writes(
	struct memory_walk *walk)
{
	const struct wgsl_module *module;
	const struct wgsl_node *nodes;
	const struct wgsl_run *run;
	struct wgsl_validated *validated;
	uint32_t node;
	uint32_t index;
	int status;

	/* The declarations of the module are in the order of the source. */
	validated = walk->validator->validated;
	module = walk->validator->module;
	nodes = module->nodes;
	for (node = nodes[module->root].b; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_FUNCTION)
			continue;
		run = &walk->write_runs[validated->positions[node] - 1U];
		for (index = 0; index < run->count; index++) {
			status = wb_vector_push(&validated->writes, wb_vector_at(&walk->writes, run->first + index));
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: the writes go by node. */
	return 0;
}

/* Orders two uses of variables by the number of their nodes. */
static int
memory_compare(
	const void *left,
	const void *right)
{
	const struct memory_use *first;
	const struct memory_use *second;

	/* A list holds each variable once. */
	first = left;
	second = right;
	if (first->variable < second->variable)
		return -1;

	/* Succeeded: the second is before the first. */
	return 1;
}
