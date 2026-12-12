/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The gen-expr tool: writes a random C90 program free of undefined
 * behaviour from a seed, for the differential tests.  Usage: gen-expr SEED
 * [SIZE].  The random numbers are xorshift64* from the seed, never the
 * host's rand.
 *
 * The program has between 4 and 12 functions with up to ten parameters,
 * struct parameters and struct results, one variadic function, a
 * checksum that every function and the final state feed, and a main that
 * prints the checksum with one printf call.  It includes no header: it
 * declares printf itself and uses the compiler's builtin variable argument
 * list, so a front end that has no libc headers can run it.
 *
 * Undefined behaviour is kept out by construction:
 *
 * - every arithmetic operation is carried out in unsigned long and the
 *   result is converted to the operand type (a conversion to a signed
 *   type that does not hold the value is implementation-defined in C90,
 *   6.2.1.2, never undefined);
 * - a division or remainder goes through a guard function that turns a
 *   zero divisor into 1 and the divisor -1 into a negation (no overflow);
 * - a shift count is masked with 31 and the shifted value is unsigned;
 * - an array subscript is an unsigned value reduced modulo the length;
 * - every variable has an initializer and pointers only move inside the
 *   array they were initialized from;
 * - calls only reach functions defined earlier, and a loop runs a fixed
 *   small number of times, so every program ends.
 *
 * Floating point is not used.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"

/* The number of different scalar types of the generated programs. */
#define GX_TYPE_COUNT 7

/* The number of struct types the generated programs define. */
#define GX_STRUCT_TYPES 2

/* The largest number of members of a generated struct type. */
#define GX_MAX_MEMBERS 4

/* The largest number of parameters of a generated function. */
#define GX_MAX_PARAMS 10

/* The largest number of generated functions besides the variadic one. */
#define GX_MAX_FUNCTIONS 12

/* The smallest number of generated functions besides the variadic one. */
#define GX_MIN_FUNCTIONS 4

/* The room for scalar variables in one scope. */
#define GX_MAX_SCALARS 48

/* The room for arrays in one scope. */
#define GX_MAX_ARRAYS 8

/* The room for pointer variables in one scope. */
#define GX_MAX_POINTERS 4

/* The room for struct variables in one scope. */
#define GX_MAX_STRUCT_VARS 8

/* How many loop counters a function declares, which is how deep its loops may nest. */
#define GX_LOOP_COUNTERS 3

/* The mask applied to every shift count, which keeps it below the width of any unsigned long. */
#define GX_SHIFT_MASK 31

/* The most arguments a call of the variadic function passes after its count. */
#define GX_MAX_VARIADIC 8

/* The most calls a generated function makes outside loops, which keeps the run time small. */
#define GX_CALLS_PER_FUNCTION 2

/* The default expression depth when the command line gives none. */
#define GX_DEFAULT_SIZE 3

/* The largest expression depth, whatever the command line says. */
#define GX_MAX_SIZE 8

/*
 * The scalar types, in the order of the table gx_types.
 */
enum gx_type {
	GX_INT,
	GX_UINT,
	GX_LONG,
	GX_ULONG,
	GX_SHORT,
	GX_SCHAR,
	GX_UCHAR
};

/*
 * The shapes of expression node.
 *
 * Each shape is rendered in one fixed form; the forms are what keep the
 * program free of undefined behaviour (see the comment of the file).
 */
enum gx_kind {
	GX_CONSTANT,		/* an integer literal of the node's type */
	GX_VARIABLE,		/* a scalar variable */
	GX_ELEMENT,		/* an array element, the subscript reduced modulo the length */
	GX_POINTER_ELEMENT,	/* an element of the array a pointer variable points into */
	GX_MEMBER,		/* a member of a struct variable */
	GX_CAST,		/* a conversion of the left operand to the node's type */
	GX_ARITHMETIC,		/* + - * & | ^ in unsigned long */
	GX_DIVIDE,		/* / or % through a guard function */
	GX_SHIFT,		/* << or >> with a masked count */
	GX_NEGATE,		/* unary minus in unsigned long */
	GX_COMPLEMENT,		/* ~ in unsigned long */
	GX_COMPARE,		/* a comparison of two values converted to long */
	GX_LOGICAL,		/* && or || */
	GX_NOT,			/* ! */
	GX_CONDITIONAL,		/* ?: */
	GX_CALL,		/* a call of a generated function that returns a scalar */
	GX_CALL_MEMBER,		/* a member of the struct a generated function returns */
	GX_VARIADIC_CALL	/* a call of the variadic function */
};

/*
 * What is known about one scalar type: how it is spelled, how a literal of
 * it is suffixed, whether it is signed, and the range of the constants the
 * generator draws (always inside the type's range on every target).
 */
struct gx_type_info {
	const char *name;
	const char *suffix;
	int is_signed;
	long minimum;
	unsigned long maximum;
};

/*
 * One scalar variable of a scope.
 */
struct gx_scalar {
	char name[16];
	int type;
};

/*
 * One array of a scope, with its element type and element count.
 */
struct gx_array {
	char name[16];
	int type;
	unsigned long length;
};

/*
 * One pointer variable of a scope: the element type, and how many elements
 * lie from the position it points at to the end of its array.
 */
struct gx_pointer {
	char name[16];
	int type;
	unsigned long limit;
};

/*
 * One struct variable of a scope and the struct type it has.
 */
struct gx_struct_var {
	char name[16];
	int struct_type;
};

/*
 * One struct type of the program: how many members it has and their types.
 */
struct gx_struct_type {
	int member_count;
	int member_types[GX_MAX_MEMBERS];
};

/*
 * The names a function body may use: the globals, then the function's own
 * parameters and locals.  A scope is copied by assignment when a function
 * starts, so a function never sees another function's locals.
 */
struct gx_scope {
	struct gx_scalar scalars[GX_MAX_SCALARS];
	int scalar_count;
	struct gx_array arrays[GX_MAX_ARRAYS];
	int array_count;
	struct gx_pointer pointers[GX_MAX_POINTERS];
	int pointer_count;
	struct gx_struct_var structs[GX_MAX_STRUCT_VARS];
	int struct_count;
};

/*
 * One parameter of a generated function: a scalar of a scalar type, or a
 * struct of a struct type.
 */
struct gx_param {
	int is_struct;
	int type;
};

/*
 * The signature of one generated function.
 */
struct gx_function {
	char name[16];
	int returns_struct;
	int return_type;
	int param_count;
	struct gx_param params[GX_MAX_PARAMS];
};

/*
 * One node of an expression tree.
 *
 * The tree is built first and rendered afterwards, so that the tests of the
 * generator can look at what was generated.  The nodes live in the
 * generator's arena.
 */
struct gx_node {
	enum gx_kind kind;
	int type;
	int op;
	int negative;
	int masked;
	int member;
	int function;
	int arg_count;
	unsigned long value;
	unsigned long limit;
	char name[16];
	struct gx_node *left;
	struct gx_node *right;
	struct gx_node *third;
	struct gx_node *args[GX_MAX_PARAMS];
};

/*
 * The state of one program being generated.
 *
 * The program text is written into text as the generation goes; every
 * expression node made is also recorded in nodes (a vector of pointers) so
 * that a test can walk them all.
 */
struct gx_gen {
	uint64_t state;
	int size;
	struct zc_arena arena;
	struct zc_vec nodes;
	struct zc_buf text;
	struct gx_struct_type struct_types[GX_STRUCT_TYPES];
	struct gx_scope globals;
	struct gx_scope scope;
	struct gx_function functions[GX_MAX_FUNCTIONS];
	int function_count;
	int current_function;
	int loop_depth;
	int calls_left;
	int label_count;
	int local_count;
	int max_params;
	int struct_param_functions;
	int struct_result_functions;
};

/*
 * The scalar types of the generated programs.
 *
 * Procedure referenced: [C89D] 3.1.2.5 (types) and 3.1.3.2 (integer
 * constants, whose suffix chooses the type).  The ranges are the smallest
 * ones the standard promises (2.2.4.2), so a constant of the table never
 * leaves the range of its type on any target.
 */
static const struct gx_type_info gx_types[GX_TYPE_COUNT] = {
	{ "int", "", 1, -32767L, 32767UL },
	{ "unsigned int", "U", 0, 0L, 65535UL },
	{ "long", "L", 1, -2147483647L, 2147483647UL },
	{ "unsigned long", "UL", 0, 0L, 4294967295UL },
	{ "short", "", 1, -32767L, 32767UL },
	{ "signed char", "", 1, -127L, 127UL },
	{ "unsigned char", "", 0, 0L, 255UL }
};

/*
 * The operators of the arithmetic nodes.
 */
static const char gx_arithmetic_operators[] = "+-*&|^";

/*
 * The spellings of the comparison operators, indexed by a comparison node's op.
 */
static const char *const gx_compare_operators[] = { "<", "<=", ">", ">=", "==", "!=" };

