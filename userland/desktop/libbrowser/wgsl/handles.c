/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures and samplers a WGSL module uses together: for each function,
 * the pairs its texture functions are called with, and those of the functions
 * it calls with their parameters replaced by what is passed to them.  A side
 * of a pair is a variable of the module or a parameter of the function, and
 * for an entry point, which takes no handle, a variable.
 */

#include "wgsl/validate-internal.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <stdlib.h>

/* The text of the refusal. */
#define HANDLES_TOO_MANY	"the function uses too many pairs of a texture and a sampler"

/* The most pairs one function may use, and how many more are collected before repeats are dropped. */
#define HANDLES_MAX_PAIRS	4096U

/* The work of the step: the pairs of the function being read. */
struct handles_walk {
	struct wgsl_validator *validator;
	struct wb_vector found;		/* struct wgsl_pair: the pairs of the function being read */
	uint32_t *indices;		/* by node: where a PARAMETER stands in its function's list */
	uint32_t arguments[WGSL_MAX_PARAMETERS];	/* the arguments of the call being read */
	size_t bound;			/* the count at which repeats are dropped from found */
	uint32_t function;		/* the FUNCTION node being read */
};

static int handles_functions(struct handles_walk *walk);
static void handles_parameters(struct handles_walk *walk);
static int handles_function(struct handles_walk *walk, uint32_t place);
static int handles_call(struct handles_walk *walk, uint32_t node);
static int handles_builtin(struct handles_walk *walk, uint32_t node);
static int handles_declared_call(struct handles_walk *walk, uint32_t node, uint32_t function);
static uint32_t handles_substitute(const struct handles_walk *walk, uint32_t side);
static int handles_add(struct handles_walk *walk, uint32_t texture, uint32_t sampler);
static int handles_compact(struct handles_walk *walk);
static int handles_compare(const void *left, const void *right);

/*
 * Lists the pairs of a texture and a sampler each function uses together, and
 * refuses a function that uses too many.
 */
int
wgsl_handles_validate(
	struct wgsl_validator *validator)
{
	struct handles_walk walk;
	int status;

	/* A run of pairs for each declaration; one more, so that a module of none still has them. */
	validator->validated->pair_runs = calloc((size_t)validator->checked->names.order_count + 1U, sizeof(*validator->validated->pair_runs));
	if (validator->validated->pair_runs == NULL)
		return ENOMEM;

	/* Where each parameter stands among those of its function. */
	walk.validator = validator;
	walk.indices = calloc(validator->module->node_count, sizeof(*walk.indices));
	if (walk.indices == NULL)
		return ENOMEM;
	wb_vector_init(&walk.found, sizeof(struct wgsl_pair));

	/* The functions, each after those it calls. */
	handles_parameters(&walk);
	status = handles_functions(&walk);
	wb_vector_release(&walk.found);
	free(walk.indices);
	if (status != 0)
		return status;

	/* Succeeded: every function's pairs are listed. */
	return 0;
}

/*
 * Gives the pairs of an entry point's shader, both sides of each a variable of
 * the module; NULL with a count of 0 when it has none.  The pairs stay good as
 * long as the result does.
 */
const struct wgsl_pair *
wgsl_entry_pairs(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	uint32_t *count)
{
	const struct wgsl_run *run;

	/* The entry point's run of the pairs. */
	run = &validated->pair_runs[validated->positions[entry->function] - 1U];
	*count = run->count;
	if (run->count == 0U)
		return NULL;

	/* Succeeded: the run of the entry point. */
	return wb_vector_at(&validated->pairs, run->first);
}

/* Notes where each parameter of each function stands. */
static void
handles_parameters(
	struct handles_walk *walk)
{
	const struct wgsl_module *module;
	const struct wgsl_node *nodes;
	uint32_t node;
	uint32_t parameter;
	uint32_t index;

	/* The parameters of each function are a list. */
	module = walk->validator->module;
	nodes = module->nodes;
	for (node = nodes[module->root].b; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_FUNCTION)
			continue;
		index = 0;
		for (parameter = nodes[node].a; parameter != 0U; parameter = nodes[parameter].next) {
			walk->indices[parameter] = index;
			index++;
		}
	}
}

