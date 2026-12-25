/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The value of the engine: its form, its constants, and the inline
 * functions that make one, tell what it is and read it.
 *
 * What a cell holds is not known here: a cell's value is an address, and
 * the heap's own header says what is there.
 */

#ifndef KEILAND_BROWSER_VM_VALUE_H
#define KEILAND_BROWSER_VM_VALUE_H

#include <stdint.h>
#include <string.h>

/* What a value that is no number and no constant points to. */
struct vm_cell;

/* The small constants. */
#define VM_VALUE_EMPTY 0x00ULL
#define VM_VALUE_NULL 0x02ULL
#define VM_VALUE_FALSE 0x06ULL
#define VM_VALUE_TRUE 0x07ULL
#define VM_VALUE_UNDEFINED 0x0AULL

/* The tag every number has some of, and an int32 has all of. */
#define VM_VALUE_INT32_TAG 0xFFFE000000000000ULL

/* The bit the small constants share and cells never have. */
#define VM_VALUE_OTHER_TAG 0x02ULL

/* What is added to a double's bits. */
#define VM_VALUE_DOUBLE_OFFSET (1ULL << 49)

/*
 * A value made later: what a property holds until it is first read.  The low
 * byte is the tag, which no other value has (it has the other constants' bit,
 * so it is no cell, and no constant equals it); the bits above it hold the
 * number the realm's maker is given, and the value stays below the numbers.
 *
 * A slot may hold one only (a) on a global object with VM_OBJECT_LAZY_SLOTS,
 * as its data's value, or (b) on another object, as an accessor's
 * (VM_PROPERTY_ACCESSOR) value, put there by vm_object_add_lazy_accessors.
 * In (b) the object's internal value is the realm that added it, whose
 * lazy_make makes the accessor.  Either way the lookup that finds the value
 * has the realm make it and store it first (vm_property_find_own), so no script
 * ever sees one, and another object's accessor cell is read from a slot only
 * after that lookup.  A global object's accessor is never made later: the
 * global caches and an assignment to the global object read its cell from
 * the slot without that lookup.
 */
#define VM_VALUE_LAZY_TAG 0x12ULL
#define VM_VALUE_LAZY_SHIFT 8U
#define VM_VALUE_LAZY_MAX 0xFFFFFFFFU

/* The bits of the canonical NaN, the one NaN a value holds. */
#define VM_VALUE_NAN_BITS 0x7FF8000000000000ULL

/*
 * A value of the engine: 64 bits, NaN-boxed as in JavaScriptCore.
 *
 * A cell (an object, a string, a symbol) is its pointer, whose top 16 bits
 * are zero and whose low 4 bits are zero (cells are 16-byte aligned).  An
 * int32 is VM_VALUE_INT32_TAG with the number in the low 32 bits.  A double
 * is its bits plus 2^49, which puts every double (NaN made canonical) above
 * the pointers and below the int32s.  undefined, null, true, false and the
 * empty value (an array's hole, a slot never written) are small constants
 * no cell can have.  Wasm keeps its values unboxed in registers, so
 * this form is only JavaScript's.
 */
typedef uint64_t vm_value;

/* Makes an int32 value. */
static __inline vm_value
vm_value_int32(
	int32_t number)
{
	/* The tag, and the number's 32 bits. */
	return VM_VALUE_INT32_TAG | (uint64_t)(uint32_t)number;
}

/* Makes a double value (the NaNs become the canonical one). */
static __inline vm_value
vm_value_double(
	double number)
{
	uint64_t bits;

	/* The double's bits; a NaN of any payload becomes the canonical one. */
	memcpy(&bits, &number, sizeof(bits));
	if (number != number)
		bits = VM_VALUE_NAN_BITS;

	/* Shifted above the pointers. */
	return bits + VM_VALUE_DOUBLE_OFFSET;
}

/* Makes a number value: an int32 when the number is one (not -0), a double otherwise. */
static __inline vm_value
vm_value_number(
	double number)
{
	int32_t whole;
	vm_value result;

	/* A number out of int32's range, or with a fraction, stays a double. */
	if (!(number >= -2147483648.0 && number <= 2147483647.0)) {
		result = vm_value_double(number);
		return result;
	}

	/* Only in-range values may be converted to int32 without overflow. */
	whole = (int32_t)number;
	if ((double)whole != number) {
		result = vm_value_double(number);
		return result;
	}

	/* Zero keeps its sign as a double (-0 is not an int32). */
	if (whole == 0 && 1.0 / number < 0.0) {
		result = vm_value_double(number);
		return result;
	}

	/* A whole number in range is an int32. */
	result = vm_value_int32(whole);

	/* The boxed value retains this exact integer. */
	return result;
}