/*
 * The lines of the helper functions every generated program starts with.
 *
 * mix folds a value into the checksum with wrapping unsigned arithmetic.
 * The four guards are the only places a division is written: the guard
 * replaces a zero divisor by 1, and the divisor -1 by a negation, which is
 * the one quotient of a signed division that could overflow.
 */
static const char *const gx_preamble[] = {
	"int printf(const char *, ...);\n",
	"static unsigned long checksum = 0UL;\n",
	"static void mix(unsigned long value)\n",
	"{\n",
	"\tchecksum = checksum * 1664525UL + 1013904223UL + value;\n",
	"}\n",
	"static long sdiv_guard(long a, long b)\n",
	"{\n",
	"\tif (b == 0L)\n",
	"\t\tb = 1L;\n",
	"\tif (b == -1L)\n",
	"\t\treturn (long)(0UL - (unsigned long)a);\n",
	"\treturn a / b;\n",
	"}\n",
	"static long smod_guard(long a, long b)\n",
	"{\n",
	"\tif (b == 0L)\n",
	"\t\tb = 1L;\n",
	"\tif (b == -1L)\n",
	"\t\treturn 0L;\n",
	"\treturn a % b;\n",
	"}\n",
	"static unsigned long udiv_guard(unsigned long a, unsigned long b)\n",
	"{\n",
	"\tif (b == 0UL)\n",
	"\t\tb = 1UL;\n",
	"\treturn a / b;\n",
	"}\n",
	"static unsigned long umod_guard(unsigned long a, unsigned long b)\n",
	"{\n",
	"\tif (b == 0UL)\n",
	"\t\tb = 1UL;\n",
	"\treturn a % b;\n",
	"}\n",
	"static long vsum(int count, ...)\n",
	"{\n",
	"\t__builtin_va_list ap;\n",
	"\tlong total;\n",
	"\tint i;\n",
	"\n",
	"\ttotal = 0L;\n",
	"\t__builtin_va_start(ap, count);\n",
	"\tfor (i = 0; i < count; i = i + 1)\n",
	"\t\ttotal = (long)((unsigned long)total + (unsigned long)__builtin_va_arg(ap, long));\n",
	"\t__builtin_va_end(ap);\n",
	"\treturn total;\n",
	"}\n"
};

static uint64_t gx_next(struct gx_gen *gen);
static unsigned long gx_below(struct gx_gen *gen, unsigned long limit);
static int gx_chance(struct gx_gen *gen, unsigned long percent);
static struct gx_node *gx_node_new(struct gx_gen *gen, enum gx_kind kind, int type);
static struct gx_node *gx_make_constant(struct gx_gen *gen, int type);
static struct gx_node *gx_make_leaf(struct gx_gen *gen, int depth, int type);
static struct gx_node *gx_make_expr(struct gx_gen *gen, int depth, int type);
static struct gx_node *gx_make_call(struct gx_gen *gen, int depth, int callee);
static struct gx_node *gx_make_variadic_call(struct gx_gen *gen, int depth);
static int gx_pick_scalar(struct gx_gen *gen, int type);
static int gx_pick_array(struct gx_gen *gen, int type);
static int gx_pick_pointer(struct gx_gen *gen, int type);
static int gx_pick_member(struct gx_gen *gen, int type, int *struct_index);
static int gx_pick_callee(struct gx_gen *gen, int want_struct);
static void gx_render_constant(struct gx_gen *gen, const struct gx_node *node);
static void gx_render(struct gx_gen *gen, const struct gx_node *node);
static void gx_render_subscript(struct gx_gen *gen, const struct gx_node *node);
static void gx_render_call(struct gx_gen *gen, const struct gx_node *node);
static void gx_indent(struct gx_gen *gen, int level);
static void gx_statement(struct gx_gen *gen, int level, int depth);
static void gx_statements(struct gx_gen *gen, int level, int depth, int count);
static void gx_assignment(struct gx_gen *gen, int level);
static void gx_if(struct gx_gen *gen, int level, int depth);
static void gx_for(struct gx_gen *gen, int level, int depth);
static void gx_while(struct gx_gen *gen, int level, int depth);
static void gx_switch(struct gx_gen *gen, int level, int depth);
static void gx_skip(struct gx_gen *gen, int level, int depth);
static void gx_struct_assignment(struct gx_gen *gen, int level);
static void gx_mix_statement(struct gx_gen *gen, int level);
static void gx_call_statement(struct gx_gen *gen, int level);
static void gx_define_types(struct gx_gen *gen);
static void gx_define_globals(struct gx_gen *gen);
static void gx_define_function(struct gx_gen *gen, int index);
static void gx_define_main(struct gx_gen *gen);
static void gx_name_function(struct gx_gen *gen, int index);
static void gx_param_list(struct gx_gen *gen, const struct gx_function *function);
static void gx_generate(struct gx_gen *gen, uint64_t seed, int size);
static void gx_free(struct gx_gen *gen);

/*
 * Writes the C program that SEED and SIZE describe to the standard output.
 *
 * The seed is a decimal number; size is the deepest expression the
 * program holds (1 to 8, 3 when left out).  The status is 0, or 2 for a
 * wrong command line.
 */
int
main(
	int argc,
	char **argv)
{
	struct gx_gen gen;
	unsigned long seed;
	unsigned long size;
	char *end;

	/* Refuses a command line that does not have a seed and at most a size. */
	if (argc < 2 || argc > 3) {
		fprintf(stderr, "usage: gen-expr SEED [SIZE]\n");
		return 2;
	}

	/* Reads the seed, which must be all decimal digits. */
	seed = strtoul(argv[1], &end, 10);
	if (argv[1][0] == '\0' || *end != '\0') {
		fprintf(stderr, "gen-expr: bad seed %s\n", argv[1]);
		return 2;
	}

	/* Reads the size when it was given, and takes the default otherwise. */
	size = GX_DEFAULT_SIZE;
	if (argc == 3) {
		size = strtoul(argv[2], &end, 10);
		if (argv[2][0] == '\0' || *end != '\0') {
			fprintf(stderr, "gen-expr: bad size %s\n", argv[2]);
			return 2;
		}
	}

	/* Keeps the size inside the range the generator supports. */
	if (size > GX_MAX_SIZE)
		size = GX_MAX_SIZE;

	/* Generates the program and writes it out. */
	gx_generate(&gen, (uint64_t)seed, (int)size);
	fwrite(gen.text.data, 1, gen.text.length, stdout);

	/* Releases what the generator holds. */
	gx_free(&gen);

	/* Succeeded: the program was written. */
	return 0;
}

/*
 * Reports the next value of the xorshift64* generator and advances it.
 *
 * Procedure referenced: Vigna, "An experimental exploration of Marsaglia's
 * xorshift generators, scrambled": x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
 * the result is x times 2685821657736338717 (0x2545f4914f6cdd1d).
 */
static uint64_t
gx_next(
	struct gx_gen *gen)
{
	uint64_t x;
	uint64_t multiplier;

	/* Advances the state with the three shift-xor steps. */
	x = gen->state;
	x = x ^ (x >> 12);
	x = x ^ (x << 25);
	x = x ^ (x >> 27);
	gen->state = x;

	/* Scrambles the state with the multiplication, which wraps. */
	multiplier = ((uint64_t)0x2545f491UL << 32) | (uint64_t)0x4f6cdd1dUL;

	/* Reports the scrambled value. */
	return x * multiplier;
}

/*
 * Reports a number from 0 up to but not including limit (limit at least 1).
 *
 * The high bits are used because they are the better mixed ones.
 */
static unsigned long
gx_below(
	struct gx_gen *gen,
	unsigned long limit)
{
	uint64_t value;

	/* Takes the high 32 bits of the next value. */
	value = gx_next(gen) >> 32;

	/* Reports the value reduced to the limit. */
	return (unsigned long)(value % (uint64_t)limit);
}

/*
 * Reports whether a draw falls inside a percentage: 1 about that often.
 */
static int
gx_chance(
	struct gx_gen *gen,
	unsigned long percent)
{
	unsigned long draw;

	/* Draws a number from 0 to 99. */
	draw = gx_below(gen, 100UL);

	/* Reports the draw's side of the percentage. */
	if (draw < percent)
		return 1;

	/* Reports a draw outside the percentage. */
	return 0;
}

/*
 * Makes a zero-filled expression node of a kind and type and records it.
 */
static struct gx_node *
gx_node_new(
	struct gx_gen *gen,
	enum gx_kind kind,
	int type)
{
	struct gx_node *node;
	struct gx_node **slot;

	/* Takes the node from the arena, which zero-fills it. */
	node = zc_arena_alloc(&gen->arena, sizeof(*node), 8);
	node->kind = kind;
	node->type = type;

	/* Records the node so a test can walk every node made. */
	slot = zc_vec_push(&gen->nodes);
	*slot = node;

	/* Reports the new node. */
	return node;
}

/*
 * Makes a constant of a scalar type with a value inside the type's range.
 *
 * Small values are the most likely, so that comparisons and shifts see
 * interesting values, and large ones up to the range's end are also drawn.
 */
