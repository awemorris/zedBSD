/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the m68k relocation arithmetic against values worked out by hand from the formulas.
 *
 * The formulas are S + A for R_68K_32, R_68K_16 and R_68K_8 and S + A - P for R_68K_PC32, R_68K_PC16 and
 * R_68K_PC8, with the 32-bit fields taken modulo 2^32 because the address space is 32 bits.  An absolute narrow
 * field accepts a number that is signed or unsigned in its width; a PC-relative narrow field is signed.  Each row
 * of a table of cases says how its value follows from the inputs, in hexadecimal.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "m68k/m68k.h"

/*
 * Builds a 64-bit constant from its high and low 32 bits (ANSI C has no 64-bit constant).
 */
#define Q(high, low)	((((uint64_t)(high)) << 32) | (uint64_t)(low))

/*
 * One relocation and its expected answer.
 *
 * The inputs are the fields of struct m68k_reloc_input; ok is 0 when the
 * computation succeeds (then value and size are expected) and -1 when it is
 * refused (then both are expected to be 0 and a message is expected).
 */
struct reloc_case {
	const char *name;
	uint32_t type;
	uint64_t S, P;
	int64_t A;
	int ok;
	uint64_t value;
	unsigned size;
};

/*
 * The cases whose answer is a value, in the order of the type numbers.
 *
 * Each comment names the arithmetic: the sums are in hexadecimal.
 */
