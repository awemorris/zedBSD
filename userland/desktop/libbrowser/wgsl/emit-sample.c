/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures of a translated shader and the functions that sample them.
 *
 * WGSL keeps textures and samplers apart, and the drivers take them only
 * together, so each row of the entry point's bindings (emit-binding.c) that
 * names a texture becomes one variable of a sampled image in the
 * UniformConstant class: a texture with one of its samplers, or a texture
 * alone.  The image's Depth operand is 1 only where the sampler compares.  A
 * storage texture becomes a variable of an image of its format, read only or
 * written only as its access says.  An external texture is a two-dimensional
 * texture of f32 by the time a shader has it.
 *
 * textureSample and its kin and textureGather write their arguments here:
 * the picture of their texture and sampler, the coordinates with the layer of
 * an array after them, and the operands of the instruction in the order of
 * the bits of their mask.  The variable is loaded again at each use.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

#include <errno.h>
#include <string.h>

/* The operands of OpTypeImage, its result id among them. */
#define SAMPLE_IMAGE_TYPE_OPERANDS	8U

/* The dimensions of SPIR-V's image types. */
#define SAMPLE_DIM_1D			0U
#define SAMPLE_DIM_2D			1U
#define SAMPLE_DIM_3D			2U
#define SAMPLE_DIM_CUBE			3U

/* An image that is sampled, of no format said. */
#define SAMPLE_SAMPLED			1U
#define SAMPLE_FORMAT_UNKNOWN		0U

/* An image that is read and written as texels. */
#define SAMPLE_STORAGE			2U

/* The capabilities of 1D storage images and of the storage formats beyond the basic ones. */
#define SAMPLE_CAPABILITY_IMAGE_1D		44U
#define SAMPLE_CAPABILITY_EXTENDED_FORMATS	49U

/* What a storage texture of a format that is not available is refused with. */
#define SAMPLE_FORMAT_REFUSED		"this storage texture needs a feature that is not available"

/* The bounds WGSL holds a bias between. */
#define SAMPLE_BIAS_LOW			(-16.0f)
#define SAMPLE_BIAS_HIGH		15.99f

/* The words of the floats 0.5 and 1. */
#define SAMPLE_BITS_HALF		0x3f000000U
#define SAMPLE_BITS_ONE			0x3f800000U

/* GLSL.std.450's FClamp. */
#define SAMPLE_FCLAMP			43U

/* The most operands of a sampling instruction: the image, the coordinates, a reference, the mask, two gradients and an offset. */
#define SAMPLE_OPERANDS			7U

/* One call of a sampling function, its arguments written. */
struct sample_call {
	uint32_t name;			/* enum wgsl_predeclared */
	uint32_t type;			/* the WGSL type of the result */
	const struct wgsl_picture *picture;
	int depth;			/* whether the texture is a depth texture */
	uint32_t coordinates;		/* with the layer of an array after them */
	uint32_t coordinates_type;	/* their WGSL type without the layer */
	uint32_t component;		/* the channel textureGather reads */
	uint32_t extra[2];		/* a bias, a level, a reference or two gradients */
	uint32_t offset;		/* the constant offset, or 0 */
};

/* How one texel format of a storage texture is written in SPIR-V. */
struct sample_format {
	uint32_t format;		/* SPIR-V's Image Format, or 0 for none */
	uint32_t component;		/* the WGSL kind of the texels */
	int extended;			/* whether it needs StorageImageExtendedFormats */
};

/* By WGSL's texel format.  The table is constant, so any thread may read it. */
static const struct sample_format sample_formats[WGSL_FORMAT_RG11B10UFLOAT + 1] = {
	[WGSL_FORMAT_RGBA8UNORM] = { 4U, WGSL_TYPE_F32, 0 },
	[WGSL_FORMAT_RGBA8SNORM] = { 5U, WGSL_TYPE_F32, 0 },
	[WGSL_FORMAT_RGBA8UINT] = { 32U, WGSL_TYPE_U32, 0 },
	[WGSL_FORMAT_RGBA8SINT] = { 23U, WGSL_TYPE_I32, 0 },
	[WGSL_FORMAT_RGBA16UINT] = { 31U, WGSL_TYPE_U32, 0 },
	[WGSL_FORMAT_RGBA16SINT] = { 22U, WGSL_TYPE_I32, 0 },
	[WGSL_FORMAT_RGBA16FLOAT] = { 2U, WGSL_TYPE_F32, 0 },
	[WGSL_FORMAT_R32UINT] = { 33U, WGSL_TYPE_U32, 0 },
	[WGSL_FORMAT_R32SINT] = { 24U, WGSL_TYPE_I32, 0 },
	[WGSL_FORMAT_R32FLOAT] = { 3U, WGSL_TYPE_F32, 0 },
	[WGSL_FORMAT_RG32UINT] = { 35U, WGSL_TYPE_U32, 1 },
	[WGSL_FORMAT_RG32SINT] = { 25U, WGSL_TYPE_I32, 1 },
	[WGSL_FORMAT_RG32FLOAT] = { 6U, WGSL_TYPE_F32, 1 },
	[WGSL_FORMAT_RGBA32UINT] = { 30U, WGSL_TYPE_U32, 0 },
	[WGSL_FORMAT_RGBA32SINT] = { 21U, WGSL_TYPE_I32, 0 },
	[WGSL_FORMAT_RGBA32FLOAT] = { 1U, WGSL_TYPE_F32, 0 }
};

