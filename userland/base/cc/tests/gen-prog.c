/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The gen-prog tool: writes a random C99 program free of undefined
 * behaviour from a seed, to compare what two compilers make of it.
 *
 * usage: gen-prog SEED [--no-KIND]... [--skip LIST] [--stats]
 *
 * The same seed and options always give the same program.  The random
 * numbers are xorshift64* from the seed, never the host's rand.
 *
 * The program has several functions, each made of statements of the kinds
 * of the table gp_kind_names.  Its main calls each function and prints one
 * line "fN CHECKSUM" after each, then "end CHECKSUM", so the first line
 * that differs names the function where two builds part.
 *
 * Every statement gets a number in the order it is made.  --skip LIST (for
 * example 3,8-12) leaves those statements out while everything else stays
 * as it was, which is how a failing program is made smaller.  --no-KIND
 * leaves a kind out altogether.  --stats writes to the standard error how
 * many statements of each kind the program holds and how many numbers were
 * used.
 *
 * Undefined behaviour is kept out by construction:
 *
 * - integer arithmetic is done in unsigned types, or in int on values of
 *   types narrower than int that cannot overflow it;
 * - a division or remainder has a constant divisor other than 0 and -1, or
 *   goes through a guard function;
 * - a shift count is masked below the width of what is shifted, and only
 *   unsigned values are shifted left;
 * - a subscript is reduced modulo the length, and every object is written
 *   before it is read, also when a goto enters a block;
 * - floating values are kept bounded and finite, so no conversion to an
 *   integer is out of range, and no operation can make a NaN;
 * - no pointer outlives the block of what it points at;
 * - a loop runs a small fixed number of times.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* The largest number of statement numbers a skip list can name. */
#define GP_MAX_UNITS 65536UL

/* The deepest nesting of statements inside statements. */
#define GP_MAX_DEPTH 3

/* The deepest nesting of loops made by the loop kind, which bounds the run time. */
#define GP_MAX_LOOPS 2

/* The depth of a scalar expression. */
#define GP_EXPR_DEPTH 3

/* The smallest and largest number of generated functions. */
#define GP_MIN_FUNCTIONS 4
#define GP_MAX_FUNCTIONS 8

/* The largest number of parameters of a generated function. */
#define GP_MAX_PARAMS 10

/* The largest number of arguments of one variadic call. */
#define GP_MAX_VARARGS 14

/* The largest number of cases of one switch. */
#define GP_MAX_CASES 12

/*
 * The scalar types, in the order of the tables that describe them.
 */
enum gp_type {
	GP_I8,
	GP_U8,
	GP_I16,
	GP_U16,
	GP_I32,
	GP_U32,
	GP_I64,
	GP_U64,
	GP_BOOL,
	GP_FLT,
	GP_DBL,
	GP_TYPE_COUNT
};

/* How many of the scalar types are integer types (they come first). */
#define GP_INTEGER_TYPES 9

/* The aggregate parameters of a generated function, numbered after the scalar types. */
enum gp_struct_param {
	GP_PARAM_PK = GP_TYPE_COUNT,
	GP_PARAM_FP,
	GP_PARAM_BIG
};

/*
 * The kinds of statement, in the order of the table gp_kind_names.
 */
enum gp_kind {
	GP_ARITH,
	GP_FLOAT,
	GP_NARROW,
	GP_DIVIDE,
	GP_LOOP,
	GP_BITFIELD,
	GP_SCOPE,
	GP_GOTO,
	GP_COMPOUND,
	GP_STMTEXPR,
	GP_VOLATILE,
	GP_SWITCH,
	GP_VARARG,
	GP_VLA,
	GP_INLINE,
	GP_STRUCT,
	GP_KIND_COUNT
};

/*
 * The state of one program being written: the random stream, which kinds
 * may be made, which statements are left out, and the counters that give
 * every statement, label and block-local name its own number.
 */
struct gp_gen {
	uint64_t state;
	int enabled[GP_KIND_COUNT];
	unsigned long counts[GP_KIND_COUNT];
	unsigned long unit_next;
	unsigned char skipped[GP_MAX_UNITS];
	int muted;		/* above 0 inside a skipped statement: nothing is written */
	int indent;
	int depth;		/* how many statements contain the one being made */
	int loops;		/* how many loops of the loop kind contain it */
	unsigned long names;
	unsigned long functions;
};

/*
 * The names of the kinds, as --no-KIND takes them and --stats prints them.
 */
static const char *const gp_kind_names[GP_KIND_COUNT] = {
	"arith", "float", "narrow", "divide", "loop", "bitfield", "scope", "goto",
	"compound", "stmtexpr", "volatile", "switch", "vararg", "vla", "inline", "struct"
};

/*
 * The spellings of the scalar types in the generated program.
 */
static const char *const gp_type_names[GP_TYPE_COUNT] = {
	"signed char", "unsigned char", "short", "unsigned short", "int",
	"unsigned int", "long long", "u64", "_Bool", "float", "double"
};

/*
 * The prefix of the two locals a function has of each scalar type.
 */
static const char *const gp_local_prefixes[GP_TYPE_COUNT] = {
	"c", "b", "s", "h", "i", "u", "l", "q", "z", "x", "d"
};

/*
 * The fixed lines that start every program: the helpers that fold values,
 * keep floating values bounded and guard divisions.
 */
static const char *const gp_preamble[] = {
	"typedef unsigned long long u64;\n",
	"int printf(const char *, ...);\n",
	"static u64 gsum = 1;\n",
	"static void mix(u64 v)\n",
	"{\n",
	"\tgsum = (gsum ^ v) * 1099511628211ULL + 1ULL;\n",
	"}\n",
	"static inline u64 dbits(double d)\n",
	"{\n",
	"\tunion { double d; u64 u; } p;\n",
	"\tp.d = d;\n",
	"\treturn p.u;\n",
	"}\n",
	"static inline u64 fbits(float f)\n",
	"{\n",
	"\tunion { float f; unsigned int u; } p;\n",
	"\tp.f = f;\n",
	"\treturn p.u;\n",
	"}\n",
	"static inline double dclamp(double d)\n",
	"{\n",
	"\tif (!(d > -1.0e9 && d < 1.0e9))\n",
	"\t\treturn 1.5;\n",
	"\treturn d;\n",
	"}\n",
	"static inline float fclamp(float f)\n",
	"{\n",
	"\tif (!(f > -1.0e6f && f < 1.0e6f))\n",
	"\t\treturn 2.5f;\n",
	"\treturn f;\n",
	"}\n",
	"static inline double dnz(double d)\n",
	"{\n",
	"\tif (d > -0.5 && d < 0.5)\n",
	"\t\treturn 2.5;\n",
	"\treturn d;\n",
	"}\n",
	"static inline float fnz(float f)\n",
	"{\n",
	"\tif (f > -0.5f && f < 0.5f)\n",
	"\t\treturn 1.25f;\n",
	"\treturn f;\n",
	"}\n",
	"static long long sdiv(long long a, long long b)\n",
	"{\n",
	"\tif (b == 0)\n",
	"\t\tb = 1;\n",
	"\tif (b == -1)\n",
	"\t\treturn (long long)(0ULL - (u64)a);\n",
	"\treturn a / b;\n",
	"}\n",
	"static long long smod(long long a, long long b)\n",
	"{\n",
	"\tif (b == 0)\n",
	"\t\tb = 1;\n",
	"\tif (b == -1)\n",
	"\t\treturn 0;\n",
	"\treturn a % b;\n",
	"}\n",
	"static u64 udiv(u64 a, u64 b)\n",
	"{\n",
	"\tif (b == 0)\n",
	"\t\tb = 1;\n",
	"\treturn a / b;\n",
	"}\n",
	"static u64 umod(u64 a, u64 b)\n",
	"{\n",
	"\tif (b == 0)\n",
	"\t\tb = 1;\n",
	"\treturn a % b;\n",
	"}\n"
};

/*
 * The helpers after the struct types: array filling and summing (also
 * through volatile function pointers, so that the address really leaves
 * the function), struct makers and takers.
 */
static const char *const gp_helpers[] = {
	"static void gp_fill(unsigned int *a, int n, unsigned int salt)\n",
	"{\n",
	"\tint k;\n",
	"\tfor (k = 0; k < n; k++)\n",
	"\t\ta[k] = salt * 2654435761U + (unsigned int)k * 40503U;\n",
	"}\n",
	"static u64 gp_sum(const unsigned int *a, int n)\n",
	"{\n",
	"\tu64 h = (u64)n;\n",
	"\tint k;\n",
	"\tfor (k = 0; k < n; k++)\n",
	"\t\th = h * 1099511628211ULL + a[k];\n",
	"\treturn h;\n",
	"}\n",
	"static void (*volatile gp_fill_far)(unsigned int *, int, unsigned int) = gp_fill;\n",
	"static u64 (*volatile gp_sum_far)(const unsigned int *, int) = gp_sum;\n",
	"static u64 gp_sum_vla(int n, unsigned int a[n])\n",
	"{\n",
	"\treturn gp_sum(a, n) + sizeof(a[0]);\n",
	"}\n",
	"static struct Pk gp_mk_pk(u64 v)\n",
	"{\n",
	"\tstruct Pk r;\n",
	"\tr.a = (int)v;\n",
	"\tr.b = (long long)(v * 7ULL + 3ULL);\n",
	"\treturn r;\n",
	"}\n",
	"static u64 gp_pk_sum(struct Pk p)\n",
	"{\n",
	"\treturn (u64)(long long)p.a * 31ULL + (u64)p.b;\n",
	"}\n",
	"static u64 gp_take2(struct Pk a, struct Pk b)\n",
	"{\n",
	"\treturn gp_pk_sum(a) * 1000003ULL + gp_pk_sum(b);\n",
	"}\n",
	"static void gp_fill_big(struct Big *b, u64 v)\n",
	"{\n",
	"\tgp_fill(b->w, 16, (unsigned int)v);\n",
	"\tb->d = (gp_real)(v % 100000ULL);\n",
	"\tb->c = (signed char)(v >> 8);\n",
	"\tb->t = (short)(v >> 16);\n",
	"}\n",
	"static struct Big gp_mk_big(u64 v)\n",
	"{\n",
	"\tstruct Big r;\n",
	"\tgp_fill_big(&r, v);\n",
	"\treturn r;\n",
	"}\n",
	"static u64 gp_big_sum(const struct Big *b)\n",
	"{\n",
	"\tu64 h = gp_sum(b->w, 16);\n",
	"\th = h * 31ULL + gp_real_bits(b->d);\n",
	"\th = h * 31ULL + (u64)(long long)b->c;\n",
	"\treturn h * 31ULL + (u64)(long long)b->t;\n",
	"}\n",
	"static u64 gp_take_big(struct Big a, struct Big b)\n",
	"{\n",
	"\ta.w[3] += b.w[5];\n",
	"\treturn gp_big_sum(&a) * 1000003ULL + gp_big_sum(&b);\n",
	"}\n"
};

/*
 * The helpers of the floating struct types, left out when floating is off.
 */
static const char *const gp_float_helpers[] = {
	"static struct Fp gp_mk_fp(u64 v)\n",
	"{\n",
	"\tstruct Fp r;\n",
	"\tr.x = (double)(v % 4096ULL) / 16.0;\n",
	"\tr.y = (float)(v % 511ULL) / 8.0f;\n",
	"\treturn r;\n",
	"}\n",
	"static u64 gp_fp_sum(struct Fp p)\n",
	"{\n",
	"\treturn dbits(p.x) * 31ULL + fbits(p.y);\n",
	"}\n",
	"static struct Mx gp_mk_mx(u64 v)\n",
	"{\n",
	"\tstruct Mx r;\n",
	"\tr.x = (float)(v % 4096ULL) / 4.0f;\n",
	"\tr.y = (int)(v >> 3);\n",
	"\treturn r;\n",
	"}\n",
	"static u64 gp_mx_sum(struct Mx m)\n",
	"{\n",
	"\treturn fbits(m.x) * 31ULL + (u64)(long long)m.y;\n",
	"}\n"
};

/*
 * The helpers that a compiler is likely to inline: each has a large local
 * object, and the inline kind calls them from two places.
 */
static const char *const gp_inline_helpers[] = {
	"static inline u64 gp_inl_array(u64 v)\n",
	"{\n",
	"\tunsigned int t[40];\n",
	"\tgp_fill(t, 40, (unsigned int)v);\n",
	"\tif ((v & 3ULL) == 1ULL)\n",
	"\t\treturn t[v % 40ULL] + v;\n",
	"\treturn gp_sum(t, 40) ^ v;\n",
	"}\n",
	"static inline u64 gp_inl_struct(u64 v)\n",
	"{\n",
	"\tstruct Big b;\n",
	"\tu64 h = 0;\n",
	"\tint k = 0;\n",
	"\tgp_fill_big(&b, v);\n",
	"again:\n",
	"\th = h * 31ULL + b.w[(v + (u64)k) % 16ULL];\n",
	"\tif (++k < 3)\n",
	"\t\tgoto again;\n",
	"\treturn h + gp_big_sum(&b);\n",
	"}\n",
	"static inline u64 gp_inl_copy(const unsigned int *src, int n)\n",
	"{\n",
	"\tunsigned int t[24];\n",
	"\tint k;\n",
	"\tfor (k = 0; k < 24; k++)\n",
	"\t\tt[k] = src[k % n] + (unsigned int)k;\n",
	"\treturn gp_sum(t, 24) + src[n - 1];\n",
	"}\n"
};

/*
 * The helpers of the narrow kind: functions whose arguments and results
 * are narrower than int, called through volatile pointers so that the
 * extension rules of the calling convention are exercised.
 */
