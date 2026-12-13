/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: complex types.
 *
 * Clauses: 6.2.5, 6.3.1.6, 6.3.1.7, 6.3.1.8, 7.3.
 *
 * The header <complex.h> is not used.  A complex value is made and read
 * through the representation of 6.2.5p13: the same as an array of two
 * elements of the corresponding real type, the real part first and the
 * imaginary part second.
 *
 * Values referenced: with z = a + bi and w = c + di, the sum and the
 * difference are the sums and differences of the parts, the product is
 * (ac - bd) + (ad + bc)i, the quotient is
 * ((ac + bd) + (bc - ad)i) / (cc + dd), and the product and the quotient
 * with a real number r are (ar) + (br)i and (a/r) + (b/r)i.  Every value
 * below is exact in binary floating point.
 */

#include "c99check.h"

/* Checks the sizes and the representation of the complex types. */
static void check_representation(void);

/* Checks the arithmetic of two complex operands. */
static void check_arithmetic(void);

/* Checks the arithmetic of a complex operand and a real operand, and the sign of the parts. */
static void check_mixed_arithmetic(void);

/* Checks the equality operators, the logical operators and the conditional operator. */
static void check_comparisons(void);

/* Checks the conversions between the real types, the complex types and _Bool. */
static void check_conversions(void);

/* Checks the assignment operators and the objects with static storage duration. */
static void check_assignments(void);

/* Checks the passing and the returning of complex values by value, and the aggregates of them. */
static void check_calls_and_aggregates(void);

/* Makes a double complex value from its parts. */
static double _Complex make_double(double real, double imag);

/* Makes a float complex value from its parts. */
static float _Complex make_float(float real, float imag);

/* Makes a long double complex value from its parts. */
static long double _Complex make_long_double(long double real, long double imag);

/* Returns the real part of a double complex value, read through the array view. */
static double real_of(double _Complex value);

/* Returns the imaginary part of a double complex value, read through the array view. */
static double imag_of(double _Complex value);

/* Returns 1 when a double complex value has the given parts. */
static int has_parts(double _Complex value, double real, double imag);

/* Returns 1 when a float complex value has the given parts. */
static int float_has_parts(float _Complex value, float real, float imag);

/* Returns 1 when a long double complex value has the given parts. */
static int long_double_has_parts(long double _Complex value, long double real, long double imag);

/* Returns the sum of two double complex values received by value. */
static double _Complex add_by_value(double _Complex left, double _Complex right);

/* Returns the product of two float complex values received by value. */
static float _Complex multiply_float(float _Complex left, float _Complex right);

/* Returns the difference of two long double complex values received by value. */
static long double _Complex subtract_long_double(long double _Complex left, long double _Complex right);

/* Returns a value with the parts of the argument exchanged. */
static double _Complex swap_parts(double _Complex value);

/* Returns the sum of a double complex value and the elements after it, mixed with ints and doubles. */
static double _Complex mixed_arguments(int count, double _Complex value, double scale, int shift);

/* A static complex value that is initialized with a real constant. */
static double _Complex static_real = 2.5;

/* A static complex value that is initialized with a constant expression. */
static double _Complex static_sum = 1.0 + 2.0;

/* A static float complex value that is initialized from an integer constant. */
static float _Complex static_float = 3;

/* A structure that holds a complex member between two integers. */
struct holder {
	int before;
	double _Complex value;
	int after;
};

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_representation();
	check_arithmetic();
	check_mixed_arithmetic();
	check_comparisons();
	check_conversions();
	check_assignments();
	check_calls_and_aggregates();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-2-5-complex");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the sizes and the representation of the complex types. */