static void sample_declare(struct wgsl_emitter *emitter, const struct wgsl_binding *row);
static uint32_t sample_variable(struct wgsl_emitter *emitter, uint32_t type_id, const struct wgsl_binding *binding);
static void sample_storage(struct wgsl_emitter *emitter, struct wgsl_picture *picture, const struct wgsl_type *texture);
static const struct wgsl_binding *sample_binding(const struct wgsl_emitter *emitter, const struct wgsl_binding *row);
static uint32_t sample_image_type(struct wgsl_emitter *emitter, const struct wgsl_type *texture, int compares);
static const struct wgsl_type *sample_store(const struct wgsl_emitter *emitter, uint32_t type);
static int sample_compares(const struct wgsl_emitter *emitter, uint32_t sampler);
static void sample_arguments(struct wgsl_emitter *emitter, uint32_t node, struct sample_call *call);
static void sample_own(struct wgsl_emitter *emitter, uint32_t argument, struct sample_call *call);
static uint32_t sample_component(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t sample_float(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t sample_colour(struct wgsl_emitter *emitter, const struct sample_call *call);
static uint32_t sample_reference(struct wgsl_emitter *emitter, const struct sample_call *call);
static uint32_t sample_gather(struct wgsl_emitter *emitter, const struct sample_call *call);
static uint32_t sample_clamped(struct wgsl_emitter *emitter, const struct sample_call *call);
static uint32_t sample_load(struct wgsl_emitter *emitter, const struct wgsl_picture *picture);
static uint32_t sample_instruction(struct wgsl_emitter *emitter, uint32_t opcode, uint32_t type_id, const uint32_t *before, uint32_t before_count, uint32_t mask, const uint32_t *operands, uint32_t operand_count, uint32_t offset);

/*
 * Declares the variables of the textures the entry point uses, each at the
 * place the request gives its row.
 */
void
wgsl_emit_pictures(
	struct wgsl_emitter *emitter)
{
	struct wb_vector rows;
	struct wgsl_binding *kept;
	uint32_t pair_count;
	uint32_t variables;
	uint32_t node;
	size_t room;
	size_t count;
	size_t index;
	int status;

	/*
	 * Room for every row there may be, a row for each variable and each
	 * pair, taken before the list is made so that no refusal can lose it.
	 */
	(void)wgsl_entry_pairs(emitter->validated, emitter->request->entry, &pair_count);
	variables = 0U;
	for (node = 0U; node < emitter->tree->node_count; node++) {
		if (emitter->tree->nodes[node].kind == WGSL_NODE_VAR)
			variables++;
	}
	room = (size_t)variables + pair_count + 1U;
	kept = glsl_alloc(&emitter->arena, room * sizeof(*kept));
	emitter->pictures = glsl_alloc(&emitter->arena, room * sizeof(*emitter->pictures));

	/* The rows of the entry point's resources. */
	wb_vector_init(&rows, sizeof(struct wgsl_binding));
	status = wgsl_emit_bindings(emitter->validated, emitter->request->entry, &rows);
	if (status != 0) {
		wb_vector_release(&rows);
		glsl_give_up(&emitter->arena, NULL);
	}
	count = rows.count;
	if (count > room)
		count = room;
	if (count != 0U)
		memcpy(kept, rows.items, count * sizeof(*kept));
	wb_vector_release(&rows);

	/* A variable for each row of a texture. */
	for (index = 0U; index < count; index++)
		sample_declare(emitter, &kept[index]);
}

/*
 * Gives the picture of a texture with a sampler; with a sampler of 0, any one
 * of the texture, one that does not compare first.  NULL when the texture has
 * no such picture.
 */
const struct wgsl_picture *
wgsl_emit_picture(
	struct wgsl_emitter *emitter,
	uint32_t texture,
	uint32_t sampler)
{
	const struct wgsl_picture *picture;
	const struct wgsl_picture *found;
	uint32_t index;
	int compares;

	/* Among the pictures of the texture. */
	found = NULL;
	for (index = 0U; index < emitter->picture_count; index++) {
		picture = &emitter->pictures[index];
		if (picture->texture != texture)
			continue;
		if (sampler != 0U) {
			if (picture->sampler == sampler)
				return picture;
			continue;
		}
		compares = sample_compares(emitter, picture->sampler);
		if (compares == 0)
			return picture;
		if (found == NULL)
			found = picture;
	}

	/* Succeeded or not: the one that compares, or none. */
	return found;
}

/*
 * Gives the id of the value of a call of a function that takes a sampler.
 */
uint32_t
wgsl_emit_sample(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	struct sample_call call;
	uint32_t id;

	/* The result's type, and the arguments left to right. */
	memset(&call, 0, sizeof(call));
	call.name = name;
	call.type = wgsl_emit_type_of(emitter, node);
	sample_arguments(emitter, node, &call);

	/* The instruction of the function. */
	switch (name) {
	case WGSL_NAME_TEXTURE_GATHER:
	case WGSL_NAME_TEXTURE_GATHER_COMPARE:
		id = sample_gather(emitter, &call);
		break;
	case WGSL_NAME_TEXTURE_SAMPLE_COMPARE:
	case WGSL_NAME_TEXTURE_SAMPLE_COMPARE_LEVEL:
		id = sample_reference(emitter, &call);
		break;
	case WGSL_NAME_TEXTURE_SAMPLE_BASE_CLAMP_TO_EDGE:
		id = sample_clamped(emitter, &call);
		break;
	default:
		id = sample_colour(emitter, &call);
		break;
	}

	/* Succeeded: the value. */
	return id;
}

/*
 * Gives the coordinates of a sample or a load with the layer of an array, of
 * the coordinates' kind already, after them; the coordinates alone for a
 * layer of 0.  The type is that of the coordinates without the layer.
 */
uint32_t
wgsl_emit_coordinates(
	struct wgsl_emitter *emitter,
	uint32_t coordinates,
	uint32_t layer,
	uint32_t type)
{
	uint32_t operands[2];
	uint32_t component;
	uint32_t count;
	uint32_t type_id;
	uint32_t id;

	/* A texture of one layer has no more. */
	if (layer == 0U)
		return coordinates;

	/* A vector one longer, of the coordinates and then the layer. */
	component = wgsl_emit_component_type(emitter, type);
	count = wgsl_emit_component_count(emitter, type);
	if (count == 0U)
		count = 1U;
	type_id = wgsl_emit_vector_type(emitter, component, count + 1U);
	operands[0] = coordinates;
	operands[1] = layer;
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, operands, 2U);

	/* Succeeded: the coordinates. */
	return id;
}

/*
 * Gives the image of a picture, loaded anew: a storage texture's own, or the
 * one inside a sampled image.
 */
uint32_t
wgsl_emit_image(
	struct wgsl_emitter *emitter,
	const struct wgsl_picture *picture)
{
	uint32_t sampled;
	uint32_t image;

	/* A storage texture's variable is the image. */
	if (picture->sampled == 0U) {
		image = wgsl_emit_op(emitter, SPV_OP_LOAD, picture->image, &picture->variable, 1U);
		return image;
	}

	/* A sampled image holds it. */
	sampled = sample_load(emitter, picture);
	image = wgsl_emit_op(emitter, SPV_OP_IMAGE, picture->image, &sampled, 1U);

	/* Succeeded: the image. */
	return image;
}

/*
 * Declares a capability once, the flag saying whether it is declared.
 */
void
wgsl_emit_capability(
	struct wgsl_emitter *emitter,
	uint32_t capability,
	unsigned *declared)
{
	/* Only once. */
	if (*declared != 0U)
		return;
	*declared = 1U;

	/* OpCapability. */
	glsl_words_add(&emitter->module, &emitter->module.capabilities, SPV_OP_CAPABILITY, &capability, 1U);
}

/* Declares the variable of one row, when it is a texture that this file declares. */
static void
sample_declare(
	struct wgsl_emitter *emitter,
	const struct wgsl_binding *row)
{
	const struct wgsl_binding *binding;
	const struct wgsl_type *reference;
	const struct wgsl_type *texture;
	struct wgsl_picture *picture;
	uint32_t operands[3];
	int compares;

	/* A buffer is declared by emit-resource.c. */
	reference = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[row->variable]);
	if (reference->count != (uint32_t)WGSL_SPACE_HANDLE)
		return;
	texture = wgsl_type_at(&emitter->checked->types, reference->element);

	/* Where the caller put it. */
	binding = sample_binding(emitter, row);
	if (binding == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNBOUND);

	/* The picture of the row. */
	picture = &emitter->pictures[emitter->picture_count];
	picture->texture = row->variable;
	picture->sampler = row->sampler;

	/* A storage texture is an image without a sampler. */
	if (texture->kind == WGSL_TYPE_TEXTURE_STORAGE) {
		sample_storage(emitter, picture, texture);
		picture->variable = sample_variable(emitter, picture->image, binding);
		if (texture->count == (uint32_t)WGSL_ACCESS_READ)
			glsl_module_decorate(&emitter->module, picture->variable, SPV_DECORATION_NON_WRITABLE, NULL, 0U);
		if (texture->count == (uint32_t)WGSL_ACCESS_WRITE)
			glsl_module_decorate(&emitter->module, picture->variable, SPV_DECORATION_NON_READABLE, NULL, 0U);
		emitter->picture_count++;
		return;
	}

	/* The types of the image and of the image with its sampler. */
	compares = sample_compares(emitter, row->sampler);
	picture->image = sample_image_type(emitter, texture, compares);
	operands[0] = 0U;
	operands[1] = picture->image;
	picture->sampled = glsl_module_declare(&emitter->module, SPV_OP_TYPE_SAMPLED_IMAGE, operands, 2U, 0);

	/* The variable of the two together, at its place. */
	picture->variable = sample_variable(emitter, picture->sampled, binding);
	emitter->picture_count++;
}

