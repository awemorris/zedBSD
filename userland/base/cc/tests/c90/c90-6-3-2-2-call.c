/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: function calls.
 *
 * Clauses: 6.3.2.2.
 */

#include "c90check.h"

/* A structure of one byte, passed and returned by value. */
struct tiny {
	char letter;
};

/* A structure that fits in two integer registers. */
struct small {
	int first;
	int second;
};

/* A structure of a double and a long, passed in registers of two classes. */
struct mixed {
	double real;
	long integer;
};

/* A structure of three floats, which is not a multiple of eight bytes. */
struct floats {
	float first;
	float second;
	float third;
};

/* A structure larger than any register passing, passed in memory. */
struct large {
	long first;
	long second;
	long third;
	long fourth;
};

/* A structure that holds an array, which is copied with it. */
struct holder {
	char text[12];
	int count;
};

/* Doubles its argument, which the prototype says is a double. */
static double half(double value);

/* Reports its argument after the conversion to unsigned char. */
static int low_byte(unsigned char value);

/* Reports its argument after the conversion to long. */
static long as_long(long value);

/* Reports the pointer it was given as an integer comparison target. */
static int is_same_object(const void *left, const void *right);

/* A function whose result is converted to the declared type by the return statement. */
static char returns_char(void);

/* A function whose result is converted to double by the return statement. */
static double returns_double(void);

/* An old-style function whose float parameters arrive as doubles. */
static double add_floats(a, b)
float a;
float b;
{
	/* Reports the sum computed in the type the parameters were declared with. */
	return a + b;
}

/* An old-style function whose short parameter is converted from an int. */
static int shorten(value)
short value;
{
	/* Reports the parameter after the conversion to short. */
	return value;
}

/* An old-style function whose character parameter arrives as an int. */
static int widen_char(letter)
char letter;
{
	/* Reports the parameter. */
	return letter;
}

/* Computes the factorial with a recursion. */
static long factorial(int number);

/* Computes a Fibonacci number with two recursive calls. */
static int fibonacci(int index);

/* Reports whether a number is even, calling a function that is declared later. */
static int is_even(int number);

/* Reports whether a number is odd, calling the function above. */
static int is_odd(int number);

/* Adds twelve integers with distinct weights so each argument is told apart. */
static int weigh_twelve(int a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9, int a10, int a11, int a12);

/* Adds ten doubles with distinct weights. */
static double weigh_doubles(double a1, double a2, double a3, double a4, double a5, double a6, double a7, double a8, double a9, double a10);

/* Mixes integer, floating and narrow arguments so that they use both register files and the stack. */
static double weigh_mixed(int a, double b, long c, float d, char e, short f, double g, int h, double i, long j, int k, double l, unsigned char m, float n);

/* Passes a one-byte structure through and changes its copy. */
static struct tiny pass_tiny(struct tiny value);

/* Returns a two-integer structure built from the argument. */
static struct small make_small(int seed);

/* Returns a double and long structure built from the argument. */
static struct mixed make_mixed(int seed);

/* Returns a structure of three floats built from the argument. */
static struct floats make_floats(int seed);

/* Returns a large structure built from the argument. */
static struct large make_large(long seed);

/* Changes its copy of a large structure and reports what it changed. */
static long modify_large(struct large value);

/* Changes its copy of a structure holding an array and reports a character of the copy. */
static char modify_holder(struct holder value);

/* Reports the sum of members of structures passed in several registers and in memory. */
static long sum_structures(struct small a, struct mixed b, struct floats c, struct large d);

/* Changes the parameter and reports it, to show arguments are passed by value. */
static int clobber(int value);

/* Adds the integers of an array parameter. */
static int array_sum(int values[], int count);

/* Returns a pointer to its static object. */
static int *address_of_static(void);

/* Returns a pointer to the function that adds one. */
static int (*select_function(int which))(int);

/* Adds one to its argument. */
static int add_one(int value);

