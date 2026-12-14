/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the bit-precise integer types _BitInt(N) and
 * unsigned _BitInt(N) up to a width of 64.
 *
 * Clauses: 6.2.5, 6.3.1.3, 6.3.1.8, 6.4.4.2, 6.7.3.1, 6.7.3.2.
 *
 * The sizes asserted below are the choice of the implementations this
 * program runs on: the smallest of 1, 2, 4 and 8 bytes that holds the width.
 * Every other expected value is the rule of the standard: the wraparound
 * modulo 2^N of an unsigned type, the exemption from the integer
 * promotions, and the type of the suffix wb.
 */

#include <limits.h>
#include "c23check.h"

/* A structure that holds bit-fields of bit-precise integer types. */
struct bitint_fields {
	unsigned _BitInt(7) narrow : 2;
	unsigned _BitInt(12) wide : 9;
	_BitInt(5) signed_field : 3;
};

/* A structure with bit-precise members of several widths, to show size and alignment. */
struct bitint_members {
	_BitInt(8) small;
	_BitInt(33) middle;
	unsigned _BitInt(24) other;
};

/* The array of bit-precise elements. */
static unsigned _BitInt(12) element_table[3] = {1, 2, 4095};

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Adds two signed 24-bit values and returns the 24-bit sum. */
static _BitInt(24) add_24(_BitInt(24) left, _BitInt(24) right);

/* Multiplies two unsigned 33-bit values and returns the 33-bit product. */
static unsigned _BitInt(33) multiply_33(unsigned _BitInt(33) left, unsigned _BitInt(33) right);

/* Negates a 64-bit signed value. */
static _BitInt(64) negate_64(_BitInt(64) value);

/* Returns the largest value of an unsigned 5-bit type. */
static unsigned _BitInt(5) largest_5(void);

/* Checks the sizes and alignments of the types. */
static void check_sizes(void);

/* Checks the type and the value of the constants with the suffix wb. */
static void check_suffix(void);

/* Checks the wraparound of the unsigned types and the arithmetic of the signed types. */
static void check_arithmetic(void);

/* Checks that the types are exempt from the integer promotions. */
static void check_promotion(void);

/* Checks the conversions to and from the types. */
static void check_conversions(void);

/* Checks the bit-fields of the types. */
static void check_bit_fields(void);

/* Checks the passing and the return of the values by function calls. */
static void check_calls(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_sizes();
	check_suffix();
	check_arithmetic();
	check_promotion();
	check_conversions();
	check_bit_fields();
	check_calls();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 7);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-3-1-bitint");

	/* Ends with the status of the checks. */
	return status;
}

/* Adds two signed 24-bit values and returns the 24-bit sum. */
static _BitInt(24)
add_24(_BitInt(24) left, _BitInt(24) right)
{
	/* The sum has the type _BitInt(24), as both operands have that type. */
	return left + right;
}

/* Multiplies two unsigned 33-bit values and returns the 33-bit product. */
static unsigned _BitInt(33)
multiply_33(unsigned _BitInt(33) left, unsigned _BitInt(33) right)
{
	/* The product is reduced modulo 2^33. */
	return left * right;
}

/* Negates a 64-bit signed value. */
static _BitInt(64)
negate_64(_BitInt(64) value)
{
	/* The negation has the type of the operand. */
	return -value;
}

/* Returns the largest value of an unsigned 5-bit type. */
static unsigned _BitInt(5)
largest_5(void)
{
	/* 6.2.5p11: the largest value of an unsigned type of width 5 is 2^5 - 1 = 31. */
	return 31;
}