static void
check_representation(void)
{
	double _Complex z;
	float _Complex f;
	long double _Complex l;
	double *double_parts;
	float *float_parts;
	long double *long_double_parts;
	double _Complex array[3];

	/* Gives the objects the parts of the standard's representation. */
	double_parts = (double *)&z;
	double_parts[0] = 1.0;
	double_parts[1] = 2.0;
	float_parts = (float *)&f;
	float_parts[0] = 3.0f;
	float_parts[1] = 4.0f;
	long_double_parts = (long double *)&l;
	long_double_parts[0] = 5.0L;
	long_double_parts[1] = 6.0L;

	/* 6.2.5p13: a complex type has the representation of an array of two elements of the real type. */
	C99_CHECK(sizeof(double _Complex) == 2 * sizeof(double));
	C99_CHECK(sizeof(float _Complex) == 2 * sizeof(float));
	C99_CHECK(sizeof(long double _Complex) == 2 * sizeof(long double));
	C99_CHECK(sizeof(_Complex double) == sizeof(double _Complex));
	C99_CHECK(sizeof(double _Complex) == sizeof(double[2]));

	/* 6.2.5p13: the first element is the real part and the second one is the imaginary part. */
	C99_CHECK(real_of(z) == 1.0);
	C99_CHECK(imag_of(z) == 2.0);
	C99_CHECK(has_parts(z, 1.0, 2.0));
	C99_CHECK(float_has_parts(f, 3.0f, 4.0f));
	C99_CHECK(long_double_has_parts(l, 5.0L, 6.0L));

	/* 6.2.5p13: an array of complex values has the parts of the elements one after the other. */
	array[0] = make_double(1.0, 2.0);
	array[1] = make_double(3.0, 4.0);
	array[2] = make_double(5.0, 6.0);
	C99_CHECK(((double *)array)[0] == 1.0);
	C99_CHECK(((double *)array)[1] == 2.0);
	C99_CHECK(((double *)array)[2] == 3.0);
	C99_CHECK(((double *)array)[5] == 6.0);
	C99_CHECK(sizeof(array) == 3 * 2 * sizeof(double));
}

/* Checks the arithmetic of two complex operands. */
static void
check_arithmetic(void)
{
	double _Complex z1;
	double _Complex z2;
	double _Complex zero_one;
	double _Complex one_one;
	double _Complex two_i;

	/* Gives the operands exact values: 1 + 2i, 3 + 4i, 0 + 1i, 1 + 1i and 0 + 2i. */
	z1 = make_double(1.0, 2.0);
	z2 = make_double(3.0, 4.0);
	zero_one = make_double(0.0, 1.0);
	one_one = make_double(1.0, 1.0);
	two_i = make_double(0.0, 2.0);

	/* 6.5.6: the sum and the difference are made part by part. */
	C99_CHECK(has_parts(z1 + z2, 4.0, 6.0));
	C99_CHECK(has_parts(z1 - z2, -2.0, -2.0));
	C99_CHECK(has_parts(z2 - z1, 2.0, 2.0));

	/* 6.5.5: the product is (ac - bd) + (ad + bc)i, which is (3 - 8) + (4 + 6)i. */
	C99_CHECK(has_parts(z1 * z2, -5.0, 10.0));
	C99_CHECK(has_parts(z2 * z1, -5.0, 10.0));

	/* 6.5.5: the square of i is -1. */
	C99_CHECK(has_parts(zero_one * zero_one, -1.0, 0.0));

	/* 6.5.5: the quotient of 2 + 4i by 1 + 1i is ((2 + 4) + (4 - 2)i) / 2, which is 3 + 1i. */
	C99_CHECK(has_parts(make_double(2.0, 4.0) / one_one, 3.0, 1.0));

	/* 6.5.5: the quotient of 1 + 3i by 2i is ((0 + 6) + (0 - 2)i) / 4, which is 1.5 - 0.5i. */
	C99_CHECK(has_parts(make_double(1.0, 3.0) / two_i, 1.5, -0.5));

	/* 6.5.5: dividing a product by one of its factors gives the other factor back, when every step is exact. */
	C99_CHECK(has_parts((z1 * one_one) / one_one, 1.0, 2.0));

	/* 6.5.3.3: the unary minus negates both parts, and the unary plus changes nothing. */
	C99_CHECK(has_parts(-z1, -1.0, -2.0));
	C99_CHECK(has_parts(+z1, 1.0, 2.0));
	C99_CHECK(has_parts(-(-z2), 3.0, 4.0));
}