/* Doubles its argument. */
static int add_twice(int value);

/* Checks that arguments are converted to the parameter types of a prototype. */
static void check_prototype_conversions(void);

/* Checks the default argument promotions of a call with no prototype. */
static void check_unprototyped(void);

/* Checks recursion and calls through pointers. */
static void check_recursion_and_pointers(void);

/* Checks calls with many arguments. */
static void check_many_arguments(void);

/* Checks structures passed and returned by value. */
static void check_structures(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_prototype_conversions();
	check_unprototyped();
	check_recursion_and_pointers();
	check_many_arguments();
	check_structures();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-2-2-call");

	/* Ends with the status of the checks. */
	return status;
}

/* Doubles its argument, which the prototype says is a double. */
static double
half(
	double value)
{
	/* Reports half of the argument. */
	return value / 2;
}

/* Reports its argument after the conversion to unsigned char. */
static int
low_byte(
	unsigned char value)
{
	/* Reports the converted parameter. */
	return value;
}

/* Reports its argument after the conversion to long. */
static long
as_long(
	long value)
{
	/* Reports the converted parameter. */
	return value;
}

/* Reports the pointer it was given as an integer comparison target. */
static int
is_same_object(
	const void *left,
	const void *right)
{
	/* Reports whether the two pointers designate the same address. */
	if (left == right)
		return 1;

	/* Reports that the addresses differ. */
	return 0;
}

/* A function whose result is converted to the declared type by the return statement. */
static char
returns_char(void)
{
	int wide;

	/* Converts the int to char: 321 is 65 in the eight low bits. */
	wide = 321;
	return wide;
}

/* A function whose result is converted to double by the return statement. */
static double
returns_double(void)
{
	/* Converts the int to double. */
	return 7;
}

/* Computes the factorial with a recursion. */
static long
factorial(
	int number)
{
	/* Stops the recursion at one. */
	if (number <= 1)
		return 1;

	/* Multiplies by the factorial of the next smaller number. */
	return number * factorial(number - 1);
}

/* Computes a Fibonacci number with two recursive calls. */
static int
fibonacci(
	int index)
{
	/* Stops the recursion at the first two numbers. */
	if (index < 2)
		return index;

	/* Adds the two numbers before this one. */
	return fibonacci(index - 1) + fibonacci(index - 2);
}

/* Reports whether a number is even, calling a function that is declared later. */
static int
is_even(
	int number)
{
	/* Reports zero as even. */
	if (number == 0)
		return 1;

	/* Passes the question to the other function. */
	return is_odd(number - 1);
}

/* Reports whether a number is odd, calling the function above. */
static int
is_odd(
	int number)
{
	/* Reports zero as not odd. */
	if (number == 0)
		return 0;

	/* Passes the question to the other function. */
	return is_even(number - 1);
}

/* Adds twelve integers with distinct weights so each argument is told apart. */
static int
weigh_twelve(
	int a1, int a2, int a3, int a4, int a5, int a6,
	int a7, int a8, int a9, int a10, int a11, int a12)
{
	/* Reports each argument multiplied by its position. */
	return a1 * 1 + a2 * 2 + a3 * 3 + a4 * 4 + a5 * 5 + a6 * 6 +
	       a7 * 7 + a8 * 8 + a9 * 9 + a10 * 10 + a11 * 11 + a12 * 12;
}

/* Adds ten doubles with distinct weights. */
static double
weigh_doubles(
	double a1, double a2, double a3, double a4, double a5,
	double a6, double a7, double a8, double a9, double a10)
{
	/* Reports each argument multiplied by its position. */
	return a1 * 1 + a2 * 2 + a3 * 3 + a4 * 4 + a5 * 5 +
	       a6 * 6 + a7 * 7 + a8 * 8 + a9 * 9 + a10 * 10;
}

