/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The types that the NAME nodes of a WGSL module name: a name of a structure,
 * an alias or a predeclared type, and a type generator with its template list
 * (vec2<f32>, array<T, n>, ptr<function, T>).  A NAME that names no type keeps
 * no type; a later stage gives it one where it stands for a value or a
 * constructor, and it is refused where a type is wanted.
 */

#include "wgsl/check-internal.h"

#include <errno.h>
#include <stddef.h>

/* The most template arguments a generator takes. */
#define TYPE_ARGUMENTS	3U

/* The text of a template list with too many or too few arguments. */
#define TYPE_WRONG_COUNT	"the wrong number of arguments in '<' and '>'"

/* How a predeclared texture type is made; a name that is no texture has the kind WGSL_TYPE_NONE. */
struct type_texture {
	uint8_t kind;		/* enum wgsl_type_kind */
	uint8_t dimension;	/* enum wgsl_dimension */
};

/* The texture names by their predeclared numbers.  The table is constant, so any thread may read it. */
static const struct type_texture type_textures[WGSL_NAME_TEXTURE_STORAGE_3D + 1] = {
	[WGSL_NAME_TEXTURE_DEPTH_2D] = { WGSL_TYPE_TEXTURE_DEPTH, WGSL_DIMENSION_2D },
	[WGSL_NAME_TEXTURE_DEPTH_2D_ARRAY] = { WGSL_TYPE_TEXTURE_DEPTH, WGSL_DIMENSION_2D_ARRAY },
	[WGSL_NAME_TEXTURE_DEPTH_CUBE] = { WGSL_TYPE_TEXTURE_DEPTH, WGSL_DIMENSION_CUBE },
	[WGSL_NAME_TEXTURE_DEPTH_CUBE_ARRAY] = { WGSL_TYPE_TEXTURE_DEPTH, WGSL_DIMENSION_CUBE_ARRAY },
	[WGSL_NAME_TEXTURE_DEPTH_MULTISAMPLED_2D] = { WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED, WGSL_DIMENSION_2D },
	[WGSL_NAME_TEXTURE_1D] = { WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_1D },
	[WGSL_NAME_TEXTURE_2D] = { WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_2D },
	[WGSL_NAME_TEXTURE_2D_ARRAY] = { WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_2D_ARRAY },
	[WGSL_NAME_TEXTURE_3D] = { WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_3D },
	[WGSL_NAME_TEXTURE_CUBE] = { WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_CUBE },
	[WGSL_NAME_TEXTURE_CUBE_ARRAY] = { WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_CUBE_ARRAY },
	[WGSL_NAME_TEXTURE_MULTISAMPLED_2D] = { WGSL_TYPE_TEXTURE_MULTISAMPLED, WGSL_DIMENSION_2D },
	[WGSL_NAME_TEXTURE_STORAGE_1D] = { WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_1D },
	[WGSL_NAME_TEXTURE_STORAGE_2D] = { WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_2D },
	[WGSL_NAME_TEXTURE_STORAGE_2D_ARRAY] = { WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_2D_ARRAY },
	[WGSL_NAME_TEXTURE_STORAGE_3D] = { WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_3D }
};

static int type_declared(struct wgsl_checker *checker, uint32_t node, uint32_t target);
static int type_predeclared(struct wgsl_checker *checker, uint32_t node, uint32_t number);
static int type_alone(struct wgsl_checker *checker, uint32_t node, uint32_t number);
static int type_short(struct wgsl_checker *checker, uint32_t node, uint32_t number);
static int type_generator(struct wgsl_checker *checker, uint32_t node, uint32_t number);
static int type_array(struct wgsl_checker *checker, uint32_t node, const uint32_t *arguments, uint32_t count);
static int type_array_count(struct wgsl_checker *checker, uint32_t node, enum wgsl_count *kind, uint32_t *count);
static int type_pointer(struct wgsl_checker *checker, uint32_t node, const uint32_t *arguments, uint32_t count);
static int type_storage(struct wgsl_checker *checker, uint32_t node, uint32_t number, const uint32_t *arguments);
static int type_component(struct wgsl_checker *checker, uint32_t node, uint32_t number, uint32_t argument);

/*
 * Gives a NAME node the type it names, when it names one.
 *
 * A template list on a name that takes none is refused, and so are the
 * arguments of a generator that are wrong.  A name of a value or a generator
 * without its list is left without a type.
 */
