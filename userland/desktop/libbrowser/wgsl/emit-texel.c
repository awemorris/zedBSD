/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * textureLoad, textureStore and the questions about a texture:
 * textureDimensions, textureNumLayers, textureNumLevels and
 * textureNumSamples.
 *
 * Nothing out of range is left to the driver.  A load holds the level, then the
 * coordinates and the layer inside the texture at that level, and the sample
 * number inside the samples, so it reads a texel of the texture, as WGSL
 * allows.  A store is made only where every coordinate and the layer are
 * inside and the invocation has not discarded.
 *
 * A multisampled texture has 4 samples, the only count above one WebGPU
 * makes.  An external texture is a two-dimensional texture of f32 of one level
 * by the time a shader has it.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

#include <errno.h>
#include <string.h>

/* GLSL.std.450's UMin. */
#define TEXEL_UMIN			38U

/* OpAll, and the image operand that names a sample. */
#define TEXEL_OP_ALL			155U
#define TEXEL_OPERAND_SAMPLE		0x40U

/* The samples of every multisampled texture. */
#define TEXEL_SAMPLES			4U

/* One call of a function of this file: its texture and where its other arguments begin. */
struct texel_call {
	uint32_t name;			/* enum wgsl_predeclared */
	uint32_t type;			/* the WGSL type of the result, or 0 for textureStore */
	uint32_t argument;		/* the first argument after the texture, or 0 */
	const struct wgsl_type *texture;
	const struct wgsl_picture *picture;
	uint32_t dimensions;		/* the numbers of its size before the layers: 1, 2 or 3 */
	uint32_t arrayed;
};

static void texel_texture(struct wgsl_emitter *emitter, uint32_t node, struct texel_call *call);
static uint32_t texel_load(struct wgsl_emitter *emitter, const struct texel_call *call);
static void texel_store(struct wgsl_emitter *emitter, const struct texel_call *call);
static uint32_t texel_dimensions(struct wgsl_emitter *emitter, const struct texel_call *call);
static uint32_t texel_layers(struct wgsl_emitter *emitter, const struct texel_call *call);
static uint32_t texel_levels(struct wgsl_emitter *emitter, uint32_t image);
static uint32_t texel_size(struct wgsl_emitter *emitter, const struct texel_call *call, uint32_t image, uint32_t level);
static uint32_t texel_base_level(struct wgsl_emitter *emitter, const struct texel_call *call);
static uint32_t texel_level(struct wgsl_emitter *emitter, uint32_t image, uint32_t level);
static uint32_t texel_unsigned(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t texel_address(struct wgsl_emitter *emitter, const struct texel_call *call, uint32_t coordinates, uint32_t layer);
static uint32_t texel_clamp(struct wgsl_emitter *emitter, uint32_t value, uint32_t size, uint32_t components);
static uint32_t texel_uint_type(struct wgsl_emitter *emitter, uint32_t components);

/*
 * Gives the id of the value of a call of textureLoad, textureDimensions or
 * textureNum*, or writes a textureStore and gives 0.
 */
uint32_t
wgsl_emit_texel(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	struct texel_call call;
	uint32_t image;
	uint32_t id;

	/* The texture, whose handle is the first argument of them all. */
	memset(&call, 0, sizeof(call));
	call.name = name;
	texel_texture(emitter, node, &call);

	/* textureStore gives no value. */
	if (name == WGSL_NAME_TEXTURE_STORE) {
		texel_store(emitter, &call);
		return 0U;
	}

	/* The others give one. */
	call.type = wgsl_emit_type_of(emitter, node);
	switch (name) {
	case WGSL_NAME_TEXTURE_DIMENSIONS:
		id = texel_dimensions(emitter, &call);
		break;
	case WGSL_NAME_TEXTURE_NUM_LAYERS:
		id = texel_layers(emitter, &call);
		break;
	case WGSL_NAME_TEXTURE_NUM_LEVELS:
		image = wgsl_emit_image(emitter, call.picture);
		id = texel_levels(emitter, image);
		break;
	case WGSL_NAME_TEXTURE_NUM_SAMPLES:
		id = wgsl_emit_uint(emitter, TEXEL_SAMPLES);
		break;
	default:
		id = texel_load(emitter, &call);
		break;
	}

	/* Succeeded: the value. */
	return id;
}

/* Finds a call's texture: its variable, its picture, its type and its shape. */
static void
texel_texture(
	struct wgsl_emitter *emitter,
	uint32_t node,
	struct texel_call *call)
{
	const struct wgsl_node *nodes;
	const struct wgsl_type *reference;
	uint32_t argument;
	uint32_t texture;
	uint32_t dimension;

	/* The first argument is the handle. */
	nodes = emitter->tree->nodes;
	argument = nodes[node].b;
	texture = wgsl_emit_handle(emitter, argument);
	call->argument = nodes[argument].next;

	/* Any picture of the texture: a load takes no sampler. */
	call->picture = wgsl_emit_picture(emitter, texture, 0U);
	if (call->picture == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNBOUND);

	/* The store type of the variable. */
	reference = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[texture]);
	call->texture = wgsl_type_at(&emitter->checked->types, reference->element);

	/* The numbers of its size: a cube's faces are square, and an external texture is flat. */
	dimension = call->texture->detail & ((1U << WGSL_TEXTURE_FORMAT_SHIFT) - 1U);
	if (call->texture->kind == WGSL_TYPE_TEXTURE_EXTERNAL)
		dimension = WGSL_DIMENSION_2D;
	call->dimensions = 2U;
	if (dimension == WGSL_DIMENSION_1D)
		call->dimensions = 1U;
	if (dimension == WGSL_DIMENSION_3D)
		call->dimensions = 3U;
	call->arrayed = 0U;
	if (dimension == WGSL_DIMENSION_2D_ARRAY || dimension == WGSL_DIMENSION_CUBE_ARRAY)
		call->arrayed = 1U;
}