static const char *const gp_narrow_helpers[] = {
	"static signed char gp_ret_s8(long long v)\n",
	"{\n",
	"\treturn (signed char)v;\n",
	"}\n",
	"static unsigned char gp_ret_u8(long long v)\n",
	"{\n",
	"\treturn (unsigned char)v;\n",
	"}\n",
	"static short gp_ret_s16(long long v)\n",
	"{\n",
	"\treturn (short)v;\n",
	"}\n",
	"static unsigned short gp_ret_u16(long long v)\n",
	"{\n",
	"\treturn (unsigned short)v;\n",
	"}\n",
	"static _Bool gp_ret_bool(long long v)\n",
	"{\n",
	"\treturn v;\n",
	"}\n",
	"static u64 gp_take_narrow(signed char a, unsigned char b, short c, unsigned short d, _Bool e)\n",
	"{\n",
	"\treturn (u64)(long long)a * 131ULL + b * 17ULL + (u64)(long long)c * 7ULL + d * 3ULL + e;\n",
	"}\n",
	"static signed char (*volatile gp_far_s8)(long long) = gp_ret_s8;\n",
	"static unsigned char (*volatile gp_far_u8)(long long) = gp_ret_u8;\n",
	"static short (*volatile gp_far_s16)(long long) = gp_ret_s16;\n",
	"static unsigned short (*volatile gp_far_u16)(long long) = gp_ret_u16;\n",
	"static _Bool (*volatile gp_far_bool)(long long) = gp_ret_bool;\n",
	"static u64 (*volatile gp_far_narrow)(signed char, unsigned char, short, unsigned short, _Bool) = gp_take_narrow;\n"
};

/*
 * The head of the variadic function: it walks a string of argument kinds.
 * The cases of the floating and aggregate kinds follow from the writer.
 */
static const char *const gp_vararg_head[] = {
	"static u64 gp_va(const char *kinds, ...)\n",
	"{\n",
	"\t__builtin_va_list ap;\n",
	"\t__builtin_va_list copy;\n",
	"\tu64 h = 1;\n",
	"\tint k;\n",
	"\t__builtin_va_start(ap, kinds);\n",
	"\t__builtin_va_copy(copy, ap);\n",
	"\tfor (k = 0; kinds[k] != 0; k++) {\n",
	"\t\tswitch (kinds[k]) {\n",
	"\t\tcase 'i': h = h * 31ULL + (u64)(long long)__builtin_va_arg(ap, int); break;\n",
	"\t\tcase 'u': h = h * 31ULL + __builtin_va_arg(ap, unsigned int); break;\n",
	"\t\tcase 'l': h = h * 31ULL + (u64)__builtin_va_arg(ap, long long); break;\n",
	"\t\tcase 'q': h = h * 31ULL + __builtin_va_arg(ap, u64); break;\n",
	"\t\tcase 'p': h = h * 31ULL + gp_pk_sum(__builtin_va_arg(ap, struct Pk)); break;\n",
	"\t\tcase 'a': h = h * 31ULL + gp_sum(__builtin_va_arg(ap, const unsigned int *), 8); break;\n",
	"\t\tcase 'b': { struct Big t = __builtin_va_arg(ap, struct Big); h = h * 31ULL + gp_big_sum(&t); break; }\n"
};

/*
 * The variadic cases of the floating kinds.
 */
static const char *const gp_vararg_float[] = {
	"\t\tcase 'd': h = h * 31ULL + dbits(__builtin_va_arg(ap, double)); break;\n",
	"\t\tcase 'f': h = h * 31ULL + gp_fp_sum(__builtin_va_arg(ap, struct Fp)); break;\n",
	"\t\tcase 'm': h = h * 31ULL + gp_mx_sum(__builtin_va_arg(ap, struct Mx)); break;\n"
};

/*
 * The end of the variadic function: the copy reads the first argument
 * again when it was an int.
 */
static const char *const gp_vararg_tail[] = {
	"\t\t}\n",
	"\t}\n",
	"\t__builtin_va_end(ap);\n",
	"\tif (kinds[0] == 'i')\n",
	"\t\th ^= (u64)(long long)__builtin_va_arg(copy, int);\n",
	"\t__builtin_va_end(copy);\n",
	"\treturn h;\n",
	"}\n"
};

static int gp_parse_options(struct gp_gen *gen, int argc, char **argv, unsigned long *seed, int *stats);
static int gp_parse_skip(struct gp_gen *gen, const char *list);
static uint64_t gp_next(struct gp_gen *gen);
static unsigned long gp_below(struct gp_gen *gen, unsigned long limit);
static int gp_chance(struct gp_gen *gen, unsigned long percent);
static void gp_out(struct gp_gen *gen, const char *format, ...);
static void gp_begin(struct gp_gen *gen);
static void gp_line(struct gp_gen *gen, const char *format, ...);
static void gp_open(struct gp_gen *gen, const char *head);
static void gp_close(struct gp_gen *gen);
static void gp_lines(struct gp_gen *gen, const char *const *lines, size_t count);
static void gp_constant(struct gp_gen *gen, int type);
static int gp_integer_type(struct gp_gen *gen);
static void gp_int_leaf(struct gp_gen *gen, int type);
static void gp_int(struct gp_gen *gen, int type, int depth);
static void gp_int_binary(struct gp_gen *gen, int type, int depth);
static void gp_flt_leaf(struct gp_gen *gen, int type);
static void gp_flt(struct gp_gen *gen, int type, int depth);
static void gp_value(struct gp_gen *gen);
static unsigned long gp_salt(struct gp_gen *gen);
static void gp_accumulate(struct gp_gen *gen);
static int gp_pick_kind(struct gp_gen *gen);
static void gp_unit(struct gp_gen *gen);
static void gp_nested(struct gp_gen *gen, unsigned long most);
static void gp_arith(struct gp_gen *gen);
static void gp_float_unit(struct gp_gen *gen);
static void gp_narrow_unit(struct gp_gen *gen);
static void gp_divide_unit(struct gp_gen *gen);
static void gp_divide_ops(struct gp_gen *gen, int type, const char *operand);
static void gp_divisor(struct gp_gen *gen, int type);
static void gp_loop_unit(struct gp_gen *gen);
static void gp_bitfield_unit(struct gp_gen *gen);
static void gp_array_block(struct gp_gen *gen, unsigned long name, const char *prefix, unsigned long length);
static void gp_scope_unit(struct gp_gen *gen);
static void gp_scope_nested(struct gp_gen *gen, unsigned long name);
static void gp_scope_siblings(struct gp_gen *gen, unsigned long name);
static void gp_scope_switch(struct gp_gen *gen, unsigned long name);
static void gp_scope_loop(struct gp_gen *gen, unsigned long name);
static void gp_goto_unit(struct gp_gen *gen);
static void gp_goto_back(struct gp_gen *gen, unsigned long name);
static void gp_goto_into(struct gp_gen *gen, unsigned long name);
static void gp_goto_out(struct gp_gen *gen, unsigned long name);
static void gp_goto_loops(struct gp_gen *gen, unsigned long name);
static void gp_compound_unit(struct gp_gen *gen);
static void gp_stmtexpr_unit(struct gp_gen *gen);
static void gp_volatile_unit(struct gp_gen *gen);
static void gp_switch_unit(struct gp_gen *gen);
static void gp_vararg_unit(struct gp_gen *gen);
static void gp_vararg_argument(struct gp_gen *gen, char kind);
static void gp_vla_unit(struct gp_gen *gen);
static void gp_inline_unit(struct gp_gen *gen);
static void gp_struct_unit(struct gp_gen *gen);
static void gp_types(struct gp_gen *gen);
static void gp_globals(struct gp_gen *gen);
static void gp_vararg_function(struct gp_gen *gen);
static int gp_param_type(struct gp_gen *gen);
static void gp_argument(struct gp_gen *gen, int type);
static void gp_function(struct gp_gen *gen, unsigned long index, const int *params, int param_count);
static void gp_locals(struct gp_gen *gen, const int *params, int param_count);
static void gp_program(struct gp_gen *gen);
static void gp_stats(const struct gp_gen *gen);

/*
 * Writes the program a seed and options describe to the standard output.
 *
 * The status is 0, or 2 for a wrong command line.
 */
int
main(
	int argc,
	char **argv)
{
	static struct gp_gen gen;
	unsigned long seed;
	int stats;
	int kind;
	int status;

	/* Starts with every kind on. */
	for (kind = 0; kind < GP_KIND_COUNT; kind++)
		gen.enabled[kind] = 1;

	/* Reads the seed, the switched off kinds and the skip list. */
	status = gp_parse_options(&gen, argc, argv, &seed, &stats);
	if (status != 0) {
		fprintf(stderr, "usage: gen-prog SEED [--no-KIND]... [--skip LIST] [--stats]\n");
		return 2;
	}

	/* Seeds the stream; a zero state would never move. */
	gen.state = (uint64_t)seed * (uint64_t)2654435761UL + 1U;

	/* Writes the program, and the statistics when asked. */
	gp_program(&gen);
	if (stats)
		gp_stats(&gen);

	/* Succeeded: the program was written. */
	return 0;
}

/* Reads the command line; reports -1 when it is wrong. */
static int
gp_parse_options(
	struct gp_gen *gen,
	int argc,
	char **argv,
	unsigned long *seed,
	int *stats)
{
	int i;
	int kind;
	int found;
	int status;
	int different;
	int have_seed;
	char *end;

	*stats = 0;
	*seed = 0;
	have_seed = 0;

	/* Takes each argument as an option or the seed. */
	for (i = 1; i < argc; i++) {
		different = strcmp(argv[i], "--stats");
		if (different == 0) {
			*stats = 1;
			continue;
		}

		/* A skip list is the next argument. */
		different = strcmp(argv[i], "--skip");
		if (different == 0) {
			if (i + 1 >= argc)
				return -1;
			i++;
			status = gp_parse_skip(gen, argv[i]);
			if (status != 0)
				return -1;
			continue;
		}

		/* --no-KIND turns a kind of statement off. */
		different = strncmp(argv[i], "--no-", 5);
		if (different == 0) {
			found = 0;
			for (kind = 0; kind < GP_KIND_COUNT; kind++) {
				different = strcmp(argv[i] + 5, gp_kind_names[kind]);
				if (different == 0) {
					gen->enabled[kind] = 0;
					found = 1;
				}
			}

			/* A name of no kind is a mistake. */
			if (!found)
				return -1;
			continue;
		}

		/* Anything else is the seed, given once and all digits. */
		if (have_seed)
			return -1;
		*seed = strtoul(argv[i], &end, 10);
		if (argv[i][0] == '\0' || *end != '\0')
			return -1;
		have_seed = 1;
	}

	/* A command line without a seed is wrong. */
	if (!have_seed)
		return -1;

	/* Succeeded: the options are read. */
	return 0;
}

/* Marks the statements of a list such as 3,8-12 as left out. */
static int
gp_parse_skip(
	struct gp_gen *gen,
	const char *list)
{
	const char *at;
	char *end;
	unsigned long first;
	unsigned long last;
	unsigned long id;

	/* Reads one number or range at a time, separated by commas. */
	at = list;
	while (*at != '\0') {
		first = strtoul(at, &end, 10);
		if (end == at)
			return -1;
		last = first;
		at = end;

		/* A dash makes the number the start of a range. */
		if (*at == '-') {
			at++;
			last = strtoul(at, &end, 10);
			if (end == at)
				return -1;
			at = end;
		}

		/* Marks every number of the range that fits the table. */
		for (id = first; id <= last && id < GP_MAX_UNITS; id++)
			gen->skipped[id] = 1;

		/* A comma separates the next entry. */
		if (*at == ',') {
			at++;
		} else if (*at != '\0') {
			return -1;
		}
	}

	/* Succeeded: the list is recorded. */
	return 0;
}

/*
 * Reports the next value of the xorshift64* generator and advances it.
 *
 * Procedure referenced: Vigna, "An experimental exploration of Marsaglia's
 * xorshift generators, scrambled": x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
 * the result is x times 2685821657736338717.
 */
static uint64_t
gp_next(
	struct gp_gen *gen)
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

/* Reports a number from 0 up to but not including limit (at least 1). */
static unsigned long
gp_below(
	struct gp_gen *gen,
	unsigned long limit)
{
	uint64_t value;

	/* Takes the better mixed high half of the next value. */
	value = gp_next(gen) >> 32;

	/* Reports the value reduced to the limit. */
	return (unsigned long)(value % (uint64_t)limit);
}

/* Reports 1 about percent times in a hundred. */
static int
gp_chance(
	struct gp_gen *gen,
	unsigned long percent)
{
	unsigned long draw;

	/* Draws a number from 0 to 99. */
	draw = gp_below(gen, 100UL);
	if (draw < percent)
		return 1;

	/* Reports a draw outside the percentage. */
	return 0;
}

/* Writes program text, unless inside a skipped statement. */
static void
gp_out(
	struct gp_gen *gen,
	const char *format,
	...)
{
	va_list arguments;

	/* A skipped statement writes nothing but still draws its numbers. */
	if (gen->muted > 0)
		return;

	/* Writes the text. */
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
}

/* Writes the indentation of a new line. */
static void
gp_begin(
	struct gp_gen *gen)
{
	int level;

	/* One tab for each level. */
	for (level = 0; level < gen->indent; level++)
		gp_out(gen, "\t");
}

/* Writes one whole indented line. */
static void
gp_line(
	struct gp_gen *gen,
	const char *format,
	...)
{
	va_list arguments;

	/* Indents, then writes the text and the newline. */
	gp_begin(gen);
	if (gen->muted > 0)
		return;
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	gp_out(gen, "\n");
}

/* Writes a line that opens a block, with its head text before the brace. */
static void
gp_open(
	struct gp_gen *gen,
	const char *head)
{
	/* A bare block has no head. */
	if (head[0] == '\0') {
		gp_line(gen, "{");
	} else {
		gp_line(gen, "%s {", head);
	}

	gen->indent++;
}

/* Writes the line that closes a block. */
static void
gp_close(
	struct gp_gen *gen)
{
	/* Returns to the outer indentation and closes. */
	gen->indent--;
	gp_line(gen, "}");
}