/* Checks the arithmetic of a complex operand and a real operand, and the sign of the parts. */
static void
check_mixed_arithmetic(void)
{
	double _Complex z1;
	double real;
	float float_real;
	int integer;

	/* Gives the operands exact values. */
	z1 = make_double(1.0, 2.0);
	real = 2.0;
	float_real = 0.5f;
	integer = 3;

	/* 6.5.6 and 6.3.1.8: a real operand has no imaginary part, so the imaginary part of the other operand is kept. */
	C99_CHECK(has_parts(z1 + 1.0, 2.0, 2.0));
	C99_CHECK(has_parts(1.0 + z1, 2.0, 2.0));
	C99_CHECK(has_parts(z1 - 1.0, 0.0, 2.0));

	/* 6.5.6: a real minus a complex negates the imaginary part. */
	C99_CHECK(has_parts(1.0 - z1, 0.0, -2.0));
	C99_CHECK(has_parts(5.0 - z1, 4.0, -2.0));

	/* 6.5.5: the product with a real operand multiplies both parts. */
	C99_CHECK(has_parts(z1 * real, 2.0, 4.0));
	C99_CHECK(has_parts(real * z1, 2.0, 4.0));
	C99_CHECK(has_parts(z1 * float_real, 0.5, 1.0));
	C99_CHECK(has_parts(z1 * integer, 3.0, 6.0));

	/* 6.5.5: the quotient by a real operand divides both parts. */
	C99_CHECK(has_parts(z1 / real, 0.5, 1.0));
	C99_CHECK(has_parts(z1 / 4, 0.25, 0.5));

	/* 6.5.5: a real divided by a complex is r(c - di) / (cc + dd), so 4 divided by 1 + 1i is 2 - 2i. */
	C99_CHECK(has_parts(4.0 / make_double(1.0, 1.0), 2.0, -2.0));

	/* 6.3.1.8: an integer operand is converted to the real type of the complex operand. */
	C99_CHECK(has_parts(z1 + integer, 4.0, 2.0));
	C99_CHECK(has_parts(integer - z1, 2.0, -2.0));

	/* 6.3.1.8: the result takes the greater precision of the operands, so a float complex with a double gives double. */
	C99_CHECK(sizeof(make_float(1.0f, 2.0f) + 1.0) == sizeof(double _Complex));
	C99_CHECK(sizeof(make_float(1.0f, 2.0f) * 2) == sizeof(float _Complex));
	C99_CHECK(sizeof(make_float(1.0f, 2.0f) + make_double(1.0, 2.0)) == sizeof(double _Complex));
	C99_CHECK(sizeof(z1 + make_long_double(1.0L, 2.0L)) == sizeof(long double _Complex));
	C99_CHECK(sizeof(1 + z1) == sizeof(double _Complex));
}

/* Checks the equality operators, the logical operators and the conditional operator. */
static void
check_comparisons(void)
{
	double _Complex z1;
	double _Complex z2;
	double _Complex zero;
	double _Complex only_imaginary;
	double _Complex three;
	double _Complex chosen;

	/* Gives the operands exact values. */
	z1 = make_double(1.0, 2.0);
	z2 = make_double(3.0, 4.0);
	zero = make_double(0.0, 0.0);
	only_imaginary = make_double(0.0, 1.0);
	three = make_double(3.0, 0.0);

	/* 6.5.9: two complex values are equal when both parts are equal. */
	C99_CHECK(z1 == z1);
	C99_CHECK(!(z1 == z2));
	C99_CHECK(z1 != z2);
	C99_CHECK(!(z1 != z1));
	C99_CHECK(z1 != make_double(1.0, 3.0));
	C99_CHECK(z1 != make_double(2.0, 2.0));
	C99_CHECK(z1 == make_double(1.0, 2.0));

	/* 6.5.9: a real operand is converted, with an imaginary part of zero, so it equals a complex value with no imaginary part. */
	C99_CHECK(three == 3.0);
	C99_CHECK(3.0 == three);
	C99_CHECK(three != 4.0);
	C99_CHECK(z1 != 1.0);
	C99_CHECK(three == 3);

	/* 6.5.9: the result of the equality operators has the type int. */
	C99_CHECK(sizeof(z1 == z2) == sizeof(int));

	/* 6.5.3.3: the logical negation is 1 only when both parts are zero. */
	C99_CHECK((!zero) == 1);
	C99_CHECK((!only_imaginary) == 0);
	C99_CHECK((!z1) == 0);
	C99_CHECK((!make_double(1.0, 0.0)) == 0);

	/* 6.5.13 and 6.5.14: a complex operand of a logical operator is true when either part is not zero. */
	C99_CHECK((only_imaginary && 1) == 1);
	C99_CHECK((zero && 1) == 0);
	C99_CHECK((zero || only_imaginary) == 1);
	C99_CHECK((zero || zero) == 0);

	/* 6.5.15: the condition of the conditional operator may be complex, and either value may be complex. */
	C99_CHECK((zero ? 1 : 2) == 2);
	C99_CHECK((only_imaginary ? 1 : 2) == 1);
	chosen = (z1 == z1) ? z1 : z2;
	C99_CHECK(has_parts(chosen, 1.0, 2.0));
	chosen = (z1 == z2) ? z1 : z2;
	C99_CHECK(has_parts(chosen, 3.0, 4.0));

	/* 6.8.4.1: a complex value may be the controlling expression of an if statement. */
	if (only_imaginary)
		C99_CHECK(1);
	else
		C99_CHECK(0);
	if (zero)
		C99_CHECK(0);
	else
		C99_CHECK(1);
}