/* Declares a UniformConstant variable of a type at its set and binding. */
static uint32_t
sample_variable(
	struct wgsl_emitter *emitter,
	uint32_t type_id,
	const struct wgsl_binding *binding)
{
	uint32_t operands[3];
	uint32_t pointer;
	uint32_t id;

	/* OpVariable. */
	pointer = wgsl_emit_pointer_type(emitter, SPV_STORAGE_UNIFORM_CONSTANT, type_id);
	id = glsl_module_id(&emitter->module);
	operands[0] = pointer;
	operands[1] = id;
	operands[2] = SPV_STORAGE_UNIFORM_CONSTANT;
	glsl_words_add(&emitter->module, &emitter->module.globals, SPV_OP_VARIABLE, operands, 3U);

	/* Its place. */
	glsl_module_decorate(&emitter->module, id, SPV_DECORATION_DESCRIPTOR_SET, &binding->set, 1U);
	glsl_module_decorate(&emitter->module, id, SPV_DECORATION_BINDING, &binding->binding, 1U);

	/* Succeeded: the variable. */
	return id;
}

/* Declares the image type of a storage texture, with its capabilities. */
static void
sample_storage(
	struct wgsl_emitter *emitter,
	struct wgsl_picture *picture,
	const struct wgsl_type *texture)
{
	const struct sample_format *format;
	uint32_t operands[SAMPLE_IMAGE_TYPE_OPERANDS];
	uint32_t component_id;
	uint32_t dimension;
	uint32_t arrayed;
	uint32_t dim;

	/* bgra8unorm and what has no Image Format need a feature this browser has not. */
	format = &sample_formats[texture->detail >> WGSL_TEXTURE_FORMAT_SHIFT];
	if (format->format == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, SAMPLE_FORMAT_REFUSED);
	if (format->extended != 0)
		wgsl_emit_capability(emitter, SAMPLE_CAPABILITY_EXTENDED_FORMATS, &emitter->extended_formats);

	/* The dimension: 1d, 2d, 2d array or 3d. */
	dimension = texture->detail & ((1U << WGSL_TEXTURE_FORMAT_SHIFT) - 1U);
	arrayed = 0U;
	dim = SAMPLE_DIM_2D;
	if (dimension == WGSL_DIMENSION_1D) {
		dim = SAMPLE_DIM_1D;
		wgsl_emit_capability(emitter, SAMPLE_CAPABILITY_IMAGE_1D, &emitter->image_1d);
	}
	if (dimension == WGSL_DIMENSION_2D_ARRAY)
		arrayed = 1U;
	if (dimension == WGSL_DIMENSION_3D)
		dim = SAMPLE_DIM_3D;

	/* OpTypeImage of texels of the format, not a sampled one. */
	component_id = wgsl_emit_type(emitter, format->component, WGSL_FORM_VALUE);
	operands[0] = 0U;
	operands[1] = component_id;
	operands[2] = dim;
	operands[3] = 0U;
	operands[4] = arrayed;
	operands[5] = 0U;
	operands[6] = SAMPLE_STORAGE;
	operands[7] = format->format;
	picture->image = glsl_module_declare(&emitter->module, SPV_OP_TYPE_IMAGE, operands, SAMPLE_IMAGE_TYPE_OPERANDS, 0);
	picture->sampled = 0U;
}