/* Writes a table of fixed lines. */
static void
gp_lines(
	struct gp_gen *gen,
	const char *const *lines,
	size_t count)
{
	size_t i;

	/* Writes every line as it stands. */
	for (i = 0; i < count; i++)
		gp_out(gen, "%s", lines[i]);
}

/* Writes a constant of a scalar type. */
static void
gp_constant(
	struct gp_gen *gen,
	int type)
{
	unsigned long choice;
	unsigned long high;
	unsigned long low;
	unsigned long sixteenths;
	unsigned long negative;

	/* A floating constant is a multiple of a sixteenth, which is exact. */
	if (type == GP_FLT || type == GP_DBL) {
		sixteenths = gp_below(gen, 4096UL);
		negative = gp_below(gen, 3UL);
		if (negative == 0UL) {
			gp_out(gen, "(-%lu.%04lu", sixteenths / 16UL, sixteenths % 16UL * 625UL);
		} else {
			gp_out(gen, "(%lu.%04lu", sixteenths / 16UL, sixteenths % 16UL * 625UL);
		}
		if (type == GP_FLT)
			gp_out(gen, "f");
		gp_out(gen, ")");
		return;
	}

	/* An integer constant is often small or an edge, sometimes any bits. */
	choice = gp_below(gen, 10UL);
	high = (unsigned long)(gp_next(gen) >> 32);
	low = (unsigned long)(gp_next(gen) >> 32);
	if (choice < 4UL) {
		gp_out(gen, "((%s)%luULL)", gp_type_names[type], low % 20UL);
	} else if (choice == 4UL) {
		gp_out(gen, "((%s)(0ULL - %luULL))", gp_type_names[type], low % 20UL);
	} else if (choice == 5UL) {
		gp_out(gen, "((%s)0x7fffffffULL)", gp_type_names[type]);
	} else if (choice == 6UL) {
		gp_out(gen, "((%s)0x8000000000000000ULL)", gp_type_names[type]);
	} else if (choice == 7UL) {
		gp_out(gen, "((%s)0x%lxULL)", gp_type_names[type], low % 0x10000UL);
	} else {
		gp_out(gen, "((%s)0x%08lx%08lxULL)", gp_type_names[type], high, low);
	}
}

/* Draws one of the integer types. */
static int
gp_integer_type(
	struct gp_gen *gen)
{
	unsigned long type;

	/* Any of the integer types of the table. */
	type = gp_below(gen, (unsigned long)GP_INTEGER_TYPES);

	/* Reports it. */
	return (int)type;
}

/* Writes a value of an integer type that needs no further expression. */
static void
gp_int_leaf(
	struct gp_gen *gen,
	int type)
{
	unsigned long choice;
	unsigned long which;
	int other;

	/* Mostly a local of the type or of another type, else a global or a constant. */
	choice = gp_below(gen, 100UL);
	which = gp_below(gen, 2UL);
	if (choice < 30UL) {
		gp_out(gen, "%s%lu", gp_local_prefixes[type], which);
	} else if (choice < 48UL) {
		other = gp_integer_type(gen);
		gp_out(gen, "((%s)%s%lu)", gp_type_names[type], gp_local_prefixes[other], which);
	} else if (choice < 56UL) {
		gp_out(gen, "((%s)g%s)", gp_type_names[type], gp_local_prefixes[type]);
	} else if (choice < 64UL) {
		gp_out(gen, "((%s)ga[%luUL])", gp_type_names[type], gp_below(gen, 64UL));
	} else if (choice < 68UL) {
		gp_out(gen, "((%s)acc)", gp_type_names[type]);
	} else {
		gp_constant(gen, type);
	}
}

/* Writes a binary operation of an integer type, done in unsigned arithmetic. */
static void
gp_int_binary(
	struct gp_gen *gen,
	int type,
	int depth)
{
	static const char *const operators[] = { "+", "-", "*", "&", "|", "^" };
	unsigned long op;
	unsigned long native;

	/* Draws the operator, and whether it is done at 32 or 64 bits. */
	op = gp_below(gen, 6UL);
	native = gp_below(gen, 2UL);

	/* A 32-bit operation is done in unsigned int, which never overflows. */
	if (native == 0UL) {
		gp_out(gen, "((%s)((unsigned int)", gp_type_names[type]);
		gp_int(gen, type, depth - 1);
		gp_out(gen, " %s (unsigned int)", operators[op]);
		gp_int(gen, type, depth - 1);
		gp_out(gen, "))");
		return;
	}

	/* A 64-bit one in u64. */
	gp_out(gen, "((%s)((u64)", gp_type_names[type]);
	gp_int(gen, type, depth - 1);
	gp_out(gen, " %s (u64)", operators[op]);
	gp_int(gen, type, depth - 1);
	gp_out(gen, "))");
}

/* Writes an integer expression of the given type, without side effects. */
static void
gp_int(
	struct gp_gen *gen,
	int type,
	int depth)
{
	static const char *const compares[] = { "<", "<=", ">", ">=", "==", "!=" };
	unsigned long choice;
	unsigned long sub;
	unsigned long op;
	int other;
	int float_type;

	/* A leaf when the depth is used up or by chance. */
	choice = gp_below(gen, 100UL);
	if (depth <= 0 || choice < 30UL) {
		gp_int_leaf(gen, type);
		return;
	}

	/* The other shapes are chosen by a second draw. */
	sub = gp_below(gen, 100UL);
	if (sub < 34UL) {
		gp_int_binary(gen, type, depth);
	} else if (sub < 42UL) {
		/* A left shift of an unsigned value, the count masked. */
		gp_out(gen, "((%s)((u64)", gp_type_names[type]);
		gp_int(gen, type, depth - 1);
		gp_out(gen, " << ((u64)");
		gp_int(gen, type, depth - 1);
		gp_out(gen, " & 63ULL)))");
	} else if (sub < 50UL) {
		/* A right shift, arithmetic or logical, of a value of the type. */
		op = gp_below(gen, 3UL);
		if (op == 0UL) {
			gp_out(gen, "((%s)((long long)", gp_type_names[type]);
			gp_int(gen, type, depth - 1);
			gp_out(gen, " >> ((u64)");
			gp_int(gen, type, depth - 1);
			gp_out(gen, " & 63ULL)))");
		} else if (op == 1UL) {
			gp_out(gen, "((%s)((int)", gp_type_names[type]);
			gp_int(gen, type, depth - 1);
			gp_out(gen, " >> ((u64)");
			gp_int(gen, type, depth - 1);
			gp_out(gen, " & 31ULL)))");
		} else {
			gp_out(gen, "((%s)((unsigned int)", gp_type_names[type]);
			gp_int(gen, type, depth - 1);
			gp_out(gen, " >> ((u64)");
			gp_int(gen, type, depth - 1);
			gp_out(gen, " & 31ULL)))");
		}
	} else if (sub < 58UL && gen->enabled[GP_DIVIDE]) {
		/* A division by a constant of the operand's own type. */
		other = gp_integer_type(gen);
		if (other == GP_BOOL)
			other = GP_I32;
		op = gp_below(gen, 2UL);
		gp_out(gen, "((%s)(", gp_type_names[type]);
		gp_int(gen, other, depth - 1);
		if (op == 0UL) {
			gp_out(gen, " / ");
		} else {
			gp_out(gen, " %% ");
		}
		gp_divisor(gen, other);
		gp_out(gen, "))");
	} else if (sub < 63UL && gen->enabled[GP_DIVIDE]) {
		/* A division by any value through a guard. */
		op = gp_below(gen, 4UL);
		if (op == 0UL) {
			gp_out(gen, "((%s)sdiv(", gp_type_names[type]);
		} else if (op == 1UL) {
			gp_out(gen, "((%s)smod(", gp_type_names[type]);
		} else if (op == 2UL) {
			gp_out(gen, "((%s)udiv(", gp_type_names[type]);
		} else {
			gp_out(gen, "((%s)umod(", gp_type_names[type]);
		}
		gp_int(gen, type, depth - 1);
		gp_out(gen, ", ");
		gp_int(gen, type, depth - 1);
		gp_out(gen, "))");
	} else if (sub < 72UL) {
		/* A comparison of two values of one type. */
		other = gp_integer_type(gen);
		op = gp_below(gen, 6UL);
		gp_out(gen, "((%s)(", gp_type_names[type]);
		gp_int(gen, other, depth - 1);
		gp_out(gen, " %s ", compares[op]);
		gp_int(gen, other, depth - 1);
		gp_out(gen, "))");
	} else if (sub < 77UL) {
		/* A short-circuit operator or a logical not. */
		op = gp_below(gen, 3UL);
		if (op == 2UL) {
			gp_out(gen, "((%s)(!", gp_type_names[type]);
			gp_int(gen, type, depth - 1);
			gp_out(gen, "))");
			return;
		}
		gp_out(gen, "((%s)(", gp_type_names[type]);
		gp_int(gen, type, depth - 1);
		if (op == 0UL) {
			gp_out(gen, " && ");
		} else {
			gp_out(gen, " || ");
		}
		gp_int(gen, type, depth - 1);
		gp_out(gen, "))");
	} else if (sub < 82UL) {
		/* A conditional expression. */
		gp_out(gen, "((%s)(", gp_type_names[type]);
		gp_int(gen, gp_integer_type(gen), depth - 1);
		gp_out(gen, " ? ");
		gp_int(gen, type, depth - 1);
		gp_out(gen, " : ");
		gp_int(gen, type, depth - 1);
		gp_out(gen, "))");
	} else if (sub < 87UL) {
		/* A negation or complement. */
		op = gp_below(gen, 2UL);
		if (op == 0UL) {
			gp_out(gen, "((%s)(0ULL - (u64)", gp_type_names[type]);
		} else {
			gp_out(gen, "((%s)(~(u64)", gp_type_names[type]);
		}
		gp_int(gen, type, depth - 1);
		gp_out(gen, "))");
	} else if (sub < 93UL && gen->enabled[GP_FLOAT]) {
		/* A conversion from a bounded floating value. */
		op = gp_below(gen, 2UL);
		float_type = GP_DBL;
		if (op == 0UL)
			float_type = GP_FLT;
		gp_out(gen, "((%s)(long long)dclamp(", gp_type_names[type]);
		gp_flt(gen, float_type, depth - 1);
		gp_out(gen, "))");
	} else {
		/* A conversion from another integer type. */
		other = gp_integer_type(gen);
		gp_out(gen, "((%s)", gp_type_names[type]);
		gp_int(gen, other, depth - 1);
		gp_out(gen, ")");
	}
}

/* Writes a floating value that needs no further expression. */
static void
gp_flt_leaf(
	struct gp_gen *gen,
	int type)
{
	unsigned long choice;
	unsigned long which;
	int other;

	/* A local, a global, a converted integer local or a constant. */
	choice = gp_below(gen, 100UL);
	which = gp_below(gen, 2UL);
	if (choice < 40UL) {
		gp_out(gen, "%s%lu", gp_local_prefixes[type], which);
	} else if (choice < 50UL) {
		gp_out(gen, "g%s", gp_local_prefixes[type]);
	} else if (choice < 72UL) {
		other = gp_integer_type(gen);
		gp_out(gen, "((%s)%s%lu)", gp_type_names[type], gp_local_prefixes[other], which);
		return;
	} else {
		gp_constant(gen, type);
	}
}

/* Writes a floating expression that stays bounded and finite. */
static void
gp_flt(
	struct gp_gen *gen,
	int type,
	int depth)
{
	static const char *const operators[] = { "+", "-", "*" };
	const char *clamp;
	const char *nonzero;
	unsigned long choice;
	unsigned long op;
	int other;

	/* A leaf when the depth is used up or by chance. */
	choice = gp_below(gen, 100UL);
	if (depth <= 0 || choice < 30UL) {
		gp_flt_leaf(gen, type);
		return;
	}

	/* The two types have their own helpers. */
	clamp = "dclamp";
	nonzero = "dnz";
	if (type == GP_FLT) {
		clamp = "fclamp";
		nonzero = "fnz";
	}

	/* Each operation's result is clamped before it is used again. */
	if (choice < 65UL) {
		op = gp_below(gen, 3UL);
		gp_out(gen, "%s(", clamp);
		gp_flt(gen, type, depth - 1);
		gp_out(gen, " %s ", operators[op]);
		gp_flt(gen, type, depth - 1);
		gp_out(gen, ")");
	} else if (choice < 73UL) {
		gp_out(gen, "%s(", clamp);
		gp_flt(gen, type, depth - 1);
		gp_out(gen, " / %s(", nonzero);
		gp_flt(gen, type, depth - 1);
		gp_out(gen, "))");
	} else if (choice < 78UL) {
		gp_out(gen, "(-(");
		gp_flt(gen, type, depth - 1);
		gp_out(gen, "))");
	} else if (choice < 85UL) {
		/* The other floating type, converted. */
		other = GP_DBL;
		if (type == GP_DBL)
			other = GP_FLT;
		gp_out(gen, "((%s)", gp_type_names[type]);
		gp_flt(gen, other, depth - 1);
		gp_out(gen, ")");
	} else if (choice < 93UL) {
		/* An integer converted, which rounds when it is wide. */
		other = gp_integer_type(gen);
		gp_out(gen, "%s((%s)", clamp, gp_type_names[type]);
		gp_int(gen, other, depth - 1);
		gp_out(gen, ")");
	} else {
		gp_out(gen, "(");
		gp_int(gen, GP_BOOL, depth - 1);
		gp_out(gen, " ? ");
		gp_flt(gen, type, depth - 1);
		gp_out(gen, " : ");
		gp_flt(gen, type, depth - 1);
		gp_out(gen, ")");
	}
}

/* Writes a u64 expression for helpers that take a u64. */
static void
gp_value(
	struct gp_gen *gen)
{
	/* The expression is one of the u64 type. */
	gp_int(gen, GP_U64, 2);
}

