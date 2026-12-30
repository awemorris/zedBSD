/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the constant values of a WGSL module: how many scalars a value
 * of each type takes, making values from scalars, zero values, the parts of a
 * value and values put together from parts, and the automatic conversion of a
 * value to another type.
 *
 * A value is checked against the room left before anything is added, so a
 * refusal or a failed allocation leaves the table as it was.  No function
 * descends into the parts of a type: the widths of types are filled in the
 * order of their numbers, where a part always comes before the type made of
 * it.
 */

#include "wgsl/value.h"

#include <assert.h>
#include <errno.h>
#include <string.h>

/* The first number that names a structure the language makes itself, such as the result of modf. */
#define VALUE_RESULT_STRUCT	0x80000000U

/* The largest width, where a sum or a product of widths stays. */
#define VALUE_MAX_WIDTH		0xffffffffU

/* The texts of the refusals. */
#define VALUE_NOT_VALUE		"this is not a value"
#define VALUE_NOT_TYPE		"the value does not have the type needed here"
#define VALUE_TOO_LARGE		"the shader's constant values are too large"

static uint32_t value_width_of(const struct wgsl_values *values, const struct wgsl_types *types, uint32_t type);
static int value_room(const struct wgsl_values *values, uint32_t width, const char **why);
static int value_reserve(struct wgsl_values *values, uint32_t width);
static int value_append(struct wgsl_values *values, uint32_t type, uint32_t first, uint32_t *number);
static uint32_t value_scalar_kind(const struct wgsl_types *types, uint32_t type);
static int value_scalar_converts(uint32_t from, uint32_t to);
static int value_result_converts(const struct wgsl_types *types, uint32_t from, uint32_t to);

/*
 * Prepares an empty table of values.
 */
void
wgsl_values_init(
	struct wgsl_values *values)
{
	/* An empty table allocates nothing. */
	wb_vector_init(&values->slots, sizeof(union wgsl_slot));
	wb_vector_init(&values->values, sizeof(struct wgsl_value));
	wb_vector_init(&values->widths, sizeof(uint32_t));
}

/*
 * Frees what a table of values holds.
 */
void
wgsl_values_release(
	struct wgsl_values *values)
{
	/* Frees the scalars, the values and the widths. */
	wb_vector_release(&values->slots);
	wb_vector_release(&values->values);
	wb_vector_release(&values->widths);
}

/*
 * Gives the value of a number the table gave.  The pointer is good until the
 * next value is made.
 */
const struct wgsl_value *
wgsl_value_at(
	const struct wgsl_values *values,
	uint32_t number)
{
	const struct wgsl_value *value;

	assert(number != 0);

	/* The numbers begin at 1. */
	value = wb_vector_at(&values->values, (size_t)number - 1U);

	/* Succeeded: the value of this number. */
	return value;
}

/*
 * Gives scalar index of a value, which must be within the width of its type.
 */
union wgsl_slot
wgsl_value_slot(
	const struct wgsl_values *values,
	uint32_t number,
	uint32_t index)
{
	const struct wgsl_value *value;
	const union wgsl_slot *stored;
	union wgsl_slot slot;

	/* A value that is all zero has no slots, and each of its scalars reads as zero. */
	value = wgsl_value_at(values, number);
	if (value->first == WGSL_VALUE_ZERO) {
		memset(&slot, 0, sizeof(slot));
		return slot;
	}

	/* Reads the scalar from the value's slots. */
	stored = wb_vector_at(&values->slots, (size_t)value->first + index);

	/* Succeeded: the scalar. */
	return *stored;
}

/*
 * Gives how many scalars a value of a type takes: 0 when the type has no
 * value, and 2^32 - 1 when it takes that many or more.
 */
int
wgsl_value_width(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t type,
	uint32_t *width)
{
	const uint32_t *stored;
	uint32_t next;
	uint32_t made;
	int status;

	/* Fills the widths up to this type, each from the ones before it. */
	for (next = (uint32_t)values->widths.count; next <= type; next++) {
		made = value_width_of(values, types, next);
		status = wb_vector_push(&values->widths, &made);
		if (status != 0)
			return status;
	}

	/* Reads the width of this type. */
	stored = wb_vector_at(&values->widths, type);
	*width = *stored;

	/* Succeeded: the width. */
	return 0;
}

/*
 * Makes the value of a type from its scalars, which must not be the table's
 * own.
 */
