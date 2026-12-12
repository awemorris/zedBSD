/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the i386 relocation arithmetic against values worked out by hand from the formulas of the
 * psABI.
 *
 * The formulas are those of [I386ABI] 3.3.1 Table 3.6: S + A, S + A - P, G + A - GOT, S + A - GOT,
 * GOT + A - P and the 16-bit and 8-bit forms, with the 32-bit fields taken modulo 2^32 because the address space is
 * 32 bits.  Each row of a table of cases says how its value follows from the inputs, in hexadecimal.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "i386/i386.h"

/*
 * One relocation and its expected answer.
 *
 * The inputs are the fields of struct i386_reloc_input; ok is 0 when the
 * computation succeeds (then value and size are expected) and -1 when it is
 * refused (then both are expected to be 0 and a message is expected).
 */
struct reloc_case {
	const char *name;
	uint32_t type;
	uint64_t S, P, GOT, G;
	int64_t A;
	int is_static;
	int ok;
	uint64_t value;
	unsigned size;
};

/*
 * The cases whose answer is a value, in the order of the table of the psABI.
 *
 * Each comment names the arithmetic: the sums are in hexadecimal.
 */
static const struct reloc_case value_cases[] = {
	/* NONE writes nothing. */
	{ "none", ZC_R_386_NONE, 0x1000, 0x2000, 0x3000, 0x4000, 7, 1, 0, 0, 0 },

	/* 32: S + A. */
	{ "32 positive addend", ZC_R_386_32, 0x08048000, 0, 0, 0, 0x10, 1, 0, 0x08048010, 4 },
	/* 32 with a negative addend: 0x1000 - 4. */
	{ "32 negative addend", ZC_R_386_32, 0x1000, 0, 0, 0, -4, 1, 0, 0xFFC, 4 },
	/* 32 past the top of the address space: 0xFFFFFFF0 + 0x20 = 0x100000010, which is 0x10 modulo 2^32. */
	{ "32 wraps above", ZC_R_386_32, 0xFFFFFFF0U, 0, 0, 0, 0x20, 1, 0, 0x10, 4 },
	/* 32 below zero: 0 - 1 = -1, which is 0xFFFFFFFF modulo 2^32. */
	{ "32 wraps below", ZC_R_386_32, 0, 0, 0, 0, -1, 1, 0, 0xFFFFFFFFU, 4 },
	/* 32 with the addend that cancels the symbol: 0x10 - 0x10. */
	{ "32 cancels", ZC_R_386_32, 0x10, 0, 0, 0, -0x10, 1, 0, 0, 4 },
	/* 32 with the smallest 32-bit addend: 0x80000000 - 0x80000000. */
	{ "32 smallest addend", ZC_R_386_32, 0x80000000U, 0, 0, 0, -((int64_t)1 << 31), 1, 0, 0, 4 },

	/* PC32: S + A - P; 0x08049000 - 0x08048100 = 0xF00, and the addend -4 gives 0xEFC. */
	{ "pc32 forward", ZC_R_386_PC32, 0x08049000, 0x08048100, 0, 0, -4, 1, 0, 0xEFC, 4 },
	/* PC32 with the place above the symbol: 0x1000 - 0x2000 - 4 = -0x1004, which is 0xFFFFEFFC. */
	{ "pc32 backward", ZC_R_386_PC32, 0x1000, 0x2000, 0, 0, -4, 1, 0, 0xFFFFEFFCU, 4 },
	/* PC32 across the top of the address space: 0x10 - 0xFFFFFFF0 - 4 = -0xFFFFFFE4, which is 0x1C modulo 2^32. */
	{ "pc32 wraps", ZC_R_386_PC32, 0x10, 0xFFFFFFF0U, 0, 0, -4, 1, 0, 0x1C, 4 },
	/* PC32 to the place itself: 0x5000 - 0x5000 + 0. */
	{ "pc32 zero", ZC_R_386_PC32, 0x5000, 0x5000, 0, 0, 0, 1, 0, 0, 4 },

	/* GOT32: G + A - GOT; 0x0804A00C - 0x0804A000 = 0xC. */
	{ "got32 slot", ZC_R_386_GOT32, 0, 0x100, 0x0804A000, 0x0804A00C, 0, 1, 0, 0xC, 4 },
	/* GOT32 with an addend: 0xC + 4. */
	{ "got32 addend", ZC_R_386_GOT32, 0, 0x100, 0x0804A000, 0x0804A00C, 4, 1, 0, 0x10, 4 },
	/* GOT32 with a negative addend: 0xC - 4. */
	{ "got32 negative addend", ZC_R_386_GOT32, 0, 0x100, 0x0804A000, 0x0804A00C, -4, 1, 0, 8, 4 },
	/* GOT32 with the slot below the table: 0x1000 - 0x2000 = -0x1000, which is 0xFFFFF000. */
	{ "got32 below", ZC_R_386_GOT32, 0, 0, 0x2000, 0x1000, 0, 1, 0, 0xFFFFF000U, 4 },

	/* PLT32 of a static link: S + A - P; 0x08049100 - 0x08048200 = 0xF00, with -4 is 0xEFC. */
	{ "plt32 static", ZC_R_386_PLT32, 0x08049100, 0x08048200, 0, 0, -4, 1, 0, 0xEFC, 4 },

	/* GOTOFF: S + A - GOT; 0x0804B010 - 0x0804A000 = 0x1010, and the addend 8 gives 0x1018. */
	{ "gotoff above", ZC_R_386_GOTOFF, 0x0804B010, 0, 0x0804A000, 0, 8, 1, 0, 0x1018, 4 },
	/* GOTOFF with the symbol below the table: 0x08049000 - 0x0804A000 = -0x1000, which is 0xFFFFF000. */
	{ "gotoff below", ZC_R_386_GOTOFF, 0x08049000, 0, 0x0804A000, 0, 0, 1, 0, 0xFFFFF000U, 4 },

	/* GOTPC: GOT + A - P; 0x0804A000 - 0x08048100 = 0x1F00, and the addend 2 gives 0x1F02. */
	{ "gotpc above", ZC_R_386_GOTPC, 0, 0x08048100, 0x0804A000, 0, 2, 1, 0, 0x1F02, 4 },
	/* GOTPC with the place above the table: 0x1000 - 0x3000 + 6 = -0x1FFA, which is 0xFFFFE006. */
	{ "gotpc below", ZC_R_386_GOTPC, 0, 0x3000, 0x1000, 0, 6, 1, 0, 0xFFFFE006U, 4 },

	/* 16: S + A = 0x1000 + 0x234. */
	{ "16 value", ZC_R_386_16, 0x1000, 0, 0, 0, 0x234, 1, 0, 0x1234, 2 },
	/* 16 at the top of the unsigned range: 65535 is 0xFFFF. */
	{ "16 top", ZC_R_386_16, 0, 0, 0, 0, 65535, 1, 0, 0xFFFF, 2 },
	/* 16 at the bottom of the signed range: -32768 is 0x8000. */
	{ "16 bottom", ZC_R_386_16, 0, 0, 0, 0, -32768, 1, 0, 0x8000, 2 },

	/* PC16: S + A - P = 0x2000 - 0x1000 - 2 = 0xFFE. */
	{ "pc16 value", ZC_R_386_PC16, 0x2000, 0x1000, 0, 0, -2, 1, 0, 0xFFE, 2 },
	/* PC16 at the top of the signed range: 32767 is 0x7FFF. */
	{ "pc16 top", ZC_R_386_PC16, 0x100000 + 32767, 0x100000, 0, 0, 0, 1, 0, 0x7FFF, 2 },
	/* PC16 at the bottom of the signed range: -32768 is 0x8000. */
	{ "pc16 bottom", ZC_R_386_PC16, 0x100000 - 32768, 0x100000, 0, 0, 0, 1, 0, 0x8000, 2 },

	/* 8: S + A = 0x10 + 0x20. */
	{ "8 value", ZC_R_386_8, 0x10, 0, 0, 0, 0x20, 1, 0, 0x30, 1 },
	/* 8 at the top of the unsigned range: 255 is 0xFF. */
	{ "8 top", ZC_R_386_8, 0, 0, 0, 0, 255, 1, 0, 0xFF, 1 },
	/* 8 at the bottom of the signed range: -128 is 0x80. */
	{ "8 bottom", ZC_R_386_8, 0, 0, 0, 0, -128, 1, 0, 0x80, 1 },

	/* PC8: S + A - P = 0x1010 - 0x1000 - 1 = 0xF. */
	{ "pc8 value", ZC_R_386_PC8, 0x1010, 0x1000, 0, 0, -1, 1, 0, 0xF, 1 },
	/* PC8 at the top of the signed range: 127 is 0x7F. */
	{ "pc8 top", ZC_R_386_PC8, 0x1000 + 127, 0x1000, 0, 0, 0, 1, 0, 0x7F, 1 },
	/* PC8 at the bottom of the signed range: -128 is 0x80. */
	{ "pc8 bottom", ZC_R_386_PC8, 0x1000 - 128, 0x1000, 0, 0, 0, 1, 0, 0x80, 1 }
};