/*
 * textureLoad: the texel at the coordinates, the layer and the level or the
 * sample, each held inside the texture.
 */
static uint32_t
texel_load(
	struct wgsl_emitter *emitter,
	const struct texel_call *call)
{
	const struct wgsl_node *nodes;
	uint32_t operands[4];
	uint32_t argument;
	uint32_t coordinates;
	uint32_t layer;
	uint32_t extra;
	uint32_t address;
	uint32_t image;
	uint32_t size;
	uint32_t level;
	uint32_t last;
	uint32_t mask;
	uint32_t components;
	uint32_t type_id;
	uint32_t component_id;
	uint32_t id;

	/* The coordinates, the layer and the level or the sample, from the left, as u32. */
	nodes = emitter->tree->nodes;
	argument = call->argument;
	coordinates = texel_unsigned(emitter, argument);
	argument = nodes[argument].next;
	layer = 0U;
	if (call->arrayed != 0U) {
		layer = texel_unsigned(emitter, argument);
		argument = nodes[argument].next;
	}
	extra = 0U;
	if (argument != 0U)
		extra = texel_unsigned(emitter, argument);
	address = texel_address(emitter, call, coordinates, layer);
	components = call->dimensions + call->arrayed;
	image = wgsl_emit_image(emitter, call->picture);

	/* A storage texture is read as it is. */
	if (call->texture->kind == WGSL_TYPE_TEXTURE_STORAGE) {
		size = texel_size(emitter, call, image, 0U);
		operands[0] = image;
		operands[1] = texel_clamp(emitter, address, size, components);
		type_id = wgsl_emit_type(emitter, call->type, WGSL_FORM_VALUE);
		id = wgsl_emit_op(emitter, SPV_OP_IMAGE_READ, type_id, operands, 2U);
		return id;
	}

	/* A multisampled texture by its sample, any other by its level held inside the levels. */
	if (call->texture->kind == WGSL_TYPE_TEXTURE_MULTISAMPLED || call->texture->kind == WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED) {
		size = texel_size(emitter, call, image, 0U);
		mask = TEXEL_OPERAND_SAMPLE;
		last = wgsl_emit_uint(emitter, TEXEL_SAMPLES - 1U);
		operands[0] = extra;
		operands[1] = last;
		type_id = texel_uint_type(emitter, 1U);
		level = wgsl_emit_ext(emitter, TEXEL_UMIN, type_id, operands, 2U);
	} else {
		mask = SPV_IMAGE_OPERAND_LOD;
		level = texel_base_level(emitter, call);
		if (extra != 0U)
			level = texel_level(emitter, image, extra);
		size = texel_size(emitter, call, image, level);
	}
	address = texel_clamp(emitter, address, size, components);

	/* The fetch gives four values; a depth texture's first is the depth. */
	operands[0] = image;
	operands[1] = address;
	operands[2] = mask;
	operands[3] = level;
	if (call->texture->kind == WGSL_TYPE_TEXTURE_DEPTH || call->texture->kind == WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED) {
		type_id = wgsl_emit_vector_type(emitter, WGSL_TYPE_F32, 4U);
		operands[0] = wgsl_emit_op(emitter, SPV_OP_IMAGE_FETCH, type_id, operands, 4U);
		operands[1] = 0U;
		component_id = wgsl_emit_type(emitter, WGSL_TYPE_F32, WGSL_FORM_VALUE);
		id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, component_id, operands, 2U);
		return id;
	}
	type_id = wgsl_emit_type(emitter, call->type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_IMAGE_FETCH, type_id, operands, 4U);

	/* Succeeded: the texel. */
	return id;
}

