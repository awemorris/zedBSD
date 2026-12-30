/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memory layout of WGSL types: alignment, size, the offsets of structure
 * members and the strides of arrays and matrices (WGSL 14.4), and whether an
 * array or a structure also fits the layout rules of the uniform address
 * space.
 *
 * Everything is worked out in 64 bits and compared with WGSL_MAX_TYPE_BYTES
 * after each step.  A part is at most that large, so a product of two parts
 * and a sum or a rounding up of one cannot overflow 64 bits before the
 * comparison.  An abstract type has no layout: its alignment is 0.
 */

#include "wgsl/type.h"

#include <errno.h>
#include <stddef.h>

/* The boundary the uniform address space keeps arrays and structures to. */
#define LAYOUT_UNIFORM_ALIGN	16U

/* The text a type larger than a table takes is refused with. */
#define LAYOUT_TOO_LARGE	"the type is larger than 4294967295 bytes"

static uint32_t layout_required_align(const struct wgsl_type *type);
static uint64_t layout_round_up(uint32_t alignment, uint64_t value);
static uint32_t layout_uniform_walk(const struct wgsl_types *types, uint32_t type, uint32_t *structure, uint32_t *member);
static uint32_t layout_vector_align(uint32_t components, uint32_t scalar_size);

/*
 * Lays out a vector: two components align to two, three and four to four.
 */
void
wgsl_layout_vector(
	struct wgsl_type *type,
	const struct wgsl_type *component)
{
	/* An abstract component has size 0, so the vector has no layout either. */
	type->align = layout_vector_align(type->count, component->size);
	type->size = type->count * component->size;
}

/*
 * Lays out a matrix as an array of its column vectors.
 */
void
wgsl_layout_matrix(
	struct wgsl_type *type,
	const struct wgsl_type *component)
{
	uint32_t column_align;
	uint32_t column_size;
	uint32_t stride;

	/* A column is a vector of as many components as the matrix has rows. */
	column_align = layout_vector_align(type->detail, component->size);
	column_size = type->detail * component->size;

	/* An abstract matrix has no layout. */
	if (column_align == 0)
		return;

	/* The columns follow one another at the column's size rounded up. */
	stride = (uint32_t)layout_round_up(column_align, column_size);
	type->align = column_align;
	type->stride = stride;
	type->size = type->count * stride;
}

/*
 * Lays out an array of element and decides whether it fits the uniform
 * address space.  0, or EINVAL with the text in *why when it is too large.
 */
int
wgsl_layout_array(
	struct wgsl_type *type,
	const struct wgsl_type *element,
	const char **why)
{
	uint64_t stride;
	uint64_t size;
	uint32_t required;

	/* An array of an abstract type has no layout. */
	if (element->align == 0)
		return 0;

	/* The elements follow one another at the element's size rounded up to its alignment. */
	stride = layout_round_up(element->align, element->size);
	if (stride > WGSL_MAX_TYPE_BYTES) {
		*why = LAYOUT_TOO_LARGE;
		return EINVAL;
	}

	/* A runtime-sized array counts one element; the size of an override-sized one is not known here. */
	size = 0;
	if (type->detail == WGSL_COUNT_RUNTIME)
		size = stride;
	else if (type->detail == WGSL_COUNT_FIXED)
		size = (uint64_t)type->count * stride;
	if (size > WGSL_MAX_TYPE_BYTES) {
		*why = LAYOUT_TOO_LARGE;
		return EINVAL;
	}

	/* The array aligns as its element does. */
	type->align = element->align;
	type->stride = (uint32_t)stride;
	type->size = (uint32_t)size;

	/* In a uniform buffer the elements are a multiple of 16 bytes apart, and fit there themselves. */
	required = layout_required_align(element);
	type->uniform = WGSL_UNIFORM_FITS;
	if (stride % LAYOUT_UNIFORM_ALIGN != 0 || stride % required != 0)
		type->uniform = WGSL_UNIFORM_STRIDE;
	else if (element->uniform != WGSL_UNIFORM_FITS)
		type->uniform = WGSL_UNIFORM_ELEMENT;

	/* Succeeded: the array has its layout. */
	return 0;
}

/*
 * Places the members of a structure, each after the one before at its
 * alignment, and decides whether the structure fits the uniform address
 * space.  0, or EINVAL with the text in *why and the member in *at.
 */
