/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of WGSL types: the makers of each kind of type, the properties a
 * type gets from its direct parts, and whether a type may be placed in an
 * address space.
 *
 * A type is found again by the four fields that say which type it is (kind,
 * element, count and detail), in a list of the made types sorted by them, so
 * that no hash is needed: the sources come from pages, and a sorted list has a
 * worst case that names chosen by a page cannot raise.  No function descends
 * into the parts of a part, so a type that holds one type many times over
 * costs no more than one that holds it once.
 */

#include "wgsl/type.h"

#include <assert.h>
#include <errno.h>
#include <string.h>

/* The properties of a concrete number, of bool, of an abstract number, and of a sampler or a texture. */
#define TYPES_NUMBER	(WGSL_TYPE_CONCRETE | WGSL_TYPE_PLAIN | WGSL_TYPE_CREATION_FIXED | WGSL_TYPE_FIXED | WGSL_TYPE_CONSTRUCTIBLE | WGSL_TYPE_STORABLE | WGSL_TYPE_HOST_SHAREABLE)
#define TYPES_BOOL	(WGSL_TYPE_CONCRETE | WGSL_TYPE_PLAIN | WGSL_TYPE_CREATION_FIXED | WGSL_TYPE_FIXED | WGSL_TYPE_CONSTRUCTIBLE | WGSL_TYPE_STORABLE)
#define TYPES_ABSTRACT	(WGSL_TYPE_PLAIN | WGSL_TYPE_CREATION_FIXED | WGSL_TYPE_FIXED | WGSL_TYPE_CONSTRUCTIBLE)
#define TYPES_OPAQUE	(WGSL_TYPE_CONCRETE | WGSL_TYPE_STORABLE)

/* The properties a structure has only when every member has them, and those it has when any member has them. */
#define TYPES_EVERY_MEMBER	(WGSL_TYPE_CONCRETE | WGSL_TYPE_PLAIN | WGSL_TYPE_CREATION_FIXED | WGSL_TYPE_FIXED | WGSL_TYPE_CONSTRUCTIBLE | WGSL_TYPE_HOST_SHAREABLE)
#define TYPES_ANY_MEMBER	(WGSL_TYPE_HAS_ATOMIC | WGSL_TYPE_HAS_RUNTIME)

/*
 * The types that need no making, at the numbers of their kinds: the scalars,
 * the samplers and texture_external.  The other rows are not types.  It is
 * constant, so every table shares it.
 */