static const struct reloc_case value_cases[] = {
	/* NONE writes nothing, whatever the inputs. */
	{ "none", ZC_R_68K_NONE, 0x1000, 0x2000, 7, 0, 0, 0 },

	/* 32: S + A = 0x40400000 + 0x10. */
	{ "32 positive addend", ZC_R_68K_32, 0x40400000, 0, 0x10, 0, 0x40400010, 4 },
	/* 32 with a negative addend: 0x1000 - 4 = 0xFFC. */
	{ "32 negative addend", ZC_R_68K_32, 0x1000, 0, -4, 0, 0xFFC, 4 },
	/* 32 past the top of the address space: 0xFFFFFFF0 + 0x20 = 0x100000010, which is 0x10 modulo 2^32. */
	{ "32 wraps above", ZC_R_68K_32, 0xFFFFFFF0U, 0, 0x20, 0, 0x10, 4 },
	/* 32 below zero: 0 - 1 = -1, which is 0xFFFFFFFF modulo 2^32. */
	{ "32 wraps below", ZC_R_68K_32, 0, 0, -1, 0, 0xFFFFFFFFU, 4 },
	/* 32 with the addend that cancels the symbol: 0x10 - 0x10. */
	{ "32 cancels", ZC_R_68K_32, 0x10, 0, -0x10, 0, 0, 4 },
	/* 32 reaching the top bit: 0x7FFFFFFF + 1 = 0x80000000. */
	{ "32 top bit", ZC_R_68K_32, 0x7FFFFFFF, 0, 1, 0, 0x80000000U, 4 },
	/* 32 of a symbol above 32 bits keeps the low 32 bits: 0x123456789ABCDEF0 + 0x10 is 0x123456789ABCDF00. */
	{ "32 wide symbol", ZC_R_68K_32, Q(0x12345678, 0x9ABCDEF0), 0, 0x10, 0, 0x9ABCDF00U, 4 },
	/* 32 ignores the place: S + A = 0x2000 + 1 whatever P is. */
	{ "32 ignores place", ZC_R_68K_32, 0x2000, 0xAAAA, 1, 0, 0x2001, 4 },

	/* 16: S + A = 0x1000 + 0x234. */
	{ "16 sum", ZC_R_68K_16, 0x1000, 0, 0x234, 0, 0x1234, 2 },
	/* 16 at the top of the unsigned range: 65535 is 0xFFFF. */
	{ "16 unsigned top", ZC_R_68K_16, 0xFFFF, 0, 0, 0, 0xFFFF, 2 },
	/* 16 just above the signed range, still unsigned: 0x7FFF + 1 = 32768 is 0x8000. */
	{ "16 above signed top", ZC_R_68K_16, 0x7FFF, 0, 1, 0, 0x8000, 2 },
	/* 16 at the bottom of the signed range: -32768 is 0x8000. */
	{ "16 signed bottom", ZC_R_68K_16, 0, 0, -32768, 0, 0x8000, 2 },
	/* 16 of minus one: 0xFFFF. */
	{ "16 minus one", ZC_R_68K_16, 0, 0, -1, 0, 0xFFFF, 2 },
	/* 16 of a symbol above the field whose addend brings the sum back: 0x10000 - 1 = 0xFFFF. */
	{ "16 big symbol small sum", ZC_R_68K_16, 0x10000, 0, -1, 0, 0xFFFF, 2 },
	/* 16 of zero. */
	{ "16 zero", ZC_R_68K_16, 0, 0, 0, 0, 0, 2 },

	/* 8: S + A = 0x10 + 0x20. */
	{ "8 sum", ZC_R_68K_8, 0x10, 0, 0x20, 0, 0x30, 1 },
	/* 8 at the top of the unsigned range: 255 is 0xFF. */
	{ "8 unsigned top", ZC_R_68K_8, 0xFF, 0, 0, 0, 0xFF, 1 },
	/* 8 just above the signed range, still unsigned: 127 + 1 = 128 is 0x80. */
	{ "8 above signed top", ZC_R_68K_8, 0x7F, 0, 1, 0, 0x80, 1 },
	/* 8 at the bottom of the signed range: -128 is 0x80. */
	{ "8 signed bottom", ZC_R_68K_8, 0, 0, -128, 0, 0x80, 1 },
	/* 8 of minus one: 0xFF. */
	{ "8 minus one", ZC_R_68K_8, 0, 0, -1, 0, 0xFF, 1 },
	/* 8 of zero. */
	{ "8 zero", ZC_R_68K_8, 0, 0, 0, 0, 0, 1 },

	/* PC32: S + A - P; 0x40401000 - 0x40400100 = 0xF00, and the addend -2 gives 0xEFE. */
	{ "pc32 forward", ZC_R_68K_PC32, 0x40401000, 0x40400100, -2, 0, 0xEFE, 4 },
	/* PC32 with the place above the symbol: 0x1000 - 0x2000 - 4 = -0x1004, which is 0xFFFFEFFC. */
	{ "pc32 backward", ZC_R_68K_PC32, 0x1000, 0x2000, -4, 0, 0xFFFFEFFCU, 4 },
	/* PC32 across the top of the address space: 0x10 - 0xFFFFFFF0 - 4 = -0xFFFFFFE4, which is 0x1C modulo 2^32. */
	{ "pc32 wraps", ZC_R_68K_PC32, 0x10, 0xFFFFFFF0U, -4, 0, 0x1C, 4 },
	/* PC32 to the place itself: 0x5000 - 0x5000 + 0. */
	{ "pc32 itself", ZC_R_68K_PC32, 0x5000, 0x5000, 0, 0, 0, 4 },
	/* PC32 with a positive addend: 0x2000 - 0x1000 + 2 = 0x1002. */
	{ "pc32 positive addend", ZC_R_68K_PC32, 0x2000, 0x1000, 2, 0, 0x1002, 4 },
	/* PC32 with a place above 32 bits keeps the low 32 bits: 0x10 - 0x100000000 = -0xFFFFFFF0, which is 0x10. */
	{ "pc32 wide place", ZC_R_68K_PC32, 0x10, Q(1, 0), 0, 0, 0x10, 4 },

	/* PC16: S + A - P = 0x2000 - 0x1000 - 2 = 0xFFE. */
	{ "pc16 forward", ZC_R_68K_PC16, 0x2000, 0x1000, -2, 0, 0xFFE, 2 },
	/* PC16 of addresses in the static image: 0x40400110 - 0x40400100 - 2 = 0xE. */
	{ "pc16 image", ZC_R_68K_PC16, 0x40400110, 0x40400100, -2, 0, 0xE, 2 },
	/* PC16 at the top of the signed range: 0x8000 - 0 - 1 = 32767 is 0x7FFF. */
	{ "pc16 signed top", ZC_R_68K_PC16, 0x8000, 0, -1, 0, 0x7FFF, 2 },
	/* PC16 at the bottom of the signed range: 0 - 0x8000 = -32768 is 0x8000. */
	{ "pc16 signed bottom", ZC_R_68K_PC16, 0, 0x8000, 0, 0, 0x8000, 2 },
	/* PC16 of minus one: 0x1000 - 0x1001 = -1 is 0xFFFF. */
	{ "pc16 minus one", ZC_R_68K_PC16, 0x1000, 0x1001, 0, 0, 0xFFFF, 2 },
	/* PC16 of zero. */
	{ "pc16 zero", ZC_R_68K_PC16, 0x1000, 0x1000, 0, 0, 0, 2 },

	/* PC8: S + A - P = 0x1010 - 0x1000 - 1 = 0xF. */
	{ "pc8 forward", ZC_R_68K_PC8, 0x1010, 0x1000, -1, 0, 0xF, 1 },
	/* PC8 at the top of the signed range: 0x80 - 0 - 1 = 127 is 0x7F. */
	{ "pc8 signed top", ZC_R_68K_PC8, 0x80, 0, -1, 0, 0x7F, 1 },
	/* PC8 at the bottom of the signed range: 0 - 0x80 = -128 is 0x80. */
	{ "pc8 signed bottom", ZC_R_68K_PC8, 0, 0x80, 0, 0, 0x80, 1 },
	/* PC8 of minus one: 0x1000 - 0x1001 = -1 is 0xFF. */
	{ "pc8 minus one", ZC_R_68K_PC8, 0x1000, 0x1001, 0, 0, 0xFF, 1 },
	/* PC8 of zero. */
	{ "pc8 zero", ZC_R_68K_PC8, 0x1000, 0x1000, 0, 0, 0, 1 }
};