/* The place the request gives a row's texture with its sampler, or NULL. */
static const struct wgsl_binding *
sample_binding(
	const struct wgsl_emitter *emitter,
	const struct wgsl_binding *row)
{
	const struct wgsl_binding *binding;
	uint32_t index;

	/* The entry of the same texture and sampler. */
	for (index = 0U; index < emitter->request->binding_count; index++) {
		binding = &emitter->request->bindings[index];
		if (binding->variable == row->variable && binding->sampler == row->sampler)
			return binding;
	}

	/* None was given. */
	return NULL;
}

/* Declares the image type of a sampled, multisampled, depth or external texture, with its capabilities. */
static uint32_t
sample_image_type(
	struct wgsl_emitter *emitter,
	const struct wgsl_type *texture,
	int compares)
{
	uint32_t operands[SAMPLE_IMAGE_TYPE_OPERANDS];
	uint32_t dimension;
	uint32_t component;
	uint32_t component_id;
	uint32_t depth;
	uint32_t arrayed;
	uint32_t samples;
	uint32_t dim;
	uint32_t id;

	/* The kind of the texels: a depth texture's are f32. */
	component = texture->element;
	if (texture->kind == WGSL_TYPE_TEXTURE_DEPTH || texture->kind == WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED)
		component = WGSL_TYPE_F32;
	if (texture->kind == WGSL_TYPE_TEXTURE_EXTERNAL)
		component = WGSL_TYPE_F32;
	component_id = wgsl_emit_type(emitter, component, WGSL_FORM_VALUE);

	/* The dimension and whether it is an array of them; an external texture is a flat 2d one. */
	dimension = texture->detail & ((1U << WGSL_TEXTURE_FORMAT_SHIFT) - 1U);
	if (texture->kind == WGSL_TYPE_TEXTURE_EXTERNAL)
		dimension = WGSL_DIMENSION_2D;
	arrayed = 0U;
	switch (dimension) {
	case WGSL_DIMENSION_1D:
		dim = SAMPLE_DIM_1D;
		wgsl_emit_capability(emitter, SPV_CAPABILITY_SAMPLED_1D, &emitter->module.sampled_1d);
		break;
	case WGSL_DIMENSION_2D_ARRAY:
		dim = SAMPLE_DIM_2D;
		arrayed = 1U;
		break;
	case WGSL_DIMENSION_3D:
		dim = SAMPLE_DIM_3D;
		break;
	case WGSL_DIMENSION_CUBE:
		dim = SAMPLE_DIM_CUBE;
		break;
	case WGSL_DIMENSION_CUBE_ARRAY:
		dim = SAMPLE_DIM_CUBE;
		arrayed = 1U;
		wgsl_emit_capability(emitter, SPV_CAPABILITY_SAMPLED_CUBE_ARRAY, &emitter->module.sampled_cube_array);
		break;
	default:
		dim = SAMPLE_DIM_2D;
		break;
	}

	/* Whether it compares and whether it has several samples. */
	depth = 0U;
	if (compares != 0)
		depth = 1U;
	samples = 0U;
	if (texture->kind == WGSL_TYPE_TEXTURE_MULTISAMPLED || texture->kind == WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED)
		samples = 1U;

	/* OpTypeImage, one for each kind of image. */
	operands[0] = 0U;
	operands[1] = component_id;
	operands[2] = dim;
	operands[3] = depth;
	operands[4] = arrayed;
	operands[5] = samples;
	operands[6] = SAMPLE_SAMPLED;
	operands[7] = SAMPLE_FORMAT_UNKNOWN;
	id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_IMAGE, operands, SAMPLE_IMAGE_TYPE_OPERANDS, 0);

	/* Succeeded: the image's type. */
	return id;
}