/*
 * The cases that are refused, the narrow fields one past each edge of their range.
 */
static const struct reloc_case range_cases[] = {
	/* 16 one above the unsigned range: 65536. */
	{ "16 above", ZC_R_386_16, 0, 0, 0, 0, 65536, 1, -1, 0, 0 },
	/* 16 one below the signed range: -32769. */
	{ "16 below", ZC_R_386_16, 0, 0, 0, 0, -32769, 1, -1, 0, 0 },
	/* 16 of an address that is a 32-bit number: 0xFFFFFFFF + 1 is 2^32. */
	{ "16 big", ZC_R_386_16, 0xFFFFFFFFU, 0, 0, 0, 1, 1, -1, 0, 0 },
	/* PC16 one above the signed range: 32768. */
	{ "pc16 above", ZC_R_386_PC16, 0x100000 + 32768, 0x100000, 0, 0, 0, 1, -1, 0, 0 },
	/* PC16 one below the signed range: -32769. */
	{ "pc16 below", ZC_R_386_PC16, 0x100000 - 32769, 0x100000, 0, 0, 0, 1, -1, 0, 0 },
	/* 8 one above the unsigned range: 256. */
	{ "8 above", ZC_R_386_8, 0, 0, 0, 0, 256, 1, -1, 0, 0 },
	/* 8 one below the signed range: -129. */
	{ "8 below", ZC_R_386_8, 0, 0, 0, 0, -129, 1, -1, 0, 0 },
	/* PC8 one above the signed range: 128. */
	{ "pc8 above", ZC_R_386_PC8, 0x1000 + 128, 0x1000, 0, 0, 0, 1, -1, 0, 0 },
	/* PC8 one below the signed range: -129. */
	{ "pc8 below", ZC_R_386_PC8, 0x1000 - 129, 0x1000, 0, 0, 0, 1, -1, 0, 0 }
};

