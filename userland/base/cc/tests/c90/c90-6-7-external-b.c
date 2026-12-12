/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: external definitions (second unit).
 *
 * Clauses: 6.7.1, 6.7.2.
 *
 * This unit has no main; the first unit uses what is defined here.
 */

/* A structure with the same members as the first unit's structure of the same tag. */
struct sample {
	int number;
	double real;
};

/* Objects with external linkage defined with initializers in this unit. */
int defined_in_second = 200;
int second_array[3] = { 11, 22, 33 };
struct sample second_sample = { 9, 2.5 };
double second_real = 0.5;

/* An object defined in the first unit, declared here to be read and shown through a function. */
extern int defined_here;

/* Adds two integers; defined in the old style, so its parameters get no prototype. */
int old_add(first, second)
int first;
int second;
{
	/* Reports the sum. */
	return first + second;
}

/* Multiplies a floating value by three; the parameter is a float in the old style and is passed as a double. */
double old_scale(factor)
float factor;
{
	/* Reports three times the parameter. */
	return factor * 3;
}

/* Reports a character given as an int; the parameter is a char in the old style and is passed as an int. */
int old_character(letter)
char letter;
{
	/* Reports the character as an int. */
	return letter;
}

/* Adds a long and an int. */
long old_long(first, second)
long first;
int second;
{
	/* Reports the sum. */
	return first + second;
}

/* Reads an element through a pointer. */
int old_pointer(pointer, index)
int *pointer;
int index;
{
	/* Reports the element. */
	return pointer[index];
}

/* A function with a void parameter list. */
int second_no_arguments(void)
{
	/* Reports a fixed value. */
	return 77;
}

/* Gives the address of the array defined in this unit. */
int *second_pointer_to_table(void)
{
	/* Reports the address of the array. */
	return second_array;
}

/* Reports the value of the object that the first unit defines. */
int second_reads_defined_here(void)
{
	/* Reports the object's value through its external linkage. */
	return defined_here;
}