static struct gx_node *
gx_make_constant(
	struct gx_gen *gen,
	int type)
{
	const struct gx_type_info *info;
	struct gx_node *node;
	unsigned long limit;
	unsigned long magnitude;
	unsigned long size_class;
	int lucky;

	/* Makes the node and decides whether a signed constant is negative. */
	info = &gx_types[type];
	node = gx_node_new(gen, GX_CONSTANT, type);
	if (info->is_signed) {
		lucky = gx_chance(gen, 30UL);
		if (lucky)
			node->negative = 1;
	}

	/* Finds the largest magnitude the type allows with this sign. */
	limit = info->maximum;
	if (node->negative)
		limit = (unsigned long)(0L - info->minimum);

	/* Draws the magnitude: mostly small, sometimes of any size the range allows. */
	size_class = gx_below(gen, 4UL);
	if (size_class < 2UL) {
		magnitude = gx_below(gen, 10UL);
	} else if (size_class == 2UL) {
		magnitude = gx_below(gen, 1000UL);
	} else {
		magnitude = (unsigned long)(gx_next(gen) >> 32);
	}

	/* Brings the magnitude into the range without arithmetic that could wrap. */
	if (magnitude > limit)
		magnitude = magnitude % (limit + 1UL);

	/* Records the magnitude, and makes zero positive. */
	node->value = magnitude;
	if (magnitude == 0UL)
		node->negative = 0;

	/* Reports the constant. */
	return node;
}

/*
 * Reports the index of a random scalar variable of the type in the scope, or -1.
 */
static int
gx_pick_scalar(
	struct gx_gen *gen,
	int type)
{
	int i;
	int matches;
	int chosen;
	int result;

	/* Counts the variables of the type. */
	matches = 0;
	for (i = 0; i < gen->scope.scalar_count; i++) {
		if (gen->scope.scalars[i].type == type)
			matches++;
	}

	/* Reports that there is none. */
	if (matches == 0)
		return -1;

	/* Chooses one of the matches at random and finds it. */
	chosen = (int)gx_below(gen, (unsigned long)matches);
	result = -1;
	for (i = 0; i < gen->scope.scalar_count; i++) {
		if (gen->scope.scalars[i].type == type) {
			if (chosen == 0)
				result = i;
			chosen--;
		}
	}

	/* Reports the chosen variable. */
	return result;
}

/*
 * Reports the index of a random array of the element type in the scope, or -1.
 */
static int
gx_pick_array(
	struct gx_gen *gen,
	int type)
{
	int i;
	int matches;
	int chosen;
	int result;

	/* Counts the arrays of the type. */
	matches = 0;
	for (i = 0; i < gen->scope.array_count; i++) {
		if (gen->scope.arrays[i].type == type)
			matches++;
	}

	/* Reports that there is none. */
	if (matches == 0)
		return -1;

	/* Chooses one of the matches at random and finds it. */
	chosen = (int)gx_below(gen, (unsigned long)matches);
	result = -1;
	for (i = 0; i < gen->scope.array_count; i++) {
		if (gen->scope.arrays[i].type == type) {
			if (chosen == 0)
				result = i;
			chosen--;
		}
	}

	/* Reports the chosen array. */
	return result;
}

/*
 * Reports the index of a random pointer variable of the element type in the scope, or -1.
 */
static int
gx_pick_pointer(
	struct gx_gen *gen,
	int type)
{
	int i;
	int matches;
	int chosen;
	int result;

	/* Counts the pointers of the type. */
	matches = 0;
	for (i = 0; i < gen->scope.pointer_count; i++) {
		if (gen->scope.pointers[i].type == type)
			matches++;
	}

	/* Reports that there is none. */
	if (matches == 0)
		return -1;

	/* Chooses one of the matches at random and finds it. */
	chosen = (int)gx_below(gen, (unsigned long)matches);
	result = -1;
	for (i = 0; i < gen->scope.pointer_count; i++) {
		if (gen->scope.pointers[i].type == type) {
			if (chosen == 0)
				result = i;
			chosen--;
		}
	}

	/* Reports the chosen pointer. */
	return result;
}

/*
 * Reports the index of a struct variable in the scope that has a member of
 * the type, with the member's number in *member, or -1.
 *
 * It starts at a random struct variable and takes the first that fits, so
 * every variable that has such a member can be chosen.
 */
static int
gx_pick_member(
	struct gx_gen *gen,
	int type,
	int *member)
{
	int start;
	int step;
	int index;
	int j;
	const struct gx_struct_type *struct_type;

	/* Reports that there is no struct variable. */
	if (gen->scope.struct_count == 0)
		return -1;

	/* Walks the struct variables from a random one, looking for a member of the type. */
	start = (int)gx_below(gen, (unsigned long)gen->scope.struct_count);
	for (step = 0; step < gen->scope.struct_count; step++) {
		index = (start + step) % gen->scope.struct_count;
		struct_type = &gen->struct_types[gen->scope.structs[index].struct_type];
		for (j = 0; j < struct_type->member_count; j++) {
			if (struct_type->member_types[j] == type) {
				*member = j;
				return index;
			}
		}
	}

	/* Reports that no struct variable has a member of the type. */
	return -1;
}

/*
 * Reports a random earlier function that returns a struct (want_struct 1)
 * or a scalar (0), or -1 when there is none or a call is not allowed here.
 *
 * A call is allowed outside loops only, and only a few times in a function,
 * so a program's run time stays small.  Every call is a whole statement or
 * the whole right side of an assignment, because a call may change globals
 * and the order it runs in among the other operands of an expression is not
 * specified.
 */
static int
gx_pick_callee(
	struct gx_gen *gen,
	int want_struct)
{
	int i;
	int matches;
	int chosen;
	int result;

	/* Refuses a call inside a loop or after the function's budget of calls. */
	if (gen->loop_depth > 0 || gen->calls_left <= 0)
		return -1;

	/* Counts the earlier functions of the wanted kind of result. */
	matches = 0;
	for (i = 0; i < gen->current_function; i++) {
		if (gen->functions[i].returns_struct == want_struct)
			matches++;
	}
	if (matches == 0)
		return -1;

	/* Chooses one of the matches at random and finds it. */
	chosen = (int)gx_below(gen, (unsigned long)matches);
	result = -1;
	for (i = 0; i < gen->current_function; i++) {
		if (gen->functions[i].returns_struct == want_struct) {
			if (chosen == 0)
				result = i;
			chosen--;
		}
	}

	/* Reports the chosen function. */
	return result;
}

/*
 * Makes an expression of a scalar type that is a single name or constant:
 * a variable, an array or pointer element, a struct member, or a constant.
 *
 * An element's subscript is a full expression of the depth below, or a
 * constant at depth 0, so leaves cannot recurse without end.
 */
static struct gx_node *
gx_make_leaf(
	struct gx_gen *gen,
	int depth,
	int type)
{
	struct gx_node *node;
	unsigned long choice;
	int index;
	int member;

	/* Draws which kind of leaf to try first. */
	choice = gx_below(gen, 100UL);

	/* Tries a scalar variable of the type. */
	if (choice < 40UL) {
		index = gx_pick_scalar(gen, type);
		if (index >= 0) {
			node = gx_node_new(gen, GX_VARIABLE, type);
			strcpy(node->name, gen->scope.scalars[index].name);
			return node;
		}
	}

	/* Tries an array element of the type. */
	if (choice >= 40UL && choice < 58UL) {
		index = gx_pick_array(gen, type);
		if (index >= 0) {
			node = gx_node_new(gen, GX_ELEMENT, type);
			strcpy(node->name, gen->scope.arrays[index].name);
			node->limit = gen->scope.arrays[index].length;
			if (depth > 0) {
				node->left = gx_make_expr(gen, depth - 1, (int)gx_below(gen, GX_TYPE_COUNT));
			} else {
				node->left = gx_make_constant(gen, GX_UINT);
			}
			return node;
		}
	}

	/* Tries a struct member of the type. */
	if (choice >= 58UL && choice < 74UL) {
		index = gx_pick_member(gen, type, &member);
		if (index >= 0) {
			node = gx_node_new(gen, GX_MEMBER, type);
			strcpy(node->name, gen->scope.structs[index].name);
			node->member = member;
			return node;
		}
	}

	/* Tries an element of the array a pointer variable points into. */
	if (choice >= 74UL && choice < 84UL) {
		index = gx_pick_pointer(gen, type);
		if (index >= 0) {
			node = gx_node_new(gen, GX_POINTER_ELEMENT, type);
			strcpy(node->name, gen->scope.pointers[index].name);
			node->limit = gen->scope.pointers[index].limit;
			if (depth > 0) {
				node->left = gx_make_expr(gen, depth - 1, (int)gx_below(gen, GX_TYPE_COUNT));
			} else {
				node->left = gx_make_constant(gen, GX_UINT);
			}
			return node;
		}
	}

	/* Falls back to a constant when the drawn kind has nothing of the type. */
	node = gx_make_constant(gen, type);

	/* Reports the constant. */
	return node;
}