/* Checks the conversions between the real types, the complex types and _Bool. */
static void
check_conversions(void)
{
	double _Complex z1;
	double _Complex from_real;
	double _Complex from_int;
	float _Complex narrow;
	long double _Complex wide;
	double _Complex round_trip;
	double real_result;
	int integer_result;
	_Bool flag;

	/* Gives the operands exact values. */
	z1 = make_double(1.0, 2.0);

	/* 6.3.1.7p1: a real value converted to a complex type has the imaginary part of zero. */
	from_real = 2.5;
	C99_CHECK(has_parts(from_real, 2.5, 0.0));
	C99_CHECK(imag_of(from_real) == 0.0);
	from_int = 7;
	C99_CHECK(has_parts(from_int, 7.0, 0.0));
	from_real = 1.5f;
	C99_CHECK(has_parts(from_real, 1.5, 0.0));

	/* 6.3.1.7p2: a complex value converted to a real type loses the imaginary part. */
	real_result = z1;
	C99_CHECK(real_result == 1.0);
	C99_CHECK((double)z1 == 1.0);
	C99_CHECK((double)make_double(-4.5, 100.0) == -4.5);

	/* 6.3.1.7p2 and 6.3.1.4: a complex value converted to an integer type loses the imaginary part and then the fraction. */
	integer_result = (int)make_double(3.9, 7.0);
	C99_CHECK(integer_result == 3);
	integer_result = (int)make_double(-3.9, 7.0);
	C99_CHECK(integer_result == -3);

	/* 6.3.1.6: between complex types each part is converted as a real value. */
	narrow = z1;
	C99_CHECK(float_has_parts(narrow, 1.0f, 2.0f));
	wide = z1;
	C99_CHECK(long_double_has_parts(wide, 1.0L, 2.0L));
	round_trip = narrow;
	C99_CHECK(has_parts(round_trip, 1.0, 2.0));
	narrow = make_double(0.5, -0.25);
	C99_CHECK(float_has_parts(narrow, 0.5f, -0.25f));

	/* 6.3.1.2: a complex value converts to _Bool as 0 only when both parts compare equal to 0. */
	flag = make_double(0.0, 1.0);
	C99_CHECK(flag == 1);
	flag = make_double(1.0, 0.0);
	C99_CHECK(flag == 1);
	flag = make_double(0.0, 0.0);
	C99_CHECK(flag == 0);
	C99_CHECK((_Bool)make_double(0.0, -1.0) == 1);
}

