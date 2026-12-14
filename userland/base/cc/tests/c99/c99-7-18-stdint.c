/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: <stdint.h> and <inttypes.h>.
 *
 * Clauses: 7.18, 7.8.
 *
 * Values referenced: 7.18.2.1 gives the limits of the types of exact width
 * N: the minimum is -2^(N-1), the maximum 2^(N-1) - 1 and the maximum of the
 * unsigned type 2^N - 1.  7.18.2.2 to 7.18.2.5 give the least values that
 * the other limits have, and 7.18.3 those of the limits of the other
 * types.  7.8.1 gives each format macro as a string literal that holds an
 * optional length modifier followed by the conversion specifier of its
 * name, so only the last character of a macro is fixed by the standard.
 * This implementation has 8-bit bytes, and pointers, ptrdiff_t and size_t that
 * are 64 bits wide on the LP64 targets and 32 bits wide on i386, ppc32 and
 * m68k; the checks of that kind say so.
 */

#include <inttypes.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include "c99check.h"

/*
 * The width of a pointer, and the limits of ptrdiff_t and size_t, on the target.
 *
 * The default is the LP64 data model with 64-bit pointers; i386, ppc32 and m68k
 * have 32-bit pointers, and ptrdiff_t is int and size_t is unsigned int.
 */
#if defined(__i386__) || defined(__m68k__) || (defined(__powerpc__) && !defined(__powerpc64__))
#define POINTER_BYTES 4
#define POINTER_DIFF_MAX INT32_MAX
#define POINTER_DIFF_MIN INT32_MIN
#define POINTER_SIZE_MAX UINT32_MAX
#else
#define POINTER_BYTES 8
#define POINTER_DIFF_MAX INT64_MAX
#define POINTER_DIFF_MIN INT64_MIN
#define POINTER_SIZE_MAX UINT64_MAX
#endif

/*
 * One format macro with the conversion specifier that ends it.
 *
 * The table of these entries covers every macro of 7.8.1 for the printing
 * and the scanning functions.
 */
struct format_entry {
	const char *text;
	char conversion;
};

/* The macros for the printing functions, each with the last character it must have. */
static const struct format_entry print_formats[] = {
	{ PRId8, 'd' },
	{ PRId16, 'd' },
	{ PRId32, 'd' },
	{ PRId64, 'd' },
	{ PRIdLEAST8, 'd' },
	{ PRIdLEAST16, 'd' },
	{ PRIdLEAST32, 'd' },
	{ PRIdLEAST64, 'd' },
	{ PRIdFAST8, 'd' },
	{ PRIdFAST16, 'd' },
	{ PRIdFAST32, 'd' },
	{ PRIdFAST64, 'd' },
	{ PRIdMAX, 'd' },
	{ PRIdPTR, 'd' },
	{ PRIi8, 'i' },
	{ PRIi16, 'i' },
	{ PRIi32, 'i' },
	{ PRIi64, 'i' },
	{ PRIiLEAST8, 'i' },
	{ PRIiLEAST16, 'i' },
	{ PRIiLEAST32, 'i' },
	{ PRIiLEAST64, 'i' },
	{ PRIiFAST8, 'i' },
	{ PRIiFAST16, 'i' },
	{ PRIiFAST32, 'i' },
	{ PRIiFAST64, 'i' },
	{ PRIiMAX, 'i' },
	{ PRIiPTR, 'i' },
	{ PRIo8, 'o' },
	{ PRIo16, 'o' },
	{ PRIo32, 'o' },
	{ PRIo64, 'o' },
	{ PRIoLEAST8, 'o' },
	{ PRIoLEAST16, 'o' },
	{ PRIoLEAST32, 'o' },
	{ PRIoLEAST64, 'o' },
	{ PRIoFAST8, 'o' },
	{ PRIoFAST16, 'o' },
	{ PRIoFAST32, 'o' },
	{ PRIoFAST64, 'o' },
	{ PRIoMAX, 'o' },
	{ PRIoPTR, 'o' },
	{ PRIu8, 'u' },
	{ PRIu16, 'u' },
	{ PRIu32, 'u' },
	{ PRIu64, 'u' },
	{ PRIuLEAST8, 'u' },
	{ PRIuLEAST16, 'u' },
	{ PRIuLEAST32, 'u' },
	{ PRIuLEAST64, 'u' },
	{ PRIuFAST8, 'u' },
	{ PRIuFAST16, 'u' },
	{ PRIuFAST32, 'u' },
	{ PRIuFAST64, 'u' },
	{ PRIuMAX, 'u' },
	{ PRIuPTR, 'u' },
	{ PRIx8, 'x' },
	{ PRIx16, 'x' },
	{ PRIx32, 'x' },
	{ PRIx64, 'x' },
	{ PRIxLEAST8, 'x' },
	{ PRIxLEAST16, 'x' },
	{ PRIxLEAST32, 'x' },
	{ PRIxLEAST64, 'x' },
	{ PRIxFAST8, 'x' },
	{ PRIxFAST16, 'x' },
	{ PRIxFAST32, 'x' },
	{ PRIxFAST64, 'x' },
	{ PRIxMAX, 'x' },
	{ PRIxPTR, 'x' },
	{ PRIX8, 'X' },
	{ PRIX16, 'X' },
	{ PRIX32, 'X' },
	{ PRIX64, 'X' },
	{ PRIXLEAST8, 'X' },
	{ PRIXLEAST16, 'X' },
	{ PRIXLEAST32, 'X' },
	{ PRIXLEAST64, 'X' },
	{ PRIXFAST8, 'X' },
	{ PRIXFAST16, 'X' },
	{ PRIXFAST32, 'X' },
	{ PRIXFAST64, 'X' },
	{ PRIXMAX, 'X' },
	{ PRIXPTR, 'X' },
};

