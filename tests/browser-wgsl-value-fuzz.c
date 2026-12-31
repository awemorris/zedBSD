/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs random operations of the constant values of WGSL
 * (libbrowser/wgsl/value.c, scalar.c and half.c) on random types and random
 * scalars, and checks what comes out: a value is as wide as its type and
 * lies in the table, its scalars are in the range of their kinds, a whole made
 * of its parts reads as it did, and a refusal has a text.  It serves libFuzzer
 * and the random runs of the host test.
 */

#include "wgsl/value.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most values one run keeps, the most scalars it checks or makes, and the most operations. */
#define FUZZ_VALUES	48U
#define FUZZ_WIDTH	64U
#define FUZZ_STEPS	64U
#define FUZZ_TYPES	32U

/* The bytes the run reads, one by one. */
struct fuzz_input {
	const uint8_t *data;
	size_t size;
	size_t at;
};

/* The types and values of one run. */
struct fuzz_state {
	struct wgsl_types types;
	struct wgsl_values values;
	uint32_t pool[FUZZ_TYPES];
	uint32_t pool_count;
	uint32_t numbers[FUZZ_VALUES];
	uint32_t number_count;
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
static void fuzz_require(int condition, const char *what);
static uint32_t fuzz_byte(struct fuzz_input *input);
static uint64_t fuzz_word(struct fuzz_input *input, int bytes);
static union wgsl_slot fuzz_slot(struct fuzz_input *input, uint32_t kind);
static void fuzz_range(uint32_t kind, union wgsl_slot slot);
static uint32_t fuzz_kinds(const struct wgsl_types *types, uint32_t type, uint32_t *kinds, uint32_t count, uint32_t room);
static void fuzz_types(struct fuzz_state *state);
static void fuzz_value(struct fuzz_state *state, uint32_t number);
static void fuzz_keep(struct fuzz_state *state, uint32_t number);
static uint32_t fuzz_picked_type(const struct fuzz_state *state, uint32_t choice);
static uint32_t fuzz_picked_value(const struct fuzz_state *state, uint32_t choice);
static void fuzz_step(struct fuzz_state *state, struct fuzz_input *input);
static void fuzz_round_trip(struct fuzz_state *state, uint32_t number);
static void fuzz_scalar(struct fuzz_input *input);

int
LLVMFuzzerTestOneInput(
	const uint8_t *data,
	size_t size)
{
	static struct fuzz_state state;
	struct fuzz_input input;
	uint32_t step;

	input.data = data;
	input.size = size;
	input.at = 0;
	memset(&state, 0, sizeof(state));
	wgsl_types_init(&state.types);
	wgsl_values_init(&state.values);
	fuzz_types(&state);
	for (step = 0; step < FUZZ_STEPS && input.at < input.size; step++)
		fuzz_step(&state, &input);
	wgsl_values_release(&state.values);
	wgsl_types_release(&state.types);
	return 0;
}

/* Stops the run at a property that does not hold. */
static void
fuzz_require(
	int condition,
	const char *what)
{
	if (condition != 0)
		return;

	fprintf(stderr, "a property does not hold: %s\n", what);
	abort();
}

/* The next byte, 0 after the last. */
static uint32_t
fuzz_byte(
	struct fuzz_input *input)
{
	uint32_t byte;