int
wgsl_value_make(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t type,
	const union wgsl_slot *slots,
	uint32_t *number,
	const char **why)
{
	union wgsl_slot *stored;
	uint32_t width;
	uint32_t first;
	int status;

	/* The type must have values. */
	status = wgsl_value_width(values, types, type, &width);
	if (status != 0)
		return status;
	if (width == 0) {
		*why = VALUE_NOT_VALUE;
		return EINVAL;
	}

	/* The scalars must fit the room of the module. */
	status = value_room(values, width, why);
	if (status != 0)
		return status;
	status = value_reserve(values, width);
	if (status != 0)
		return status;

	/* Copies the scalars after the last ones. */
	first = (uint32_t)values->slots.count;
	stored = (union wgsl_slot *)values->slots.items + first;
	memcpy(stored, slots, (size_t)width * sizeof(*stored));
	values->slots.count += width;

	/* Names the value. */
	status = value_append(values, type, first, number);
	if (status != 0)
		return status;

	/* Succeeded: the value is made. */
	return 0;
}

/*
 * Makes the value of a type whose scalars are all zero, which takes no slots.
 */
int
wgsl_value_zero(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t type,
	uint32_t *number)
{
	int status;

	(void)types;

	/* Names a value without slots. */
	status = value_append(values, type, WGSL_VALUE_ZERO, number);
	if (status != 0)
		return status;

	/* Succeeded: the zero value is made. */
	return 0;
}

/*
 * Makes the value of a type from the values of its parts in order: the
 * members of a structure, the elements of an array, or the components or
 * columns of a vector or a matrix.  Their widths must add up to the type's.
 *
 * Parts that are all zero give a zero value.
 */
int
wgsl_value_join(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t type,
	const uint32_t *parts,
	uint32_t count,
	uint32_t *number,
	const char **why)
{
	const struct wgsl_value *part;
	union wgsl_slot *slots;
	uint64_t total;
	uint32_t width;
	uint32_t part_width;
	uint32_t first;
	uint32_t at;
	uint32_t index;
	int all_zero;
	int status;

	/* The type must have values. */
	status = wgsl_value_width(values, types, type, &width);
	if (status != 0)
		return status;
	if (width == 0) {
		*why = VALUE_NOT_VALUE;
		return EINVAL;
	}

	/* Adds up the parts and notes whether they are all zero. */
	total = 0;
	all_zero = 1;
	for (index = 0; index < count; index++) {
		part = wgsl_value_at(values, parts[index]);
		if (part->first != WGSL_VALUE_ZERO)
			all_zero = 0;
		status = wgsl_value_width(values, types, part->type, &part_width);
		if (status != 0)
			return status;
		total += part_width;
	}
	assert(total == width);

	/* A whole of zero parts is a zero value. */
	if (all_zero) {
		status = wgsl_value_zero(values, types, type, number);
		if (status != 0)
			return status;
		return 0;
	}

	/* The scalars must fit the room of the module. */
	status = value_room(values, width, why);
	if (status != 0)
		return status;
	status = value_reserve(values, width);
	if (status != 0)
		return status;

	/* Copies the scalars of each part after those of the one before. */
	first = (uint32_t)values->slots.count;
	slots = values->slots.items;
	at = first;
	for (index = 0; index < count; index++) {
		part = wgsl_value_at(values, parts[index]);
		status = wgsl_value_width(values, types, part->type, &part_width);
		if (status != 0)
			return status;
		if (part->first == WGSL_VALUE_ZERO)
			memset(slots + at, 0, (size_t)part_width * sizeof(*slots));
		else
			memcpy(slots + at, slots + part->first, (size_t)part_width * sizeof(*slots));
		at += part_width;
	}
	values->slots.count += width;

	/* Names the value. */
	status = value_append(values, type, first, number);
	if (status != 0)
		return status;

	/* Succeeded: the whole is made. */
	return 0;
}

/*
 * Makes the value of one part of a value: component, column, element or
 * member index, which the value must have.  The part shares the slots of the
 * whole.  The column of a matrix is a vector type, made when the table has
 * none.
 */