/* The macros for the scanning functions, each with the last character it must have. */
static const struct format_entry scan_formats[] = {
	{ SCNd8, 'd' },
	{ SCNd16, 'd' },
	{ SCNd32, 'd' },
	{ SCNd64, 'd' },
	{ SCNdLEAST8, 'd' },
	{ SCNdLEAST16, 'd' },
	{ SCNdLEAST32, 'd' },
	{ SCNdLEAST64, 'd' },
	{ SCNdFAST8, 'd' },
	{ SCNdFAST16, 'd' },
	{ SCNdFAST32, 'd' },
	{ SCNdFAST64, 'd' },
	{ SCNdMAX, 'd' },
	{ SCNdPTR, 'd' },
	{ SCNi8, 'i' },
	{ SCNi16, 'i' },
	{ SCNi32, 'i' },
	{ SCNi64, 'i' },
	{ SCNiLEAST8, 'i' },
	{ SCNiLEAST16, 'i' },
	{ SCNiLEAST32, 'i' },
	{ SCNiLEAST64, 'i' },
	{ SCNiFAST8, 'i' },
	{ SCNiFAST16, 'i' },
	{ SCNiFAST32, 'i' },
	{ SCNiFAST64, 'i' },
	{ SCNiMAX, 'i' },
	{ SCNiPTR, 'i' },
	{ SCNo8, 'o' },
	{ SCNo16, 'o' },
	{ SCNo32, 'o' },
	{ SCNo64, 'o' },
	{ SCNoLEAST8, 'o' },
	{ SCNoLEAST16, 'o' },
	{ SCNoLEAST32, 'o' },
	{ SCNoLEAST64, 'o' },
	{ SCNoFAST8, 'o' },
	{ SCNoFAST16, 'o' },
	{ SCNoFAST32, 'o' },
	{ SCNoFAST64, 'o' },
	{ SCNoMAX, 'o' },
	{ SCNoPTR, 'o' },
	{ SCNu8, 'u' },
	{ SCNu16, 'u' },
	{ SCNu32, 'u' },
	{ SCNu64, 'u' },
	{ SCNuLEAST8, 'u' },
	{ SCNuLEAST16, 'u' },
	{ SCNuLEAST32, 'u' },
	{ SCNuLEAST64, 'u' },
	{ SCNuFAST8, 'u' },
	{ SCNuFAST16, 'u' },
	{ SCNuFAST32, 'u' },
	{ SCNuFAST64, 'u' },
	{ SCNuMAX, 'u' },
	{ SCNuPTR, 'u' },
	{ SCNx8, 'x' },
	{ SCNx16, 'x' },
	{ SCNx32, 'x' },
	{ SCNx64, 'x' },
	{ SCNxLEAST8, 'x' },
	{ SCNxLEAST16, 'x' },
	{ SCNxLEAST32, 'x' },
	{ SCNxLEAST64, 'x' },
	{ SCNxFAST8, 'x' },
	{ SCNxFAST16, 'x' },
	{ SCNxFAST32, 'x' },
	{ SCNxFAST64, 'x' },
	{ SCNxMAX, 'x' },
	{ SCNxPTR, 'x' },
};