int
wgsl_type_name(
	struct wgsl_checker *checker,
	uint32_t node)
{
	uint32_t target;
	int status;

	/* A NAME denotes a declaration or a predeclared object. */
	target = checker->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		status = type_predeclared(checker, node, target & ~WGSL_TARGET_PREDECLARED);
	else
		status = type_declared(checker, node, target);
	if (status != 0)
		return status;

	/* Succeeded: the node has its type, or none. */
	return 0;
}

/*
 * Gives the type of a node that must be a type, refusing one that is not.
 */
int
wgsl_type_required(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t *type)
{
	const struct wgsl_predeclared_name *row;
	const struct wgsl_node *written;
	uint32_t target;
	int status;

	/* Only a NAME can name a type. */
	written = &checker->checked->module->nodes[node];
	if (written->kind != WGSL_NODE_NAME) {
		status = wgsl_check_refuse(checker, node, "this is not a type");
		return status;
	}

	/* The type it names was found when it was typed; a value has a type too, but names none. */
	if (checker->checked->node_types[node] != 0 && checker->checked->node_stages[node] == WGSL_STAGE_NONE) {
		*type = checker->checked->node_types[node];
		return 0;
	}

	/* A generator alone needs its arguments. */
	target = checker->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U && written->a == 0) {
		row = wgsl_predeclared_at(target & ~WGSL_TARGET_PREDECLARED);
		if (row->kind == WGSL_PREDECLARED_GENERATOR) {
			status = wgsl_check_refuse(checker, node, "this type needs its arguments in '<' and '>'");
			return status;
		}
	}

	/* Anything else is no type. */
	status = wgsl_check_refuse(checker, node, "this is not a type");
	return status;
}

/*
 * Gives the number of a predeclared name from first to last that a node
 * names, refusing any other node with a text.
 */
int
wgsl_type_enumerant(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t first,
	uint32_t last,
	const char *text,
	uint32_t *number)
{
	uint32_t target;
	uint32_t found;
	int status;

	/* Only a NAME of a predeclared object in the range will do. */
	found = 0;
	if (checker->checked->module->nodes[node].kind == WGSL_NODE_NAME) {
		target = checker->checked->names.targets[node];
		if ((target & WGSL_TARGET_PREDECLARED) != 0U)
			found = target & ~WGSL_TARGET_PREDECLARED;
	}
	if (found < first || found > last) {
		status = wgsl_check_refuse(checker, node, text);
		return status;
	}
	*number = found;

	/* Succeeded: *number is the name's. */
	return 0;
}

/* Types a NAME of a declaration: a structure or an alias names its type, and nothing takes a template list. */
static int
type_declared(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t target)
{
	const struct wgsl_node *nodes;
	int status;

	/* A declaration of the module takes no template list. */
	nodes = checker->checked->module->nodes;
	if (nodes[node].a != 0) {
		status = wgsl_check_refuse(checker, node, "this name takes no arguments in '<' and '>'");
		return status;
	}

	/* Only a structure and an alias are types; they were typed before. */
	if (nodes[target].kind == WGSL_NODE_ALIAS || nodes[target].kind == WGSL_NODE_STRUCT)
		checker->checked->node_types[node] = checker->checked->node_types[target];

	/* Succeeded: the name is typed. */
	return 0;
}

/* Types a NAME of a predeclared object by its kind. */
static int
type_predeclared(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t number)
{
	const struct wgsl_predeclared_name *row;
	uint32_t list;
	int takes;
	int status;

	/* Only a generator and bitcast take a template list. */
	row = wgsl_predeclared_at(number);
	list = checker->checked->module->nodes[node].a;
	takes = 0;
	if (row->kind == WGSL_PREDECLARED_GENERATOR)
		takes = 1;
	else if (number == WGSL_NAME_BITCAST)
		takes = 1;
	if (list != 0 && takes == 0) {
		status = wgsl_check_refuse(checker, node, "this name takes no arguments in '<' and '>'");
		return status;
	}

	/* The types and the aliases are types; a generator is one with its list. */
	status = 0;
	if (row->kind == WGSL_PREDECLARED_TYPE)
		status = type_alone(checker, node, number);
	else if (row->kind == WGSL_PREDECLARED_ALIAS)
		status = type_short(checker, node, number);
	else if (row->kind == WGSL_PREDECLARED_GENERATOR && list != 0)
		status = type_generator(checker, node, number);
	if (status != 0)
		return status;

	/* Succeeded: the name is typed, or names no type. */
	return 0;
}

