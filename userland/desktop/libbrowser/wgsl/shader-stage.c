/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the shader stage of a WGSL entry point may not use: the built-in
 * functions of one stage only (17.6 to 17.8, 17.11), discard (9.4.11), the
 * workgroup address space and writable storage (14.3), and a call of an entry
 * point from anywhere (11.4).
 *
 * The functions are taken in the order of names.order, so a function is done
 * before any that calls it.  For each one and each stage the first use the
 * stage may not make is kept, where it is written, whether in the function or
 * in one it calls; a statement that is never run counts too.  An entry point
 * is then refused at the use its own stage kept.
 */

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <stdlib.h>

/* The texts of the refusals. */
#define STAGE_ENTRY_CALLED	"an entry point cannot be called"
#define STAGE_FRAGMENT_ONLY	"this function can only be used by a fragment shader"
#define STAGE_DISCARD_ONLY	"a discard can only be used by a fragment shader"
#define STAGE_COMPUTE_ONLY	"this function can only be used by a compute shader"
#define STAGE_WORKGROUP_ONLY	"a workgroup variable can only be used by a compute shader"
#define STAGE_ATOMIC_VERTEX	"an atomic function cannot be used by a vertex shader"
#define STAGE_BUFFER_VERTEX	"a storage buffer that can be written cannot be used by a vertex shader"
#define STAGE_TEXTURE_VERTEX	"a storage texture that can be written cannot be used by a vertex shader"

/* The bits of the stages a reason forbids. */
#define STAGE_VERTEX_BIT	(1U << WGSL_SHADER_VERTEX)
#define STAGE_FRAGMENT_BIT	(1U << WGSL_SHADER_FRAGMENT)
#define STAGE_COMPUTE_BIT	(1U << WGSL_SHADER_COMPUTE)

/* Why a use is forbidden to some stages; NONE is a use every stage may make. */
enum stage_reason {
	STAGE_REASON_NONE,
	STAGE_REASON_FRAGMENT_FUNCTION,
	STAGE_REASON_DISCARD,
	STAGE_REASON_COMPUTE_FUNCTION,
	STAGE_REASON_WORKGROUP,
	STAGE_REASON_ATOMIC,
	STAGE_REASON_STORAGE_BUFFER,
	STAGE_REASON_STORAGE_TEXTURE,
	STAGE_REASON_COUNT
};

/* What a reason forbids: the stages, as their bits, and what a shader of one is told. */
struct stage_rule {
	uint32_t stages;
	const char *text;
};

/* For each stage, the first use of one function it may not make: the node of the use and why, or no reason. */
struct stage_uses {
	uint32_t node[WGSL_SHADER_COUNT];
	uint8_t reason[WGSL_SHADER_COUNT];
};

/* The rules by reason. */
static const struct stage_rule stage_rules[STAGE_REASON_COUNT] = {
	{ 0U, "" },
	{ STAGE_VERTEX_BIT | STAGE_COMPUTE_BIT, STAGE_FRAGMENT_ONLY },
	{ STAGE_VERTEX_BIT | STAGE_COMPUTE_BIT, STAGE_DISCARD_ONLY },
	{ STAGE_VERTEX_BIT | STAGE_FRAGMENT_BIT, STAGE_COMPUTE_ONLY },
	{ STAGE_VERTEX_BIT | STAGE_FRAGMENT_BIT, STAGE_WORKGROUP_ONLY },
	{ STAGE_VERTEX_BIT, STAGE_ATOMIC_VERTEX },
	{ STAGE_VERTEX_BIT, STAGE_BUFFER_VERTEX },
	{ STAGE_VERTEX_BIT, STAGE_TEXTURE_VERTEX }
};

static int stage_run(struct wgsl_validator *validator, struct stage_uses *uses, const uint8_t *entries);
static int stage_function(struct wgsl_validator *validator, uint32_t place, struct stage_uses *uses, const uint8_t *entries);
static int stage_name(struct wgsl_validator *validator, uint32_t node, struct stage_uses *uses, uint32_t place, const uint8_t *entries);
static enum stage_reason stage_builtin(uint32_t number);
static enum stage_reason stage_variable(const struct wgsl_validator *validator, uint32_t variable);
static void stage_note(struct stage_uses *found, uint32_t node, enum stage_reason reason);
static void stage_inherit(struct stage_uses *found, const struct stage_uses *callee);