/* Checks the sizes and the signedness of the exact-width types. */
static void check_exact_types(void);

/* Checks the limits of the exact-width types, at run time and in conditional inclusion. */
static void check_exact_limits(void);

/* Checks the least-width and fastest types and their limits. */
static void check_least_and_fast(void);

/* Checks the types that hold pointers and the widest integers, and the limits of the other types. */
static void check_pointer_and_widest(void);

/* Checks the macros that make constants of the types. */
static void check_constant_macros(void);

/* Checks the macros of <inttypes.h>. */
static void check_format_macros(void);

/* Returns the number of characters in a text. */
static int text_length(const char *text);

/* Returns 1 when every character before the last one of a format is a length modifier. */
static int modifiers_valid(const char *text);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_exact_types();
	check_exact_limits();
	check_least_and_fast();
	check_pointer_and_widest();
	check_constant_macros();
	check_format_macros();

	/* Reports the checks of this program. */
	status = c99_finish("c99-7-18-stdint");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the sizes and the signedness of the exact-width types. */
static void
check_exact_types(void)
{
	int8_t small;
	uint8_t byte;
	uint16_t half;
	uint32_t word;
	uint64_t wide;

	/* Gives the objects values that show the width. */
	small = -1;
	byte = 255;
	half = 65535;
	word = 4294967295U;
	wide = 18446744073709551615ULL;

	/* 7.18.1.1: an exact-width type has exactly that many bits and no padding, so with 8-bit bytes its size is N / 8. */
	C99_CHECK(CHAR_BIT == 8);
	C99_CHECK(sizeof(int8_t) == 1);
	C99_CHECK(sizeof(uint8_t) == 1);
	C99_CHECK(sizeof(int16_t) == 2);
	C99_CHECK(sizeof(uint16_t) == 2);
	C99_CHECK(sizeof(int32_t) == 4);
	C99_CHECK(sizeof(uint32_t) == 4);
	C99_CHECK(sizeof(int64_t) == 8);
	C99_CHECK(sizeof(uint64_t) == 8);

	/* 7.18.1.1: the signed types are two's complement, so -1 is below zero and the unsigned types do not go below zero. */
	C99_CHECK(small < 0);
	C99_CHECK((int16_t)-1 < 0);
	C99_CHECK((int32_t)-1 < 0);
	C99_CHECK((int64_t)-1 < 0);
	C99_CHECK((uint8_t)-1 == 255);
	C99_CHECK((uint16_t)-1 == 65535);
	C99_CHECK((uint32_t)-1 == 4294967295U);
	C99_CHECK((uint64_t)-1 == 18446744073709551615ULL);

	/* 6.2.5p9: the unsigned types wrap around at their width. */
	C99_CHECK((uint16_t)65536 == 0);
	C99_CHECK((uint8_t)(byte + 1) == 0);
	C99_CHECK((uint16_t)(half + 1) == 0);
	C99_CHECK(word + 1 == 0);
	C99_CHECK(wide + 1 == 0);
	C99_CHECK((uint8_t)(byte + 2) == 1);

	/* 6.3.1.1: a type narrower than int is promoted, so the sum of two 8-bit values does not wrap. */
	C99_CHECK(byte + byte == 510);
	C99_CHECK(small + 1 == 0);
}

