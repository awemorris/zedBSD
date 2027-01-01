/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of the texture functions of WGSL.
 *
 * Every one of them takes its arguments in one order: a component, the
 * texture, a sampler, the coordinates, the layer of an array, one more
 * argument and an offset, of which each function takes some.  A row of the
 * table says which; the texture's type alone picks the row, so no argument is
 * tried twice.  None of these functions is const, so each call that gives a
 * value gives it when the shader runs.
 */

#include "wgsl/builtin.h"

#include <errno.h>
#include <string.h>

/* The shapes of the textures, a bit each in a row. */
#define TEXTURE_BIT(shape)	(1U << (shape))
#define TEXTURE_SAMPLED_ALL	0x0003fU
#define TEXTURE_SAMPLED_PLANAR	(TEXTURE_BIT(TEXTURE_2D) | TEXTURE_BIT(TEXTURE_2D_ARRAY) | TEXTURE_BIT(TEXTURE_CUBE) | TEXTURE_BIT(TEXTURE_CUBE_ARRAY))
#define TEXTURE_DEPTH_ALL	(TEXTURE_BIT(TEXTURE_DEPTH_2D) | TEXTURE_BIT(TEXTURE_DEPTH_2D_ARRAY) | TEXTURE_BIT(TEXTURE_DEPTH_CUBE) | TEXTURE_BIT(TEXTURE_DEPTH_CUBE_ARRAY))
#define TEXTURE_STORAGE_ALL	(TEXTURE_BIT(TEXTURE_STORAGE_1D) | TEXTURE_BIT(TEXTURE_STORAGE_2D) | TEXTURE_BIT(TEXTURE_STORAGE_2D_ARRAY) | TEXTURE_BIT(TEXTURE_STORAGE_3D))
#define TEXTURE_ALL		((1U << TEXTURE_SHAPES) - 1U)
#define TEXTURE_ARRAYED		(TEXTURE_BIT(TEXTURE_2D_ARRAY) | TEXTURE_BIT(TEXTURE_CUBE_ARRAY) | TEXTURE_BIT(TEXTURE_DEPTH_2D_ARRAY) | TEXTURE_BIT(TEXTURE_DEPTH_CUBE_ARRAY) | TEXTURE_BIT(TEXTURE_STORAGE_2D_ARRAY))
#define TEXTURE_OFFSETTABLE	(TEXTURE_BIT(TEXTURE_2D) | TEXTURE_BIT(TEXTURE_2D_ARRAY) | TEXTURE_BIT(TEXTURE_3D) | TEXTURE_BIT(TEXTURE_DEPTH_2D) | TEXTURE_BIT(TEXTURE_DEPTH_2D_ARRAY))

/* The flags of a row. */
#define TEXTURE_COMPONENT	0x01U	/* a constant component comes before the texture */
#define TEXTURE_OFFSET		0x02U	/* a constant offset may come last, for the shapes that take one */
#define TEXTURE_NO_COORDS	0x04U	/* no coordinates, nor a layer */
#define TEXTURE_FLOAT_ONLY	0x08U	/* a sampled texture must be of f32 */
#define TEXTURE_READS		0x10U	/* a storage texture must be readable */
#define TEXTURE_WRITES		0x20U	/* a storage texture must be writable */

/* The kinds a coordinate, a layer, a level or a sample number may be. */
#define TEXTURE_INTEGERS	((1U << WGSL_TYPE_I32) | (1U << WGSL_TYPE_U32))
#define TEXTURE_I32		(1U << WGSL_TYPE_I32)
#define TEXTURE_F32		(1U << WGSL_TYPE_F32)

/* The least and the greatest offset, and the greatest component. */
#define TEXTURE_OFFSET_LOW	(-8)
#define TEXTURE_OFFSET_HIGH	7
#define TEXTURE_COMPONENT_HIGH	3

/* The texture types as the functions tell them apart. */
enum texture_shape {
	TEXTURE_1D,
	TEXTURE_2D,
	TEXTURE_2D_ARRAY,
	TEXTURE_3D,
	TEXTURE_CUBE,
	TEXTURE_CUBE_ARRAY,
	TEXTURE_MULTISAMPLED,
	TEXTURE_DEPTH_2D,
	TEXTURE_DEPTH_2D_ARRAY,
	TEXTURE_DEPTH_CUBE,
	TEXTURE_DEPTH_CUBE_ARRAY,
	TEXTURE_DEPTH_MULTISAMPLED,
	TEXTURE_STORAGE_1D,
	TEXTURE_STORAGE_2D,
	TEXTURE_STORAGE_2D_ARRAY,
	TEXTURE_STORAGE_3D,
	TEXTURE_EXTERNAL,
	TEXTURE_SHAPES
};