/* Mixes integer, floating and narrow arguments so that they use both register files and the stack. */
static double
weigh_mixed(
	int a, double b, long c, float d, char e, short f, double g,
	int h, double i, long j, int k, double l, unsigned char m, float n)
{
	/* Reports each argument multiplied by its position. */
	return a * 1 + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 +
	       h * 8 + i * 9 + j * 10 + k * 11 + l * 12 + m * 13 + n * 14;
}

/* Passes a one-byte structure through and changes its copy. */
static struct tiny
pass_tiny(
	struct tiny value)
{
	/* Changes the copy before returning it. */
	value.letter = (char)(value.letter + 1);

	/* Reports the changed copy. */
	return value;
}

/* Returns a two-integer structure built from the argument. */
static struct small
make_small(
	int seed)
{
	struct small value;

	/* Builds the structure from the seed. */
	value.first = seed;
	value.second = seed * 2;

	/* Reports the structure by value. */
	return value;
}

/* Returns a double and long structure built from the argument. */
static struct mixed
make_mixed(
	int seed)
{
	struct mixed value;

	/* Builds the structure from the seed. */
	value.real = seed + 0.5;
	value.integer = seed * 3L;

	/* Reports the structure by value. */
	return value;
}

/* Returns a structure of three floats built from the argument. */
static struct floats
make_floats(
	int seed)
{
	struct floats value;

	/* Builds the structure from the seed. */
	value.first = (float)seed;
	value.second = (float)seed + 0.25F;
	value.third = (float)seed + 0.5F;

	/* Reports the structure by value. */
	return value;
}

/* Returns a large structure built from the argument. */
static struct large
make_large(
	long seed)
{
	struct large value;

	/* Builds the structure from the seed. */
	value.first = seed;
	value.second = seed + 1;
	value.third = seed + 2;
	value.fourth = seed + 3;

	/* Reports the structure by value. */
	return value;
}

/* Changes its copy of a large structure and reports what it changed. */
static long
modify_large(
	struct large value)
{
	/* Changes the copy in this function. */
	value.first = 1000;
	value.fourth = 4000;

	/* Reports the sum of the changed and the unchanged members. */
	return value.first + value.second + value.third + value.fourth;
}

/* Changes its copy of a structure holding an array and reports a character of the copy. */
static char
modify_holder(
	struct holder value)
{
	/* Changes the copy of the array in this function. */
	value.text[0] = 'Z';
	value.count = 0;

	/* Reports the changed character. */
	return value.text[0];
}

/* Reports the sum of members of structures passed in several registers and in memory. */
static long
sum_structures(
	struct small a,
	struct mixed b,
	struct floats c,
	struct large d)
{
	long total;

	/* Adds the integer members of every structure and the integral part of the real ones. */
	total = a.first + a.second;
	total = total + (long)b.real + b.integer;
	total = total + (long)(c.first + c.second + c.third);
	total = total + d.first + d.second + d.third + d.fourth;

	/* Reports the total. */
	return total;
}

/* Changes the parameter and reports it, to show arguments are passed by value. */
static int
clobber(
	int value)
{
	/* Changes the parameter, which is the callee's own copy. */
	value = value + 1000;

	/* Reports the changed copy. */
	return value;
}

/* Adds the integers of an array parameter. */
static int
array_sum(
	int values[],
	int count)
{
	int index;
	int total;

	/* Adds the elements through the pointer the parameter is. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + values[index];

	/* Reports the sum. */
	return total;
}

/* Returns a pointer to its static object. */
static int *
address_of_static(void)
{
	static int object = 61;

	/* Reports the address of the object. */
	return &object;
}

/* Adds one to its argument. */
static int
add_one(
	int value)
{
	/* Reports the argument plus one. */
	return value + 1;
}

/* Doubles its argument. */
static int
add_twice(
	int value)
{
	/* Reports the argument doubled. */
	return value * 2;
}

/* Returns a pointer to the function that adds one. */
static int (*select_function(int which))(int)
{
	/* Reports the function chosen by the argument. */
	if (which == 0)
		return add_one;

	/* Reports the other function. */
	return add_twice;
}