/*
 * textureStore: the write is made where the coordinates and the layer are
 * inside the texture and the invocation has not discarded.
 */
static void
texel_store(
	struct wgsl_emitter *emitter,
	const struct texel_call *call)
{
	const struct wgsl_node *nodes;
	uint32_t operands[3];
	uint32_t argument;
	uint32_t coordinates;
	uint32_t layer;
	uint32_t value;
	uint32_t address;
	uint32_t image;
	uint32_t size;
	uint32_t components;
	uint32_t type_id;
	uint32_t bool_id;
	uint32_t inside;
	uint32_t discarded;
	uint32_t live;
	uint32_t merge;

	/* The coordinates, the layer and the value, from the left. */
	nodes = emitter->tree->nodes;
	argument = call->argument;
	coordinates = texel_unsigned(emitter, argument);
	argument = nodes[argument].next;
	layer = 0U;
	if (call->arrayed != 0U) {
		layer = texel_unsigned(emitter, argument);
		argument = nodes[argument].next;
	}
	value = wgsl_emit_value(emitter, argument);
	address = texel_address(emitter, call, coordinates, layer);
	components = call->dimensions + call->arrayed;

	/* Inside: every number below the size's, a negative one being large as u32. */
	image = wgsl_emit_image(emitter, call->picture);
	size = texel_size(emitter, call, image, 0U);
	bool_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	type_id = bool_id;
	if (components > 1U)
		type_id = wgsl_emit_vector_type(emitter, WGSL_TYPE_BOOL, components);
	operands[0] = address;
	operands[1] = size;
	inside = wgsl_emit_op(emitter, SPV_OP_U_LESS_THAN, type_id, operands, 2U);
	if (components > 1U)
		inside = wgsl_emit_op(emitter, TEXEL_OP_ALL, bool_id, &inside, 1U);

	/* And not discarded, when the shader may have. */
	if (emitter->discarded != 0U) {
		discarded = wgsl_emit_op(emitter, SPV_OP_LOAD, bool_id, &emitter->discarded, 1U);
		operands[0] = inside;
		operands[1] = wgsl_emit_op(emitter, SPV_OP_LOGICAL_NOT, bool_id, &discarded, 1U);
		inside = wgsl_emit_op(emitter, SPV_OP_LOGICAL_AND, bool_id, operands, 2U);
	}

	/* The write, only there. */
	live = glsl_module_id(&emitter->module);
	merge = glsl_module_id(&emitter->module);
	wgsl_emit_merge(emitter, merge);
	wgsl_emit_fork(emitter, inside, live, merge);
	wgsl_emit_block(emitter, live);
	operands[0] = image;
	operands[1] = address;
	operands[2] = value;
	wgsl_emit_void(emitter, SPV_OP_IMAGE_WRITE, operands, 3U);
	wgsl_emit_branch(emitter, merge);
	wgsl_emit_block(emitter, merge);
}