/*
 * Makes the arguments and the node of a call of the generated function
 * callee.  A function that returns a scalar gives a node of that type; one
 * that returns a struct gives a node that names a random member of the
 * result, of that member's type.
 */
static struct gx_node *
gx_make_call(
	struct gx_gen *gen,
	int depth,
	int callee)
{
	const struct gx_function *function;
	struct gx_node *node;
	struct gx_node *argument;
	int i;
	int index;
	unsigned long member;

	/* Makes the node of the shape the function's result needs. */
	function = &gen->functions[callee];
	if (function->returns_struct) {
		member = gx_below(gen, (unsigned long)gen->struct_types[function->return_type].member_count);
		node = gx_node_new(gen, GX_CALL_MEMBER, gen->struct_types[function->return_type].member_types[member]);
		node->member = (int)member;
	} else {
		node = gx_node_new(gen, GX_CALL, function->return_type);
	}
	node->function = callee;
	node->arg_count = function->param_count;

	/* Spends one of the function's calls. */
	gen->calls_left--;

	/* Makes each argument: an expression of the parameter's type, or a struct variable of its struct type. */
	for (i = 0; i < function->param_count; i++) {
		if (function->params[i].is_struct) {
			/* Names a struct variable of the parameter's struct type; the globals always have one. */
			argument = gx_node_new(gen, GX_VARIABLE, -1);
			for (index = 0; index < gen->scope.struct_count; index++) {
				if (gen->scope.structs[index].struct_type == function->params[i].type)
					strcpy(argument->name, gen->scope.structs[index].name);
			}
		} else {
			argument = gx_make_expr(gen, depth, function->params[i].type);
		}
		node->args[i] = argument;
	}

	/* Reports the call. */
	return node;
}

/*
 * Makes a call of the variadic function with one to eight long arguments.
 */
static struct gx_node *
gx_make_variadic_call(
	struct gx_gen *gen,
	int depth)
{
	struct gx_node *node;
	int i;

	/* Makes the node and draws how many arguments follow the count. */
	node = gx_node_new(gen, GX_VARIADIC_CALL, GX_LONG);
	node->arg_count = 1 + (int)gx_below(gen, GX_MAX_VARIADIC);

	/* Makes each argument a long expression, exactly the type vsum reads. */
	for (i = 0; i < node->arg_count; i++)
		node->args[i] = gx_make_expr(gen, depth, GX_LONG);

	/* Reports the call. */
	return node;
}

/*
 * Makes an expression tree of a scalar type, at most depth levels deep.
 *
 * Every node has the exact type asked for; a value of another type is
 * brought over with an explicit cast node.  The tree only reads variables
 * and the variadic function, so no operand's value depends on the order the
 * operands are evaluated in.
 */
static struct gx_node *
gx_make_expr(
	struct gx_gen *gen,
	int depth,
	int type)
{
	struct gx_node *node;
	struct gx_node *inner;
	unsigned long choice;
	unsigned long sub;
	int other;
	int lucky;

	/* Makes a leaf when the depth is used up. */
	if (depth <= 0) {
		node = gx_make_leaf(gen, 0, type);
		return node;
	}

	/* Draws which kind of node to make. */
	choice = gx_below(gen, 100UL);

	/* Makes an arithmetic node: + - * & | ^ on two operands of the type. */
	if (choice < 30UL) {
		node = gx_node_new(gen, GX_ARITHMETIC, type);
		node->op = gx_arithmetic_operators[gx_below(gen, sizeof(gx_arithmetic_operators) - 1)];
		node->left = gx_make_expr(gen, depth - 1, type);
		node->right = gx_make_expr(gen, depth - 1, type);
		return node;
	}

	/* Makes a division or remainder node, and never lets the divisor be a zero constant. */
	if (choice < 38UL) {
		node = gx_node_new(gen, GX_DIVIDE, type);
		node->op = '/';
		lucky = gx_chance(gen, 40UL);
		if (lucky)
			node->op = '%';
		node->left = gx_make_expr(gen, depth - 1, type);
		node->right = gx_make_expr(gen, depth - 1, type);
		if (node->right->kind == GX_CONSTANT && node->right->value == 0UL)
			node->right->value = 1UL;
		return node;
	}

	/* Makes a shift node whose count is masked when it is rendered. */
	if (choice < 46UL) {
		node = gx_node_new(gen, GX_SHIFT, type);
		node->op = '<';
		lucky = gx_chance(gen, 50UL);
		if (lucky)
			node->op = '>';
		node->masked = 1;
		node->left = gx_make_expr(gen, depth - 1, type);
		node->right = gx_make_expr(gen, depth - 1, (int)gx_below(gen, GX_TYPE_COUNT));
		return node;
	}

	/* Makes a negation or a complement. */
	if (choice < 53UL) {
		node = gx_node_new(gen, GX_NEGATE, type);
		lucky = gx_chance(gen, 50UL);
		if (lucky)
			node->kind = GX_COMPLEMENT;
		node->left = gx_make_expr(gen, depth - 1, type);
		return node;
	}

	/* Makes a comparison, a logical operation or a negation of truth, which have type int, converted when another type is wanted. */
	if (choice < 67UL) {
		sub = gx_below(gen, 100UL);
		if (sub < 60UL) {
			inner = gx_node_new(gen, GX_COMPARE, GX_INT);
			inner->op = (int)gx_below(gen, 6UL);
			other = (int)gx_below(gen, GX_TYPE_COUNT);
			inner->left = gx_make_expr(gen, depth - 1, other);
			inner->right = gx_make_expr(gen, depth - 1, other);
		} else if (sub < 85UL) {
			inner = gx_node_new(gen, GX_LOGICAL, GX_INT);
			inner->op = '&';
			lucky = gx_chance(gen, 50UL);
			if (lucky)
				inner->op = '|';
			inner->left = gx_make_expr(gen, depth - 1, (int)gx_below(gen, GX_TYPE_COUNT));
			inner->right = gx_make_expr(gen, depth - 1, (int)gx_below(gen, GX_TYPE_COUNT));
		} else {
			inner = gx_node_new(gen, GX_NOT, GX_INT);
			inner->left = gx_make_expr(gen, depth - 1, (int)gx_below(gen, GX_TYPE_COUNT));
		}
		if (type == GX_INT)
			return inner;
		node = gx_node_new(gen, GX_CAST, type);
		node->left = inner;
		return node;
	}

	/* Makes a conditional expression. */
	if (choice < 75UL) {
		node = gx_node_new(gen, GX_CONDITIONAL, type);
		node->third = gx_make_expr(gen, depth - 1, (int)gx_below(gen, GX_TYPE_COUNT));
		node->left = gx_make_expr(gen, depth - 1, type);
		node->right = gx_make_expr(gen, depth - 1, type);
		return node;
	}

	/* Makes a conversion from an expression of another type. */
	if (choice < 83UL) {
		node = gx_node_new(gen, GX_CAST, type);
		other = (int)gx_below(gen, GX_TYPE_COUNT);
		node->left = gx_make_expr(gen, depth - 1, other);
		return node;
	}

	/*
	 * Makes a call of the variadic function, which reads and writes no
	 * variable, so its place in an expression cannot change a result.
	 * Calls of the other functions are made only as whole statements.
	 */
	if (choice < 91UL) {
		inner = gx_make_variadic_call(gen, depth - 1);
		if (type == GX_LONG)
			return inner;
		node = gx_node_new(gen, GX_CAST, type);
		node->left = inner;
		return node;
	}

	/* Makes a leaf when the drawn kind could not be made. */
	node = gx_make_leaf(gen, depth, type);

	/* Reports the leaf. */
	return node;
}

/*
 * Writes a constant node: a parenthesized literal with the type's suffix,
 * and a cast in front of it for the types narrower than int.
 */
static void
gx_render_constant(
	struct gx_gen *gen,
	const struct gx_node *node)
{
	const struct gx_type_info *info;
	const char *sign;

	/* Chooses the sign and the type's description. */
	info = &gx_types[node->type];
	sign = "";
	if (node->negative)
		sign = "-";

	/* Writes the narrow types with a cast, and the others as a plain literal. */
	if (node->type == GX_SHORT || node->type == GX_SCHAR || node->type == GX_UCHAR) {
		zc_buf_printf(&gen->text, "((%s)(%s%lu))", info->name, sign, node->value);
	} else {
		zc_buf_printf(&gen->text, "(%s%lu%s)", sign, node->value, info->suffix);
	}
}

/*
 * Writes the subscript form of an element node: its index expression as an
 * unsigned long reduced modulo the array's length.
 */
static void
gx_render_subscript(
	struct gx_gen *gen,
	const struct gx_node *node)
{
	/* Writes the index, converted to unsigned long, and the reduction. */
	zc_buf_puts(&gen->text, "[((unsigned long)(");
	gx_render(gen, node->left);
	zc_buf_printf(&gen->text, ") %% %luUL)]", node->limit);
}

/*
 * Writes the call of a generated function: its name and arguments.
 */
