/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Preprocessing directives (C90 6.8.1 to 6.8.7), include search, the
 * run's lifetime, and the reader that pp_next expands.
 *
 * pp_read_raw returns tokens from pushed contexts first, then from the
 * #embed expansion being read, then from the innermost file, carrying out every directive line on the way; pp_next adds
 * macro expansion.  Include files are searched in the including file's
 * directory (for "..." names), then -I, -isystem and the standard
 * directory; a file with #pragma once or a closed include guard is not read
 * twice.  The predefined macros of each target are a static table here,
 * because the cpp program does not link the driver.
 *
 * Each file keeps its own stack of open #if groups, so a group cannot be
 * closed by another file.  A group that is not taken is read line by line
 * without lexing its text beyond the first token, so that quotes in skipped
 * text are not diagnosed.  A file whose whole text is one "#ifndef NAME"
 * group is remembered as guarded by NAME and is not opened again while NAME
 * is defined; the result is the same as reading it, only faster.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/stat.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/* The kinds of #if line directive_if handles. */
#define PP_DIR_IF	0
#define PP_DIR_IFDEF	1
#define PP_DIR_IFNDEF	2

/*
 * What a source file is known to be, for the include-guard shortcut: nothing
 * decided yet, inside the one group that spans the file, past the end of that
 * group, or not a guarded file.
 */
#define GUARD_UNDECIDED	0
#define GUARD_OPEN	1
#define GUARD_CLOSED	2
#define GUARD_NONE	3

/*
 * What a #pragma line (or the text of a _Pragma operator) is to the
 * preprocessor: #pragma once, an OpenMP directive, a loop pragma or an
 * options pragma that goes to the front end, a #pragma pack line, which is
 * warned about because packing is not carried out, or any other line.
 */
enum pragma_class {
	PRAGMA_ONCE,
	PRAGMA_OMP,
	PRAGMA_LOOP,
	PRAGMA_OPTIONS,
	PRAGMA_PACK,
	PRAGMA_OTHER
};

/*
 * The directives this preprocessor knows by name.
 */
enum directive_kind {
	DIRECTIVE_UNKNOWN,
	DIRECTIVE_DEFINE,
	DIRECTIVE_UNDEF,
	DIRECTIVE_INCLUDE,
	DIRECTIVE_INCLUDE_NEXT,
	DIRECTIVE_IF,
	DIRECTIVE_IFDEF,
	DIRECTIVE_IFNDEF,
	DIRECTIVE_ELIF,
	DIRECTIVE_ELSE,
	DIRECTIVE_ENDIF,
	DIRECTIVE_LINE,
	DIRECTIVE_ERROR,
	DIRECTIVE_WARNING,
	DIRECTIVE_PRAGMA,
	DIRECTIVE_ELIFDEF,
	DIRECTIVE_ELIFNDEF,
	DIRECTIVE_EMBED,
	DIRECTIVE_IDENT
};

/*
 * One directive name, its kind and the first standard that has it.
 *
 * A name that is no directive in the standard of the run is an unknown one:
 * an error in a group that is read, ignored in one that is skipped.
 */
struct directive_name {
	const char *name;
	enum directive_kind kind;
	enum pp_standard minimum;	/* the first standard in which the name is a directive */
};

/*
 * The standard parameters of one #embed directive or __has_embed operand
 * (C23 6.10.4.2 to 6.10.4.5), as parse_embed_parameters read them.  The
 * token pointers point into the array the parameters were read from and
 * live as long as it does.  All zero means no parameter.
 */
struct embed_params {
	int has_limit;			/* limit ( ... ) or __limit__ ( ... ) was given */
	uint64_t limit;			/* its value, 0 or more */
	int has_prefix;			/* prefix ( ... ) was given */
	const struct pp_token *prefix;	/* its balanced tokens, the parentheses excluded */
	size_t prefix_count;
	int has_suffix;			/* suffix ( ... ) was given */
	const struct pp_token *suffix;	/* as prefix */
	size_t suffix_count;
	int has_if_empty;		/* if_empty ( ... ) was given */
	const struct pp_token *if_empty;	/* as prefix */
	size_t if_empty_count;
	const struct pp_token *unsupported;	/* the name of the first parameter that is not supported (a vendor one or an unknown name), NULL for none */
	const struct pp_token *unsupported_prefix;	/* the vendor prefix before that name, NULL for none */
};

/*
 * The deepest nesting of brackets in the argument of an embed parameter; one
 * more is an error, so that a hostile line cannot exhaust the stack.
 */
#define EMBED_NEST_MAX	200

/*
 * The tombstone of an undefined macro name (see pp.h).  Only its address
 * matters; its fields stay zero for the life of the program.
 */
struct pp_macro pp_undefined_marker;

/*
 * The value stored in the once-only table for a path; only its address
 * matters, since the table needs a non-NULL value for each key.
 */
static int pp_present_marker;

/*
 * The names of #if group directives and the others, searched in order.
 *
 * #warning is accepted in every standard, as an extension before C23;
 * #elifdef and #elifndef are C23's only, because a
 * program of an earlier standard may have such a line in a skipped group.
 *
 * Values referenced: [C23] 6.10.2 paragraphs 16 and 17 (#elifdef and
 * #elifndef) and 6.10.7 (#warning).
 */
static const struct directive_name directive_names[] = {
	{ "define", DIRECTIVE_DEFINE, PP_STD_C89 },
	{ "undef", DIRECTIVE_UNDEF, PP_STD_C89 },
	{ "include", DIRECTIVE_INCLUDE, PP_STD_C89 },
	{ "include_next", DIRECTIVE_INCLUDE_NEXT, PP_STD_C89 },
	{ "if", DIRECTIVE_IF, PP_STD_C89 },
	{ "ifdef", DIRECTIVE_IFDEF, PP_STD_C89 },
	{ "ifndef", DIRECTIVE_IFNDEF, PP_STD_C89 },
	{ "elif", DIRECTIVE_ELIF, PP_STD_C89 },
	{ "else", DIRECTIVE_ELSE, PP_STD_C89 },
	{ "endif", DIRECTIVE_ENDIF, PP_STD_C89 },
	{ "line", DIRECTIVE_LINE, PP_STD_C89 },
	{ "error", DIRECTIVE_ERROR, PP_STD_C89 },
	{ "pragma", DIRECTIVE_PRAGMA, PP_STD_C89 },
	{ "warning", DIRECTIVE_WARNING, PP_STD_C89 },
	{ "elifdef", DIRECTIVE_ELIFDEF, PP_STD_C23 },
	{ "elifndef", DIRECTIVE_ELIFNDEF, PP_STD_C23 },
	{ "embed", DIRECTIVE_EMBED, PP_STD_C23 },
	{ "ident", DIRECTIVE_IDENT, PP_STD_C89 },
	{ "sccs", DIRECTIVE_IDENT, PP_STD_C89 },
	{ NULL, DIRECTIVE_UNKNOWN, PP_STD_C89 }
};

/*
 * The English month names of __DATE__ (C90 6.8.8), indexed from January.
 */
static const char *const month_names[12] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/*
 * The predefined macros every target has, "name=value" strings in the order
 * they are installed, ending in NULL.  They hold what does not depend on the
 * width of long and pointers, the byte order or the long double format: the
 * system's marks, the sizes of the types that have the same size on every
 * target, the 8-, 16- and 32-bit integer types and limits and the
 * character types, and the values of the memory order names the GNU atomic
 * builtins take.  The rest comes from the tables below, chosen by
 * pp_options_init.
 *
 * Values referenced: [C17] 7.17.1 (the order of memory_order) and the GCC user
 * documentation "Built-in Functions for Memory Model Aware Atomic Operations"
 * (the names and values of __ATOMIC_*).
 */
static const char *const pp_common_predefines[] = {
	"__ZEDBSD__=1",
	"__ELF__=1",
	"__unix__=1",
	"__unix=1",
	"__USER_LABEL_PREFIX__=",
	"__CHAR_BIT__=8",
	"__SIZEOF_SHORT__=2",
	"__SIZEOF_INT__=4",
	"__SIZEOF_LONG_LONG__=8",
	"__SIZEOF_FLOAT__=4",
	"__SIZEOF_DOUBLE__=8",
	"__SIZEOF_WCHAR_T__=4",
	"__SIZEOF_WINT_T__=4",
	"__ORDER_LITTLE_ENDIAN__=1234",
	"__ORDER_BIG_ENDIAN__=4321",
	"__INT8_TYPE__=signed char",
	"__INT16_TYPE__=short",
	"__INT32_TYPE__=int",
	"__UINT8_TYPE__=unsigned char",
	"__UINT16_TYPE__=unsigned short",
	"__UINT32_TYPE__=unsigned int",
	"__INT_LEAST8_TYPE__=signed char",
	"__INT_LEAST16_TYPE__=short",
	"__INT_LEAST32_TYPE__=int",
	"__UINT_LEAST8_TYPE__=unsigned char",
	"__UINT_LEAST16_TYPE__=unsigned short",
	"__UINT_LEAST32_TYPE__=unsigned int",
	"__INT_FAST8_TYPE__=signed char",
	"__INT_FAST16_TYPE__=short",
	"__INT_FAST32_TYPE__=int",
	"__UINT_FAST8_TYPE__=unsigned char",
	"__UINT_FAST16_TYPE__=unsigned short",
	"__UINT_FAST32_TYPE__=unsigned int",
	"__CHAR16_TYPE__=unsigned short",
	"__CHAR32_TYPE__=unsigned int",
	"__INT8_MAX__=127",
	"__INT16_MAX__=32767",
	"__INT32_MAX__=2147483647",
	"__UINT8_MAX__=255",
	"__UINT16_MAX__=65535",
	"__UINT32_MAX__=4294967295U",
	"__INT_LEAST8_MAX__=127",
	"__INT_LEAST16_MAX__=32767",
	"__INT_LEAST32_MAX__=2147483647",
	"__UINT_LEAST8_MAX__=255",
	"__UINT_LEAST16_MAX__=65535",
	"__UINT_LEAST32_MAX__=4294967295U",
	"__INT_FAST8_MAX__=127",
	"__INT_FAST16_MAX__=32767",
	"__INT_FAST32_MAX__=2147483647",
	"__UINT_FAST8_MAX__=255",
	"__UINT_FAST16_MAX__=65535",
	"__UINT_FAST32_MAX__=4294967295U",
	"__SIG_ATOMIC_TYPE__=int",
	"__SIG_ATOMIC_MAX__=2147483647",
	"__SIG_ATOMIC_MIN__=(-2147483647-1)",
	"__SIG_ATOMIC_WIDTH__=32",
	"__WINT_TYPE__=unsigned int",
	"__WINT_MAX__=4294967295U",
	"__WINT_MIN__=0U",
	"__WINT_WIDTH__=32",
	"__SCHAR_MAX__=127",
	"__SHRT_MAX__=32767",
	"__INT_MAX__=2147483647",
	"__LONG_LONG_MAX__=9223372036854775807LL",
	"__SCHAR_WIDTH__=8",
	"__SHRT_WIDTH__=16",
	"__INT_WIDTH__=32",
	"__LONG_LONG_WIDTH__=64",
	"__INT_LEAST8_WIDTH__=8",
	"__INT_LEAST16_WIDTH__=16",
	"__INT_LEAST32_WIDTH__=32",
	"__INT_LEAST64_WIDTH__=64",
	"__INT_FAST8_WIDTH__=8",
	"__INT_FAST16_WIDTH__=16",
	"__INT_FAST32_WIDTH__=32",
	"__INT_FAST64_WIDTH__=64",
	"__INTMAX_WIDTH__=64",
	"__WCHAR_WIDTH__=32",
	"__INT8_C_SUFFIX__=",
	"__INT16_C_SUFFIX__=",
	"__INT32_C_SUFFIX__=",
	"__UINT8_C_SUFFIX__=",
	"__UINT16_C_SUFFIX__=",
	"__UINT32_C_SUFFIX__=U",
	"__INT8_C(c)=c",
	"__INT16_C(c)=c",
	"__INT32_C(c)=c",
	"__UINT8_C(c)=c",
	"__UINT16_C(c)=c",
	"__UINT32_C(c)=c ## U",
	"__FLT_EVAL_METHOD__=0",
	"__ATOMIC_RELAXED=0",
	"__ATOMIC_CONSUME=1",
	"__ATOMIC_ACQUIRE=2",
	"__ATOMIC_RELEASE=3",
	"__ATOMIC_ACQ_REL=4",
	"__ATOMIC_SEQ_CST=5",
	NULL
};

/*
 * The prefix of register names of every target but m68k, whose own table
 * holds it: empty, since the assembler takes the names bare.
 */
static const char *const pp_bare_register_predefines[] = {
	"__REGISTER_PREFIX__=",
	NULL
};

/*
 * The predefined macros of a target whose long and pointers are 64 bits wide
 * (LP64): the 64-bit types are long int, and size_t and ptrdiff_t have the
 * width of a pointer.  Values are the psABI type sizes and the ranges
 * derived from them.
 */
static const char *const pp_lp64_predefines[] = {
	"__LP64__=1",
	"_LP64=1",
	"__SIZEOF_LONG__=8",
	"__SIZEOF_POINTER__=8",
	"__SIZEOF_SIZE_T__=8",
	"__SIZEOF_PTRDIFF_T__=8",
	"__INT64_TYPE__=long int",
	"__UINT64_TYPE__=unsigned long int",
	"__INT_LEAST64_TYPE__=long int",
	"__UINT_LEAST64_TYPE__=unsigned long int",
	"__INT_FAST64_TYPE__=long int",
	"__UINT_FAST64_TYPE__=unsigned long int",
	"__INTPTR_TYPE__=long int",
	"__UINTPTR_TYPE__=unsigned long int",
	"__INTMAX_TYPE__=long int",
	"__UINTMAX_TYPE__=unsigned long int",
	"__SIZE_TYPE__=unsigned long int",
	"__PTRDIFF_TYPE__=long int",
	"__INT64_MAX__=9223372036854775807L",
	"__UINT64_MAX__=18446744073709551615UL",
	"__INT_LEAST64_MAX__=9223372036854775807L",
	"__UINT_LEAST64_MAX__=18446744073709551615UL",
	"__INT_FAST64_MAX__=9223372036854775807L",
	"__UINT_FAST64_MAX__=18446744073709551615UL",
	"__INTPTR_MAX__=9223372036854775807L",
	"__INTMAX_MAX__=9223372036854775807L",
	"__PTRDIFF_MAX__=9223372036854775807L",
	"__LONG_MAX__=9223372036854775807L",
	"__UINTPTR_MAX__=18446744073709551615UL",
	"__UINTMAX_MAX__=18446744073709551615UL",
	"__SIZE_MAX__=18446744073709551615UL",
	"__INT64_C_SUFFIX__=L",
	"__UINT64_C_SUFFIX__=UL",
	"__INTMAX_C_SUFFIX__=L",
	"__UINTMAX_C_SUFFIX__=UL",
	"__INT64_C(c)=c ## L",
	"__UINT64_C(c)=c ## UL",
	"__INTMAX_C(c)=c ## L",
	"__UINTMAX_C(c)=c ## UL",
	"__LONG_WIDTH__=64",
	"__INTPTR_WIDTH__=64",
	"__PTRDIFF_WIDTH__=64",
	"__SIZE_WIDTH__=64",
	NULL
};

/*
 * The predefined macros of a target whose long and pointers are 32 bits wide
 * (ILP32: i386, ppc32 and m68k): the 64-bit types are long long int, and
 * size_t, ptrdiff_t, intptr_t and the pointer-sized limits are int.
 */
static const char *const pp_ilp32_predefines[] = {
	"__ILP32__=1",
	"_ILP32=1",
	"__SIZEOF_LONG__=4",
	"__SIZEOF_POINTER__=4",
	"__SIZEOF_SIZE_T__=4",
	"__SIZEOF_PTRDIFF_T__=4",
	"__INT64_TYPE__=long long int",
	"__UINT64_TYPE__=long long unsigned int",
	"__INT_LEAST64_TYPE__=long long int",
	"__UINT_LEAST64_TYPE__=long long unsigned int",
	"__INT_FAST64_TYPE__=long long int",
	"__UINT_FAST64_TYPE__=long long unsigned int",
	"__INTPTR_TYPE__=int",
	"__UINTPTR_TYPE__=unsigned int",
	"__INTMAX_TYPE__=long long int",
	"__UINTMAX_TYPE__=long long unsigned int",
	"__SIZE_TYPE__=unsigned int",
	"__PTRDIFF_TYPE__=int",
	"__INT64_MAX__=9223372036854775807LL",
	"__UINT64_MAX__=18446744073709551615ULL",
	"__INT_LEAST64_MAX__=9223372036854775807LL",
	"__UINT_LEAST64_MAX__=18446744073709551615ULL",
	"__INT_FAST64_MAX__=9223372036854775807LL",
	"__UINT_FAST64_MAX__=18446744073709551615ULL",
	"__INTPTR_MAX__=2147483647",
	"__INTMAX_MAX__=9223372036854775807LL",
	"__PTRDIFF_MAX__=2147483647",
	"__LONG_MAX__=2147483647L",
	"__UINTPTR_MAX__=4294967295U",
	"__UINTMAX_MAX__=18446744073709551615ULL",
	"__SIZE_MAX__=4294967295U",
	"__INT64_C_SUFFIX__=LL",
	"__UINT64_C_SUFFIX__=ULL",
	"__INTMAX_C_SUFFIX__=LL",
	"__UINTMAX_C_SUFFIX__=ULL",
	"__INT64_C(c)=c ## LL",
	"__UINT64_C(c)=c ## ULL",
	"__INTMAX_C(c)=c ## LL",
	"__UINTMAX_C(c)=c ## ULL",
	"__LONG_WIDTH__=32",
	"__INTPTR_WIDTH__=32",
	"__PTRDIFF_WIDTH__=32",
	"__SIZE_WIDTH__=32",
	NULL
};

/*
 * The predefined macros of a little endian target.
 */
static const char *const pp_little_endian_predefines[] = {
	"__BYTE_ORDER__=__ORDER_LITTLE_ENDIAN__",
	NULL
};

/*
 * The predefined macros of a big endian target.
 */
static const char *const pp_big_endian_predefines[] = {
	"__BYTE_ORDER__=__ORDER_BIG_ENDIAN__",
	"__BIG_ENDIAN__=1",
	"_BIG_ENDIAN=1",
	NULL
};

/*
 * The predefined macros of x86_64 only: the CPU's marks and the type of wchar_t.
 *
 * The scalar floating point is computed with SSE and SSE2, so the two _MATH
 * macros are defined.  __SSE__ and __SSE2__ would promise the intrinsics of
 * <xmmintrin.h> and <emmintrin.h>, which this cc does not have, so they are
 * not defined.
 */
static const char *const pp_x86_64_predefines[] = {
	"__x86_64__=1",
	"__x86_64=1",
	"__amd64__=1",
	"__amd64=1",
	"__SSE_MATH__=1",
	"__SSE2_MATH__=1",
	"__WCHAR_TYPE__=int",
	"__WCHAR_MAX__=2147483647",
	"__WCHAR_MIN__=(-2147483647-1)",
	"__SIZEOF_INT128__=16",
	NULL
};

/*
 * The predefined macros of the parameters of the x87 80-bit long double
 * (64-bit significand).  The decimal values are the exact values
 * 2^emax * (1 - 2^-64), 2^emin, 2^-63 and 2^(emin - 63) rounded to 21
 * significant digits.
 */
static const char *const pp_x87_80_predefines[] = {
	"__SIZEOF_LONG_DOUBLE__=16",
	"__LDBL_MANT_DIG__=64",
	"__LDBL_DIG__=18",
	"__LDBL_DECIMAL_DIG__=21",
	"__LDBL_MIN_EXP__=(-16381)",
	"__LDBL_MAX_EXP__=16384",
	"__LDBL_MIN_10_EXP__=(-4931)",
	"__LDBL_MAX_10_EXP__=4932",
	"__LDBL_MAX__=1.18973149535723176502e+4932L",
	"__LDBL_MIN__=3.36210314311209350626e-4932L",
	"__LDBL_EPSILON__=1.08420217248550443401e-19L",
	"__LDBL_DENORM_MIN__=3.64519953188247460253e-4951L",
	NULL
};

/*
 * The predefined macros of arm64 only: the CPU's marks, the architecture
 * the code is made for (the Armv8.0-A baseline, A64, the A profile), its
 * procedure call standard and floating point (half, single and double:
 * 0xE), unsigned char and the unsigned wchar_t of the AArch64 procedure
 * call standard.  Its long double is binary128 (see
 * pp_binary128_predefines).  __ARM_NEON is not defined: it promises the
 * Advanced SIMD intrinsics of <arm_neon.h>, which this cc does not have.
 *
 * Values referenced: Arm C Language Extensions (ACLE), the architecture
 * and floating-point macros of the public specification.
 */
static const char *const pp_arm64_predefines[] = {
	"__aarch64__=1",
	"__AARCH64EL__=1",
	"__ARM_ARCH=8",
	"__ARM_ARCH_ISA_A64=1",
	"__ARM_ARCH_PROFILE='A'",
	"__ARM_64BIT_STATE=1",
	"__ARM_PCS_AAPCS64=1",
	"__ARM_FP=0xE",
	"__ARM_SIZEOF_WCHAR_T=4",
	"__ARM_SIZEOF_MINIMAL_ENUM=4",
	"__CHAR_UNSIGNED__=1",
	"__WCHAR_TYPE__=unsigned int",
	"__WCHAR_MAX__=4294967295U",
	"__WCHAR_MIN__=0U",
	"__SIZEOF_INT128__=16",
	NULL
};

/*
 * The predefined macros of riscv64 only: the CPU's marks for rv64gc with the
 * lp64d ABI, unsigned char and the signed int wchar_t.  Its long double is
 * binary128 (see pp_binary128_predefines).
 */