/* textureDimensions: the size at a level, held inside the levels, without the layers. */
static uint32_t
texel_dimensions(
	struct wgsl_emitter *emitter,
	const struct texel_call *call)
{
	uint32_t operands[4];
	uint32_t level;
	uint32_t image;
	uint32_t size;
	uint32_t type_id;
	uint32_t id;

	/* Level 0, or the level asked for. */
	level = 0U;
	if (call->argument != 0U)
		level = texel_unsigned(emitter, call->argument);
	image = wgsl_emit_image(emitter, call->picture);
	if (level != 0U)
		level = texel_level(emitter, image, level);
	else
		level = texel_base_level(emitter, call);

	/* The whole size, which of an array ends with its layers. */
	size = texel_size(emitter, call, image, level);
	if (call->arrayed == 0U)
		return size;

	/* An array's are two numbers. */
	operands[0] = size;
	operands[1] = size;
	operands[2] = 0U;
	operands[3] = 1U;
	type_id = wgsl_emit_type(emitter, call->type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_VECTOR_SHUFFLE, type_id, operands, 4U);

	/* Succeeded: the dimensions. */
	return id;
}

/* textureNumLayers: the last number of the size, of cubes the number of cubes. */
static uint32_t
texel_layers(
	struct wgsl_emitter *emitter,
	const struct texel_call *call)
{
	uint32_t operands[2];
	uint32_t image;
	uint32_t level;
	uint32_t type_id;
	uint32_t id;

	/* The size of level 0. */
	image = wgsl_emit_image(emitter, call->picture);
	level = texel_base_level(emitter, call);
	operands[0] = texel_size(emitter, call, image, level);
	operands[1] = call->dimensions;
	type_id = texel_uint_type(emitter, 1U);
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, type_id, operands, 2U);

	/* Succeeded: the layers. */
	return id;
}

/* The number of mip levels of an image. */
static uint32_t
texel_levels(
	struct wgsl_emitter *emitter,
	uint32_t image)
{
	uint32_t type_id;
	uint32_t id;

	/* OpImageQueryLevels. */
	wgsl_emit_capability(emitter, SPV_CAPABILITY_IMAGE_QUERY, &emitter->module.image_query);
	type_id = texel_uint_type(emitter, 1U);
	id = wgsl_emit_op(emitter, SPV_OP_IMAGE_QUERY_LEVELS, type_id, &image, 1U);

	/* Succeeded: the count. */
	return id;
}

/*
 * The size of an image at a level, or with a level of 0 that of an image of one
 * level: a u32 for one number, else a vector of the coordinates' and then the
 * layers.
 */
static uint32_t
texel_size(
	struct wgsl_emitter *emitter,
	const struct texel_call *call,
	uint32_t image,
	uint32_t level)
{
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t id;

	/* The query takes a level for a sampled image of several of them alone. */
	wgsl_emit_capability(emitter, SPV_CAPABILITY_IMAGE_QUERY, &emitter->module.image_query);
	type_id = texel_uint_type(emitter, call->dimensions + call->arrayed);
	operands[0] = image;
	if (level == 0U) {
		id = wgsl_emit_op(emitter, SPV_OP_IMAGE_QUERY_SIZE, type_id, operands, 1U);
		return id;
	}
	operands[1] = level;
	id = wgsl_emit_op(emitter, SPV_OP_IMAGE_QUERY_SIZE_LOD, type_id, operands, 2U);

	/* Succeeded: the size. */
	return id;
}