/* Checks the sizes and alignments of the types. */
static void
check_sizes(void)
{
	/* The container is the smallest of 1, 2, 4 and 8 bytes that holds the width. */
	C23_CHECK(sizeof(unsigned _BitInt(1)) == 1);
	C23_CHECK(sizeof(_BitInt(2)) == 1);
	C23_CHECK(sizeof(_BitInt(8)) == 1);
	C23_CHECK(sizeof(_BitInt(9)) == 2);
	C23_CHECK(sizeof(_BitInt(16)) == 2);
	C23_CHECK(sizeof(_BitInt(17)) == 4);
	C23_CHECK(sizeof(_BitInt(32)) == 4);
	C23_CHECK(sizeof(_BitInt(33)) == 8);
	C23_CHECK(sizeof(_BitInt(64)) == 8);
	C23_CHECK(sizeof(unsigned _BitInt(24)) == 4);

	/* 6.2.5p8: the unsigned type uses the same storage and has the same alignment as the signed type. */
	C23_CHECK(sizeof(unsigned _BitInt(33)) == sizeof(_BitInt(33)));
	C23_CHECK(alignof(unsigned _BitInt(33)) == alignof(_BitInt(33)));
	C23_CHECK(alignof(_BitInt(8)) == 1);
	C23_CHECK(alignof(_BitInt(16)) == 2);
	C23_CHECK(alignof(_BitInt(32)) == 4);
	C23_CHECK(alignof(_BitInt(64)) == 8);

	/* 6.2.5p5: each value of N designates a distinct type. */
	C23_CHECK(_Generic((_BitInt(3))0, _BitInt(3): 1, _BitInt(4): 2, default: 0) == 1);
	C23_CHECK(_Generic((_BitInt(4))0, _BitInt(3): 1, _BitInt(4): 2, default: 0) == 2);
	C23_CHECK(_Generic((_BitInt(8))0, signed char: 1, default: 0) == 0);

	/* 6.7.3.1p4: _BitInt with no signedness keyword and signed _BitInt are the same type. */
	C23_CHECK(_Generic((signed _BitInt(9))0, _BitInt(9): 1, default: 0) == 1);

	/* 6.2.5p8: unsigned _BitInt(N) is a different type from _BitInt(N). */
	C23_CHECK(_Generic((unsigned _BitInt(9))0, _BitInt(9): 1, unsigned _BitInt(9): 2, default: 0) == 2);

	/* The size of a structure of bit-precise members counts the padding of each container. */
	C23_CHECK(sizeof(struct bitint_members) >= 1 + 8 + 4);
	C23_CHECK(sizeof(element_table) == 3 * sizeof(unsigned _BitInt(12)));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the type and the value of the constants with the suffix wb. */
static void
check_suffix(void)
{
	/* 6.4.4.2p6: the suffix wb gives _BitInt(N), N the smallest width above 1 that holds the value and the sign bit. */
	C23_CHECK(_Generic(0wb, _BitInt(2): 1, default: 0) == 1);
	C23_CHECK(_Generic(1wb, _BitInt(2): 1, default: 0) == 1);
	C23_CHECK(_Generic(2wb, _BitInt(3): 1, default: 0) == 1);
	C23_CHECK(_Generic(127wb, _BitInt(8): 1, default: 0) == 1);
	C23_CHECK(_Generic(128wb, _BitInt(9): 1, default: 0) == 1);
	C23_CHECK(_Generic(255wb, _BitInt(9): 1, default: 0) == 1);

	/* 6.4.4.2 EXAMPLE 2: 3wb yields a _BitInt(3): two value bits and one sign bit. */
	C23_CHECK(_Generic(3wb, _BitInt(3): 1, default: 0) == 1);

	/* 6.4.4.2 EXAMPLE 2: an octal, hexadecimal or binary constant also includes the space for the sign bit. */
	C23_CHECK(_Generic(0x3wb, _BitInt(3): 1, default: 0) == 1);
	C23_CHECK(_Generic(0b11wb, _BitInt(3): 1, default: 0) == 1);

	/* 6.4.4.2 EXAMPLE 2: -3wb is a _BitInt(3) that is then negated, so it has the type _BitInt(3) and the value -3. */
	C23_CHECK(_Generic(-3wb, _BitInt(3): 1, default: 0) == 1);
	C23_CHECK(-3wb == -3);
	C23_CHECK(-0x3wb == -3);

	/* 6.4.4.2p6: the suffix uwb gives unsigned _BitInt(N), N the smallest width above 0 that holds the value. */
	C23_CHECK(_Generic(0uwb, unsigned _BitInt(1): 1, default: 0) == 1);
	C23_CHECK(_Generic(1uwb, unsigned _BitInt(1): 1, default: 0) == 1);
	C23_CHECK(_Generic(2uwb, unsigned _BitInt(2): 1, default: 0) == 1);
	C23_CHECK(_Generic(255uwb, unsigned _BitInt(8): 1, default: 0) == 1);
	C23_CHECK(_Generic(256uwb, unsigned _BitInt(9): 1, default: 0) == 1);

	/* 6.4.4.2 EXAMPLE 2: 3uwb yields an unsigned _BitInt(2). */
	C23_CHECK(_Generic(3uwb, unsigned _BitInt(2): 1, default: 0) == 1);
	C23_CHECK(_Generic(3UWB, unsigned _BitInt(2): 1, default: 0) == 1);

	/* 6.4.4.2 EXAMPLE 2: -3uwb is an unsigned _BitInt(2) negated, wrapping around to 4 - 3 = 1. */
	C23_CHECK(_Generic(-3uwb, unsigned _BitInt(2): 1, default: 0) == 1);
	C23_CHECK(-3uwb == 1);

	/* 6.4.4.2p5: the value of the constant is the value of its digits. */
	C23_CHECK(127wb == 127);
	C23_CHECK(255uwb == 255);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the wraparound of the unsigned types and the arithmetic of the signed types. */
static void
check_arithmetic(void)
{
	unsigned _BitInt(8) byte_value;
	unsigned _BitInt(4) nibble;
	unsigned _BitInt(1) bit;
	unsigned _BitInt(33) wide;
	unsigned _BitInt(64) widest;
	_BitInt(8) signed_byte;
	_BitInt(33) signed_wide;

	/* 6.2.5p11: arithmetic of an unsigned type is performed modulo 2^N, so 255 + 1 is 0 for N = 8. */
	byte_value = 255;
	byte_value = byte_value + (unsigned _BitInt(8))1;
	C23_CHECK(byte_value == 0);
	byte_value = 255;
	byte_value++;
	C23_CHECK(byte_value == 0);
	byte_value = 0;
	byte_value--;
	C23_CHECK(byte_value == 255);

	/* 6.2.5p11: the same for N = 4: 15 + 1 is 0, 3 * 7 = 21 is 5, and 3 - 4 is 15. */
	nibble = 15;
	nibble += (unsigned _BitInt(4))1;
	C23_CHECK(nibble == 0);
	nibble = 3;
	nibble *= (unsigned _BitInt(4))7;
	C23_CHECK(nibble == 5);
	nibble = 3;
	nibble -= (unsigned _BitInt(4))4;
	C23_CHECK(nibble == 15);

	/* 6.2.5p11: unsigned _BitInt(1) holds 0 and 1, and 1 + 1 is 0. */
	bit = 1;
	bit += (unsigned _BitInt(1))1;
	C23_CHECK(bit == 0);

	/* 6.2.5p11: a width above 32 wraps at 2^33: 2^33 - 1 plus 1 is 0. */
	wide = (unsigned _BitInt(33))8589934591;
	C23_CHECK(wide == 8589934591);
	wide = wide + (unsigned _BitInt(33))1;
	C23_CHECK(wide == 0);
	wide = 4294967296;
	C23_CHECK(wide == 4294967296);
	wide = wide * (unsigned _BitInt(33))2;
	C23_CHECK(wide == 0);

	/* 6.2.5p11: the full width of 64 wraps at 2^64. */
	widest = (unsigned _BitInt(64))-1;
	C23_CHECK(widest == ULLONG_MAX);
	widest = widest + (unsigned _BitInt(64))1;
	C23_CHECK(widest == 0);

	/* 6.5.4.4 and 6.5.9: the bitwise operators and the shifts keep the type and reduce to N bits. */
	nibble = 5;
	C23_CHECK((unsigned _BitInt(4))~nibble == 10);
	nibble = 9;
	C23_CHECK((unsigned _BitInt(4))(nibble << 1) == 2);
	C23_CHECK((nibble >> 1) == 4);
	C23_CHECK((nibble & (unsigned _BitInt(4))12) == 8);
	C23_CHECK((nibble | (unsigned _BitInt(4))6) == 15);
	C23_CHECK((nibble ^ (unsigned _BitInt(4))15) == 6);

	/* 6.5.6 and 6.5.7: signed arithmetic of values that stay in the range. */
	signed_byte = 100;
	C23_CHECK(signed_byte + (_BitInt(8))27 == 127);
	signed_byte = -100;
	C23_CHECK(signed_byte - (_BitInt(8))28 == -128);
	C23_CHECK(signed_byte / (_BitInt(8))7 == -14);
	C23_CHECK(signed_byte % (_BitInt(8))7 == -2);
	C23_CHECK(-signed_byte == 100);

	/* 6.5.6 and 6.5.7: the signed 33-bit type holds a value beyond 32 bits. */
	signed_wide = 3000000000;
	C23_CHECK(signed_wide + (_BitInt(33))1000000000 == 4000000000);
	signed_wide = -3000000000;
	C23_CHECK(signed_wide < 0);
	C23_CHECK(signed_wide + (_BitInt(33))3000000000 == 0);
	C23_CHECK((signed_wide >> 1) == -1500000000);

	/* 6.5.9 and 6.5.10: the comparisons of values of the types. */
	signed_byte = -1;
	C23_CHECK(signed_byte < (_BitInt(8))0);
	C23_CHECK(signed_byte != (_BitInt(8))0);
	nibble = 15;
	C23_CHECK(nibble > (unsigned _BitInt(4))14);

	/* 6.5.3.4: the increment of a signed value in the range. */
	signed_byte = 5;
	signed_byte++;
	C23_CHECK(signed_byte == 6);
	--signed_byte;
	C23_CHECK(signed_byte == 5);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the types are exempt from the integer promotions. */
static void
check_promotion(void)
{
	_BitInt(2) a2;
	_BitInt(3) a3;
	_BitInt(33) a33;
	signed char c;
	_BitInt(8) a8;
	unsigned _BitInt(8) u8_value;

	/* 6.3.1.8 EXAMPLE: a2 * a3 converts a2 to _BitInt(3) and has the type _BitInt(3). */
	a2 = 1;
	a3 = 2;
	a33 = 1;
	c = 3;
	C23_CHECK(_Generic(a2 * a3, _BitInt(3): 1, default: 0) == 1);
	C23_CHECK(a2 * a3 == 2);

	/* 6.3.1.8 EXAMPLE: a2 * c promotes c to int, converts a2 to int, and has the type int. */
	C23_CHECK(_Generic(a2 * c, int: 1, default: 0) == 1);
	C23_CHECK(a2 * c == 3);

	/* 6.3.1.8 EXAMPLE: a33 * c has the type _BitInt(33) when int has a width of at most 32. */
	C23_CHECK(_Generic(a33 * c, _BitInt(33): 1, default: 0) == 1);
	C23_CHECK(a33 * c == 3);

	/* 6.3.1.1p2: a bit-precise integer type is exempt from the integer promotions, also in a unary operation. */
	a8 = 5;
	u8_value = 5;
	C23_CHECK(_Generic(+a8, _BitInt(8): 1, default: 0) == 1);
	C23_CHECK(_Generic(-a8, _BitInt(8): 1, default: 0) == 1);
	C23_CHECK(_Generic(~u8_value, unsigned _BitInt(8): 1, default: 0) == 1);
	C23_CHECK(_Generic(a8 << 1, _BitInt(8): 1, default: 0) == 1);

	/* 6.3.1.8: the operands of the same type need no further conversion, so the type is that type. */
	C23_CHECK(_Generic(a8 + a8, _BitInt(8): 1, default: 0) == 1);
	C23_CHECK(_Generic(u8_value * u8_value, unsigned _BitInt(8): 1, default: 0) == 1);

	/* 6.3.1.8: with an int operand of greater rank, the bit-precise operand is converted to int. */
	C23_CHECK(_Generic(a8 + 1, int: 1, default: 0) == 1);
	C23_CHECK(_Generic(u8_value + 1, int: 1, default: 0) == 1);
	C23_CHECK(_Generic(a8 + 1L, long: 1, default: 0) == 1);

	/* 6.3.1.8: the value of u8_value + 1 is computed in int, so 255 + 1 is 256 and does not wrap. */
	u8_value = 255;
	C23_CHECK(u8_value + 1 == 256);

	/* 6.3.1.8: of a signed and an unsigned bit-precise type of the same width, the result is unsigned. */
	C23_CHECK(_Generic(a8 + u8_value, unsigned _BitInt(8): 1, default: 0) == 1);

	/* 6.3.1.8: of two bit-precise types of different width and the same signedness, the wider one is the result. */
	C23_CHECK(_Generic((_BitInt(5))1 + (_BitInt(9))1, _BitInt(9): 1, default: 0) == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the conversions to and from the types. */
static void
check_conversions(void)
{
	unsigned _BitInt(4) nibble;
	_BitInt(4) signed_nibble;
	_BitInt(8) signed_byte;
	int plain;
	double real;

	/* 6.3.1.3p2: converting to an unsigned bit-precise type reduces the value modulo 2^N. */
	nibble = 20;
	C23_CHECK(nibble == 4);
	nibble = -1;
	C23_CHECK(nibble == 15);
	nibble = 255;
	C23_CHECK(nibble == 15);

	/* 6.3.1.3p1: a value that the type can hold is unchanged. */
	signed_nibble = 7;
	C23_CHECK(signed_nibble == 7);
	signed_nibble = -8;
	C23_CHECK(signed_nibble == -8);

	/* 6.3.1.3p1: converting to a wider type keeps the value, with the sign extended. */
	signed_byte = (_BitInt(8))-100;
	C23_CHECK((int)signed_byte == -100);
	C23_CHECK((long long)signed_byte == -100);
	C23_CHECK((_BitInt(33))signed_byte == -100);
	C23_CHECK((unsigned _BitInt(8))signed_byte == 156);

	/* 6.3.1.3p2: converting a negative value to an unsigned standard type reduces it modulo 2^N. */
	signed_nibble = -3;
	C23_CHECK((unsigned int)signed_nibble == 4294967293u);
	C23_CHECK((unsigned char)signed_nibble == 253);

	/* 6.3.1.3p1: converting an int to a bit-precise type keeps a value that fits. */
	plain = 100;
	signed_byte = plain;
	C23_CHECK(signed_byte == 100);
	plain = signed_byte;
	C23_CHECK(plain == 100);

	/* 6.3.1.4p1: converting a floating value discards the fraction, and converting to floating is exact here. */
	real = 3.9;
	signed_byte = (_BitInt(8))real;
	C23_CHECK(signed_byte == 3);
	real = -3.9;
	signed_byte = (_BitInt(8))real;
	C23_CHECK(signed_byte == -3);
	signed_byte = -5;
	real = signed_byte;
	C23_CHECK(real == -5.0);
	nibble = 9;
	real = nibble;
	C23_CHECK(real == 9.0);

	/* 6.3.1.2p1: converting to bool gives 0 for a zero value and 1 for any other. */
	nibble = 0;
	C23_CHECK((bool)nibble == false);
	nibble = 8;
	C23_CHECK((bool)nibble == true);
	signed_byte = -1;
	C23_CHECK((bool)signed_byte == true);

	/* 6.5.3.4 and 6.5.15: the condition of a conditional and a logical operator uses the value. */
	signed_byte = 0;
	C23_CHECK(!signed_byte);
	C23_CHECK((signed_byte ? 1 : 2) == 2);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the bit-fields of the types. */
static void
check_bit_fields(void)
{
	struct bitint_fields fields;

	/* 6.3.1.8 footnote 50: unsigned _BitInt(7): 2 holds the values 0, 1, 2 and 3. */
	fields.narrow = 3;
	C23_CHECK(fields.narrow == 3);
	fields.narrow = 2;
	C23_CHECK(fields.narrow == 2);
	fields.narrow = 4;
	C23_CHECK(fields.narrow == 0);

	/* 6.3.1.8 footnote 50: the bit-field converts to unsigned _BitInt(7), so a unary plus has that type. */
	fields.narrow = 1;
	C23_CHECK(_Generic(+fields.narrow, unsigned _BitInt(7): 1, default: 0) == 1);

	/* 6.2.5p11: a wider bit-field of an unsigned type of width 12 holds 9 bits: 0 to 511. */
	fields.wide = 511;
	C23_CHECK(fields.wide == 511);
	fields.wide = 512;
	C23_CHECK(fields.wide == 0);

	/* 6.7.2.1: a signed bit-precise bit-field of width 3 holds -4 to 3. */
	fields.signed_field = 3;
	C23_CHECK(fields.signed_field == 3);
	fields.signed_field = -4;
	C23_CHECK(fields.signed_field == -4);
	fields.signed_field = -1;
	C23_CHECK(fields.signed_field == -1);

	/* 6.7.2.1: the fields do not disturb each other. */
	fields.narrow = 3;
	fields.wide = 300;
	fields.signed_field = 2;
	C23_CHECK(fields.narrow == 3);
	C23_CHECK(fields.wide == 300);
	C23_CHECK(fields.signed_field == 2);

	/* 6.7.3.1: the elements of an array of the type keep the values they were given. */
	C23_CHECK(element_table[0] == 1);
	C23_CHECK(element_table[1] == 2);
	C23_CHECK(element_table[2] == 4095);
	element_table[2] = element_table[2] + (unsigned _BitInt(12))1;
	C23_CHECK(element_table[2] == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the passing and the return of the values by function calls. */
static void
check_calls(void)
{
	_BitInt(24) sum;
	unsigned _BitInt(33) product;
	_BitInt(64) negated;

	/* 6.5.2.2p7: an argument is converted to the type of the parameter, and the return value keeps its type. */
	sum = add_24(1000000, 2000000);
	C23_CHECK(sum == 3000000);
	sum = add_24(-1000000, 500000);
	C23_CHECK(sum == -500000);

	/* 6.2.5p11: the product of two 33-bit values is reduced modulo 2^33. */
	product = multiply_33(65536, 65536);
	C23_CHECK(product == 4294967296);
	product = multiply_33(4294967296, 2);
	C23_CHECK(product == 0);
	product = multiply_33(3, 5);
	C23_CHECK(product == 15);

	/* 6.5.4.3p3: the negation of a 64-bit value. */
	negated = negate_64(123456789012345);
	C23_CHECK(negated == -123456789012345);
	negated = negate_64(-1);
	C23_CHECK(negated == 1);

	/* 6.2.5p11: the value returned from a function of an unsigned 5-bit type. */
	C23_CHECK(largest_5() == 31);
	C23_CHECK(_Generic(largest_5(), unsigned _BitInt(5): 1, default: 0) == 1);

	/* 6.5.2.2p6: an argument of an integer type is converted to the parameter, which wraps an unsigned one. */
	product = multiply_33(8589934592, 1);
	C23_CHECK(product == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}