/* The sampler a row takes. */
enum texture_sampler {
	TEXTURE_NO_SAMPLER,
	TEXTURE_SAMPLER,
	TEXTURE_COMPARISON
};

/* The argument after the layer. */
enum texture_extra {
	TEXTURE_NONE,
	TEXTURE_BIAS,		/* f32 */
	TEXTURE_LEVEL_F,	/* a level as f32 */
	TEXTURE_LEVEL_I,	/* a level or a sample number as an integer */
	TEXTURE_GRAD,		/* two derivatives shaped as the coordinates */
	TEXTURE_DEPTH_REF,	/* the value to compare with, f32 */
	TEXTURE_VALUE		/* the texel to store */
};

/* What a row gives. */
enum texture_result {
	TEXTURE_SIZE,		/* u32, vec2 or vec3 of u32, by the dimension */
	TEXTURE_COUNT,		/* u32 */
	TEXTURE_TEXEL,		/* vec4 of the texture's kind */
	TEXTURE_VEC4F,
	TEXTURE_FLOAT,		/* f32 */
	TEXTURE_GATHERED,	/* vec4 of the sample type */
	TEXTURE_NOTHING
};

/* One way of calling a texture function. */
struct texture_row {
	uint16_t name;		/* enum wgsl_predeclared */
	uint32_t textures;	/* the shapes it takes, a bit each */
	uint8_t sampler;	/* enum texture_sampler */
	uint8_t flags;		/* TEXTURE_COMPONENT and the others */
	uint8_t coords;		/* the kind of the coordinates: WGSL_TYPE_F32, or WGSL_TYPE_I32 for i32 or u32 */
	uint8_t extra;		/* enum texture_extra */
	uint8_t result;		/* enum texture_result */
};

/* One call of a texture function, as it is worked through. */
struct texture_call {
	uint32_t node;
	uint32_t arguments[WGSL_BUILTIN_MOST];
	uint32_t count;
	uint32_t position;	/* where the texture is among the arguments */
	uint32_t at;		/* the argument being checked */
	uint32_t shape;		/* enum texture_shape */
	uint32_t texture;	/* the texture's type */
	uint32_t sample;	/* the sample type, or the kind of the texel format */
	uint32_t access;	/* a storage texture's access, or WGSL_ACCESS_NONE */
};