static void
gx_render_call(
	struct gx_gen *gen,
	const struct gx_node *node)
{
	int i;

	/* Writes the function's name and the opening parenthesis. */
	zc_buf_printf(&gen->text, "%s(", gen->functions[node->function].name);

	/* Writes the arguments, separated by commas. */
	for (i = 0; i < node->arg_count; i++) {
		if (i > 0)
			zc_buf_puts(&gen->text, ", ");
		gx_render(gen, node->args[i]);
	}

	/* Writes the closing parenthesis. */
	zc_buf_puts(&gen->text, ")");
}

/*
 * Writes an expression tree as C text, in the fixed form of its node kinds.
 */
static void
gx_render(
	struct gx_gen *gen,
	const struct gx_node *node)
{
	const struct gx_type_info *info;
	const char *guard;
	int i;

	/* Looks up the type's spelling; a struct argument has no scalar type. */
	info = &gx_types[GX_INT];
	if (node->type >= 0)
		info = &gx_types[node->type];

	/* Writes the node in the form of its kind. */
	switch (node->kind) {
	case GX_CONSTANT:
		gx_render_constant(gen, node);
		break;
	case GX_VARIABLE:
		zc_buf_puts(&gen->text, node->name);
		break;
	case GX_ELEMENT:
	case GX_POINTER_ELEMENT:
		zc_buf_puts(&gen->text, node->name);
		gx_render_subscript(gen, node);
		break;
	case GX_MEMBER:
		zc_buf_printf(&gen->text, "%s.m%d", node->name, node->member);
		break;
	case GX_CAST:
		zc_buf_printf(&gen->text, "((%s)(", info->name);
		gx_render(gen, node->left);
		zc_buf_puts(&gen->text, "))");
		break;
	case GX_ARITHMETIC:
		zc_buf_printf(&gen->text, "((%s)((unsigned long)(", info->name);
		gx_render(gen, node->left);
		zc_buf_printf(&gen->text, ") %c (unsigned long)(", node->op);
		gx_render(gen, node->right);
		zc_buf_puts(&gen->text, ")))");
		break;
	case GX_DIVIDE:
		/* Chooses the guard by the sign of the type and the operator. */
		if (info->is_signed) {
			guard = "sdiv_guard";
			if (node->op == '%')
				guard = "smod_guard";
			zc_buf_printf(&gen->text, "((%s)(%s((long)(", info->name, guard);
			gx_render(gen, node->left);
			zc_buf_puts(&gen->text, "), (long)(");
		} else {
			guard = "udiv_guard";
			if (node->op == '%')
				guard = "umod_guard";
			zc_buf_printf(&gen->text, "((%s)(%s((unsigned long)(", info->name, guard);
			gx_render(gen, node->left);
			zc_buf_puts(&gen->text, "), (unsigned long)(");
		}
		gx_render(gen, node->right);
		zc_buf_puts(&gen->text, "))))");
		break;
	case GX_SHIFT:
		zc_buf_printf(&gen->text, "((%s)((unsigned long)(", info->name);
		gx_render(gen, node->left);
		if (node->op == '<') {
			zc_buf_puts(&gen->text, ") << ((unsigned long)(");
		} else {
			zc_buf_puts(&gen->text, ") >> ((unsigned long)(");
		}
		gx_render(gen, node->right);
		zc_buf_printf(&gen->text, ") & %dUL)))", GX_SHIFT_MASK);
		break;
	case GX_NEGATE:
		zc_buf_printf(&gen->text, "((%s)(0UL - (unsigned long)(", info->name);
		gx_render(gen, node->left);
		zc_buf_puts(&gen->text, ")))");
		break;
	case GX_COMPLEMENT:
		zc_buf_printf(&gen->text, "((%s)(~(unsigned long)(", info->name);
		gx_render(gen, node->left);
		zc_buf_puts(&gen->text, ")))");
		break;
	case GX_COMPARE:
		zc_buf_puts(&gen->text, "((long)(");
		gx_render(gen, node->left);
		zc_buf_printf(&gen->text, ") %s (long)(", gx_compare_operators[node->op]);
		gx_render(gen, node->right);
		zc_buf_puts(&gen->text, "))");
		break;
	case GX_LOGICAL:
		zc_buf_puts(&gen->text, "(((");
		gx_render(gen, node->left);
		if (node->op == '&') {
			zc_buf_puts(&gen->text, ") != 0) && ((");
		} else {
			zc_buf_puts(&gen->text, ") != 0) || ((");
		}
		gx_render(gen, node->right);
		zc_buf_puts(&gen->text, ") != 0))");
		break;
	case GX_NOT:
		zc_buf_puts(&gen->text, "(!(");
		gx_render(gen, node->left);
		zc_buf_puts(&gen->text, "))");
		break;
	case GX_CONDITIONAL:
		zc_buf_puts(&gen->text, "(((");
		gx_render(gen, node->third);
		zc_buf_printf(&gen->text, ") != 0) ? ((%s)(", info->name);
		gx_render(gen, node->left);
		zc_buf_printf(&gen->text, ")) : ((%s)(", info->name);
		gx_render(gen, node->right);
		zc_buf_puts(&gen->text, ")))");
		break;
	case GX_CALL:
		gx_render_call(gen, node);
		break;
	case GX_CALL_MEMBER:
		gx_render_call(gen, node);
		zc_buf_printf(&gen->text, ".m%d", node->member);
		break;
	case GX_VARIADIC_CALL:
		zc_buf_printf(&gen->text, "vsum(%d", node->arg_count);
		for (i = 0; i < node->arg_count; i++) {
			zc_buf_puts(&gen->text, ", ");
			gx_render(gen, node->args[i]);
		}
		zc_buf_puts(&gen->text, ")");
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "unknown expression node kind");
		break;
	}
}

/*
 * Writes level tab characters, the indentation of one line.
 */
static void
gx_indent(
	struct gx_gen *gen,
	int level)
{
	int i;

	/* Writes one tab for each level. */
	for (i = 0; i < level; i++)
		zc_buf_putc(&gen->text, '\t');
}

/*
 * Writes an assignment of a random expression to a random variable, array
 * element, struct member or pointer element of the scope.
 */
static void
gx_assignment(
	struct gx_gen *gen,
	int level)
{
	struct gx_node *target;
	struct gx_node *value;
	unsigned long choice;
	int index;
	int member;
	int type;

	/* Chooses the kind of target; a scalar variable when the kind has no entity. */
	choice = gx_below(gen, 100UL);
	target = NULL;

	/* Targets an array element when the scope has an array. */
	if (choice >= 45UL && choice < 65UL && gen->scope.array_count > 0) {
		index = (int)gx_below(gen, (unsigned long)gen->scope.array_count);
		type = gen->scope.arrays[index].type;
		target = gx_node_new(gen, GX_ELEMENT, type);
		strcpy(target->name, gen->scope.arrays[index].name);
		target->limit = gen->scope.arrays[index].length;
		target->left = gx_make_expr(gen, gen->size - 1, (int)gx_below(gen, GX_TYPE_COUNT));
	}

	/* Targets a struct member when the scope has a struct variable. */
	if (target == NULL && choice >= 65UL && choice < 85UL && gen->scope.struct_count > 0) {
		index = (int)gx_below(gen, (unsigned long)gen->scope.struct_count);
		member = (int)gx_below(gen, (unsigned long)gen->struct_types[gen->scope.structs[index].struct_type].member_count);
		type = gen->struct_types[gen->scope.structs[index].struct_type].member_types[member];
		target = gx_node_new(gen, GX_MEMBER, type);
		strcpy(target->name, gen->scope.structs[index].name);
		target->member = member;
	}

	/* Targets a pointer element when the scope has a pointer variable. */
	if (target == NULL && choice >= 85UL && gen->scope.pointer_count > 0) {
		index = (int)gx_below(gen, (unsigned long)gen->scope.pointer_count);
		type = gen->scope.pointers[index].type;
		target = gx_node_new(gen, GX_POINTER_ELEMENT, type);
		strcpy(target->name, gen->scope.pointers[index].name);
		target->limit = gen->scope.pointers[index].limit;
		target->left = gx_make_expr(gen, gen->size - 1, (int)gx_below(gen, GX_TYPE_COUNT));
	}

	/* Targets a scalar variable otherwise. */
	if (target == NULL) {
		index = (int)gx_below(gen, (unsigned long)gen->scope.scalar_count);
		type = gen->scope.scalars[index].type;
		target = gx_node_new(gen, GX_VARIABLE, type);
		strcpy(target->name, gen->scope.scalars[index].name);
	}

	/* Makes the value of the target's type and writes the statement. */
	value = gx_make_expr(gen, gen->size, type);
	gx_indent(gen, level);
	gx_render(gen, target);
	zc_buf_puts(&gen->text, " = ");
	gx_render(gen, value);
	zc_buf_puts(&gen->text, ";\n");
}

/*
 * Writes a statement that folds a random expression into the checksum.
 */