/* Checks the limits of the exact-width types, at run time and in conditional inclusion. */
static void
check_exact_limits(void)
{
	int in_if;

	/* Records the results of the conditional inclusions, which work in the widest integer type. */
	in_if = 0;
#if INT8_MIN == -128 && INT8_MAX == 127 && UINT8_MAX == 255
	in_if += 1;
#endif
#if INT16_MIN == -32768 && INT16_MAX == 32767 && UINT16_MAX == 65535
	in_if += 2;
#endif
#if INT32_MIN == -2147483647 - 1 && INT32_MAX == 2147483647 && UINT32_MAX == 4294967295U
	in_if += 4;
#endif
#if INT64_MIN == -9223372036854775807 - 1 && INT64_MAX == 9223372036854775807 && UINT64_MAX == 18446744073709551615U
	in_if += 8;
#endif
#if UINT64_MAX > UINT32_MAX && UINT32_MAX > UINT16_MAX && UINT16_MAX > UINT8_MAX
	in_if += 16;
#endif

	/* 7.18.2.1: the minimum of a signed exact-width type is -2^(N-1) and the maximum is 2^(N-1) - 1. */
	C99_CHECK(INT8_MIN == -128);
	C99_CHECK(INT8_MAX == 127);
	C99_CHECK(INT16_MIN == -32768);
	C99_CHECK(INT16_MAX == 32767);
	C99_CHECK(INT32_MIN == -2147483647 - 1);
	C99_CHECK(INT32_MAX == 2147483647);
	C99_CHECK(INT64_MIN == -9223372036854775807LL - 1);
	C99_CHECK(INT64_MAX == 9223372036854775807LL);

	/* 7.18.2.1: the maximum of an unsigned exact-width type is 2^N - 1. */
	C99_CHECK(UINT8_MAX == 255);
	C99_CHECK(UINT16_MAX == 65535);
	C99_CHECK(UINT32_MAX == 4294967295U);
	C99_CHECK(UINT64_MAX == 18446744073709551615ULL);

	/* 7.18.2.1: the limits of the unsigned types are the values -1 converted to the types. */
	C99_CHECK(UINT32_MAX == (uint32_t)-1);
	C99_CHECK(UINT64_MAX == (uint64_t)-1);

	/* 7.18.2: the limits are constant expressions of conditional inclusion, and each of them held. */
	C99_CHECK(in_if == 31);
}