/*
 * Refuses a call of an entry point, and an entry point whose stage may not
 * make a use it reaches.  The positions of the declarations must be noted
 * (uses.c).
 */
int
wgsl_stage_validate(
	struct wgsl_validator *validator)
{
	const struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	struct stage_uses *uses;
	uint8_t *entries;
	uint32_t count;
	size_t index;
	int status;

	/* By place: the uses a stage may not make, and whether the declaration is an entry point. */
	validated = validator->validated;
	count = validator->checked->names.order_count;
	uses = calloc((size_t)count + 1U, sizeof(*uses));
	if (uses == NULL)
		return ENOMEM;
	entries = calloc((size_t)count + 1U, sizeof(*entries));
	if (entries == NULL) {
		free(uses);
		return ENOMEM;
	}

	/* Marks the entry points. */
	for (index = 0; index < validated->entries.count; index++) {
		entry = wb_vector_at(&validated->entries, index);
		entries[validated->positions[entry->function] - 1U] = 1;
	}

	/* Works out the uses of every function and judges the entry points by them. */
	status = stage_run(validator, uses, entries);
	free(uses);
	free(entries);
	if (status != 0)
		return status;

	/* Succeeded: each entry point uses only what its stage may. */
	return 0;
}

/* Takes the functions in order, then refuses the first entry point that uses what its stage may not. */
static int
stage_run(
	struct wgsl_validator *validator,
	struct stage_uses *uses,
	const uint8_t *entries)
{
	const struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	const struct stage_uses *found;
	const struct wgsl_declared *order;
	uint32_t place;
	uint32_t count;
	size_t index;
	int status;

	/* Each function, after all the functions it calls. */
	order = validator->checked->names.order;
	count = validator->checked->names.order_count;
	for (place = 0; place < count; place++) {
		if (validator->module->nodes[order[place].node].kind != WGSL_NODE_FUNCTION)
			continue;
		status = stage_function(validator, place, uses, entries);
		if (status != 0)
			return status;
	}

	/* The entry points in the order of the source. */
	validated = validator->validated;
	for (index = 0; index < validated->entries.count; index++) {
		entry = wb_vector_at(&validated->entries, index);
		found = &uses[validated->positions[entry->function] - 1U];
		if (found->reason[entry->shader] == STAGE_REASON_NONE)
			continue;
		status = wgsl_validate_refuse(validator, found->node[entry->shader], stage_rules[found->reason[entry->shader]].text);
		return status;
	}

	/* Succeeded: every entry point may run its shader. */
	return 0;
}

