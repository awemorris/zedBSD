/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The buffers and the workgroup variables a translated entry point uses: for
 * each uniform and storage variable its shader reaches, a block and a variable
 * of the Uniform class at the set and binding the caller gave; for each
 * workgroup variable, a variable of the Workgroup class.  The variables of
 * its textures are declared by emit-sample.c.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <string.h>

/* The bytes each workgroup variable's size is rounded up to when they are added up. */
#define RESOURCE_SHARED_ALIGN	16U

static void resource_workgroup(struct wgsl_emitter *emitter, uint32_t node);
static void resource_buffer(struct wgsl_emitter *emitter, uint32_t node);
static const struct wgsl_binding *resource_binding(const struct wgsl_emitter *emitter, uint32_t node);
static void resource_access(struct wgsl_emitter *emitter, uint32_t node, uint32_t block);

/*
 * Declares the buffers and the workgroup variables the entry point uses,
 * before anything names them.
 */
void
wgsl_emit_resources(
	struct wgsl_emitter *emitter)
{
	struct wb_vector declarations;
	const uint32_t *items;
	uint32_t *nodes;
	const struct wgsl_type *found;
	size_t count;
	size_t index;
	uint32_t node;
	int status;

	/* The variables and overrides the shader reaches. */
	wb_vector_init(&declarations, sizeof(uint32_t));
	status = wgsl_entry_interface(emitter->validated, emitter->request->entry, &declarations);
	if (status != 0) {
		wb_vector_release(&declarations);
		glsl_give_up(&emitter->arena, NULL);
	}

	/* Kept in the arena, so that a refusal below cannot lose the list. */
	count = declarations.count;
	nodes = glsl_alloc(&emitter->arena, (count + 1U) * sizeof(*nodes));
	items = declarations.items;
	if (count != 0U)
		memcpy(nodes, items, count * sizeof(*nodes));
	wb_vector_release(&declarations);

	/* The list of the workgroup variables, which are zeroed before the shader begins. */
	emitter->workgroup = glsl_alloc(&emitter->arena, (count + 1U) * sizeof(*emitter->workgroup));

	/* The buffers and the workgroup variables among them; the others are declared by the parts that translate them. */
	for (index = 0U; index < count; index++) {
		node = nodes[index];
		if (emitter->tree->nodes[node].kind != WGSL_NODE_VAR)
			continue;
		found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
		if (found->count == (uint32_t)WGSL_SPACE_WORKGROUP) {
			resource_workgroup(emitter, node);
			continue;
		}
		if (found->count != (uint32_t)WGSL_SPACE_UNIFORM && found->count != (uint32_t)WGSL_SPACE_STORAGE)
			continue;
		resource_buffer(emitter, node);
	}

	/* The textures, each with its sampler. */
	wgsl_emit_pictures(emitter);
}

/* Declares one workgroup variable and counts its bytes. */
static void
resource_workgroup(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_type *found;
	const struct wgsl_type *store;
	uint32_t operands[3];
	uint32_t type_id;
	uint32_t pointer;
	uint32_t id;
	uint32_t length;
	uint64_t bytes;

	/* The variable, of its type in the workgroup's memory, which has no layout to say. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
	type_id = wgsl_emit_type(emitter, found->element, WGSL_FORM_WORKGROUP);
	pointer = wgsl_emit_pointer_type(emitter, SPV_STORAGE_WORKGROUP, type_id);
	id = glsl_module_id(&emitter->module);
	operands[0] = pointer;
	operands[1] = id;
	operands[2] = SPV_STORAGE_WORKGROUP;
	glsl_words_add(&emitter->module, &emitter->module.globals, SPV_OP_VARIABLE, operands, 3U);
	emitter->variables[node] = id;

	/* An array an override sizes has no size in its type; the overrides' evaluation has held it below 4 GiB. */
	store = wgsl_type_at(&emitter->checked->types, found->element);
	bytes = store->size;
	if (store->kind == WGSL_TYPE_ARRAY && store->detail == WGSL_COUNT_OVERRIDE) {
		length = wgsl_emit_array_length(emitter, found->element);
		bytes = (uint64_t)length * store->stride;
	}

	/* Its size rounded up, added to what the shader takes of the memory. */
	bytes += RESOURCE_SHARED_ALIGN - 1U;
	bytes -= bytes % RESOURCE_SHARED_ALIGN;
	emitter->shared += bytes;

	/* Kept for the zeroing. */
	emitter->workgroup[emitter->workgroup_count] = node;
	emitter->workgroup_count++;
}

/* Declares the block and the variable of one buffer. */
static void
resource_buffer(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_binding *binding;
	const struct wgsl_type *found;
	enum wgsl_form form;
	uint32_t operands[3];
	uint32_t storage;
	uint32_t block;
	uint32_t decoration;
	uint32_t pointer;
	uint32_t id;

	/* The layout of the store, in a structure of this variable's own. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
	form = wgsl_emit_form(emitter, node, &storage);
	block = wgsl_emit_block_type(emitter, found->element, form);

	/* A uniform buffer is a Block and a storage buffer a BufferBlock, as SPIR-V 1.0 names them. */
	decoration = SPV_DECORATION_BLOCK;
	if (form == WGSL_FORM_STORAGE)
		decoration = SPV_DECORATION_BUFFER_BLOCK;
	glsl_module_decorate(&emitter->module, block, decoration, NULL, 0U);
	resource_access(emitter, node, block);

	/* The variable. */
	pointer = wgsl_emit_pointer_type(emitter, storage, block);
	id = glsl_module_id(&emitter->module);
	operands[0] = pointer;
	operands[1] = id;
	operands[2] = storage;
	glsl_words_add(&emitter->module, &emitter->module.globals, SPV_OP_VARIABLE, operands, 3U);
	emitter->variables[node] = id;

	/* Where the caller put it. */
	binding = resource_binding(emitter, node);
	if (binding == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNBOUND);
	glsl_module_decorate(&emitter->module, id, SPV_DECORATION_DESCRIPTOR_SET, &binding->set, 1U);
	glsl_module_decorate(&emitter->module, id, SPV_DECORATION_BINDING, &binding->binding, 1U);
}

/* The place the request gives the buffer, or NULL. */
static const struct wgsl_binding *
resource_binding(
	const struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_binding *binding;
	uint32_t index;

	/* A buffer's entry names no sampler. */
	for (index = 0U; index < emitter->request->binding_count; index++) {
		binding = &emitter->request->bindings[index];
		if (binding->variable == node && binding->sampler == 0U)
			return binding;
	}

	/* None was given. */
	return NULL;
}

/* Says of a storage buffer that is only read that no member of it is written. */
static void
resource_access(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t block)
{
	const struct wgsl_type *found;
	const struct wgsl_type *store;
	uint32_t count;
	uint32_t index;

	/* Only a storage buffer has an access to say. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
	if (found->count != (uint32_t)WGSL_SPACE_STORAGE || found->detail != WGSL_ACCESS_READ)
		return;

	/* Every member of the block, the wrapper's being one. */
	store = wgsl_type_at(&emitter->checked->types, found->element);
	count = 1U;
	if (store->kind == WGSL_TYPE_STRUCT)
		count = store->member_count;
	for (index = 0U; index < count; index++)
		glsl_module_member_decorate(&emitter->module, block, index, SPV_DECORATION_NON_WRITABLE, 0xffffffffU);
}