	if (input->at >= input->size)
		return 0;
	byte = input->data[input->at];
	input->at++;
	return byte;
}

/* A word of so many bytes. */
static uint64_t
fuzz_word(
	struct fuzz_input *input,
	int bytes)
{
	uint64_t word;
	int index;

	word = 0;
	for (index = 0; index < bytes; index++)
		word |= (uint64_t)fuzz_byte(input) << (index * 8);
	return word;
}

/* A scalar of a kind, in the kind's range. */
static union wgsl_slot
fuzz_slot(
	struct fuzz_input *input,
	uint32_t kind)
{
	union wgsl_slot slot;
	uint32_t bits;
	uint64_t word;
	float narrow;
	double wide;

	slot.integer = 0;
	switch (kind) {
	case WGSL_TYPE_BOOL:
		slot.integer = fuzz_byte(input) & 1U;
		break;
	case WGSL_TYPE_I32:
		bits = (uint32_t)fuzz_word(input, 4);
		memcpy(&slot.integer, &bits, sizeof(bits));
		slot.integer = (int32_t)bits;
		break;
	case WGSL_TYPE_U32:
		slot.integer = (uint32_t)fuzz_word(input, 4);
		break;
	case WGSL_TYPE_F32:
		bits = (uint32_t)fuzz_word(input, 4);
		memcpy(&narrow, &bits, sizeof(narrow));
		if (!isfinite(narrow))
			narrow = 1.5f;
		slot.number = narrow;
		break;
	case WGSL_TYPE_F16:
		wide = wgsl_half_number((uint32_t)fuzz_word(input, 2));
		if (!isfinite(wide))
			wide = 1.5;
		slot.number = wide;
		break;
	case WGSL_TYPE_ABSTRACT_INT:
		word = fuzz_word(input, 8);
		memcpy(&slot.integer, &word, sizeof(word));
		break;
	default:
		word = fuzz_word(input, 8);
		memcpy(&wide, &word, sizeof(wide));
		if (!isfinite(wide))
			wide = -2.5;
		slot.number = wide;
		break;
	}
	return slot;
}

/* A scalar of a kind lies in the kind's range. */
static void
fuzz_range(
	uint32_t kind,
	union wgsl_slot slot)
{
	double rounded;
	int status;

	switch (kind) {
	case WGSL_TYPE_BOOL:
		fuzz_require(slot.integer == 0 || slot.integer == 1, "a bool is 0 or 1");
		break;
	case WGSL_TYPE_I32:
		fuzz_require(slot.integer >= INT32_MIN && slot.integer <= INT32_MAX, "an i32 is in range");
		break;
	case WGSL_TYPE_U32:
		fuzz_require(slot.integer >= 0 && slot.integer <= (int64_t)UINT32_MAX, "a u32 is in range");
		break;
	case WGSL_TYPE_F32:
		fuzz_require(isfinite(slot.number) && (double)(float)slot.number == slot.number, "an f32 is a float");
		break;
	case WGSL_TYPE_F16:
		status = wgsl_half_round(slot.number, &rounded);
		fuzz_require(status == 0 && rounded == slot.number, "an f16 is a half");
		break;
	case WGSL_TYPE_ABSTRACT_FLOAT:
		fuzz_require(isfinite(slot.number), "an abstract float is finite");
		break;
	default:
		break;
	}
}

/* The kind of each scalar of a type, in order; how many there are up to the room. */
static uint32_t
fuzz_kinds(
	const struct wgsl_types *types,
	uint32_t type,
	uint32_t *kinds,
	uint32_t count,
	uint32_t room)
{
	const struct wgsl_type *found;
	uint32_t index;
	uint32_t parts;

	found = wgsl_type_at(types, type);
	if (found->kind >= WGSL_TYPE_BOOL && found->kind <= WGSL_TYPE_ABSTRACT_FLOAT) {
		if (count < room)
			kinds[count] = found->kind;
		return count + 1U;
	}
	parts = found->count;
	if (found->kind == WGSL_TYPE_MATRIX)
		parts = found->count * found->detail;
	if (found->kind == WGSL_TYPE_STRUCT) {
		for (index = 0; index < found->member_count; index++)
			count = fuzz_kinds(types, wgsl_member_at(types, type, index)->type, kinds, count, room);
		return count;
	}
	for (index = 0; index < parts && count < room; index++)
		count = fuzz_kinds(types, found->element, kinds, count, room);
	return count;
}

/* Makes the types a run draws from. */
static void
fuzz_types(
	struct fuzz_state *state)
{
	struct wgsl_member members[3];
	struct wgsl_member *stored;
	const char *why;
	uint32_t made;
	uint32_t at;
	uint32_t kind;
	uint32_t vec3f;
	uint32_t vn2;
	uint32_t vi2;