/* The type a texture or a sampler expression is, through the reference to a variable of the module. */
static const struct wgsl_type *
sample_store(
	const struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* A variable's name is a reference in the handle space; a parameter's is the handle itself. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_REFERENCE)
		found = wgsl_type_at(&emitter->checked->types, found->element);

	/* Succeeded: the handle's type. */
	return found;
}

/* Whether a sampler variable is a comparison sampler. */
static int
sample_compares(
	const struct wgsl_emitter *emitter,
	uint32_t sampler)
{
	const struct wgsl_type *found;

	/* No sampler compares nothing. */
	if (sampler == 0U)
		return 0;

	/* The variable's type. */
	found = sample_store(emitter, emitter->checked->node_types[sampler]);
	if (found->kind != WGSL_TYPE_SAMPLER_COMPARISON)
		return 0;

	/* Succeeded: it compares. */
	return 1;
}

/*
 * Writes the arguments of a call left to right, in the order every texture
 * function takes them: a component, the texture, the sampler, the
 * coordinates, the layer, the function's own and the offset.
 */
static void
sample_arguments(
	struct wgsl_emitter *emitter,
	uint32_t node,
	struct sample_call *call)
{
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	uint32_t argument;
	uint32_t texture;
	uint32_t sampler;
	uint32_t dimension;
	uint32_t layer;