static const char *const pp_riscv64_predefines[] = {
	"__riscv=1",
	"__riscv_xlen=64",
	"__riscv_flen=64",
	"__riscv_float_abi_double=1",
	"__riscv_mul=1",
	"__riscv_div=1",
	"__CHAR_UNSIGNED__=1",
	"__WCHAR_TYPE__=int",
	"__WCHAR_MAX__=2147483647",
	"__WCHAR_MIN__=(-2147483647-1)",
	"__SIZEOF_INT128__=16",
	NULL
};

/*
 * The long double parameters of the targets whose long double is IEEE
 * binary128 (arm64 and riscv64): a 113-bit significand.  The decimal values
 * are 2^16384 * (1 - 2^-113), 2^-16382, 2^-112 and 2^-16494 rounded to 36
 * significant digits.
 */
static const char *const pp_binary128_predefines[] = {
	"__SIZEOF_LONG_DOUBLE__=16",
	"__LDBL_MANT_DIG__=113",
	"__LDBL_DIG__=33",
	"__LDBL_DECIMAL_DIG__=36",
	"__LDBL_MIN_EXP__=(-16381)",
	"__LDBL_MAX_EXP__=16384",
	"__LDBL_MIN_10_EXP__=(-4931)",
	"__LDBL_MAX_10_EXP__=4932",
	"__LDBL_MAX__=1.18973149535723176508575932662800702e+4932L",
	"__LDBL_MIN__=3.36210314311209350626267781732175260e-4932L",
	"__LDBL_EPSILON__=1.92592994438723585305597794258492732e-34L",
	"__LDBL_DENORM_MIN__=6.47517511943802511092443895822764655e-4966L",
	NULL
};

/*
 * The long double parameters of the targets whose long double is IEEE
 * binary64, the same as double (i386, ppc32, ppc64, m68k and the x86_64
 * variant of -mlong-double-64): a 53-bit significand, emin = -1022 and
 * emax = 1023.  The decimal values are 2^1024 * (1 - 2^-53), 2^-1022,
 * 2^-52 and 2^-1074 rounded to 21 significant digits.
 */
static const char *const pp_binary64_ldbl_predefines[] = {
	"__SIZEOF_LONG_DOUBLE__=8",
	"__LDBL_MANT_DIG__=53",
	"__LDBL_DIG__=15",
	"__LDBL_DECIMAL_DIG__=17",
	"__LDBL_MIN_EXP__=(-1021)",
	"__LDBL_MAX_EXP__=1024",
	"__LDBL_MIN_10_EXP__=(-307)",
	"__LDBL_MAX_10_EXP__=308",
	"__LDBL_MAX__=1.79769313486231570815e+308L",
	"__LDBL_MIN__=2.22507385850720138309e-308L",
	"__LDBL_EPSILON__=2.22044604925031308085e-16L",
	"__LDBL_DENORM_MIN__=4.94065645841246544177e-324L",
	NULL
};

/*
 * The type of wchar_t of the targets where it is the signed int: i386,
 * ppc32, ppc64 and m68k.
 */
static const char *const pp_int_wchar_predefines[] = {
	"__WCHAR_TYPE__=int",
	"__WCHAR_MAX__=2147483647",
	"__WCHAR_MIN__=(-2147483647-1)",
	NULL
};

/*
 * The predefined macros of i386 only: the CPU's marks.  "i386" itself is not
 * defined, since it is a name a C89 program may use.
 */
static const char *const pp_i386_predefines[] = {
	"__i386__=1",
	"__i386=1",
	NULL
};

/*
 * The predefined macros of ppc32 and ppc64 both: the CPU's marks and
 * unsigned char.  No mark of a CPU model is defined.
 */
static const char *const pp_ppc_predefines[] = {
	"__powerpc__=1",
	"__powerpc=1",
	"__ppc__=1",
	"__PPC__=1",
	"_ARCH_PPC=1",
	"__CHAR_UNSIGNED__=1",
	NULL
};

/*
 * The predefined macros of ppc32 only.  KERN_USER_ABI_PPC32 selects the
 * 32-bit layout of the structures in the system headers.
 */
static const char *const pp_ppc32_predefines[] = {
	"KERN_USER_ABI_PPC32=1",
	NULL
};

/*
 * The predefined macros of ppc64 only: the 64-bit marks and the ELFv2
 * calling convention.
 */
static const char *const pp_ppc64_predefines[] = {
	"__powerpc64__=1",
	"__ppc64__=1",
	"__PPC64__=1",
	"_ARCH_PPC64=1",
	"_CALL_ELF=2",
	NULL
};

/*
 * The predefined macros of m68k only: the CPU's marks, which show the
 * instructions of the 68020 and later, and the prefix of register names.
 */
static const char *const pp_m68k_predefines[] = {
	"__m68k__=1",
	"__mc68000__=1",
	"__mc68020__=1",
	"__REGISTER_PREFIX__=%",
	NULL
};

static void push_predefines(struct pp_options *options, const char *const *table);
static int read_directive(struct pp_state *pp, const struct pp_token *hash);
static void directive_undef(struct pp_state *pp, const struct zc_loc *loc);
static void directive_include(struct pp_state *pp, const struct zc_loc *loc, int next);
static void directive_if(struct pp_state *pp, const struct zc_loc *loc, int kind);
static void directive_elif(struct pp_state *pp, const struct zc_loc *loc);
static void directive_else(struct pp_state *pp, const struct zc_loc *loc);
static void directive_endif(struct pp_state *pp, const struct zc_loc *loc);
static void directive_line(struct pp_state *pp, int from_marker);
static int leave_marker_file(struct pp_state *pp, struct pp_source *source, const struct zc_loc *loc, const char *name, const char **includer);
static void directive_error(struct pp_state *pp, const struct zc_loc *loc);
static void directive_pragma(struct pp_state *pp, const struct zc_loc *loc);
static void directive_ident(struct pp_state *pp, const struct zc_loc *loc, const char *name, int expand);
static void keep_line(struct pp_state *pp, const struct zc_loc *loc, struct zc_buf *text);
static int collect_line(struct pp_state *pp, struct zc_vec *tokens);
static int skipping(const struct pp_state *pp);
static int open_include(struct pp_state *pp, const char *name, int angled, size_t start, const struct zc_loc *loc);
static void report_missing_newline(struct pp_state *pp, const struct pp_source *source);
static char *search_include(struct pp_state *pp, const char *name, int angled, size_t start, int *system, int *standard, size_t *found_at);
static int freestanding_header(const char *name);
static void open_next_forced(struct pp_state *pp);
static void set_date_time(struct pp_state *pp);
static void pop_source(struct pp_state *pp);
static void install_standard_predefines(struct pp_state *pp);
static void install_c99_predefines(struct pp_state *pp);
static void install_hosted_predefine(struct pp_state *pp);
static int apply_pragma_operator(struct pp_state *pp, const struct pp_token *name);
static int apply_pragma_operator_body(struct pp_state *pp, const struct pp_token *name);
static enum pragma_class classify_pragma(const struct pp_state *pp, const struct pp_token *tokens, size_t count);
static void push_pragma_tokens(struct pp_state *pp, const struct pp_token *name, const struct zc_loc *loc, unsigned depth, int system, const struct pp_token *tokens, size_t count, int no_expand, int relocate);
static void warn_unknown_pragma(struct pp_state *pp, const struct zc_loc *loc, int system);
static void warn_pack_pragma(struct pp_state *pp, const struct zc_loc *loc);
static int read_operand(struct pp_state *pp, struct pp_token *token);
static void install_predefines(struct pp_state *pp);
static void install_builtins(struct pp_state *pp);
static int is_hash(const struct pp_token *token);
static int is_single_punctuator(const struct pp_token *token, int character);
static int is_spelling(const struct pp_token *token, const char *text);
static enum directive_kind find_directive(const struct pp_token *name, enum pp_standard standard);
static void skip_group_line(struct pp_state *pp, struct pp_source *source);
static void note_directive(struct pp_source *source, enum directive_kind kind);
static void check_open_conditions(struct pp_state *pp, struct pp_source *source);
static void push_condition(struct pp_source *source, enum pp_cond_state state, const struct zc_loc *loc);
static void warn_extra_tokens(struct pp_state *pp, const char *directive);
static void report_extra_tokens(struct pp_state *pp, const struct zc_loc *loc, int system, const char *directive);
static void append_tokens(struct zc_buf *text, const struct pp_token *tokens, size_t count);
static int include_name_from_tokens(struct pp_state *pp, const struct zc_vec *tokens, const struct zc_loc *loc, char **name, int *angled);
static int candidate_readable(const char *path);
static void write_directories(const struct zc_vec *directories, int exist, FILE *stream);
static void write_directory(const char *path, int exist, FILE *stream);
static void record_dependency(struct pp_state *pp, const char *path, int system);
static void put_digits(char *out, long value, int width);
static int is_has_operator_name(const struct pp_state *pp, const char *name);
static int header_name_from_tokens(const struct pp_token *items, size_t count, char **name, int *angled);
ZC_STUB_STATIC static void directive_elifdef(struct pp_state *pp, const struct zc_loc *loc, int negate);
ZC_STUB_STATIC static void directive_warning(struct pp_state *pp, const struct zc_loc *loc);
static int directive_embed(struct pp_state *pp, const struct zc_loc *loc);
static int parse_embed_parameters(struct pp_state *pp, const struct pp_token *tokens, size_t count, struct embed_params *params);
static int read_embed_resource(struct pp_state *pp, const char *name, int angled, const struct embed_params *params, const struct zc_loc *loc, unsigned char **bytes, size_t *size);
static void push_embed_tokens(struct pp_state *pp, unsigned char *bytes, size_t size, const struct embed_params *params, const struct zc_loc *loc);
static int embed_name_from_tokens(const struct pp_token *items, size_t count, char **name, int *angled, size_t *used);
static int find_embed_close(const struct pp_token *tokens, size_t count, size_t open, size_t *close);
static int embed_scope_length(const struct pp_token *tokens, size_t count, size_t index);
static int embed_standard_name(const struct pp_token *token, const char *standard);
static int read_embed_token(struct pp_state *pp, struct pp_token *token);
static void free_embed_source(struct pp_embed_source *embed);

/*
 * Initializes options for target with the target's predefined macros.
 *
 * __STDC__ is predefined for every run, since it does not depend on the
 * target; the rest of the table is added only when a target is given.
 */
void
pp_options_init(
	struct pp_options *options,
	const struct zc_target *target)
{
	struct pp_define *define;

	/* Starts with every switch off and every list empty. */
	memset(options, 0, sizeof(*options));
	options->standard = PP_STD_C89;
	options->target = target;
	options->standard_dir = "/usr/include";
	zc_vec_init(&options->include_dirs, sizeof(const char *));
	zc_vec_init(&options->system_dirs, sizeof(const char *));
	zc_vec_init(&options->quote_dirs, sizeof(const char *));
	zc_vec_init(&options->after_dirs, sizeof(const char *));
	zc_vec_init(&options->forced_includes, sizeof(const char *));
	zc_vec_init(&options->macro_includes, sizeof(const char *));
	zc_vec_init(&options->predefines, sizeof(struct pp_define));
	zc_vec_init(&options->defines, sizeof(struct pp_define));

	/* Defines __STDC__, which C90 6.8.8 requires whatever the target. */
	define = zc_vec_push(&options->predefines);
	define->undefine = 0;
	define->text = "__STDC__=1";

	/* A run with no target has no further macros. */
	if (target == NULL)
		return;

	/* Adds the macros every target has. */
	push_predefines(options, pp_common_predefines);

	/* Adds the empty prefix of register names; m68k's own table holds its "%". */
	if (target->arch != ZC_ARCH_M68K)
		push_predefines(options, pp_bare_register_predefines);

	/* Adds the macros that depend on the width of long and pointers. */
	if (target->size[ZC_CT_POINTER] == 8)
		push_predefines(options, pp_lp64_predefines);
	else
		push_predefines(options, pp_ilp32_predefines);

	/* Adds the byte order. */
	if (target->big_endian)
		push_predefines(options, pp_big_endian_predefines);
	else
		push_predefines(options, pp_little_endian_predefines);

	/* Adds the long double parameters of the formats that are not part of a CPU's own table. */
	if (target->long_double_format == ZC_FP_BINARY128)
		push_predefines(options, pp_binary128_predefines);
	else if (target->long_double_format == ZC_FP_BINARY64)
		push_predefines(options, pp_binary64_ldbl_predefines);
	else if (target->long_double_format == ZC_FP_X87_80)
		push_predefines(options, pp_x87_80_predefines);

	/* Adds the macros of the target's own CPU. */
	if (target->arch == ZC_ARCH_X86_64) {
		push_predefines(options, pp_x86_64_predefines);
	} else if (target->arch == ZC_ARCH_ARM64) {
		push_predefines(options, pp_arm64_predefines);
	} else if (target->arch == ZC_ARCH_RISCV64) {
		push_predefines(options, pp_riscv64_predefines);
	} else if (target->arch == ZC_ARCH_I386) {
		push_predefines(options, pp_i386_predefines);
		push_predefines(options, pp_int_wchar_predefines);
	} else if (target->arch == ZC_ARCH_PPC32) {
		push_predefines(options, pp_ppc_predefines);
		push_predefines(options, pp_ppc32_predefines);
		push_predefines(options, pp_int_wchar_predefines);
	} else if (target->arch == ZC_ARCH_PPC64) {
		push_predefines(options, pp_ppc_predefines);
		push_predefines(options, pp_ppc64_predefines);
		push_predefines(options, pp_int_wchar_predefines);
	} else if (target->arch == ZC_ARCH_M68K) {
		push_predefines(options, pp_m68k_predefines);
		push_predefines(options, pp_int_wchar_predefines);
	}
}

/*
 * Frees the vectors of options (not the strings, which belong to the caller or to static tables).
 */
void
pp_options_free(
	struct pp_options *options)
{
	/* Releases the lists; the strings in them are not owned. */
	zc_vec_free(&options->include_dirs);
	zc_vec_free(&options->system_dirs);
	zc_vec_free(&options->quote_dirs);
	zc_vec_free(&options->after_dirs);
	zc_vec_free(&options->forced_includes);
	zc_vec_free(&options->macro_includes);
	zc_vec_free(&options->predefines);
	zc_vec_free(&options->defines);
}

/*
 * Writes the directories an #include searches, in the form of other compilers' -v.
 */
void
pp_write_search_list(
	const struct pp_options *options,
	FILE *stream)
{
	int searched;

	/* The standard directory is searched for every name unless -nostdinc or -nostdlibinc is given. */
	searched = 1;
	if (options->no_standard_includes != 0 || options->no_library_includes != 0 || options->standard_dir == NULL)
		searched = 0;

	/* The directories that do not exist come first, one message each. */
	write_directories(&options->quote_dirs, 0, stream);
	write_directories(&options->include_dirs, 0, stream);
	write_directories(&options->system_dirs, 0, stream);
	if (searched != 0)
		write_directory(options->standard_dir, 0, stream);
	write_directories(&options->after_dirs, 0, stream);

	/* The directories of a "..." name alone. */
	fputs("#include \"...\" search starts here:\n", stream);
	write_directories(&options->quote_dirs, 1, stream);

	/* The directories of both kinds of name, in the order search_include tries them. */
	fputs("#include <...> search starts here:\n", stream);
	write_directories(&options->include_dirs, 1, stream);
	write_directories(&options->system_dirs, 1, stream);
	if (searched != 0)
		write_directory(options->standard_dir, 1, stream);
	write_directories(&options->after_dirs, 1, stream);
	fputs("End of search list.\n", stream);
}

/*
 * Opens the file at path ("-" is the standard input) for preprocessing.
 */
struct pp_state *
pp_open(
	const struct pp_options *options,
	const char *path,
	struct zc_diag *diag)
{
	struct zc_buf contents;
	struct pp_state *pp;
	const char *name;
	const char *data;
	int error;

	/* Reads the whole file, or the standard input for "-". */
	zc_buf_init(&contents);
	error = zc_file_read(path, &contents);
	if (error != 0) {
		zc_error(diag, NULL, "%s: %s", path, strerror(error));
		zc_buf_free(&contents);
		return NULL;
	}

	/* The standard input has no file name of its own. */
	name = path;
	if (path[0] == '-' && path[1] == '\0')
		name = "<stdin>";

	/* An empty file has no bytes to point at. */
	data = (const char *)contents.data;
	if (data == NULL)
		data = "";

	/* Opens the text as the main file. */
	pp = pp_open_memory(options, name, data, contents.length, diag);
	zc_buf_free(&contents);

	/* Succeeded: the run is ready, or NULL when the text could not be loaded. */
	return pp;
}

/*
 * Opens length bytes of text, copied, as a file named name.
 */
struct pp_state *
pp_open_memory(
	const struct pp_options *options,
	const char *name,
	const char *text,
	size_t length,
	struct zc_diag *diag)
{
	struct pp_state *pp;
	struct pp_hide_set *empty;
	int loaded;

	/* Creates the run's state with its tables empty. */
	pp = zc_xcalloc(1, sizeof(*pp));
	pp->options = options;
	pp->diag = diag;
	zc_intern_init(&pp->intern);
	zc_arena_init(&pp->arena, 0);
	zc_hash_init(&pp->macros);
	zc_hash_init(&pp->name_ids);
	zc_hash_init(&pp->hide_set_index);
	zc_hash_init(&pp->once_paths);
	zc_hash_init(&pp->guard_macros);
	zc_hash_init(&pp->dependency_paths);
	zc_hash_init(&pp->tested_undefined);
	zc_vec_init(&pp->hide_sets, sizeof(struct pp_hide_set));
	zc_vec_init(&pp->dependencies, sizeof(struct pp_dependency));
	zc_vec_init(&pp->file_changes, sizeof(struct pp_file_change));
	pp->next_name_id = 1;

	/* Makes hide set 0 the empty set, which every token read from a file starts with. */
	empty = zc_vec_push(&pp->hide_sets);
	empty->count = 0;
	empty->ids = NULL;

	/* Interns the names the directives compare against. */
	pp->name_defined = pp_intern(pp, "defined", 7);
	pp->name_pragma_once = pp_intern(pp, "once", 4);
	pp->name_pack = pp_intern(pp, "pack", 4);
	pp->name_va_args = pp_intern(pp, "__VA_ARGS__", 11);
	pp->name_pragma_operator = pp_intern(pp, "_Pragma", 7);
	pp->name_va_opt = pp_intern(pp, "__VA_OPT__", 10);
	pp->name_has_include = pp_intern(pp, "__has_include", 13);
	pp->name_has_embed = pp_intern(pp, "__has_embed", 11);
	pp->name_has_include_next = pp_intern(pp, "__has_include_next", 18);
	pp->name_has_c_attribute = pp_intern(pp, "__has_c_attribute", 17);
	pp->name_has_builtin = pp_intern(pp, "__has_builtin", 13);
	pp->name_has_attribute = pp_intern(pp, "__has_attribute", 15);
	pp->name_has_feature = pp_intern(pp, "__has_feature", 13);
	pp->name_has_extension = pp_intern(pp, "__has_extension", 15);
	pp->name_omp = pp_intern(pp, "omp", 3);
	pp->name_gcc = pp_intern(pp, "GCC", 3);
	pp->name_ivdep = pp_intern(pp, "ivdep", 5);
	pp->name_vector = pp_intern(pp, "vector", 6);
	pp->name_novector = pp_intern(pp, "novector", 8);
	pp->name_simd = pp_intern(pp, "simd", 4);
	pp->name_unroll = pp_intern(pp, "unroll", 6);
	pp->name_target = pp_intern(pp, "target", 6);
	pp->name_push_options = pp_intern(pp, "push_options", 12);
	pp->name_pop_options = pp_intern(pp, "pop_options", 11);
	pp->name_reset_options = pp_intern(pp, "reset_options", 13);
	pp->name_visibility = pp_intern(pp, "visibility", 10);

	/* Runs phases 1 and 2 over the text as the main file. */
	loaded = pp_source_load(pp, name, text, length, 0, &pp->source);
	if (loaded != 0) {
		pp_close(pp);
		return NULL;
	}

	/* Reports a last line without its new-line when the options ask for it. */
	report_missing_newline(pp, pp->source);

	/* Fixes the translation date and time that __DATE__ and __TIME__ stand for. */
	set_date_time(pp);

	/* Installs the built-in macros, then the predefined and command-line ones. */
	install_builtins(pp);
	install_predefines(pp);

	/* Succeeded: the run reads the text from its first token. */
	return pp;
}

/*
 * Reads the next fully macro-expanded preprocessing token; with
 * options->preprocessed the tokens come unexpanded.
 *
 * A macro invocation or _Pragma operator that began a source line hands
 * PP_TOKEN_LINE_START to the token read after it, so that the start of the
 * line is kept when the replacement is empty.
 *
 * A run that an error stopped (include nesting, argument nesting) answers
 * -1 once, in the call that found it, and the end from then on.
 */
int
pp_next(
	struct pp_state *pp,
	struct pp_token *token)
{
	struct pp_macro *macro;
	unsigned line_start;
	unsigned replaced_start;
	int found;
	int hidden;
	int expanded;

	/* No replaced token has left the start of its line to the next one yet. */
	line_start = 0;

	/* Keeps answering the end after an error that stopped the run. */
	if (pp->stopped) {
		memset(token, 0, sizeof(*token));
		token->kind = PP_TOKEN_END;
		return 0;
	}

	/* The -include files are read before the first token of the main file. */
	if (pp->forced_done == 0) {
		pp->forced_done = 1;
		open_next_forced(pp);
		if (pp->stopped)
			return -1;
	}