/* Checks that arguments are converted to the parameter types of a prototype. */
static void
check_prototype_conversions(void)
{
	int object;
	int other;
	int over_range;
	int negative;
	double halved;
	long widened;
	int narrowed;

	/* Calls the functions whose prototypes convert their arguments. */
	object = 3;
	other = 4;
	over_range = 300;
	negative = -1;
	halved = half(object);
	widened = as_long(-1);
	narrowed = low_byte(over_range);

	/* 6.3.2.2: with a prototype each argument is converted to the type of its parameter as if by assignment. */
	C90_CHECK(halved == 1.5);
	C90_CHECK(half(7) == 3.5);
	C90_CHECK(widened == -1L);
	C90_CHECK(as_long(4000000000U) == 4000000000L);
	C90_CHECK(narrowed == 44);
	C90_CHECK(low_byte(negative) == 255);

	/* 6.3.2.2: a pointer argument is converted to the pointer type of its parameter, here void. */
	C90_CHECK(is_same_object(&object, &object) == 1);
	C90_CHECK(is_same_object(&object, &other) == 0);

	/* 6.3.2.2: the value of the call is the value of the return expression converted to the type of the function. */
	C90_CHECK(returns_char() == 65);
	C90_CHECK(returns_double() == 7.0);

	/* 6.3.2.2: arguments are passed by value, so the callee cannot change the caller's object. */
	C90_CHECK(clobber(object) == 1003);
	C90_CHECK(object == 3);
}

/* Checks the default argument promotions of a call with no prototype. */
static void
check_unprototyped(void)
{
	float single_one;
	float single_two;
	char letter;
	short small;

	/* Gives the arguments values that are exact in every type involved. */
	single_one = 1.5F;
	single_two = 2.25F;
	letter = 'k';
	small = -12;

	/* 6.3.2.2: with no prototype the integral promotions apply to each argument and a float is converted to double. */
	C90_CHECK(add_floats(single_one, single_two) == 3.75);
	C90_CHECK(add_floats(0.5F, 0.25F) == 0.75);
	C90_CHECK(shorten(small) == -12);
	C90_CHECK(shorten(70000) == 4464);
	C90_CHECK(widen_char(letter) == 'k');
	C90_CHECK(widen_char(65) == 'A');
}

/* Checks recursion and calls through pointers. */
static void
check_recursion_and_pointers(void)
{
	int (*pointer)(int);
	int (*table[2])(int);
	int *address;
	int index;

	/* Sets up the pointers the calls go through. */
	pointer = add_one;
	table[0] = add_one;
	table[1] = add_twice;
	address = address_of_static();

	/* 6.3.2.2: a function may call itself, and each activation has its own parameters. */
	C90_CHECK(factorial(1) == 1);
	C90_CHECK(factorial(5) == 120);
	C90_CHECK(factorial(10) == 3628800L);
	C90_CHECK(fibonacci(0) == 0);
	C90_CHECK(fibonacci(1) == 1);
	C90_CHECK(fibonacci(15) == 610);

	/* 6.3.2.2: two functions may call each other, one declared before the other is defined. */
	C90_CHECK(is_even(10) == 1);
	C90_CHECK(is_odd(10) == 0);
	C90_CHECK(is_odd(7) == 1);

	/* 6.3.2.2: a call through a pointer to a function, with and without the indirection, has the same effect. */
	C90_CHECK(pointer(1) == 2);
	C90_CHECK((*pointer)(1) == 2);
	C90_CHECK(table[1](5) == 10);
	C90_CHECK((*table[0])(5) == 6);

	/* 6.3.2.2: the calls of the pointers in an array can be made in a loop. */
	index = 0;
	C90_CHECK(table[index](10) == 11);
	index = 1;
	C90_CHECK(table[index](10) == 20);

	/* 6.3.2.2: a function that returns a pointer to a function can be called and its result called. */
	C90_CHECK(select_function(0)(5) == 6);
	C90_CHECK(select_function(1)(5) == 10);

	/* 6.3.2.2: a function that returns a pointer gives an address that can be dereferenced. */
	C90_CHECK(*address == 61);
	C90_CHECK(address_of_static() == address);
}

