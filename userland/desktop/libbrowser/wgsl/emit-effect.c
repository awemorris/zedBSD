/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What each expression and statement of a shader does beside giving a value:
 * calls a function of the module, writes memory outside of values, reads a
 * texture or waits for the workgroup.  The translation asks this where it
 * must not evaluate what the shader would not evaluate, such as the right
 * side of && and ||.
 *
 * One walk over the declarations marks every node.  A node's parts have
 * smaller numbers than the node, and a function is declared before the
 * functions that call it (names.order), so what a node needs is already
 * marked when the walk reaches it.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

static uint8_t effect_below(const struct wgsl_emitter *emitter, uint32_t node);
static uint8_t effect_list(const struct wgsl_emitter *emitter, uint32_t first);
static uint8_t effect_call(const struct wgsl_emitter *emitter, uint32_t node);
static uint8_t effect_builtin(uint32_t name);

/*
 * Marks every expression and statement of the module with its effects, those
 * of its parts and of the functions it calls included.
 */
void
wgsl_emit_effects(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_names *names;
	const struct wgsl_declared *declared;
	uint32_t index;
	uint32_t node;
	uint8_t below;
	uint8_t own;

	/* Each declaration, after all it depends on. */
	names = &emitter->checked->names;
	for (index = 0U; index < names->order_count; index++) {
		declared = &names->order[index];

		/* Its nodes from the lowest, so every part comes before the node it is in. */
		for (node = declared->start; node <= declared->node; node++) {
			below = effect_below(emitter, node);
			own = effect_call(emitter, node);
			emitter->effects[node] = (uint8_t)(below | own);
		}
	}
}

/* The effects of everything directly below a node. */
static uint8_t
effect_below(
	const struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *found;
	uint8_t effects;

	/* Each of the four places below, which may hold a list. */
	found = &emitter->tree->nodes[node];
	effects = effect_list(emitter, found->a);
	effects |= effect_list(emitter, found->b);
	effects |= effect_list(emitter, found->c);
	effects |= effect_list(emitter, found->d);

	/* Succeeded: theirs together. */
	return effects;
}

/* The effects of the nodes of a list, or of one node. */
static uint8_t
effect_list(
	const struct wgsl_emitter *emitter,
	uint32_t first)
{
	uint32_t node;
	uint8_t effects;

	/* Every node of the list. */
	effects = 0U;
	for (node = first; node != 0U; node = emitter->tree->nodes[node].next)
		effects |= emitter->effects[node];

	/* Succeeded: theirs together. */
	return effects;
}

/* What a call does of its own: a function of the module or a built-in one; 0 for any other node. */
static uint8_t
effect_call(
	const struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *found;
	uint32_t target;
	uint32_t kind;
	uint8_t effects;

	/* Only a call does anything of its own. */
	found = &emitter->tree->nodes[node];
	if (found->kind != WGSL_NODE_CALL)
		return 0U;

	/* A built-in function by its name; a predeclared type does nothing. */
	target = emitter->checked->names.targets[found->a];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		effects = effect_builtin(target & ~WGSL_TARGET_PREDECLARED);
		return effects;
	}

	/* A structure or an alias being made from values does nothing. */
	kind = emitter->tree->nodes[target].kind;
	if (kind != WGSL_NODE_FUNCTION)
		return 0U;

	/* A function of the module is a call, and does what its body does. */
	effects = (uint8_t)(emitter->effects[target] & (WGSL_EFFECT_WRITE | WGSL_EFFECT_SAMPLE | WGSL_EFFECT_BARRIER));
	effects |= WGSL_EFFECT_CALL;

	/* Succeeded: the call's effects. */
	return effects;
}

/* What a built-in function does beside giving its value. */
static uint8_t
effect_builtin(
	uint32_t name)
{
	/* The atomics that change their word, and the write of a texel. */
	if (name >= WGSL_NAME_ATOMIC_STORE && name <= WGSL_NAME_ATOMIC_COMPARE_EXCHANGE_WEAK)
		return WGSL_EFFECT_WRITE;
	if (name == WGSL_NAME_ATOMIC_STORE_MIN || name == WGSL_NAME_ATOMIC_STORE_MAX)
		return WGSL_EFFECT_WRITE;
	if (name == WGSL_NAME_TEXTURE_STORE)
		return WGSL_EFFECT_WRITE;

	/* The functions that read a texture's texels. */
	if (name == WGSL_NAME_TEXTURE_GATHER || name == WGSL_NAME_TEXTURE_GATHER_COMPARE || name == WGSL_NAME_TEXTURE_LOAD)
		return WGSL_EFFECT_SAMPLE;
	if (name >= WGSL_NAME_TEXTURE_SAMPLE && name <= WGSL_NAME_TEXTURE_SAMPLE_BASE_CLAMP_TO_EDGE)
		return WGSL_EFFECT_SAMPLE;

	/* The barriers, and the load that waits as one does. */
	if (name >= WGSL_NAME_STORAGE_BARRIER && name <= WGSL_NAME_WORKGROUP_UNIFORM_LOAD)
		return WGSL_EFFECT_BARRIER;

	/* The rest only give their values. */
	return 0U;
}