int
wgsl_value_part(
	struct wgsl_values *values,
	struct wgsl_types *types,
	uint32_t number,
	uint32_t index,
	uint32_t *part,
	const char **why)
{
	const struct wgsl_type *whole;
	const struct wgsl_member *member;
	struct wgsl_value value;
	uint32_t part_type;
	uint32_t member_width;
	uint32_t offset;
	uint32_t first;
	uint32_t other;
	uint32_t kind;
	uint32_t element;
	uint32_t count;
	uint32_t rows;
	int status;

	/* The fields are copied, because making a column type moves the table. */
	value = *wgsl_value_at(values, number);
	whole = wgsl_type_at(types, value.type);
	kind = whole->kind;
	element = whole->element;
	count = whole->count;
	rows = whole->detail;

	/* Each kind of composite has its own part and place; a zero value needs no place. */
	offset = 0;
	switch (kind) {
	case WGSL_TYPE_VECTOR:
		assert(index < count);
		part_type = element;
		offset = index;
		break;
	case WGSL_TYPE_MATRIX:
		assert(index < count);
		status = wgsl_type_vector(types, element, rows, &part_type, why);
		if (status != 0)
			return status;
		offset = index * rows;
		break;
	case WGSL_TYPE_ARRAY:
		part_type = element;
		if (value.first == WGSL_VALUE_ZERO)
			break;
		assert(index < count);
		status = wgsl_value_width(values, types, element, &member_width);
		if (status != 0)
			return status;
		offset = index * member_width;
		break;
	case WGSL_TYPE_STRUCT:
		member = wgsl_member_at(types, value.type, index);
		part_type = member->type;
		if (value.first == WGSL_VALUE_ZERO)
			break;

		/* A member begins after the widths of those before it. */
		for (other = 0; other < index; other++) {
			member = wgsl_member_at(types, value.type, other);
			status = wgsl_value_width(values, types, member->type, &member_width);
			if (status != 0)
				return status;
			offset += member_width;
		}
		break;
	default:
		*why = VALUE_NOT_VALUE;
		return EINVAL;
	}

	/* The part of a zero value is a zero value; otherwise it shares the slots at its place. */
	first = WGSL_VALUE_ZERO;
	if (value.first != WGSL_VALUE_ZERO)
		first = value.first + offset;

	/* Names the part. */
	status = value_append(values, part_type, first, part);
	if (status != 0)
		return status;

	/* Succeeded: the part is a value of its own. */
	return 0;
}

/*
 * Converts a value to a type as the automatic conversion does, giving the
 * value itself when it is of the type already.
 */
int
wgsl_value_convert(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t number,
	uint32_t type,
	uint32_t *made,
	const char **why)
{
	const struct wgsl_type *source;
	const struct wgsl_type *target;
	const struct wgsl_member *member;
	struct wgsl_value value;
	union wgsl_slot *slots;
	uint32_t from_kinds[2];
	uint32_t to_kinds[2];
	uint32_t from_leaf;
	uint32_t to_leaf;
	uint32_t pattern_width;
	uint32_t first_width;
	uint32_t width;
	uint32_t first;
	uint32_t index;
	uint32_t which;
	int converts;
	int status;

	/* A value of the type already is what is asked. */
	value = *wgsl_value_at(values, number);
	if (value.type == type) {
		*made = number;
		return 0;
	}

	/* The types must have an automatic conversion. */
	converts = wgsl_type_converts(types, value.type, type);
	if (converts == 0) {
		*why = VALUE_NOT_TYPE;
		return EINVAL;
	}

	/* A zero value converts to a zero value. */
	if (value.first == WGSL_VALUE_ZERO) {
		status = wgsl_value_zero(values, types, type, made);
		if (status != 0)
			return status;
		return 0;
	}

	/* Arrays repeat the pattern of their element, so only the element decides the kinds. */
	from_leaf = value.type;
	to_leaf = type;
	source = wgsl_type_at(types, from_leaf);
	target = wgsl_type_at(types, to_leaf);
	while (source->kind == WGSL_TYPE_ARRAY) {
		from_leaf = source->element;
		to_leaf = target->element;
		source = wgsl_type_at(types, from_leaf);
		target = wgsl_type_at(types, to_leaf);
	}

	/* A result structure has two members of their own kinds; other leaves have one kind. */
	status = wgsl_value_width(values, types, from_leaf, &pattern_width);
	if (status != 0)
		return status;
	if (source->kind == WGSL_TYPE_STRUCT) {
		member = wgsl_member_at(types, from_leaf, 0U);
		from_kinds[0] = value_scalar_kind(types, member->type);
		status = wgsl_value_width(values, types, member->type, &first_width);
		if (status != 0)
			return status;
		member = wgsl_member_at(types, from_leaf, 1U);
		from_kinds[1] = value_scalar_kind(types, member->type);
		member = wgsl_member_at(types, to_leaf, 0U);
		to_kinds[0] = value_scalar_kind(types, member->type);
		member = wgsl_member_at(types, to_leaf, 1U);
		to_kinds[1] = value_scalar_kind(types, member->type);
	} else {
		from_kinds[0] = value_scalar_kind(types, from_leaf);
		from_kinds[1] = from_kinds[0];
		to_kinds[0] = value_scalar_kind(types, to_leaf);
		to_kinds[1] = to_kinds[0];
		first_width = pattern_width;
	}

	/* The new scalars must fit the room of the module. */
	status = wgsl_value_width(values, types, value.type, &width);
	if (status != 0)
		return status;
	status = value_room(values, width, why);
	if (status != 0)
		return status;
	status = value_reserve(values, width);
	if (status != 0)
		return status;

	/* Converts each scalar; they are counted only once all of them have converted. */
	first = (uint32_t)values->slots.count;
	slots = values->slots.items;
	for (index = 0; index < width; index++) {
		which = 0;
		if (index % pattern_width >= first_width)
			which = 1;
		status = wgsl_scalar_convert(from_kinds[which], to_kinds[which], slots[value.first + index], &slots[first + index], why);
		if (status != 0)
			return status;
	}
	values->slots.count += width;

	/* Names the value. */
	status = value_append(values, type, first, made);
	if (status != 0)
		return status;

	/* Succeeded: the converted value. */
	return 0;
}