static const struct texture_row texture_rows[] = {
	{WGSL_NAME_TEXTURE_DIMENSIONS, TEXTURE_ALL, TEXTURE_NO_SAMPLER, TEXTURE_NO_COORDS, 0, TEXTURE_NONE, TEXTURE_SIZE},
	{WGSL_NAME_TEXTURE_DIMENSIONS, TEXTURE_SAMPLED_ALL | TEXTURE_DEPTH_ALL, TEXTURE_NO_SAMPLER, TEXTURE_NO_COORDS, 0, TEXTURE_LEVEL_I, TEXTURE_SIZE},
	{WGSL_NAME_TEXTURE_GATHER, TEXTURE_SAMPLED_PLANAR, TEXTURE_SAMPLER, TEXTURE_COMPONENT | TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_NONE, TEXTURE_GATHERED},
	{WGSL_NAME_TEXTURE_GATHER, TEXTURE_DEPTH_ALL, TEXTURE_SAMPLER, TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_NONE, TEXTURE_VEC4F},
	{WGSL_NAME_TEXTURE_GATHER_COMPARE, TEXTURE_DEPTH_ALL, TEXTURE_COMPARISON, TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_DEPTH_REF, TEXTURE_VEC4F},
	{WGSL_NAME_TEXTURE_LOAD, TEXTURE_BIT(TEXTURE_1D) | TEXTURE_BIT(TEXTURE_2D) | TEXTURE_BIT(TEXTURE_2D_ARRAY) | TEXTURE_BIT(TEXTURE_3D) | TEXTURE_BIT(TEXTURE_MULTISAMPLED),
	 TEXTURE_NO_SAMPLER, 0, WGSL_TYPE_I32, TEXTURE_LEVEL_I, TEXTURE_TEXEL},
	{WGSL_NAME_TEXTURE_LOAD, TEXTURE_BIT(TEXTURE_DEPTH_2D) | TEXTURE_BIT(TEXTURE_DEPTH_2D_ARRAY) | TEXTURE_BIT(TEXTURE_DEPTH_MULTISAMPLED),
	 TEXTURE_NO_SAMPLER, 0, WGSL_TYPE_I32, TEXTURE_LEVEL_I, TEXTURE_FLOAT},
	{WGSL_NAME_TEXTURE_LOAD, TEXTURE_BIT(TEXTURE_EXTERNAL), TEXTURE_NO_SAMPLER, 0, WGSL_TYPE_I32, TEXTURE_NONE, TEXTURE_TEXEL},
	{WGSL_NAME_TEXTURE_LOAD, TEXTURE_STORAGE_ALL, TEXTURE_NO_SAMPLER, TEXTURE_READS, WGSL_TYPE_I32, TEXTURE_NONE, TEXTURE_TEXEL},
	{WGSL_NAME_TEXTURE_NUM_LAYERS, TEXTURE_ARRAYED, TEXTURE_NO_SAMPLER, TEXTURE_NO_COORDS, 0, TEXTURE_NONE, TEXTURE_COUNT},
	{WGSL_NAME_TEXTURE_NUM_LEVELS, TEXTURE_SAMPLED_ALL | TEXTURE_DEPTH_ALL, TEXTURE_NO_SAMPLER, TEXTURE_NO_COORDS, 0, TEXTURE_NONE, TEXTURE_COUNT},
	{WGSL_NAME_TEXTURE_NUM_SAMPLES, TEXTURE_BIT(TEXTURE_MULTISAMPLED) | TEXTURE_BIT(TEXTURE_DEPTH_MULTISAMPLED),
	 TEXTURE_NO_SAMPLER, TEXTURE_NO_COORDS, 0, TEXTURE_NONE, TEXTURE_COUNT},
	{WGSL_NAME_TEXTURE_SAMPLE, TEXTURE_SAMPLED_ALL, TEXTURE_SAMPLER, TEXTURE_FLOAT_ONLY | TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_NONE, TEXTURE_VEC4F},
	{WGSL_NAME_TEXTURE_SAMPLE, TEXTURE_DEPTH_ALL, TEXTURE_SAMPLER, TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_NONE, TEXTURE_FLOAT},
	{WGSL_NAME_TEXTURE_SAMPLE_BIAS, TEXTURE_SAMPLED_ALL & ~TEXTURE_BIT(TEXTURE_1D), TEXTURE_SAMPLER,
	 TEXTURE_FLOAT_ONLY | TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_BIAS, TEXTURE_VEC4F},
	{WGSL_NAME_TEXTURE_SAMPLE_COMPARE, TEXTURE_DEPTH_ALL, TEXTURE_COMPARISON, TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_DEPTH_REF, TEXTURE_FLOAT},
	{WGSL_NAME_TEXTURE_SAMPLE_COMPARE_LEVEL, TEXTURE_DEPTH_ALL, TEXTURE_COMPARISON, TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_DEPTH_REF, TEXTURE_FLOAT},
	{WGSL_NAME_TEXTURE_SAMPLE_GRAD, TEXTURE_SAMPLED_ALL & ~TEXTURE_BIT(TEXTURE_1D), TEXTURE_SAMPLER,
	 TEXTURE_FLOAT_ONLY | TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_GRAD, TEXTURE_VEC4F},
	{WGSL_NAME_TEXTURE_SAMPLE_LEVEL, TEXTURE_SAMPLED_ALL, TEXTURE_SAMPLER, TEXTURE_FLOAT_ONLY | TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_LEVEL_F, TEXTURE_VEC4F},
	{WGSL_NAME_TEXTURE_SAMPLE_LEVEL, TEXTURE_DEPTH_ALL, TEXTURE_SAMPLER, TEXTURE_OFFSET, WGSL_TYPE_F32, TEXTURE_LEVEL_I, TEXTURE_FLOAT},
	{WGSL_NAME_TEXTURE_SAMPLE_BASE_CLAMP_TO_EDGE, TEXTURE_BIT(TEXTURE_2D) | TEXTURE_BIT(TEXTURE_EXTERNAL), TEXTURE_SAMPLER,
	 TEXTURE_FLOAT_ONLY, WGSL_TYPE_F32, TEXTURE_NONE, TEXTURE_VEC4F},
	{WGSL_NAME_TEXTURE_STORE, TEXTURE_STORAGE_ALL, TEXTURE_NO_SAMPLER, TEXTURE_WRITES, WGSL_TYPE_I32, TEXTURE_VALUE, TEXTURE_NOTHING}
};