	for (kind = WGSL_TYPE_BOOL; kind <= WGSL_TYPE_ABSTRACT_FLOAT; kind++) {
		state->pool[state->pool_count++] = kind;
		fuzz_require(wgsl_type_vector(&state->types, kind, 2U + kind % 3U, &made, &why) == 0, "vector");
		state->pool[state->pool_count++] = made;
	}
	fuzz_require(wgsl_type_vector(&state->types, WGSL_TYPE_F32, 3U, &vec3f, &why) == 0, "vec3f");
	fuzz_require(wgsl_type_matrix(&state->types, WGSL_TYPE_F32, 2U, 3U, &made, &why) == 0, "mat2x3f");
	state->pool[state->pool_count++] = made;
	fuzz_require(wgsl_type_matrix(&state->types, WGSL_TYPE_ABSTRACT_FLOAT, 3U, 2U, &made, &why) == 0, "abstract mat3x2");
	state->pool[state->pool_count++] = made;
	fuzz_require(wgsl_type_array(&state->types, vec3f, WGSL_COUNT_FIXED, 4U, &made, &why) == 0, "array of vec3f");
	state->pool[state->pool_count++] = made;
	fuzz_require(wgsl_type_array(&state->types, WGSL_TYPE_ABSTRACT_INT, WGSL_COUNT_FIXED, 3U, &made, &why) == 0, "abstract array");
	state->pool[state->pool_count++] = made;
	fuzz_require(wgsl_type_array(&state->types, WGSL_TYPE_I32, WGSL_COUNT_FIXED, 3U, &made, &why) == 0, "array of i32");
	state->pool[state->pool_count++] = made;
	fuzz_require(wgsl_type_array(&state->types, WGSL_TYPE_I32, WGSL_COUNT_FIXED, 3000000U, &made, &why) == 0, "large array");
	state->pool[state->pool_count++] = made;

	memset(members, 0, sizeof(members));
	members[0].name = 1U;
	members[0].type = vec3f;
	members[1].name = 2U;
	members[1].type = WGSL_TYPE_I32;
	members[2].name = 3U;
	fuzz_require(wgsl_type_matrix(&state->types, WGSL_TYPE_F32, 2U, 2U, &members[2].type, &why) == 0, "mat2x2f");
	fuzz_require(wgsl_type_struct(&state->types, 9U, members, 3U, &made, &at, &why) == 0, "struct");
	state->pool[state->pool_count++] = made;

	/* The frexp results, f32 and abstract: the abstract one is made concrete and then set. */
	fuzz_require(wgsl_type_vector(&state->types, WGSL_TYPE_ABSTRACT_INT, 2U, &vn2, &why) == 0, "vn2");
	fuzz_require(wgsl_type_vector(&state->types, WGSL_TYPE_I32, 2U, &vi2, &why) == 0, "vi2");
	fuzz_require(wgsl_type_vector(&state->types, WGSL_TYPE_F32, 2U, &members[0].type, &why) == 0, "vf2");
	members[1].type = vi2;
	fuzz_require(wgsl_type_struct(&state->types, 0x80000001U, members, 2U, &made, &at, &why) == 0, "concrete result");
	state->pool[state->pool_count++] = made;
	fuzz_require(wgsl_type_struct(&state->types, 0x80000002U, members, 2U, &made, &at, &why) == 0, "abstract result");
	state->pool[state->pool_count++] = made;
	stored = (struct wgsl_member *)state->types.members.items + wgsl_type_at(&state->types, made)->members;
	fuzz_require(wgsl_type_vector(&state->types, WGSL_TYPE_ABSTRACT_FLOAT, 2U, &stored[0].type, &why) == 0, "vx2");
	stored = (struct wgsl_member *)state->types.members.items + wgsl_type_at(&state->types, made)->members;
	stored[1].type = vn2;
}

/* A value holds together: its width is its type's, it lies in the table, and its scalars are in range. */
static void
fuzz_value(
	struct fuzz_state *state,
	uint32_t number)
{
	const struct wgsl_value *value;
	uint32_t kinds[FUZZ_WIDTH];
	uint32_t width;
	uint32_t count;
	uint32_t index;

	fuzz_require(number != 0U && number <= state->values.values.count, "a value's number is in the table");
	value = wgsl_value_at(&state->values, number);
	fuzz_require(wgsl_value_width(&state->values, &state->types, value->type, &width) == 0, "a width");
	fuzz_require(width != 0U, "a value's type has a value");
	if (value->first != WGSL_VALUE_ZERO)
		fuzz_require((size_t)value->first + width <= state->values.slots.count, "a value lies in the slots");
	if (width > FUZZ_WIDTH)
		return;
	count = fuzz_kinds(&state->types, value->type, kinds, 0U, FUZZ_WIDTH);
	fuzz_require(count == width, "a value is as wide as its type");
	for (index = 0; index < width; index++)
		fuzz_range(kinds[index], wgsl_value_slot(&state->values, number, index));
}

/* Keeps a value for later operations. */
static void
fuzz_keep(
	struct fuzz_state *state,
	uint32_t number)
{
	fuzz_value(state, number);
	if (state->number_count < FUZZ_VALUES) {
		state->numbers[state->number_count] = number;
		state->number_count++;
	}
}

/* One of the types. */
static uint32_t
fuzz_picked_type(
	const struct fuzz_state *state,
	uint32_t choice)
{
	return state->pool[choice % state->pool_count];
}

/* One of the values kept, 0 when there is none. */
static uint32_t
fuzz_picked_value(
	const struct fuzz_state *state,
	uint32_t choice)
{
	if (state->number_count == 0U)
		return 0;
	return state->numbers[choice % state->number_count];
}

/* One operation. */
static void
fuzz_step(
	struct fuzz_state *state,
	struct fuzz_input *input)
{
	union wgsl_slot slots[FUZZ_WIDTH];
	uint32_t kinds[FUZZ_WIDTH];
	const struct wgsl_type *found;
	const char *why;
	uint32_t type;
	uint32_t number;
	uint32_t made;
	uint32_t width;
	uint32_t index;
	uint32_t count;
	size_t slots_before;
	size_t values_before;
	int status;