	/* Reads raw tokens until one is not replaced by a macro expansion. */
	for (;;) {
		found = pp_read_raw(pp, token);

		/* The changes of file met so far come before this token, but those a lookahead met after a token it put back; a lookahead for a macro's parenthesis may meet more after it. */
		pp->file_changes_before = 0;
		if (pp->raw_changes_after < pp->file_changes.count)
			pp->file_changes_before = pp->file_changes.count - pp->raw_changes_after;

		/* Reports an error that stopped the run while the token was read. */
		if (pp->stopped)
			return -1;

		/* Follows the lines handed to the front end: a _Pragma operator met between a PRAGMA_BEGIN and its PRAGMA_END is an error. */
		if (found != 0 && token->kind == PP_TOKEN_PRAGMA_BEGIN)
			pp->in_pragma_line = 1;
		if (found != 0 && token->kind == PP_TOKEN_PRAGMA_END)
			pp->in_pragma_line = 0;

		if (found == 0)
			break;

		/* A token read after a replacement that began a line begins that line, even when the replacement was empty. */
		token->flags |= line_start;
		line_start = 0;

		/* The text of an -imacros file is read for its directives only. */
		if (pp->source != NULL && pp->source->drop_text != 0)
			continue;

		/* Preprocessed input is only split into tokens: no macro and no _Pragma is run again. */
		if (pp->options->preprocessed != 0)
			return 1;

		/* Passes on everything that is not a macro name still open to replacement. */
		if (token->kind != PP_TOKEN_IDENTIFIER)
			return 1;
		if ((token->flags & PP_TOKEN_NO_EXPAND) != 0)
			return 1;

		/* In the later standards _Pragma is an operator: it is carried out and the next token read instead. */
		if (pp->options->standard != PP_STD_C89 && token->spelling == pp->name_pragma_operator) {
			replaced_start = token->flags & PP_TOKEN_LINE_START;
			apply_pragma_operator(pp, token);
			if (pp->stopped)
				return -1;
			line_start = replaced_start;
			continue;
		}

		/* __VA_ARGS__ outside the replacement list of a variadic macro violates a constraint of the later standards (C99 6.10.3 paragraph 5). */
		if (pp->options->standard != PP_STD_C89 && token->spelling == pp->name_va_args) {
			if (pp->options->pedantic_errors != 0)
				zc_error(pp->diag, &token->loc, "__VA_ARGS__ can only appear in the expansion of a variadic macro");
			else
				zc_warning(pp->diag, &token->loc, "__VA_ARGS__ can only appear in the expansion of a variadic macro");
		}

		/* __VA_OPT__ is reserved in the same way from C23 on (C23 6.10.5 paragraph 5). */
		if (pp->options->standard >= PP_STD_C23 && token->spelling == pp->name_va_opt) {
			if (pp->options->pedantic_errors != 0)
				zc_error(pp->diag, &token->loc, "__VA_OPT__ can only appear in the expansion of a variadic macro");
			else
				zc_warning(pp->diag, &token->loc, "__VA_OPT__ can only appear in the expansion of a variadic macro");
		}

		/* A name that is no macro may be an operator such as __has_builtin, replaced in the text too; its value is read next. */
		macro = pp_macro_find(pp, token->spelling);
		if (macro == NULL) {
			expanded = pp_expand_has_operator(pp, token);
			if (pp->stopped)
				return -1;
			if (expanded == 0)
				return 1;
			continue;
		}

		/* Marks a name its own expansion produced, so that it is never replaced again. */
		hidden = pp_hide_set_contains(pp, token->hide_set, macro->name_id);
		if (hidden) {
			token->flags |= PP_TOKEN_NO_EXPAND;
			return 1;
		}

		/* Replaces the invocation; the result is read again from a context. */
		replaced_start = token->flags & PP_TOKEN_LINE_START;
		expanded = pp_expand(pp, token, macro);
		if (pp->stopped)
			return -1;
		if (expanded == 0)
			return 1;
		line_start = replaced_start;
	}

	/* Reports the end of the translation unit. */
	return 0;
}

/*
 * Returns the intern table of the run, where the front end interns its keywords so that names compare with ==.
 */
struct zc_intern *
pp_intern_table(
	struct pp_state *pp)
{
	/* The table belongs to the state and lives as long as it does. */
	return &pp->intern;
}

/*
 * Frees everything of a run; the spellings of its tokens become invalid.
 */
void
pp_close(
	struct pp_state *pp)
{
	struct pp_source *source;
	struct pp_context *context;
	struct pp_embed_source *embed;

	/* Frees the open files, innermost first. */
	while (pp->source != NULL) {
		source = pp->source;
		pp->source = source->parent;
		pp_source_free(source);
	}

	/* Frees the #embed expansions that were not read to their end. */
	while (pp->embeds != NULL) {
		embed = pp->embeds;
		pp->embeds = embed->next;
		free_embed_source(embed);
	}

	/* Frees the tokens still waiting to be read again. */
	while (pp->contexts != NULL) {
		context = pp->contexts;
		pp->contexts = context->next;
		zc_vec_free(&context->tokens);
		free(context);
	}

	/* Frees the tables; the arena and the intern table take every name and macro with them. */
	zc_hash_free(&pp->macros);
	zc_hash_free(&pp->name_ids);
	zc_hash_free(&pp->hide_set_index);
	zc_hash_free(&pp->once_paths);
	zc_hash_free(&pp->guard_macros);
	zc_hash_free(&pp->dependency_paths);
	zc_hash_free(&pp->tested_undefined);
	zc_vec_free(&pp->hide_sets);
	zc_vec_free(&pp->dependencies);
	zc_vec_free(&pp->file_changes);
	zc_arena_free(&pp->arena);
	zc_intern_free(&pp->intern);
	free(pp);
}

/*
 * Returns the presumed name (after #line) of the file being read.
 */
const char *
pp_presumed_file(
	const struct pp_state *pp)
{
	/* A run always has its main file open. */
	if (pp->source == NULL)
		return NULL;

	/* Succeeded: the name the next token will be reported under. */
	return pp->source->presumed;
}

/*
 * Returns the headers opened so far (struct pp_dependency): not the main file, in first-open order, each path once.
 */
const struct zc_vec *
pp_dependencies(
	const struct pp_state *pp)
{
	/* The list belongs to the state and grows as headers are opened. */
	return &pp->dependencies;
}

/*
 * Reads the next token from the pushed contexts, an #embed expansion or the file, unexpanded.
 *
 * Every directive line of the file is carried out here and leaves no token
 * (a kept #pragma line is pushed as a context token).  A token that is
 * pushed, an end marker included, is returned as it is.  The end of the
 * innermost included file continues in the file that included it, and the
 * end of the main file is answered again on every call.
 */
int
pp_read_raw(
	struct pp_state *pp,
	struct pp_token *token)
{
	struct pp_context *context;
	struct pp_token *pushed;
	struct pp_token directive_hash;
	struct pp_source *source;
	size_t end;
	int at_end;
	int lexed;
	int hash;
	int found;

	/* A token of a file comes after every change of file met so far. */
	pp->raw_changes_after = 0;

	for (;;) {
		/* Reads pushed tokens first, dropping each context once it is used up. */
		while (pp->contexts != NULL) {
			context = pp->contexts;
			if (context->position < context->tokens.count) {
				pushed = zc_vec_at(&context->tokens, context->position);
				*token = *pushed;
				context->position++;
				pp->raw_changes_after = context->changes_after;
				return 1;
			}

			pp->contexts = context->next;
			zc_vec_free(&context->tokens);
			free(context);
		}

		/* Reads the numbers of an #embed resource next, one token at a time, before the text that follows the directive. */
		if (pp->embeds != NULL) {
			found = read_embed_token(pp, token);
			if (found != 0)
				return 1;
			continue;
		}

		/* Answers the end when no file is left to read. */
		source = pp->source;
		if (source == NULL)
			break;

		/* Reads one more line of the file, or one more token of it. */
		at_end = 0;
		if (skipping(pp)) {
			/* A group that is not taken is read a line at a time. */
			if (source->position >= source->length)
				at_end = 1;
			else
				skip_group_line(pp, source);
		} else if (pp->options->traditional != 0 && pp->options->preprocessed == 0) {
			/* The traditional mode reads a text line as text; only a '#' in the first column begins a directive. */
			if (source->position >= source->length) {
				at_end = 1;
			} else if (source->text[source->position] == '#') {
				memset(&directive_hash, 0, sizeof(directive_hash));
				directive_hash.kind = PP_TOKEN_PUNCTUATOR;
				directive_hash.spelling = pp_intern(pp, "#", 1);
				directive_hash.length = 1;
				directive_hash.loc = pp_source_loc(source, source->position);
				directive_hash.flags = PP_TOKEN_LINE_START;
				directive_hash.depth = source->depth;
				source->position++;
				source->at_line_start = 0;
				read_directive(pp, &directive_hash);
			} else {
				lexed = pp_trad_read_line(pp, source, token);
				if (lexed > 0) {
					if (source->guard_state == GUARD_UNDECIDED || source->guard_state == GUARD_CLOSED)
						source->guard_state = GUARD_NONE;
					return 1;
				}
				if (lexed < 0)
					at_end = 1;
			}
		} else {
			lexed = pp_lex_text_token(pp, source, token);
			if (lexed > 0) {
				/* A '#' that starts a line begins a directive, which leaves no token. */
				hash = is_hash(token);

				/* In preprocessed input a '#' after white space is text: the output writes a '#' that a macro made so. */
				if (pp->options->preprocessed != 0 && (token->flags & PP_TOKEN_LEADING_SPACE) != 0)
					hash = 0;
				if (hash && (token->flags & PP_TOKEN_LINE_START) != 0) {
					read_directive(pp, token);
				} else {
					/* A token before or after the guard group means the file is not guarded by it. */
					if (source->guard_state == GUARD_UNDECIDED || source->guard_state == GUARD_CLOSED)
						source->guard_state = GUARD_NONE;
					return 1;
				}
			} else if (lexed < 0) {
				at_end = 1;
			}
		}

		/* Stops reading after an error that ended the run. */
		if (pp->stopped)
			break;

		/* Leaves the file whose text is used up. */
		if (at_end) {
			if (source->parent != NULL) {
				pop_source(pp);

				/* Back in the main file: the next -include file is read before its text. */
				if (pp->source->parent == NULL)
					open_next_forced(pp);
				if (pp->stopped)
					break;
			} else {
				/* The main file ends the translation unit; its open groups are checked once. */
				if (pp->ended == 0)
					check_open_conditions(pp, source);
				pp->ended = 1;
				break;
			}
		}
	}

	/* Reports the end of the translation unit. */
	memset(token, 0, sizeof(*token));
	token->kind = PP_TOKEN_END;

	/* Places the end of the main file at the end of its last line, so that a message about a missing token names a place. */
	if (pp->ended != 0 && pp->source != NULL) {
		end = pp->source->length;
		if (end > 0)
			end--;
		token->loc = pp_source_loc(pp->source, end);
	}
	return 0;
}

/*
 * Pushes tokens to be read again before anything else.
 */
void
pp_unread(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count)
{
	pp_unread_after(pp, tokens, count, 0);
}

/*
 * Pushes tokens to be read again before anything else, which were read
 * before the last changes_after changes of file that are still to be written.
 */
void
pp_unread_after(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	size_t changes_after)
{
	struct pp_context *context;
	struct pp_token *copy;
	size_t index;

	/* Builds a context holding copies of the tokens, in order. */
	context = zc_xmalloc(sizeof(*context));
	zc_vec_init(&context->tokens, sizeof(struct pp_token));
	context->position = 0;
	context->changes_after = changes_after;
	for (index = 0; index < count; index++) {
		copy = zc_vec_push(&context->tokens);
		*copy = tokens[index];
	}

	/* Puts it on top, so that its tokens come first. */
	context->next = pp->contexts;
	pp->contexts = context;
}

/*
 * Returns the definition of a macro name, or NULL when it is not defined.
 */
struct pp_macro *
pp_macro_find(
	struct pp_state *pp,
	const char *name)
{
	struct pp_macro *macro;

	/* Looks the name up; the tombstone of an #undef counts as not defined. */
	macro = zc_hash_get(&pp->macros, name, strlen(name));
	if (macro == &pp_undefined_marker)
		return NULL;

	/* Reports the definition, or NULL for a name never defined. */
	return macro;
}

/*
 * Tells whether the header named in a __has_include operand can be found.
 */
int
pp_has_include(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	int next,
	int *found)
{
	struct zc_vec expanded;
	const char *operator_name;
	size_t start;
	char *name;
	char *path;
	int angled;
	int system;
	int standard;
	int status;
	int named;

	/* Starts with nothing found and no name read. */
	*found = 0;
	name = NULL;
	angled = 0;
	operator_name = (next != 0) ? "__has_include_next" : "__has_include";

	/* An operand with nothing in it names no header. */
	if (count == 0) {
		zc_error(pp->diag, NULL, "malformed %s", operator_name);
		return -1;
	}

	/* The first form is one header-name token; the second is considered only when the first does not match. */
	if (count == 1 && tokens[0].kind == PP_TOKEN_HEADER_NAME) {
		named = header_name_from_tokens(tokens, count, &name, &angled);
	} else {
		status = pp_expand_line(pp, tokens, count, &expanded);
		if (status < 0) {
			zc_vec_free(&expanded);
			return -1;
		}

		named = header_name_from_tokens(expanded.items, expanded.count, &name, &angled);
		zc_vec_free(&expanded);
	}

	/* Tokens of no header-name form are an error. */
	if (named != 0) {
		zc_error(pp->diag, &tokens[0].loc, "malformed %s", operator_name);
		return -1;
	}

	/* Searches as #include or #include_next does; the file is neither read nor listed as a dependency. */
	start = 0;
	if (next != 0)
		start = pp->source->next_search;
	system = 0;
	path = search_include(pp, name, angled, start, &system, &standard, NULL);
	free(name);

	/* A path means the header exists. */
	if (path != NULL) {
		*found = 1;
		free(path);
	}

	/* Succeeded: *found tells whether the header exists. */
	return 0;
}

/*
 * Tells whether the resource named in a __has_embed operand can be found and
 * whether it is empty.
 */
int
pp_has_embed(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	long *value)
{
	struct embed_params params;
	struct zc_vec expanded;
	const struct pp_token *items;
	const struct zc_loc *where;
	size_t item_count;
	size_t used;
	size_t size;
	char *name;
	int angled;
	int status;
	int named;
	int found;

	*value = 0;
	name = NULL;
	angled = 0;
	size = 0;

	/* An operand with nothing in it names no resource. */
	if (count == 0) {
		zc_error(pp->diag, NULL, "malformed __has_embed");
		return -1;
	}

	where = &tokens[0].loc;

	/* The first form is a header-name token and the parameters as written; the second is considered only when the first does not match, and is expanded as normal text (C23 6.10.2 paragraph 5). */
	zc_vec_init(&expanded, sizeof(struct pp_token));
	items = tokens;
	item_count = count;
	if (tokens[0].kind != PP_TOKEN_HEADER_NAME) {
		status = pp_expand_line(pp, tokens, count, &expanded);
		if (status < 0) {
			zc_vec_free(&expanded);
			return -1;
		}

		items = expanded.items;
		item_count = expanded.count;
	}

	/* Splits the operand into the resource name and the embed parameters. */
	named = embed_name_from_tokens(items, item_count, &name, &angled, &used);
	if (named != 0) {
		zc_error(pp->diag, where, "malformed __has_embed");
		zc_vec_free(&expanded);
		return -1;
	}

	/* Reads the parameters; one this implementation does not support makes the answer 0, with no search. */
	status = parse_embed_parameters(pp, items + used, item_count - used, &params);
	if (status < 0) {
		free(name);
		zc_vec_free(&expanded);
		return -1;
	}

	if (params.unsupported != NULL) {
		free(name);
		zc_vec_free(&expanded);
		return 0;
	}

	/* Searches for the resource, reading only its width. */
	found = read_embed_resource(pp, name, angled, &params, where, NULL, &size);
	free(name);
	zc_vec_free(&expanded);
	if (found < 0)
		return -1;

	/* The three answers of C23 6.10.2 paragraph 7: not found stays 0, an empty resource is 2, any other is 1. */
	if (found > 0) {
		if (size == 0)
			*value = 2;
		else
			*value = 1;
	}

	/* Succeeded: *value is the answer. */
	return 0;
}

/* Adds every "name=value" of a NULL-terminated table to the predefined macros. */
static void
push_predefines(
	struct pp_options *options,
	const char *const *table)
{
	struct pp_define *define;
	size_t index;

	/* Adds each entry as a definition made before the command line's. */
	for (index = 0; table[index] != NULL; index++) {
		define = zc_vec_push(&options->predefines);
		define->undefine = 0;
		define->text = table[index];
	}
}

/*
 * Dispatches one directive line; hash is its '#'.
 *
 * The rest of the line is read here and by the directive's own reader, so
 * that nothing of it is left for the next token.  Returns 0 (the directive
 * leaves no token).
 */
static int
read_directive(
	struct pp_state *pp,
	const struct pp_token *hash)
{
	struct pp_source *source;
	struct pp_token name;
	struct zc_loc loc;
	enum directive_kind kind;
	size_t saved_position;
	int status;
	int is_skipped;

	source = pp->source;
	loc = hash->loc;

	/* Any directive line, the null one and an #include whose file is not read again included, ends the search for the '(' of a function-like macro named before it. */
	pp->lookahead_breaks++;

	/* A directive between the arguments of a macro invocation is refused and left without effect. */
	if (pp->collecting_arguments != 0) {
		zc_error(pp->diag, &loc, "preprocessing directive inside the arguments of a macro invocation");
		pp_lex_skip_line(pp, source);
		return 0;
	}

	/* Reads the directive's name; a '#' alone on its line is the null directive (C90 6.8.7). */
	is_skipped = skipping(pp);
	saved_position = source->position;
	status = pp_lex_token(pp, source, 0, &name);
	if (status <= 0)
		return 0;

	/* Preprocessed input has only line markers, #pragma, #ident, and the #define and #undef lines that -dD keeps. */
	if (pp->options->preprocessed != 0 && is_skipped == 0) {
		kind = find_directive(&name, pp->options->standard);
		if (name.kind == PP_TOKEN_PP_NUMBER) {
			/* A line marker "# 12 "file" 1": read again from its number. */
			source->position = saved_position;
			directive_line(pp, 1);
		} else if (kind == DIRECTIVE_PRAGMA) {
			directive_pragma(pp, &loc);
		} else if (kind == DIRECTIVE_IDENT) {
			directive_ident(pp, &loc, name.spelling, 0);
		} else if (kind == DIRECTIVE_DEFINE || kind == DIRECTIVE_UNDEF) {
			/* No macro is expanded again, so the definition is dropped. */
			pp_lex_skip_line(pp, source);
		} else {
			zc_error(pp->diag, &loc, "preprocessing directive in preprocessed input");
			pp_lex_skip_line(pp, source);
		}

		return 0;
	}

	/* Finds the directive the name stands for. */
	kind = find_directive(&name, pp->options->standard);

	/* A group that is skipped carries out only the directives that open and close groups. */
	if (is_skipped != 0) {
		if (kind != DIRECTIVE_IF && kind != DIRECTIVE_IFDEF && kind != DIRECTIVE_IFNDEF &&
		    kind != DIRECTIVE_ELIF && kind != DIRECTIVE_ELIFDEF && kind != DIRECTIVE_ELIFNDEF &&
		    kind != DIRECTIVE_ELSE && kind != DIRECTIVE_ENDIF) {
			pp_lex_skip_line(pp, source);
			return 0;
		}
	}

	/* A line marker "# 12 "file"" is an extension taken in any C input; in assembler input it stays a comment. */
	if (kind == DIRECTIVE_UNKNOWN && name.kind == PP_TOKEN_PP_NUMBER && pp->options->assembler == 0) {
		if (pp->options->pedantic != 0 && source->system == 0) {
			if (pp->options->pedantic_errors != 0)
				zc_error(pp->diag, &loc, "style of line directive is an extension");
			else
				zc_warning(pp->diag, &loc, "style of line directive is an extension");
		}

		note_directive(source, DIRECTIVE_LINE);
		source->position = saved_position;
		directive_line(pp, 1);
		return 0;
	}

	/* A '#' line that names no directive is an error, or an assembler comment that is dropped. */
	if (kind == DIRECTIVE_UNKNOWN) {
		if (pp->options->assembler == 0) {
			if (name.kind == PP_TOKEN_IDENTIFIER)
				zc_error(pp->diag, &loc, "invalid preprocessing directive #%s", name.spelling);
			else
				zc_error(pp->diag, &loc, "invalid preprocessing directive");
		}

		pp_lex_skip_line(pp, source);
		return 0;
	}

	/* Records what the directive does to the file's include-guard candidacy. */
	note_directive(source, kind);

	/* Carries out the directive. */
	switch (kind) {
	case DIRECTIVE_DEFINE:
		pp_define_macro(pp, &loc);
		break;
	case DIRECTIVE_UNDEF:
		directive_undef(pp, &loc);
		break;
	case DIRECTIVE_INCLUDE:
		directive_include(pp, &loc, 0);
		break;
	case DIRECTIVE_INCLUDE_NEXT:
		directive_include(pp, &loc, 1);
		break;
	case DIRECTIVE_IF:
		directive_if(pp, &loc, PP_DIR_IF);
		break;
	case DIRECTIVE_IFDEF:
		directive_if(pp, &loc, PP_DIR_IFDEF);
		break;
	case DIRECTIVE_IFNDEF:
		directive_if(pp, &loc, PP_DIR_IFNDEF);
		break;
	case DIRECTIVE_ELIF:
		directive_elif(pp, &loc);
		break;
	case DIRECTIVE_ELIFDEF:
		directive_elifdef(pp, &loc, 0);
		break;
	case DIRECTIVE_ELIFNDEF:
		directive_elifdef(pp, &loc, 1);
		break;
	case DIRECTIVE_EMBED:
		directive_embed(pp, &loc);
		break;
	case DIRECTIVE_ELSE:
		directive_else(pp, &loc);
		break;
	case DIRECTIVE_ENDIF:
		directive_endif(pp, &loc);
		break;
	case DIRECTIVE_LINE:
		directive_line(pp, 0);
		break;
	case DIRECTIVE_ERROR:
		directive_error(pp, &loc);
		break;
	case DIRECTIVE_WARNING:
		directive_warning(pp, &loc);
		break;
	case DIRECTIVE_PRAGMA:
		directive_pragma(pp, &loc);
		break;
	case DIRECTIVE_IDENT:
		directive_ident(pp, &loc, name.spelling, 1);
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "unknown directive kind");
		break;
	}

	/* Succeeded: the directive line is used up. */
	return 0;
}

