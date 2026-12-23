/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of the script group "geometry" (bind/surface-js/geometry.js):
 * DOMPoint, DOMQuad and DOMMatrix.  The script holds the types and their
 * arithmetic; it takes from here the C library's functions, the DOMRect a
 * quad's bounds are, and the elements of Float32Array and Float64Array.
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>

/* The numbers of a 3D matrix; a 2D one has six. */
#define GEOMETRY_GROUP_ELEMENTS 16U
#define GEOMETRY_GROUP_ELEMENTS_2D 6U

static int geometry_group_sin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_group_cos(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_group_tan(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_group_sqrt(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_group_atan2(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_group_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_group_floats(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_group_make_floats(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int geometry_group_numbers(const vm_value *args, unsigned count, unsigned wanted, double *numbers);

/* The natives the script's host has besides the common ones.  Constant for the life of the program. */
const struct bind_group_native bind_geometry_natives[] = {
	{ "sin", 1, geometry_group_sin },
	{ "cos", 1, geometry_group_cos },
	{ "tan", 1, geometry_group_tan },
	{ "sqrt", 1, geometry_group_sqrt },
	{ "atan2", 2, geometry_group_atan2 },
	{ "rect", 4, geometry_group_rect },
	{ "floats", 2, geometry_group_floats },
	{ "makeFloats", 17, geometry_group_make_floats },
	{ NULL, 0, NULL }
};

/* sin(x), as Math.sin computes it. */
static int
geometry_group_sin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double numbers[1];
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The script passes one number. */
	error = geometry_group_numbers(args, count, 1U, numbers);
	if (error != 0)
		return error;

	/* Succeeded: the sine. */
	*result = vm_value_number(sin(numbers[0]));
	return 0;
}

/* cos(x), as Math.cos computes it. */
static int
geometry_group_cos(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double numbers[1];
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The script passes one number. */
	error = geometry_group_numbers(args, count, 1U, numbers);
	if (error != 0)
		return error;

	/* Succeeded: the cosine. */
	*result = vm_value_number(cos(numbers[0]));
	return 0;
}

/* tan(x), as Math.tan computes it. */
static int
geometry_group_tan(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double numbers[1];
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The script passes one number. */
	error = geometry_group_numbers(args, count, 1U, numbers);
	if (error != 0)
		return error;

	/* Succeeded: the tangent. */
	*result = vm_value_number(tan(numbers[0]));
	return 0;
}

/* sqrt(x), as Math.sqrt computes it. */
static int
geometry_group_sqrt(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double numbers[1];
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The script passes one number. */
	error = geometry_group_numbers(args, count, 1U, numbers);
	if (error != 0)
		return error;

	/* Succeeded: the square root. */
	*result = vm_value_number(sqrt(numbers[0]));
	return 0;
}

/* atan2(y, x), as Math.atan2 computes it. */
static int
geometry_group_atan2(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double numbers[2];
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The script passes two numbers. */
	error = geometry_group_numbers(args, count, 2U, numbers);
	if (error != 0)
		return error;

	/* Succeeded: the angle. */
	*result = vm_value_number(atan2(numbers[0], numbers[1]));
	return 0;
}

/* rect(x, y, width, height): a DOMRect, the bounds of a quad. */
static int
geometry_group_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double numbers[4];
	int status;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The script passes the four numbers. */
	error = geometry_group_numbers(args, count, 4U, numbers);
	if (error != 0)
		return error;

	/* A window that is gone makes none. */
	window = bind_window_of(realm);
	if (window == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The rectangle, as a getBoundingClientRect one. */
	error = bind_rect_create(window, numbers[0], numbers[1], numbers[2], numbers[3], result);
	if (error != 0)
		return error;

	/* Succeeded: the rectangle. */
	return 0;
}

/*
 * floats(value, bits): the elements of a Float32Array (bits 32) or a
 * Float64Array (bits 64) when value is one, or null.  An array of a length
 * that is no matrix's (6 or 16) is given as an empty array.
 */
static int
geometry_group_floats(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double numbers[GEOMETRY_GROUP_ELEMENTS];
	vm_value values[GEOMETRY_GROUP_ELEMENTS];
	double bits;
	size_t length;
	uint32_t index;
	int matches;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The script passes the value and the number of bits. */
	if (count < 2U)
		return EINVAL;
	error = geometry_group_numbers(args + 1, 1U, 1U, &bits);
	if (error != 0)
		return error;

	/* A value that is no array of that type is null. */
	length = 0;
	matches = js_typed_float_values(args[0], (int)bits, numbers, GEOMETRY_GROUP_ELEMENTS, &length);
	if (!matches) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* A length that is no matrix's gives an empty array. */
	if (length != GEOMETRY_GROUP_ELEMENTS && length != GEOMETRY_GROUP_ELEMENTS_2D)
		length = 0;

	/* The numbers, as the script's array. */
	for (index = 0; index < (uint32_t)length; index++)
		values[index] = vm_value_number(numbers[index]);
	error = js_builtin_array(realm, values, (uint32_t)length, result);
	if (error != 0)
		return error;

	/* Succeeded: the array of the numbers. */
	return 0;
}

/* makeFloats(bits, ...numbers): a new Float32Array or Float64Array of the sixteen numbers. */
static int
geometry_group_make_floats(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double numbers[1U + GEOMETRY_GROUP_ELEMENTS];
	int error;

	UNUSED_PARAMETER(this_value);

	/* The script passes the number of bits and the sixteen numbers. */
	error = geometry_group_numbers(args, count, 1U + GEOMETRY_GROUP_ELEMENTS, numbers);
	if (error != 0)
		return error;

	/* The typed array of them. */
	error = js_typed_floats_from(realm, (int)numbers[0], numbers + 1, GEOMETRY_GROUP_ELEMENTS, result);
	if (error != 0)
		return error;

	/* Succeeded: the typed array. */
	return 0;
}

/* Reads the numbers a script passes a native; EINVAL (a mismatch of the script and the native) when they are not that many numbers. */
static int
geometry_group_numbers(
	const vm_value *args,
	unsigned count,
	unsigned wanted,
	double *numbers)
{
	unsigned index;

	/* As many arguments as the native takes. */
	if (count < wanted)
		return EINVAL;

	/* Each is a number already (the script converts). */
	for (index = 0; index < wanted; index++) {
		if (!vm_value_is_number(args[index]))
			return EINVAL;
		numbers[index] = vm_value_as_number(args[index]);
	}

	/* Succeeded: the numbers. */
	return 0;
}