static const struct wgsl_type types_builtin[WGSL_TYPE_KIND_COUNT] = {
	/* No type. */
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	/* bool: four bytes, never shared with a buffer. */
	{WGSL_TYPE_BOOL, TYPES_BOOL, 0, 0, 0, 4, 4, 0, 0, 0, 0, 0, 0},
	/* i32, u32, f32 and f16. */
	{WGSL_TYPE_I32, TYPES_NUMBER, 0, 0, 0, 4, 4, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_U32, TYPES_NUMBER, 0, 0, 0, 4, 4, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_F32, TYPES_NUMBER, 0, 0, 0, 4, 4, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_F16, TYPES_NUMBER, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0},
	/* The abstract integer and float have no layout. */
	{WGSL_TYPE_ABSTRACT_INT, TYPES_ABSTRACT, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_ABSTRACT_FLOAT, TYPES_ABSTRACT, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	/* Vectors, matrices, atomics, arrays, structures, pointers and references are made. */
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	/* sampler and sampler_comparison. */
	{WGSL_TYPE_SAMPLER, TYPES_OPAQUE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_SAMPLER_COMPARISON, TYPES_OPAQUE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	/* The textures with template arguments are made. */
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	{WGSL_TYPE_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	/* texture_external. */
	{WGSL_TYPE_TEXTURE_EXTERNAL, TYPES_OPAQUE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}
};

static int types_add(struct wgsl_types *types, const struct wgsl_type *type, uint32_t position, uint32_t *made, const char **why);
static int types_compare(const struct wgsl_type *left, const struct wgsl_type *right);
static int types_intern(struct wgsl_types *types, const struct wgsl_type *type, uint32_t *made, const char **why);
static int types_member_check(const struct wgsl_types *types, const struct wgsl_member *member, int last, const char **why);
static uint32_t types_position(const struct wgsl_types *types, const struct wgsl_type *key, uint32_t *found);
static int types_texture_shape(enum wgsl_type_kind kind, enum wgsl_dimension dimension, const char **why);

/*
 * Prepares an empty table, which allocates nothing until a type is made.
 */
void
wgsl_types_init(
	struct wgsl_types *types)
{
	/* An empty table has the built-in types only. */
	wb_vector_init(&types->types, sizeof(struct wgsl_type));
	wb_vector_init(&types->order, sizeof(uint32_t));
	wb_vector_init(&types->members, sizeof(struct wgsl_member));
}

/*
 * Frees what a table holds; the table may then be used again.
 */
void
wgsl_types_release(
	struct wgsl_types *types)
{
	/* Frees the types, the sorted numbers and the members. */
	wb_vector_release(&types->types);
	wb_vector_release(&types->order);
	wb_vector_release(&types->members);
}

/*
 * Gives the type of a number, which must be one the table gave or a built-in
 * one.  The pointer is good until the next type is made.
 */
const struct wgsl_type *
wgsl_type_at(
	const struct wgsl_types *types,
	uint32_t type)
{
	const struct wgsl_type *made;

	/* A built-in type is the same in every table. */
	if (type < WGSL_FIRST_MADE_TYPE)
		return &types_builtin[type];

	/* Finds the made type at its place. */
	made = wb_vector_at(&types->types, type - WGSL_FIRST_MADE_TYPE);

	/* Succeeded: the type of this number. */
	return made;
}

/*
 * Gives member index of a structure type, which must have that many.  The
 * pointer is good until the next type is made.
 */
const struct wgsl_member *
wgsl_member_at(
	const struct wgsl_types *types,
	uint32_t type,
	uint32_t index)
{
	const struct wgsl_type *structure;
	const struct wgsl_member *member;

	/* Finds the structure and checks that it has the member. */
	structure = wgsl_type_at(types, type);
	assert(structure->kind == WGSL_TYPE_STRUCT);
	assert(index < structure->member_count);

	/* The members of a structure follow one another from its first. */
	member = wb_vector_at(&types->members, (size_t)structure->members + index);

	/* Succeeded: the member. */
	return member;
}

/*
 * Makes the vector of count components of a scalar type.
 */
int
wgsl_type_vector(
	struct wgsl_types *types,
	uint32_t component,
	uint32_t count,
	uint32_t *made,
	const char **why)
{
	struct wgsl_type type;
	const struct wgsl_type *scalar;
	int status;

	/* A vector holds two to four scalars, abstract ones included. */
	if (component < WGSL_TYPE_BOOL ||
	    component > WGSL_TYPE_ABSTRACT_FLOAT ||
	    count < 2U ||
	    count > 4U) {
		*why = "a vector holds scalars";
		return EINVAL;
	}

	/* The vector has the properties of its component. */
	scalar = wgsl_type_at(types, component);
	memset(&type, 0, sizeof(type));
	type.kind = WGSL_TYPE_VECTOR;
	type.flags = scalar->flags;
	type.element = component;
	type.count = count;
	type.depth = 1;

	/* Works out its layout. */
	wgsl_layout_vector(&type, scalar);

	/* Gives the number of this vector. */
	status = types_intern(types, &type, made, why);
	if (status != 0)
		return status;

	/* Succeeded: *made names the vector. */
	return 0;
}

/*
 * Makes the matrix of columns vectors of rows floating point components.
 */
int
wgsl_type_matrix(
	struct wgsl_types *types,
	uint32_t component,
	uint32_t columns,
	uint32_t rows,
	uint32_t *made,
	const char **why)
{
	struct wgsl_type type;
	const struct wgsl_type *scalar;
	int floating;
	int status;

	/* A component is one of the floating point types. */
	floating = 0;
	if (component == WGSL_TYPE_F32)
		floating = 1;
	else if (component == WGSL_TYPE_F16)
		floating = 1;
	else if (component == WGSL_TYPE_ABSTRACT_FLOAT)
		floating = 1;

	/* A matrix has two to four columns and two to four rows. */
	if (!floating ||
	    columns < 2U ||
	    columns > 4U ||
	    rows < 2U ||
	    rows > 4U) {
		*why = "a matrix holds f32 or f16";
		return EINVAL;
	}

	/* The matrix has the properties of its component. */
	scalar = wgsl_type_at(types, component);
	memset(&type, 0, sizeof(type));
	type.kind = WGSL_TYPE_MATRIX;
	type.flags = scalar->flags;
	type.element = component;
	type.count = columns;
	type.detail = rows;
	type.depth = 2;

	/* Works out its layout. */
	wgsl_layout_matrix(&type, scalar);

	/* Gives the number of this matrix. */
	status = types_intern(types, &type, made, why);
	if (status != 0)
		return status;

	/* Succeeded: *made names the matrix. */
	return 0;
}

/*
 * Makes the atomic of an i32 or a u32.
 */
int
wgsl_type_atomic(
	struct wgsl_types *types,
	uint32_t component,
	uint32_t *made,
	const char **why)
{
	struct wgsl_type type;
	const struct wgsl_type *scalar;
	int status;

	/* Only the concrete integers have atomics. */
	if (component != WGSL_TYPE_I32 && component != WGSL_TYPE_U32) {
		*why = "an atomic holds i32 or u32";
		return EINVAL;
	}

	/* An atomic cannot be made into a value, and it lays out as its integer. */
	scalar = wgsl_type_at(types, component);
	memset(&type, 0, sizeof(type));
	type.kind = WGSL_TYPE_ATOMIC;
	type.flags = (uint16_t)((scalar->flags & ~WGSL_TYPE_CONSTRUCTIBLE) | WGSL_TYPE_HAS_ATOMIC);
	type.element = component;
	type.align = scalar->align;
	type.size = scalar->size;

	/* Gives the number of this atomic. */
	status = types_intern(types, &type, made, why);
	if (status != 0)
		return status;

	/* Succeeded: *made names the atomic. */
	return 0;
}

/*
 * Makes an array of element: of count elements, of the elements an override
 * numbered count gives, or runtime-sized (count is then not read).
 *
 * Only an array of a fixed count may hold an abstract type.
 */
int
wgsl_type_array(
	struct wgsl_types *types,
	uint32_t element,
	enum wgsl_count kind,
	uint32_t count,
	uint32_t *made,
	const char **why)
{
	struct wgsl_type type;
	const struct wgsl_type *item;
	uint32_t flags;
	int status;

	/* The caller refuses a count of zero or less; a zero is refused here too. */
	if (kind == WGSL_COUNT_FIXED && count == 0) {
		*why = "an array needs at least one element";
		return EINVAL;
	}

	/* An element is a plain type whose size is known when the shader is made. */
	item = wgsl_type_at(types, element);
	if ((item->flags & (WGSL_TYPE_PLAIN | WGSL_TYPE_CREATION_FIXED)) != (WGSL_TYPE_PLAIN | WGSL_TYPE_CREATION_FIXED)) {
		*why = "an array cannot hold this type";
		return EINVAL;
	}

	/* An abstract element exists only in a constant of a fixed count. */
	if ((item->flags & WGSL_TYPE_CONCRETE) == 0 && kind != WGSL_COUNT_FIXED) {
		*why = "an array cannot hold this type";
		return EINVAL;
	}

	/* The array is one deeper than its element. */
	memset(&type, 0, sizeof(type));
	type.kind = WGSL_TYPE_ARRAY;
	type.element = element;
	type.count = count;
	if (kind == WGSL_COUNT_RUNTIME)
		type.count = 0;
	type.detail = (uint32_t)kind;
	type.depth = item->depth + 1U;
	if (type.depth > WGSL_MAX_TYPE_DEPTH) {
		*why = "the type is nested more than 15 deep";
		return EINVAL;
	}

	/* Works out its stride and its size. */
	status = wgsl_layout_array(&type, item, why);
	if (status != 0)
		return status;

	/* It is as concrete and as shareable as its element, and holds its atomics. */
	flags = WGSL_TYPE_PLAIN | (item->flags & (WGSL_TYPE_CONCRETE | WGSL_TYPE_HAS_ATOMIC | WGSL_TYPE_HAS_RUNTIME));
	if ((flags & WGSL_TYPE_CONCRETE) != 0)
		flags |= WGSL_TYPE_STORABLE;

	/* What the count allows. */
	if (kind == WGSL_COUNT_FIXED) {
		flags |= WGSL_TYPE_CREATION_FIXED | WGSL_TYPE_FIXED;
		flags |= item->flags & (WGSL_TYPE_CONSTRUCTIBLE | WGSL_TYPE_HOST_SHAREABLE);
	} else if (kind == WGSL_COUNT_OVERRIDE) {
		flags |= WGSL_TYPE_FIXED;
	} else {
		flags |= WGSL_TYPE_HAS_RUNTIME;
		flags |= item->flags & WGSL_TYPE_HOST_SHAREABLE;
	}
	type.flags = (uint16_t)flags;

	/* Gives the number of this array. */
	status = types_intern(types, &type, made, why);
	if (status != 0)
		return status;

	/* Succeeded: *made names the array. */
	return 0;
}

/*
 * Makes the structure type of the declaration numbered name, of count members.
 *
 * A name already made gives its structure again.  The members must not be
 * the table's own.  On a refusal *at is the member the text is about, from 0.
 */
int
wgsl_type_struct(
	struct wgsl_types *types,
	uint32_t name,
	const struct wgsl_member *members,
	uint32_t count,
	uint32_t *made,
	uint32_t *at,
	const char **why)
{
	struct wgsl_type type;
	const struct wgsl_type *item;
	struct wgsl_member *stored;
	uint32_t position;
	uint32_t found;
	uint32_t index;
	uint32_t flags;
	uint32_t depth;
	int last;
	int status;

	/* No member is at fault until one is found. */
	*at = 0;

	/* A structure without members has no type. */
	if (count == 0) {
		*why = "a structure needs a member";
		return EINVAL;
	}

	/* The declaration's structure may have been made before. */
	memset(&type, 0, sizeof(type));
	type.kind = WGSL_TYPE_STRUCT;
	type.count = name;
	position = types_position(types, &type, &found);
	if (found != 0) {
		*made = found;
		return 0;
	}

	/* Each member's type and attributes must be ones a structure takes. */
	for (index = 0; index < count; index++) {
		last = 0;
		if (index == count - 1U)
			last = 1;
		status = types_member_check(types, &members[index], last, why);
		if (status != 0) {
			*at = index;
			return status;
		}
	}

	/* The structure is one deeper than its deepest member, and has the properties all its members share. */
	depth = 0;
	flags = TYPES_EVERY_MEMBER;
	for (index = 0; index < count; index++) {
		item = wgsl_type_at(types, members[index].type);
		if (item->depth + 1U > WGSL_MAX_TYPE_DEPTH) {
			*at = index;
			*why = "the type is nested more than 15 deep";
			return EINVAL;
		}
		if (item->depth + 1U > depth)
			depth = item->depth + 1U;
		flags &= item->flags | TYPES_ANY_MEMBER;
		flags |= item->flags & TYPES_ANY_MEMBER;
	}

	/* A structure of concrete plain members may be held by a variable. */
	if ((flags & WGSL_TYPE_CONCRETE) != 0)
		flags |= WGSL_TYPE_STORABLE;
	type.flags = (uint16_t)flags;
	type.depth = depth;

	/* The members are copied into room past the table's last, and counted only once the type is made. */
	status = wb_vector_reserve(&types->members, count);
	if (status != 0)
		return status;
	stored = (struct wgsl_member *)types->members.items + types->members.count;
	memcpy(stored, members, (size_t)count * sizeof(*stored));

	/* Places the members. */
	status = wgsl_layout_struct(types, &type, stored, count, at, why);
	if (status != 0)
		return status;

	/* Adds the structure. */
	type.members = (uint32_t)types->members.count;
	type.member_count = count;
	status = types_add(types, &type, position, made, why);
	if (status != 0)
		return status;

	/* Publishes its members. */
	types->members.count += count;

	/* Succeeded: *made names the structure. */
	return 0;
}

/*
 * Makes the structure of two members that a built-in function gives, named by
 * a number that no declaration's node has.
 *
 * A name already made gives its structure again.  A structure of abstract
 * members, which only a constant expression can hold, has no layout: its
 * align and size are 0, and it is neither concrete nor storable.
 */
int
wgsl_type_result(
	struct wgsl_types *types,
	uint32_t name,
	uint32_t first,
	uint32_t second,
	uint32_t *made,
	const char **why)
{
	struct wgsl_type type;
	struct wgsl_member members[2];
	const struct wgsl_type *one;
	const struct wgsl_type *other;
	struct wgsl_member *stored;
	uint32_t position;
	uint32_t found;
	uint32_t depth;
	uint32_t at;
	int status;

	/* The two members, which have no names among the module's. */
	memset(members, 0, sizeof(members));
	members[0].type = first;
	members[1].type = second;

	/* A structure of concrete members is made as any structure is. */
	one = wgsl_type_at(types, first);
	other = wgsl_type_at(types, second);
	if ((one->flags & other->flags & WGSL_TYPE_CONCRETE) != 0) {
		status = wgsl_type_struct(types, name, members, 2U, made, &at, why);
		return status;
	}

	/* The abstract structure may have been made before. */
	depth = one->depth;
	if (other->depth > depth)
		depth = other->depth;
	memset(&type, 0, sizeof(type));
	type.kind = WGSL_TYPE_STRUCT;
	type.count = name;
	position = types_position(types, &type, &found);
	if (found != 0) {
		*made = found;
		return 0;
	}

	/* Its members are copied past the table's last, and counted once the type is made. */
	type.flags = WGSL_TYPE_PLAIN | WGSL_TYPE_CONSTRUCTIBLE;
	type.depth = depth + 1U;
	status = wb_vector_reserve(&types->members, 2U);
	if (status != 0)
		return status;
	stored = (struct wgsl_member *)types->members.items + types->members.count;
	memcpy(stored, members, sizeof(members));
	type.members = (uint32_t)types->members.count;
	type.member_count = 2U;
	status = types_add(types, &type, position, made, why);
	if (status != 0)
		return status;
	types->members.count += 2U;

	/* Succeeded: *made names the structure. */
	return 0;
}

/*
 * Makes a texture type.  The sample is read for sampled and multisampled
 * textures, the format and the access for storage textures; texture_external
 * has no arguments.
 */
int
wgsl_type_texture(
	struct wgsl_types *types,
	enum wgsl_type_kind kind,
	enum wgsl_dimension dimension,
	uint32_t sample,
	enum wgsl_format format,
	enum wgsl_access access,
	uint32_t *made,
	const char **why)
{
	struct wgsl_type type;
	int sampled;
	int status;

	/* texture_external is built in. */
	if (kind == WGSL_TYPE_TEXTURE_EXTERNAL) {
		*made = WGSL_TYPE_TEXTURE_EXTERNAL;
		return 0;
	}

	/* The kind must be a texture's, and it must have the dimension. */
	status = types_texture_shape(kind, dimension, why);
	if (status != 0)
		return status;

	/* A texture is never a value or a part of one. */
	memset(&type, 0, sizeof(type));
	type.kind = (uint16_t)kind;
	type.flags = TYPES_OPAQUE;
	type.detail = (uint32_t)dimension;

	/* The sampled and multisampled textures have a sample type. */
	sampled = 0;
	if (kind == WGSL_TYPE_TEXTURE_SAMPLED)
		sampled = 1;
	else if (kind == WGSL_TYPE_TEXTURE_MULTISAMPLED)
		sampled = 1;

	/* A sample is a number of 32 bits. */
	if (sampled) {
		if (sample != WGSL_TYPE_F32 &&
		    sample != WGSL_TYPE_I32 &&
		    sample != WGSL_TYPE_U32) {
			*why = "a sampled texture holds f32, i32 or u32";
			return EINVAL;
		}
		type.element = sample;
	}

	/* A storage texture has a texel format and an access mode. */
	if (kind == WGSL_TYPE_TEXTURE_STORAGE) {
		if (format < WGSL_FORMAT_RGBA8UNORM || format > WGSL_FORMAT_RG11B10UFLOAT) {
			*why = "a storage texture needs a texel format";
			return EINVAL;
		}
		if (access < WGSL_ACCESS_READ || access > WGSL_ACCESS_READ_WRITE) {
			*why = "a storage texture needs an access mode";
			return EINVAL;
		}
		type.count = (uint32_t)access;
		type.detail |= (uint32_t)format << WGSL_TEXTURE_FORMAT_SHIFT;
	}

	/* Gives the number of this texture type. */
	status = types_intern(types, &type, made, why);
	if (status != 0)
		return status;

	/* Succeeded: *made names the texture type. */
	return 0;
}

/*
 * Makes a pointer or a reference to a store type in a space.  The pair must be
 * one a variable may have; an access not written (WGSL_ACCESS_NONE) becomes
 * the space's default.
 */
int
wgsl_type_view(
	struct wgsl_types *types,
	enum wgsl_type_kind kind,
	enum wgsl_space space,
	uint32_t store,
	enum wgsl_access access,
	uint32_t *made,
	const char **why)
{
	struct wgsl_type type;
	int status;

	/* Only pointers and references are views of memory. */
	if (kind != WGSL_TYPE_POINTER && kind != WGSL_TYPE_REFERENCE) {
		*why = "a view is a pointer or a reference";
		return EINVAL;
	}

	/* The space must take the store type and the access written. */
	status = wgsl_type_store_check(types, space, store, access, why);
	if (status != 0)
		return status;
	if (access == WGSL_ACCESS_NONE)
		access = wgsl_space_access(space);

	/* A view is no plain type and has no layout. */
	memset(&type, 0, sizeof(type));
	type.kind = (uint16_t)kind;
	type.flags = WGSL_TYPE_CONCRETE;
	type.element = store;
	type.count = (uint32_t)space;
	type.detail = (uint32_t)access;

	/* Gives the number of this view. */
	status = types_intern(types, &type, made, why);
	if (status != 0)
		return status;

	/* Succeeded: *made names the view. */
	return 0;
}

/*
 * Gives the access mode of a space when none is written.
 */
enum wgsl_access
wgsl_space_access(
	enum wgsl_space space)
{
	/* The invocation's own memory is read and written; buffers and handles are read. */
	switch (space) {
	case WGSL_SPACE_FUNCTION:
	case WGSL_SPACE_PRIVATE:
	case WGSL_SPACE_WORKGROUP:
		return WGSL_ACCESS_READ_WRITE;
	case WGSL_SPACE_UNIFORM:
	case WGSL_SPACE_STORAGE:
	case WGSL_SPACE_HANDLE:
		return WGSL_ACCESS_READ;
	case WGSL_SPACE_NONE:
		break;
	}

	/* No space has no access. */
	return WGSL_ACCESS_NONE;
}

/*
 * Checks that a variable of a space may hold a store type with the access
 * written (WGSL_ACCESS_NONE when none is).  0, or EINVAL with the text in
 * *why; a wrong space or access is told before a wrong type.
 */
int
wgsl_type_store_check(
	const struct wgsl_types *types,
	enum wgsl_space space,
	uint32_t store,
	enum wgsl_access access,
	const char **why)
{
	const struct wgsl_type *type;
	const char *text;
	uint32_t needed;

	/* Only the storage space takes an access mode, and it cannot only write. */
	if (access != WGSL_ACCESS_NONE && space != WGSL_SPACE_STORAGE) {
		*why = "only the storage address space takes an access mode";
		return EINVAL;
	}

	/* A buffer that is written is read too. */
	if (access == WGSL_ACCESS_WRITE) {
		*why = "a storage buffer cannot be write only";
		return EINVAL;
	}

	/* Finds what the store type may do. */
	type = wgsl_type_at(types, store);

	/* Each space takes its own kinds of types; every variable's type is concrete. */
	text = NULL;
	switch (space) {
	case WGSL_SPACE_FUNCTION:
	case WGSL_SPACE_PRIVATE:
		needed = WGSL_TYPE_CONCRETE | WGSL_TYPE_CONSTRUCTIBLE;
		if ((type->flags & needed) != needed)
			text = "this address space holds only constructible types";
		break;
	case WGSL_SPACE_WORKGROUP:
		needed = WGSL_TYPE_CONCRETE | WGSL_TYPE_PLAIN | WGSL_TYPE_FIXED;
		if ((type->flags & needed) != needed)
			text = "this address space holds only plain types of a fixed size";
		break;
	case WGSL_SPACE_UNIFORM:
		needed = WGSL_TYPE_HOST_SHAREABLE | WGSL_TYPE_CONSTRUCTIBLE;
		if ((type->flags & needed) != needed)
			text = "this type cannot be shared with a buffer";
		else
			text = wgsl_layout_uniform_text(types, store);
		break;
	case WGSL_SPACE_STORAGE:
		if ((type->flags & WGSL_TYPE_HOST_SHAREABLE) == 0)
			text = "this type cannot be shared with a buffer";
		else if ((type->flags & WGSL_TYPE_HAS_ATOMIC) != 0 && access != WGSL_ACCESS_READ_WRITE)
			text = "an atomic needs the access mode read_write";
		break;
	case WGSL_SPACE_HANDLE:
		if (type->kind < WGSL_TYPE_SAMPLER || type->kind > WGSL_TYPE_TEXTURE_EXTERNAL)
			text = "this address space holds only textures and samplers";
		break;
	case WGSL_SPACE_NONE:
		text = "a variable needs an address space";
		break;
	}

	/* Refuses with what the space said. */
	if (text != NULL) {
		*why = text;
		return EINVAL;
	}

	/* Succeeded: a variable may hold the type there. */
	return 0;
}

/* Adds a type that is not in the table yet, at its place in the sorted numbers. */
static int
types_add(
	struct wgsl_types *types,
	const struct wgsl_type *type,
	uint32_t position,
	uint32_t *made,
	const char **why)
{
	uint32_t *numbers;
	uint32_t number;
	int status;

	/* The table has a largest number of types. */
	if (types->types.count >= WGSL_MAX_TYPES) {
		*why = "a shader cannot have more than 16384 types";
		return EINVAL;
	}

	/* Makes room for both lists first, so that a failure changes neither. */
	status = wb_vector_reserve(&types->types, 1U);
	if (status != 0)
		return status;
	status = wb_vector_reserve(&types->order, 1U);
	if (status != 0)
		return status;

	/* Appends the type; its number is its place. */
	status = wb_vector_push(&types->types, type);
	if (status != 0)
		return status;
	number = WGSL_FIRST_MADE_TYPE + (uint32_t)types->types.count - 1U;

	/* Puts the number at its place among the sorted ones. */
	numbers = types->order.items;
	memmove(numbers + position + 1U, numbers + position, (types->order.count - position) * sizeof(*numbers));
	numbers[position] = number;
	types->order.count++;

	/* Succeeded: *made is the new number. */
	*made = number;
	return 0;
}

/* Orders two types by the fields that say which type each is. */
static int
types_compare(
	const struct wgsl_type *left,
	const struct wgsl_type *right)
{
	/* The kind decides first. */
	if (left->kind < right->kind)
		return -1;
	if (left->kind > right->kind)
		return 1;

	/* Then the type it is made of. */
	if (left->element < right->element)
		return -1;
	if (left->element > right->element)
		return 1;

	/* Then the count. */
	if (left->count < right->count)
		return -1;
	if (left->count > right->count)
		return 1;

	/* Then the rest. */
	if (left->detail < right->detail)
		return -1;
	if (left->detail > right->detail)
		return 1;

	/* The two are one type. */
	return 0;
}

/* Gives the number of a type, adding it when the table does not have it. */
static int
types_intern(
	struct wgsl_types *types,
	const struct wgsl_type *type,
	uint32_t *made,
	const char **why)
{
	uint32_t position;
	uint32_t found;
	int status;

	/* A type made before keeps its number. */
	position = types_position(types, type, &found);
	if (found != 0) {
		*made = found;
		return 0;
	}

	/* Adds it at its place. */
	status = types_add(types, type, position, made, why);
	if (status != 0)
		return status;

	/* Succeeded: *made is the new number. */
	return 0;
}

/* Checks that a structure may have a member, the last one or not, with its attributes. */
static int
types_member_check(
	const struct wgsl_types *types,
	const struct wgsl_member *member,
	int last,
	const char **why)
{
	const struct wgsl_type *type;
	int runtime;

	/* A member is a concrete plain type. */
	type = wgsl_type_at(types, member->type);
	if ((type->flags & (WGSL_TYPE_CONCRETE | WGSL_TYPE_PLAIN)) != (WGSL_TYPE_CONCRETE | WGSL_TYPE_PLAIN)) {
		*why = "a structure cannot hold this type";
		return EINVAL;
	}

	/* A runtime-sized array may only be the last member. */
	runtime = 0;
	if (type->kind == WGSL_TYPE_ARRAY && type->detail == WGSL_COUNT_RUNTIME)
		runtime = 1;
	if (runtime && !last) {
		*why = "only the last member of a structure may be a runtime-sized array";
		return EINVAL;
	}

	/* Any other member's size is known when the shader is made. */
	if (!runtime && (type->flags & WGSL_TYPE_CREATION_FIXED) == 0) {
		*why = "a structure cannot hold this type";
		return EINVAL;
	}

	/* A written alignment is a power of two and a multiple of the type's. */
	if (member->align != 0) {
		if ((member->align & (member->align - 1U)) != 0) {
			*why = "an alignment must be a power of two";
			return EINVAL;
		}
		if (member->align % type->align != 0) {
			*why = "the alignment must be a multiple of the type's alignment";
			return EINVAL;
		}
	}

	/* A written size holds the type, whose size must be known. */
	if (member->size != 0) {
		if (runtime) {
			*why = "a runtime-sized array takes no size";
			return EINVAL;
		}
		if (member->size < type->size) {
			*why = "the size is smaller than the type";
			return EINVAL;
		}
	}

	/* Succeeded: the structure may have the member. */
	return 0;
}

/* Finds a type among the sorted numbers: its place, or where it would go; *found is its number, or 0. */
static uint32_t
types_position(
	const struct wgsl_types *types,
	const struct wgsl_type *key,
	uint32_t *found)
{
	const uint32_t *numbers;
	const struct wgsl_type *type;
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	int order;

	/* Halves the range that may hold the type. */
	numbers = types->order.items;
	low = 0;
	high = (uint32_t)types->order.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		type = wgsl_type_at(types, numbers[middle]);
		order = types_compare(type, key);
		if (order == 0) {
			*found = numbers[middle];
			return middle;
		}
		if (order < 0)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The table does not have it. */
	*found = 0;
	return low;
}

/* Checks that a kind is a texture kind that has a dimension. */
static int
types_texture_shape(
	enum wgsl_type_kind kind,
	enum wgsl_dimension dimension,
	const char **why)
{
	int fits;

	/* Each kind of texture comes in some dimensions. */
	fits = 0;
	switch (kind) {
	case WGSL_TYPE_TEXTURE_SAMPLED:
		if (dimension <= WGSL_DIMENSION_CUBE_ARRAY)
			fits = 1;
		break;
	case WGSL_TYPE_TEXTURE_MULTISAMPLED:
	case WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED:
		if (dimension == WGSL_DIMENSION_2D)
			fits = 1;
		break;
	case WGSL_TYPE_TEXTURE_DEPTH:
		if (dimension == WGSL_DIMENSION_2D || dimension == WGSL_DIMENSION_2D_ARRAY)
			fits = 1;
		else if (dimension == WGSL_DIMENSION_CUBE || dimension == WGSL_DIMENSION_CUBE_ARRAY)
			fits = 1;
		break;
	case WGSL_TYPE_TEXTURE_STORAGE:
		if (dimension <= WGSL_DIMENSION_3D)
			fits = 1;
		break;
	default:
		*why = "this is not a texture type";
		return EINVAL;
	}

	/* Refuses a dimension the kind does not come in. */
	if (!fits) {
		*why = "a texture of this kind cannot have this dimension";
		return EINVAL;
	}

	/* Succeeded: the texture type exists. */
	return 0;
}