/* Checks the assignment operators and the objects with static storage duration. */
static void
check_assignments(void)
{
	double _Complex z;
	double _Complex w;
	double real;

	/* Gives the operands exact values. */
	z = make_double(1.0, 2.0);
	w = make_double(3.0, 4.0);

	/* 6.5.16.2: a compound assignment is the operation followed by the assignment, part by part. */
	z += w;
	C99_CHECK(has_parts(z, 4.0, 6.0));
	z -= make_double(1.0, 1.0);
	C99_CHECK(has_parts(z, 3.0, 5.0));
	z *= make_double(0.0, 1.0);
	C99_CHECK(has_parts(z, -5.0, 3.0));
	z /= 2.0;
	C99_CHECK(has_parts(z, -2.5, 1.5));
	z += 1;
	C99_CHECK(has_parts(z, -1.5, 1.5));
	z *= 2.0;
	C99_CHECK(has_parts(z, -3.0, 3.0));

	/* 6.5.16.1: a real value assigned to a complex object has the imaginary part of zero. */
	z = 5;
	C99_CHECK(has_parts(z, 5.0, 0.0));
	z = 0.25;
	C99_CHECK(has_parts(z, 0.25, 0.0));

	/* 6.5.16.1: a complex value assigned to a real object loses the imaginary part. */
	real = 0.0;
	real = make_double(8.0, 9.0);
	C99_CHECK(real == 8.0);

	/* 6.5.16.2: a compound assignment to a real object with a complex operand discards the imaginary part of the result. */
	real = 3.0;
	real += make_double(1.0, 5.0);
	C99_CHECK(real == 4.0);

	/* 6.7.8p10 and 6.6: the objects of static storage duration have the parts of their constant initializers. */
	C99_CHECK(has_parts(static_real, 2.5, 0.0));
	C99_CHECK(has_parts(static_sum, 3.0, 0.0));
	C99_CHECK(float_has_parts(static_float, 3.0f, 0.0f));
}

/* Checks the passing and the returning of complex values by value, and the aggregates of them. */
static void
check_calls_and_aggregates(void)
{
	double _Complex z1;
	double _Complex z2;
	struct holder holder;
	double _Complex array[2];
	double _Complex *pointer;

	/* Gives the operands exact values. */
	z1 = make_double(1.0, 2.0);
	z2 = make_double(3.0, 4.0);

	/* 6.9.1 and 6.5.2.2: a complex argument is passed by value, and a complex result is returned by value. */
	C99_CHECK(has_parts(add_by_value(z1, z2), 4.0, 6.0));
	C99_CHECK(has_parts(add_by_value(z1, z1), 2.0, 4.0));
	C99_CHECK(has_parts(swap_parts(z1), 2.0, 1.0));

	/* 6.5.2.2: the same holds for the float and long double complex types. */
	C99_CHECK(float_has_parts(multiply_float(make_float(1.0f, 2.0f), make_float(3.0f, 4.0f)), -5.0f, 10.0f));
	C99_CHECK(long_double_has_parts(subtract_long_double(make_long_double(5.0L, 6.0L), make_long_double(1.0L, 2.0L)), 4.0L, 4.0L));

	/* 6.5.2.2: the argument that follows other kinds of arguments is passed in the same way. */
	C99_CHECK(has_parts(mixed_arguments(3, z2, 2.0, 1), 6.0, 6.0));

	/* 6.5.2.2: the function leaves the object of the caller as it was, because the argument was a copy. */
	z2 = make_double(3.0, 4.0);
	swap_parts(z2);
	C99_CHECK(has_parts(z2, 3.0, 4.0));

	/* 6.7.2.1: a complex member of a structure is laid out as an object of its own, apart from the integers around it. */
	holder.before = 11;
	holder.value = make_double(1.0, 2.0);
	holder.after = 22;
	C99_CHECK(holder.before == 11);
	C99_CHECK(has_parts(holder.value, 1.0, 2.0));
	C99_CHECK(holder.after == 22);
	holder.value = holder.value * holder.value;
	C99_CHECK(has_parts(holder.value, -3.0, 4.0));
	C99_CHECK(holder.before == 11);
	C99_CHECK(holder.after == 22);

	/* 6.5.6: a pointer to a complex object steps by the size of one complex value. */
	array[0] = make_double(1.0, 2.0);
	array[1] = make_double(3.0, 4.0);
	pointer = array;
	C99_CHECK(has_parts(pointer[1], 3.0, 4.0));
	C99_CHECK(has_parts(*(pointer + 1), 3.0, 4.0));
	C99_CHECK((char *)(pointer + 1) - (char *)pointer == (long)sizeof(double _Complex));
	pointer[0] += pointer[1];
	C99_CHECK(has_parts(array[0], 4.0, 6.0));
}