/* Draws a constant that tells one array from another. */
static unsigned long
gp_salt(
	struct gp_gen *gen)
{
	unsigned long salt;

	/* Any number below a million. */
	salt = gp_below(gen, 1000000UL);

	/* Reports it. */
	return salt;
}

/* Writes a statement that folds a new integer value into the accumulator. */
static void
gp_accumulate(
	struct gp_gen *gen)
{
	int type;

	/* Draws the type of the value. */
	type = gp_integer_type(gen);

	/* The accumulator is unsigned, so it wraps. */
	gp_begin(gen);
	gp_out(gen, "acc = acc * 1000003ULL + (u64)(long long)");
	gp_int(gen, type, GP_EXPR_DEPTH);
	gp_out(gen, ";\n");
}

/* Draws one of the kinds that are on. */
static int
gp_pick_kind(
	struct gp_gen *gen)
{
	unsigned long count;
	unsigned long which;
	int kind;

	/* Counts the kinds that are on. */
	count = 0;
	for (kind = 0; kind < GP_KIND_COUNT; kind++) {
		if (gen->enabled[kind])
			count++;
	}

	/* With everything off, only plain arithmetic is left. */
	if (count == 0UL)
		return GP_ARITH;

	/* Draws one and finds it. */
	which = gp_below(gen, count);
	for (kind = 0; kind < GP_KIND_COUNT; kind++) {
		if (!gen->enabled[kind])
			continue;
		if (which == 0UL)
			return kind;
		which--;
	}

	/* Unreached: the draw is below the count. */
	return GP_ARITH;
}

/* Makes one numbered statement, hidden when its number is skipped. */
static void
gp_unit(
	struct gp_gen *gen)
{
	unsigned long id;
	int kind;
	int hidden;

	/* Draws the kind and takes the number. */
	kind = gp_pick_kind(gen);
	id = gen->unit_next;
	gen->unit_next++;

	/* A skipped statement is generated as usual but writes nothing. */
	hidden = 0;
	if (id < GP_MAX_UNITS && gen->skipped[id])
		hidden = 1;
	if (hidden)
		gen->muted++;
	if (gen->muted == 0)
		gen->counts[kind]++;
	gen->depth++;

	/* Makes the statement of the kind. */
	switch (kind) {
	case GP_ARITH:
		gp_arith(gen);
		break;
	case GP_FLOAT:
		gp_float_unit(gen);
		break;
	case GP_NARROW:
		gp_narrow_unit(gen);
		break;
	case GP_DIVIDE:
		gp_divide_unit(gen);
		break;
	case GP_LOOP:
		gp_loop_unit(gen);
		break;
	case GP_BITFIELD:
		gp_bitfield_unit(gen);
		break;
	case GP_SCOPE:
		gp_scope_unit(gen);
		break;
	case GP_GOTO:
		gp_goto_unit(gen);
		break;
	case GP_COMPOUND:
		gp_compound_unit(gen);
		break;
	case GP_STMTEXPR:
		gp_stmtexpr_unit(gen);
		break;
	case GP_VOLATILE:
		gp_volatile_unit(gen);
		break;
	case GP_SWITCH:
		gp_switch_unit(gen);
		break;
	case GP_VARARG:
		gp_vararg_unit(gen);
		break;
	case GP_VLA:
		gp_vla_unit(gen);
		break;
	case GP_INLINE:
		gp_inline_unit(gen);
		break;
	default:
		gp_struct_unit(gen);
		break;
	}

	gen->depth--;
	if (hidden)
		gen->muted--;
}

/* Makes up to most statements inside the current one, or plain arithmetic at the depth limit. */
static void
gp_nested(
	struct gp_gen *gen,
	unsigned long most)
{
	unsigned long count;
	unsigned long i;

	/* Draws how many. */
	count = gp_below(gen, most + 1UL);

	/* At the limit of the nesting a simple statement stands in. */
	if (gen->depth >= GP_MAX_DEPTH) {
		gp_accumulate(gen);
		return;
	}

	/* Each is a numbered statement of its own. */
	for (i = 0; i < count; i++)
		gp_unit(gen);
}

/* Assigns, updates or folds integer values. */
static void
gp_arith(
	struct gp_gen *gen)
{
	static const char *const bit_updates[] = { "&=", "|=", "^=" };
	static const char *const unsigned_updates[] = { "+=", "-=", "*=", "&=", "|=", "^=" };
	unsigned long choice;
	unsigned long which;
	unsigned long op;
	int type;

	/* Draws the form. */
	choice = gp_below(gen, 100UL);
	type = gp_integer_type(gen);
	which = gp_below(gen, 2UL);

	/* A plain assignment. */
	if (choice < 40UL) {
		gp_begin(gen);
		gp_out(gen, "%s%lu = ", gp_local_prefixes[type], which);
		gp_int(gen, type, GP_EXPR_DEPTH);
		gp_out(gen, ";\n");
		return;
	}

	/* A compound update: unsigned types take arithmetic, the others only bit operations. */
	if (choice < 60UL) {
		gp_begin(gen);
		if (type == GP_U32 || type == GP_U64) {
			op = gp_below(gen, 6UL);
			gp_out(gen, "%s%lu %s ", gp_local_prefixes[type], which, unsigned_updates[op]);
		} else {
			op = gp_below(gen, 3UL);
			gp_out(gen, "%s%lu %s ", gp_local_prefixes[type], which, bit_updates[op]);
		}
		gp_int(gen, type, 2);
		gp_out(gen, ";\n");
		return;
	}

	/* A store into the global array, whose elements the other statements read. */
	if (choice < 70UL) {
		gp_begin(gen);
		gp_out(gen, "ga[(u64)");
		gp_int(gen, GP_U32, 2);
		gp_out(gen, " %% 64ULL] = ");
		gp_int(gen, GP_U32, 2);
		gp_out(gen, ";\n");
		return;
	}

	/* A value folded into the accumulator. */
	gp_accumulate(gen);
}

/* Computes floating values and folds their bits. */
static void
gp_float_unit(
	struct gp_gen *gen)
{
	static const char *const compares[] = { "<", "<=", ">", ">=", "==", "!=" };
	unsigned long choice;
	unsigned long which;
	unsigned long op;
	int type;

	/* Draws the type and the form. */
	which = gp_below(gen, 2UL);
	type = GP_DBL;
	op = gp_below(gen, 2UL);
	if (op == 0UL)
		type = GP_FLT;
	choice = gp_below(gen, 100UL);

	/* A new value of a local, folded by its bits. */
	if (choice < 55UL) {
		gp_begin(gen);
		gp_out(gen, "%s%lu = ", gp_local_prefixes[type], which);
		gp_flt(gen, type, GP_EXPR_DEPTH);
		gp_out(gen, ";\n");
		if (type == GP_DBL) {
			gp_line(gen, "acc = acc * 31ULL + dbits(d%lu);", which);
		} else {
			gp_line(gen, "acc = acc * 31ULL + fbits(x%lu);", which);
		}
		return;
	}

	/* A comparison of two floating values. */
	if (choice < 75UL) {
		op = gp_below(gen, 6UL);
		gp_begin(gen);
		gp_out(gen, "acc = acc * 31ULL + (");
		gp_flt(gen, type, 2);
		gp_out(gen, " %s ", compares[op]);
		gp_flt(gen, type, 2);
		gp_out(gen, ");\n");
		return;
	}

	/* A compound update, kept bounded. */
	gp_begin(gen);
	if (type == GP_DBL) {
		gp_out(gen, "d%lu += ", which);
		gp_flt(gen, type, 2);
		gp_out(gen, "; d%lu = dclamp(d%lu);\n", which, which);
		gp_line(gen, "acc = acc * 31ULL + dbits(d%lu) + (u64)(long long)d%lu;", which, which);
	} else {
		gp_out(gen, "x%lu += ", which);
		gp_flt(gen, type, 2);
		gp_out(gen, "; x%lu = fclamp(x%lu);\n", which, which);
		gp_line(gen, "acc = acc * 31ULL + fbits(x%lu) + (u64)(long long)x%lu;", which, which);
	}
}

/* Works on values narrower than int: extensions, narrow arguments and results. */
static void
gp_narrow_unit(
	struct gp_gen *gen)
{
	static const char *const far_names[] = { "gp_far_s8", "gp_far_u8", "gp_far_s16", "gp_far_u16", "gp_far_bool" };
	static const int far_types[] = { GP_I8, GP_U8, GP_I16, GP_U16, GP_BOOL };
	unsigned long choice;
	unsigned long which;
	unsigned long n;
	int type;

	/* Draws the form. */
	choice = gp_below(gen, 100UL);
	which = gp_below(gen, 2UL);
	n = gen->names++;

	/* A narrow result of a call that cannot be inlined, then widened. */
	if (choice < 25UL) {
		type = (int)gp_below(gen, 5UL);
		gp_begin(gen);
		gp_out(gen, "%s%lu = %s((long long)", gp_local_prefixes[far_types[type]], which, far_names[type]);
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_line(gen, "acc = acc * 31ULL + (u64)(long long)%s%lu;", gp_local_prefixes[far_types[type]], which);
		return;
	}

	/* Narrow arguments, taken from wide expressions. */
	if (choice < 45UL) {
		gp_begin(gen);
		gp_out(gen, "acc += gp_far_narrow(");
		gp_int(gen, GP_I8, 2);
		gp_out(gen, ", ");
		gp_int(gen, GP_U8, 2);
		gp_out(gen, ", ");
		gp_int(gen, GP_I16, 2);
		gp_out(gen, ", ");
		gp_int(gen, GP_U16, 2);
		gp_out(gen, ", ");
		gp_int(gen, GP_BOOL, 2);
		gp_out(gen, ");\n");
		return;
	}

	/* A narrow array written and read back. */
	if (choice < 75UL) {
		type = (int)gp_below(gen, 4UL);
		gp_open(gen, "");
		gp_line(gen, "%s na%lu[12] = { 0 };", gp_type_names[type], n);
		gp_line(gen, "int k%lu;", n);
		gp_begin(gen);
		gp_out(gen, "for (k%lu = 0; k%lu < 12; k%lu++)\n", n, n, n);
		gen->indent++;
		gp_begin(gen);
		gp_out(gen, "na%lu[k%lu] = (%s)(k%lu + ", n, n, gp_type_names[type], n);
		gp_int(gen, type, 2);
		gp_out(gen, ");\n");
		gen->indent--;
		gp_begin(gen);
		gp_out(gen, "na%lu[(u64)", n);
		gp_int(gen, GP_U32, 2);
		gp_out(gen, " %% 12ULL] += ");
		gp_int(gen, type, 2);
		gp_out(gen, ";\n");
		gp_begin(gen);
		gp_out(gen, "for (k%lu = 0; k%lu < 12; k%lu++)\n", n, n, n);
		gen->indent++;
		gp_line(gen, "acc = acc * 31ULL + (u64)(long long)na%lu[k%lu];", n, n);
		gen->indent--;
		gp_close(gen);
		return;
	}

	/* Arithmetic on narrow locals, whose promotion to int cannot overflow. */
	type = (int)gp_below(gen, 4UL);
	gp_line(gen, "%s%lu++;", gp_local_prefixes[type], which);
	gp_begin(gen);
	gp_out(gen, "%s%lu += ", gp_local_prefixes[type], which);
	gp_int(gen, type, 2);
	gp_out(gen, ";\n");
	gp_line(gen, "%s%lu = (%s)(%s%lu - %s%lu);", gp_local_prefixes[type], 1UL - which, gp_type_names[type],
		gp_local_prefixes[type], 1UL - which, gp_local_prefixes[type], which);
	gp_line(gen, "acc = acc * 31ULL + (u64)(long long)(%s%lu + %s%lu) + (u64)(long long)%s%lu;",
		gp_local_prefixes[type], which, gp_local_prefixes[type], 1UL - which, gp_local_prefixes[type], which);
}

/* Writes a divisor constant of a type, never 0 and never -1. */
static void
gp_divisor(
	struct gp_gen *gen,
	int type)
{
	static const char *const signed_divisors[] = {
		"2", "3", "5", "7", "8", "10", "16", "25", "100", "641", "1000", "65536", "2147483647",
		"-2", "-3", "-7", "-16", "-100", "(-2147483647 - 1)"
	};
	static const char *const unsigned_divisors[] = {
		"2u", "3u", "5u", "6u", "7u", "10u", "16u", "641u", "1000u", "65537u", "0x7fffffffu", "0x80000000u", "0xffffffffu"
	};
	static const char *const long_divisors[] = {
		"3LL", "7LL", "10LL", "1000000007LL", "4294967296LL", "-5LL", "-64LL", "9223372036854775807LL"
	};
	static const char *const ulong_divisors[] = {
		"3ULL", "7ULL", "10ULL", "1000000007ULL", "4294967295ULL", "4294967296ULL", "0x8000000000000000ULL", "0xffffffffffffffffULL"
	};
	unsigned long which;

	/* The list matches the sign and width the division is done in. */
	if (type == GP_I64) {
		which = gp_below(gen, 8UL);
		gp_out(gen, "%s", long_divisors[which]);
	} else if (type == GP_U64) {
		which = gp_below(gen, 8UL);
		gp_out(gen, "%s", ulong_divisors[which]);
	} else if (type == GP_U32) {
		which = gp_below(gen, 13UL);
		gp_out(gen, "%s", unsigned_divisors[which]);
	} else {
		which = gp_below(gen, 19UL);
		gp_out(gen, "%s", signed_divisors[which]);
	}
}