/* Reads every function in the order of names.order. */
static int
handles_functions(
	struct handles_walk *walk)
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
		status = handles_function(walk, place);
		if (status != 0)
			return status;
	}

	/* Succeeded: every function is read. */
	return 0;
}

/* Collects the pairs of one function and puts them, each once, after those of the functions before. */
static int
handles_function(
	struct handles_walk *walk,
	uint32_t place)
{
	const struct wgsl_declared *declared;
	struct wgsl_validated *validated;
	struct wgsl_run *run;
	uint32_t node;
	size_t index;
	int status;

	/* The pairs of this function begin empty. */
	declared = &walk->validator->checked->names.order[place];
	walk->function = declared->node;
	walk->bound = HANDLES_MAX_PAIRS * 2U;
	wb_vector_clear(&walk->found);

	/* Every call of the function may use a pair. */
	for (node = declared->start; node <= declared->node; node++) {
		if (walk->validator->module->nodes[node].kind != WGSL_NODE_CALL)
			continue;
		status = handles_call(walk, node);
		if (status != 0)
			return status;
	}

	/* Each pair stays once, and there may not be too many of them. */
	status = handles_compact(walk);
	if (status != 0)
		return status;

	/* The function's run follows those of the functions read before. */
	validated = walk->validator->validated;
	run = &validated->pair_runs[place];
	run->first = (uint32_t)validated->pairs.count;
	run->count = (uint32_t)walk->found.count;
	for (index = 0; index < walk->found.count; index++) {
		status = wb_vector_push(&validated->pairs, wb_vector_at(&walk->found, index));
		if (status != 0)
			return status;
	}

	/* Succeeded: the function's pairs are listed. */
	return 0;
}

/* A call of a texture function or of a function of the module may use pairs. */
static int
handles_call(
	struct handles_walk *walk,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t target;
	uint32_t number;
	int status;

	/* What is called. */
	nodes = walk->validator->module->nodes;
	target = walk->validator->checked->names.targets[nodes[node].a];
	status = 0;
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		number = target & ~WGSL_TARGET_PREDECLARED;
		if (number >= WGSL_NAME_TEXTURE_DIMENSIONS && number <= WGSL_NAME_TEXTURE_STORE)
			status = handles_builtin(walk, node);
	} else if (nodes[target].kind == WGSL_NODE_FUNCTION) {
		status = handles_declared_call(walk, node, target);
	}
	if (status != 0)
		return status;

	/* Succeeded: the call's pairs are collected. */
	return 0;
}

/* A texture function given both a texture and a sampler uses them together. */
static int
handles_builtin(
	struct handles_walk *walk,
	uint32_t node)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	const uint32_t *roots;
	uint32_t argument;
	uint32_t texture;
	uint32_t sampler;
	int status;

	/* The arguments of the two kinds are told apart by their types, not by their places. */
	checked = walk->validator->checked;
	nodes = walk->validator->module->nodes;
	roots = walk->validator->validated->roots;
	texture = 0;
	sampler = 0;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		found = wgsl_type_at(&checked->types, checked->node_types[argument]);
		if (found->kind == WGSL_TYPE_REFERENCE)
			found = wgsl_type_at(&checked->types, found->element);
		if (found->kind == WGSL_TYPE_SAMPLER || found->kind == WGSL_TYPE_SAMPLER_COMPARISON)
			sampler = roots[argument];
		else if (found->kind >= WGSL_TYPE_TEXTURE_SAMPLED && found->kind <= WGSL_TYPE_TEXTURE_EXTERNAL)
			texture = roots[argument];
	}

	/* A function without a sampler makes no pair. */
	if (texture == 0U || sampler == 0U)
		return 0;
	status = handles_add(walk, texture, sampler);
	if (status != 0)
		return status;

	/* Succeeded: the pair is collected. */
	return 0;
}

