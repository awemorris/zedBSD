/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * BigInt (ws074-p230): the BigInt function (not a constructor), BigInt.asIntN
 * and BigInt.asUintN, and BigInt.prototype with toString, toLocaleString and
 * valueOf.  The arithmetic is in vm/bigint.c.
 */

#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <string.h>

static int bigint_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int bigint_as_int_n(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int bigint_as_uint_n(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int bigint_text(struct vm_realm *realm, vm_value value, unsigned radix, vm_value *result);
static int bigint_to_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int bigint_to_locale_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int bigint_value_of(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int bigint_this(struct vm_realm *realm, vm_value this_value, struct vm_bigint **big);
static int bigint_as_n(struct vm_realm *realm, const vm_value *args, unsigned count, int is_signed, vm_value *result);

/* Installs BigInt and its prototype. */
int
js_builtin_install_bigint(
	struct vm_realm *realm)
{
	vm_value constructor;
	vm_value prototype;
	struct vm_function *made;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_local(realm->heap, &prototype);

	/* The prototype, rooted in the realm before the function that refers to it. */
	prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (prototype == VM_VALUE_EMPTY) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	realm->intrinsics[VM_INTRINSIC_BIGINT_PROTOTYPE] = vm_object_of(prototype);
	error = js_builtin_constructor(realm, "BigInt", 1, bigint_call, NULL, vm_object_of(prototype), &made);
	if (error != 0) {
		vm_pin_leave(realm->heap, mark);
		return error;
	}
	constructor = vm_value_cell(made);

	/* The functions. */
	error = js_builtin_method(realm, vm_object_of(constructor), "asIntN", 2, bigint_as_int_n);
	if (error != 0) {
		vm_pin_leave(realm->heap, mark);
		return error;
	}
	error = js_builtin_method(realm, vm_object_of(constructor), "asUintN", 2, bigint_as_uint_n);
	if (error != 0) {
		vm_pin_leave(realm->heap, mark);
		return error;
	}
	error = js_builtin_method(realm, vm_object_of(prototype), "toString", 0, bigint_to_string);
	if (error != 0) {
		vm_pin_leave(realm->heap, mark);
		return error;
	}
	error = js_builtin_method(realm, vm_object_of(prototype), "toLocaleString", 0, bigint_to_locale_string);
	if (error != 0) {
		vm_pin_leave(realm->heap, mark);
		return error;
	}
	error = js_builtin_method(realm, vm_object_of(prototype), "valueOf", 0, bigint_value_of);
	if (error != 0) {
		vm_pin_leave(realm->heap, mark);
		return error;
	}
	error = js_builtin_tag(realm, vm_object_of(prototype), "BigInt");
	if (error != 0) {
		vm_pin_leave(realm->heap, mark);
		return error;
	}

	/* Succeeded: BigInt is installed. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* BigInt(value): a number that is an integer, a string, a boolean or a BigInt becomes a BigInt. */
static int
bigint_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value primitive;
	double number;
	double whole;
	int is_number;
	int infinite;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &primitive);

	/* The value as a primitive. */
	status = vm_to_primitive(realm, js_argument(args, count, 0), VM_HINT_NUMBER, &primitive);
	if (status != 0)
		return status;

	/* A number must be an integer. */
	is_number = vm_value_is_number(primitive);
	if (is_number) {
		number = vm_value_as_number(primitive);
		if (number != number) {
			status = vm_throw_range_error(realm, "Only a whole number has a BigInt, and this number is not an integer");
			return status;
		}

		/* Infinity has no integer BigInt representation. */
		infinite = isinf(number);
		if (infinite) {
			status = vm_throw_range_error(realm, "Only a whole number has a BigInt, and this number is not an integer");
			return status;
		}

		/* A finite Number must have no fractional part. */
		whole = floor(number);
		if (number != whole) {
			status = vm_throw_range_error(realm, "Only a whole number has a BigInt, and this number is not an integer");
			return status;
		}

		/* The constructor alone accepts an exact integer Number. */
		status = vm_bigint_from_double(realm->heap, number, result);
		if (status != 0)
			return status;

		/* Succeeded: the constructor accepts an exact integer Number. */
		return 0;
	}

	/* Non-Number constructor inputs share ToBigInt, including complete Unicode whitespace handling. */
	status = vm_to_bigint(realm, primitive, result);
	if (status != 0)
		return status;

	/* Succeeded: constructor Number handling and language ToBigInt remain distinct. */
	return 0;
}

/* The shared body of asIntN and asUintN: (bits, bigint). */
static int
bigint_as_n(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int is_signed,
	vm_value *result)
{
	struct vm_bigint *big;
	vm_value argument;
	double bits;
	size_t mark;
	int status;

	/* The bit count as an integer index. */
	status = vm_to_number(realm, js_argument(args, count, 0), &bits);
	if (status != 0)
		return status;
	if (bits != bits)
		bits = 0.0;
	bits = trunc(bits);
	if (bits < 0.0 || bits > 9007199254740991.0) {
		status = vm_throw_range_error(realm, "The number of bits is a whole number from 0 to 2^53 - 1, and this one is outside that");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);

	/* ToBigInt rejects Number inputs even when the bit count is zero. */
	argument = js_argument(args, count, 1);
	status = vm_to_bigint(realm, argument, &argument);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	big = vm_value_as_bigint(argument);
	status = vm_bigint_as_n(realm, (uint64_t)bits, is_signed, big, result);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the properly converted BigInt is truncated to the requested width. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

static int
bigint_as_int_n(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	return bigint_as_n(realm, args, count, 1, result);
}

static int
bigint_as_uint_n(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	return bigint_as_n(realm, args, count, 0, result);
}

/* Finds the BigInt a method's this value is: a BigInt or a BigInt wrapper. */
static int
bigint_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct vm_bigint **big)
{
	struct vm_object *object;
	int status;

	*big = vm_value_as_bigint(this_value);
	if (*big != NULL)
		return 0;
	if (vm_value_is_object(this_value)) {
		object = (struct vm_object *)vm_value_as_cell(this_value);
		if (object->kind == VM_KIND_BIGINT) {
			*big = vm_value_as_bigint(object->internal);
			if (*big != NULL)
				return 0;
		}
	}
	status = vm_throw_type_error(realm, "BigInt.prototype method called on a value that is not a BigInt");
	return status;
}

/* BigInt.prototype.toString(radix). */
static int
bigint_to_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value big;
	vm_value radix_value;
	double radix;
	struct vm_bigint *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &big);

	status = bigint_this(realm, this_value, &made);
	if (status != 0)
		return status;
	big = vm_value_cell(made);

	/* The radix, 10 by default. */
	radix = 10.0;
	radix_value = js_argument(args, count, 0);
	if (radix_value != VM_VALUE_UNDEFINED) {
		status = vm_to_number(realm, radix_value, &radix);
		if (status != 0)
			return status;
		radix = trunc(radix);
	}
	if (radix != radix || radix < 2.0 || radix > 36.0) {
		status = vm_throw_range_error(realm, "toString() radix argument must be between 2 and 36");
		return status;
	}

	/* Succeeded: the digits, or the failure to make them. */
	return bigint_text(realm, big, (unsigned)radix, result);
}

/* Makes the string of a BigInt's digits in a radix from 2 to 36.  The value needs no pin: it is not read after the string's allocation. */
static int
bigint_text(
	struct vm_realm *realm,
	vm_value value,
	unsigned radix,
	vm_value *result)
{
	struct vm_string *string;
	struct wb_buffer text;
	int status;

	/* The digits. */
	wb_buffer_init(&text);
	status = vm_bigint_to_text(realm->heap, vm_bigint_of(value), (int)radix, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}
	string = vm_string_from_utf8(realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/* BigInt.prototype.toLocaleString(): the decimal digits. */
static int
bigint_to_locale_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_bigint *big;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* As toString(). */
	status = bigint_this(realm, this_value, &big);
	if (status != 0)
		return status;
	return bigint_text(realm, vm_value_cell(big), 10U, result);
}

/* BigInt.prototype.valueOf(). */
static int
bigint_value_of(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_bigint *big;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = bigint_this(realm, this_value, &big);
	if (status != 0)
		return status;
	*result = vm_value_cell(big);
	return 0;
}