/*
 * The thread-local relocation types that the linker rewrites with the instructions around them: the rows of Table 3.6
 * that have no formula and are not written by a dynamic linker.
 */
static const uint32_t tls_types[] = {
	ZC_R_386_TLS_IE, ZC_R_386_TLS_GOTIE, ZC_R_386_TLS_LE, ZC_R_386_TLS_GD, ZC_R_386_TLS_LDM,
	ZC_R_386_TLS_GD_32, ZC_R_386_TLS_GD_PUSH, ZC_R_386_TLS_GD_CALL, ZC_R_386_TLS_GD_POP,
	ZC_R_386_TLS_LDM_32, ZC_R_386_TLS_LDM_PUSH, ZC_R_386_TLS_LDM_CALL, ZC_R_386_TLS_LDM_POP,
	ZC_R_386_TLS_LDO_32, ZC_R_386_TLS_IE_32, ZC_R_386_TLS_LE_32,
	ZC_R_386_TLS_GOTDESC, ZC_R_386_TLS_DESC_CALL, ZC_R_386_TLS_DESC
};

/*
 * The relocation types that a dynamic linker writes into a loaded image and a static link never sees.
 */
static const uint32_t dynamic_types[] = {
	ZC_R_386_COPY, ZC_R_386_GLOB_DAT, ZC_R_386_JUMP_SLOT, ZC_R_386_RELATIVE, ZC_R_386_TLS_TPOFF,
	ZC_R_386_TLS_DTPMOD32, ZC_R_386_TLS_DTPOFF32, ZC_R_386_TLS_TPOFF32, ZC_R_386_IRELATIVE
};