	why = NULL;
	slots_before = state->values.slots.count;
	values_before = state->values.values.count;
	switch (fuzz_byte(input) % 6U) {
	case 0:
		/* A value of random scalars. */
		type = fuzz_picked_type(state, fuzz_byte(input));
		fuzz_require(wgsl_value_width(&state->values, &state->types, type, &width) == 0, "a width");
		if (width == 0U || width > FUZZ_WIDTH)
			break;
		fuzz_kinds(&state->types, type, kinds, 0U, FUZZ_WIDTH);
		for (index = 0; index < width; index++)
			slots[index] = fuzz_slot(input, kinds[index]);
		status = wgsl_value_make(&state->values, &state->types, type, slots, &number, &why);
		fuzz_require(status == 0, "a value of random scalars is made");
		fuzz_keep(state, number);
		break;
	case 1:
		/* A zero value. */
		type = fuzz_picked_type(state, fuzz_byte(input));
		status = wgsl_value_zero(&state->values, &state->types, type, &number);
		fuzz_require(status == 0, "a zero value is made");
		fuzz_keep(state, number);
		break;
	case 2:
		/* A part, and the whole put together again. */
		number = fuzz_picked_value(state, fuzz_byte(input));
		if (number == 0U)
			break;
		found = wgsl_type_at(&state->types, wgsl_value_at(&state->values, number)->type);
		count = found->count;
		if (found->kind == WGSL_TYPE_STRUCT)
			count = found->member_count;
		if (found->kind < WGSL_TYPE_VECTOR)
			break;
		status = wgsl_value_part(&state->values, &state->types, number, fuzz_byte(input) % count, &made, &why);
		fuzz_require(status == 0, "a part is taken");
		fuzz_require(state->values.slots.count == slots_before, "a part takes no slot");
		fuzz_keep(state, made);
		fuzz_round_trip(state, number);
		break;
	case 3:
		/* A conversion to a random type. */
		number = fuzz_picked_value(state, fuzz_byte(input));
		if (number == 0U)
			break;
		type = fuzz_picked_type(state, fuzz_byte(input));
		status = wgsl_value_convert(&state->values, &state->types, number, type, &made, &why);
		if (status == 0) {
			fuzz_require(wgsl_type_converts(&state->types, wgsl_value_at(&state->values, number)->type, type) == 1, "a converted value had a conversion");
			fuzz_require(wgsl_value_at(&state->values, made)->type == type, "a converted value has the type");
			fuzz_keep(state, made);
		} else {
			fuzz_require(status == EINVAL && why != NULL && why[0] != '\0', "a refused conversion has a text");
			fuzz_require(state->values.slots.count == slots_before && state->values.values.count == values_before, "a refusal changes nothing");
		}
		break;
	default:
		fuzz_scalar(input);
		break;
	}
}

/* Takes every part of a small composite and puts them together: the scalars read as before. */
static void
fuzz_round_trip(
	struct fuzz_state *state,
	uint32_t number)
{
	uint32_t parts[FUZZ_WIDTH];
	const struct wgsl_type *found;
	const char *why;
	union wgsl_slot before;
	union wgsl_slot after;
	uint32_t type;
	uint32_t count;
	uint32_t width;
	uint32_t made;
	uint32_t index;
	int status;

	type = wgsl_value_at(&state->values, number)->type;
	found = wgsl_type_at(&state->types, type);
	count = found->count;
	if (found->kind == WGSL_TYPE_STRUCT)
		count = found->member_count;
	fuzz_require(wgsl_value_width(&state->values, &state->types, type, &width) == 0, "a width");
	if (count > FUZZ_WIDTH || width > FUZZ_WIDTH)
		return;
	for (index = 0; index < count; index++) {
		status = wgsl_value_part(&state->values, &state->types, number, index, &parts[index], &why);
		fuzz_require(status == 0, "a part is taken");
		fuzz_value(state, parts[index]);
	}
	status = wgsl_value_join(&state->values, &state->types, type, parts, count, &made, &why);
	fuzz_require(status == 0, "parts are joined");
	fuzz_value(state, made);
	for (index = 0; index < width; index++) {
		before = wgsl_value_slot(&state->values, number, index);
		after = wgsl_value_slot(&state->values, made, index);
		fuzz_require(memcmp(&before, &after, sizeof(before)) == 0, "a joined value reads as before");
	}
}

/* An operator, a conversion or a binary16 rounding of random scalars. */
static void
fuzz_scalar(
	struct fuzz_input *input)
{
	static const enum wgsl_token_kind binaries[] = {
		WGSL_TOKEN_PLUS, WGSL_TOKEN_MINUS, WGSL_TOKEN_STAR, WGSL_TOKEN_SLASH, WGSL_TOKEN_PERCENT,
		WGSL_TOKEN_EQUAL, WGSL_TOKEN_NOT_EQUAL, WGSL_TOKEN_LESS, WGSL_TOKEN_LESS_EQUAL, WGSL_TOKEN_GREATER,
		WGSL_TOKEN_GREATER_EQUAL, WGSL_TOKEN_AND, WGSL_TOKEN_OR, WGSL_TOKEN_CARET, WGSL_TOKEN_AND_AND,
		WGSL_TOKEN_OR_OR, WGSL_TOKEN_SHIFT_LEFT, WGSL_TOKEN_SHIFT_RIGHT
	};
	static const enum wgsl_token_kind unaries[] = {WGSL_TOKEN_MINUS, WGSL_TOKEN_TILDE, WGSL_TOKEN_BANG};
	union wgsl_slot left;
	union wgsl_slot right;
	union wgsl_slot result;
	const char *why;
	enum wgsl_token_kind operator;
	uint32_t kind;
	uint32_t target;
	uint32_t result_kind;
	uint32_t choice;
	int status;