/*
 * Whether a value of one type converts automatically to another: an abstract
 * scalar to a number that holds its kind, a vector, matrix or array of fixed
 * size by its components, and the abstract result of frexp or modf to the f32
 * one.
 */
int
wgsl_type_converts(
	const struct wgsl_types *types,
	uint32_t from,
	uint32_t to)
{
	const struct wgsl_type *source;
	const struct wgsl_type *target;
	int converts;

	/* Arrays of the same fixed count convert as their elements do. */
	source = wgsl_type_at(types, from);
	target = wgsl_type_at(types, to);
	while (from != to && source->kind == WGSL_TYPE_ARRAY) {
		if (target->kind != WGSL_TYPE_ARRAY ||
		    source->detail != WGSL_COUNT_FIXED ||
		    target->detail != WGSL_COUNT_FIXED ||
		    source->count != target->count)
			return 0;
		from = source->element;
		to = target->element;
		source = wgsl_type_at(types, from);
		target = wgsl_type_at(types, to);
	}

	/* A type converts to itself. */
	if (from == to)
		return 1;

	/* Other types convert only as their shape allows. */
	converts = 0;
	switch (source->kind) {
	case WGSL_TYPE_ABSTRACT_INT:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		converts = value_scalar_converts(from, to);
		break;
	case WGSL_TYPE_VECTOR:
		if (target->kind == WGSL_TYPE_VECTOR && source->count == target->count)
			converts = value_scalar_converts(source->element, target->element);
		break;
	case WGSL_TYPE_MATRIX:
		if (target->kind == WGSL_TYPE_MATRIX && source->count == target->count && source->detail == target->detail)
			converts = value_scalar_converts(source->element, target->element);
		break;
	case WGSL_TYPE_STRUCT:
		converts = value_result_converts(types, from, to);
		break;
	default:
		break;
	}

	/* Succeeded: the answer. */
	return converts;
}

/* Works out the width of one type from the widths of the types before it. */
static uint32_t
value_width_of(
	const struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t type)
{
	const struct wgsl_type *found;
	const struct wgsl_member *members;
	const uint32_t *widths;
	uint64_t total;
	uint32_t index;

	/* A scalar, a vector and a matrix say how many scalars they hold. */
	found = wgsl_type_at(types, type);
	widths = values->widths.items;
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_INT:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		return 1;
	case WGSL_TYPE_VECTOR:
		return found->count;
	case WGSL_TYPE_MATRIX:
		return found->count * found->detail;
	case WGSL_TYPE_ARRAY:
		/* Only an array of a fixed count has values. */
		if (found->detail != WGSL_COUNT_FIXED)
			return 0;
		total = (uint64_t)widths[found->element] * found->count;
		if (total > VALUE_MAX_WIDTH)
			return VALUE_MAX_WIDTH;
		return (uint32_t)total;
	case WGSL_TYPE_STRUCT:
		/* The members of a structure follow one another in the table. */
		members = wgsl_member_at(types, type, 0U);
		total = 0;
		for (index = 0; index < found->member_count; index++) {
			if (widths[members[index].type] == 0)
				return 0;
			total += widths[members[index].type];
			if (total > VALUE_MAX_WIDTH)
				total = VALUE_MAX_WIDTH;
		}
		return (uint32_t)total;
	default:
		break;
	}

	/* The other types hold no value. */
	return 0;
}