/*
 * The cases that are refused for a value one past each edge of the range of a narrow field.
 */
static const struct reloc_case range_cases[] = {
	/* 16 one above the unsigned range: 0xFFFF + 1 = 65536. */
	{ "16 above", ZC_R_68K_16, 0xFFFF, 0, 1, -1, 0, 0 },
	/* 16 one below the signed range: -32769. */
	{ "16 below", ZC_R_68K_16, 0, 0, -32769, -1, 0, 0 },
	/* 16 of an address that is a 32-bit number: 0xFFFFFFFF + 1 is 2^32, which is not 0. */
	{ "16 wraps 32", ZC_R_68K_16, 0xFFFFFFFFU, 0, 1, -1, 0, 0 },
	/* 16 of an address above 32 bits whose low 16 bits would fit: 0x100000000 + 5. */
	{ "16 wide symbol", ZC_R_68K_16, Q(1, 0), 0, 5, -1, 0, 0 },
	/* 16 of a 32-bit address in the static image: 0x40400000 does not fit 16 bits. */
	{ "16 image address", ZC_R_68K_16, 0x40400000, 0, 0, -1, 0, 0 },
	/* PC16 one above the signed range: 0x8000 - 0 = 32768. */
	{ "pc16 above", ZC_R_68K_PC16, 0x8000, 0, 0, -1, 0, 0 },
	/* PC16 one below the signed range: 0 - 0x8001 = -32769. */
	{ "pc16 below", ZC_R_68K_PC16, 0, 0x8001, 0, -1, 0, 0 },
	/* PC16 in the unsigned range of 16 bits is still out of range: 0xFFFF - 0 = 65535. */
	{ "pc16 unsigned", ZC_R_68K_PC16, 0xFFFF, 0, 0, -1, 0, 0 },
	/* 8 one above the unsigned range: 0xFF + 1 = 256. */
	{ "8 above", ZC_R_68K_8, 0xFF, 0, 1, -1, 0, 0 },
	/* 8 one below the signed range: -129. */
	{ "8 below", ZC_R_68K_8, 0, 0, -129, -1, 0, 0 },
	/* 8 of an address above 32 bits whose low 8 bits would fit: 0x100000000 + 5. */
	{ "8 wide symbol", ZC_R_68K_8, Q(1, 0), 0, 5, -1, 0, 0 },
	/* PC8 one above the signed range: 0x80 - 0 = 128. */
	{ "pc8 above", ZC_R_68K_PC8, 0x80, 0, 0, -1, 0, 0 },
	/* PC8 one below the signed range: 0 - 0x81 = -129. */
	{ "pc8 below", ZC_R_68K_PC8, 0, 0x81, 0, -1, 0, 0 },
	/* PC8 in the unsigned range of 8 bits is still out of range: 0xFF - 0 = 255. */
	{ "pc8 unsigned", ZC_R_68K_PC8, 0xFF, 0, 0, -1, 0, 0 }
};