/* Makes a double complex value from its parts. */
static double _Complex
make_double(
	double real,
	double imag)
{
	double _Complex value;
	double *parts;

	/* Stores the parts through the array view of the representation. */
	parts = (double *)&value;
	parts[0] = real;
	parts[1] = imag;

	/* Hands over the value. */
	return value;
}

/* Makes a float complex value from its parts. */
static float _Complex
make_float(
	float real,
	float imag)
{
	float _Complex value;
	float *parts;

	/* Stores the parts through the array view of the representation. */
	parts = (float *)&value;
	parts[0] = real;
	parts[1] = imag;

	/* Hands over the value. */
	return value;
}

/* Makes a long double complex value from its parts. */
static long double _Complex
make_long_double(
	long double real,
	long double imag)
{
	long double _Complex value;
	long double *parts;

	/* Stores the parts through the array view of the representation. */
	parts = (long double *)&value;
	parts[0] = real;
	parts[1] = imag;

	/* Hands over the value. */
	return value;
}

/* Returns the real part of a double complex value, read through the array view. */
static double
real_of(
	double _Complex value)
{
	double *parts;

	/* Reads the first element of the view. */
	parts = (double *)&value;
	return parts[0];
}

/* Returns the imaginary part of a double complex value, read through the array view. */
static double
imag_of(
	double _Complex value)
{
	double *parts;

	/* Reads the second element of the view. */
	parts = (double *)&value;
	return parts[1];
}

/* Returns 1 when a double complex value has the given parts. */
static int
has_parts(
	double _Complex value,
	double real,
	double imag)
{
	double *parts;

	/* Compares the real part first and the imaginary part second. */
	parts = (double *)&value;
	if (parts[0] != real)
		return 0;
	if (parts[1] != imag)
		return 0;

	/* Both parts are the ones asked for. */
	return 1;
}

/* Returns 1 when a float complex value has the given parts. */
static int
float_has_parts(
	float _Complex value,
	float real,
	float imag)
{
	float *parts;

	/* Compares the real part first and the imaginary part second. */
	parts = (float *)&value;
	if (parts[0] != real)
		return 0;
	if (parts[1] != imag)
		return 0;

	/* Both parts are the ones asked for. */
	return 1;
}

/* Returns 1 when a long double complex value has the given parts. */
static int
long_double_has_parts(
	long double _Complex value,
	long double real,
	long double imag)
{
	long double *parts;

	/* Compares the real part first and the imaginary part second. */
	parts = (long double *)&value;
	if (parts[0] != real)
		return 0;
	if (parts[1] != imag)
		return 0;

	/* Both parts are the ones asked for. */
	return 1;
}

/* Returns the sum of two double complex values received by value. */
static double _Complex
add_by_value(
	double _Complex left,
	double _Complex right)
{
	/* Adds the two copies. */
	return left + right;
}

/* Returns the product of two float complex values received by value. */
static float _Complex
multiply_float(
	float _Complex left,
	float _Complex right)
{
	/* Multiplies the two copies. */
	return left * right;
}

/* Returns the difference of two long double complex values received by value. */
static long double _Complex
subtract_long_double(
	long double _Complex left,
	long double _Complex right)
{
	/* Subtracts the second copy from the first. */
	return left - right;
}

/* Returns a value with the parts of the argument exchanged. */
static double _Complex
swap_parts(
	double _Complex value)
{
	double *parts;
	double saved;

	/* Exchanges the parts of the copy, which is the object of this function. */
	parts = (double *)&value;
	saved = parts[0];
	parts[0] = parts[1];
	parts[1] = saved;

	/* Hands over the changed copy. */
	return value;
}

/* Returns the sum of a double complex value and the elements after it, mixed with ints and doubles. */
static double _Complex
mixed_arguments(
	int count,
	double _Complex value,
	double scale,
	int shift)
{
	/* Adds the count to the real part, and the product of the scale and the shift to the imaginary part. */
	return value + count + scale * shift * (make_double(0.0, 1.0));
}