	/* textureGather of a texture that is no depth texture names a channel first. */
	nodes = emitter->tree->nodes;
	argument = nodes[node].b;
	if (call->name == WGSL_NAME_TEXTURE_GATHER) {
		found = sample_store(emitter, emitter->checked->node_types[argument]);
		if (found->kind < WGSL_TYPE_TEXTURE_SAMPLED || found->kind > WGSL_TYPE_TEXTURE_EXTERNAL) {
			call->component = sample_component(emitter, argument);
			argument = nodes[argument].next;
		}
	}

	/* The texture and the sampler are variables, and their picture is found. */
	texture = wgsl_emit_handle(emitter, argument);
	argument = nodes[argument].next;
	sampler = wgsl_emit_handle(emitter, argument);
	argument = nodes[argument].next;
	found = sample_store(emitter, emitter->checked->node_types[texture]);
	if (found->kind == WGSL_TYPE_TEXTURE_DEPTH) {
		call->depth = 1;
		if (call->name == WGSL_NAME_TEXTURE_GATHER)
			call->component = wgsl_emit_int(emitter, 0);
	}
	dimension = found->detail & ((1U << WGSL_TEXTURE_FORMAT_SHIFT) - 1U);
	call->picture = wgsl_emit_picture(emitter, texture, sampler);
	if (call->picture == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNBOUND);

	/* The coordinates, and the layer of an array after them as an f32. */
	call->coordinates_type = wgsl_emit_type_of(emitter, argument);
	call->coordinates = wgsl_emit_value(emitter, argument);
	argument = nodes[argument].next;
	if (dimension == WGSL_DIMENSION_2D_ARRAY || dimension == WGSL_DIMENSION_CUBE_ARRAY) {
		layer = sample_float(emitter, argument);
		argument = nodes[argument].next;
		call->coordinates = wgsl_emit_coordinates(emitter, call->coordinates, layer, call->coordinates_type);
	}

	/* The function's own arguments and the offset. */
	sample_own(emitter, argument, call);
}

/*
 * Writes what a function takes after the layer: a bias, a level, a reference
 * or two gradients, then the offset.
 */
static void
sample_own(
	struct wgsl_emitter *emitter,
	uint32_t argument,
	struct sample_call *call)
{
	const struct wgsl_node *nodes;

	/* The function's own argument or arguments. */
	nodes = emitter->tree->nodes;
	switch (call->name) {
	case WGSL_NAME_TEXTURE_SAMPLE_BIAS:
	case WGSL_NAME_TEXTURE_SAMPLE_COMPARE:
	case WGSL_NAME_TEXTURE_SAMPLE_COMPARE_LEVEL:
	case WGSL_NAME_TEXTURE_GATHER_COMPARE:
		call->extra[0] = wgsl_emit_value(emitter, argument);
		argument = nodes[argument].next;
		break;
	case WGSL_NAME_TEXTURE_SAMPLE_LEVEL:
		/* A depth texture's level is an integer, and SPIR-V takes it as f32. */
		call->extra[0] = sample_float(emitter, argument);
		argument = nodes[argument].next;
		break;
	case WGSL_NAME_TEXTURE_SAMPLE_GRAD:
		call->extra[0] = wgsl_emit_value(emitter, argument);
		argument = nodes[argument].next;
		call->extra[1] = wgsl_emit_value(emitter, argument);
		argument = nodes[argument].next;
		break;
	default:
		break;
	}