/* The level 0 a query of the size names: none for a storage or a multisampled image. */
static uint32_t
texel_base_level(
	struct wgsl_emitter *emitter,
	const struct texel_call *call)
{
	uint32_t id;

	/* These have one level, which is not said. */
	if (call->texture->kind == WGSL_TYPE_TEXTURE_STORAGE ||
	    call->texture->kind == WGSL_TYPE_TEXTURE_MULTISAMPLED ||
	    call->texture->kind == WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED)
		return 0U;
	id = wgsl_emit_uint(emitter, 0U);

	/* Succeeded: the level. */
	return id;
}

/* A level held below the image's number of levels. */
static uint32_t
texel_level(
	struct wgsl_emitter *emitter,
	uint32_t image,
	uint32_t level)
{
	uint32_t levels;
	uint32_t id;

	/* UMin(level, levels - 1). */
	levels = texel_levels(emitter, image);
	id = texel_clamp(emitter, level, levels, 1U);

	/* Succeeded: the level. */
	return id;
}

/* The value of a coordinate, a layer, a level or a sample number as u32. */
static uint32_t
texel_unsigned(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t type;
	uint32_t value;
	uint32_t component;
	uint32_t count;
	uint32_t type_id;
	uint32_t id;

	/* The value, u32 already or the bits of an i32: a negative one is then large. */
	type = wgsl_emit_type_of(emitter, node);
	value = wgsl_emit_value(emitter, node);
	component = wgsl_emit_component_type(emitter, type);
	if (component == WGSL_TYPE_U32)
		return value;
	count = wgsl_emit_component_count(emitter, type);
	if (count == 0U)
		count = 1U;
	type_id = texel_uint_type(emitter, count);
	id = wgsl_emit_op(emitter, SPV_OP_BITCAST, type_id, &value, 1U);

	/* Succeeded: the number. */
	return id;
}

/* The coordinates with the layer after them, of an array; the coordinates alone otherwise. */
static uint32_t
texel_address(
	struct wgsl_emitter *emitter,
	const struct texel_call *call,
	uint32_t coordinates,
	uint32_t layer)
{
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t id;

	/* A texture of one layer has no more. */
	if (call->arrayed == 0U)
		return coordinates;

	/* A vector one longer. */
	type_id = texel_uint_type(emitter, call->dimensions + 1U);
	operands[0] = coordinates;
	operands[1] = layer;
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, operands, 2U);

	/* Succeeded: the address. */
	return id;
}

/* UMin(value, size - 1), a number or a vector of them. */
static uint32_t
texel_clamp(
	struct wgsl_emitter *emitter,
	uint32_t value,
	uint32_t size,
	uint32_t components)
{
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t one;
	uint32_t last;
	uint32_t id;

	/* The last texel of the size. */
	type_id = texel_uint_type(emitter, components);
	if (components > 1U)
		one = wgsl_emit_filled(emitter, WGSL_TYPE_U32, components, 1U);
	else
		one = wgsl_emit_uint(emitter, 1U);
	operands[0] = size;
	operands[1] = one;
	last = wgsl_emit_op(emitter, SPV_OP_I_SUB, type_id, operands, 2U);

	/* The value held below it. */
	operands[0] = value;
	operands[1] = last;
	id = wgsl_emit_ext(emitter, TEXEL_UMIN, type_id, operands, 2U);

	/* Succeeded: the held value. */
	return id;
}

/* The type of a u32 or of a vector of them. */
static uint32_t
texel_uint_type(
	struct wgsl_emitter *emitter,
	uint32_t components)
{
	uint32_t id;

	/* One number is a scalar. */
	if (components > 1U) {
		id = wgsl_emit_vector_type(emitter, WGSL_TYPE_U32, components);
		return id;
	}
	id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);

	/* Succeeded: the type. */
	return id;
}