/* The components of the coordinates of each shape. */
static const uint8_t texture_coords[TEXTURE_SHAPES] = {1, 2, 2, 3, 3, 3, 2, 2, 2, 3, 3, 2, 1, 2, 2, 3, 2};

/* The kind of the values of each texel format. */
static const uint8_t texture_formats[] = {
	[WGSL_FORMAT_RGBA8UNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RGBA8SNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RGBA8UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_RGBA8SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_RGBA16UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_RGBA16SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_RGBA16FLOAT] = WGSL_TYPE_F32,
	[WGSL_FORMAT_R32UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_R32SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_R32FLOAT] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RG32UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_RG32SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_RG32FLOAT] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RGBA32UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_RGBA32SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_RGBA32FLOAT] = WGSL_TYPE_F32,
	[WGSL_FORMAT_BGRA8UNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RGBA16UNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RGBA16SNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RG8UNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RG8SNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RG8UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_RG8SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_R8UNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_R8SNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_R8UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_R8SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_RG16UNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RG16SNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RG16UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_RG16SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_RG16FLOAT] = WGSL_TYPE_F32,
	[WGSL_FORMAT_R16UNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_R16SNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_R16UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_R16SINT] = WGSL_TYPE_I32,
	[WGSL_FORMAT_R16FLOAT] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RGB10A2UNORM] = WGSL_TYPE_F32,
	[WGSL_FORMAT_RGB10A2UINT] = WGSL_TYPE_U32,
	[WGSL_FORMAT_RG11B10UFLOAT] = WGSL_TYPE_F32
};

static int texture_read(struct wgsl_checker *checker, struct texture_call *call, uint32_t name);
static int texture_shape_of(const struct wgsl_checker *checker, uint32_t type, struct texture_call *call);
static const struct texture_row *texture_pick(const struct texture_call *call, uint32_t name, int *known);
static int texture_fits(const struct texture_row *row, const struct texture_call *call);
static uint32_t texture_expected(const struct texture_row *row, const struct texture_call *call);
static int texture_check(struct wgsl_checker *checker, struct texture_call *call, const struct texture_row *row);
static int texture_component(struct wgsl_checker *checker, struct texture_call *call);
static int texture_sampler_argument(struct wgsl_checker *checker, struct texture_call *call, uint32_t sampler);
static int texture_extra_argument(struct wgsl_checker *checker, struct texture_call *call, const struct texture_row *row);
static int texture_offset(struct wgsl_checker *checker, struct texture_call *call);
static int texture_take(struct wgsl_checker *checker, struct texture_call *call, uint32_t allowed, uint32_t rows);
static int texture_constant(struct wgsl_checker *checker, uint32_t argument, uint32_t rows, int32_t low, int32_t high, const char *text);
static int texture_result(struct wgsl_checker *checker, const struct texture_call *call, const struct texture_row *row);
static int texture_vector(struct wgsl_checker *checker, uint32_t node, uint32_t kind, uint32_t rows, uint32_t *type);

/*
 * Works out a CALL node of a texture function, whose arguments have been
 * worked out.
 */
int
wgsl_builtin_texture(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t name)
{
	const struct texture_row *row;
	struct texture_call call;
	int known;
	int status;

	/* The arguments, the texture among them and its shape. */
	memset(&call, 0, sizeof(call));
	call.node = node;
	call.count = wgsl_builtin_arguments(checker, node, call.arguments);
	status = texture_read(checker, &call, name);
	if (status != 0)
		return status;

	/* The texture's type picks the row; a shape no row takes does not fit. */
	row = texture_pick(&call, name, &known);
	if (row == NULL) {
		if (known != 0)
			status = wgsl_check_refuse(checker, node, WGSL_BUILTIN_WRONG_COUNT);
		else
			status = wgsl_check_refuse(checker, node, WGSL_BUILTIN_NOT_FIT);
		return status;
	}

	/* The arguments must be those of the row, in their order. */
	status = texture_check(checker, &call, row);
	if (status != 0)
		return status;

	/* What the row gives. */
	status = texture_result(checker, &call, row);
	if (status != 0)
		return status;

	/* Succeeded: the texture function's call. */
	return 0;
}