/* Carries out #undef. */
static void
directive_undef(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct pp_source *source;
	struct pp_token name;
	struct pp_macro *existing;
	int status;
	int different;

	source = pp->source;

	/* Reads the macro's name. */
	status = pp_lex_token(pp, source, 0, &name);
	if (status <= 0) {
		zc_error(pp->diag, loc, "no macro name given in #undef");
		return;
	}

	if (name.kind != PP_TOKEN_IDENTIFIER) {
		zc_error(pp->diag, loc, "macro names must be identifiers");
		pp_lex_skip_line(pp, source);
		return;
	}

	/* defined and the built-in macros cannot be undefined (C90 6.8.8). */
	different = strcmp(name.spelling, "defined");
	existing = zc_hash_get(&pp->macros, name.spelling, name.length);
	if (different == 0 || (existing != NULL && existing->builtin != 0)) {
		zc_error(pp->diag, loc, "\"%s\" cannot be undefined", name.spelling);
		pp_lex_skip_line(pp, source);
		return;
	}

	/* The table never removes a key, so the tombstone says the name is gone. */
	zc_hash_put(&pp->macros, name.spelling, name.length, &pp_undefined_marker);
	pp_echo_definition(pp, loc, name.spelling, NULL);

	/* Warns about text after the name. */
	warn_extra_tokens(pp, "undef");
}

/*
 * Carries out #include.
 *
 * The name is a header-name token, or the macro-expanded form of the line
 * that gives a string literal or a "<" ... ">" sequence (C90 6.8.2).  The
 * rest of the line is read before the included file is pushed, so that the
 * line is never read again after the file ends.
 */
static void
directive_include(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int next)
{
	struct pp_source *source;
	const char *directive;
	size_t start;
	struct pp_token first;
	struct pp_token *slot;
	struct zc_vec line;
	struct zc_vec expanded;
	struct zc_buf echo;
	char *name;
	int angled;
	int status;
	int named;

	source = pp->source;
	name = NULL;
	angled = 0;
	directive = (next != 0) ? "include_next" : "include";

	/* #include_next is an extension of the language; in the main file it searches from the start, as #include does. */
	start = 0;
	if (next != 0) {
		if (pp->options->pedantic != 0 && source->system == 0) {
			if (pp->options->pedantic_errors != 0)
				zc_error(pp->diag, loc, "#include_next is an extension");
			else
				zc_warning(pp->diag, loc, "#include_next is an extension");
		}
		if (source->parent == NULL)
			zc_warning(pp->diag, loc, "#include_next in primary source file");
		start = source->next_search;
	}

	/* Reads the first token, where a header-name is allowed. */
	status = pp_lex_token(pp, source, 1, &first);
	if (status <= 0) {
		zc_error(pp->diag, loc, "#%s expects \"FILENAME\" or <FILENAME>", directive);
		return;
	}

	if (first.kind == PP_TOKEN_HEADER_NAME) {
		/* The delimiters say where to search; the name is between them. */
		if (first.spelling[0] == '<')
			angled = 1;
		name = zc_xstrndup(first.spelling + 1, first.length - 2);

		/* Warns about text after the name. */
		warn_extra_tokens(pp, directive);
	} else {
		/* Collects the whole line, the first token included. */
		zc_vec_init(&line, sizeof(struct pp_token));
		slot = zc_vec_push(&line);
		*slot = first;
		collect_line(pp, &line);

		/* Expands the macros of the line, which must then give one of the two forms. */
		status = pp_expand_line(pp, line.items, line.count, &expanded);
		zc_vec_free(&line);
		if (status < 0) {
			zc_vec_free(&expanded);
			return;
		}

		named = include_name_from_tokens(pp, &expanded, loc, &name, &angled);
		zc_vec_free(&expanded);
		if (named != 0)
			return;
	}

	/* -dI writes the line, with the name the line came to, before the file's text. */
	if (pp->options->dump_includes != 0) {
		zc_buf_init(&echo);
		zc_buf_printf(&echo, "#%s %c%s%c", directive, angled ? '<' : '"', name, angled ? '>' : '"');
		pp_echo_line(pp, loc, &echo);
		zc_buf_free(&echo);
	}

	/* Searches for the file and starts reading it. */
	open_include(pp, name, angled, start, loc);
	free(name);
}

/* Carries out #if, #ifdef and #ifndef (kind PP_DIR_*). */
static void
directive_if(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int kind)
{
	struct pp_source *source;
	struct pp_token name;
	struct pp_macro *macro;
	enum pp_cond_state state;
	const char *directive;
	int value;
	int status;
	int valid;
	int top_level;

	source = pp->source;

	/* A group inside one that is not taken is not taken, and its test is not evaluated. */
	if (skipping(pp)) {
		push_condition(source, PP_COND_PARENT_SKIPPING, loc);
		pp_lex_skip_line(pp, source);
		return;
	}

	top_level = 0;
	if (source->conditions.count == 0)
		top_level = 1;
	value = 0;
	valid = 0;

	/* Finds out whether the group is taken. */
	if (kind == PP_DIR_IF) {
		pp_eval_if(pp, loc, &value);
	} else {
		directive = "ifdef";
		if (kind == PP_DIR_IFNDEF)
			directive = "ifndef";

		status = pp_lex_token(pp, source, 0, &name);
		if (status <= 0) {
			zc_error(pp->diag, loc, "no macro name given in #%s", directive);
		} else if (name.kind != PP_TOKEN_IDENTIFIER) {
			zc_error(pp->diag, loc, "macro names must be identifiers");
			pp_lex_skip_line(pp, source);
		} else {
			valid = 1;
			macro = pp_macro_find(pp, name.spelling);
			if (macro != NULL)
				value = 1;
			else if (is_has_operator_name(pp, name.spelling))
				value = 1;
			if (macro != NULL || value == 0)
				pp_echo_use(pp, loc, name.spelling, macro);
			if (kind == PP_DIR_IFNDEF)
				value = !value;
			warn_extra_tokens(pp, directive);
		}
	}

	/* A file that starts with one #ifndef may be skipped later while its macro is defined. */
	if (kind == PP_DIR_IFNDEF && top_level != 0 && source->guard_state == GUARD_UNDECIDED) {
		if (valid != 0) {
			source->guard_state = GUARD_OPEN;
			source->guard_name = name.spelling;
		} else {
			source->guard_state = GUARD_NONE;
		}
	}

	/* Opens the group, taken or looking for a later one that is. */
	state = PP_COND_LOOKING;
	if (value != 0)
		state = PP_COND_TAKING;
	push_condition(source, state, loc);
}

/* Carries out #elif. */
static void
directive_elif(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct pp_source *source;
	struct pp_condition *condition;
	size_t depth;
	int value;
	int status;

	source = pp->source;
	depth = source->conditions.count;

	/* An #elif needs an open #if of the same file (C90 6.8.1). */
	if (depth == 0) {
		zc_error(pp->diag, loc, "#elif without #if");
		pp_lex_skip_line(pp, source);
		return;
	}

	condition = zc_vec_at(&source->conditions, depth - 1);
	if (condition->seen_else != 0) {
		zc_error(pp->diag, loc, "#elif after #else");
		pp_lex_skip_line(pp, source);
		return;
	}

	/* A guarded file has no alternative groups. */
	if (depth == 1 && source->guard_state == GUARD_OPEN)
		source->guard_state = GUARD_NONE;

	/* A group already taken ends the choice; one that is looking evaluates its test; the rest stay skipped. */
	if (condition->state == PP_COND_TAKING) {
		condition->state = PP_COND_DONE;
		pp_lex_skip_line(pp, source);
	} else if (condition->state == PP_COND_LOOKING) {
		value = 0;
		status = pp_eval_if(pp, loc, &value);
		condition = zc_vec_at(&source->conditions, depth - 1);
		if (status == 0 && value != 0)
			condition->state = PP_COND_TAKING;
	} else {
		pp_lex_skip_line(pp, source);
	}
}

/* Carries out #else. */
static void
directive_else(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct pp_source *source;
	struct pp_condition *condition;
	size_t depth;

	source = pp->source;
	depth = source->conditions.count;

	/* An #else needs an open #if of the same file, with no #else yet (C90 6.8.1). */
	if (depth == 0) {
		zc_error(pp->diag, loc, "#else without #if");
		pp_lex_skip_line(pp, source);
		return;
	}

	condition = zc_vec_at(&source->conditions, depth - 1);
	if (condition->seen_else != 0) {
		zc_error(pp->diag, loc, "#else after #else");
		pp_lex_skip_line(pp, source);
		return;
	}

	/* A guarded file has no alternative groups. */
	if (depth == 1 && source->guard_state == GUARD_OPEN)
		source->guard_state = GUARD_NONE;

	/* Takes the group if none was taken, and closes the choice. */
	condition->seen_else = 1;
	if (condition->state == PP_COND_TAKING) {
		condition->state = PP_COND_DONE;
		warn_extra_tokens(pp, "else");
	} else if (condition->state == PP_COND_LOOKING) {
		condition->state = PP_COND_TAKING;
		warn_extra_tokens(pp, "else");
	} else {
		pp_lex_skip_line(pp, source);
	}
}

/* Carries out #endif. */
static void
directive_endif(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct pp_source *source;
	struct pp_condition *condition;
	enum pp_cond_state state;
	size_t depth;

	source = pp->source;
	depth = source->conditions.count;

	/* An #endif needs an open #if of the same file (C90 6.8.1). */
	if (depth == 0) {
		zc_error(pp->diag, loc, "#endif without #if");
		pp_lex_skip_line(pp, source);
		return;
	}

	/* Closes the group; the end of the file's one outermost group may end a guard. */
	condition = zc_vec_at(&source->conditions, depth - 1);
	state = condition->state;
	zc_vec_truncate(&source->conditions, depth - 1);
	if (depth == 1 && source->guard_state == GUARD_OPEN)
		source->guard_state = GUARD_CLOSED;

	/* Warns about text after #endif, except in a group that was never read. */
	if (state == PP_COND_PARENT_SKIPPING)
		pp_lex_skip_line(pp, source);
	else
		warn_extra_tokens(pp, "endif");
}

/*
 * Carries out #line, or a line marker of preprocessed input.
 *
 * The line number and the file name apply from the next line of the file
 * on.  A marker is not macro-expanded, and after its name it may have the
 * flag 1 (a file entered) or 2 (a file returned to), then 3 (a system
 * header), then 4 (taken as 3), in that order; a marker with a name makes
 * the file a system header or not by the flag 3.  A marker with the flag 2
 * must name the file that the last entry not yet returned from came from, or
 * give an empty name, which stands for that file; any other is dropped with a
 * warning.
 */
static void
directive_line(
	struct pp_state *pp,
	int from_marker)
{
	struct pp_source *source;
	struct pp_file_change *change;
	struct zc_vec line;
	struct zc_vec expanded;
	struct zc_loc next;
	struct zc_loc line_end;
	const struct pp_token *tokens;
	const char *spelling;
	const char *from_file;
	const char *includer;
	const char **slot;
	char *name;
	uint64_t number;
	long physical;
	size_t count;
	size_t index;
	size_t used;
	int expanded_made;
	int status;
	int valid;
	int flag;
	int last_flag;
	int entry;
	int system;

	source = pp->source;
	name = NULL;
	expanded_made = 0;
	last_flag = 0;
	entry = 0;
	includer = NULL;
	system = source->system;

	/* Collects the rest of the line. */
	zc_vec_init(&line, sizeof(struct pp_token));
	collect_line(pp, &line);
	tokens = line.items;
	count = line.count;

	/* A #line directive is macro-expanded; a marker is taken as it stands. */
	if (from_marker == 0) {
		status = pp_expand_line(pp, line.items, line.count, &expanded);
		expanded_made = 1;
		if (status < 0) {
			zc_vec_free(&line);
			zc_vec_free(&expanded);
			return;
		}

		tokens = expanded.items;
		count = expanded.count;
	}

	/* The first token is the line number: decimal digits only (C90 6.8.4).  A missing one is reported at the end of the line, where it should stand. */
	valid = 0;
	if (count == 0) {
		line_end = pp_source_loc(source, source->position - 1);
		zc_error(pp->diag, &line_end, "#line requires a line number");
	} else if (tokens[0].kind != PP_TOKEN_PP_NUMBER) {
		zc_error(pp->diag, &tokens[0].loc, "\"%s\" after #line is not a positive integer", tokens[0].spelling);
	} else {
		valid = 1;
		spelling = tokens[0].spelling;
		for (index = 0; index < tokens[0].length; index++) {
			if (spelling[index] < '0' || spelling[index] > '9')
				valid = 0;
		}

		if (valid == 0)
			zc_error(pp->diag, &tokens[0].loc, "\"%s\" after #line is not a positive integer", spelling);
	}

	/* Out-of-range line numbers are only diagnosed under -pedantic (warning, or error with -pedantic-errors). */
	number = 0;
	if (valid != 0) {
		status = zc_int_parse(tokens[0].spelling, tokens[0].length, 10, &number);
		if (status != 0 || number > 2147483647UL || (number == 0 && from_marker == 0)) {
			if (pp->options->pedantic != 0 && source->system == 0) {
				if (pp->options->pedantic_errors != 0)
					zc_error(pp->diag, &tokens[0].loc, "line number out of range");
				else
					zc_warning(pp->diag, &tokens[0].loc, "line number out of range");
			}

			if (status != 0 || number > 2147483647UL)
				number = 2147483647UL;
		} else if (number > 32767UL &&
		           pp->options->pedantic != 0 &&
		           pp->options->standard == PP_STD_C89 &&
		           source->system == 0) {
			if (pp->options->pedantic_errors != 0)
				zc_error(pp->diag, &tokens[0].loc, "line number out of range for C90");
			else
				zc_warning(pp->diag, &tokens[0].loc, "line number out of range for C90");
		}
	}

	/* An optional string literal names the file; only \\ and \" are escapes in it. */
	if (valid != 0 && count > 1) {
		if (tokens[1].kind != PP_TOKEN_STRING_LITERAL || tokens[1].spelling[0] != '"') {
			zc_error(pp->diag, &tokens[1].loc, "invalid file name \"%s\" in #line", tokens[1].spelling);
			valid = 0;
		} else {
			name = zc_xmalloc(tokens[1].length);
			used = 0;
			for (index = 1; index + 1 < tokens[1].length; index++) {
				if (tokens[1].spelling[index] == '\\' && index + 2 < tokens[1].length &&
				    (tokens[1].spelling[index + 1] == '\\' || tokens[1].spelling[index + 1] == '"'))
					index++;
				name[used] = tokens[1].spelling[index];
				used++;
			}

			name[used] = '\0';
		}
	}

	/* A #line directive with more after the file name is questionable; a marker has its flags there. */
	if (valid != 0 && from_marker == 0 && count > 2)
		report_extra_tokens(pp, &tokens[2].loc, source->system, "line");

	/* Reads the marker's flags: 1 or 2, then 3, then 4 after 3; the first that breaks the order is an error, and what follows it is extra. */
	index = 2;
	if (valid != 0 && from_marker != 0 && name != NULL) {
		system = 0;
		while (index < count && last_flag != 4) {
			flag = 0;
			if (tokens[index].kind == PP_TOKEN_PP_NUMBER && tokens[index].length == 1)
				flag = tokens[index].spelling[0] - '0';
			if (flag <= last_flag ||
			    flag > 4 ||
			    (flag == 4 && last_flag != 3) ||
			    (flag == 2 && last_flag != 0)) {
				zc_error(pp->diag, &tokens[index].loc, "invalid flag \"%s\" in line directive", tokens[index].spelling);
				index++;
				break;
			}

			if (flag >= 3)
				system = 1;
			last_flag = flag;
			index++;
			if (flag == 1 || flag == 2)
				entry = flag;
		}

		if (index < count)
			report_extra_tokens(pp, &tokens[index].loc, source->system, NULL);

		/* A return goes to the file that the innermost entry came from; a marker that would return elsewhere is dropped whole. */
		if (entry == 2) {
			status = leave_marker_file(pp, source, &tokens[2].loc, name, &includer);
			if (status != 0)
				valid = 0;
		}
	}

	/* Makes the next physical line carry the number, and the file the name. */
	if (valid != 0) {
		from_file = source->presumed;
		source->line_offset = 0;
		next = pp_source_loc(source, source->position);
		physical = (long)next.line;
		source->line_offset = (long)number - physical;
		if (entry == 2)
			source->presumed = includer;
		else if (name != NULL)
			source->presumed = pp_intern(pp, name, strlen(name));

		/* An entered file remembers the name to return to. */
		if (entry == 1) {
			slot = zc_vec_push(&source->marker_includers);
			*slot = from_file;
		}

		/* A marker that enters or leaves a file, or changes whether it is a system header, is a change of file for the text output. */
		if (from_marker != 0 &&
		    (entry != 0 || system != source->system) &&
		    pp->keep_file_changes != 0 &&
		    source->drop_text == 0) {
			change = zc_vec_push(&pp->file_changes);
			change->file = source->presumed;
			change->line = (unsigned long)number;
			change->depth = source->depth;
			change->system = system;

			/* The pushed item is zero-filled: a flag 1 enters a file, and no flag 1 or 2 neither enters nor returns. */
			if (entry == 1) {
				change->entered = 1;
				change->from_file = from_file;
				change->from_line = tokens[0].loc.line;
			} else if (entry == 0) {
				change->plain = 1;
			}
		}

		source->system = system;
	}

	/* Releases the lists. */
	free(name);
	zc_vec_free(&line);
	if (expanded_made != 0)
		zc_vec_free(&expanded);
}

/*
 * Ends the innermost file that a line marker entered, for a marker with the
 * flag 2 and the given name.
 *
 * The entries belong to the file that holds the markers: a marker returns
 * neither from a file that #include opened nor to the one before it.  loc is
 * the flag, for the warning.  Returns 0 with *includer the interned name of
 * the file returned to, or -1, and nothing is ended, when no file is entered
 * or the name is not that of the file it was entered from.
 */
static int
leave_marker_file(
	struct pp_state *pp,
	struct pp_source *source,
	const struct zc_loc *loc,
	const char *name,
	const char **includer)
{
	const char *const *innermost;
	int nested;
	int difference;

	/* The name must be that of the file the innermost entry came from; an empty name stands for it. */
	nested = 0;
	if (source->marker_includers.count != 0) {
		innermost = zc_vec_at(&source->marker_includers, source->marker_includers.count - 1);
		*includer = *innermost;
		difference = strcmp(name, *innermost);
		if (difference == 0 || name[0] == '\0')
			nested = 1;
	}

	/* A marker that does not nest says nothing that can be relied on; a system header's is not the program's to mend. */
	if (nested == 0) {
		if (source->system == 0 && pp->marker_warnings < 10) {
			zc_warning(pp->diag, loc, "file \"%s\" linemarker ignored due to incorrect nesting", name);
			pp->marker_warnings++;
		}
		return -1;
	}

	/* Succeeded: the entry is ended. */
	source->marker_includers.count--;
	return 0;
}

/* Carries out #error: an error with the line's text. */
static void
directive_error(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct zc_vec line;
	struct zc_buf text;
	const char *message;

	/* Collects the rest of the line and joins its tokens as the message. */
	zc_vec_init(&line, sizeof(struct pp_token));
	collect_line(pp, &line);
	zc_buf_init(&text);
	append_tokens(&text, line.items, line.count);
	zc_buf_putc(&text, '\0');

	/* The first token's leading space only separates it from the directive's name. */
	message = (const char *)text.data;
	if (message[0] == ' ')
		message++;

	/* Reports the message and goes on, so that later errors are found too. */
	zc_error(pp->diag, loc, "#error %s", message);

	zc_buf_free(&text);
	zc_vec_free(&line);
}

/*
 * Carries out #pragma: once is carried out and not written, an OpenMP directive, a loop pragma or an options pragma is passed on, others are dropped or kept for -E.
 *
 * With openmp a "#pragma omp" line, with loop_pragmas a line of a loop
 * pragma, and any line of an options pragma, becomes PRAGMA_BEGIN, the line's tokens and PRAGMA_END, which
 * pp_next returns.  When the run keeps pragma lines (-E output) every line
 * but an omp or once one is pushed as one token of its own, which pp_next returns
 * only to a reader that asked for them.  A line that is neither passed on
 * nor kept is dropped, with a warning when asked for.
 */