/* Checks the least-width and fastest types and their limits. */
static void
check_least_and_fast(void)
{
	/* 7.18.1.2: a least-width type has at least that many bits. */
	C99_CHECK(sizeof(int_least8_t) * CHAR_BIT >= 8);
	C99_CHECK(sizeof(int_least16_t) * CHAR_BIT >= 16);
	C99_CHECK(sizeof(int_least32_t) * CHAR_BIT >= 32);
	C99_CHECK(sizeof(int_least64_t) * CHAR_BIT >= 64);
	C99_CHECK(sizeof(uint_least8_t) * CHAR_BIT >= 8);
	C99_CHECK(sizeof(uint_least16_t) * CHAR_BIT >= 16);
	C99_CHECK(sizeof(uint_least32_t) * CHAR_BIT >= 32);
	C99_CHECK(sizeof(uint_least64_t) * CHAR_BIT >= 64);

	/* 7.18.2.2: the limits of a least-width type are at least those of the exact-width type of the same width. */
	C99_CHECK(INT_LEAST8_MIN <= -127);
	C99_CHECK(INT_LEAST8_MAX >= 127);
	C99_CHECK(UINT_LEAST8_MAX >= 255);
	C99_CHECK(INT_LEAST16_MIN <= -32767);
	C99_CHECK(INT_LEAST16_MAX >= 32767);
	C99_CHECK(UINT_LEAST16_MAX >= 65535);
	C99_CHECK(INT_LEAST32_MIN <= -2147483647);
	C99_CHECK(INT_LEAST32_MAX >= 2147483647);
	C99_CHECK(UINT_LEAST32_MAX >= 4294967295U);
	C99_CHECK(INT_LEAST64_MIN <= -9223372036854775807LL);
	C99_CHECK(INT_LEAST64_MAX >= 9223372036854775807LL);
	C99_CHECK(UINT_LEAST64_MAX >= 18446744073709551615ULL);

	/* 7.18.1.3: a fastest minimum-width type has at least that many bits. */
	C99_CHECK(sizeof(int_fast8_t) * CHAR_BIT >= 8);
	C99_CHECK(sizeof(int_fast16_t) * CHAR_BIT >= 16);
	C99_CHECK(sizeof(int_fast32_t) * CHAR_BIT >= 32);
	C99_CHECK(sizeof(int_fast64_t) * CHAR_BIT >= 64);
	C99_CHECK(sizeof(uint_fast8_t) * CHAR_BIT >= 8);
	C99_CHECK(sizeof(uint_fast16_t) * CHAR_BIT >= 16);
	C99_CHECK(sizeof(uint_fast32_t) * CHAR_BIT >= 32);
	C99_CHECK(sizeof(uint_fast64_t) * CHAR_BIT >= 64);

	/* 7.18.2.3: the limits of a fastest type are at least those of the exact-width type of the same width. */
	C99_CHECK(INT_FAST8_MIN <= -127);
	C99_CHECK(INT_FAST8_MAX >= 127);
	C99_CHECK(UINT_FAST8_MAX >= 255);
	C99_CHECK(INT_FAST16_MIN <= -32767);
	C99_CHECK(INT_FAST16_MAX >= 32767);
	C99_CHECK(UINT_FAST16_MAX >= 65535);
	C99_CHECK(INT_FAST32_MIN <= -2147483647);
	C99_CHECK(INT_FAST32_MAX >= 2147483647);
	C99_CHECK(UINT_FAST32_MAX >= 4294967295U);
	C99_CHECK(INT_FAST64_MIN <= -9223372036854775807LL);
	C99_CHECK(INT_FAST64_MAX >= 9223372036854775807LL);
	C99_CHECK(UINT_FAST64_MAX >= 18446744073709551615ULL);

	/* 7.18.1.2: a least-width type is not wider than the exact-width type when that type exists, as the narrowest one. */
	C99_CHECK(sizeof(int_least8_t) <= sizeof(int8_t));
	C99_CHECK(sizeof(int_least16_t) <= sizeof(int16_t));
	C99_CHECK(sizeof(int_least32_t) <= sizeof(int32_t));
	C99_CHECK(sizeof(int_least64_t) <= sizeof(int64_t));
}