/* Loads the arguments and finds the texture among them. */
static int
texture_read(
	struct wgsl_checker *checker,
	struct texture_call *call,
	uint32_t name)
{
	uint32_t held[WGSL_BUILTIN_MOST];
	uint32_t index;
	int fits;
	int status;

	/* A call of no argument or of more than any row takes is of the wrong count. */
	if (call->count == 0U || call->count > WGSL_BUILTIN_MOST) {
		status = wgsl_check_refuse(checker, call->node, WGSL_BUILTIN_WRONG_COUNT);
		return status;
	}

	/* Every argument is a value. */
	for (index = 0; index < call->count; index++) {
		status = wgsl_expression_value(checker, call->arguments[index], &held[index]);
		if (status != 0)
			return status;
	}

	/* The texture comes first, but after the component of textureGather. */
	call->position = 0;
	fits = texture_shape_of(checker, held[0], call);
	if (fits == 0 && name == WGSL_NAME_TEXTURE_GATHER) {
		call->position = 1;
		if (call->count <= 1U) {
			status = wgsl_check_refuse(checker, call->node, WGSL_BUILTIN_WRONG_COUNT);
			return status;
		}
		fits = texture_shape_of(checker, held[1], call);
	}
	if (fits == 0) {
		status = wgsl_check_refuse(checker, call->node, WGSL_BUILTIN_NOT_FIT);
		return status;
	}

	/* Succeeded: the arguments are read. */
	return 0;
}

/* Reads a texture type into the call; returns 0 when the type is no texture. */
static int
texture_shape_of(
	const struct wgsl_checker *checker,
	uint32_t type,
	struct texture_call *call)
{
	const struct wgsl_type *found;
	uint32_t dimension;
	uint32_t format;

	/* The external texture is one shape of its own. */
	found = wgsl_type_at(&checker->checked->types, type);
	dimension = found->detail & ((1U << WGSL_TEXTURE_FORMAT_SHIFT) - 1U);
	call->texture = type;
	call->sample = found->element;
	call->access = WGSL_ACCESS_NONE;
	switch (found->kind) {
	case WGSL_TYPE_TEXTURE_SAMPLED:
		call->shape = TEXTURE_1D + dimension;
		break;
	case WGSL_TYPE_TEXTURE_MULTISAMPLED:
		call->shape = TEXTURE_MULTISAMPLED;
		break;
	case WGSL_TYPE_TEXTURE_DEPTH:
		/* The dimensions of the depth textures are 2d, 2d array, cube and cube array. */
		call->shape = TEXTURE_DEPTH_2D;
		if (dimension == WGSL_DIMENSION_2D_ARRAY)
			call->shape = TEXTURE_DEPTH_2D_ARRAY;
		else if (dimension == WGSL_DIMENSION_CUBE)
			call->shape = TEXTURE_DEPTH_CUBE;
		else if (dimension == WGSL_DIMENSION_CUBE_ARRAY)
			call->shape = TEXTURE_DEPTH_CUBE_ARRAY;
		break;
	case WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED:
		call->shape = TEXTURE_DEPTH_MULTISAMPLED;
		break;
	case WGSL_TYPE_TEXTURE_STORAGE:
		/* 1d, 2d, 2d array and 3d follow one another. */
		call->shape = TEXTURE_STORAGE_1D + dimension;
		format = found->detail >> WGSL_TEXTURE_FORMAT_SHIFT;
		call->sample = texture_formats[format];
		call->access = found->count;
		break;
	case WGSL_TYPE_TEXTURE_EXTERNAL:
		call->shape = TEXTURE_EXTERNAL;
		call->sample = WGSL_TYPE_F32;
		break;
	default:
		return 0;
	}

	/* Succeeded: a texture. */
	return 1;
}