static void
gx_mix_statement(
	struct gx_gen *gen,
	int level)
{
	struct gx_node *value;

	/* Makes an expression of a random type and writes the call of mix. */
	value = gx_make_expr(gen, gen->size, (int)gx_below(gen, GX_TYPE_COUNT));
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "mix((unsigned long)(");
	gx_render(gen, value);
	zc_buf_puts(&gen->text, "));\n");
}

/*
 * Writes the assignment of a call result to a struct variable of the
 * result's struct type, or a mix statement when no earlier function
 * returns a struct that a variable of the scope can hold.
 */
static void
gx_struct_assignment(
	struct gx_gen *gen,
	int level)
{
	struct gx_node *call;
	int callee;
	int index;
	int found;

	/* Looks for an earlier function that returns a struct. */
	callee = gx_pick_callee(gen, 1);
	if (callee < 0) {
		gx_mix_statement(gen, level);
		return;
	}

	/* Looks for a struct variable of the returned struct type. */
	found = -1;
	for (index = 0; index < gen->scope.struct_count; index++) {
		if (gen->scope.structs[index].struct_type == gen->functions[callee].return_type)
			found = index;
	}
	if (found < 0) {
		gx_mix_statement(gen, level);
		return;
	}

	/* Makes the call and writes it as the whole right side of the assignment; the member node's member is not written. */
	call = gx_make_call(gen, gen->size - 1, callee);
	gx_indent(gen, level);
	zc_buf_printf(&gen->text, "%s = ", gen->scope.structs[found].name);
	gx_render_call(gen, call);
	zc_buf_puts(&gen->text, ";\n");
}

/*
 * Writes an if statement with an optional else, each arm a few statements.
 */
static void
gx_if(
	struct gx_gen *gen,
	int level,
	int depth)
{
	struct gx_node *condition;
	int lucky;

	/* Writes the condition as a test against zero. */
	condition = gx_make_expr(gen, gen->size, (int)gx_below(gen, GX_TYPE_COUNT));
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "if ((");
	gx_render(gen, condition);
	zc_buf_puts(&gen->text, ") != 0) {\n");

	/* Writes the then arm. */
	gx_statements(gen, level + 1, depth - 1, 1 + (int)gx_below(gen, 3UL));

	/* Writes the else arm half of the time. */
	lucky = gx_chance(gen, 50UL);
	if (lucky) {
		gx_indent(gen, level);
		zc_buf_puts(&gen->text, "} else {\n");
		gx_statements(gen, level + 1, depth - 1, 1 + (int)gx_below(gen, 3UL));
	}

	/* Closes the statement. */
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "}\n");
}

/*
 * Writes a for loop that runs two to five times on a counter of its own.
 */
static void
gx_for(
	struct gx_gen *gen,
	int level,
	int depth)
{
	int counter;
	unsigned long count;

	/* Takes the counter of this nesting level and draws the number of rounds. */
	counter = gen->loop_depth;
	count = 2UL + gx_below(gen, 4UL);

	/* Writes the loop header. */
	gx_indent(gen, level);
	zc_buf_printf(&gen->text, "for (c%d = 0U; c%d < %luU; c%d = c%d + 1U) {\n", counter, counter, count, counter, counter);

	/* Writes the body one nesting level deeper, where calls are not allowed. */
	gen->loop_depth++;
	gx_statements(gen, level + 1, depth - 1, 1 + (int)gx_below(gen, 3UL));
	gen->loop_depth--;

	/* Closes the loop. */
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "}\n");
}

/*
 * Writes a while loop that runs two to five times; the counter is
 * advanced as the first statement of the body.
 */
static void
gx_while(
	struct gx_gen *gen,
	int level,
	int depth)
{
	int counter;
	unsigned long count;

	/* Takes the counter of this nesting level and draws the number of rounds. */
	counter = gen->loop_depth;
	count = 2UL + gx_below(gen, 4UL);

	/* Writes the counter's reset and the loop header. */
	gx_indent(gen, level);
	zc_buf_printf(&gen->text, "c%d = 0U;\n", counter);
	gx_indent(gen, level);
	zc_buf_printf(&gen->text, "while (c%d < %luU) {\n", counter, count);

	/* Writes the counter's advance, then the body one nesting level deeper. */
	gx_indent(gen, level + 1);
	zc_buf_printf(&gen->text, "c%d = c%d + 1U;\n", counter, counter);
	gen->loop_depth++;
	gx_statements(gen, level + 1, depth - 1, 1 + (int)gx_below(gen, 3UL));
	gen->loop_depth--;

	/* Closes the loop. */
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "}\n");
}

/*
 * Writes a switch with three to eight cases and a default, some of them
 * falling through to the next.
 *
 * The selector is reduced modulo the number of cases, so every case and
 * the default are reachable in principle.  Case 0 always falls through.
 */
static void
gx_switch(
	struct gx_gen *gen,
	int level,
	int depth)
{
	struct gx_node *selector;
	unsigned long cases;
	unsigned long i;
	int fall;
	int lucky;

	/* Writes the switch header with the reduced selector. */
	cases = 3UL + gx_below(gen, 6UL);
	selector = gx_make_expr(gen, gen->size, (int)gx_below(gen, GX_TYPE_COUNT));
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "switch ((int)((unsigned long)(");
	gx_render(gen, selector);
	zc_buf_printf(&gen->text, ") %% %luUL)) {\n", cases);

	/* Writes each case: a label, one statement, and a break unless it falls through. */
	for (i = 0; i < cases; i++) {
		gx_indent(gen, level);
		zc_buf_printf(&gen->text, "case %lu:\n", i);
		gx_statements(gen, level + 1, depth - 1, 1);
		fall = 0;
		if (i == 0UL) {
			fall = 1;
		} else if (i + 1UL < cases) {
			lucky = gx_chance(gen, 30UL);
			if (lucky)
				fall = 1;
		}
		if (!fall) {
			gx_indent(gen, level + 1);
			zc_buf_puts(&gen->text, "break;\n");
		}
	}

	/* Writes the default and closes the switch. */
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "default:\n");
	gx_statements(gen, level + 1, depth - 1, 1);
	gx_indent(gen, level + 1);
	zc_buf_puts(&gen->text, "break;\n");
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "}\n");
}

/*
 * Writes a block that a forward goto may skip: the goto, a few statements
 * and the label the goto names.  The goto never leaves a loop or a block.
 */
static void
gx_skip(
	struct gx_gen *gen,
	int level,
	int depth)
{
	struct gx_node *condition;
	int label;

	/* Takes the next label of the function. */
	label = gen->label_count;
	gen->label_count++;

	/* Writes the block's opening and the conditional goto. */
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "{\n");
	condition = gx_make_expr(gen, gen->size, (int)gx_below(gen, GX_TYPE_COUNT));
	gx_indent(gen, level + 1);
	zc_buf_puts(&gen->text, "if ((");
	gx_render(gen, condition);
	zc_buf_printf(&gen->text, ") != 0)\n");
	gx_indent(gen, level + 2);
	zc_buf_printf(&gen->text, "goto L%d;\n", label);

	/* Writes the statements the goto may skip, then the label. */
	gx_statements(gen, level + 1, depth - 1, 1 + (int)gx_below(gen, 3UL));
	zc_buf_printf(&gen->text, "L%d:\n", label);
	gx_indent(gen, level + 1);
	zc_buf_puts(&gen->text, ";\n");

	/* Closes the block. */
	gx_indent(gen, level);
	zc_buf_puts(&gen->text, "}\n");
}

/*
 * Writes a statement that calls an earlier function: its scalar result
 * folded into the checksum or assigned to a scalar variable, a member of its
 * struct result folded into the checksum, or its struct result assigned to a
 * struct variable.  A statement that mixes a value in is written instead
 * when no call is allowed here.
 */
static void
gx_call_statement(
	struct gx_gen *gen,
	int level)
{
	struct gx_node *call;
	struct gx_node *converted;
	unsigned long choice;
	int callee;
	int index;

	/* Draws the form of the statement. */
	choice = gx_below(gen, 100UL);

	/* Folds the result of a scalar function into the checksum. */
	if (choice < 30UL) {
		callee = gx_pick_callee(gen, 0);
		if (callee < 0) {
			gx_mix_statement(gen, level);
			return;
		}
		call = gx_make_call(gen, gen->size - 1, callee);
		gx_indent(gen, level);
		zc_buf_puts(&gen->text, "mix((unsigned long)(");
		gx_render(gen, call);
		zc_buf_puts(&gen->text, "));\n");
		return;
	}

	/* Assigns the result of a scalar function, converted, to a scalar variable. */
	if (choice < 60UL) {
		callee = gx_pick_callee(gen, 0);
		if (callee < 0) {
			gx_mix_statement(gen, level);
			return;
		}
		index = (int)gx_below(gen, (unsigned long)gen->scope.scalar_count);
		call = gx_make_call(gen, gen->size - 1, callee);
		converted = gx_node_new(gen, GX_CAST, gen->scope.scalars[index].type);
		converted->left = call;
		gx_indent(gen, level);
		zc_buf_printf(&gen->text, "%s = ", gen->scope.scalars[index].name);
		gx_render(gen, converted);
		zc_buf_puts(&gen->text, ";\n");
		return;
	}

	/* Folds a member of the result of a struct function into the checksum. */
	if (choice < 80UL) {
		callee = gx_pick_callee(gen, 1);
		if (callee < 0) {
			gx_mix_statement(gen, level);
			return;
		}
		call = gx_make_call(gen, gen->size - 1, callee);
		gx_indent(gen, level);
		zc_buf_puts(&gen->text, "mix((unsigned long)(");
		gx_render(gen, call);
		zc_buf_puts(&gen->text, "));\n");
		return;
	}

	/* Assigns the result of a struct function to a struct variable. */
	gx_struct_assignment(gen, level);
}