int
wgsl_layout_struct(
	const struct wgsl_types *types,
	struct wgsl_type *type,
	struct wgsl_member *members,
	uint32_t count,
	uint32_t *at,
	const char **why)
{
	const struct wgsl_type *item;
	const struct wgsl_type *previous;
	uint64_t end;
	uint64_t offset;
	uint64_t next_allowed;
	uint32_t previous_offset;
	uint32_t alignment;
	uint32_t largest;
	uint32_t size;
	uint32_t required;
	uint32_t index;

	/* Walks the members in order, remembering the first rule of the uniform space they break. */
	end = 0;
	largest = 1;
	previous = NULL;
	previous_offset = 0;
	type->uniform = WGSL_UNIFORM_FITS;
	for (index = 0; index < count; index++) {
		/* The member's alignment and size are the written ones, or its type's. */
		item = wgsl_type_at(types, members[index].type);
		alignment = item->align;
		if (members[index].align != 0)
			alignment = members[index].align;
		size = item->size;
		if (members[index].size != 0)
			size = members[index].size;

		/* It begins at the first multiple of its alignment after the one before. */
		offset = layout_round_up(alignment, end);
		if (offset > WGSL_MAX_TYPE_BYTES) {
			*at = index;
			*why = LAYOUT_TOO_LARGE;
			return EINVAL;
		}
		end = offset + size;
		if (end > WGSL_MAX_TYPE_BYTES) {
			*at = index;
			*why = LAYOUT_TOO_LARGE;
			return EINVAL;
		}
		members[index].offset = (uint32_t)offset;
		if (alignment > largest)
			largest = alignment;

		/* The first broken rule stays: the offset, then the gap after a structure, then the member itself. */
		if (type->uniform == WGSL_UNIFORM_FITS) {
			required = layout_required_align(item);
			next_allowed = 0;
			if (previous != NULL && previous->kind == WGSL_TYPE_STRUCT)
				next_allowed = previous_offset + layout_round_up(LAYOUT_UNIFORM_ALIGN, previous->size);
			if (offset % required != 0)
				type->uniform = WGSL_UNIFORM_OFFSET;
			else if (offset < next_allowed)
				type->uniform = WGSL_UNIFORM_GAP;
			else if (item->uniform != WGSL_UNIFORM_FITS)
				type->uniform = WGSL_UNIFORM_MEMBER;
			if (type->uniform != WGSL_UNIFORM_FITS)
				type->uniform_at = index;
		}
		previous = item;
		previous_offset = (uint32_t)offset;
	}

	/* The structure's size is rounded up to its alignment, the largest of its members'. */
	offset = layout_round_up(largest, end);
	if (offset > WGSL_MAX_TYPE_BYTES) {
		*at = count - 1U;
		*why = LAYOUT_TOO_LARGE;
		return EINVAL;
	}
	type->align = largest;
	type->size = (uint32_t)offset;

	/* Succeeded: the members have their offsets. */
	return 0;
}

/*
 * Finds what keeps a type from the uniform address space: the structure that
 * holds it directly and its member, both 0 when the type fits or when what
 * does not fit is an array outside every structure.
 */
void
wgsl_type_uniform_find(
	const struct wgsl_types *types,
	uint32_t type,
	uint32_t *structure,
	uint32_t *member)
{
	/* Walks to the broken rule, keeping the last structure passed. */
	layout_uniform_walk(types, type, structure, member);
}

/*
 * Gives why a type does not fit the uniform address space, or NULL when it
 * does.
 */
const char *
wgsl_layout_uniform_text(
	const struct wgsl_types *types,
	uint32_t type)
{
	uint32_t structure;
	uint32_t member;
	uint32_t broken;

	/* Finds the rule broken innermost on the way. */
	broken = layout_uniform_walk(types, type, &structure, &member);

	/* Says which rule it was. */
	switch (broken) {
	case WGSL_UNIFORM_STRIDE:
		return "the elements of an array in the uniform address space must be a multiple of 16 bytes apart";
	case WGSL_UNIFORM_OFFSET:
		return "this member must begin at a multiple of 16 bytes in the uniform address space";
	case WGSL_UNIFORM_GAP:
		return "the member after a structure must begin at least a multiple of 16 bytes later in the uniform address space";
	default:
		break;
	}

	/* The type fits. */
	return NULL;
}

/* Gives the alignment the uniform address space asks of a value of a type. */
static uint32_t
layout_required_align(
	const struct wgsl_type *type)
{
	uint32_t required;

	/* Arrays and structures are kept to multiples of 16 bytes. */
	required = type->align;
	if (type->kind == WGSL_TYPE_ARRAY || type->kind == WGSL_TYPE_STRUCT)
		required = (uint32_t)layout_round_up(LAYOUT_UNIFORM_ALIGN, type->align);

	/* The alignment the space asks. */
	return required;
}

/* Rounds value up to a multiple of alignment, which is a power of two that is not 0. */
static uint64_t
layout_round_up(
	uint32_t alignment,
	uint64_t value)
{
	uint64_t mask;

	/* The bits below the alignment are cleared after stepping past them. */
	mask = (uint64_t)alignment - 1U;

	/* The next multiple at or after value. */
	return (value + mask) & ~mask;
}

/*
 * Follows the parts that do not fit the uniform address space down to the one
 * that breaks a rule, giving the rule and the structure and member that hold
 * it.  The walk goes one level down at each step, so it ends within the
 * deepest nesting.
 */
static uint32_t
layout_uniform_walk(
	const struct wgsl_types *types,
	uint32_t type,
	uint32_t *structure,
	uint32_t *member)
{
	const struct wgsl_type *item;
	const struct wgsl_member *held;

	/* Goes down through the elements and members that do not fit. */
	*structure = 0;
	*member = 0;
	item = wgsl_type_at(types, type);
	while (item->uniform == WGSL_UNIFORM_ELEMENT || item->uniform == WGSL_UNIFORM_MEMBER) {
		if (item->uniform == WGSL_UNIFORM_ELEMENT) {
			type = item->element;
		} else {
			*structure = type;
			*member = item->uniform_at;
			held = wgsl_member_at(types, type, item->uniform_at);
			type = held->type;
		}
		item = wgsl_type_at(types, type);
	}

	/* A structure that breaks a rule of its own members is the one that holds the member. */
	if (item->uniform == WGSL_UNIFORM_OFFSET || item->uniform == WGSL_UNIFORM_GAP) {
		*structure = type;
		*member = item->uniform_at;
	}

	/* The rule broken, or that the type fits. */
	return item->uniform;
}

/* Gives the alignment of a vector of components of a size: 2 components align to 2 of them, 3 and 4 to 4. */
static uint32_t
layout_vector_align(
	uint32_t components,
	uint32_t scalar_size)
{
	uint32_t alignment;

	/* Three components align as four do. */
	alignment = 4U * scalar_size;
	if (components == 2U)
		alignment = 2U * scalar_size;

	/* The vector's alignment. */
	return alignment;
}