/*
 * Gives the row of the name that takes the texture, or NULL; *known tells
 * whether some row takes it with another number of arguments.
 */
static const struct texture_row *
texture_pick(
	const struct texture_call *call,
	uint32_t name,
	int *known)
{
	const struct texture_row *row;
	uint32_t index;
	uint32_t count;
	uint32_t wanted;
	int fits;

	/* At most two rows of one name take one texture, and their counts differ. */
	*known = 0;
	count = (uint32_t)(sizeof(texture_rows) / sizeof(texture_rows[0]));
	for (index = 0; index < count; index++) {
		row = &texture_rows[index];
		if (row->name != name)
			continue;
		fits = texture_fits(row, call);
		if (fits == 0)
			continue;
		*known = 1;
		wanted = texture_expected(row, call);
		if (call->count == wanted)
			return row;
		if (call->count == wanted + 1U &&
		    (row->flags & TEXTURE_OFFSET) != 0U &&
		    (TEXTURE_OFFSETTABLE & TEXTURE_BIT(call->shape)) != 0U)
			return row;
	}

	/* No row has the count. */
	return NULL;
}

/* Whether a row takes the texture, at the position the texture is. */
static int
texture_fits(
	const struct texture_row *row,
	const struct texture_call *call)
{
	uint32_t position;

	/* The shape must be one of the row's. */
	if ((row->textures & TEXTURE_BIT(call->shape)) == 0U)
		return 0;

	/* A component puts the texture second. */
	position = 0;
	if ((row->flags & TEXTURE_COMPONENT) != 0U)
		position = 1;
	if (position != call->position)
		return 0;

	/* A sampled texture that is sampled holds f32. */
	if ((row->flags & TEXTURE_FLOAT_ONLY) != 0U && call->sample != WGSL_TYPE_F32 && call->shape != TEXTURE_EXTERNAL)
		return 0;

	/* A storage texture is read or written as its access allows. */
	if ((row->flags & TEXTURE_READS) != 0U && call->access != WGSL_ACCESS_READ && call->access != WGSL_ACCESS_READ_WRITE)
		return 0;
	if ((row->flags & TEXTURE_WRITES) != 0U && call->access != WGSL_ACCESS_WRITE && call->access != WGSL_ACCESS_READ_WRITE)
		return 0;

	/* Succeeded: the row takes the texture. */
	return 1;
}

/* How many arguments a row takes for the call's texture, without the offset. */
static uint32_t
texture_expected(
	const struct texture_row *row,
	const struct texture_call *call)
{
	uint32_t count;

	/* The texture, what comes before it and what comes after it. */
	count = call->position + 1U;
	if (row->sampler != TEXTURE_NO_SAMPLER)
		count++;
	if ((row->flags & TEXTURE_NO_COORDS) == 0U) {
		count++;
		if ((TEXTURE_ARRAYED & TEXTURE_BIT(call->shape)) != 0U)
			count++;
	}
	if (row->extra == TEXTURE_GRAD)
		count += 2U;
	else if (row->extra != TEXTURE_NONE)
		count++;

	/* Succeeded: the count. */
	return count;
}

/* Checks the arguments of a row one at a time, in their order. */
static int
texture_check(
	struct wgsl_checker *checker,
	struct texture_call *call,
	const struct texture_row *row)
{
	uint32_t coords;
	uint32_t kinds;
	int status;

	/* The component, then the texture. */
	call->at = 0;
	status = 0;
	if ((row->flags & TEXTURE_COMPONENT) != 0U)
		status = texture_component(checker, call);
	if (status != 0)
		return status;
	status = wgsl_builtin_take(checker, call->node, call->arguments[call->at], call->texture);
	if (status != 0)
		return status;
	call->at++;

	/* The sampler. */
	if (row->sampler != TEXTURE_NO_SAMPLER) {
		status = texture_sampler_argument(checker, call, row->sampler);
		if (status != 0)
			return status;
	}

	/* The coordinates and the layer of an array. */
	if ((row->flags & TEXTURE_NO_COORDS) == 0U) {
		coords = texture_coords[call->shape];
		kinds = TEXTURE_F32;
		if (row->coords == WGSL_TYPE_I32)
			kinds = TEXTURE_INTEGERS;
		status = texture_take(checker, call, kinds, coords);
		if (status != 0)
			return status;
		if ((TEXTURE_ARRAYED & TEXTURE_BIT(call->shape)) != 0U) {
			status = texture_take(checker, call, TEXTURE_INTEGERS, 1U);
			if (status != 0)
				return status;
		}
	}

	/* The argument of the row's own, then the offset. */
	status = texture_extra_argument(checker, call, row);
	if (status != 0)
		return status;
	if (call->at < call->count) {
		status = texture_offset(checker, call);
		if (status != 0)
			return status;
	}

	/* Succeeded: every argument fits. */
	return 0;
}