/* Checks calls with many arguments. */
static void
check_many_arguments(void)
{
	int values[4];
	double many;
	double mixed;
	int weighted;

	/* Calls the functions that take more arguments than fit in the registers. */
	weighted = weigh_twelve(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12);
	many = weigh_doubles(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0);
	mixed = weigh_mixed(1, 2.0, 3L, 4.0F, 5, 6, 7.0, 8, 9.0, 10L, 11, 12.0, 13, 14.0F);
	values[0] = 1;
	values[1] = 2;
	values[2] = 3;
	values[3] = 4;

	/* 6.3.2.2: every argument reaches its own parameter, including those that do not fit in registers. */
	C90_CHECK(weighted == 650);
	C90_CHECK(weighted == 1 + 4 + 9 + 16 + 25 + 36 + 49 + 64 + 81 + 100 + 121 + 144);
	C90_CHECK(many == 385.0);
	C90_CHECK(mixed == 1 + 4 + 9 + 16 + 25 + 36 + 49 + 64 + 81 + 100 + 121 + 144 + 169 + 196);

	/* 6.3.2.2: an array argument is passed as a pointer to its first element, so the callee sees the elements. */
	C90_CHECK(array_sum(values, 4) == 10);
	C90_CHECK(array_sum(&values[2], 2) == 7);
}

/* Checks structures passed and returned by value. */
static void
check_structures(void)
{
	struct tiny tiny;
	struct tiny tiny_after;
	struct small small;
	struct mixed mixed;
	struct floats floats;
	struct large large;
	struct holder holder;
	long modified;
	char changed;
	long total;

	/* Builds the structures the calls pass and return. */
	tiny.letter = 'a';
	tiny_after = pass_tiny(tiny);
	small = make_small(7);
	mixed = make_mixed(7);
	floats = make_floats(7);
	large = make_large(100);
	holder.text[0] = 'H';
	holder.text[1] = '\0';
	holder.count = 5;
	modified = modify_large(large);
	changed = modify_holder(holder);
	total = sum_structures(small, mixed, floats, large);

	/* 6.3.2.2: a structure argument is a copy, so a change in the callee is not seen by the caller. */
	C90_CHECK(tiny.letter == 'a');
	C90_CHECK(tiny_after.letter == 'b');
	C90_CHECK(large.first == 100);
	C90_CHECK(large.fourth == 103);
	C90_CHECK(modified == 1000 + 101 + 102 + 4000);
	C90_CHECK(holder.text[0] == 'H');
	C90_CHECK(holder.count == 5);
	C90_CHECK(changed == 'Z');

	/* 6.3.2.2: a structure returned by value arrives complete, whatever its size and its member classes. */
	C90_CHECK(small.first == 7);
	C90_CHECK(small.second == 14);
	C90_CHECK(mixed.real == 7.5);
	C90_CHECK(mixed.integer == 21);
	C90_CHECK(floats.first == 7.0F);
	C90_CHECK(floats.second == 7.25F);
	C90_CHECK(floats.third == 7.5F);
	C90_CHECK(large.second == 101);
	C90_CHECK(large.third == 102);

	/* 6.3.2.2: structures of different shapes can be passed together in one call. */
	C90_CHECK(total == 7 + 14 + 7 + 21 + 21 + 100 + 101 + 102 + 103);

	/* 6.3.2.2: a member of the value a call returns can be read directly. */
	C90_CHECK(make_small(3).second == 6);
	C90_CHECK(make_large(10).fourth == 13);
	C90_CHECK(make_mixed(2).real == 2.5);
	C90_CHECK(pass_tiny(tiny).letter == 'b');
}
