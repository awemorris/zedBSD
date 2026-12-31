/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The resources an entry point needs and the numbers they get: the list the
 * caller of the translation makes its descriptors from.
 *
 * A uniform or storage buffer and a storage texture is a row of its own.  A
 * texture is a row for each sampler the shader uses it with, for Vulkan 1.0
 * binds a sampler together with its texture, or one row with no sampler when
 * it uses it with none.  A sampler has no row of its own.  The rows are in the
 * order of the declarations in the source, a texture's rows in that of its
 * samplers, and are numbered from 0 in set 0.
 */

#include "wgsl/emit.h"

#include <errno.h>

static int binding_resource(const struct wgsl_validated *validated, const struct wgsl_entry *entry, uint32_t node, struct wb_vector *bindings, uint32_t first);
static int binding_texture(const struct wgsl_validated *validated, const struct wgsl_entry *entry, uint32_t node, struct wb_vector *bindings, uint32_t first);
static int binding_add(struct wb_vector *bindings, uint32_t variable, uint32_t sampler, uint32_t first);

/*
 * Adds the rows of the resources an entry point needs, struct wgsl_binding, to
 * the vector: 0 or ENOMEM.
 */
int
wgsl_emit_bindings(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	struct wb_vector *bindings)
{
	struct wb_vector declarations;
	const uint32_t *nodes;
	uint32_t first;
	size_t index;
	int status;

	/* The variables and overrides the shader reaches, in the order of the source. */
	wb_vector_init(&declarations, sizeof(uint32_t));
	status = wgsl_entry_interface(validated, entry, &declarations);
	if (status != 0) {
		wb_vector_release(&declarations);
		return status;
	}

	/* The rows of each, numbered after those the vector held. */
	first = (uint32_t)bindings->count;
	nodes = declarations.items;
	for (index = 0U; index < declarations.count; index++) {
		status = binding_resource(validated, entry, nodes[index], bindings, first);
		if (status != 0)
			break;
	}
	wb_vector_release(&declarations);
	if (status != 0)
		return status;

	/* Succeeded: every resource has its rows. */
	return 0;
}

/* Adds the rows of one declaration, none for what is no resource with a descriptor of its own. */
static int
binding_resource(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	uint32_t node,
	struct wb_vector *bindings,
	uint32_t first)
{
	const struct wgsl_checked *checked;
	const struct wgsl_type *reference;
	const struct wgsl_type *store;
	int status;

	/* An override is no resource. */
	checked = validated->checked;
	if (checked->module->nodes[node].kind != WGSL_NODE_VAR)
		return 0;

	/* A buffer of a uniform or storage variable. */
	reference = wgsl_type_at(&checked->types, checked->node_types[node]);
	if (reference->count == (uint32_t)WGSL_SPACE_UNIFORM || reference->count == (uint32_t)WGSL_SPACE_STORAGE) {
		status = binding_add(bindings, node, 0U, first);
		return status;
	}

	/* A private or workgroup variable needs no descriptor. */
	if (reference->count != (uint32_t)WGSL_SPACE_HANDLE)
		return 0;

	/* A storage texture is alone, and a sampler is bound with its textures. */
	store = wgsl_type_at(&checked->types, reference->element);
	if (store->kind == WGSL_TYPE_SAMPLER || store->kind == WGSL_TYPE_SAMPLER_COMPARISON)
		return 0;
	if (store->kind == WGSL_TYPE_TEXTURE_STORAGE) {
		status = binding_add(bindings, node, 0U, first);
		return status;
	}
	status = binding_texture(validated, entry, node, bindings, first);

	/* Succeeded or not: the texture's rows. */
	return status;
}

/* Adds a texture's row for each sampler the entry point uses it with, or one with no sampler. */
static int
binding_texture(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	uint32_t node,
	struct wb_vector *bindings,
	uint32_t first)
{
	const struct wgsl_pair *pairs;
	uint32_t count;
	uint32_t index;
	uint32_t found;
	int status;

	/* The pairs are sorted by texture and then sampler, so the rows come in the samplers' order. */
	pairs = wgsl_entry_pairs(validated, entry, &count);
	found = 0U;
	for (index = 0U; index < count; index++) {
		if (pairs[index].texture != node)
			continue;
		status = binding_add(bindings, node, pairs[index].sampler, first);
		if (status != 0)
			return status;
		found++;
	}

	/* A texture read with no sampler is bound alone. */
	if (found == 0U) {
		status = binding_add(bindings, node, 0U, first);
		return status;
	}

	/* Succeeded: a row for each pair. */
	return 0;
}

/* Adds one row in set 0 with the next number after first. */
static int
binding_add(
	struct wb_vector *bindings,
	uint32_t variable,
	uint32_t sampler,
	uint32_t first)
{
	struct wgsl_binding binding;
	int status;

	/* The place is the row's number among those added. */
	binding.variable = variable;
	binding.sampler = sampler;
	binding.set = 0U;
	binding.binding = (uint32_t)bindings->count - first;
	status = wb_vector_push(bindings, &binding);
	if (status != 0)
		return status;

	/* Succeeded: the row is added. */
	return 0;
}