/* Types a predeclared type that is written without a template list. */
static int
type_alone(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t number)
{
	const struct type_texture *texture;
	const char *why;
	uint32_t made;
	int status;

	/* The scalars, the samplers and texture_external need no making. */
	made = 0;
	switch (number) {
	case WGSL_NAME_BOOL:
		made = WGSL_TYPE_BOOL;
		break;
	case WGSL_NAME_F32:
		made = WGSL_TYPE_F32;
		break;
	case WGSL_NAME_I32:
		made = WGSL_TYPE_I32;
		break;
	case WGSL_NAME_U32:
		made = WGSL_TYPE_U32;
		break;
	case WGSL_NAME_SAMPLER:
		made = WGSL_TYPE_SAMPLER;
		break;
	case WGSL_NAME_SAMPLER_COMPARISON:
		made = WGSL_TYPE_SAMPLER_COMPARISON;
		break;
	case WGSL_NAME_TEXTURE_EXTERNAL:
		made = WGSL_TYPE_TEXTURE_EXTERNAL;
		break;
	default:
		break;
	}

	/* The depth textures are made by their dimension. */
	texture = &type_textures[number];
	if (made == 0 && texture->kind != WGSL_TYPE_NONE) {
		why = "";
		status = wgsl_type_texture(&checker->checked->types, (enum wgsl_type_kind)texture->kind, (enum wgsl_dimension)texture->dimension,
					   0U, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
		status = wgsl_check_made(checker, node, status, why);
		if (status != 0)
			return status;
	}
	checker->checked->node_types[node] = made;

	/* Succeeded: the name names the type. */
	return 0;
}

/* Types a short name of a vector or matrix type, such as vec3f or mat2x4f. */
static int
type_short(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t number)
{
	static const uint32_t components[3] = { WGSL_TYPE_I32, WGSL_TYPE_U32, WGSL_TYPE_F32 };
	const char *why;
	uint32_t index;
	uint32_t made;
	int status;

	/* The vectors come first, three of each component; then the matrices of f32, three of each column count. */
	why = "";
	made = 0;
	if (number <= WGSL_NAME_VEC4F) {
		index = number - WGSL_NAME_VEC2I;
		status = wgsl_type_vector(&checker->checked->types, components[index / 3U], index % 3U + 2U, &made, &why);
	} else {
		index = number - WGSL_NAME_MAT2X2F;
		status = wgsl_type_matrix(&checker->checked->types, WGSL_TYPE_F32, index / 3U + 2U, index % 3U + 2U, &made, &why);
	}
	status = wgsl_check_made(checker, node, status, why);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = made;

	/* Succeeded: the name names the type. */
	return 0;
}

/* Types a generator with its template list, which must have the right number of arguments. */
static int
type_generator(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t number)
{
	const struct wgsl_node *nodes;
	uint32_t arguments[TYPE_ARGUMENTS];
	uint32_t argument;
	uint32_t count;
	uint32_t least;
	uint32_t most;
	int status;

	/* Gathers the arguments, counting all of them. */
	nodes = checker->checked->module->nodes;
	count = 0;
	for (argument = nodes[node].a; argument != 0; argument = nodes[argument].next) {
		if (count < TYPE_ARGUMENTS)
			arguments[count] = argument;
		count++;
	}

	/* array and ptr may leave the last one out; a storage texture takes a format and an access mode; the rest take one type. */
	least = 1U;
	most = 1U;
	if (number == WGSL_NAME_ARRAY) {
		most = 2U;
	} else if (number == WGSL_NAME_PTR) {
		least = 2U;
		most = 3U;
	} else if (type_textures[number].kind == WGSL_TYPE_TEXTURE_STORAGE) {
		least = 2U;
		most = 2U;
	}
	if (count < least || count > most) {
		status = wgsl_check_refuse(checker, node, TYPE_WRONG_COUNT);
		return status;
	}

	/* Each generator reads its arguments its own way. */
	if (number == WGSL_NAME_ARRAY)
		status = type_array(checker, node, arguments, count);
	else if (number == WGSL_NAME_PTR)
		status = type_pointer(checker, node, arguments, count);
	else if (type_textures[number].kind == WGSL_TYPE_TEXTURE_STORAGE)
		status = type_storage(checker, node, number, arguments);
	else
		status = type_component(checker, node, number, arguments[0]);
	if (status != 0)
		return status;

	/* Succeeded: the name names the type made. */
	return 0;
}

/* Makes array<E> or array<E, N>. */
static int
type_array(
	struct wgsl_checker *checker,
	uint32_t node,
	const uint32_t *arguments,
	uint32_t count)
{
	enum wgsl_count kind;
	const char *why;
	uint32_t element;
	uint32_t elements;
	uint32_t made;
	int status;

	/* The element is a type. */
	status = wgsl_type_required(checker, arguments[0], &element);
	if (status != 0)
		return status;

	/* Without a count the array is runtime-sized. */
	kind = WGSL_COUNT_RUNTIME;
	elements = 0;
	if (count == 2U) {
		status = type_array_count(checker, arguments[1], &kind, &elements);
		if (status != 0)
			return status;
	}

	/* The table makes the array, or says why it cannot. */
	why = "";
	made = 0;
	status = wgsl_type_array(&checker->checked->types, element, kind, elements, &made, &why);
	status = wgsl_check_made(checker, node, status, why);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = made;

	/* Succeeded: the array is made. */
	return 0;
}

/*
 * Reads the element count of an array: a constant i32 or u32 of at least one,
 * or an override expression, whose value a pipeline gives.  A bare override's
 * name counts by its declaration, so that two arrays of it are one type; any
 * other expression, one in parentheses included, counts by its own node.
 */
static int
type_array_count(
	struct wgsl_checker *checker,
	uint32_t node,
	enum wgsl_count *kind,
	uint32_t *count)
{
	const struct wgsl_node *nodes;
	uint32_t target;
	uint32_t type;
	uint32_t taken;
	int64_t value;
	int status;

	/* The count is loaded, and one this stage does not type cannot size an array. */
	status = wgsl_expression_value(checker, node, &type);
	if (status != 0)
		return status;
	if (type == 0) {
		status = wgsl_check_refuse(checker, node, "this must be a constant or an override expression");
		return status;
	}

	/* It is an i32 or a u32 known when the shader is made or when the pipeline is. */
	if (type != WGSL_TYPE_I32 && type != WGSL_TYPE_U32 && type != WGSL_TYPE_ABSTRACT_INT) {
		status = wgsl_check_refuse(checker, node, "an array's size must be an i32 or a u32");
		return status;
	}
	status = wgsl_expression_need(checker, node, WGSL_STAGE_OVERRIDE, "this must be a constant or an override expression");
	if (status != 0)
		return status;

	/* An abstract integer counts as an i32. */
	taken = type;
	if (taken == WGSL_TYPE_ABSTRACT_INT)
		taken = WGSL_TYPE_I32;
	status = wgsl_expression_use(checker, node, taken);
	if (status != 0)
		return status;

	/* An override's count is known only when the pipeline is made. */
	nodes = checker->checked->module->nodes;
	if (checker->checked->node_stages[node] == WGSL_STAGE_OVERRIDE) {
		*kind = WGSL_COUNT_OVERRIDE;
		*count = node;
		target = 0;
		if (nodes[node].kind == WGSL_NODE_NAME && nodes[node].first == nodes[node].token)
			target = checker->checked->names.targets[node];
		if (target != 0 && nodes[target].kind == WGSL_NODE_OVERRIDE)
			*count = target;
		return 0;
	}

	/* A count known now is at least one. */
	status = wgsl_constant_required(checker, node, &value);
	if (status != 0)
		return status;
	if (value < 1) {
		status = wgsl_check_refuse(checker, node, "an array needs at least one element");
		return status;
	}
	*kind = WGSL_COUNT_FIXED;
	*count = (uint32_t)value;

	/* Succeeded: the count is read. */
	return 0;
}

/* Makes ptr<space, T> or ptr<space, T, access>. */
static int
type_pointer(
	struct wgsl_checker *checker,
	uint32_t node,
	const uint32_t *arguments,
	uint32_t count)
{
	enum wgsl_space space;
	enum wgsl_access access;
	const char *why;
	uint32_t number;
	uint32_t store;
	uint32_t made;
	int status;

	/* The address space, the store type and, when written, the access mode. */
	status = wgsl_type_enumerant(checker, arguments[0], WGSL_NAME_FUNCTION, WGSL_NAME_STORAGE, "an address space is expected", &number);
	if (status != 0)
		return status;
	space = (enum wgsl_space)(number - WGSL_NAME_FUNCTION + (uint32_t)WGSL_SPACE_FUNCTION);
	status = wgsl_type_required(checker, arguments[1], &store);
	if (status != 0)
		return status;
	access = WGSL_ACCESS_NONE;
	if (count == 3U) {
		status = wgsl_type_enumerant(checker, arguments[2], WGSL_NAME_READ, WGSL_NAME_READ_WRITE, "an access mode is expected", &number);
		if (status != 0)
			return status;
		access = (enum wgsl_access)(number - WGSL_NAME_READ + (uint32_t)WGSL_ACCESS_READ);
	}

	/* The table refuses what no variable could be. */
	why = "";
	made = 0;
	status = wgsl_type_view(&checker->checked->types, WGSL_TYPE_POINTER, space, store, access, &made, &why);
	status = wgsl_check_made(checker, node, status, why);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = made;

	/* Succeeded: the pointer type is made. */
	return 0;
}

/* Makes texture_storage_*<format, access>. */
static int
type_storage(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t number,
	const uint32_t *arguments)
{
	const struct type_texture *texture;
	enum wgsl_format format;
	enum wgsl_access access;
	const char *why;
	uint32_t found;
	uint32_t made;
	int status;

	/* The formats and access modes are numbered as the predeclared names are. */
	status = wgsl_type_enumerant(checker, arguments[0], WGSL_NAME_RGBA8UNORM, WGSL_NAME_RG11B10UFLOAT, "a texel format is expected", &found);
	if (status != 0)
		return status;
	format = (enum wgsl_format)(found - WGSL_NAME_RGBA8UNORM + (uint32_t)WGSL_FORMAT_RGBA8UNORM);
	status = wgsl_type_enumerant(checker, arguments[1], WGSL_NAME_READ, WGSL_NAME_READ_WRITE, "an access mode is expected", &found);
	if (status != 0)
		return status;
	access = (enum wgsl_access)(found - WGSL_NAME_READ + (uint32_t)WGSL_ACCESS_READ);

	/* The name says the dimension. */
	texture = &type_textures[number];
	why = "";
	made = 0;
	status = wgsl_type_texture(&checker->checked->types, WGSL_TYPE_TEXTURE_STORAGE, (enum wgsl_dimension)texture->dimension,
				   0U, format, access, &made, &why);
	status = wgsl_check_made(checker, node, status, why);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = made;

	/* Succeeded: the texture type is made. */
	return 0;
}

/* Makes a generator of one type: atomic, vector, matrix or a sampled texture. */
static int
type_component(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t number,
	uint32_t argument)
{
	const struct type_texture *texture;
	struct wgsl_types *types;
	const char *why;
	uint32_t component;
	uint32_t index;
	uint32_t made;
	int status;

	/* The one argument is a type. */
	status = wgsl_type_required(checker, argument, &component);
	if (status != 0)
		return status;

	/* The vectors and matrices are numbered in the order of their sizes. */
	types = &checker->checked->types;
	why = "";
	made = 0;
	if (number == WGSL_NAME_ATOMIC) {
		status = wgsl_type_atomic(types, component, &made, &why);
	} else if (number >= WGSL_NAME_VEC2 && number <= WGSL_NAME_VEC4) {
		status = wgsl_type_vector(types, component, number - WGSL_NAME_VEC2 + 2U, &made, &why);
	} else if (number >= WGSL_NAME_MAT2X2 && number <= WGSL_NAME_MAT4X4) {
		index = number - WGSL_NAME_MAT2X2;
		status = wgsl_type_matrix(types, component, index / 3U + 2U, index % 3U + 2U, &made, &why);
	} else {
		texture = &type_textures[number];
		status = wgsl_type_texture(types, (enum wgsl_type_kind)texture->kind, (enum wgsl_dimension)texture->dimension,
					   component, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	}
	status = wgsl_check_made(checker, node, status, why);
	if (status != 0)
		return status;
	checker->checked->node_types[node] = made;

	/* Succeeded: the type is made. */
	return 0;
}