/*
 * Writes one statement of a random kind; compound statements only while
 * depth is above zero.
 */
static void
gx_statement(
	struct gx_gen *gen,
	int level,
	int depth)
{
	unsigned long choice;

	/* Draws the kind of statement. */
	choice = gx_below(gen, 100UL);

	/* Writes a compound statement when the depth allows one. */
	if (depth > 0 && choice >= 60UL) {
		if (choice < 70UL) {
			gx_if(gen, level, depth);
		} else if (choice < 78UL && gen->loop_depth < GX_LOOP_COUNTERS) {
			gx_for(gen, level, depth);
		} else if (choice < 84UL && gen->loop_depth < GX_LOOP_COUNTERS) {
			gx_while(gen, level, depth);
		} else if (choice < 91UL) {
			gx_switch(gen, level, depth);
		} else {
			gx_skip(gen, level, depth);
		}
		return;
	}

	/* Writes a simple statement. */
	if (choice < 38UL) {
		gx_assignment(gen, level);
	} else if (choice < 50UL) {
		gx_mix_statement(gen, level);
	} else if (choice < 60UL) {
		gx_call_statement(gen, level);
	} else {
		gx_assignment(gen, level);
	}
}

/*
 * Writes count statements.
 */
static void
gx_statements(
	struct gx_gen *gen,
	int level,
	int depth,
	int count)
{
	int i;

	/* Writes each statement. */
	for (i = 0; i < count; i++)
		gx_statement(gen, level, depth);
}

/*
 * Writes the definitions of the struct types, with random scalar members.
 */
static void
gx_define_types(
	struct gx_gen *gen)
{
	int i;
	int j;
	struct gx_struct_type *struct_type;

	/* Writes each struct type: two to four members m0, m1, ... of random scalar types. */
	for (i = 0; i < GX_STRUCT_TYPES; i++) {
		struct_type = &gen->struct_types[i];
		struct_type->member_count = 2 + (int)gx_below(gen, 3UL);
		zc_buf_printf(&gen->text, "struct S%d {\n", i);
		for (j = 0; j < struct_type->member_count; j++) {
			struct_type->member_types[j] = (int)gx_below(gen, GX_TYPE_COUNT);
			zc_buf_printf(&gen->text, "\t%s m%d;\n", gx_types[struct_type->member_types[j]].name, j);
		}
		zc_buf_puts(&gen->text, "};\n");
	}
}

/*
 * Writes the global scalars, arrays and struct variables, each with an
 * initializer, and records them in the globals scope.
 */
static void
gx_define_globals(
	struct gx_gen *gen)
{
	int i;
	int j;
	int count;
	int type;
	unsigned long length;
	struct gx_node *constant;
	struct gx_scalar *scalar;
	struct gx_array *array;
	struct gx_struct_var *variable;

	/* Writes four to eight scalars. */
	count = 4 + (int)gx_below(gen, 5UL);
	for (i = 0; i < count; i++) {
		scalar = &gen->globals.scalars[gen->globals.scalar_count];
		gen->globals.scalar_count++;
		type = (int)gx_below(gen, GX_TYPE_COUNT);
		sprintf(scalar->name, "g%d", i);
		scalar->type = type;
		constant = gx_make_constant(gen, type);
		zc_buf_printf(&gen->text, "static %s %s = ", gx_types[type].name, scalar->name);
		gx_render(gen, constant);
		zc_buf_puts(&gen->text, ";\n");
	}

	/* Writes two to four arrays of two to twelve elements, every element initialized. */
	count = 2 + (int)gx_below(gen, 3UL);
	for (i = 0; i < count; i++) {
		array = &gen->globals.arrays[gen->globals.array_count];
		gen->globals.array_count++;
		type = (int)gx_below(gen, GX_TYPE_COUNT);
		length = 2UL + gx_below(gen, 11UL);
		sprintf(array->name, "a%d", i);
		array->type = type;
		array->length = length;
		zc_buf_printf(&gen->text, "static %s %s[%lu] = { ", gx_types[type].name, array->name, length);
		for (j = 0; j < (int)length; j++) {
			if (j > 0)
				zc_buf_puts(&gen->text, ", ");
			constant = gx_make_constant(gen, type);
			gx_render(gen, constant);
		}
		zc_buf_puts(&gen->text, " };\n");
	}

	/* Writes one variable of each struct type, every member initialized. */
	for (i = 0; i < GX_STRUCT_TYPES; i++) {
		variable = &gen->globals.structs[gen->globals.struct_count];
		gen->globals.struct_count++;
		sprintf(variable->name, "s%d", i);
		variable->struct_type = i;
		zc_buf_printf(&gen->text, "static struct S%d %s = { ", i, variable->name);
		for (j = 0; j < gen->struct_types[i].member_count; j++) {
			if (j > 0)
				zc_buf_puts(&gen->text, ", ");
			constant = gx_make_constant(gen, gen->struct_types[i].member_types[j]);
			gx_render(gen, constant);
		}
		zc_buf_puts(&gen->text, " };\n");
	}
}

/*
 * Writes the parameter list of a function: void, or the parameters p0, p1, ...
 */
static void
gx_param_list(
	struct gx_gen *gen,
	const struct gx_function *function)
{
	int i;

	/* Writes void for a function with no parameter. */
	if (function->param_count == 0) {
		zc_buf_puts(&gen->text, "void");
		return;
	}

	/* Writes each parameter, scalar or struct, separated by commas. */
	for (i = 0; i < function->param_count; i++) {
		if (i > 0)
			zc_buf_puts(&gen->text, ", ");
		if (function->params[i].is_struct) {
			zc_buf_printf(&gen->text, "struct S%d p%d", function->params[i].type, i);
		} else {
			zc_buf_printf(&gen->text, "%s p%d", gx_types[function->params[i].type].name, i);
		}
	}
}

/*
 * Draws the signature of function number index: its name, result and parameters.
 *
 * A function takes at most two struct parameters, so the scope's room for
 * struct variables is never used up.
 */
static void
gx_name_function(
	struct gx_gen *gen,
	int index)
{
	struct gx_function *function;
	int i;
	int struct_params;
	int lucky;

	/* Names the function and draws its result: a struct a quarter of the time. */
	function = &gen->functions[index];
	sprintf(function->name, "f%d", index);
	lucky = gx_chance(gen, 25UL);
	if (lucky) {
		function->returns_struct = 1;
		function->return_type = (int)gx_below(gen, GX_STRUCT_TYPES);
		gen->struct_result_functions++;
	} else {
		function->returns_struct = 0;
		function->return_type = (int)gx_below(gen, GX_TYPE_COUNT);
	}

	/* Draws the number of parameters, zero to ten, and then each parameter. */
	function->param_count = (int)gx_below(gen, GX_MAX_PARAMS + 1);
	struct_params = 0;
	for (i = 0; i < function->param_count; i++) {
		lucky = 0;
		if (struct_params < 2)
			lucky = gx_chance(gen, 15UL);
		if (lucky) {
			function->params[i].is_struct = 1;
			function->params[i].type = (int)gx_below(gen, GX_STRUCT_TYPES);
			struct_params++;
		} else {
			function->params[i].is_struct = 0;
			function->params[i].type = (int)gx_below(gen, GX_TYPE_COUNT);
		}
	}

	/* Keeps the counts the generator's tests look at. */
	if (struct_params > 0)
		gen->struct_param_functions++;
	if (function->param_count > gen->max_params)
		gen->max_params = function->param_count;
}

/*
 * Writes function number index: header, locals, a random body, the folding
 * of the parameters and locals into the checksum, and the return.
 */
