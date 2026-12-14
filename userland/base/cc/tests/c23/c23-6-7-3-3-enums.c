/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: enumerations with a fixed underlying type, and
 * enumeration constants whose values do not fit int.
 *
 * Clauses: 6.7.3.3, 6.2.7.
 *
 * The valid parts of the standard's EXAMPLE 2 are kept: the constraint
 * violations it lists are not written.  Every size asserted is the size of
 * the underlying type the declaration names.
 */

#include <limits.h>
#include "c23check.h"

/* EXAMPLE 1: the tag of an enumeration without a fixed underlying type. */
enum hue { chartreuse, burgundy, claret = 20, winedark };

/* EXAMPLE 2: an enumeration whose underlying type is unsigned short. */
enum us : unsigned short {
	us_max = USHRT_MAX,
	us_wraparound_to_zero = (unsigned short)(USHRT_MAX + 1)
};

/* EXAMPLE 2: an enumeration whose underlying type is unsigned int. */
enum ui : unsigned int {
	ui_max = UINT_MAX,
	ui_no_violation = ui_max + 1,
	ui_wraparound_to_zero = (unsigned int)(UINT_MAX + 1)
};

/* An enumeration whose underlying type is unsigned char and whose first value is 0. */
enum small : unsigned char { small_zero, small_one, small_top = 255 };

/* An enumeration whose underlying type is a signed char type with negative values. */
enum negative : signed char { negative_low = -128, negative_mid = -1, negative_next, negative_high = 127 };

/* An enumeration whose underlying type is wider than int. */
enum wide : long long {
	wide_small = 1,
	wide_big = 0x100000000LL,
	wide_after,
	wide_most = 9223372036854775807LL
};

/* An enumeration whose underlying type is bool. */
enum flag : bool { flag_off, flag_on };

/* An enumeration declared without a tag, with a fixed underlying type. */
enum : short { anonymous_one = 1, anonymous_two };

/* An enumeration without a fixed underlying type whose value does not fit int. */
enum beyond { beyond_one = 1, beyond_large = 0x100000000LL };

/* A forward declaration of an enumeration with a fixed underlying type, completed below. */
enum later : unsigned long;

/* The completion of the enumeration declared above. */
enum later : unsigned long { later_value = 77 };

/* The enumeration of a trailing comma in its enumerator list. */
enum comma : int {
	comma_first,
	comma_second,
};

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the examples of the standard. */
static void check_examples(void);

/* Checks the underlying type, the size and the values of an enumeration with a fixed underlying type. */
static void check_fixed_types(void);

/* Checks the conversions to and from an enumerated type with a fixed underlying type. */
static void check_conversions(void);

/* Checks the enumeration constants that do not fit int. */
static void check_wide_values(void);