/*
 * The numbers that are no type: the first numbers after the last one the table knows, and the largest values.
 */
static const uint32_t unknown_types[] = {
	43, 44, 100, 255, 256, 0xFFFFFFFFU
};

/* Runs one case and returns the value, the size and the return code. */
static int run_case(const struct reloc_case *one, uint64_t *value, unsigned *size, const char **message);

/* Checks every case of a table. */
static void check_table(const struct reloc_case *table, size_t count);

/* Checks that one type is refused with a message that contains text. */
static void check_refused_type(uint32_t type, const char *text);

/*
 * Runs one case.
 */
static int
run_case(
	const struct reloc_case *one,
	uint64_t *value,
	unsigned *size,
	const char **message)
{
	struct m68k_reloc_input input;

	/* Builds the input of the case. */
	input.type = one->type;
	input.S = one->S;
	input.P = one->P;
	input.A = one->A;

	/* Computes it, starting from values that are not the answer, so that an untouched output is seen. */
	*value = 0xDEADBEEFU;
	*size = 99;
	*message = (const char *)&input;
	return m68k_reloc_compute(&input, value, size, message);
}

/*
 * Checks every case of a table.
 */
static void
check_table(
	const struct reloc_case *table,
	size_t count)
{
	size_t index;
	uint64_t value;
	unsigned size;
	const char *message;
	int result;
	unsigned long before;

	/* Runs each case and compares the return code, the value and the field size. */
	for (index = 0; index < count; index++) {
		before = check_failures;
		result = run_case(&table[index], &value, &size, &message);
		CHECK_I64(result, table[index].ok);
		CHECK_U64(value, table[index].value);
		CHECK_U64(size, table[index].size);

		/* Expects no message for an answer and a message for a refusal. */
		if (table[index].ok == 0)
			CHECK(message == NULL);
		else
			CHECK(message != NULL && message[0] != '\0');

		/* Names the case that failed. */
		if (check_failures != before)
			printf("  in case \"%s\"\n", table[index].name);
	}
}

/*
 * Checks that one type is refused with a message that contains text.
 */
static void
check_refused_type(
	uint32_t type,
	const char *text)
{
	struct m68k_reloc_input input;
	uint64_t value;
	unsigned size;
	const char *message;
	int result;
	unsigned long before;

	/* Builds an input of the type whose other fields would give a nonzero answer. */
	memset(&input, 0, sizeof(input));
	input.type = type;
	input.S = 0x1000;
	input.P = 0x2000;
	input.A = 4;

	/* Computes it from an output that is not the answer. */
	before = check_failures;
	value = 0xDEADBEEFU;
	size = 99;
	message = NULL;
	result = m68k_reloc_compute(&input, &value, &size, &message);

	/* Expects the refusal, an empty answer and a message that says why. */
	CHECK_I64(result, -1);
	CHECK_U64(value, 0);
	CHECK_U64(size, 0);
	CHECK(message != NULL);
	if (message != NULL)
		CHECK(strstr(message, text) != NULL);

	/* Names the type that failed. */
	if (check_failures != before)
		printf("  in type %lu\n", (unsigned long)type);
}