static void
gx_define_function(
	struct gx_gen *gen,
	int index)
{
	struct gx_function *function;
	struct gx_node *constant;
	struct gx_node *result;
	struct gx_scalar *scalar;
	struct gx_pointer *pointer;
	struct gx_struct_var *variable;
	int i;
	int j;
	int count;
	int type;
	int array_index;
	unsigned long start;
	int first_local;

	/* Draws the signature and starts the function's scope from the globals. */
	gx_name_function(gen, index);
	function = &gen->functions[index];
	gen->scope = gen->globals;
	gen->current_function = index;
	gen->loop_depth = 0;
	gen->calls_left = GX_CALLS_PER_FUNCTION;
	gen->label_count = 0;
	first_local = gen->scope.scalar_count;

	/* Adds the parameters to the scope. */
	for (i = 0; i < function->param_count; i++) {
		if (function->params[i].is_struct) {
			variable = &gen->scope.structs[gen->scope.struct_count];
			gen->scope.struct_count++;
			sprintf(variable->name, "p%d", i);
			variable->struct_type = function->params[i].type;
		} else {
			scalar = &gen->scope.scalars[gen->scope.scalar_count];
			gen->scope.scalar_count++;
			sprintf(scalar->name, "p%d", i);
			scalar->type = function->params[i].type;
		}
	}

	/* Writes the function header. */
	if (function->returns_struct) {
		zc_buf_printf(&gen->text, "static struct S%d %s(", function->return_type, function->name);
	} else {
		zc_buf_printf(&gen->text, "static %s %s(", gx_types[function->return_type].name, function->name);
	}
	gx_param_list(gen, function);
	zc_buf_puts(&gen->text, ")\n{\n");

	/* Writes two to five scalar locals, each with a constant initializer. */
	count = 2 + (int)gx_below(gen, 4UL);
	for (i = 0; i < count; i++) {
		scalar = &gen->scope.scalars[gen->scope.scalar_count];
		gen->scope.scalar_count++;
		type = (int)gx_below(gen, GX_TYPE_COUNT);
		sprintf(scalar->name, "v%d", i);
		scalar->type = type;
		constant = gx_make_constant(gen, type);
		zc_buf_printf(&gen->text, "\t%s %s = ", gx_types[type].name, scalar->name);
		gx_render(gen, constant);
		zc_buf_puts(&gen->text, ";\n");
	}

	/* Writes zero to two pointer locals, each aimed into an array of the globals. */
	count = (int)gx_below(gen, 3UL);
	for (i = 0; i < count; i++) {
		array_index = (int)gx_below(gen, (unsigned long)gen->globals.array_count);
		start = gx_below(gen, gen->globals.arrays[array_index].length);
		pointer = &gen->scope.pointers[gen->scope.pointer_count];
		gen->scope.pointer_count++;
		sprintf(pointer->name, "q%d", i);
		pointer->type = gen->globals.arrays[array_index].type;
		pointer->limit = gen->globals.arrays[array_index].length - start;
		zc_buf_printf(&gen->text, "\t%s *%s = &%s[%lu];\n", gx_types[pointer->type].name, pointer->name, gen->globals.arrays[array_index].name, start);
	}

	/* Writes the loop counters and, for a function that returns a struct, the result variable. */
	zc_buf_puts(&gen->text, "\tunsigned int c0 = 0U, c1 = 0U, c2 = 0U;\n");
	if (function->returns_struct) {
		variable = &gen->scope.structs[gen->scope.struct_count];
		gen->scope.struct_count++;
		strcpy(variable->name, "r");
		variable->struct_type = function->return_type;
		zc_buf_printf(&gen->text, "\tstruct S%d r = { ", function->return_type);
		for (j = 0; j < gen->struct_types[function->return_type].member_count; j++) {
			if (j > 0)
				zc_buf_puts(&gen->text, ", ");
			constant = gx_make_constant(gen, gen->struct_types[function->return_type].member_types[j]);
			gx_render(gen, constant);
		}
		zc_buf_puts(&gen->text, " };\n");
	}
	zc_buf_puts(&gen->text, "\n");

	/* Writes the body: a few statements, deeper with a larger size. */
	gx_statements(gen, 1, 2, 2 + gen->size);

	/* Folds every parameter and local scalar into the checksum. */
	for (i = first_local; i < gen->scope.scalar_count; i++) {
		gx_indent(gen, 1);
		zc_buf_printf(&gen->text, "mix((unsigned long)(%s));\n", gen->scope.scalars[i].name);
	}

	/* Writes the result: a struct variable member by member, or a scalar expression. */
	if (function->returns_struct) {
		for (j = 0; j < gen->struct_types[function->return_type].member_count; j++) {
			type = gen->struct_types[function->return_type].member_types[j];
			result = gx_make_expr(gen, gen->size, type);
			zc_buf_printf(&gen->text, "\tr.m%d = ", j);
			gx_render(gen, result);
			zc_buf_puts(&gen->text, ";\n");
		}
		zc_buf_puts(&gen->text, "\treturn r;\n");
	} else {
		result = gx_make_expr(gen, gen->size, function->return_type);
		zc_buf_puts(&gen->text, "\treturn ");
		gx_render(gen, result);
		zc_buf_puts(&gen->text, ";\n");
	}
	zc_buf_puts(&gen->text, "}\n");
}

/*
 * Writes main: one call of each generated function and of the variadic
 * function folded into the checksum, then every global, then the one
 * printf of the program.
 */
static void
gx_define_main(
	struct gx_gen *gen)
{
	struct gx_node *call;
	struct gx_node *constant;
	int i;
	int j;
	int k;

	/* Writes the header and the loop variable of the array folding. */
	zc_buf_puts(&gen->text, "int main(void)\n{\n\tint i;\n\n");

	/* Lets main call every function, outside loops, as often as it likes. */
	gen->scope = gen->globals;
	gen->current_function = gen->function_count;
	gen->loop_depth = 0;

	/* Folds one call of each function into the checksum. */
	for (i = 0; i < gen->function_count; i++) {
		gen->calls_left = GX_CALLS_PER_FUNCTION;
		call = gx_make_call(gen, gen->size - 1, i);
		zc_buf_puts(&gen->text, "\tmix((unsigned long)(");
		gx_render(gen, call);
		zc_buf_puts(&gen->text, "));\n");
	}

	/* Folds a call of the variadic function. */
	gen->calls_left = GX_CALLS_PER_FUNCTION;
	call = gx_make_variadic_call(gen, gen->size - 1);
	zc_buf_puts(&gen->text, "\tmix((unsigned long)(");
	gx_render(gen, call);
	zc_buf_puts(&gen->text, "));\n");

	/* Folds every global scalar. */
	for (i = 0; i < gen->globals.scalar_count; i++)
		zc_buf_printf(&gen->text, "\tmix((unsigned long)(%s));\n", gen->globals.scalars[i].name);

	/* Folds every element of every global array. */
	for (i = 0; i < gen->globals.array_count; i++) {
		zc_buf_printf(&gen->text, "\tfor (i = 0; i < %lu; i = i + 1)\n", gen->globals.arrays[i].length);
		zc_buf_printf(&gen->text, "\t\tmix((unsigned long)(%s[i]));\n", gen->globals.arrays[i].name);
	}

	/* Folds every member of every global struct variable. */
	for (i = 0; i < gen->globals.struct_count; i++) {
		k = gen->globals.structs[i].struct_type;
		for (j = 0; j < gen->struct_types[k].member_count; j++)
			zc_buf_printf(&gen->text, "\tmix((unsigned long)(%s.m%d));\n", gen->globals.structs[i].name, j);
	}

	/* Prints the checksum, the one line of output, and ends. */
	constant = NULL;
	ZC_UNUSED_PARAMETER(constant);
	zc_buf_puts(&gen->text, "\tprintf(\"%lu\\n\", checksum);\n\treturn 0;\n}\n");
}

/*
 * Generates the whole program for a seed and a size into gen->text.
 *
 * The text is ended with a NUL that the length does not count.  The
 * caller frees the generator with gx_free.
 */
static void
gx_generate(
	struct gx_gen *gen,
	uint64_t seed,
	int size)
{
	int i;

	/* Starts from nothing: a zero state would never move, so a zero seed is 1. */
	memset(gen, 0, sizeof(*gen));
	gen->state = seed;
	if (gen->state == 0)
		gen->state = 1;
	gen->size = size;
	if (gen->size < 1)
		gen->size = 1;
	if (gen->size > GX_MAX_SIZE)
		gen->size = GX_MAX_SIZE;
	zc_arena_init(&gen->arena, 0);
	zc_vec_init(&gen->nodes, sizeof(struct gx_node *));
	zc_buf_init(&gen->text);

	/* Writes the helper functions line by line, then the struct types and the globals. */
	for (i = 0; i < (int)ZC_COUNTOF(gx_preamble); i++)
		zc_buf_puts(&gen->text, gx_preamble[i]);
	gx_define_types(gen);
	gx_define_globals(gen);

	/* Writes the functions, four to twelve of them, each calling only earlier ones. */
	gen->function_count = GX_MIN_FUNCTIONS + (int)gx_below(gen, GX_MAX_FUNCTIONS - GX_MIN_FUNCTIONS + 1);
	for (i = 0; i < gen->function_count; i++)
		gx_define_function(gen, i);

	/* Writes main, then ends the text with a NUL the length does not count. */
	gx_define_main(gen);
	zc_buf_putc(&gen->text, 0);
	gen->text.length--;
}

/*
 * Releases the node arena, the node list and the text of a generator.
 */
static void
gx_free(
	struct gx_gen *gen)
{
	/* Frees what the generator allocated. */
	zc_arena_free(&gen->arena);
	zc_vec_free(&gen->nodes);
	zc_buf_free(&gen->text);
}