static void
directive_pragma(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct pp_source *source;
	struct zc_vec line;
	struct zc_buf text;
	const struct pp_token *tokens;
	enum pragma_class class;

	source = pp->source;

	/* Collects the rest of the line. */
	zc_vec_init(&line, sizeof(struct pp_token));
	collect_line(pp, &line);
	tokens = line.items;

	/* Tells what the line is. */
	class = classify_pragma(pp, tokens, line.count);

	/* #pragma once: this file is not read again (and is remembered by the name it was opened under); a token after once is warned about and the once still holds. */
	if (class == PRAGMA_ONCE) {
		if (line.count > 1)
			report_extra_tokens(pp, &tokens[1].loc, source->system, "pragma once");
		if (source->path != NULL)
			zc_hash_put(&pp->once_paths, source->path, strlen(source->path), &pp_present_marker);
	}

	if (class == PRAGMA_ONCE) {
		/* #pragma once is carried out and not written; in the main file it has nothing to keep from being read again. */
		if (source->parent == NULL)
			zc_warning(pp->diag, &tokens[0].loc, "#pragma once in main file");
	} else if (class == PRAGMA_OMP) {
		/* An OpenMP directive goes to the front end with its macros expanded, whether or not -E writes the line. */
		push_pragma_tokens(pp, &tokens[0], loc, source->depth, source->system, tokens + 1, line.count - 1, 0, 0);
	} else if ((class == PRAGMA_LOOP || class == PRAGMA_OPTIONS) && pp->keep_pragmas == 0) {
		/* A loop or an options pragma goes to the front end as written. */
		push_pragma_tokens(pp, &tokens[0], loc, source->depth, source->system, tokens + 1, line.count - 1, 1, 0);
	} else if (pp->keep_pragmas != 0) {
		/* Keeps the line, as text, for the reader that writes the preprocessed output. */
		zc_buf_init(&text);
		zc_buf_puts(&text, "#pragma");
		append_tokens(&text, line.items, line.count);
		keep_line(pp, loc, &text);
		zc_buf_free(&text);
	} else if (class == PRAGMA_PACK) {
		/* Drops the line, warning that the layout it asks for is not made. */
		warn_pack_pragma(pp, loc);
		warn_unknown_pragma(pp, loc, source->system);
	} else if (class == PRAGMA_OTHER) {
		/* Drops the line, saying so when asked to. */
		warn_unknown_pragma(pp, loc, source->system);
	}

	zc_vec_free(&line);
}

/*
 * Pushes a whole directive line, as text, to be returned only to the reader
 * that writes the preprocessed output (keep_pragmas).
 */
static void
keep_line(
	struct pp_state *pp,
	const struct zc_loc *loc,
	struct zc_buf *text)
{
	struct pp_token kept;

	memset(&kept, 0, sizeof(kept));
	kept.kind = PP_TOKEN_OTHER;
	kept.spelling = pp_intern(pp, (const char *)text->data, text->length);
	kept.length = text->length;
	kept.loc = *loc;
	kept.flags = PP_TOKEN_LINE_START | PP_TOKEN_PRAGMA;
	kept.depth = pp->source->depth;
	pp_unread(pp, &kept, 1);
}

/*
 * Carries out #ident and #sccs, an extension: the operand, macro-expanded
 * unless the input is preprocessed, must be a string literal without a
 * prefix.  The line is kept as "#ident" and the string for -E output, and
 * otherwise has no effect.
 */
static void
directive_ident(
	struct pp_state *pp,
	const struct zc_loc *loc,
	const char *name,
	int expand)
{
	struct zc_vec line;
	struct zc_vec expanded;
	struct zc_buf text;
	const struct pp_token *tokens;
	size_t count;
	int status;

	/* The directive is an extension of the language. */
	if (pp->options->pedantic != 0 && pp->source->system == 0) {
		if (pp->options->pedantic_errors != 0)
			zc_error(pp->diag, loc, "#%s is an extension", name);
		else
			zc_warning(pp->diag, loc, "#%s is an extension", name);
	}

	/* Collects the line and expands it, as #line does. */
	zc_vec_init(&line, sizeof(struct pp_token));
	zc_vec_init(&expanded, sizeof(struct pp_token));
	collect_line(pp, &line);
	tokens = line.items;
	count = line.count;
	status = 0;
	if (expand != 0) {
		status = pp_expand_line(pp, line.items, line.count, &expanded);
		tokens = expanded.items;
		count = expanded.count;
	}

	if (status < 0) {
		/* The expansion has already reported its error. */
	} else if (count == 0 || tokens[0].kind != PP_TOKEN_STRING_LITERAL || tokens[0].spelling[0] != '"') {
		zc_error(pp->diag, loc, "invalid #%s directive", name);
	} else {
		if (count > 1)
			report_extra_tokens(pp, &tokens[1].loc, pp->source->system, name);

		/* Keeps the line, with only the string, for the preprocessed output. */
		if (pp->keep_pragmas != 0) {
			zc_buf_init(&text);
			zc_buf_puts(&text, "#ident ");
			zc_buf_append(&text, tokens[0].spelling, tokens[0].length);
			keep_line(pp, loc, &text);
			zc_buf_free(&text);
		}
	}

	zc_vec_free(&line);
	zc_vec_free(&expanded);
}

/*
 * Tells which kind of pragma a line of tokens (after "#pragma", unexpanded) is.
 *
 * A first token "once" is #pragma once, and "pack" is #pragma pack.  With
 * openmp, "omp" makes an OpenMP directive.  With loop_pragmas, ivdep,
 * vector, novector and simd, and GCC followed by ivdep, unroll or novector,
 * make a loop pragma.  GCC followed by target, push_options, pop_options,
 * reset_options or visibility makes an options pragma.  Everything else,
 * including omp without openmp and a loop pragma without loop_pragmas, is
 * another line.
 *
 * Procedure referenced: [OMP52] 3.1 (the pragma name omp starts a directive).
 */
static enum pragma_class
classify_pragma(
	const struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count)
{
	const char *first;
	const char *second;

	/* An empty line is another line. */
	if (count == 0)
		return PRAGMA_OTHER;
	first = tokens[0].spelling;

	/* once is understood by the preprocessor itself. */
	if (first == pp->name_pragma_once)
		return PRAGMA_ONCE;

	/* Every form of pack: the packing is not carried out. */
	if (first == pp->name_pack)
		return PRAGMA_PACK;

	/* An OpenMP directive. */
	if (pp->options->openmp != 0 && first == pp->name_omp)
		return PRAGMA_OMP;

	/* A loop pragma. */
	if (pp->options->loop_pragmas != 0) {
		if (first == pp->name_ivdep || first == pp->name_vector || first == pp->name_novector || first == pp->name_simd)
			return PRAGMA_LOOP;

		/* The GCC name space has three loop pragmas. */
		if (first == pp->name_gcc && count >= 2 && tokens[1].kind == PP_TOKEN_IDENTIFIER) {
			second = tokens[1].spelling;
			if (second == pp->name_ivdep || second == pp->name_unroll || second == pp->name_novector)
				return PRAGMA_LOOP;
		}
	}

	/* The pragmas that change the options of the functions after them. */
	if (first == pp->name_gcc && count >= 2 && tokens[1].kind == PP_TOKEN_IDENTIFIER) {
		second = tokens[1].spelling;
		if (second == pp->name_target || second == pp->name_push_options ||
		    second == pp->name_pop_options || second == pp->name_reset_options ||
		    second == pp->name_visibility)
			return PRAGMA_OPTIONS;
	}

	/* Succeeded: nothing the preprocessor knows. */
	return PRAGMA_OTHER;
}

/*
 * Pushes PRAGMA_BEGIN, count tokens and PRAGMA_END to be read before anything else.
 *
 * name is the token that names the name space (omp, ivdep, GCC, ...): its
 * spelling is BEGIN's.  BEGIN starts a line at loc; END is placed at the
 * last token (at BEGIN when there is none).  With no_expand each token
 * is marked so that no macro replaces it; with relocate each token is
 * placed at loc and depth, as the tokens of a _Pragma string have no
 * place of their own.
 */
static void
push_pragma_tokens(
	struct pp_state *pp,
	const struct pp_token *name,
	const struct zc_loc *loc,
	unsigned depth,
	int system,
	const struct pp_token *tokens,
	size_t count,
	int no_expand,
	int relocate)
{
	struct pp_token *line;
	size_t index;

	/* Builds BEGIN, the tokens and END in one array. */
	line = zc_xmalloc((count + 2) * sizeof(*line));
	memset(&line[0], 0, sizeof(line[0]));
	line[0].kind = PP_TOKEN_PRAGMA_BEGIN;
	line[0].spelling = name->spelling;
	line[0].length = name->length;
	line[0].loc = *loc;
	line[0].flags = PP_TOKEN_LINE_START;
	if (system != 0)
		line[0].flags |= PP_TOKEN_SYSTEM_HEADER;
	line[0].depth = depth;

	/* The tokens are the line's own. */
	for (index = 0; index < count; index++) {
		line[index + 1] = tokens[index];
		if (no_expand != 0)
			line[index + 1].flags |= PP_TOKEN_NO_EXPAND;
		if (relocate != 0) {
			line[index + 1].loc = *loc;
			line[index + 1].depth = depth;
		}
	}

	/* END closes the line where the last token is. */
	memset(&line[count + 1], 0, sizeof(line[count + 1]));
	line[count + 1].kind = PP_TOKEN_PRAGMA_END;
	line[count + 1].spelling = pp_intern(pp, "", 0);
	line[count + 1].length = 0;
	line[count + 1].loc = line[count].loc;
	line[count + 1].depth = depth;

	pp_unread(pp, line, count + 2);
	free(line);
}

/*
 * Warns that a #pragma line is dropped, when -Wunknown-pragmas asked for it and the line is not in a system header.
 */
static void
warn_unknown_pragma(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int system)
{
	/* A system header's pragmas are the system's own business. */
	if (system != 0)
		return;

	if (pp->options->warn_unknown_pragmas != 0)
		zc_warning(pp->diag, loc, "unknown pragma ignored");
}

/*
 * Warns that a #pragma pack line is not carried out, unless -Wno-pragmas
 * stopped it.
 *
 * A line in a system header is warned about too: the layout of the
 * structures declared there changes as silently as anywhere else.
 */
static void
warn_pack_pragma(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	if (pp->options->no_warn_pragmas == 0)
		zc_warning(pp->diag, loc, "#pragma pack ignored: the layout of structures and unions is not packed");
}

/*
 * Appends the rest of the directive line to tokens, unexpanded; returns how many were added.
 *
 * The line's new-line is consumed.
 */
static int
collect_line(
	struct pp_state *pp,
	struct zc_vec *tokens)
{
	struct pp_token token;
	struct pp_token *slot;
	int added;
	int status;

	/* Reads tokens up to the end of the line or of the file. */
	added = 0;
	for (;;) {
		status = pp_lex_token(pp, pp->source, 0, &token);
		if (status <= 0)
			break;

		slot = zc_vec_push(tokens);
		*slot = token;
		added++;
	}

	/* Succeeded: the line is read. */
	return added;
}

/* Tells whether the innermost group of the innermost file is being skipped. */
static int
skipping(
	const struct pp_state *pp)
{
	const struct pp_source *source;
	const struct pp_condition *condition;

	/* Outside any file or any group, text is read. */
	source = pp->source;
	if (source == NULL)
		return 0;
	if (source->conditions.count == 0)
		return 0;

	/* The innermost group decides. */
	condition = zc_vec_at(&source->conditions, source->conditions.count - 1);
	if (condition->state != PP_COND_TAKING)
		return 1;

	/* Succeeded: the group is the one being read. */
	return 0;
}

/*
 * Pushes the next -include file over the main file.
 *
 * The files are read one at a time, each as if included from the main file's
 * first line.  A file that cannot be found is an error and the next one is
 * tried; a file already read under #pragma once or an include guard gives
 * nothing, so the following one is tried too.  Stops after the first file that
 * is pushed.
 */
static void
open_next_forced(
	struct pp_state *pp)
{
	const char *const *slot;
	const struct pp_source *top;

	/* Preprocessed input has already had its -include files read. */
	if (pp->options->preprocessed != 0)
		return;

	top = pp->source;

	/* The -imacros files come first; the text of each, and of what it includes, is dropped. */
	while (pp->macro_next < pp->options->macro_includes.count) {
		slot = zc_vec_at(&pp->options->macro_includes, pp->macro_next);
		pp->macro_next++;
		pp->opening_macro_include = 1;
		open_include(pp, *slot, PP_SEARCH_FORCED, 0, NULL);
		pp->opening_macro_include = 0;
		if (pp->stopped)
			return;
		if (pp->source != top)
			return;
	}

	while (pp->forced_next < pp->options->forced_includes.count) {
		slot = zc_vec_at(&pp->options->forced_includes, pp->forced_next);
		pp->forced_next++;
		open_include(pp, *slot, PP_SEARCH_FORCED, 0, NULL);
		if (pp->stopped)
			return;
		if (pp->source != top)
			return;
	}
}

/*
 * Finds an include file by name and pushes it as the innermost source.
 *
 * A file already read under #pragma once, or one whose include guard macro
 * is defined, is found but not read again.  Returns 0, or -1 after a
 * diagnostic.
 */
static int
open_include(
	struct pp_state *pp,
	const char *name,
	int angled,
	size_t start,
	const struct zc_loc *loc)
{
	struct zc_buf contents;
	struct pp_source *child;
	struct pp_macro *macro;
	const char *interned;
	const char *const *guard;
	const char *data;
	char *path;
	unsigned depth;
	size_t found_at;
	int system;
	int standard;
	int error;
	int loaded;
	void *seen;

	/* Include nesting this deep means a file includes itself; the run stops. */
	depth = pp->source->depth + 1;
	if (depth > PP_INCLUDE_DEPTH_MAX) {
		zc_error(pp->diag, loc, "#include nested more than %u deep", (unsigned)PP_INCLUDE_DEPTH_MAX);
		pp->stopped = 1;
		return -1;
	}

	/* Finds the file along the search path. */
	system = 0;
	path = search_include(pp, name, angled, start, &system, &standard, &found_at);
	if (path == NULL) {
		if (angled == PP_SEARCH_FORCED && pp->opening_macro_include != 0)
			zc_error(pp->diag, loc, "-imacros: cannot find '%s'", name);
		else if (angled == PP_SEARCH_FORCED)
			zc_error(pp->diag, loc, "-include: cannot find '%s'", name);
		else if (angled != 0)
			zc_error(pp->diag, loc, "<%s>: no such file or directory", name);
		else
			zc_error(pp->diag, loc, "\"%s\": no such file or directory", name);
		return -1;
	}

	interned = pp_intern(pp, path, strlen(path));
	free(path);

	/* Lists the header for dependency output, whether or not it is read again. */
	record_dependency(pp, interned, system);

	/* A file with #pragma once is read once. */
	seen = zc_hash_get(&pp->once_paths, interned, strlen(interned));
	if (seen != NULL)
		return 0;

	/* A file guarded by a macro that is defined has nothing to give. */
	guard = zc_hash_get(&pp->guard_macros, interned, strlen(interned));
	if (guard != NULL) {
		macro = pp_macro_find(pp, *guard);
		if (macro != NULL)
			return 0;
	}

	/* Reads the file. */
	zc_buf_init(&contents);
	error = zc_file_read(interned, &contents);
	if (error != 0) {
		zc_error(pp->diag, loc, "%s: %s", interned, strerror(error));
		zc_buf_free(&contents);
		return -1;
	}

	/* An empty file has no bytes to point at. */
	data = (const char *)contents.data;
	if (data == NULL)
		data = "";

	/* Pushes it as the file being read. */
	loaded = pp_source_load(pp, interned, data, contents.length, depth, &child);
	zc_buf_free(&contents);
	if (loaded != 0)
		return -1;

	child->parent = pp->source;
	child->system = system;
	child->drop_text = pp->source->drop_text | pp->opening_macro_include;
	child->standard = standard;
	child->next_search = found_at;

	/* Reports a last line without its new-line, now that the file is known to be a system header or not. */
	report_missing_newline(pp, child);
	pp->source = child;
	if (pp->keep_file_changes != 0 && child->drop_text == 0) {
		struct pp_file_change *change;
		change = zc_vec_push(&pp->file_changes);
		change->file = child->presumed;
		change->line = 1;
		change->depth = depth;
		change->entered = 1;
		change->system = child->system;
		change->from_file = child->parent->presumed;
		change->from_line = 1;
		if (loc != NULL)
			change->from_line = loc->line;
	}

	/* Succeeded: the next token comes from the included file. */
	return 0;
}

/*
 * Reports a file that does not end in a new-line: a warning under -pedantic
 * or -Wnewline-eof, an error under -Werror=newline-eof.
 *
 * The standard asks for the new-line (C90 5.1.1.2) but for no diagnostic,
 * and the text is read as if it had one, so other compilers say nothing by
 * default; -pedantic-errors makes no error of it.  A system header is not
 * the user's to change.
 */
static void
report_missing_newline(
	struct pp_state *pp,
	const struct pp_source *source)
{
	struct zc_loc loc;

	/* Most files end in one. */
	if (source->lacks_newline == 0)
		return;

	/* Only the user's own files are asked about. */
	if (source->system != 0)
		return;

	/* -w hides it even where it would be an error, as in Clang: it is a warning that was made one. */
	if (pp->diag->warnings_suppressed != 0)
		return;

	/* -Wno-newline-eof takes the question back; when no option names it, it is a part of -pedantic. */
	if (pp->options->warn_newline_eof < 0)
		return;
	if (pp->options->warn_newline_eof == 0 && pp->options->pedantic == 0)
		return;

	/* The place is the end of the last line, where the new-line was added; only -Werror=newline-eof makes an error of it. */
	loc = pp_source_loc(source, source->length - 1);
	if (pp->options->warn_newline_eof == 2)
		zc_error(pp->diag, &loc, "no newline at end of file");
	else
		zc_warning(pp->diag, &loc, "no newline at end of file");
}

/*
 * Returns the malloc'd path of the file an include name stands for, or NULL when none is readable.
 *
 * An absolute name stands for itself.  A "..." name is looked for first in the
 * including file's directory, then in the -iquote directories, then, like a
 * <...> name, in the -I directories, the -isystem directories, the standard
 * directory and the -idirafter directories.  A -include name (angled is
 * PP_SEARCH_FORCED) is searched as a "..." name whose first directory is the
 * current one.  *system tells that the file came from the system directories
 * or from a system file's own directory.
 */
static char *
search_include(
	struct pp_state *pp,
	const char *name,
	int angled,
	size_t start,
	int *system,
	int *standard,
	size_t *found_at)
{
	const struct pp_options *options;
	const char *const *slot;
	char *directory;
	char *candidate;
	size_t index;
	size_t position;
	int readable;
	int searched;

	options = pp->options;
	*system = 0;
	*standard = 0;
	if (found_at != NULL)
		*found_at = 0;

	/* An absolute name is not searched for. */
	if (name[0] == '/') {
		candidate = zc_path_join("", name);
		readable = candidate_readable(candidate);
		if (readable != 0)
			return candidate;

		free(candidate);
		return NULL;
	}

	/* A "..." name is tried next to the file that includes it, unless the search goes on from a position; a -include name, in the current directory. */
	if (start != 0) {
		/* Neither directory is on the search path. */
	} else if (angled == 0) {
		directory = zc_path_dirname(pp->source->path);
		candidate = zc_path_join(directory, name);
		free(directory);
		readable = candidate_readable(candidate);
		if (readable != 0) {
			*system = pp->source->system;
			*standard = pp->source->standard;
			return candidate;
		}

		free(candidate);
	} else if (angled == PP_SEARCH_FORCED) {
		candidate = zc_path_join("", name);
		readable = candidate_readable(candidate);
		if (readable != 0)
			return candidate;

		free(candidate);
	}

	/*
	 * The directories of the search path have positions in the order they are
	 * searched: -iquote, -I, -isystem, the standard directory, -idirafter.
	 * Those before start are passed over.
	 */
	position = 0;

	/* A "..." name is tried in the -iquote directories in order, before the -I directories. */
	for (index = 0; index < options->quote_dirs.count; index++, position++) {
		if (position < start || (angled != 0 && angled != PP_SEARCH_FORCED))
			continue;
		slot = zc_vec_at(&options->quote_dirs, index);
		candidate = zc_path_join(*slot, name);
		readable = candidate_readable(candidate);
		if (readable != 0) {
			if (found_at != NULL)
				*found_at = position + 1;
			return candidate;
		}

		free(candidate);
	}

	/* Tries the -I directories in order. */
	for (index = 0; index < options->include_dirs.count; index++, position++) {
		if (position < start)
			continue;
		slot = zc_vec_at(&options->include_dirs, index);
		candidate = zc_path_join(*slot, name);
		readable = candidate_readable(candidate);
		if (readable != 0) {
			if (found_at != NULL)
				*found_at = position + 1;
			return candidate;
		}

		free(candidate);
	}

	/* Tries the -isystem directories in order. */
	for (index = 0; index < options->system_dirs.count; index++, position++) {
		if (position < start)
			continue;
		slot = zc_vec_at(&options->system_dirs, index);
		candidate = zc_path_join(*slot, name);
		readable = candidate_readable(candidate);
		if (readable != 0) {
			*system = 1;
			if (found_at != NULL)
				*found_at = position + 1;
			return candidate;
		}

		free(candidate);
	}

	/* Tries the standard directory last, unless -nostdinc; with -nostdlibinc only for a freestanding header or from a file found there. */
	searched = (options->no_standard_includes == 0 && options->standard_dir != NULL);
	if (searched != 0 && options->no_library_includes != 0)
		searched = (freestanding_header(name) != 0 || pp->source->standard != 0);
	if (searched != 0 && position >= start) {
		candidate = zc_path_join(options->standard_dir, name);
		readable = candidate_readable(candidate);
		if (readable != 0) {
			*system = 1;
			*standard = 1;
			if (found_at != NULL)
				*found_at = position + 1;
			return candidate;
		}

		free(candidate);
	}
	position++;

	/* Tries the -idirafter directories in order, after the standard directory. */
	for (index = 0; index < options->after_dirs.count; index++, position++) {
		if (position < start)
			continue;
		slot = zc_vec_at(&options->after_dirs, index);
		candidate = zc_path_join(*slot, name);
		readable = candidate_readable(candidate);
		if (readable != 0) {
			*system = 1;
			if (found_at != NULL)
				*found_at = position + 1;
			return candidate;
		}

		free(candidate);
	}

	/* None of the directories has the file. */
	return NULL;
}

/*
 * Tells whether name is one of the headers a freestanding implementation has: 1 or 0.
 *
 * Values referenced: [C23] 4 paragraph 7 (the headers of a conforming
 * freestanding implementation) and 7.17 (<stdatomic.h>).
 */