/* Checks the types that hold pointers and the widest integers, and the limits of the other types. */
static void
check_pointer_and_widest(void)
{
	int object;
	intptr_t signed_address;
	uintptr_t unsigned_address;
	void *restored;
	int *typed;

	/* Gives the pointer to be converted. */
	typed = &object;

	/* 7.18.1.4: a valid void pointer converted to uintptr_t and back compares equal to the original. */
	unsigned_address = (uintptr_t)(void *)typed;
	restored = (void *)unsigned_address;
	C99_CHECK(restored == (void *)typed);
	signed_address = (intptr_t)(void *)typed;
	restored = (void *)signed_address;
	C99_CHECK(restored == (void *)typed);
	C99_CHECK(unsigned_address != 0);

	/* 7.18.2.4: the limits of the pointer types are at least those of a 16-bit type. */
	C99_CHECK(INTPTR_MIN <= -32767);
	C99_CHECK(INTPTR_MAX >= 32767);
	C99_CHECK(UINTPTR_MAX >= 65535);
	C99_CHECK(UINTPTR_MAX == (uintptr_t)-1);

	/* Implementation: the types that hold a pointer are as wide as a pointer, 64 bits or 32 bits by the target. */
	C99_CHECK(sizeof(uintptr_t) == sizeof(void *));
	C99_CHECK(sizeof(intptr_t) == sizeof(void *));
	C99_CHECK(sizeof(void *) == POINTER_BYTES);

	/* 7.18.1.5: the greatest-width types hold every value of long long and unsigned long long. */
	C99_CHECK(sizeof(intmax_t) >= sizeof(long long));
	C99_CHECK(sizeof(uintmax_t) >= sizeof(unsigned long long));
	C99_CHECK(INTMAX_MAX >= 9223372036854775807LL);
	C99_CHECK(INTMAX_MIN <= -9223372036854775807LL);
	C99_CHECK(UINTMAX_MAX >= 18446744073709551615ULL);
	C99_CHECK(UINTMAX_MAX == (uintmax_t)-1);

	/* 7.18.3: the limits of ptrdiff_t, size_t, sig_atomic_t, wchar_t and wint_t have these least ranges. */
	C99_CHECK(PTRDIFF_MIN <= -65535);
	C99_CHECK(PTRDIFF_MAX >= 65535);
	C99_CHECK(SIZE_MAX >= 65535);
	C99_CHECK(SIZE_MAX == (size_t)-1);
	if (SIG_ATOMIC_MIN < 0) {
		C99_CHECK(SIG_ATOMIC_MIN <= -127);
		C99_CHECK(SIG_ATOMIC_MAX >= 127);
	} else {
		C99_CHECK(SIG_ATOMIC_MIN == 0);
		C99_CHECK(SIG_ATOMIC_MAX >= 255);
	}
	if (WCHAR_MIN < 0) {
		C99_CHECK(WCHAR_MIN <= -127);
		C99_CHECK(WCHAR_MAX >= 127);
	} else {
		C99_CHECK(WCHAR_MIN == 0);
		C99_CHECK(WCHAR_MAX >= 255);
	}
	if (WINT_MIN < 0) {
		C99_CHECK(WINT_MIN <= -32767);
		C99_CHECK(WINT_MAX >= 32767);
	} else {
		C99_CHECK(WINT_MIN == 0);
		C99_CHECK(WINT_MAX >= 65535);
	}

	/* Implementation: ptrdiff_t and size_t are as wide as a pointer. */
	C99_CHECK(PTRDIFF_MAX == POINTER_DIFF_MAX);
	C99_CHECK(PTRDIFF_MIN == POINTER_DIFF_MIN);
	C99_CHECK(SIZE_MAX == POINTER_SIZE_MAX);
}

/* Checks the macros that make constants of the types. */
static void
check_constant_macros(void)
{
	/* 7.18.4.1: each macro makes an integer constant of the value given. */
	C99_CHECK(INT8_C(5) == 5);
	C99_CHECK(INT8_C(-128) == -128);
	C99_CHECK(INT16_C(-32768) == -32768);
	C99_CHECK(INT32_C(2147483647) == INT32_MAX);
	C99_CHECK(INT64_C(9223372036854775807) == INT64_MAX);
	C99_CHECK(UINT8_C(200) == 200);
	C99_CHECK(UINT16_C(65535) == 65535);
	C99_CHECK(UINT32_C(4294967295) == UINT32_MAX);
	C99_CHECK(UINT64_C(18446744073709551615) == UINT64_MAX);
	C99_CHECK(INTMAX_C(7) == 7);
	C99_CHECK(UINTMAX_C(7) == 7);
	C99_CHECK(INT_LEAST16_MAX >= INT16_C(32767));

	/* 7.18.4p3: the type of the constant is the type of the least-width type after the integer promotions, so int for 8 and 16. */
	C99_CHECK(UINT8_C(200) + UINT8_C(100) == 300);
	C99_CHECK(UINT16_C(65535) + 1 == 65536);
	C99_CHECK(-UINT8_C(1) == -1);

	/* 7.18.4.1: the constants of 64 bits are wide enough to be shifted past the 32nd bit. */
	C99_CHECK(INT64_C(1) << 40 == 1099511627776LL);
	C99_CHECK(UINT64_C(1) << 63 == 9223372036854775808ULL);
	C99_CHECK(sizeof(INT64_C(1)) >= 8);
	C99_CHECK(sizeof(UINT64_C(1)) >= 8);
	C99_CHECK(sizeof(INTMAX_C(1)) == sizeof(intmax_t));
	C99_CHECK(sizeof(UINTMAX_C(1)) == sizeof(uintmax_t));

	/* 7.18.4.2: the constants of the greatest-width types are signed and unsigned respectively. */
	C99_CHECK(-INTMAX_C(1) < 0);
	C99_CHECK(-UINTMAX_C(1) > 0);

	/* Implementation: the least-width type of 32 bits is unsigned int, so the constant wraps as that type does. */
	C99_CHECK(UINT32_C(0) - 1 == 4294967295U);

	/* 7.18.4: the macros can be used in conditional inclusion. */
#if INT32_C(2147483647) == 2147483647 && UINT8_C(255) == 255 && INT64_C(1) << 40 == 1099511627776
	C99_CHECK(1);
#else
	C99_CHECK(0);
#endif
}