/* Folds quotients, remainders and products of one value by constants. */
static void
gp_divide_ops(
	struct gp_gen *gen,
	int type,
	const char *operand)
{
	unsigned long count;
	unsigned long i;
	unsigned long op;

	/* A few constant operations on the operand. */
	count = 2UL + gp_below(gen, 4UL);
	for (i = 0; i < count; i++) {
		op = gp_below(gen, 3UL);
		gp_begin(gen);
		if (op == 0UL) {
			gp_out(gen, "acc = acc * 31ULL + (u64)(long long)(%s / ", operand);
			gp_divisor(gen, type);
		} else if (op == 1UL) {
			gp_out(gen, "acc = acc * 31ULL + (u64)(long long)(%s %% ", operand);
			gp_divisor(gen, type);
		} else {
			gp_out(gen, "acc = acc * 31ULL + ((u64)%s * (u64)", operand);
			gp_divisor(gen, type);
		}
		gp_out(gen, ");\n");
	}
}

/* Divides and multiplies by constants, on random values and on the edges of the type. */
static void
gp_divide_unit(
	struct gp_gen *gen)
{
	static const int types[] = { GP_I32, GP_U32, GP_I64, GP_U64, GP_I8, GP_U16 };
	static const char *const edges[] = {
		"0", "1", "-1", "7", "-7", "100", "-100", "2147483647", "(-2147483647 - 1)", "9223372036854775807LL"
	};
	unsigned long n;
	unsigned long i;
	int type;
	int lucky;
	char name[32];

	/* Draws the type whose division is under test. */
	type = types[gp_below(gen, 6UL)];
	n = gen->names++;
	sprintf(name, "n%lu", n);

	/* One random value, or every edge value in a loop. */
	gp_open(gen, "");
	lucky = gp_chance(gen, 50UL);
	if (lucky) {
		gp_begin(gen);
		gp_out(gen, "%s %s = ", gp_type_names[type], name);
		gp_int(gen, type, 2);
		gp_out(gen, ";\n");
		gp_divide_ops(gen, type, name);
	} else {
		gp_begin(gen);
		gp_out(gen, "static const long long e%lu[10] = { ", n);
		for (i = 0; i < 10UL; i++) {
			if (i > 0UL)
				gp_out(gen, ", ");
			gp_out(gen, "%s", edges[i]);
		}
		gp_out(gen, " };\n");
		gp_line(gen, "int k%lu;", n);
		gp_begin(gen);
		gp_out(gen, "for (k%lu = 0; k%lu < 10; k%lu++) {\n", n, n, n);
		gen->indent++;
		gp_begin(gen);
		gp_out(gen, "%s %s = (%s)((u64)e%lu[k%lu] + (u64)", gp_type_names[type], name, gp_type_names[type], n, n);
		gp_int(gen, GP_U32, 1);
		gp_out(gen, " %% 3ULL);\n");
		gp_divide_ops(gen, type, name);
		gp_close(gen);
	}

	gp_close(gen);
}

/* A bounded loop with statements inside, with break, continue and a base plus index access. */
static void
gp_loop_unit(
	struct gp_gen *gen)
{
	static const char *const element_types[] = { "short", "int", "long long", "unsigned char" };
	unsigned long n;
	unsigned long rounds;
	unsigned long form;
	unsigned long element;
	unsigned long stride;

	/* Past the loop limit a plain statement stands in. */
	n = gen->names++;
	rounds = 2UL + gp_below(gen, 4UL);
	form = gp_below(gen, 4UL);
	element = gp_below(gen, 4UL);
	stride = 1UL + gp_below(gen, 3UL);
	if (gen->loops >= GP_MAX_LOOPS) {
		gp_accumulate(gen);
		return;
	}

	/* An array the body walks, indexed by the counter. */
	gen->loops++;
	gp_open(gen, "");
	gp_line(gen, "%s v%lu[16];", element_types[element], n);
	gp_line(gen, "int k%lu;", n);
	gp_begin(gen);
	gp_out(gen, "for (k%lu = 0; k%lu < 16; k%lu++)\n", n, n, n);
	gen->indent++;
	gp_begin(gen);
	gp_out(gen, "v%lu[k%lu] = (%s)(k%lu * %lu + ", n, n, element_types[element], n, stride);
	gp_int(gen, GP_I16, 2);
	gp_out(gen, ");\n");
	gen->indent--;

	/* The loop, in one of four shapes. */
	if (form == 0UL) {
		gp_line(gen, "for (k%lu = 0; k%lu < %lu; k%lu++) {", n, n, rounds, n);
		gen->indent++;
	} else if (form == 1UL) {
		gp_line(gen, "k%lu = %lu;", n, rounds);
		gp_line(gen, "while (k%lu-- > 0) {", n);
		gen->indent++;
	} else if (form == 2UL) {
		gp_line(gen, "k%lu = 0;", n);
		gp_line(gen, "do {");
		gen->indent++;
	} else {
		gp_line(gen, "for (k%lu = 0; k%lu * %lu < 16; k%lu += 1) {", n, n, stride, n);
		gen->indent++;
	}
	gp_line(gen, "acc = acc * 31ULL + (u64)(long long)v%lu[(k%lu * %lu) %% 16];", n, n, stride);

	/* A break and a continue on a test of the accumulator. */
	if (form != 2UL) {
		gp_line(gen, "if ((acc & 15ULL) == %luULL)", gp_below(gen, 16UL));
		gp_line(gen, "\tcontinue;");
		gp_line(gen, "if ((acc & 63ULL) == %luULL)", gp_below(gen, 64UL));
		gp_line(gen, "\tbreak;");
	}
	gp_nested(gen, 2UL);
	gp_line(gen, "v%lu[(k%lu + 1) %% 16] = (%s)((u64)v%lu[(k%lu + 1) %% 16] + acc);", n, n, element_types[element], n, n);

	/* The close of the loop shape. */
	gen->indent--;
	if (form == 2UL) {
		gp_line(gen, "} while (++k%lu < %lu);", n, rounds);
	} else {
		gp_line(gen, "}");
	}
	gp_line(gen, "acc = acc * 31ULL + (u64)(long long)v%lu[%lu] + (u64)k%lu;", n, gp_below(gen, 16UL), n);
	gp_close(gen);
	gen->loops--;
}

/* Reads and writes bit-fields, by value and through a struct passed around. */
static void
gp_bitfield_unit(
	struct gp_gen *gen)
{
	static const char *const members[] = { "sa", "ua", "ba", "sb", "ub", "uc", "h" };
	static const int member_types[] = { GP_I32, GP_U32, GP_BOOL, GP_I32, GP_U64, GP_U32, GP_U16 };
	unsigned long n;
	unsigned long i;
	unsigned long count;
	unsigned long which;
	const char *target;
	int lucky;
	int other_lucky;

	/* Draws the struct and how many updates it gets. */
	n = gen->names++;
	target = "bf0";
	lucky = gp_chance(gen, 30UL);
	if (lucky)
		target = "gbf";
	count = 2UL + gp_below(gen, 4UL);

	/* Each update stores, adds or bit-operates on one member. */
	for (i = 0; i < count; i++) {
		which = gp_below(gen, 7UL);
		gp_begin(gen);
		lucky = gp_chance(gen, 40UL);
		other_lucky = 0;
		if (!lucky)
			other_lucky = gp_chance(gen, 20UL);
		if (lucky) {
			gp_out(gen, "%s.%s += ", target, members[which]);
			if (member_types[which] == GP_I32) {
				gp_out(gen, "(int)((u64)");
				gp_int(gen, GP_U32, 2);
				gp_out(gen, " %% 100ULL)");
			} else {
				gp_int(gen, member_types[which], 2);
			}
		} else if (other_lucky) {
			gp_out(gen, "%s.%s ^= ", target, members[which]);
			gp_int(gen, member_types[which], 2);
		} else {
			gp_out(gen, "%s.%s = ", target, members[which]);
			gp_int(gen, member_types[which], 2);
		}
		gp_out(gen, ";\n");
		gp_line(gen, "acc = acc * 31ULL + (u64)(long long)%s.%s;", target, members[which]);
	}

	/* A copy of the struct and a sum of every member. */
	gp_open(gen, "");
	gp_line(gen, "struct Bf t%lu = %s;", n, target);
	gp_line(gen, "acc += gp_bf_sum(t%lu);", n);
	gp_line(gen, "t%lu.sa = t%lu.sb;", n, n);
	gp_line(gen, "gbf = t%lu;", n);
	gp_line(gen, "acc += gp_bf_sum(gbf);");
	gp_close(gen);
}

/* Fills an array of a length in its own block and folds its sum. */
static void
gp_array_block(
	struct gp_gen *gen,
	unsigned long name,
	const char *prefix,
	unsigned long length)
{
	int lucky;

	/* The array lives only inside this block. */
	gp_open(gen, "");
	gp_line(gen, "unsigned int %s%lu[%lu];", prefix, name, length);
	lucky = gp_chance(gen, 50UL);
	if (lucky) {
		gp_line(gen, "gp_fill_far(%s%lu, %lu, %luU);", prefix, name, length, gp_salt(gen));
		gp_line(gen, "acc = acc * 31ULL + gp_sum_far(%s%lu, %lu);", prefix, name, length);
	} else {
		gp_line(gen, "gp_fill(%s%lu, %lu, %luU);", prefix, name, length, gp_salt(gen));
		gp_line(gen, "acc = acc * 31ULL + gp_sum(%s%lu, %lu);", prefix, name, length);
	}
	gp_nested(gen, 1UL);
	gp_close(gen);
}

/* Arrays and structs in nested blocks, the outer ones read while the inner ones live. */
static void
gp_scope_nested(
	struct gp_gen *gen,
	unsigned long name)
{
	unsigned long length;
	unsigned long at;

	/* The outer array, with a pointer to it. */
	length = 16UL + gp_below(gen, 64UL);
	gp_open(gen, "");
	gp_line(gen, "unsigned int o%lu[%lu];", name, length);
	gp_line(gen, "unsigned int *op%lu = o%lu;", name, name);
	gp_line(gen, "gp_fill_far(o%lu, %lu, %luU);", name, length, gp_salt(gen));

	/* An inner struct, then an inner array, each read together with the outer one. */
	gp_open(gen, "");
	gp_line(gen, "struct Big gg%lu;", name);
	gp_begin(gen);
	gp_out(gen, "gp_fill_big(&gg%lu, ", name);
	gp_value(gen);
	gp_out(gen, ");\n");
	at = gp_below(gen, length);
	gp_line(gen, "op%lu[%lu] += gg%lu.w[%lu];", name, at, name, gp_below(gen, 16UL));
	gp_nested(gen, 1UL);
	gp_line(gen, "acc = acc * 31ULL + gp_big_sum(&gg%lu) + gp_sum(o%lu, %lu);", name, name, length);
	gp_close(gen);
	gp_array_block(gen, name, "j", 8UL + gp_below(gen, 90UL));
	gp_line(gen, "acc = acc * 31ULL + gp_sum(o%lu, %lu);", name, length);
	gp_close(gen);
}

/* Sibling blocks whose large objects may share a place in the frame. */
static void
gp_scope_siblings(
	struct gp_gen *gen,
	unsigned long name)
{
	unsigned long count;
	unsigned long i;
	int lucky;

	/* Several blocks side by side, arrays of different lengths and structs. */
	count = 2UL + gp_below(gen, 3UL);
	for (i = 0; i < count; i++) {
		lucky = gp_chance(gen, 60UL);
		if (lucky) {
			gp_array_block(gen, name * 10UL + i, "w", 8UL + gp_below(gen, 90UL));
			continue;
		}

		/* A block of a struct passed by address and by value. */
		gp_open(gen, "");
		gp_line(gen, "struct Big y%lu;", name * 10UL + i);
		gp_begin(gen);
		gp_out(gen, "gp_fill_big(&y%lu, ", name * 10UL + i);
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_line(gen, "acc += gp_big_sum(&y%lu);", name * 10UL + i);
		gp_begin(gen);
		gp_out(gen, "acc = acc * 31ULL + gp_take_big(y%lu, gp_mk_big(", name * 10UL + i);
		gp_value(gen);
		gp_out(gen, "));\n");
		gp_close(gen);
	}
}

/* Blocks under the cases of a switch, one falling into the next. */
static void
gp_scope_switch(
	struct gp_gen *gen,
	unsigned long name)
{
	unsigned long i;

	/* Three cases and a default, each with its own array. */
	gp_begin(gen);
	gp_out(gen, "switch ((u64)");
	gp_int(gen, GP_U32, 2);
	gp_out(gen, " %% 4ULL) {\n");
	for (i = 0; i < 3UL; i++) {
		gp_line(gen, "case %lu:", i);
		gen->indent++;
		gp_array_block(gen, name * 10UL + i, "v", 8UL + gp_below(gen, 90UL));
		if (i != 1UL)
			gp_line(gen, "break;");
		gen->indent--;
	}
	gp_line(gen, "default:");
	gen->indent++;
	gp_array_block(gen, name * 10UL + 3UL, "v", 8UL + gp_below(gen, 90UL));
	gp_line(gen, "break;");
	gen->indent--;
	gp_line(gen, "}");
}

/* An array declared in a loop body, filled again on every round. */
static void
gp_scope_loop(
	struct gp_gen *gen,
	unsigned long name)
{
	unsigned long length;
	unsigned long rounds;

	/* The body's array is new each round. */
	length = 16UL + gp_below(gen, 48UL);
	rounds = 2UL + gp_below(gen, 4UL);
	gp_open(gen, "");
	gp_line(gen, "int k%lu;", name);
	gp_line(gen, "for (k%lu = 0; k%lu < %lu; k%lu++) {", name, name, rounds, name);
	gen->indent++;
	gp_line(gen, "unsigned int t%lu[%lu];", name, length);
	gp_line(gen, "gp_fill(t%lu, %lu, %luU + (unsigned int)k%lu);", name, length, gp_salt(gen), name);
	gp_line(gen, "acc = acc * 31ULL + gp_sum_far(t%lu, %lu);", name, length);
	gp_array_block(gen, name * 10UL, "w", 8UL + gp_below(gen, 40UL));
	gp_line(gen, "acc = acc * 31ULL + gp_sum(t%lu, %lu);", name, length);
	gen->indent--;
	gp_line(gen, "}");
	gp_close(gen);
}