/* textureGather's component: a constant i32 or u32 from 0 to 3. */
static int
texture_component(
	struct wgsl_checker *checker,
	struct texture_call *call)
{
	uint32_t argument;
	int status;

	/* The argument is an integer. */
	argument = call->arguments[call->at];
	status = texture_take(checker, call, TEXTURE_INTEGERS, 1U);
	if (status != 0)
		return status;

	/* It must be known when the shader is made, and name a component. */
	status = texture_constant(checker, argument, 1U, 0, TEXTURE_COMPONENT_HIGH, "the component must be from 0 to 3");
	if (status != 0)
		return status;

	/* Succeeded: the component. */
	return 0;
}

/* The sampler of the row: a sampler or a comparison sampler. */
static int
texture_sampler_argument(
	struct wgsl_checker *checker,
	struct texture_call *call,
	uint32_t sampler)
{
	uint32_t type;
	int status;

	/* The two sampler types are built in, and neither converts to the other. */
	type = WGSL_TYPE_SAMPLER;
	if (sampler == (uint32_t)TEXTURE_COMPARISON)
		type = WGSL_TYPE_SAMPLER_COMPARISON;
	status = wgsl_builtin_take(checker, call->node, call->arguments[call->at], type);
	if (status != 0)
		return status;
	call->at++;

	/* Succeeded: the sampler. */
	return 0;
}