/* Keeps, for each stage, the first use in one function that the stage may not make. */
static int
stage_function(
	struct wgsl_validator *validator,
	uint32_t place,
	struct stage_uses *uses,
	const uint8_t *entries)
{
	const struct wgsl_declared *declared;
	uint32_t node;
	uint32_t kind;
	int status;

	/* The nodes are numbered in the order of the source, so the first use met is the first written. */
	declared = &validator->checked->names.order[place];
	for (node = declared->start; node <= declared->node; node++) {
		kind = validator->module->nodes[node].kind;
		if (kind == WGSL_NODE_DISCARD) {
			stage_note(&uses[place], node, STAGE_REASON_DISCARD);
		} else if (kind == WGSL_NODE_NAME) {
			status = stage_name(validator, node, uses, place, entries);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: the function's uses are known. */
	return 0;
}

/*
 * Notes what one name of a function uses: a built-in function, a module's
 * variable, or a function it calls, whose uses it takes over.  A function's
 * name can only be the callee of a call.
 */
static int
stage_name(
	struct wgsl_validator *validator,
	uint32_t node,
	struct stage_uses *uses,
	uint32_t place,
	const uint8_t *entries)
{
	const struct wgsl_node *nodes;
	enum stage_reason reason;
	uint32_t target;
	uint32_t found;
	int status;

	/* A predeclared object may be a built-in function. */
	target = validator->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		reason = stage_builtin(target & ~WGSL_TARGET_PREDECLARED);
		stage_note(&uses[place], node, reason);
		return 0;
	}

	/* A declaration inside a function is of no interest. */
	found = validator->validated->positions[target];
	if (found == 0U)
		return 0;

	/* A variable of the module. */
	nodes = validator->module->nodes;
	if (nodes[target].kind == WGSL_NODE_VAR) {
		reason = stage_variable(validator, target);
		stage_note(&uses[place], node, reason);
		return 0;
	}

	/* Anything else but a function is used by every stage. */
	if (nodes[target].kind != WGSL_NODE_FUNCTION)
		return 0;

	/* No shader may call an entry point, run or not. */
	if (entries[found - 1U] != 0U) {
		status = wgsl_validate_refuse(validator, node, STAGE_ENTRY_CALLED);
		return status;
	}

	/* What the callee may not be used by, neither may its caller. */
	stage_inherit(&uses[place], &uses[found - 1U]);

	/* Succeeded: the callee's uses are this function's too. */
	return 0;
}

/* Why a predeclared object is forbidden to some stages; NONE for what every stage may name. */
static enum stage_reason
stage_builtin(
	uint32_t number)
{
	/* The derivatives need the neighbors of a fragment. */
	if (number >= WGSL_NAME_DPDX && number <= WGSL_NAME_FWIDTH_FINE)
		return STAGE_REASON_FRAGMENT_FUNCTION;

	/* So do the samplings that work out their level from derivatives. */
	if (number == WGSL_NAME_TEXTURE_SAMPLE ||
	    number == WGSL_NAME_TEXTURE_SAMPLE_BIAS ||
	    number == WGSL_NAME_TEXTURE_SAMPLE_COMPARE)
		return STAGE_REASON_FRAGMENT_FUNCTION;

	/* The barriers and the load of a workgroup value. */
	if (number >= WGSL_NAME_STORAGE_BARRIER && number <= WGSL_NAME_WORKGROUP_UNIFORM_LOAD)
		return STAGE_REASON_COMPUTE_FUNCTION;

	/* The atomic functions. */
	if (number >= WGSL_NAME_ATOMIC_LOAD && number <= WGSL_NAME_ATOMIC_COMPARE_EXCHANGE_WEAK)
		return STAGE_REASON_ATOMIC;

	/* Succeeded: every stage may use it. */
	return STAGE_REASON_NONE;
}

/* Why a module's variable is forbidden to some stages, from its space, its access and what it holds. */
static enum stage_reason
stage_variable(
	const struct wgsl_validator *validator,
	uint32_t variable)
{
	const struct wgsl_type *reference;
	const struct wgsl_type *store;

	/* A variable's type is the reference to its memory. */
	reference = wgsl_type_at(&validator->checked->types, validator->checked->node_types[variable]);
	if (reference->count == WGSL_SPACE_WORKGROUP)
		return STAGE_REASON_WORKGROUP;

	/* A storage buffer that may be written. */
	if (reference->count == WGSL_SPACE_STORAGE && reference->detail == WGSL_ACCESS_READ_WRITE)
		return STAGE_REASON_STORAGE_BUFFER;

	/* A storage texture that may be written; its access is kept in its own type. */
	if (reference->count == WGSL_SPACE_HANDLE) {
		store = wgsl_type_at(&validator->checked->types, reference->element);
		if (store->kind == WGSL_TYPE_TEXTURE_STORAGE && store->count != WGSL_ACCESS_READ)
			return STAGE_REASON_STORAGE_TEXTURE;
	}

	/* Succeeded: every stage may use it. */
	return STAGE_REASON_NONE;
}

/* Keeps a use for each stage its reason forbids and that has none yet. */
static void
stage_note(
	struct stage_uses *found,
	uint32_t node,
	enum stage_reason reason)
{
	uint32_t shader;

	/* The stages the reason forbids keep their first use. */
	for (shader = 0; shader < WGSL_SHADER_COUNT; shader++) {
		if ((stage_rules[reason].stages & (1U << shader)) == 0U)
			continue;
		if (found->reason[shader] != STAGE_REASON_NONE)
			continue;
		found->node[shader] = node;
		found->reason[shader] = (uint8_t)reason;
	}
}

/* Takes a callee's uses for the stages that have none yet; they point at where they were written. */
static void
stage_inherit(
	struct stage_uses *found,
	const struct stage_uses *callee)
{
	uint32_t shader;

	/* Each stage takes what it lacks. */
	for (shader = 0; shader < WGSL_SHADER_COUNT; shader++) {
		if (found->reason[shader] != STAGE_REASON_NONE)
			continue;
		found->node[shader] = callee->node[shader];
		found->reason[shader] = callee->reason[shader];
	}
}