/*
 * The numbers that are no type of the table: the three the table leaves out (11 to 13), SIZE32, which needs a symbol
 * size this arithmetic is not given, and the numbers after the last row.
 */
static const uint32_t unknown_types[] = {
	11, 12, 13, ZC_R_386_SIZE32, 43, 44, 255, 0xFFFFFFFFU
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
	struct i386_reloc_input input;

	/* Builds the input of the case. */
	input.type = one->type;
	input.S = one->S;
	input.P = one->P;
	input.GOT = one->GOT;
	input.G = one->G;
	input.A = one->A;
	input.is_static = one->is_static;

	/* Computes it, starting from values that are not the answer, so that an untouched output is seen. */
	*value = 0xDEADBEEFU;
	*size = 99;
	*message = (const char *)&input;
	return i386_reloc_compute(&input, value, size, message);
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
	struct i386_reloc_input input;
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
	input.GOT = 0x3000;
	input.G = 0x3010;
	input.A = 4;
	input.is_static = 1;

	/* Computes it from an output that is not the answer. */
	before = check_failures;
	value = 0xDEADBEEFU;
	size = 99;
	message = NULL;
	result = i386_reloc_compute(&input, &value, &size, &message);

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
 * Checks that a PLT relocation of a link that is not static is refused.
 */
static void
test_reloc_plt(void)
{
	struct i386_reloc_input input;
	uint64_t value;
	unsigned size;
	const char *message;
	int result;

	/* Builds a PLT relocation of a link that is not static. */
	memset(&input, 0, sizeof(input));
	input.type = ZC_R_386_PLT32;
	input.S = 0x08049100;
	input.P = 0x08048200;
	input.A = -4;
	input.is_static = 0;

	/* Refuses it with a message that names the PLT. */
	value = 0xDEADBEEFU;
	size = 99;
	message = NULL;
	result = i386_reloc_compute(&input, &value, &size, &message);
	CHECK_I64(result, -1);
	CHECK_U64(value, 0);
	CHECK_U64(size, 0);
	CHECK(message != NULL);
	if (message != NULL)
		CHECK(strstr(message, "PLT") != NULL);

	/* Answers the same input once it is static: 0x08049100 - 0x08048200 - 4 = 0xEFC. */
	input.is_static = 1;
	result = i386_reloc_compute(&input, &value, &size, &message);
	CHECK_I64(result, 0);
	CHECK_U64(value, 0xEFC);
	CHECK_U64(size, 4);
}

/*
 * Checks the thread-local, dynamic-only and unknown types.
 */
static void
test_reloc_refused_types(void)
{
	size_t index;

	/* Refuses the thread-local types that need an instruction rewrite. */
	for (index = 0; index < ZC_COUNTOF(tls_types); index++)
		check_refused_type(tls_types[index], "thread-local");

	/* Refuses the types only a dynamic linker writes. */
	for (index = 0; index < ZC_COUNTOF(dynamic_types); index++)
		check_refused_type(dynamic_types[index], "dynamic linker");

	/* Refuses the numbers that are no type of the table. */
	for (index = 0; index < ZC_COUNTOF(unknown_types); index++)
		check_refused_type(unknown_types[index], "not handled");
}

/*
 * Checks that the message is optional.
 */
static void
test_reloc_no_message(void)
{
	struct i386_reloc_input input;
	uint64_t value;
	unsigned size;

	/* Builds an unknown type. */
	memset(&input, 0, sizeof(input));
	input.type = 200;

	/* Refuses it without a place for the message. */
	CHECK_I64(i386_reloc_compute(&input, &value, &size, NULL), -1);

	/* Answers a 16-bit value out of range without a place for the message. */
	input.type = ZC_R_386_16;
	input.A = 65536;
	CHECK_I64(i386_reloc_compute(&input, &value, &size, NULL), -1);

	/* Answers an ordinary value without a place for the message. */
	input.A = 7;
	CHECK_I64(i386_reloc_compute(&input, &value, &size, NULL), 0);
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
	test_reloc_values();
	test_reloc_ranges();
	test_reloc_plt();
	test_reloc_refused_types();
	test_reloc_no_message();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_reloc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