/* Refuses more scalars than the module has room left for. */
static int
value_room(
	const struct wgsl_values *values,
	uint32_t width,
	const char **why)
{
	/* The count never passes the most, so the difference is the room left. */
	if (width > WGSL_MAX_VALUE_SLOTS - values->slots.count) {
		*why = VALUE_TOO_LARGE;
		return EINVAL;
	}

	/* Succeeded: they fit. */
	return 0;
}

/* Makes room for one value and its scalars, so that adding them cannot fail. */
static int
value_reserve(
	struct wgsl_values *values,
	uint32_t width)
{
	int status;

	/* The value first, then the scalars; neither is counted yet. */
	status = wb_vector_reserve(&values->values, 1U);
	if (status != 0)
		return status;
	status = wb_vector_reserve(&values->slots, width);
	if (status != 0)
		return status;

	/* Succeeded: the room is there. */
	return 0;
}

/* Adds a value and gives its number. */
static int
value_append(
	struct wgsl_values *values,
	uint32_t type,
	uint32_t first,
	uint32_t *number)
{
	struct wgsl_value value;
	int status;

	/* Records the type and where the scalars begin. */
	value.type = type;
	value.first = first;
	status = wb_vector_push(&values->values, &value);
	if (status != 0)
		return status;
	*number = (uint32_t)values->values.count;

	/* Succeeded: the value has its number. */
	return 0;
}

/* The kind of the scalars of a scalar, a vector or a matrix. */
static uint32_t
value_scalar_kind(
	const struct wgsl_types *types,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* A vector and a matrix name their component. */
	found = wgsl_type_at(types, type);
	if (found->kind == WGSL_TYPE_VECTOR || found->kind == WGSL_TYPE_MATRIX)
		return found->element;

	/* Succeeded: a scalar's number is its kind. */
	return type;
}

/* Whether a scalar kind converts automatically to another. */
static int
value_scalar_converts(
	uint32_t from,
	uint32_t to)
{
	/* A kind converts to itself. */
	if (from == to)
		return 1;

	/* An abstract integer to any number. */
	if (from == WGSL_TYPE_ABSTRACT_INT) {
		if (to >= WGSL_TYPE_I32 && to <= WGSL_TYPE_ABSTRACT_FLOAT)
			return 1;
		return 0;
	}

	/* An abstract float to the floating point types. */
	if (from == WGSL_TYPE_ABSTRACT_FLOAT) {
		if (to == WGSL_TYPE_F32 || to == WGSL_TYPE_F16)
			return 1;
		return 0;
	}

	/* A concrete kind converts to no other. */
	return 0;
}

/* Whether an abstract result structure of frexp or modf converts to a f32 one. */
static int
value_result_converts(
	const struct wgsl_types *types,
	uint32_t from,
	uint32_t to)
{
	const struct wgsl_type *source;
	const struct wgsl_type *target;
	const struct wgsl_type *member_source;
	const struct wgsl_type *member_target;
	const struct wgsl_member *member;
	uint32_t index;
	uint32_t from_member;
	uint32_t to_member;

	/* Both are structures the language made, of two members. */
	source = wgsl_type_at(types, from);
	target = wgsl_type_at(types, to);
	if (target->kind != WGSL_TYPE_STRUCT ||
	    source->count < VALUE_RESULT_STRUCT ||
	    target->count < VALUE_RESULT_STRUCT ||
	    source->member_count != 2U ||
	    target->member_count != 2U)
		return 0;

	/* Each member keeps its shape: an abstract float becomes f32, and an abstract integer i32. */
	for (index = 0; index < 2U; index++) {
		member = wgsl_member_at(types, from, index);
		from_member = member->type;
		member = wgsl_member_at(types, to, index);
		to_member = member->type;
		if (from_member == to_member)
			continue;
		member_source = wgsl_type_at(types, from_member);
		member_target = wgsl_type_at(types, to_member);
		if (member_source->kind == WGSL_TYPE_VECTOR) {
			if (member_target->kind != WGSL_TYPE_VECTOR || member_target->count != member_source->count)
				return 0;
			from_member = member_source->element;
			to_member = member_target->element;
		}
		if (from_member == WGSL_TYPE_ABSTRACT_FLOAT && to_member == WGSL_TYPE_F32)
			continue;
		if (from_member == WGSL_TYPE_ABSTRACT_INT && to_member == WGSL_TYPE_I32)
			continue;
		return 0;
	}

	/* Succeeded: the members convert. */
	return 1;
}