/*
 * Checks the numbers of the types the arithmetic computes.
 */
static void
test_reloc_numbers(void)
{
	/* The six computed types and NONE are the first seven numbers. */
	CHECK_U64(ZC_R_68K_NONE, 0);
	CHECK_U64(ZC_R_68K_32, 1);
	CHECK_U64(ZC_R_68K_16, 2);
	CHECK_U64(ZC_R_68K_8, 3);
	CHECK_U64(ZC_R_68K_PC32, 4);
	CHECK_U64(ZC_R_68K_PC16, 5);
	CHECK_U64(ZC_R_68K_PC8, 6);

	/* The refused types are the numbers 7 to 42. */
	CHECK_U64(ZC_R_68K_GOT32, 7);
	CHECK_U64(ZC_R_68K_TLS_TPREL32, 42);
}

/*
 * Checks the values of every type that has a formula.
 */
static void
test_reloc_values(void)
{
	/* Checks each row of the table of values. */
	check_table(value_cases, ZC_COUNTOF(value_cases));
}

/*
 * Checks the edges of the 16-bit and 8-bit fields.
 */
static void
test_reloc_ranges(void)
{
	/* Checks each value one past an edge of the range of its field. */
	check_table(range_cases, ZC_COUNTOF(range_cases));
}

/*
 * Checks the message of a value that does not fit a field.
 */
static void
test_reloc_range_message(void)
{
	struct m68k_reloc_input input;
	uint64_t value;
	unsigned size;
	const char *message;

	/* Builds a 16-bit relocation of 65536. */
	memset(&input, 0, sizeof(input));
	input.type = ZC_R_68K_16;
	input.S = 0x10000;

	/* Refuses it with a message about the field, not about the type. */
	CHECK_I64(m68k_reloc_compute(&input, &value, &size, &message), -1);
	CHECK(message != NULL);
	if (message != NULL) {
		CHECK(strstr(message, "fit") != NULL);
		CHECK(strstr(message, "not handled") == NULL);
	}
}

/*
 * Checks that every type of the global offset table, PLT, dynamic-only and thread-local rows is refused.
 */
static void
test_reloc_refused_types(void)
{
	uint32_t type;
	size_t index;

	/* Refuses the numbers 7 to 42, which need a dynamic linker or a libc this target does not have. */
	for (type = ZC_R_68K_GOT32; type <= ZC_R_68K_TLS_TPREL32; type++)
		check_refused_type(type, "not handled");

	/* Refuses the numbers that are no type. */
	for (index = 0; index < ZC_COUNTOF(unknown_types); index++)
		check_refused_type(unknown_types[index], "not handled");
}

/*
 * Checks that the message is optional.
 */
static void
test_reloc_no_message(void)
{
	struct m68k_reloc_input input;
	uint64_t value;
	unsigned size;

	/* Builds an unknown type. */
	memset(&input, 0, sizeof(input));
	input.type = 200;

	/* Refuses it without a place for the message. */
	CHECK_I64(m68k_reloc_compute(&input, &value, &size, NULL), -1);

	/* Refuses a thread-local type without a place for the message. */
	input.type = ZC_R_68K_TLS_LE32;
	CHECK_I64(m68k_reloc_compute(&input, &value, &size, NULL), -1);

	/* Refuses a 16-bit value out of range without a place for the message. */
	input.type = ZC_R_68K_16;
	input.A = 65536;
	CHECK_I64(m68k_reloc_compute(&input, &value, &size, NULL), -1);

	/* Answers an ordinary value without a place for the message. */
	input.A = 7;
	CHECK_I64(m68k_reloc_compute(&input, &value, &size, NULL), 0);
	CHECK_U64(value, 7);
	CHECK_U64(size, 2);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_reloc_numbers();
	test_reloc_values();
	test_reloc_ranges();
	test_reloc_range_message();
	test_reloc_refused_types();
	test_reloc_no_message();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_reloc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