	why = NULL;
	choice = fuzz_byte(input) % 4U;
	kind = WGSL_TYPE_BOOL + fuzz_byte(input) % 7U;
	target = WGSL_TYPE_BOOL + fuzz_byte(input) % 7U;
	left = fuzz_slot(input, kind);
	result_kind = kind;
	if (choice == 0U) {
		operator = binaries[fuzz_byte(input) % (sizeof(binaries) / sizeof(binaries[0]))];
		right = fuzz_slot(input, kind);
		if (operator == WGSL_TOKEN_SHIFT_LEFT || operator == WGSL_TOKEN_SHIFT_RIGHT)
			right = fuzz_slot(input, WGSL_TYPE_U32);
		if (operator == WGSL_TOKEN_SHIFT_LEFT || operator == WGSL_TOKEN_SHIFT_RIGHT)
			right.integer %= 80;
		status = wgsl_scalar_binary(operator, kind, left, right, &result, &why);
		if (operator >= WGSL_TOKEN_EQUAL && operator <= WGSL_TOKEN_GREATER_EQUAL &&
		    operator != WGSL_TOKEN_SHIFT_LEFT)
			result_kind = WGSL_TYPE_BOOL;
	} else if (choice == 1U) {
		operator = unaries[fuzz_byte(input) % 3U];
		status = wgsl_scalar_unary(operator, kind, left, &result, &why);
	} else if (choice == 2U) {
		status = wgsl_scalar_cast(kind, target, left, &result, &why);
		result_kind = target;
	} else {
		status = wgsl_scalar_convert(kind, target, left, &result, &why);
		result_kind = target;
	}
	if (status != 0) {
		fuzz_require(status == EINVAL && why != NULL && why[0] != '\0', "a refused operation has a text");
		return;
	}
	fuzz_range(result_kind, result);
}