static int
freestanding_header(
	const char *name)
{
	static const char *const names[] = {
		"float.h", "iso646.h", "limits.h", "stdalign.h", "stdarg.h", "stdatomic.h",
		"stdbit.h", "stdbool.h", "stdckdint.h", "stddef.h", "stdint.h", "stdnoreturn.h"
	};
	size_t index;

	for (index = 0; index < ZC_COUNTOF(names); index++) {
		if (strcmp(name, names[index]) == 0)
			return 1;
	}
	return 0;
}

/*
 * Sets the __DATE__ and __TIME__ texts from SOURCE_DATE_EPOCH (the option) or the clock.
 *
 * __DATE__ is "Mmm dd yyyy" with a space in place of a leading zero of the
 * day, __TIME__ is "hh:mm:ss" (C90 6.8.8); both are string literals with
 * their quotes.  The texts of the epoch 0 are used when no time can be read
 * or the year does not fit four digits.
 */
static void
set_date_time(
	struct pp_state *pp)
{
	time_t seconds;
	const struct tm *broken;
	struct tm moment;
	char *date;
	char *clock_text;
	int year;

	/* Starts from the fixed texts that stand for a time that cannot be read. */
	strcpy(pp->date_text, "\"Jan  1 1970\"");
	strcpy(pp->time_text, "\"00:00:00\"");

	/* Takes the time from the option when it is given (UTC), else from the clock (local time). */
	broken = NULL;
	if (pp->options->has_source_epoch != 0) {
		seconds = (time_t)pp->options->source_epoch;
		broken = gmtime(&seconds);
	} else {
		seconds = time(NULL);
		if (seconds != (time_t)-1)
			broken = localtime(&seconds);
	}

	if (broken == NULL)
		return;

	/* Copies the time out of the library's static result. */
	moment = *broken;
	year = moment.tm_year + 1900;
	if (year < 1000 || year > 9999)
		return;
	if (moment.tm_mon < 0 || moment.tm_mon > 11)
		return;

	/* Writes "Mmm dd yyyy", the day space-padded. */
	date = pp->date_text;
	date[0] = '"';
	memcpy(date + 1, month_names[moment.tm_mon], 3);
	date[4] = ' ';
	put_digits(date + 5, moment.tm_mday, 2);
	if (date[5] == '0')
		date[5] = ' ';
	date[7] = ' ';
	put_digits(date + 8, year, 4);
	date[12] = '"';
	date[13] = '\0';

	/* Writes "hh:mm:ss". */
	clock_text = pp->time_text;
	clock_text[0] = '"';
	put_digits(clock_text + 1, moment.tm_hour, 2);
	clock_text[3] = ':';
	put_digits(clock_text + 4, moment.tm_min, 2);
	clock_text[6] = ':';
	put_digits(clock_text + 7, moment.tm_sec, 2);
	clock_text[9] = '"';
	clock_text[10] = '\0';
}

/*
 * Leaves the innermost included file at its end: its open groups are errors, a guard is remembered.
 */
static void
pop_source(
	struct pp_state *pp)
{
	struct pp_source *source;
	struct pp_file_change *change;
	const char *const *includer_slot;
	const char **slot;
	size_t marker_index;
	int dropped;

	source = pp->source;

	/* A group must be closed in the file that opened it (C90 6.8.1). */
	check_open_conditions(pp, source);

	/* A file that was one #ifndef group is skipped later while the macro is defined. */
	if (source->guard_state == GUARD_CLOSED && source->guard_name != NULL && source->path != NULL) {
		slot = zc_arena_alloc(&pp->arena, sizeof(*slot), 8);
		*slot = source->guard_name;
		zc_hash_put(&pp->guard_macros, source->path, strlen(source->path), slot);
	}

	/* Unwinds any unclosed flag-1 line markers opened inside this file before leaving it. */
	dropped = source->drop_text;
	if (pp->keep_file_changes != 0 && dropped == 0 && source->marker_includers.count > 0) {
		for (marker_index = source->marker_includers.count; marker_index > 0; marker_index--) {
			includer_slot = zc_vec_at(&source->marker_includers, marker_index - 1);
			change = zc_vec_push(&pp->file_changes);
			change->file = *includer_slot;
			change->line = 1;
			change->depth = source->depth;
			change->entered = 0;
			change->system = source->system;
		}
	}

	/* Returns to the file that included it, which ends the search for the '(' of a macro named in the file left; leaving a file whose text is dropped is no change of the output's file. */
	pp->source = source->parent;
	pp_source_free(source);
	pp->lookahead_breaks++;
	if (pp->keep_file_changes != 0 && pp->source != NULL && dropped == 0) {
		struct pp_file_change *change;
		struct zc_loc back;
		back = pp_source_loc(pp->source, pp->source->position);
		change = zc_vec_push(&pp->file_changes);
		change->file = pp->source->presumed;
		change->line = back.line;
		change->depth = pp->source->depth;
		change->entered = 0;
		change->system = pp->source->system;
	}
}

/*
 * Installs the macros that depend on the standard: __ZCC__ and its version for all, __STDC_HOSTED__ for C90, install_c99_predefines for the later ones.
 *
 * __STDC_HOSTED__ is a macro of C99 6.10.8, but C90 6.8.8 lets an
 * implementation predefine other names that begin with two underscores, so
 * it is defined in C90 too: the headers and the programs that test it would
 * otherwise take their freestanding way.
 *
 * With openmp the OpenMP macro _OPENMP is defined in every standard; it is
 * installed before the -D and -U options, so that -U_OPENMP removes it.
 *
 * Values referenced: [OMP52] 3.2 (the _OPENMP macro stands for the version
 * of the OpenMP API the compiler supports); the value 200505 is that of
 * [OMP25] 2.2 (conditional compilation), the version whose features are
 * supported.
 */
static void
install_standard_predefines(
	struct pp_state *pp)
{
	/* Every standard tells the headers that this compiler reads them, unless -undef asked for none of the compiler's macros. */
	if (pp->options->no_system_predefines == 0) {
		pp_define_option(pp, "__ZCC__", 0);
		pp_define_option(pp, "__ZCC_MAJOR__=" ZC_DIGITS(ZC_VERSION_MAJOR), 0);
		pp_define_option(pp, "__ZCC_MINOR__=" ZC_DIGITS(ZC_VERSION_MINOR), 0);

		/* The earlier name of __ZCC__. */
		pp_define_option(pp, "__ZEDBSD_CC__", 0);
	}

	/* With -fopenmp the program can test for OpenMP support. */
	if (pp->options->openmp != 0)
		pp_define_option(pp, "_OPENMP=200505", 0);

	/* C90 has no edition macro, but says whether it is hosted like the later standards. */
	if (pp->options->standard == PP_STD_C89) {
		install_hosted_predefine(pp);
		return;
	}

	/* The later standards add __STDC_VERSION__ and the others. */
	install_c99_predefines(pp);
}

/*
 * Installs __STDC_VERSION__, __STDC_HOSTED__ and, from C11 on, __STDC_UTF_16__ and __STDC_UTF_32__.
 *
 * C23 also gets the three values of __has_embed (__STDC_EMBED_NOT_FOUND__,
 * __STDC_EMBED_FOUND__ and __STDC_EMBED_EMPTY__) and __BITINT_MAXWIDTH__,
 * the widest _Bit-precise integer, which <limits.h> reads.
 *
 * The macros are defined like command-line ones.  __STDC_NO_COMPLEX__,
 * __STDC_NO_ATOMICS__, __STDC_NO_THREADS__, __STDC_NO_VLA__ and the Annex
 * macros are not defined: the compiler supports what they would deny, or
 * does not claim what they would state.
 *
 * Values referenced: [C23] Annex M.4 and [C17] Annex M.3 (__STDC_VERSION__
 * 199901L for C99, 201112L for C11, 201710L for C17 and 202311L for C23);
 * [C17] 6.10.8.2 and [C23] 6.10.10.2 (__STDC_UTF_16__, __STDC_UTF_32__,
 * __STDC_EMBED_NOT_FOUND__ 0, __STDC_EMBED_FOUND__ 1,
 * __STDC_EMBED_EMPTY__ 2); [C23] 5.2.5.3.2 (BITINT_MAXWIDTH, at least
 * ULLONG_WIDTH, which is 64 here).
 */
static void
install_c99_predefines(
	struct pp_state *pp)
{
	/* Names the language edition. */
	if (pp->options->standard >= PP_STD_C23)
		pp_define_option(pp, "__STDC_VERSION__=202311L", 0);
	else if (pp->options->standard >= PP_STD_C17)
		pp_define_option(pp, "__STDC_VERSION__=201710L", 0);
	else if (pp->options->standard >= PP_STD_C11)
		pp_define_option(pp, "__STDC_VERSION__=201112L", 0);
	else
		pp_define_option(pp, "__STDC_VERSION__=199901L", 0);

	/* A hosted implementation says so, a freestanding one (-ffreestanding) says it is not. */
	install_hosted_predefine(pp);

	/* C11 and later state that char16_t and char32_t literals are UTF-16 and UTF-32. */
	if (pp->options->standard >= PP_STD_C11) {
		pp_define_option(pp, "__STDC_UTF_16__=1", 0);
		pp_define_option(pp, "__STDC_UTF_32__=1", 0);
	}

	/* C23 names the three answers of __has_embed and the width of the widest bit-precise integer. */
	if (pp->options->standard >= PP_STD_C23) {
		pp_define_option(pp, "__STDC_EMBED_NOT_FOUND__=0", 0);
		pp_define_option(pp, "__STDC_EMBED_FOUND__=1", 0);
		pp_define_option(pp, "__STDC_EMBED_EMPTY__=2", 0);
		pp_define_option(pp, "__BITINT_MAXWIDTH__=64", 0);
	}
}

/*
 * Installs __STDC_HOSTED__: 1 for the hosted implementation, 0 when
 * -ffreestanding asked for a freestanding one.
 *
 * Values referenced: [C17] 4p6 and 6.10.8.1p1 (__STDC_HOSTED__ is 1 if the
 * implementation is a hosted implementation and 0 if it is not).
 */
static void
install_hosted_predefine(
	struct pp_state *pp)
{
	/* The freestanding program has only the freestanding headers and no library. */
	if (pp->options->freestanding != 0)
		pp_define_option(pp, "__STDC_HOSTED__=0", 0);
	else
		pp_define_option(pp, "__STDC_HOSTED__=1", 0);
}

/*
 * Carries out a _Pragma operator, within PP_PRAGMA_DEPTH_MAX operators open at
 * once (one in the operand of another): the operator past the limit is an
 * error that stops the run.  Returns 0, or -1 after a diagnostic.
 */
static int
apply_pragma_operator(
	struct pp_state *pp,
	const struct pp_token *name)
{
	int status;

	/* Operators nested without bound stop the run. */
	if (pp->pragma_depth >= PP_PRAGMA_DEPTH_MAX) {
		zc_error(pp->diag, &name->loc, "_Pragma nested more than %u deep", (unsigned)PP_PRAGMA_DEPTH_MAX);
		pp->stopped = 1;
		return -1;
	}

	pp->pragma_depth++;
	status = apply_pragma_operator_body(pp, name);
	pp->pragma_depth--;
	return status;
}

/*
 * Destringizes _Pragma ( string ) and handles it as a #pragma line.
 *
 * name is the _Pragma token.  The three tokens after it are read with pp_next,
 * so a macro that makes the string (the # operator) is expanded first.  Text
 * that is not ( string-literal ) is an error; the tokens read are dropped.
 * The string loses its encoding prefix (only L in C99, any in C17) and its
 * quotes, \" becomes " and \\ becomes \, and the rest is lexed and handled as
 * the line of a #pragma: once takes effect and is not written, an OpenMP directive, a loop or an
 * options pragma is pushed for the front end as PRAGMA_BEGIN, tokens and PRAGMA_END,
 * and when the run keeps pragma lines any other pragma is pushed back as one
 * token.  The operator inside a pragma line being passed on is an error.
 * Returns 0, or -1 after a diagnostic.
 *
 * Procedure referenced: C99 6.10.9 paragraph 1; C17 6.10.9 paragraph 1.
 */
static int
apply_pragma_operator_body(
	struct pp_state *pp,
	const struct pp_token *name)
{
	struct pp_token open_paren;
	struct pp_token literal;
	struct pp_token close_paren;
	struct pp_token pragma;
	struct pp_token *tokens;
	struct zc_buf destringized;
	struct zc_buf text;
	const char *spelling;
	size_t length;
	size_t index;
	unsigned count;
	int status;
	enum pragma_class class;
	int is_open;
	int is_close;
	int system;

	/* Reads the opening parenthesis. */
	status = read_operand(pp, &open_paren);
	is_open = 0;
	if (status > 0)
		is_open = is_single_punctuator(&open_paren, '(');
	if (is_open == 0) {
		zc_error(pp->diag, &name->loc, "_Pragma takes a parenthesized string literal");
		return -1;
	}

	/* Reads the string literal. */
	status = read_operand(pp, &literal);
	if (status <= 0 || literal.kind != PP_TOKEN_STRING_LITERAL) {
		/* A nesting that stopped the preprocessor was reported where it began. */
		if (pp->stopped)
			return -1;
		zc_error(pp->diag, &name->loc, "_Pragma takes a parenthesized string literal");
		return -1;
	}

	/* Reads the closing parenthesis. */
	status = read_operand(pp, &close_paren);
	is_close = 0;
	if (status > 0)
		is_close = is_single_punctuator(&close_paren, ')');
	if (is_close == 0) {
		if (pp->stopped)
			return -1;
		zc_error(pp->diag, &name->loc, "_Pragma takes a parenthesized string literal");
		return -1;
	}

	/* A pragma line being passed on cannot hold another: its end would cut the outer line short. */
	if (pp->in_pragma_line != 0) {
		zc_error(pp->diag, &name->loc, "'_Pragma' cannot appear in a pragma directive");
		return -1;
	}

	/* Skips the encoding prefix, which ends at the opening quote. */
	spelling = literal.spelling;
	length = literal.length;
	index = 0;
	while (index < length && spelling[index] != '"')
		index++;

	/* Takes the characters between the quotes, turning \" into " and \\ into \. */
	zc_buf_init(&destringized);
	index++;
	while (index + 1 < length) {
		/* A backslash before a quote or a backslash is the escape the string literal added. */
		if (spelling[index] == '\\' && index + 2 < length) {
			if (spelling[index + 1] == '"' || spelling[index + 1] == '\\')
				index++;
		}

		zc_buf_putc(&destringized, spelling[index]);
		index++;
	}

	/* Reads the text as the tokens of a #pragma line; a text that does not lex quietly keeps the tokens read before the fault. */
	tokens = zc_xmalloc((destringized.length + 1) * sizeof(*tokens));
	count = 0;
	pp_lex_spelling(pp, (const char *)destringized.data, destringized.length, 1, tokens, (unsigned)(destringized.length + 1), &count);

	/* Tells what the text is. */
	class = classify_pragma(pp, tokens, count);

	/* The operator is a system header's when its name was spelled there. */
	system = (name->flags & PP_TOKEN_SYSTEM_HEADER) != 0;

	/* #pragma once: the file this token was read from is not read again; a token after once is warned about at the operator and the once still holds. */
	if (class == PRAGMA_ONCE) {
		if (count > 1)
			report_extra_tokens(pp, &name->loc, system, "pragma once");
		if (pp->source != NULL && pp->source->path != NULL)
			zc_hash_put(&pp->once_paths, pp->source->path, strlen(pp->source->path), &pp_present_marker);
	}

	if (class == PRAGMA_ONCE) {
		/* The operator's once is carried out and not written; in the main file it has nothing to keep from being read again. */
		if (pp->source != NULL && pp->source->parent == NULL)
			zc_warning(pp->diag, &name->loc, "#pragma once in main file");
	} else if (class == PRAGMA_OMP) {
		/* An OpenMP directive goes to the front end with its macros expanded, whether or not -E writes the line. */
		push_pragma_tokens(pp, &tokens[0], &name->loc, name->depth, system, tokens + 1, count - 1, 0, 1);
	} else if ((class == PRAGMA_LOOP || class == PRAGMA_OPTIONS) && pp->keep_pragmas == 0) {
		/* A loop or an options pragma goes to the front end as written. */
		push_pragma_tokens(pp, &tokens[0], &name->loc, name->depth, system, tokens + 1, count - 1, 1, 1);
	} else if (pp->keep_pragmas != 0) {
		/* Keeps the pragma, as a line of text, for the reader that writes the preprocessed output. */
		zc_buf_init(&text);
		zc_buf_puts(&text, "#pragma");
		for (index = 0; index < count; index++) {
			zc_buf_putc(&text, ' ');
			zc_buf_append(&text, tokens[index].spelling, tokens[index].length);
		}

		memset(&pragma, 0, sizeof(pragma));
		pragma.kind = PP_TOKEN_OTHER;
		pragma.spelling = pp_intern(pp, (const char *)text.data, text.length);
		pragma.length = text.length;
		pragma.loc = name->loc;
		pragma.flags = PP_TOKEN_LINE_START | PP_TOKEN_PRAGMA;
		if (system != 0)
			pragma.flags |= PP_TOKEN_SYSTEM_HEADER;
		pragma.depth = name->depth;
		pp_unread(pp, &pragma, 1);
		zc_buf_free(&text);
	} else if (class == PRAGMA_PACK) {
		/* Drops the pragma, warning that the layout it asks for is not made. */
		warn_pack_pragma(pp, &name->loc);
		warn_unknown_pragma(pp, &name->loc, system);
	} else if (class == PRAGMA_OTHER) {
		/* Drops the pragma, saying so when asked to. */
		warn_unknown_pragma(pp, &name->loc, system);
	}

	/* Releases the scratch text and tokens. */
	free(tokens);
	zc_buf_free(&destringized);

	/* Succeeded: the operator is carried out. */
	return 0;
}

/*
 * Reads one token of a _Pragma operator with pp_next; 1, or 0 for the end or for a pragma line's edge.
 *
 * A PRAGMA_BEGIN or PRAGMA_END is not part of the operator: it is put back,
 * so that the edge is not lost.
 */
static int
read_operand(
	struct pp_state *pp,
	struct pp_token *token)
{
	int status;

	/* Reads the token. */
	status = pp_next(pp, token);
	if (status <= 0)
		return status;

	/* Gives a pragma line's edge back to the reader. */
	if (token->kind == PP_TOKEN_PRAGMA_BEGIN || token->kind == PP_TOKEN_PRAGMA_END) {
		pp_unread(pp, token, 1);
		return 0;
	}

	/* Succeeded: an ordinary token. */
	return 1;
}

/*
 * Installs the target's predefined macros, then the -D options, then the -U options.
 *
 * Every -U is applied after every -D, whatever their order on the command
 * line, so a name given to both ends up undefined.
 */
static void
install_predefines(
	struct pp_state *pp)
{
	const struct pp_define *define;
	const char *long_long;
	struct pp_macro *macro;
	size_t length;
	size_t index;

	/* Defines the target's macros; they belong to the compiler, so an extension that the text of one holds (long long, or a constant of that type) is not the program's.  The others are no different from the program's own text. */
	for (index = 0; index < pp->options->predefines.count; index++) {
		define = zc_vec_at(&pp->options->predefines, index);

		/* -undef keeps only __STDC__, which C90 6.8.8 requires; the target's macros are left out. */
		if (pp->options->no_system_predefines != 0 && strcmp(define->text, "__STDC__=1") != 0)
			continue;

		/* The traditional mode is not ISO C, so __STDC__ is left out. */
		if (pp->options->traditional != 0 && strcmp(define->text, "__STDC__=1") == 0)
			continue;
		pp_define_option(pp, define->text, define->undefine);
		if (define->undefine == 0) {
			length = strcspn(define->text, "=(");
			macro = zc_hash_get(&pp->macros, define->text, length);
			long_long = strstr(define->text, "long long");
			if (long_long == NULL)
				long_long = strstr(define->text, "LL");
			if (macro != NULL && macro != &pp_undefined_marker && long_long != NULL)
				macro->system = 1;
		}
	}

	/* Defines the macros that the language standard calls for. */
	install_standard_predefines(pp);

	/* An assembler source says so to the headers that tell assembly from C. */
	if (pp->options->assembler != 0)
		pp_define_option(pp, "__ASSEMBLER__", 0);

	/* Applies the command line's -D options in their order. */
	for (index = 0; index < pp->options->defines.count; index++) {
		define = zc_vec_at(&pp->options->defines, index);
		if (define->undefine == 0)
			pp_define_option(pp, define->text, 0);
	}

	/* Applies the command line's -U options after them. */
	for (index = 0; index < pp->options->defines.count; index++) {
		define = zc_vec_at(&pp->options->defines, index);
		if (define->undefine != 0)
			pp_define_option(pp, define->text, 1);
	}
}

/* Defines __FILE__, __LINE__, __DATE__ and __TIME__ as built-in macros. */
static void
install_builtins(
	struct pp_state *pp)
{
	static const char *const names[4] = {
		"__FILE__",
		"__LINE__",
		"__DATE__",
		"__TIME__"
	};
	struct pp_macro *macro;
	size_t index;

	/*
	 * Defines each as an object-like macro without a replacement list; the
	 * names are in the order of the PP_BUILTIN_* values, which start at 1.
	 */
	for (index = 0; index < 4; index++) {
		macro = zc_arena_alloc(&pp->arena, sizeof(*macro), 8);
		macro->name = pp_intern(pp, names[index], strlen(names[index]));
		macro->name_id = pp_name_id(pp, macro->name);
		macro->builtin = PP_BUILTIN_FILE + (int)index;
		zc_hash_put(&pp->macros, macro->name, strlen(macro->name), macro);
	}
}

/*
 * Tells whether a token is the '#' punctuator, or its digraph spelling %:.
 *
 * The digraph can only come from a lexer that reads digraphs, which the
 * later standards do (C99 6.4.6 paragraph 3); in C90 the two characters are
 * separate tokens, so a two-character token here is never mistaken.
 */