/* The argument a row takes after the layer: a bias, a level, derivatives, a depth or a texel. */
static int
texture_extra_argument(
	struct wgsl_checker *checker,
	struct texture_call *call,
	const struct texture_row *row)
{
	uint32_t coords;
	int status;

	/* Each kind of argument has its own type. */
	coords = texture_coords[call->shape];
	status = 0;
	switch (row->extra) {
	case TEXTURE_BIAS:
	case TEXTURE_LEVEL_F:
	case TEXTURE_DEPTH_REF:
		status = texture_take(checker, call, TEXTURE_F32, 1U);
		break;
	case TEXTURE_LEVEL_I:
		status = texture_take(checker, call, TEXTURE_INTEGERS, 1U);
		break;
	case TEXTURE_GRAD:
		status = texture_take(checker, call, TEXTURE_F32, coords);
		if (status != 0)
			return status;
		status = texture_take(checker, call, TEXTURE_F32, coords);
		break;
	case TEXTURE_VALUE:
		status = texture_take(checker, call, 1U << call->sample, 4U);
		break;
	default:
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the row's argument. */
	return 0;
}

/* The offset: a constant vector of i32 with each component from -8 to 7. */
static int
texture_offset(
	struct wgsl_checker *checker,
	struct texture_call *call)
{
	uint32_t argument;
	uint32_t coords;
	int status;

	/* A vector as long as the coordinates of a 2d or 3d texture. */
	argument = call->arguments[call->at];
	coords = texture_coords[call->shape];
	status = texture_take(checker, call, TEXTURE_I32, coords);
	if (status != 0)
		return status;
	status = texture_constant(checker, argument, coords, TEXTURE_OFFSET_LOW, TEXTURE_OFFSET_HIGH, "an offset must be from -8 to 7");
	if (status != 0)
		return status;

	/* Succeeded: the offset. */
	return 0;
}

/* Takes the next argument as a scalar or a vector of rows components of one of the allowed kinds. */
static int
texture_take(
	struct wgsl_checker *checker,
	struct texture_call *call,
	uint32_t allowed,
	uint32_t rows)
{
	const struct wgsl_type *found;
	struct wgsl_share share;
	uint32_t argument;
	uint32_t held;
	uint32_t kind;
	uint32_t components;
	uint32_t type;
	int status;

	/* The argument's shape and kind. */
	argument = call->arguments[call->at];
	status = wgsl_expression_value(checker, argument, &held);
	if (status != 0)
		return status;
	found = wgsl_type_at(&checker->checked->types, held);
	kind = found->kind;
	components = 1;
	if (kind == WGSL_TYPE_VECTOR) {
		kind = found->element;
		components = found->count;
	}
	if (components != rows || kind < WGSL_TYPE_BOOL || kind > WGSL_TYPE_ABSTRACT_FLOAT) {
		status = wgsl_check_refuse(checker, call->node, WGSL_BUILTIN_NOT_FIT);
		return status;
	}

	/* The kind is concrete: an abstract argument takes the first that it converts to. */
	wgsl_share_begin(&share, allowed);
	wgsl_share_add(&share, kind);
	kind = wgsl_share_choose(&share, 0);
	if (kind == 0U) {
		status = wgsl_check_refuse(checker, call->node, WGSL_BUILTIN_NOT_FIT);
		return status;
	}
	type = kind;
	if (rows > 1U) {
		status = texture_vector(checker, call->node, kind, rows, &type);
		if (status != 0)
			return status;
	}
	status = wgsl_builtin_take(checker, call->node, argument, type);
	if (status != 0)
		return status;
	call->at++;

	/* Succeeded: the argument is taken. */
	return 0;
}

/*
 * Refuses an argument that is no constant expression, or has a component
 * outside the range; where the value is not worked out, the range is not
 * looked at.
 */
static int
texture_constant(
	struct wgsl_checker *checker,
	uint32_t argument,
	uint32_t rows,
	int32_t low,
	int32_t high,
	const char *text)
{
	union wgsl_slot slot;
	uint32_t number;
	uint32_t index;
	int status;

	/* Only a constant expression will do. */
	if (checker->checked->node_stages[argument] != WGSL_STAGE_CONST) {
		status = wgsl_check_refuse(checker, argument, WGSL_BUILTIN_NOT_CONSTANT);
		return status;
	}

	/* Each component must be in the range. */
	number = checker->checked->node_constants[argument];
	if (number == 0U)
		return 0;
	for (index = 0; index < rows; index++) {
		slot = wgsl_value_slot(&checker->checked->values, number, index);
		if (slot.integer < low || slot.integer > high) {
			status = wgsl_check_refuse(checker, argument, text);
			return status;
		}
	}

	/* Succeeded: the argument is a constant in the range. */
	return 0;
}

/* Gives the node the result of a row. */
static int
texture_result(
	struct wgsl_checker *checker,
	const struct texture_call *call,
	const struct texture_row *row)
{
	uint32_t type;
	uint32_t kind;
	uint32_t rows;
	int status;

	/* textureStore gives nothing. */
	if (row->result == TEXTURE_NOTHING) {
		wgsl_expression_give(checker, call->node, 0U, WGSL_STAGE_NONE, 0U);
		return 0;
	}

	/* The kind and the count of the components of the result. */
	kind = WGSL_TYPE_U32;
	rows = 1;
	switch (row->result) {
	case TEXTURE_SIZE:
		rows = 2;
		if (call->shape == TEXTURE_1D || call->shape == TEXTURE_STORAGE_1D)
			rows = 1;
		else if (call->shape == TEXTURE_3D || call->shape == TEXTURE_STORAGE_3D)
			rows = 3;
		break;
	case TEXTURE_TEXEL:
	case TEXTURE_GATHERED:
		kind = call->sample;
		rows = 4;
		break;
	case TEXTURE_VEC4F:
		kind = WGSL_TYPE_F32;
		rows = 4;
		break;
	case TEXTURE_FLOAT:
		kind = WGSL_TYPE_F32;
		break;
	default:
		break;
	}
	type = kind;
	status = 0;
	if (rows > 1U)
		status = texture_vector(checker, call->node, kind, rows, &type);
	if (status != 0)
		return status;
	wgsl_expression_give(checker, call->node, type, WGSL_STAGE_RUNTIME, 0U);

	/* Succeeded: the result. */
	return 0;
}

/* Makes a vector type for a call. */
static int
texture_vector(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t kind,
	uint32_t rows,
	uint32_t *type)
{
	const char *why;
	int status;

	/* The table of types makes it. */
	why = NULL;
	status = wgsl_type_vector(&checker->checked->types, kind, rows, type, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* Succeeded: the vector. */
	return 0;
}