/* Checks the forward declaration, the anonymous enumeration and the trailing comma. */
static void check_declarations(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_examples();
	check_fixed_types();
	check_conversions();
	check_wide_values();
	check_declarations();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-3-3-enums");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the examples of the standard. */
static void
check_examples(void)
{
	enum hue color;
	enum hue *color_pointer;

	/* 6.7.3.3 EXAMPLE 1: the enumerated values are in the set {0, 1, 20, 21}. */
	C23_CHECK(chartreuse == 0);
	C23_CHECK(burgundy == 1);
	C23_CHECK(claret == 20);
	C23_CHECK(winedark == 21);

	/* 6.7.3.3 EXAMPLE 1: col is assigned claret, and cp points to col. */
	color = claret;
	color_pointer = &color;
	C23_CHECK(*color_pointer != burgundy);
	C23_CHECK(*color_pointer == claret);

	/* 6.7.3.3p15: the enumeration member type is int when every value is representable as an int. */
	C23_CHECK(_Generic(chartreuse, int: 1, default: 0) == 1);
	C23_CHECK(_Generic(winedark, int: 1, default: 0) == 1);

	/* 6.7.3.3 EXAMPLE 2: the maximum value of the enumeration with the underlying type unsigned short. */
	C23_CHECK(us_max == 65535);

	/* 6.7.3.3 EXAMPLE 2: the conversion done in the constant expression before the conversion to the underlying type wraps to 0. */
	C23_CHECK(us_wraparound_to_zero == 0);

	/* 6.7.3.3 EXAMPLE 2: for the underlying type unsigned int, UINT_MAX + 1 is computed with unsigned arithmetic. */
	C23_CHECK(ui_max == UINT_MAX);
	C23_CHECK(ui_no_violation == 0);
	C23_CHECK(ui_wraparound_to_zero == 0);

	/* 6.7.3.3 EXAMPLE 2: main returns ui_wraparound_to_zero + us_wraparound_to_zero, which is 0. */
	C23_CHECK(ui_wraparound_to_zero + us_wraparound_to_zero == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the underlying type, the size and the values of an enumeration with a fixed underlying type. */
static void
check_fixed_types(void)
{
	/* 6.7.3.3p16: the enumerated type is compatible with its underlying type. */
	C23_CHECK(_Generic((enum small)0, unsigned char: 1, default: 0) == 1);
	C23_CHECK(_Generic((enum us)0, unsigned short: 1, default: 0) == 1);
	C23_CHECK(_Generic((enum ui)0, unsigned int: 1, default: 0) == 1);
	C23_CHECK(_Generic((enum wide)0, long long: 1, default: 0) == 1);
	C23_CHECK(_Generic((enum negative)0, signed char: 1, default: 0) == 1);

	/* 6.7.3.3p16: the size of the enumerated type is the size of the underlying type. */
	C23_CHECK(sizeof(enum small) == sizeof(unsigned char));
	C23_CHECK(sizeof(enum us) == sizeof(unsigned short));
	C23_CHECK(sizeof(enum ui) == sizeof(unsigned int));
	C23_CHECK(sizeof(enum wide) == sizeof(long long));
	C23_CHECK(sizeof(enum negative) == sizeof(signed char));
	C23_CHECK(sizeof(enum flag) == sizeof(bool));
	C23_CHECK(sizeof(enum later) == sizeof(unsigned long));

	/* 6.7.3.3p12: the enumeration member type of an enumeration with a fixed underlying type is the enumerated type. */
	C23_CHECK(_Generic(small_one, unsigned char: 1, default: 0) == 1);
	C23_CHECK(_Generic(us_max, unsigned short: 1, default: 0) == 1);
	C23_CHECK(_Generic(wide_big, long long: 1, default: 0) == 1);
	C23_CHECK(sizeof(small_one) == 1);
	C23_CHECK(sizeof(wide_small) == 8);

	/* 6.7.3.3p10: an enumerator with no value is the previous value plus one. */
	C23_CHECK(small_zero == 0);
	C23_CHECK(small_one == 1);
	C23_CHECK(small_top == 255);
	C23_CHECK(negative_low == -128);
	C23_CHECK(negative_mid == -1);
	C23_CHECK(negative_next == 0);
	C23_CHECK(negative_high == 127);

	/* 6.7.3.3p16: after the lvalue conversion a value behaves as the underlying type, promotions included. */
	C23_CHECK(_Generic(+small_top, int: 1, default: 0) == 1);
	C23_CHECK(small_top + 1 == 256);
	C23_CHECK(_Generic(+(enum ui)5, unsigned int: 1, default: 0) == 1);

	/* 6.7.3.3p16: an enumeration with the underlying type bool has the members false and true. */
	C23_CHECK(flag_off == 0);
	C23_CHECK(flag_on == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the conversions to and from an enumerated type with a fixed underlying type. */
static void
check_conversions(void)
{
	enum small small_value;
	enum us short_value;
	enum flag flag_value;
	enum negative negative_value;
	unsigned long long converted;

	/* 6.7.3.3p16: the conversion to the enumerated type has the semantics of the conversion to the underlying type. */
	small_value = (enum small)300;
	C23_CHECK(small_value == 44);
	small_value = (enum small)-1;
	C23_CHECK(small_value == 255);
	short_value = (enum us)70000;
	C23_CHECK(short_value == 4464);

	/* 6.7.3.3 footnote 141: for the underlying type bool the conversion behaves as the conversion to bool. */
	flag_value = (enum flag)5;
	C23_CHECK(flag_value == flag_on);
	flag_value = (enum flag)0;
	C23_CHECK(flag_value == flag_off);

	/* 6.7.3.3p16: a value of a signed underlying type is used with its sign. */
	negative_value = negative_mid;
	C23_CHECK(negative_value < 0);
	C23_CHECK(negative_value + 1 == 0);

	/* 6.7.3.3p16: arithmetic on a value of the enumerated type is the arithmetic of the underlying type. */
	small_value = small_top;
	C23_CHECK(small_value + small_one == 256);
	small_value = (enum small)(small_value + small_one);
	C23_CHECK(small_value == 0);

	/* 6.7.3.3p16: converting to a wider integer type keeps the value. */
	converted = wide_big;
	C23_CHECK(converted == 4294967296ull);
	converted = us_max;
	C23_CHECK(converted == 65535);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the enumeration constants that do not fit int. */
static void
check_wide_values(void)
{
	/* 6.7.3.3p12: an enumerator with the value of a long long constant has the value of its expression. */
	C23_CHECK(wide_big == 4294967296LL);

	/* 6.7.3.3p10: the value after it is the previous plus one, and keeps the type of the underlying type. */
	C23_CHECK(wide_after == 4294967297LL);
	C23_CHECK(wide_most == 9223372036854775807LL);
	C23_CHECK(wide_most > wide_big);

	/* 6.7.3.3p12 and p15: without a fixed underlying type, a value that does not fit int is read as it was written. */
	C23_CHECK(beyond_one == 1);
	C23_CHECK(beyond_large == 4294967296LL);

	/* 6.7.3.3p13: the compatible type of the enumeration holds all its values, so it is wider than int. */
	C23_CHECK(sizeof(enum beyond) >= 8);
	C23_CHECK(sizeof(beyond_large) >= 8);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the forward declaration, the anonymous enumeration and the trailing comma. */
static void
check_declarations(void)
{
	enum later later_object;

	/* 6.7.3.3p6: an enum specifier with an enum type specifier declared first and completed later. */
	later_object = later_value;
	C23_CHECK(later_object == 77);
	C23_CHECK(_Generic(later_value, unsigned long: 1, default: 0) == 1);

	/* 6.7.3.3p1: an enumeration with no tag and a fixed underlying type has the constants of that type. */
	C23_CHECK(anonymous_one == 1);
	C23_CHECK(anonymous_two == 2);
	C23_CHECK(_Generic(anonymous_one, short: 1, default: 0) == 1);
	C23_CHECK(sizeof(anonymous_one) == sizeof(short));

	/* 6.7.3.3p1: a comma may follow the last enumerator. */
	C23_CHECK(comma_first == 0);
	C23_CHECK(comma_second == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}