static int
is_hash(
	const struct pp_token *token)
{
	/* Only a punctuator token begins a directive. */
	if (token->kind != PP_TOKEN_PUNCTUATOR)
		return 0;

	/* The one-character punctuator '#'. */
	if (token->length == 1 && token->spelling[0] == '#')
		return 1;

	/* The digraph %:. */
	if (token->length == 2 &&
	    token->spelling[0] == '%' &&
	    token->spelling[1] == ':')
		return 1;

	/* Reports that the token is some other punctuator. */
	return 0;
}

/* Tells whether a token is the one-character punctuator character. */
static int
is_single_punctuator(
	const struct pp_token *token,
	int character)
{
	/* Only a punctuator token can be one. */
	if (token->kind != PP_TOKEN_PUNCTUATOR)
		return 0;

	/* Its spelling must be that one character. */
	if (token->length != 1)
		return 0;
	if (token->spelling[0] != character)
		return 0;

	/* Succeeded: the token is that punctuator. */
	return 1;
}

/* Tells whether a token's spelling is text. */
static int
is_spelling(
	const struct pp_token *token,
	const char *text)
{
	int different;

	/* Compares the spelling with the text. */
	different = strcmp(token->spelling, text);
	if (different != 0)
		return 0;

	/* Succeeded: they are the same. */
	return 1;
}

/* Returns the directive a name token stands for in a standard, or DIRECTIVE_UNKNOWN. */
static enum directive_kind
find_directive(
	const struct pp_token *name,
	enum pp_standard standard)
{
	size_t index;
	int same;

	/* Only an identifier can name a directive. */
	if (name->kind != PP_TOKEN_IDENTIFIER)
		return DIRECTIVE_UNKNOWN;

	/* Looks the spelling up in the table. */
	for (index = 0; directive_names[index].name != NULL; index++) {
		same = is_spelling(name, directive_names[index].name);
		if (same == 0)
			continue;

		/* A name of a later standard is no directive in an earlier one. */
		if (standard < directive_names[index].minimum)
			return DIRECTIVE_UNKNOWN;

		return directive_names[index].kind;
	}

	/* No directive has this name. */
	return DIRECTIVE_UNKNOWN;
}

/*
 * Reads one line of a group that is not taken.
 *
 * Only a line whose first token is '#' is lexed as text, since it may be a
 * directive that ends the group; every other line is skipped without
 * diagnostics for quotes, which are common in skipped prose.
 */
static void
skip_group_line(
	struct pp_state *pp,
	struct pp_source *source)
{
	struct pp_token hash;
	const char *text;
	size_t length;
	size_t position;
	int character;
	int found_hash;
	int status;

	text = source->text;
	length = source->length;
	position = source->position;
	found_hash = 0;

	/* The traditional mode knows a directive only by a '#' in the first column. */
	if (pp->options->traditional != 0 && pp->options->preprocessed == 0) {
		if (position < length && text[position] == '#')
			found_hash = 1;
		position = length;
	}

	/* Looks past white space and comments for the first character of the line. */
	while (position < length) {
		character = (unsigned char)text[position];
		if (character == ' ' || character == '\t' || character == '\v' || character == '\f') {
			position++;
			continue;
		}

		if (character == '/' && text[position + 1] == '*') {
			position += 2;
			while (position + 1 < length && (text[position] != '*' || text[position + 1] != '/'))
				position++;
			if (position + 1 >= length) {
				position = length;
				break;
			}

			position += 2;
			continue;
		}

		if (character == '#')
			found_hash = 1;

		/* In the later standards the digraph %: begins a directive as well. */
		if (character == '%' &&
		    text[position + 1] == ':' &&
		    pp->options->standard != PP_STD_C89)
			found_hash = 1;
		break;
	}

	/* Lexes a possible directive; skips any other line. */
	if (found_hash != 0) {
		status = pp_lex_token(pp, source, 0, &hash);
		if (status > 0)
			read_directive(pp, &hash);
		return;
	}

	pp_lex_skip_line(pp, source);
}

/*
 * Records what a directive means for the file's include-guard candidacy.
 *
 * A file can be a guarded file only if its first directive is an #ifndef
 * (which directive_if then examines) and nothing but that group follows.
 */
static void
note_directive(
	struct pp_source *source,
	enum directive_kind kind)
{
	/* The first directive must open the one group; anything after the group's end ruins it. */
	if (source->guard_state == GUARD_UNDECIDED) {
		if (kind != DIRECTIVE_IFNDEF)
			source->guard_state = GUARD_NONE;
	} else if (source->guard_state == GUARD_CLOSED) {
		source->guard_state = GUARD_NONE;
	}
}

/* Reports every group a file left open, innermost last, and forgets them. */
static void
check_open_conditions(
	struct pp_state *pp,
	struct pp_source *source)
{
	const struct pp_condition *condition;
	size_t index;

	/* Each open group is an error at the directive that opened it (C90 6.8.1). */
	for (index = 0; index < source->conditions.count; index++) {
		condition = zc_vec_at(&source->conditions, index);
		zc_error(pp->diag, &condition->loc, "unterminated conditional directive");
	}

	zc_vec_truncate(&source->conditions, 0);
}

/* Opens a group of the file with a state. */
static void
push_condition(
	struct pp_source *source,
	enum pp_cond_state state,
	const struct zc_loc *loc)
{
	struct pp_condition *condition;

	/* The new group is the innermost one, with no #else yet. */
	condition = zc_vec_push(&source->conditions);
	condition->state = state;
	condition->seen_else = 0;
	condition->loc = *loc;
}

/*
 * Reads the rest of a directive line and warns when it holds a token.
 *
 * Text after the directive's operands is a syntax error that a program can
 * live with; a warning (an error under -pedantic-errors) says so, outside a
 * system header, and the line is used up.
 */
static void
warn_extra_tokens(
	struct pp_state *pp,
	const char *directive)
{
	struct pp_token token;
	int status;

	/* Looks for a token before the end of the line. */
	status = pp_lex_token(pp, pp->source, 0, &token);
	if (status <= 0)
		return;

	report_extra_tokens(pp, &token.loc, pp->source->system, directive);
	pp_lex_skip_line(pp, pp->source);
}

/*
 * Reports text after the operands of a directive, at loc.
 *
 * directive is what follows the '#' of the directive ("endif", "pragma
 * once"), or NULL for a line marker.  A system header is not the program's
 * to mend, so nothing is said when system tells that the line is in one.
 * The syntax of a directive (C90 6.8) ends with its operands, so the text is
 * an error under -pedantic-errors and a warning otherwise.
 */
static void
report_extra_tokens(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int system,
	const char *directive)
{
	/* Leaves the text of a system header alone. */
	if (system != 0)
		return;

	/* A line marker has no name to give. */
	if (directive == NULL) {
		if (pp->options->pedantic_errors != 0)
			zc_error(pp->diag, loc, "extra tokens at end of line marker");
		else
			zc_warning(pp->diag, loc, "extra tokens at end of line marker");
		return;
	}

	/* Names the directive. */
	if (pp->options->pedantic_errors != 0)
		zc_error(pp->diag, loc, "extra tokens at end of #%s directive", directive);
	else
		zc_warning(pp->diag, loc, "extra tokens at end of #%s directive", directive);
}

/* Appends tokens to text, each after one space where it had white space before it (the first token too). */
static void
append_tokens(
	struct zc_buf *text,
	const struct pp_token *tokens,
	size_t count)
{
	size_t index;

	/* Joins the spellings, keeping a space where the source had one. */
	for (index = 0; index < count; index++) {
		if ((tokens[index].flags & PP_TOKEN_LEADING_SPACE) != 0)
			zc_buf_putc(text, ' ');
		zc_buf_append(text, tokens[index].spelling, tokens[index].length);
	}
}

/*
 * Turns the expanded tokens of a #include line into the file name and the search kind.
 *
 * The line is a string literal, or "<" followed by tokens and ">".  Returns
 * 0 with the malloc'd name, or -1 after a diagnostic.
 */
static int
include_name_from_tokens(
	struct pp_state *pp,
	const struct zc_vec *tokens,
	const struct zc_loc *loc,
	char **name,
	int *angled)
{
	const struct pp_token *items;
	struct zc_buf text;
	size_t index;
	size_t close;
	size_t extra;
	int is_open;
	int is_close;

	items = tokens->items;
	*name = NULL;
	*angled = 0;

	/* An empty line names nothing. */
	if (tokens->count == 0) {
		zc_error(pp->diag, loc, "#include expects \"FILENAME\" or <FILENAME>");
		return -1;
	}

	/* A string literal without a prefix is a "..." name; its text is not unescaped. */
	if (items[0].kind == PP_TOKEN_STRING_LITERAL && items[0].spelling[0] == '"') {
		*name = zc_xstrndup(items[0].spelling + 1, items[0].length - 2);
		extra = 1;
	} else {
		is_open = 0;
		if (items[0].kind == PP_TOKEN_PUNCTUATOR)
			is_open = is_spelling(&items[0], "<");
		if (is_open == 0) {
			zc_error(pp->diag, loc, "#include expects \"FILENAME\" or <FILENAME>");
			return -1;
		}

		/* A <...> name is the spellings up to the next ">", with a space where the source had one. */
		close = 0;
		for (index = 1; index < tokens->count && close == 0; index++) {
			is_close = 0;
			if (items[index].kind == PP_TOKEN_PUNCTUATOR)
				is_close = is_spelling(&items[index], ">");
			if (is_close != 0)
				close = index;
		}

		if (close == 0) {
			zc_error(pp->diag, loc, "missing terminating > character in #include");
			return -1;
		}

		zc_buf_init(&text);
		for (index = 1; index < close; index++) {
			if (index > 1 && (items[index].flags & PP_TOKEN_LEADING_SPACE) != 0)
				zc_buf_putc(&text, ' ');
			zc_buf_append(&text, items[index].spelling, items[index].length);
		}

		*name = zc_xstrndup((const char *)text.data, text.length);
		zc_buf_free(&text);
		*angled = 1;
		extra = close + 1;
	}

	/* An empty name cannot be a file. */
	if ((*name)[0] == '\0') {
		zc_error(pp->diag, loc, "empty file name in #include");
		free(*name);
		*name = NULL;
		return -1;
	}

	/* Warns about text after the name. */
	if (extra < tokens->count)
		report_extra_tokens(pp, &items[extra].loc, pp->source->system, "include");

	/* Succeeded: the name and the kind of search are known. */
	return 0;
}

/* Writes the lines of one kind of directory: the entries of those that exist (exist 1), or the messages of those that do not (exist 0). */
static void
write_directories(
	const struct zc_vec *directories,
	int exist,
	FILE *stream)
{
	const char *const *slot;
	size_t index;

	/* Takes the directories in the order of the command line. */
	for (index = 0; index < directories->count; index++) {
		slot = zc_vec_at(directories, index);
		write_directory(*slot, exist, stream);
	}
}

/* Writes the line of one directory: its entry when it exists and exist is 1, its message when it does not and exist is 0, and nothing otherwise. */
static void
write_directory(
	const char *path,
	int exist,
	FILE *stream)
{
	struct stat information;
	int found;
	int status;

	/* A file of another kind has no headers in it, as a missing one. */
	found = 0;
	status = stat(path, &information);
	if (status == 0 && S_ISDIR(information.st_mode))
		found = 1;

	/* The entry is after one space, by which the tools that read the list know it. */
	if (found != 0 && exist != 0)
		fprintf(stream, " %s\n", path);
	if (found == 0 && exist == 0)
		fprintf(stream, "ignoring nonexistent directory \"%s\"\n", path);
}

/* Tells whether the file at path can be read as a file (a directory cannot). */
static int
candidate_readable(
	const char *path)
{
	struct zc_buf contents;
	int error;

	/* Reading the file shows what opening it would. */
	zc_buf_init(&contents);
	error = zc_file_read(path, &contents);
	zc_buf_free(&contents);
	if (error != 0)
		return 0;

	/* Succeeded: the file can be read. */
	return 1;
}

/* Lists a header once, in the order it was first opened. */
static void
record_dependency(
	struct pp_state *pp,
	const char *path,
	int system)
{
	struct pp_dependency *dependency;
	void *seen;

	/* A header already listed is not listed again. */
	seen = zc_hash_get(&pp->dependency_paths, path, strlen(path));
	if (seen != NULL)
		return;

	/* Remembers the path (an interned string) and what kind of directory had it. */
	zc_hash_put(&pp->dependency_paths, path, strlen(path), &pp_present_marker);
	dependency = zc_vec_push(&pp->dependencies);
	dependency->path = path;
	dependency->system = system;
}

/* Writes value as width decimal digits, with leading zeros, at out (no terminator). */
static void
put_digits(
	char *out,
	long value,
	int width)
{
	int index;

	/* Writes the least significant digit last. */
	for (index = width - 1; index >= 0; index--) {
		out[index] = (char)('0' + (int)(value % 10));
		value /= 10;
	}
}

/* Carries out #elifdef, or #elifndef when negate is 1 (C23 only). */
static void
directive_elifdef(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int negate)
{
	struct pp_source *source;
	struct pp_condition *condition;
	struct pp_token name;
	struct pp_macro *macro;
	const char *directive;
	size_t depth;
	int value;
	int status;

	source = pp->source;
	depth = source->conditions.count;
	directive = "elifdef";
	if (negate != 0)
		directive = "elifndef";

	/* An #elifdef needs an open #if of the same file (C23 6.10.2). */
	if (depth == 0) {
		zc_error(pp->diag, loc, "#%s without #if", directive);
		pp_lex_skip_line(pp, source);
		return;
	}

	condition = zc_vec_at(&source->conditions, depth - 1);
	if (condition->seen_else != 0) {
		zc_error(pp->diag, loc, "#%s after #else", directive);
		pp_lex_skip_line(pp, source);
		return;
	}

	/* A guarded file has no alternative groups. */
	if (depth == 1 && source->guard_state == GUARD_OPEN)
		source->guard_state = GUARD_NONE;

	/* A group already taken ends the choice; one that is looking tests its name; the rest stay skipped. */
	if (condition->state == PP_COND_TAKING) {
		condition->state = PP_COND_DONE;
		pp_lex_skip_line(pp, source);
		return;
	}

	if (condition->state != PP_COND_LOOKING) {
		pp_lex_skip_line(pp, source);
		return;
	}

	/* Reads the macro name, which the group's test is about, as #ifdef reads it. */
	status = pp_lex_token(pp, source, 0, &name);
	if (status <= 0) {
		zc_error(pp->diag, loc, "no macro name given in #%s", directive);
		return;
	}

	if (name.kind != PP_TOKEN_IDENTIFIER) {
		zc_error(pp->diag, loc, "macro names must be identifiers");
		pp_lex_skip_line(pp, source);
		return;
	}

	/* The test is "defined name", or its opposite for #elifndef (C23 6.10.2 paragraph 16). */
	value = 0;
	macro = pp_macro_find(pp, name.spelling);
	if (macro != NULL)
		value = 1;
	else if (is_has_operator_name(pp, name.spelling))
		value = 1;
	if (macro != NULL || value == 0)
		pp_echo_use(pp, loc, name.spelling, macro);
	if (negate != 0)
		value = !value;
	warn_extra_tokens(pp, directive);

	/* A true test takes the group. */
	if (value != 0)
		condition->state = PP_COND_TAKING;
}

/*
 * Carries out #warning: a warning with the line's text, and reading goes on.
 *
 * Before C23 the directive is an extension, which -pedantic warns about
 * (an error with -pedantic-errors).
 *
 * Values referenced: [C23] 6.10.7 paragraph 2 (#warning).
 */
static void
directive_warning(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct zc_vec line;
	struct zc_buf text;
	const char *message;

	/* Before C23 the directive is an extension of the language. */
	if (pp->options->standard < PP_STD_C23 && pp->options->pedantic != 0) {
		if (pp->options->pedantic_errors != 0)
			zc_error(pp->diag, loc, "#warning is a C23 feature");
		else
			zc_warning(pp->diag, loc, "#warning is a C23 feature");
	}

	/* Collects the rest of the line and joins its tokens as the message. */
	zc_vec_init(&line, sizeof(struct pp_token));
	collect_line(pp, &line);
	zc_buf_init(&text);
	append_tokens(&text, line.items, line.count);
	zc_buf_putc(&text, '\0');

	/* The first token's leading space only separates it from the directive's name. */
	message = (const char *)text.data;
	if (message[0] == ' ')
		message++;

	/* Reports the message and goes on: a warning does not stop the translation. */
	zc_warning(pp->diag, loc, "#warning: %s", message);

	zc_buf_free(&text);
	zc_vec_free(&line);
}

/* Tells whether a name is one of the operators of #if that count as defined macros (C23 6.10.2 paragraph 11). */
static int
is_has_operator_name(
	const struct pp_state *pp,
	const char *name)
{
	/* The names are interned, so equal names are the same pointer. */
	if (name == pp->name_has_include)
		return 1;
	if (name == pp->name_has_embed)
		return 1;
	if (name == pp->name_has_include_next)
		return 1;
	if (name == pp->name_has_c_attribute)
		return 1;
	if (name == pp->name_has_builtin)
		return 1;
	if (name == pp->name_has_attribute)
		return 1;
	if (name == pp->name_has_feature)
		return 1;
	if (name == pp->name_has_extension)
		return 1;

	/* No other name is. */
	return 0;
}

/*
 * Reads a header name from the tokens of a __has_include operand.
 *
 * The tokens are one header-name or string literal, or "<" ... ">" with
 * nothing after the ">" (the forms of #include, C23 6.10.2 paragraph 6).
 * Returns 0 with the malloc'd name and the kind of search (1 for <...>), or
 * -1 for tokens of no such form, without a diagnostic.
 */
static int
header_name_from_tokens(
	const struct pp_token *items,
	size_t count,
	char **name,
	int *angled)
{
	struct zc_buf text;
	size_t index;
	size_t close;
	int is_open;
	int is_close;

	*name = NULL;
	*angled = 0;

	/* An empty list names nothing. */
	if (count == 0)
		return -1;

	/* A header-name or a string literal without a prefix is the whole operand. */
	if (items[0].kind == PP_TOKEN_HEADER_NAME || (items[0].kind == PP_TOKEN_STRING_LITERAL && items[0].spelling[0] == '"')) {
		if (count != 1)
			return -1;

		if (items[0].spelling[0] == '<')
			*angled = 1;
		*name = zc_xstrndup(items[0].spelling + 1, items[0].length - 2);
	} else {
		/* Otherwise the operand is "<", the spellings of the tokens up to a ">", and nothing more. */
		is_open = 0;
		if (items[0].kind == PP_TOKEN_PUNCTUATOR)
			is_open = is_spelling(&items[0], "<");
		if (is_open == 0)
			return -1;

		close = 0;
		for (index = 1; index < count && close == 0; index++) {
			is_close = 0;
			if (items[index].kind == PP_TOKEN_PUNCTUATOR)
				is_close = is_spelling(&items[index], ">");
			if (is_close != 0)
				close = index;
		}

		if (close == 0 || close + 1 != count)
			return -1;

		zc_buf_init(&text);
		for (index = 1; index < close; index++) {
			if (index > 1 && (items[index].flags & PP_TOKEN_LEADING_SPACE) != 0)
				zc_buf_putc(&text, ' ');
			zc_buf_append(&text, items[index].spelling, items[index].length);
		}

		*name = zc_xstrndup((const char *)text.data, text.length);
		zc_buf_free(&text);
		*angled = 1;
	}

	/* An empty name cannot be a file. */
	if ((*name)[0] == '\0') {
		free(*name);
		*name = NULL;
		return -1;
	}

	/* Succeeded: the name and the kind of search are known. */
	return 0;
}

/*
 * Reads the resource name at the start of the tokens of an #embed or __has_embed operand.
 *
 * The name is one header-name token or string literal without a prefix, or
 * "<" ... ">" (the forms of #include, C23 6.10.4.1 paragraphs 8, 9 and 11).
 * Returns 0 with the malloc'd name, the kind of search (1 for <...>) and in
 * *used how many tokens the name took; the tokens after them are the embed
 * parameters.  Returns -1 for tokens of no such form, without a diagnostic.
 *
 * Procedure referenced: [C23] 6.10.4.1 paragraphs 8 to 11.
 */
static int
embed_name_from_tokens(
	const struct pp_token *items,
	size_t count,
	char **name,
	int *angled,
	size_t *used)
{
	struct zc_buf text;
	size_t index;
	size_t close;
	int is_open;
	int is_close;
	int is_name;

	*name = NULL;
	*angled = 0;
	*used = 0;

	/* An empty list names nothing. */
	if (count == 0)
		return -1;

	/* A header-name or a string literal without a prefix is the whole name. */
	is_name = 0;
	if (items[0].kind == PP_TOKEN_HEADER_NAME)
		is_name = 1;
	else if (items[0].kind == PP_TOKEN_STRING_LITERAL && items[0].spelling[0] == '"')
		is_name = 1;

	if (is_name != 0) {
		if (items[0].spelling[0] == '<')
			*angled = 1;
		*name = zc_xstrndup(items[0].spelling + 1, items[0].length - 2);
		*used = 1;
	} else {
		/* Otherwise the name is "<", the spellings of the tokens up to the first ">". */
		is_open = 0;
		if (items[0].kind == PP_TOKEN_PUNCTUATOR)
			is_open = is_spelling(&items[0], "<");
		if (is_open == 0)
			return -1;

		close = 0;
		for (index = 1; index < count && close == 0; index++) {
			is_close = 0;
			if (items[index].kind == PP_TOKEN_PUNCTUATOR)
				is_close = is_spelling(&items[index], ">");
			if (is_close != 0)
				close = index;
		}

		if (close == 0)
			return -1;

		zc_buf_init(&text);
		for (index = 1; index < close; index++) {
			if (index > 1 && (items[index].flags & PP_TOKEN_LEADING_SPACE) != 0)
				zc_buf_putc(&text, ' ');
			zc_buf_append(&text, items[index].spelling, items[index].length);
		}

		*name = zc_xstrndup((const char *)text.data, text.length);
		zc_buf_free(&text);
		*angled = 1;
		*used = close + 1;
	}

	/* An empty name cannot be a file. */
	if ((*name)[0] == '\0') {
		free(*name);
		*name = NULL;
		*used = 0;
		return -1;
	}

	/* Succeeded: the name and the kind of search are known. */
	return 0;
}