/* The callee's pairs are the caller's, its parameters being what the call passes. */
static int
handles_declared_call(
	struct handles_walk *walk,
	uint32_t node,
	uint32_t function)
{
	const struct wgsl_node *nodes;
	const struct wgsl_validated *validated;
	const struct wgsl_run *run;
	const struct wgsl_pair *pair;
	uint32_t argument;
	uint32_t count;
	uint32_t index;
	uint32_t texture;
	uint32_t sampler;
	int status;

	/* A callee without pairs adds nothing. */
	validated = walk->validator->validated;
	run = &validated->pair_runs[validated->positions[function] - 1U];
	if (run->count == 0U)
		return 0;
	status = wgsl_validate_steps(walk->validator, run->count);
	if (status != 0)
		return status;

	/* The arguments by their place; a call has no more than the parameters a function may have. */
	nodes = walk->validator->module->nodes;
	count = 0;
	for (argument = nodes[node].b; argument != 0U && count < WGSL_MAX_PARAMETERS; argument = nodes[argument].next) {
		walk->arguments[count] = argument;
		count++;
	}

	/* The run is read by index; only the function's own end adds to the list of pairs. */
	for (index = 0; index < run->count; index++) {
		pair = wb_vector_at(&validated->pairs, run->first + index);
		texture = handles_substitute(walk, pair->texture);
		sampler = handles_substitute(walk, pair->sampler);
		status = handles_add(walk, texture, sampler);
		if (status != 0)
			return status;
	}

	/* Succeeded: the callee's pairs are collected. */
	return 0;
}

/* A side that is a parameter of the callee becomes the root of the argument passed to it. */
static uint32_t
handles_substitute(
	const struct handles_walk *walk,
	uint32_t side)
{
	uint32_t argument;

	/* A variable of the module is the same for the caller. */
	if (walk->validator->module->nodes[side].kind != WGSL_NODE_PARAMETER)
		return side;
	argument = walk->arguments[walk->indices[side]];

	/* Succeeded: what was passed. */
	return walk->validator->validated->roots[argument];
}

/* Collects a pair, dropping the repeats now and then so the list stays short. */
static int
handles_add(
	struct handles_walk *walk,
	uint32_t texture,
	uint32_t sampler)
{
	struct wgsl_pair pair;
	int status;

	/* Adds the pair. */
	pair.texture = texture;
	pair.sampler = sampler;
	status = wb_vector_push(&walk->found, &pair);
	if (status != 0)
		return status;
	if (walk->found.count < walk->bound)
		return 0;

	/* The list is long enough to drop its repeats. */
	status = handles_compact(walk);
	if (status != 0)
		return status;
	walk->bound = walk->found.count + HANDLES_MAX_PAIRS;

	/* Succeeded: the pair is collected. */
	return 0;
}

/* Sorts the pairs and keeps each once; more than HANDLES_MAX_PAIRS of them are refused at the function's name. */
static int
handles_compact(
	struct handles_walk *walk)
{
	struct wgsl_pair *pairs;
	size_t index;
	size_t kept;
	int order;
	int status;

	/* A list of one has no repeats. */
	if (walk->found.count > 1U) {
		qsort(walk->found.items, walk->found.count, sizeof(struct wgsl_pair), handles_compare);
		pairs = walk->found.items;
		kept = 1U;
		for (index = 1U; index < walk->found.count; index++) {
			order = handles_compare(&pairs[kept - 1U], &pairs[index]);
			if (order == 0)
				continue;
			pairs[kept] = pairs[index];
			kept++;
		}
		walk->found.count = kept;
	}

	/* Refuses a function that uses too many. */
	if (walk->found.count > HANDLES_MAX_PAIRS) {
		status = wgsl_validate_refuse_token(walk->validator, walk->validator->module->nodes[walk->function].token, HANDLES_TOO_MANY);
		return status;
	}

	/* Succeeded: each pair is there once. */
	return 0;
}

/* Orders two pairs by their textures and then their samplers. */
static int
handles_compare(
	const void *left,
	const void *right)
{
	const struct wgsl_pair *first;
	const struct wgsl_pair *second;

	/* The texture decides first. */
	first = left;
	second = right;
	if (first->texture < second->texture)
		return -1;
	if (first->texture > second->texture)
		return 1;

	/* Then the sampler. */
	if (first->sampler < second->sampler)
		return -1;
	if (first->sampler > second->sampler)
		return 1;

	/* Succeeded: the pairs are one. */
	return 0;
}