/* Large arrays and structs in blocks of different shapes. */
static void
gp_scope_unit(
	struct gp_gen *gen)
{
	unsigned long n;
	unsigned long form;

	/* Draws the shape. */
	n = gen->names++;
	form = gp_below(gen, 4UL);
	if (form == 0UL) {
		gp_scope_nested(gen, n);
	} else if (form == 1UL) {
		gp_scope_siblings(gen, n);
	} else if (form == 2UL) {
		gp_scope_switch(gen, n);
	} else {
		gp_scope_loop(gen, n);
	}
}

/* A backward goto that leaves a block and enters it again. */
static void
gp_goto_back(
	struct gp_gen *gen,
	unsigned long name)
{
	unsigned long length;
	unsigned long rounds;

	/* The counter lives outside the block the goto leaves. */
	length = 16UL + gp_below(gen, 48UL);
	rounds = 2UL + gp_below(gen, 3UL);
	gp_open(gen, "");
	gp_line(gen, "int k%lu = 0;", name);
	gp_line(gen, "again%lu:", name);
	gp_open(gen, "");
	gp_line(gen, "unsigned int r%lu[%lu];", name, length);
	gp_line(gen, "gp_fill_far(r%lu, %lu, %luU + (unsigned int)k%lu);", name, length, gp_salt(gen), name);
	gp_line(gen, "acc = acc * 31ULL + gp_sum(r%lu, %lu);", name, length);
	gp_nested(gen, 2UL);
	gp_line(gen, "if (++k%lu < %lu)", name, rounds);
	gp_line(gen, "\tgoto again%lu;", name);
	gp_close(gen);
	gp_line(gen, "acc += (u64)k%lu;", name);
	gp_close(gen);
}

/* A forward goto into a block past its declarations. */
static void
gp_goto_into(
	struct gp_gen *gen,
	unsigned long name)
{
	unsigned long first;
	unsigned long second;

	/* The outer array is filled before either path. */
	first = 16UL + gp_below(gen, 48UL);
	second = 16UL + gp_below(gen, 48UL);
	gp_open(gen, "");
	gp_line(gen, "unsigned int m%lu[%lu];", name, first);
	gp_line(gen, "gp_fill(m%lu, %lu, %luU);", name, first, gp_salt(gen));
	gp_begin(gen);
	gp_out(gen, "if (");
	gp_int(gen, GP_BOOL, 2);
	gp_out(gen, ")\n");
	gp_line(gen, "\tgoto in%lu;", name);
	gp_line(gen, "acc = acc * 31ULL + gp_sum(m%lu, %lu);", name, first);

	/* The inner array is written again after the label, which both paths reach. */
	gp_open(gen, "");
	gp_line(gen, "unsigned int e%lu[%lu];", name, second);
	gp_line(gen, "gp_fill(e%lu, %lu, %luU);", name, second, gp_salt(gen));
	gp_line(gen, "acc = acc * 31ULL + gp_sum(e%lu, %lu);", name, second);
	gp_line(gen, "in%lu:", name);
	gp_line(gen, "gp_fill_far(e%lu, %lu, %luU);", name, second, gp_salt(gen));
	gp_line(gen, "acc = acc * 31ULL + gp_sum(e%lu, %lu) + gp_sum(m%lu, %lu);", name, second, name, first);
	gp_nested(gen, 2UL);
	gp_close(gen);
	gp_close(gen);
}

/* A goto out of blocks that hold large objects. */
static void
gp_goto_out(
	struct gp_gen *gen,
	unsigned long name)
{
	unsigned long length;
	unsigned long other;

	/* Two blocks, each left early by a goto to the same label. */
	length = 16UL + gp_below(gen, 48UL);
	other = 16UL + gp_below(gen, 48UL);
	gp_open(gen, "");
	gp_line(gen, "unsigned int n%lu[%lu];", name, length);
	gp_line(gen, "gp_fill(n%lu, %lu, %luU);", name, length, gp_salt(gen));
	gp_open(gen, "");
	gp_line(gen, "struct Big fr%lu;", name);
	gp_begin(gen);
	gp_out(gen, "gp_fill_big(&fr%lu, ", name);
	gp_value(gen);
	gp_out(gen, ");\n");
	gp_line(gen, "if ((fr%lu.w[0] & 3U) == 0U)", name);
	gp_line(gen, "\tgoto out%lu;", name);
	gp_line(gen, "acc += gp_big_sum(&fr%lu);", name);
	gp_close(gen);
	gp_open(gen, "");
	gp_line(gen, "unsigned int y%lu[%lu];", name, other);
	gp_line(gen, "gp_fill_far(y%lu, %lu, %luU);", name, other, gp_salt(gen));
	gp_nested(gen, 1UL);
	gp_line(gen, "if ((y%lu[%lu] & 1U) != 0U)", name, gp_below(gen, other));
	gp_line(gen, "\tgoto out%lu;", name);
	gp_line(gen, "acc += gp_sum(y%lu, %lu);", name, other);
	gp_close(gen);
	gp_line(gen, "out%lu:", name);
	gp_line(gen, "acc = acc * 31ULL + gp_sum(n%lu, %lu);", name, length);
	gp_close(gen);
}

/* A goto out of two nested loops. */
static void
gp_goto_loops(
	struct gp_gen *gen,
	unsigned long name)
{
	unsigned long stop;

	/* The inner loop jumps past both loops on a test. */
	stop = gp_below(gen, 8UL);
	gp_open(gen, "");
	gp_line(gen, "int j%lu;", name);
	gp_line(gen, "int k%lu;", name);
	gp_line(gen, "for (j%lu = 0; j%lu < 3; j%lu++) {", name, name, name);
	gen->indent++;
	gp_line(gen, "for (k%lu = 0; k%lu < 4; k%lu++) {", name, name, name);
	gen->indent++;
	gp_accumulate(gen);
	gp_line(gen, "if ((u64)(j%lu * 4 + k%lu) == (acc %% 8ULL) + %luULL)", name, name, stop);
	gp_line(gen, "\tgoto done%lu;", name);
	gen->indent--;
	gp_line(gen, "}");
	gen->indent--;
	gp_line(gen, "}");
	gp_line(gen, "done%lu:", name);
	gp_line(gen, "acc = acc * 31ULL + (u64)j%lu * 16ULL + (u64)k%lu;", name, name);
	gp_close(gen);
}

/* A goto that enters or leaves blocks, or leaves loops. */
static void
gp_goto_unit(
	struct gp_gen *gen)
{
	unsigned long n;
	unsigned long form;

	/* Draws the shape. */
	n = gen->names++;
	form = gp_below(gen, 4UL);
	if (form == 0UL) {
		gp_goto_back(gen, n);
	} else if (form == 1UL) {
		gp_goto_into(gen, n);
	} else if (form == 2UL) {
		gp_goto_out(gen, n);
	} else {
		gp_goto_loops(gen, n);
	}
}

/* Compound literals whose address is used later in the same block. */
static void
gp_compound_unit(
	struct gp_gen *gen)
{
	unsigned long n;
	unsigned long i;

	/* A struct literal and an array literal, both pointed at. */
	n = gen->names++;
	gp_open(gen, "");
	gp_begin(gen);
	gp_out(gen, "struct Pk *cp%lu = &(struct Pk){ ", n);
	gp_int(gen, GP_I32, 2);
	gp_out(gen, ", ");
	gp_int(gen, GP_I64, 2);
	gp_out(gen, " };\n");
	gp_begin(gen);
	gp_out(gen, "unsigned int *ca%lu = (unsigned int[8]){ ", n);
	for (i = 0; i < 6UL; i++) {
		if (i > 0UL)
			gp_out(gen, ", ");
		gp_int(gen, GP_U32, 1);
	}
	gp_out(gen, " };\n");

	/* Other blocks with large objects come and go while the literals live. */
	gp_array_block(gen, n * 10UL, "cw", 8UL + gp_below(gen, 90UL));
	gp_line(gen, "cp%lu->a = (int)((unsigned int)cp%lu->a + ca%lu[%lu]);", n, n, n, gp_below(gen, 8UL));
	gp_line(gen, "ca%lu[%lu] ^= (unsigned int)cp%lu->b;", n, gp_below(gen, 8UL), n);
	gp_line(gen, "acc += gp_pk_sum(*cp%lu) + gp_sum(ca%lu, 8);", n, n);

	/* A literal passed by value and by address, built again each round of a loop. */
	gp_begin(gen);
	gp_out(gen, "acc += gp_big_sum(&(struct Big){ .d = %lu, .w = { [3] = ", gp_below(gen, 1000UL));
	gp_int(gen, GP_U32, 2);
	gp_out(gen, ", [15] = %luU } });\n", gp_salt(gen));
	gp_line(gen, "{");
	gen->indent++;
	gp_line(gen, "int k%lu;", n);
	gp_line(gen, "for (k%lu = 0; k%lu < 3; k%lu++) {", n, n, n);
	gen->indent++;
	gp_line(gen, "int *ip%lu = (int[4]){ k%lu, k%lu + 1 };", n, n, n);
	gp_begin(gen);
	gp_out(gen, "ip%lu[1] = (int)((unsigned int)ip%lu[1] + (unsigned int)", n, n);
	gp_int(gen, GP_U16, 2);
	gp_out(gen, ");\n");
	gp_line(gen, "acc = acc * 31ULL + (u64)ip%lu[1] + (u64)ip%lu[(unsigned int)acc %% 4U];", n, n);
	gp_line(gen, "acc += gp_take2((struct Pk){ k%lu, ip%lu[1] }, *cp%lu);", n, n, n);
	gen->indent--;
	gp_line(gen, "}");
	gp_close(gen);
	gp_close(gen);
}

/* Statement expressions whose values are structs or sums of large arrays. */
static void
gp_stmtexpr_unit(
	struct gp_gen *gen)
{
	unsigned long n;
	unsigned long first;
	unsigned long second;

	/* A struct made inside a statement expression and copied out. */
	n = gen->names++;
	first = 8UL + gp_below(gen, 60UL);
	second = 8UL + gp_below(gen, 60UL);
	gp_open(gen, "");
	gp_begin(gen);
	gp_out(gen, "struct Big t%lu = ({ struct Big y%lu; gp_fill_big(&y%lu, ", n, n, n);
	gp_value(gen);
	gp_out(gen, "); y%lu.c = (signed char)", n);
	gp_int(gen, GP_U32, 2);
	gp_out(gen, "; y%lu; });\n", n);
	gp_line(gen, "acc += gp_big_sum(&t%lu);", n);

	/* Two statement expressions as the arguments of one call. */
	gp_begin(gen);
	gp_out(gen, "acc += gp_take2(({ struct Pk ar%lu = gp_mk_pk(", n);
	gp_value(gen);
	gp_out(gen, "); ar%lu; }), ({ struct Pk br%lu; br%lu.a = ", n, n, n);
	gp_int(gen, GP_I32, 2);
	gp_out(gen, "; br%lu.b = ", n);
	gp_int(gen, GP_I64, 2);
	gp_out(gen, "; br%lu; }));\n", n);

	/* Two statement expressions with arrays added together. */
	gp_line(gen, "acc += ({ unsigned int w%lu[%lu]; gp_fill(w%lu, %lu, %luU); gp_sum(w%lu, %lu); })",
		n, first, n, first, gp_salt(gen), n, first);
	gp_line(gen, "\t+ ({ unsigned int v%lu[%lu]; gp_fill_far(v%lu, %lu, %luU); gp_sum_far(v%lu, %lu); });",
		n, second, n, second, gp_salt(gen), n, second);

	/* A struct variable replaced by a value made from itself. */
	gp_begin(gen);
	gp_out(gen, "pk0 = ({ struct Pk zr%lu = pk0; zr%lu.a = (int)((unsigned int)zr%lu.a ^ ", n, n, n);
	gp_int(gen, GP_U32, 2);
	gp_out(gen, "); zr%lu; });\n", n);
	gp_line(gen, "acc += gp_pk_sum(pk0);");
	gp_nested(gen, 1UL);
	gp_close(gen);
}

/* Reads and writes volatile objects, whose accesses a compiler must keep. */
static void
gp_volatile_unit(
	struct gp_gen *gen)
{
	unsigned long n;
	unsigned long choice;
	unsigned long rounds;

	/* Draws the form. */
	n = gen->names++;
	choice = gp_below(gen, 4UL);
	rounds = 2UL + gp_below(gen, 4UL);

	if (choice == 0UL) {
		/* A write and two reads. */
		gp_begin(gen);
		gp_out(gen, "vg0 = ");
		gp_int(gen, GP_U32, 2);
		gp_out(gen, ";\n");
		gp_line(gen, "acc += vg0;");
		gp_line(gen, "acc = acc * 31ULL + vg0;");
	} else if (choice == 1UL) {
		/* Updates of a wide and a narrow one. */
		gp_begin(gen);
		gp_out(gen, "vg1 ^= ");
		gp_int(gen, GP_U64, 2);
		gp_out(gen, ";\n");
		gp_begin(gen);
		gp_out(gen, "vg2 = ");
		gp_int(gen, GP_I8, 2);
		gp_out(gen, ";\n");
		gp_line(gen, "vg3++;");
		gp_line(gen, "acc += vg1 + (u64)(long long)vg2 + vg3;");
	} else if (choice == 2UL) {
		/* A volatile local read twice. */
		gp_open(gen, "");
		gp_begin(gen);
		gp_out(gen, "volatile int t%lu = ", n);
		gp_int(gen, GP_I32, 2);
		gp_out(gen, ";\n");
		gp_line(gen, "acc += (u64)(unsigned int)t%lu + (u64)(unsigned int)t%lu;", n, n);
		gp_close(gen);
	} else {
		/* A loop that reads and writes the volatile each round. */
		gp_open(gen, "");
		gp_line(gen, "int k%lu;", n);
		gp_line(gen, "for (k%lu = 0; k%lu < %lu; k%lu++) {", n, n, rounds, n);
		gen->indent++;
		gp_line(gen, "vg0 = vg0 + 1U;");
		gp_line(gen, "acc = acc * 31ULL + vg0 + vg1;");
		gen->indent--;
		gp_line(gen, "}");
		gp_close(gen);
	}
}