/*
 * Finds the bracket that closes the parenthesis at open, skipping the pairs between them.
 *
 * Returns 0 with its index in *close, or -1 when the brackets do not
 * balance: a closing bracket of the wrong kind, none at all, or a nest
 * deeper than the limit.  The three pairs ( ), [ ] and { } count, in their
 * digraph spellings too.
 *
 * Procedure referenced: [C23] 6.10.4.3 paragraph 1 (pp-balanced-token-sequence).
 */
static int
find_embed_close(
	const struct pp_token *tokens,
	size_t count,
	size_t open,
	size_t *close)
{
	char closers[EMBED_NEST_MAX];
	const struct pp_token *token;
	size_t index;
	unsigned depth;
	int is_paren;
	int is_square;
	int is_brace;

	/* Walks the tokens, remembering which bracket must close each one that is open. */
	depth = 0;
	for (index = open; index < count; index++) {
		token = &tokens[index];
		if (token->kind != PP_TOKEN_PUNCTUATOR)
			continue;

		is_paren = is_spelling(token, "(");
		is_square = is_spelling(token, "[");
		if (is_square == 0)
			is_square = is_spelling(token, "<:");
		is_brace = is_spelling(token, "{");
		if (is_brace == 0)
			is_brace = is_spelling(token, "<%");

		/* An opening bracket is pushed, unless the nest is too deep. */
		if (is_paren != 0 || is_square != 0 || is_brace != 0) {
			if (depth >= EMBED_NEST_MAX)
				return -1;

			if (is_paren != 0)
				closers[depth] = ')';
			else if (is_square != 0)
				closers[depth] = ']';
			else
				closers[depth] = '}';
			depth++;
			continue;
		}

		/* A closing bracket must be the one the innermost open bracket asks for. */
		is_paren = is_spelling(token, ")");
		is_square = is_spelling(token, "]");
		if (is_square == 0)
			is_square = is_spelling(token, ":>");
		is_brace = is_spelling(token, "}");
		if (is_brace == 0)
			is_brace = is_spelling(token, "%>");
		if (is_paren == 0 && is_square == 0 && is_brace == 0)
			continue;

		if (depth == 0)
			return -1;

		depth--;
		if (is_paren != 0 && closers[depth] != ')')
			return -1;
		if (is_square != 0 && closers[depth] != ']')
			return -1;
		if (is_brace != 0 && closers[depth] != '}')
			return -1;

		/* The bracket that closes the first one ends the sequence. */
		if (depth == 0) {
			*close = index;
			return 0;
		}
	}

	/* The brackets are not balanced. */
	return -1;
}

/*
 * Tells how many tokens the scope punctuator :: takes at index: 1 for the token ::, 2 for two colons next to each other, 0 for neither.
 *
 * Before C23 two colons are two tokens, and an embed parameter may still be
 * written with a prefix.
 */
static int
embed_scope_length(
	const struct pp_token *tokens,
	size_t count,
	size_t index)
{
	int is_scope;
	int is_first;
	int is_second;

	/* Nothing is left to read. */
	if (index >= count)
		return 0;

	/* The one token. */
	is_scope = 0;
	if (tokens[index].kind == PP_TOKEN_PUNCTUATOR)
		is_scope = is_spelling(&tokens[index], "::");
	if (is_scope != 0)
		return 1;

	/* Two colons with nothing between them. */
	if (index + 1 >= count)
		return 0;
	is_first = 0;
	is_second = 0;
	if (tokens[index].kind == PP_TOKEN_PUNCTUATOR)
		is_first = is_spelling(&tokens[index], ":");
	if (tokens[index + 1].kind == PP_TOKEN_PUNCTUATOR)
		is_second = is_spelling(&tokens[index + 1], ":");
	if (is_first != 0 && is_second != 0 && (tokens[index + 1].flags & PP_TOKEN_LEADING_SPACE) == 0)
		return 2;

	/* No scope punctuator here. */
	return 0;
}

/*
 * Tells whether an identifier is a standard embed parameter's name: the name itself or the name with two underscores before and after it.
 *
 * Values referenced: [C23] 6.10.4.1 paragraph 12 (limit, prefix, suffix and
 * if_empty), 6.10.4.1 paragraph 12 and 6.4.1 (the __name__ spelling of a
 * standard parameter, as 6.7.13.1 paragraph 4 spells the attributes).
 */
static int
embed_standard_name(
	const struct pp_token *token,
	const char *standard)
{
	size_t length;
	int different;

	/* The name as the standard spells it. */
	different = strcmp(token->spelling, standard);
	if (different == 0)
		return 1;

	/* The name between two pairs of underscores. */
	length = strlen(standard);
	if (token->length != length + 4)
		return 0;
	if (token->spelling[0] != '_' || token->spelling[1] != '_')
		return 0;
	if (token->spelling[length + 2] != '_' || token->spelling[length + 3] != '_')
		return 0;
	different = strncmp(token->spelling + 2, standard, length);
	if (different != 0)
		return 0;

	/* Succeeded: the underscored spelling. */
	return 1;
}

/* Carries out #embed: reads the resource and pushes its expansion; 0, or -1 after a diagnostic. */
static int
directive_embed(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct pp_token first;
	struct pp_token *slot;
	struct embed_params params;
	struct zc_vec line;
	struct zc_vec expanded;
	const struct pp_token *items;
	size_t item_count;
	size_t used;
	size_t size;
	unsigned char *bytes;
	char *name;
	int angled;
	int status;
	int named;
	int found;

	name = NULL;
	angled = 0;
	bytes = NULL;
	size = 0;

	/* Reads the first token, where a header name is allowed. */
	status = pp_lex_token(pp, pp->source, 1, &first);
	if (status <= 0) {
		zc_error(pp->diag, loc, "#embed expects \"FILENAME\" or <FILENAME>");
		return -1;
	}

	/* Collects the whole line, the first token included. */
	zc_vec_init(&line, sizeof(struct pp_token));
	slot = zc_vec_push(&line);
	*slot = first;
	collect_line(pp, &line);

	/* A header name stands for itself; any other line is macro-expanded first (C23 6.10.4.1 paragraph 11). */
	zc_vec_init(&expanded, sizeof(struct pp_token));
	items = line.items;
	item_count = line.count;
	if (first.kind != PP_TOKEN_HEADER_NAME) {
		status = pp_expand_line(pp, line.items, line.count, &expanded);
		if (status < 0) {
			zc_vec_free(&expanded);
			zc_vec_free(&line);
			return -1;
		}

		items = expanded.items;
		item_count = expanded.count;
	}

	/* Splits the line into the resource name and the embed parameters. */
	named = embed_name_from_tokens(items, item_count, &name, &angled, &used);
	if (named != 0) {
		zc_error(pp->diag, loc, "#embed expects \"FILENAME\" or <FILENAME>");
		zc_vec_free(&expanded);
		zc_vec_free(&line);
		return -1;
	}

	/* Reads the parameters, which must all be known ones. */
	status = parse_embed_parameters(pp, items + used, item_count - used, &params);
	if (status == 0 && params.unsupported != NULL) {
		if (params.unsupported_prefix != NULL)
			zc_error(pp->diag, &params.unsupported->loc, "unsupported #embed parameter '%s::%s'", params.unsupported_prefix->spelling, params.unsupported->spelling);
		else
			zc_error(pp->diag, &params.unsupported->loc, "unsupported #embed parameter '%s'", params.unsupported->spelling);
		status = -1;
	}

	if (status != 0) {
		free(name);
		zc_vec_free(&expanded);
		zc_vec_free(&line);
		return -1;
	}

	/* Reads the resource, up to the limit. */
	found = read_embed_resource(pp, name, angled, &params, loc, &bytes, &size);
	if (found == 0)
		zc_error(pp->diag, loc, "#embed resource not found: %s", name);
	if (found <= 0) {
		free(name);
		zc_vec_free(&expanded);
		zc_vec_free(&line);
		return -1;
	}

	/* Pushes the expansion; the tokens of the parameters are copied there. */
	push_embed_tokens(pp, bytes, size, &params, loc);
	free(name);
	zc_vec_free(&expanded);
	zc_vec_free(&line);

	/* Succeeded: the resource's tokens are read next. */
	return 0;
}

/*
 * Reads an embed parameter sequence into params; 0, or -1 after a diagnostic.
 *
 * The standard parameters are limit, prefix, suffix and if_empty, each at
 * most once, each with a parenthesized argument.  A parameter with a vendor
 * prefix or an unknown name is not an error here: the first one is noted in
 * params->unsupported, for the caller to refuse or to answer 0 for.  The
 * tokens of an argument stay in the array this reads.
 *
 * Procedure referenced: [C23] 6.10.4.1 paragraphs 2, 4 and 12 (the parameter
 * sequence, the standard parameters), 6.10.4.2 paragraphs 1 to 3 (limit),
 * 6.10.4.3 paragraph 1, 6.10.4.4 paragraph 1 and 6.10.4.5 paragraph 1 (the
 * other three), 6.10.2 paragraph 8 (an unknown parameter in __has_embed).
 */
static int
parse_embed_parameters(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	struct embed_params *params)
{
	const struct pp_token *name;
	const struct pp_token *prefix;
	const struct pp_token *clause;
	size_t index;
	size_t close;
	size_t clause_count;
	uint64_t limit;
	int scope;
	int status;
	int is_open;
	int has_clause;
	int is_limit;
	int is_prefix;
	int is_suffix;
	int is_if_empty;

	memset(params, 0, sizeof(*params));

	/* Reads the parameters one after the other. */
	index = 0;
	while (index < count) {
		name = &tokens[index];
		prefix = NULL;
		if (name->kind != PP_TOKEN_IDENTIFIER) {
			zc_error(pp->diag, &name->loc, "malformed #embed parameter '%s'", name->spelling);
			return -1;
		}

		index++;

		/* An optional vendor prefix, then :: and the name proper. */
		scope = embed_scope_length(tokens, count, index);
		if (scope > 0) {
			prefix = name;
			index += (size_t)scope;
			if (index >= count || tokens[index].kind != PP_TOKEN_IDENTIFIER) {
				zc_error(pp->diag, &prefix->loc, "malformed #embed parameter '%s::'", prefix->spelling);
				return -1;
			}

			name = &tokens[index];
			index++;
		}

		/* The parenthesized argument, if there is one: its tokens up to the matching bracket. */
		has_clause = 0;
		clause = NULL;
		clause_count = 0;
		is_open = 0;
		if (index < count && tokens[index].kind == PP_TOKEN_PUNCTUATOR)
			is_open = is_spelling(&tokens[index], "(");
		if (is_open != 0) {
			status = find_embed_close(tokens, count, index, &close);
			if (status < 0) {
				zc_error(pp->diag, &tokens[index].loc, "unbalanced brackets in the argument of the #embed parameter '%s'", name->spelling);
				return -1;
			}

			has_clause = 1;
			clause = &tokens[index + 1];
			clause_count = close - index - 1;
			index = close + 1;
		}

		/* Tells which standard parameter this is: none, when it has a prefix. */
		is_limit = 0;
		is_prefix = 0;
		is_suffix = 0;
		is_if_empty = 0;
		if (prefix == NULL) {
			is_limit = embed_standard_name(name, "limit");
			is_prefix = embed_standard_name(name, "prefix");
			is_suffix = embed_standard_name(name, "suffix");
			is_if_empty = embed_standard_name(name, "if_empty");
		}

		/* A parameter this implementation does not support is noted once, and its argument is not read. */
		if (is_limit == 0 && is_prefix == 0 && is_suffix == 0 && is_if_empty == 0) {
			if (params->unsupported == NULL) {
				params->unsupported = name;
				params->unsupported_prefix = prefix;
			}

			continue;
		}

		/* The four standard parameters need an argument and may be given once. */
		if (has_clause == 0) {
			zc_error(pp->diag, &name->loc, "the #embed parameter '%s' needs an argument in parentheses", name->spelling);
			return -1;
		}

		if ((is_limit != 0 && params->has_limit != 0) ||
		    (is_prefix != 0 && params->has_prefix != 0) ||
		    (is_suffix != 0 && params->has_suffix != 0) ||
		    (is_if_empty != 0 && params->has_if_empty != 0)) {
			zc_error(pp->diag, &name->loc, "the #embed parameter '%s' is given twice", name->spelling);
			return -1;
		}

		/* The limit is a constant expression; the others keep their tokens. */
		if (is_limit != 0) {
			status = pp_eval_limit(pp, clause, clause_count, &name->loc, &limit);
			if (status < 0)
				return -1;

			params->has_limit = 1;
			params->limit = limit;
		} else if (is_prefix != 0) {
			params->has_prefix = 1;
			params->prefix = clause;
			params->prefix_count = clause_count;
		} else if (is_suffix != 0) {
			params->has_suffix = 1;
			params->suffix = clause;
			params->suffix_count = clause_count;
		} else {
			params->has_if_empty = 1;
			params->if_empty = clause;
			params->if_empty_count = clause_count;
		}
	}

	/* Succeeded: the parameters are read. */
	return 0;
}

/*
 * Finds and reads an #embed resource up to its limit: 1 found, 0 not found, -1 after a diagnostic.
 *
 * The search is the one of #include.  With bytes set, the resource's first
 * size bytes (the smaller of its length and the limit, at most
 * PP_EMBED_MAX_BYTES) are copied into *bytes, malloc'd, or NULL when size
 * is 0, and the resource is listed as a dependency.  With bytes NULL only
 * *size is made, with no upper limit, for __has_embed.
 *
 * Procedure referenced: [C23] 6.10.4.1 paragraphs 3, 8 and 9 (the search, a
 * "..." name searched again as <...>), 6.10.4.2 paragraph 4 (the resource
 * width under limit).
 */
static int
read_embed_resource(
	struct pp_state *pp,
	const char *name,
	int angled,
	const struct embed_params *params,
	const struct zc_loc *loc,
	unsigned char **bytes,
	size_t *size)
{
	struct zc_buf contents;
	const char *interned;
	char *path;
	size_t length;
	int system;
	int standard;
	int error;
	int different;

	*size = 0;
	if (bytes != NULL)
		*bytes = NULL;

	/* The name "-" would read the standard input; a resource has no such name. */
	different = strcmp(name, "-");
	if (different == 0)
		return 0;

	/* Searches as #include does. */
	system = 0;
	path = search_include(pp, name, angled, 0, &system, &standard, NULL);
	if (path == NULL)
		return 0;

	interned = pp_intern(pp, path, strlen(path));
	free(path);

	/* Reads the whole file; a limit then cuts the width. */
	zc_buf_init(&contents);
	error = zc_file_read(interned, &contents);
	if (error != 0) {
		zc_error(pp->diag, loc, "%s: %s", interned, strerror(error));
		zc_buf_free(&contents);
		return -1;
	}

	length = contents.length;
	if (params->has_limit != 0 && params->limit < (uint64_t)length)
		length = (size_t)params->limit;

	/* A caller that wants only the width has it. */
	if (bytes == NULL) {
		*size = length;
		zc_buf_free(&contents);
		return 1;
	}

	/* A resource whose width is past the implementation's limit is refused. */
	if (length > PP_EMBED_MAX_BYTES) {
		zc_error(pp->diag, loc, "#embed resource is too large: %s", interned);
		zc_buf_free(&contents);
		return -1;
	}

	/* Lists the resource for dependency output and copies its bytes. */
	record_dependency(pp, interned, system);
	if (length > 0) {
		*bytes = zc_xmalloc(length);
		memcpy(*bytes, contents.data, length);
	}

	*size = length;
	zc_buf_free(&contents);

	/* Succeeded: the resource was found and read. */
	return 1;
}

/* Pushes the expansion of a resource as a source of tokens made one at a time. */
static void
push_embed_tokens(
	struct pp_state *pp,
	unsigned char *bytes,
	size_t size,
	const struct embed_params *params,
	const struct zc_loc *loc)
{
	struct pp_embed_source *embed;
	struct pp_token *slot;
	size_t index;

	/* An empty resource has no numbers, no prefix and no suffix; its if_empty tokens take the directive's place. */
	if (size == 0) {
		free(bytes);
		if (params->has_if_empty != 0 && params->if_empty_count > 0) {
			pp_unread(pp, params->if_empty, params->if_empty_count);
			slot = zc_vec_at(&pp->contexts->tokens, 0);
			slot->flags |= PP_TOKEN_LINE_START;
		}

		return;
	}

	/* Makes the source, which reads the bytes. */
	embed = zc_xcalloc(1, sizeof(*embed));
	embed->bytes = bytes;
	embed->size = size;
	embed->loc = *loc;
	embed->depth = pp->source->depth;
	if (pp->source->system != 0)
		embed->flags = PP_TOKEN_SYSTEM_HEADER;
	embed->first = 1;

	/* Copies the tokens of the prefix and the suffix, which the directive's line owns. */
	zc_vec_init(&embed->prefix, sizeof(struct pp_token));
	zc_vec_init(&embed->suffix, sizeof(struct pp_token));
	if (params->has_prefix != 0) {
		for (index = 0; index < params->prefix_count; index++) {
			slot = zc_vec_push(&embed->prefix);
			*slot = params->prefix[index];
		}
	}

	if (params->has_suffix != 0) {
		for (index = 0; index < params->suffix_count; index++) {
			slot = zc_vec_push(&embed->suffix);
			*slot = params->suffix[index];
		}
	}

	/* Starts at the prefix when there is one, else at the first number. */
	embed->step = PP_EMBED_NUMBER;
	if (embed->prefix.count > 0)
		embed->step = PP_EMBED_PREFIX;

	/* Puts it on top, so that its tokens come before the text of the file. */
	embed->next = pp->embeds;
	pp->embeds = embed;
}

/*
 * Makes the next token of the innermost #embed expansion.
 *
 * Returns 1 with the token.  The source is freed with its last token, so the
 * next call reads the one below it, or the file.  The prefix tokens come
 * first, then each byte as a number with a comma between two numbers, then
 * the suffix tokens; the first token carries the line start, a number after
 * a comma the white space.
 *
 * Procedure referenced: [C23] 6.10.4.1 paragraph 7 (the comma between the
 * numbers, none at the ends), 6.10.4.3 paragraph 2 and 6.10.4.4 paragraph 2
 * (the suffix and prefix place).
 */
static int
read_embed_token(
	struct pp_state *pp,
	struct pp_token *token)
{
	struct pp_embed_source *embed;
	const struct pp_token *listed;
	char digits[4];
	size_t length;
	unsigned value;

	embed = pp->embeds;

	/* Starts from a token of the directive's place with nothing in it. */
	memset(token, 0, sizeof(*token));
	token->loc = embed->loc;
	token->depth = embed->depth;
	token->flags = embed->flags;

	if (embed->step == PP_EMBED_PREFIX) {
		/* The next token the prefix parameter gave. */
		listed = zc_vec_at(&embed->prefix, embed->token_position);
		*token = *listed;
		embed->token_position++;
		if (embed->token_position >= embed->prefix.count) {
			embed->token_position = 0;
			embed->step = PP_EMBED_NUMBER;
		}
	} else if (embed->step == PP_EMBED_NUMBER) {
		/* The number of the next byte, written in decimal. */
		value = embed->bytes[embed->position];
		length = 0;
		if (value >= 100) {
			digits[length] = (char)('0' + (value / 100));
			length++;
		}

		if (value >= 10) {
			digits[length] = (char)('0' + ((value / 10) % 10));
			length++;
		}

		digits[length] = (char)('0' + (value % 10));
		length++;
		token->kind = PP_TOKEN_PP_NUMBER;
		token->spelling = pp_intern(pp, digits, length);
		token->length = length;

		/* A number after a comma is separated from it by white space. */
		if (embed->position > 0)
			token->flags |= PP_TOKEN_LEADING_SPACE;

		/* A comma follows every number but the last; after the last come the suffix tokens, or the end. */
		embed->position++;
		if (embed->position < embed->size)
			embed->step = PP_EMBED_COMMA;
		else if (embed->suffix.count > 0)
			embed->step = PP_EMBED_SUFFIX;
		else
			embed->step = PP_EMBED_DONE;
	} else if (embed->step == PP_EMBED_COMMA) {
		/* The comma between two numbers. */
		token->kind = PP_TOKEN_PUNCTUATOR;
		token->spelling = pp_intern(pp, ",", 1);
		token->length = 1;
		embed->step = PP_EMBED_NUMBER;
	} else {
		/* The next token the suffix parameter gave. */
		listed = zc_vec_at(&embed->suffix, embed->token_position);
		*token = *listed;
		embed->token_position++;
		if (embed->token_position >= embed->suffix.count)
			embed->step = PP_EMBED_DONE;
	}

	/* The first token of the expansion starts the line the directive's text goes on. */
	if (embed->first != 0) {
		token->flags |= PP_TOKEN_LINE_START;
		embed->first = 0;
	}

	/* The last token was made: the source is used up. */
	if (embed->step == PP_EMBED_DONE) {
		pp->embeds = embed->next;
		free_embed_source(embed);
	}

	/* Succeeded: the token is made. */
	return 1;
}

/* Frees an #embed expansion with its bytes and its token lists. */
static void
free_embed_source(
	struct pp_embed_source *embed)
{
	/* The bytes, the two token lists, then the source itself. */
	free(embed->bytes);
	zc_vec_free(&embed->prefix);
	zc_vec_free(&embed->suffix);
	free(embed);
}