	/* The offset, which SPIR-V takes only as a constant. */
	if (argument == 0U)
		return;
	if (emitter->checked->node_constants[argument] == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	call->offset = wgsl_emit_value(emitter, argument);
}

/* The constant of the channel textureGather names, which the check has worked out. */
static uint32_t
sample_component(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	union wgsl_slot slot;
	uint32_t number;
	uint32_t id;

	/* The component is from 0 to 3. */
	number = emitter->checked->node_constants[node];
	if (number == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	slot = wgsl_value_slot(&emitter->checked->values, number, 0U);
	id = wgsl_emit_int(emitter, (int32_t)slot.integer);

	/* Succeeded: the channel. */
	return id;
}

/* The value of an argument as an f32. */
static uint32_t
sample_float(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t type;
	uint32_t value;
	uint32_t id;

	/* The value, converted from its kind. */
	type = wgsl_emit_type_of(emitter, node);
	value = wgsl_emit_value(emitter, node);
	id = wgsl_emit_convert(emitter, value, type, WGSL_TYPE_F32);

	/* Succeeded: the f32. */
	return id;
}

/* textureSample, textureSampleBias, textureSampleLevel and textureSampleGrad. */
static uint32_t
sample_colour(
	struct wgsl_emitter *emitter,
	const struct sample_call *call)
{
	uint32_t before[2];
	uint32_t operands[3];
	uint32_t opcode;
	uint32_t mask;
	uint32_t count;
	uint32_t type_id;
	uint32_t component_id;
	uint32_t id;

	/* The operands of the function, and whether the level is implicit. */
	opcode = SPV_OP_IMAGE_SAMPLE_IMPLICIT_LOD;
	mask = 0U;
	count = 0U;
	switch (call->name) {
	case WGSL_NAME_TEXTURE_SAMPLE_BIAS:
		/* The bias is held between the bounds WGSL gives. */
		mask = SPV_IMAGE_OPERAND_BIAS;
		operands[0] = call->extra[0];
		operands[1] = wgsl_emit_float(emitter, SAMPLE_BIAS_LOW);
		operands[2] = wgsl_emit_float(emitter, SAMPLE_BIAS_HIGH);
		type_id = wgsl_emit_type(emitter, WGSL_TYPE_F32, WGSL_FORM_VALUE);
		operands[0] = wgsl_emit_ext(emitter, SAMPLE_FCLAMP, type_id, operands, 3U);
		count = 1U;
		break;
	case WGSL_NAME_TEXTURE_SAMPLE_LEVEL:
		opcode = SPV_OP_IMAGE_SAMPLE_EXPLICIT_LOD;
		mask = SPV_IMAGE_OPERAND_LOD;
		operands[0] = call->extra[0];
		count = 1U;
		break;
	case WGSL_NAME_TEXTURE_SAMPLE_GRAD:
		opcode = SPV_OP_IMAGE_SAMPLE_EXPLICIT_LOD;
		mask = SPV_IMAGE_OPERAND_GRAD;
		operands[0] = call->extra[0];
		operands[1] = call->extra[1];
		count = 2U;
		break;
	default:
		break;
	}

	/* The sample, always four f32 values. */
	before[0] = sample_load(emitter, call->picture);
	before[1] = call->coordinates;
	type_id = wgsl_emit_vector_type(emitter, WGSL_TYPE_F32, 4U);
	id = sample_instruction(emitter, opcode, type_id, before, 2U, mask, operands, count, call->offset);

	/* A depth texture gives the first of them alone. */
	if (call->depth == 0)
		return id;
	component_id = wgsl_emit_type(emitter, WGSL_TYPE_F32, WGSL_FORM_VALUE);
	operands[0] = id;
	operands[1] = 0U;
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, component_id, operands, 2U);

	/* Succeeded: the depth. */
	return id;
}

/* textureSampleCompare, and textureSampleCompareLevel, which samples level 0. */
static uint32_t
sample_reference(
	struct wgsl_emitter *emitter,
	const struct sample_call *call)
{
	uint32_t before[3];
	uint32_t level;
	uint32_t opcode;
	uint32_t mask;
	uint32_t count;
	uint32_t type_id;
	uint32_t id;

	/* The implicit level, or level 0 said. */
	opcode = SPV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD;
	mask = 0U;
	count = 0U;
	level = 0U;
	if (call->name == WGSL_NAME_TEXTURE_SAMPLE_COMPARE_LEVEL) {
		opcode = SPV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD;
		mask = SPV_IMAGE_OPERAND_LOD;
		level = wgsl_emit_float(emitter, 0.0f);
		count = 1U;
	}

	/* The comparison, one f32. */
	before[0] = sample_load(emitter, call->picture);
	before[1] = call->coordinates;
	before[2] = call->extra[0];
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_F32, WGSL_FORM_VALUE);
	id = sample_instruction(emitter, opcode, type_id, before, 3U, mask, &level, count, call->offset);

	/* Succeeded: the result. */
	return id;
}

/* textureGather and textureGatherCompare: one channel, or one comparison, of four texels. */
static uint32_t
sample_gather(
	struct wgsl_emitter *emitter,
	const struct sample_call *call)
{
	uint32_t before[3];
	uint32_t opcode;
	uint32_t type_id;
	uint32_t id;

	/* The channel of a gather, or the reference of a comparing one. */
	before[0] = sample_load(emitter, call->picture);
	before[1] = call->coordinates;
	opcode = SPV_OP_IMAGE_GATHER;
	before[2] = call->component;
	if (call->name == WGSL_NAME_TEXTURE_GATHER_COMPARE) {
		opcode = SPV_OP_IMAGE_DREF_GATHER;
		before[2] = call->extra[0];
	}

	/* Four values of the texture's kind. */
	type_id = wgsl_emit_type(emitter, call->type, WGSL_FORM_VALUE);
	id = sample_instruction(emitter, opcode, type_id, before, 3U, 0U, NULL, 0U, call->offset);

	/* Succeeded: the four. */
	return id;
}