/* A switch with dense or sparse cases, some falling through. */
static void
gp_switch_unit(
	struct gp_gen *gen)
{
	static const int types[] = { GP_I32, GP_U8, GP_I64, GP_U32 };
	long values[GP_MAX_CASES];
	unsigned long count;
	unsigned long i;
	unsigned long j;
	unsigned long sparse;
	long base;
	long value;
	int type;
	int duplicate;
	unsigned long n;
	int lucky;

	/* Draws the type of the selector, the number of cases and their spacing. */
	type = types[gp_below(gen, 4UL)];
	count = 3UL + gp_below(gen, (unsigned long)GP_MAX_CASES - 3UL);
	sparse = gp_below(gen, 2UL);
	base = (long)gp_below(gen, 20UL) - 8L;

	/* The case values are distinct: consecutive from the base, or spread out. */
	for (i = 0; i < count; i++) {
		value = base + (long)i;
		if (sparse) {
			do {
				value = (long)gp_below(gen, 2000UL) - 1000L;
				duplicate = 0;
				for (j = 0; j < i; j++) {
					if (values[j] == value)
						duplicate = 1;
				}
			} while (duplicate);
		}

		/* A selector of an unsigned type has no negative case. */
		if (type == GP_U8 || type == GP_U32) {
			if (sparse) {
				value = (value + 1000L) % 256L;
			} else {
				value = base + (long)i + 8L;
			}
		}

		/* The reduction of a sparse value may repeat one: the list stops there. */
		duplicate = 0;
		for (j = 0; j < i; j++) {
			if (values[j] == value)
				duplicate = 1;
		}
		if (duplicate) {
			count = i;
			break;
		}
		values[i] = value;
	}

	/* The values are also kept in a table, so the selector can hit a case. */
	n = gen->names++;
	gp_open(gen, "");
	gp_begin(gen);
	gp_out(gen, "static const long long sv%lu[%lu] = { ", n, count);
	for (i = 0; i < count; i++) {
		if (i > 0UL)
			gp_out(gen, ", ");
		gp_out(gen, "%ldLL", values[i]);
	}
	gp_out(gen, " };\n");

	/* The selector is mostly one of the values, else any value of the type. */
	gp_begin(gen);
	lucky = gp_chance(gen, 70UL);
	if (lucky) {
		gp_out(gen, "switch ((%s)sv%lu[(u64)", gp_type_names[type], n);
		gp_int(gen, GP_U32, 2);
		gp_out(gen, " %% %luULL]) {\n", count);
	} else {
		gp_out(gen, "switch (");
		gp_int(gen, type, 2);
		gp_out(gen, ") {\n");
	}

	/* Each case does its own work; some run into the next. */
	for (i = 0; i < count; i++) {
		gp_line(gen, "case %ldLL:", values[i]);
		gen->indent++;
		gp_accumulate(gen);
		lucky = gp_chance(gen, 25UL);
		if (!lucky)
			gp_line(gen, "break;");
		gen->indent--;
	}

	/* The default case is there most of the time. */
	lucky = gp_chance(gen, 75UL);
	if (lucky) {
		gp_line(gen, "default:");
		gen->indent++;
		gp_line(gen, "acc = acc * 31ULL + %luULL;", gp_salt(gen));
		gp_line(gen, "break;");
		gen->indent--;
	}
	gp_line(gen, "}");
	gp_close(gen);
}

/* Writes one argument of the variadic call, matching its kind letter. */
static void
gp_vararg_argument(
	struct gp_gen *gen,
	char kind)
{
	/* The type passed is exactly the type va_arg reads. */
	switch (kind) {
	case 'i':
		gp_int(gen, GP_I32, 2);
		break;
	case 'u':
		gp_int(gen, GP_U32, 2);
		break;
	case 'l':
		gp_int(gen, GP_I64, 2);
		break;
	case 'q':
		gp_int(gen, GP_U64, 2);
		break;
	case 'd':
		gp_flt(gen, GP_DBL, 2);
		break;
	case 'p':
		gp_out(gen, "gp_mk_pk(");
		gp_value(gen);
		gp_out(gen, ")");
		break;
	case 'f':
		gp_out(gen, "gp_mk_fp(");
		gp_value(gen);
		gp_out(gen, ")");
		break;
	case 'm':
		gp_out(gen, "gp_mk_mx(");
		gp_value(gen);
		gp_out(gen, ")");
		break;
	case 'b':
		gp_out(gen, "gp_mk_big(");
		gp_value(gen);
		gp_out(gen, ")");
		break;
	default:
		gp_out(gen, "ga");
		break;
	}
}

/* A call of the variadic function with many arguments of mixed kinds. */
static void
gp_vararg_unit(
	struct gp_gen *gen)
{
	static const char integer_kinds[] = "iuulqlqpab";
	static const char float_kinds[] = "iulqpabdddfm";
	const char *kinds;
	char chosen[GP_MAX_VARARGS + 1];
	unsigned long count;
	unsigned long i;
	unsigned long length;

	/* Draws the kinds, floating ones only when floating is on. */
	kinds = integer_kinds;
	if (gen->enabled[GP_FLOAT])
		kinds = float_kinds;
	length = (unsigned long)strlen(kinds);
	count = 1UL + gp_below(gen, (unsigned long)GP_MAX_VARARGS);
	for (i = 0; i < count; i++)
		chosen[i] = kinds[gp_below(gen, length)];
	chosen[count] = '\0';

	/* The call, with the kind string first. */
	gp_begin(gen);
	gp_out(gen, "acc = acc * 31ULL + gp_va(\"%s\"", chosen);
	for (i = 0; i < count; i++) {
		gp_out(gen, ", ");
		gp_vararg_argument(gen, chosen[i]);
	}
	gp_out(gen, ");\n");
}

/* Variable length arrays, read, passed to a function and left by a goto. */
static void
gp_vla_unit(
	struct gp_gen *gen)
{
	unsigned long n;
	unsigned long form;
	unsigned long salt;

	/* Draws the shape; the length is at least 1. */
	n = gen->names++;
	form = gp_below(gen, 3UL);
	salt = gp_salt(gen);
	gp_open(gen, "");
	gp_begin(gen);
	gp_out(gen, "int n%lu = 1 + (int)((u64)", n);
	gp_int(gen, GP_U32, 2);
	gp_out(gen, " %% 40ULL);\n");

	if (form == 0UL) {
		/* One array, summed in place and through a parameter. */
		gp_line(gen, "unsigned int v%lu[n%lu];", n, n);
		gp_line(gen, "gp_fill_far(v%lu, n%lu, %luU);", n, n, salt);
		gp_line(gen, "acc += gp_sum(v%lu, n%lu) + (u64)sizeof(v%lu) + gp_sum_vla(n%lu, v%lu);", n, n, n, n, n);
		gp_nested(gen, 2UL);
		gp_line(gen, "acc += gp_sum(v%lu, n%lu);", n, n);
	} else if (form == 1UL) {
		/* A two-dimensional array and a row address. */
		gp_line(gen, "unsigned int m%lu[n%lu][5];", n, n);
		gp_line(gen, "int k%lu;", n);
		gp_line(gen, "for (k%lu = 0; k%lu < n%lu; k%lu++)", n, n, n, n);
		gp_line(gen, "\tgp_fill(m%lu[k%lu], 5, %luU + (unsigned int)k%lu);", n, n, salt, n);
		gp_line(gen, "for (k%lu = 0; k%lu < n%lu; k%lu++)", n, n, n, n);
		gp_line(gen, "\tacc = acc * 31ULL + m%lu[k%lu][k%lu %% 5] + gp_sum(m%lu[k%lu], 5);", n, n, n, n, n);
		gp_line(gen, "acc += (u64)sizeof(m%lu);", n);
	} else {
		/* Arrays of changing length in a loop, left early by a goto. */
		gp_line(gen, "int k%lu;", n);
		gp_line(gen, "for (k%lu = 0; k%lu < 4; k%lu++) {", n, n, n);
		gen->indent++;
		gp_line(gen, "unsigned int w%lu[n%lu + k%lu];", n, n, n);
		gp_line(gen, "gp_fill(w%lu, n%lu + k%lu, %luU);", n, n, n, salt);
		gp_line(gen, "acc = acc * 31ULL + gp_sum_far(w%lu, n%lu + k%lu);", n, n, n);
		gp_line(gen, "if ((acc & 7ULL) == %luULL)", gp_below(gen, 8UL));
		gp_line(gen, "\tgoto left%lu;", n);
		gen->indent--;
		gp_line(gen, "}");
		gp_line(gen, "left%lu:", n);
		gp_line(gen, "acc += (u64)n%lu;", n);
	}

	gp_close(gen);
}

/* Inlined callees with large objects, called from two places. */
static void
gp_inline_unit(
	struct gp_gen *gen)
{
	unsigned long n;
	unsigned long form;
	unsigned long length;

	/* Draws the shape. */
	n = gen->names++;
	form = gp_below(gen, 3UL);
	length = 8UL + gp_below(gen, 40UL);

	if (form == 0UL) {
		/* Two calls within one expression. */
		gp_begin(gen);
		gp_out(gen, "acc += gp_inl_array(");
		gp_value(gen);
		gp_out(gen, ") * 31ULL + gp_inl_array(");
		gp_value(gen);
		gp_out(gen, ");\n");
	} else if (form == 1UL) {
		/* Calls in sibling blocks while another array of the caller is live. */
		gp_open(gen, "");
		gp_line(gen, "unsigned int ic%lu[%lu];", n, length);
		gp_line(gen, "gp_fill(ic%lu, %lu, %luU);", n, length, gp_salt(gen));
		gp_open(gen, "");
		gp_begin(gen);
		gp_out(gen, "acc += gp_inl_struct(");
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_close(gen);
		gp_open(gen, "");
		gp_begin(gen);
		gp_out(gen, "acc += gp_inl_struct(");
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_close(gen);
		gp_line(gen, "acc = acc * 31ULL + gp_sum(ic%lu, %lu);", n, length);
		gp_close(gen);
	} else {
		/* A callee reading the caller's array into its own. */
		gp_open(gen, "");
		gp_line(gen, "unsigned int is%lu[%lu];", n, length);
		gp_line(gen, "gp_fill(is%lu, %lu, %luU);", n, length, gp_salt(gen));
		gp_line(gen, "acc += gp_inl_copy(is%lu, %lu);", n, length);
		gp_nested(gen, 1UL);
		gp_line(gen, "acc += gp_inl_copy(is%lu, %lu) * 3ULL;", n, length - 3UL);
		gp_close(gen);
	}
}

/* Structs passed by value, returned, copied and passed two at a time. */
static void
gp_struct_unit(
	struct gp_gen *gen)
{
	unsigned long n;
	unsigned long form;
	unsigned long i;
	unsigned long j;

	/* Draws the form; the floating structs only when floating is on. */
	n = gen->names++;
	form = gp_below(gen, 4UL);
	if (form == 3UL && !gen->enabled[GP_FLOAT])
		form = 0UL;

	if (form == 0UL) {
		/* Small structs from calls into a call. */
		gp_begin(gen);
		gp_out(gen, "pk0 = gp_mk_pk(");
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_begin(gen);
		gp_out(gen, "acc += gp_take2(pk0, gp_mk_pk(");
		gp_value(gen);
		gp_out(gen, ")) + gp_take2(gp_mk_pk(");
		gp_value(gen);
		gp_out(gen, "), gp_mk_pk(");
		gp_value(gen);
		gp_out(gen, "));\n");
		gp_line(gen, "acc += (u64)gp_mk_pk(acc).b;");
	} else if (form == 1UL) {
		/* Large structs in and out, and a member of a call's result. */
		gp_begin(gen);
		gp_out(gen, "big0 = gp_mk_big(");
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_begin(gen);
		gp_out(gen, "acc += gp_take_big(big0, gp_mk_big(");
		gp_value(gen);
		gp_out(gen, "));\n");
		gp_begin(gen);
		gp_out(gen, "acc += (u64)gp_mk_big(");
		gp_value(gen);
		gp_out(gen, ").t + gp_big_sum(&big0);\n");
	} else if (form == 2UL) {
		/* An array of structs, copied between elements. */
		i = gp_below(gen, 3UL);
		j = gp_below(gen, 3UL);
		if (i == j)
			j = (i + 1UL) % 3UL;
		gp_open(gen, "");
		gp_line(gen, "struct Big ar%lu[3];", n);
		gp_line(gen, "ar%lu[0] = big0;", n);
		gp_begin(gen);
		gp_out(gen, "ar%lu[1] = gp_mk_big(", n);
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_line(gen, "ar%lu[2] = ar%lu[%lu];", n, n, i % 2UL);
		gp_line(gen, "ar%lu[%lu] = ar%lu[%lu];", n, i, n, j);
		gp_line(gen, "ar%lu[%lu].w[%lu] += 17U;", n, j, gp_below(gen, 16UL));
		gp_line(gen, "big0 = ar%lu[%lu];", n, i);
		gp_line(gen, "acc += gp_big_sum(&big0) + gp_big_sum(&ar%lu[%lu]);", n, j);
		gp_close(gen);
	} else {
		/* Floating and mixed structs. */
		gp_begin(gen);
		gp_out(gen, "fp0 = gp_mk_fp(");
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_begin(gen);
		gp_out(gen, "mx0 = gp_mk_mx(");
		gp_value(gen);
		gp_out(gen, ");\n");
		gp_line(gen, "fp0.x = dclamp(fp0.x + fp0.y);");
		gp_line(gen, "acc += gp_fp_sum(fp0) + gp_mx_sum(mx0) + gp_fp_sum(gp_mk_fp(acc));");
		gp_line(gen, "mx0.x = fclamp(mx0.x * 0.5f + (float)mx0.y / 8.0f);");
		gp_line(gen, "acc += fbits(mx0.x);");
	}
}