/* Checks the macros of <inttypes.h>. */
static void
check_format_macros(void)
{
	static const char both[] = "%" PRId32 "|%" PRIu64 "|%" PRIx8;
	imaxdiv_t division;
	int i;
	int bad_ending;
	int bad_modifier;
	int count;

	/* 7.8.1p1: each macro is a string literal, so it can be joined with the literals around it. */
	C99_CHECK(both[0] == '%');
	C99_CHECK(text_length(both) >= 9);
	C99_CHECK(both[text_length(both) - 1] == 'x');

	/* 7.8.1: the printing macros end with the conversion specifier of their name, and before it come only length modifiers. */
	bad_ending = 0;
	bad_modifier = 0;
	count = (int)(sizeof(print_formats) / sizeof(print_formats[0]));
	for (i = 0; i < count; i++) {
		int length;

		length = text_length(print_formats[i].text);
		if (length < 1 || print_formats[i].text[length - 1] != print_formats[i].conversion)
			bad_ending++;
		if (modifiers_valid(print_formats[i].text) == 0)
			bad_modifier++;
	}
	C99_CHECK(count == 6 * 14);
	C99_CHECK(bad_ending == 0);
	C99_CHECK(bad_modifier == 0);

	/* 7.8.1: the scanning macros end with the conversion specifier of their name, and before it come only length modifiers. */
	bad_ending = 0;
	bad_modifier = 0;
	count = (int)(sizeof(scan_formats) / sizeof(scan_formats[0]));
	for (i = 0; i < count; i++) {
		int length;

		length = text_length(scan_formats[i].text);
		if (length < 1 || scan_formats[i].text[length - 1] != scan_formats[i].conversion)
			bad_ending++;
		if (modifiers_valid(scan_formats[i].text) == 0)
			bad_modifier++;
	}
	C99_CHECK(count == 5 * 14);
	C99_CHECK(bad_ending == 0);
	C99_CHECK(bad_modifier == 0);

	/* Implementation: int is 32 bits, so the 64-bit types need a length modifier before the conversion specifier. */
	C99_CHECK(text_length(PRId64) >= 2);
	C99_CHECK(text_length(PRIdMAX) >= 2);

	/* 7.8.2: the structure imaxdiv_t has two members of the type intmax_t, the quotient and the remainder. */
	division.quot = 7;
	division.rem = 2;
	C99_CHECK(division.quot == 7);
	C99_CHECK(division.rem == 2);
	C99_CHECK(sizeof(imaxdiv_t) >= 2 * sizeof(intmax_t));
	C99_CHECK(sizeof(division.quot) == sizeof(intmax_t));
}

/* Returns the number of characters in a text. */
static int
text_length(
	const char *text)
{
	int length;

	/* Counts the characters before the terminating null character. */
	length = 0;
	while (text[length] != '\0')
		length++;

	/* Hands over the length. */
	return length;
}

/* Returns 1 when every character before the last one of a format is a length modifier. */
static int
modifiers_valid(
	const char *text)
{
	int length;
	int i;
	char letter;

	/* Looks at every character but the last. */
	length = text_length(text);
	for (i = 0; i + 1 < length; i++) {
		letter = text[i];
		if (letter != 'h' && letter != 'l' && letter != 'j' && letter != 'z' && letter != 't')
			return 0;
	}

	/* Every character before the conversion specifier is a length modifier. */
	return 1;
}