/*
 * textureSampleBaseClampToEdge of a texture_2d: the coordinates held half a
 * texel of level 0 inside the edges, then level 0 sampled.
 */
static uint32_t
sample_clamped(
	struct wgsl_emitter *emitter,
	const struct sample_call *call)
{
	uint32_t before[2];
	uint32_t operands[3];
	uint32_t sampled;
	uint32_t image;
	uint32_t size_type;
	uint32_t vector_type;
	uint32_t size;
	uint32_t half;
	uint32_t high;
	uint32_t one;
	uint32_t level;
	uint32_t type_id;
	uint32_t id;

	/* The size of level 0, as f32. */
	wgsl_emit_capability(emitter, SPV_CAPABILITY_IMAGE_QUERY, &emitter->module.image_query);
	sampled = sample_load(emitter, call->picture);
	image = wgsl_emit_op(emitter, SPV_OP_IMAGE, call->picture->image, &sampled, 1U);
	size_type = wgsl_emit_vector_type(emitter, WGSL_TYPE_I32, 2U);
	operands[0] = image;
	operands[1] = wgsl_emit_int(emitter, 0);
	size = wgsl_emit_op(emitter, SPV_OP_IMAGE_QUERY_SIZE_LOD, size_type, operands, 2U);
	vector_type = wgsl_emit_vector_type(emitter, WGSL_TYPE_F32, 2U);
	size = wgsl_emit_op(emitter, SPV_OP_CONVERT_S_TO_F, vector_type, &size, 1U);

	/* half = 0.5 / size, and the coordinates held from half to 1 - half. */
	half = wgsl_emit_filled(emitter, WGSL_TYPE_F32, 2U, SAMPLE_BITS_HALF);
	half = wgsl_emit_binary(emitter, WGSL_TOKEN_SLASH, call->coordinates_type, half, size, 0);
	one = wgsl_emit_filled(emitter, WGSL_TYPE_F32, 2U, SAMPLE_BITS_ONE);
	high = wgsl_emit_binary(emitter, WGSL_TOKEN_MINUS, call->coordinates_type, one, half, 0);
	operands[0] = call->coordinates;
	operands[1] = half;
	operands[2] = high;
	before[1] = wgsl_emit_ext(emitter, SAMPLE_FCLAMP, vector_type, operands, 3U);

	/* Level 0 sampled there. */
	before[0] = sampled;
	level = wgsl_emit_float(emitter, 0.0f);
	type_id = wgsl_emit_vector_type(emitter, WGSL_TYPE_F32, 4U);
	id = sample_instruction(emitter, SPV_OP_IMAGE_SAMPLE_EXPLICIT_LOD, type_id, before, 2U, SPV_IMAGE_OPERAND_LOD, &level, 1U, 0U);

	/* Succeeded: the sample. */
	return id;
}

/* Loads a picture's sampled image, anew at each use so that no id crosses a block. */
static uint32_t
sample_load(
	struct wgsl_emitter *emitter,
	const struct wgsl_picture *picture)
{
	uint32_t id;

	/* OpLoad of the variable. */
	id = wgsl_emit_op(emitter, SPV_OP_LOAD, picture->sampled, &picture->variable, 1U);

	/* Succeeded: the sampled image. */
	return id;
}

/*
 * An instruction on an image: what comes before the mask, then the mask and
 * its operands in the order of its bits, the constant offset last.
 */
static uint32_t
sample_instruction(
	struct wgsl_emitter *emitter,
	uint32_t opcode,
	uint32_t type_id,
	const uint32_t *before,
	uint32_t before_count,
	uint32_t mask,
	const uint32_t *operands,
	uint32_t operand_count,
	uint32_t offset)
{
	uint32_t words[SAMPLE_OPERANDS];
	uint32_t count;
	uint32_t index;
	uint32_t id;

	/* What the instruction always takes. */
	for (count = 0U; count < before_count; count++)
		words[count] = before[count];

	/* The mask and its operands, when there is one. */
	if (offset != 0U)
		mask |= SPV_IMAGE_OPERAND_CONST_OFFSET;
	if (mask != 0U) {
		words[count] = mask;
		count++;
		for (index = 0U; index < operand_count; index++) {
			words[count] = operands[index];
			count++;
		}
		if (offset != 0U) {
			words[count] = offset;
			count++;
		}
	}
	id = wgsl_emit_op(emitter, opcode, type_id, words, count);

	/* Succeeded: the result. */
	return id;
}