/* Makes a cell's value. */
static __inline vm_value
vm_value_cell(
	const void *cell)
{
	/* The pointer itself. */
	return (vm_value)(uintptr_t)cell;
}

/* Makes true or false. */
static __inline vm_value
vm_value_boolean(
	int truth)
{
	/* True for any nonzero truth. */
	if (truth)
		return VM_VALUE_TRUE;

	/* False otherwise. */
	return VM_VALUE_FALSE;
}

/* Tells whether a value is an int32. */
static __inline int
vm_value_is_int32(
	vm_value value)
{
	/* Every tag bit is set. */
	if ((value & VM_VALUE_INT32_TAG) == VM_VALUE_INT32_TAG)
		return 1;

	/* Some tag bit is clear. */
	return 0;
}

/* Tells whether a value is a number (an int32 or a double). */
static __inline int
vm_value_is_number(
	vm_value value)
{
	/* Some tag bit is set. */
	if ((value & VM_VALUE_INT32_TAG) != 0U)
		return 1;

	/* No tag bit: a cell or a constant. */
	return 0;
}

/* Tells whether a value is a double. */
static __inline int
vm_value_is_double(
	vm_value value)
{
	int number;
	int integer;

	/* A number that is not an int32. */
	number = vm_value_is_number(value);
	if (!number)
		return 0;

	/* An int32 is boxed separately from every double. */
	integer = vm_value_is_int32(value);
	if (integer)
		return 0;

	/* A double. */
	return 1;
}

/* Tells whether a value is a cell (not the empty value). */
static __inline int
vm_value_is_cell(
	vm_value value)
{
	/* No tag bit and not the other constants' bit. */
	if ((value & (VM_VALUE_INT32_TAG | VM_VALUE_OTHER_TAG)) != 0U)
		return 0;

	/* The empty value is zero, which is no cell. */
	if (value == VM_VALUE_EMPTY)
		return 0;

	/* A cell's pointer. */
	return 1;
}

/* The lazy value that carries a number (VM_VALUE_LAZY_TAG). */
static __inline vm_value
vm_value_lazy(
	uint32_t number)
{
	return ((vm_value)number << VM_VALUE_LAZY_SHIFT) | VM_VALUE_LAZY_TAG;
}

/* Tells whether a value is a lazy value (VM_VALUE_LAZY_TAG). */
static __inline int
vm_value_is_lazy(
	vm_value value)
{
	return (value & 0xFFU) == VM_VALUE_LAZY_TAG && (value >> VM_VALUE_LAZY_SHIFT) <= VM_VALUE_LAZY_MAX;
}

/* The number a lazy value carries. */
static __inline uint32_t
vm_value_lazy_number(
	vm_value value)
{
	return (uint32_t)(value >> VM_VALUE_LAZY_SHIFT);
}

/* Tells whether a value is true or false. */
static __inline int
vm_value_is_boolean(
	vm_value value)
{
	/* The two constants differ only in their lowest bit. */
	if ((value & ~1ULL) == VM_VALUE_FALSE)
		return 1;

	/* Anything else. */
	return 0;
}

/* Reports an int32 value's number. */
static __inline int32_t
vm_value_as_int32(
	vm_value value)
{
	/* The low 32 bits. */
	return (int32_t)(uint32_t)value;
}

/* Reports a double value's number. */
static __inline double
vm_value_as_double(
	vm_value value)
{
	uint64_t bits;
	double number;

	/* The bits before the shift. */
	bits = value - VM_VALUE_DOUBLE_OFFSET;
	memcpy(&number, &bits, sizeof(number));

	/* Reports the double. */
	return number;
}

/* Reports a number value (an int32 or a double) as a double. */
static __inline double
vm_value_as_number(
	vm_value value)
{
	double number;
	int integer;

	/* An int32's number. */
	integer = vm_value_is_int32(value);
	if (integer) {
		number = (double)vm_value_as_int32(value);
		return number;
	}

	/* A double's. */
	number = vm_value_as_double(value);

	/* The decoded number belongs to the caller. */
	return number;
}

/* Reports a cell value's cell. */
static __inline struct vm_cell *
vm_value_as_cell(
	vm_value value)
{
	/* The pointer. */
	return (struct vm_cell *)(uintptr_t)value;
}

#endif