/* Writes the struct types, with random bit-field widths. */
static void
gp_types(
	struct gp_gen *gen)
{
	unsigned long widths[5];
	int zero;

	/* The plain struct types. */
	gp_out(gen, "struct Pk { int a; long long b; };\n");
	if (gen->enabled[GP_FLOAT]) {
		gp_out(gen, "struct Fp { double x; float y; };\n");
		gp_out(gen, "struct Mx { float x; int y; };\n");
		gp_out(gen, "typedef double gp_real;\n");
		gp_out(gen, "static u64 gp_real_bits(gp_real r) { return dbits(r); }\n");
	} else {
		gp_out(gen, "typedef u64 gp_real;\n");
		gp_out(gen, "static u64 gp_real_bits(gp_real r) { return r; }\n");
	}
	gp_out(gen, "struct Big { unsigned int w[16]; gp_real d; signed char c; short t; };\n");

	/* The bit-field struct: widths of every member are drawn. */
	widths[0] = 2UL + gp_below(gen, 30UL);
	widths[1] = 1UL + gp_below(gen, 31UL);
	widths[2] = 2UL + gp_below(gen, 30UL);
	widths[3] = 33UL + gp_below(gen, 31UL);
	widths[4] = 1UL + gp_below(gen, 31UL);
	zero = gp_chance(gen, 30UL);
	gp_out(gen, "struct Bf { signed int sa : %lu; unsigned int ua : %lu; _Bool ba : 1;\n", widths[0], widths[1]);
	if (zero)
		gp_out(gen, "\tunsigned int : 0;\n");
	gp_out(gen, "\tsigned int sb : %lu; unsigned long long ub : %lu; unsigned char pad; unsigned int uc : %lu; unsigned short h; };\n",
		widths[2], widths[3], widths[4]);
	gp_out(gen, "static u64 gp_bf_sum(struct Bf v)\n{\n");
	gp_out(gen, "\tu64 h = (u64)(long long)v.sa * 31ULL + (u64)v.ua;\n");
	gp_out(gen, "\th = h * 31ULL + (u64)v.ba * 3ULL + (u64)(long long)v.sb;\n");
	gp_out(gen, "\th = h * 31ULL + (u64)v.ub + (u64)v.uc * 7ULL + (u64)v.h;\n");
	gp_out(gen, "\treturn h;\n}\n");
}

/* Writes the global objects with their initial values. */
static void
gp_globals(
	struct gp_gen *gen)
{
	int type;
	unsigned long i;

	/* One global of each scalar type. */
	for (type = 0; type < GP_TYPE_COUNT; type++) {
		if ((type == GP_FLT || type == GP_DBL) && !gen->enabled[GP_FLOAT])
			continue;
		gp_out(gen, "static %s g%s = ", gp_type_names[type], gp_local_prefixes[type]);
		gp_constant(gen, type);
		gp_out(gen, ";\n");
	}

	/* The global array, every element initialized. */
	gp_out(gen, "static unsigned int ga[64] = { ");
	for (i = 0; i < 64UL; i++) {
		if (i > 0UL)
			gp_out(gen, ", ");
		gp_out(gen, "%luU", gp_salt(gen));
	}
	gp_out(gen, " };\n");

	/* The volatile objects, the bit-field and the large struct. */
	gp_out(gen, "static volatile unsigned int vg0 = 3U;\n");
	gp_out(gen, "static volatile u64 vg1 = 5ULL;\n");
	gp_out(gen, "static volatile signed char vg2 = -7;\n");
	gp_out(gen, "static volatile unsigned short vg3 = 9;\n");
	gp_out(gen, "static struct Bf gbf = { -1, 1U, 1, 2, 3ULL, 4, 5U, 6 };\n");
}

/* Writes the variadic function, with the floating cases only when floating is on. */
static void
gp_vararg_function(
	struct gp_gen *gen)
{
	/* The head, the floating cases and the end. */
	gp_lines(gen, gp_vararg_head, sizeof(gp_vararg_head) / sizeof(gp_vararg_head[0]));
	if (gen->enabled[GP_FLOAT])
		gp_lines(gen, gp_vararg_float, sizeof(gp_vararg_float) / sizeof(gp_vararg_float[0]));
	gp_lines(gen, gp_vararg_tail, sizeof(gp_vararg_tail) / sizeof(gp_vararg_tail[0]));
}

/* Draws the type of one parameter of a generated function. */
static int
gp_param_type(
	struct gp_gen *gen)
{
	unsigned long choice;
	int type;

	/* A quarter of the parameters are structs. */
	choice = gp_below(gen, 100UL);
	if (choice < 8UL)
		return GP_PARAM_PK;
	if (choice < 14UL)
		return GP_PARAM_BIG;
	if (choice < 20UL && gen->enabled[GP_FLOAT])
		return GP_PARAM_FP;

	/* The rest are scalars; floating ones only when floating is on. */
	type = (int)gp_below(gen, (unsigned long)GP_TYPE_COUNT);
	if ((type == GP_FLT || type == GP_DBL) && !gen->enabled[GP_FLOAT])
		type = GP_I64;

	/* Reports it. */
	return type;
}

/* Writes one argument of a call of a generated function. */
static void
gp_argument(
	struct gp_gen *gen,
	int type)
{
	unsigned long value;

	/* A struct is made by its maker from a constant. */
	value = gp_salt(gen);
	if (type == GP_PARAM_PK) {
		gp_out(gen, "gp_mk_pk(%luULL)", value);
	} else if (type == GP_PARAM_FP) {
		gp_out(gen, "gp_mk_fp(%luULL)", value);
	} else if (type == GP_PARAM_BIG) {
		gp_out(gen, "gp_mk_big(%luULL)", value);
	} else {
		gp_constant(gen, type);
	}
}

/* Declares the locals of a function; the parameters seed the first of their types. */
static void
gp_locals(
	struct gp_gen *gen,
	const int *params,
	int param_count)
{
	int type;
	int i;
	unsigned long which;

	/* The accumulator of the function. */
	gp_line(gen, "u64 acc = %luULL;", gp_salt(gen));

	/* Two locals of each scalar type, each initialized. */
	for (type = 0; type < GP_TYPE_COUNT; type++) {
		if ((type == GP_FLT || type == GP_DBL) && !gen->enabled[GP_FLOAT])
			continue;
		for (which = 0; which < 2UL; which++) {
			gp_begin(gen);
			gp_out(gen, "%s %s%lu = ", gp_type_names[type], gp_local_prefixes[type], which);
			gp_constant(gen, type);
			gp_out(gen, ";\n");
		}
	}

	/* The struct locals. */
	gp_line(gen, "struct Pk pk0 = gp_mk_pk(%luULL);", gp_salt(gen));
	gp_line(gen, "struct Big big0 = gp_mk_big(%luULL);", gp_salt(gen));
	gp_line(gen, "struct Bf bf0 = { 1, 2U, 0, -3, 4ULL, 5, 6U, 7 };");
	if (gen->enabled[GP_FLOAT]) {
		gp_line(gen, "struct Fp fp0 = gp_mk_fp(%luULL);", gp_salt(gen));
		gp_line(gen, "struct Mx mx0 = gp_mk_mx(%luULL);", gp_salt(gen));
	}

	/* The parameters replace locals of their own types or are folded in. */
	for (i = 0; i < param_count; i++) {
		if (params[i] == GP_PARAM_PK) {
			gp_line(gen, "acc += gp_pk_sum(a%d);", i);
			gp_line(gen, "pk0 = a%d;", i);
		} else if (params[i] == GP_PARAM_BIG) {
			gp_line(gen, "acc += gp_big_sum(&a%d);", i);
			gp_line(gen, "big0 = a%d;", i);
		} else if (params[i] == GP_PARAM_FP) {
			gp_line(gen, "acc += gp_fp_sum(a%d);", i);
			gp_line(gen, "fp0 = a%d;", i);
		} else {
			gp_line(gen, "%s%lu = a%d;", gp_local_prefixes[params[i]], (unsigned long)(i % 2), i);
		}
	}
}

/* Writes function number index: its locals, statements and result. */
static void
gp_function(
	struct gp_gen *gen,
	unsigned long index,
	const int *params,
	int param_count)
{
	static const char *const struct_names[] = { "struct Pk", "struct Fp", "struct Big" };
	unsigned long count;
	unsigned long i;
	int type;
	int k;

	/* The header with its parameter list. */
	gp_out(gen, "static u64 f%lu(", index);
	if (param_count == 0)
		gp_out(gen, "void");
	for (k = 0; k < param_count; k++) {
		if (k > 0)
			gp_out(gen, ", ");
		if (params[k] >= GP_TYPE_COUNT) {
			gp_out(gen, "%s a%d", struct_names[params[k] - GP_TYPE_COUNT], k);
		} else {
			gp_out(gen, "%s a%d", gp_type_names[params[k]], k);
		}
	}
	gp_out(gen, ")\n{\n");
	gen->indent = 1;
	gen->depth = 0;
	gen->loops = 0;
	gp_locals(gen, params, param_count);

	/* The statements of the function. */
	count = 4UL + gp_below(gen, 6UL);
	for (i = 0; i < count; i++)
		gp_unit(gen);

	/* Every local ends in the result. */
	for (type = 0; type < GP_INTEGER_TYPES; type++) {
		gp_line(gen, "acc = acc * 31ULL + (u64)(long long)%s0 + (u64)(long long)%s1;",
			gp_local_prefixes[type], gp_local_prefixes[type]);
	}
	if (gen->enabled[GP_FLOAT]) {
		gp_line(gen, "acc = acc * 31ULL + fbits(x0) + fbits(x1) * 3ULL;");
		gp_line(gen, "acc = acc * 31ULL + dbits(d0) + dbits(d1) * 3ULL;");
		gp_line(gen, "acc = acc * 31ULL + gp_fp_sum(fp0) + gp_mx_sum(mx0);");
	}
	gp_line(gen, "acc = acc * 31ULL + gp_pk_sum(pk0) + gp_big_sum(&big0) + gp_bf_sum(bf0);");
	gp_line(gen, "return acc;");
	gp_out(gen, "}\n");
	gen->indent = 0;
}

/* Writes the whole program: the helpers, the functions and main. */
static void
gp_program(
	struct gp_gen *gen)
{
	static int params[GP_MAX_FUNCTIONS][GP_MAX_PARAMS];
	int param_counts[GP_MAX_FUNCTIONS];
	unsigned long i;
	int k;
	int type;

	/* The fixed helpers, the types and the globals. */
	gp_lines(gen, gp_preamble, sizeof(gp_preamble) / sizeof(gp_preamble[0]));
	gp_types(gen);
	gp_lines(gen, gp_helpers, sizeof(gp_helpers) / sizeof(gp_helpers[0]));
	if (gen->enabled[GP_FLOAT])
		gp_lines(gen, gp_float_helpers, sizeof(gp_float_helpers) / sizeof(gp_float_helpers[0]));
	gp_lines(gen, gp_inline_helpers, sizeof(gp_inline_helpers) / sizeof(gp_inline_helpers[0]));
	gp_lines(gen, gp_narrow_helpers, sizeof(gp_narrow_helpers) / sizeof(gp_narrow_helpers[0]));
	gp_vararg_function(gen);
	gp_globals(gen);

	/* The functions, with their parameter types kept for main. */
	gen->functions = (unsigned long)GP_MIN_FUNCTIONS + gp_below(gen, (unsigned long)(GP_MAX_FUNCTIONS - GP_MIN_FUNCTIONS + 1));
	for (i = 0; i < gen->functions; i++) {
		param_counts[i] = (int)gp_below(gen, (unsigned long)GP_MAX_PARAMS + 1UL);
		for (k = 0; k < param_counts[i]; k++)
			params[i][k] = gp_param_type(gen);
		gp_function(gen, i, params[i], param_counts[i]);
	}

	/* main calls each function once and prints the running checksum. */
	gp_out(gen, "int main(void)\n{\n");
	gen->indent = 1;
	for (i = 0; i < gen->functions; i++) {
		gp_begin(gen);
		gp_out(gen, "mix(f%lu(", i);
		for (k = 0; k < param_counts[i]; k++) {
			if (k > 0)
				gp_out(gen, ", ");
			gp_argument(gen, params[i][k]);
		}
		gp_out(gen, "));\n");
		gp_line(gen, "printf(\"f%lu %%llu\\n\", gsum);", i);
	}

	/* Then the final state of the globals. */
	for (type = 0; type < GP_INTEGER_TYPES; type++)
		gp_line(gen, "mix((u64)(long long)g%s);", gp_local_prefixes[type]);
	gp_line(gen, "mix(gp_sum(ga, 64) + gp_bf_sum(gbf));");
	gp_line(gen, "mix(vg0 + vg1 + (u64)(long long)vg2 + vg3);");
	gp_line(gen, "printf(\"end %%llu\\n\", gsum);");
	gp_line(gen, "return 0;");
	gp_out(gen, "}\n");
	gen->indent = 0;
}

/* Writes the number of statements of each kind, and the numbers used, to the standard error. */
static void
gp_stats(
	const struct gp_gen *gen)
{
	int kind;

	/* One line for each kind, then the total of numbers used. */
	for (kind = 0; kind < GP_KIND_COUNT; kind++)
		fprintf(stderr, "%s %lu\n", gp_kind_names[kind], gen->counts[kind]);
	fprintf(stderr, "functions %lu\n", gen->functions);
	fprintf(stderr, "units %lu\n", gen->unit_next);
}
