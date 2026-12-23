/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 32-bit PowerPC calling convention.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stddef.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * Every expectation below is derived by hand from the algorithm of
 * [PPC32ABI] 3.2.3.1, never from the output of the code.  The walk keeps gr
 * (the next general register, starting at r3, or at r4 when r3 carries the
 * address of an aggregate result), fr (the next floating-point register,
 * starting at f1) and starg (the next offset in the parameter area, starting
 * at 0, which is 8(r1)):
 *
 * - an int, a pointer or the address of an aggregate takes r[gr] and gr
 *   moves on by one, or a 4-byte stack word once gr is past r10;
 * - a long long first makes gr odd, then takes r[gr] and r[gr+1] when gr is at
 *   most 9, otherwise it takes 8 aligned bytes of stack and gr becomes 11;
 * - a float or a double takes f[fr] while fr is at most 8, otherwise a stack
 *   slot of 4 bytes aligned to 4 for a float and 8 bytes aligned to 8 for a
 *   double (Table 3-5 gives the sizes and alignments);
 * - gpr_used is gr - 3 and fpr_used is fr - 1 at the end, param_bytes is
 *   starg at the end.
 */

/* The most arguments any case below passes. */
#define MAX_ARGS	12

/*
 * One case: the call that is made and the layout that is expected.
 *
 * The expected places are struct p32_arg_loc values in the order of its
 * fields: reg_count, reg, is_fpr, on_stack, stack_offset, stack_size,
 * by_reference, by_hidden_pointer.
 */
struct layout_case {
	const char *name;
	unsigned count;
	enum ir_type types[MAX_ARGS];
	unsigned agg_sizes[MAX_ARGS];		/* the size of an IR_BLK argument */
	unsigned fixed_count;
	int unprototyped;
	enum ir_type ret_type;
	unsigned ret_size;			/* the size of an IR_BLK result */
	unsigned gpr_used;
	unsigned fpr_used;
	uint64_t param_bytes;
	int sets_cr6;
	struct p32_arg_loc args[MAX_ARGS];
	struct p32_arg_loc ret;
};

/*
 * Values referenced: [PPC32ABI] 3.2.3.1 SINGLE_GP and SINGLE_FP (one register
 * each), DUAL_GP (odd-even pair, "If gr > 9, go to OTHER. If gr is even, set
 * gr = gr + 1"), OTHER (stack words, "Round starg up to a multiple of the
 * alignment requirement", "set gr = 11"), 3.2.3.2 Table 3-27, 3.2.4 (CR bit
 * 6), 3.2.5 (return values).
 */
static const struct layout_case layout_cases[] = {
	/* No argument and no result: nothing is used. */
	{
		"empty", 0, { IR_VOID }, { 0 }, 0, 0, IR_VOID, 0, 0, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* int, char, short, int: r3, r4, r5, r6, four general registers. */
	{
		"ints", 4, { IR_I32, IR_I8, IR_I16, IR_I32 }, { 0 }, 4, 0, IR_VOID, 0, 4, 0, 0, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 4, 0, 0, 0, 0, 0, 0 },
			{ 1, 5, 0, 0, 0, 0, 0, 0 }, { 1, 6, 0, 0, 0, 0, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* Eleven ints: r3..r10 take eight, then the stack words at 0, 4 and 8, 12 bytes in all. */
	{
		"ints on stack", 11, { IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32 },
		{ 0 }, 11, 0, IR_I32, 0, 8, 0, 12, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 4, 0, 0, 0, 0, 0, 0 },
			{ 1, 5, 0, 0, 0, 0, 0, 0 }, { 1, 6, 0, 0, 0, 0, 0, 0 },
			{ 1, 7, 0, 0, 0, 0, 0, 0 }, { 1, 8, 0, 0, 0, 0, 0, 0 },
			{ 1, 9, 0, 0, 0, 0, 0, 0 }, { 1, 10, 0, 0, 0, 0, 0, 0 },
			{ 0, 0, 0, 1, 0, 4, 0, 0 }, { 0, 0, 0, 1, 4, 4, 0, 0 },
			{ 0, 0, 0, 1, 8, 4, 0, 0 }
		},
		{ 1, 3, 0, 0, 0, 0, 0, 0 }
	},

	/*
	 * int, long long, int, long long: r3; gr = 4 is even so the pair is r5:r6
	 * and gr = 7; r7; gr = 8 is even so the pair is r9:r10 and gr = 11.
	 */
	{
		"pairs skip even", 4, { IR_I32, IR_I64, IR_I32, IR_I64 }, { 0 }, 4, 0, IR_VOID, 0, 8, 0, 0, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 2, 5, 0, 0, 0, 0, 0, 0 },
			{ 1, 7, 0, 0, 0, 0, 0, 0 }, { 2, 9, 0, 0, 0, 0, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* long long, int: gr = 3 is odd so the pair is r3:r4, then r5, three registers in all. */
	{
		"pair first", 2, { IR_I64, IR_I32 }, { 0 }, 2, 0, IR_I64, 0, 3, 0, 0, 0,
		{
			{ 2, 3, 0, 0, 0, 0, 0, 0 }, { 1, 5, 0, 0, 0, 0, 0, 0 }
		},
		{ 2, 3, 0, 0, 0, 0, 0, 0 }
	},

	/* int, int, long long: gr = 5 is odd already, so r3, r4 and the pair r5:r6, four registers. */
	{
		"pair at odd", 3, { IR_I32, IR_I32, IR_I64 }, { 0 }, 3, 0, IR_VOID, 0, 4, 0, 0, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 4, 0, 0, 0, 0, 0, 0 },
			{ 2, 5, 0, 0, 0, 0, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/*
	 * Six ints take r3..r8 and gr = 9, which is odd and at most 9, so the long
	 * long takes r9:r10 and gr = 11: the next int is the first stack word.
	 */
	{
		"pair at r9", 8, { IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I64, IR_I32 }, { 0 }, 8, 0, IR_VOID, 0, 8, 0, 4, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 4, 0, 0, 0, 0, 0, 0 },
			{ 1, 5, 0, 0, 0, 0, 0, 0 }, { 1, 6, 0, 0, 0, 0, 0, 0 },
			{ 1, 7, 0, 0, 0, 0, 0, 0 }, { 1, 8, 0, 0, 0, 0, 0, 0 },
			{ 2, 9, 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 1, 0, 4, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/*
	 * Seven ints take r3..r9 and gr = 10, which is past 9: the long long goes
	 * to the stack at 0 and gr = 11, so the int after it also goes to the
	 * stack, at 8, and the next long long is aligned from 12 to 16.  The
	 * area ends at 24.
	 */
	{
		"pair on stack gives up registers", 10,
		{ IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I64, IR_I32, IR_I64 },
		{ 0 }, 10, 0, IR_VOID, 0, 8, 0, 24, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 4, 0, 0, 0, 0, 0, 0 },
			{ 1, 5, 0, 0, 0, 0, 0, 0 }, { 1, 6, 0, 0, 0, 0, 0, 0 },
			{ 1, 7, 0, 0, 0, 0, 0, 0 }, { 1, 8, 0, 0, 0, 0, 0, 0 },
			{ 1, 9, 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 1, 0, 8, 0, 0 },
			{ 0, 0, 0, 1, 8, 4, 0, 0 }, { 0, 0, 0, 1, 16, 8, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* Eight ints use all of r3..r10; the ninth is at 0, and the long long is aligned from 4 to 8; the last int is at 16. */
	{
		"long long aligned on stack", 11,
		{ IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I64, IR_I32 },
		{ 0 }, 11, 0, IR_VOID, 0, 8, 0, 20, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 4, 0, 0, 0, 0, 0, 0 },
			{ 1, 5, 0, 0, 0, 0, 0, 0 }, { 1, 6, 0, 0, 0, 0, 0, 0 },
			{ 1, 7, 0, 0, 0, 0, 0, 0 }, { 1, 8, 0, 0, 0, 0, 0, 0 },
			{ 1, 9, 0, 0, 0, 0, 0, 0 }, { 1, 10, 0, 0, 0, 0, 0, 0 },
			{ 0, 0, 0, 1, 0, 4, 0, 0 }, { 0, 0, 0, 1, 8, 8, 0, 0 },
			{ 0, 0, 0, 1, 16, 4, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* double, int, long long, double: f1, r3, the pair r5:r6 (gr = 4 is even), f2. */
	{
		"floats and pairs are independent", 4, { IR_F64, IR_I32, IR_I64, IR_F64 }, { 0 }, 4, 0, IR_F64, 0, 4, 2, 0, 0,
		{
			{ 1, 1, 1, 0, 0, 0, 0, 0 }, { 1, 3, 0, 0, 0, 0, 0, 0 },
			{ 2, 5, 0, 0, 0, 0, 0, 0 }, { 1, 2, 1, 0, 0, 0, 0, 0 }
		},
		{ 1, 1, 1, 0, 0, 0, 0, 0 }
	},

	/*
	 * Table 3-27 with the call c, d, ld (a double), s, ff, gg, t, e, hh in the
	 * order of its rows: r3, r4, f1, the address of s in r5, f2, f3, the
	 * address of t in r6, r7, f4.
	 */
	{
		"table 3-27", 9, { IR_I32, IR_I32, IR_F64, IR_BLK, IR_F64, IR_F64, IR_BLK, IR_I32, IR_F64 },
		{ 0, 0, 0, 16, 0, 0, 16, 0, 0 }, 9, 0, IR_VOID, 0, 5, 4, 0, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 4, 0, 0, 0, 0, 0, 0 },
			{ 1, 1, 1, 0, 0, 0, 0, 0 }, { 1, 5, 0, 0, 0, 0, 1, 0 },
			{ 1, 2, 1, 0, 0, 0, 0, 0 }, { 1, 3, 1, 0, 0, 0, 0, 0 },
			{ 1, 6, 0, 0, 0, 0, 1, 0 }, { 1, 7, 0, 0, 0, 0, 0, 0 },
			{ 1, 4, 1, 0, 0, 0, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/*
	 * Eight doubles take f1..f8; the ninth is at 0, the float is 4 bytes at 8,
	 * the next double is aligned from 12 to 16 and ends at 24; the int still
	 * goes to r3.
	 */
	{
		"floats on stack", 12,
		{ IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F32, IR_F64, IR_I32 },
		{ 0 }, 12, 0, IR_VOID, 0, 1, 8, 24, 0,
		{
			{ 1, 1, 1, 0, 0, 0, 0, 0 }, { 1, 2, 1, 0, 0, 0, 0, 0 },
			{ 1, 3, 1, 0, 0, 0, 0, 0 }, { 1, 4, 1, 0, 0, 0, 0, 0 },
			{ 1, 5, 1, 0, 0, 0, 0, 0 }, { 1, 6, 1, 0, 0, 0, 0, 0 },
			{ 1, 7, 1, 0, 0, 0, 0, 0 }, { 1, 8, 1, 0, 0, 0, 0, 0 },
			{ 0, 0, 0, 1, 0, 8, 0, 0 }, { 0, 0, 0, 1, 8, 4, 0, 0 },
			{ 0, 0, 0, 1, 16, 8, 0, 0 }, { 1, 3, 0, 0, 0, 0, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* After eight doubles, two floats take 4 bytes each at 0 and 4 and the double is at 8: 16 bytes. */
	{
		"floats on stack are word sized", 11,
		{ IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F32, IR_F32, IR_F64 },
		{ 0 }, 11, 0, IR_VOID, 0, 0, 8, 16, 0,
		{
			{ 1, 1, 1, 0, 0, 0, 0, 0 }, { 1, 2, 1, 0, 0, 0, 0, 0 },
			{ 1, 3, 1, 0, 0, 0, 0, 0 }, { 1, 4, 1, 0, 0, 0, 0, 0 },
			{ 1, 5, 1, 0, 0, 0, 0, 0 }, { 1, 6, 1, 0, 0, 0, 0, 0 },
			{ 1, 7, 1, 0, 0, 0, 0, 0 }, { 1, 8, 1, 0, 0, 0, 0, 0 },
			{ 0, 0, 0, 1, 0, 4, 0, 0 }, { 0, 0, 0, 1, 4, 4, 0, 0 },
			{ 0, 0, 0, 1, 8, 8, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* float, double, float in registers: f1, f2, f3. */
	{
		"floats in registers", 3, { IR_F32, IR_F64, IR_F32 }, { 0 }, 3, 0, IR_F32, 0, 0, 3, 0, 0,
		{
			{ 1, 1, 1, 0, 0, 0, 0, 0 }, { 1, 2, 1, 0, 0, 0, 0, 0 },
			{ 1, 3, 1, 0, 0, 0, 0, 0 }
		},
		{ 1, 1, 1, 0, 0, 0, 0, 0 }
	},

	/* Nine aggregates are passed by address: r3..r10 and a stack word at 0. */
	{
		"aggregates by reference", 9,
		{ IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK },
		{ 1, 3, 4, 8, 12, 16, 100, 2, 7 }, 9, 0, IR_VOID, 0, 8, 0, 4, 0,
		{
			{ 1, 3, 0, 0, 0, 0, 1, 0 }, { 1, 4, 0, 0, 0, 0, 1, 0 },
			{ 1, 5, 0, 0, 0, 0, 1, 0 }, { 1, 6, 0, 0, 0, 0, 1, 0 },
			{ 1, 7, 0, 0, 0, 0, 1, 0 }, { 1, 8, 0, 0, 0, 0, 1, 0 },
			{ 1, 9, 0, 0, 0, 0, 1, 0 }, { 1, 10, 0, 0, 0, 0, 1, 0 },
			{ 0, 0, 0, 1, 0, 4, 1, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/*
	 * A 12-byte result comes back through a buffer whose address is in r3, so
	 * the arguments start at r4: the int is r4, gr = 5 is odd so the long long
	 * is r5:r6, and r3..r6 are used.
	 */
	{
		"hidden pointer", 2, { IR_I32, IR_I64 }, { 0 }, 2, 0, IR_BLK, 12, 4, 0, 0, 0,
		{
			{ 1, 4, 0, 0, 0, 0, 0, 0 }, { 2, 5, 0, 0, 0, 0, 0, 0 }
		},
		{ 1, 3, 0, 0, 0, 0, 0, 1 }
	},

	/* With the hidden pointer a lone long long starts at gr = 4, which is even, so it is r5:r6 and r3..r6 are used. */
	{
		"hidden pointer then pair", 1, { IR_I64 }, { 0 }, 1, 0, IR_BLK, 9, 4, 0, 0, 0,
		{
			{ 2, 5, 0, 0, 0, 0, 0, 0 }
		},
		{ 1, 3, 0, 0, 0, 0, 0, 1 }
	},

	/* The hidden pointer takes r3, so eight ints fill r4..r10 and the eighth is the stack word at 0. */
	{
		"hidden pointer shifts ints", 8, { IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32 },
		{ 0 }, 8, 0, IR_BLK, 24, 8, 0, 4, 0,
		{
			{ 1, 4, 0, 0, 0, 0, 0, 0 }, { 1, 5, 0, 0, 0, 0, 0, 0 },
			{ 1, 6, 0, 0, 0, 0, 0, 0 }, { 1, 7, 0, 0, 0, 0, 0, 0 },
			{ 1, 8, 0, 0, 0, 0, 0, 0 }, { 1, 9, 0, 0, 0, 0, 0, 0 },
			{ 1, 10, 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 1, 0, 4, 0, 0 }
		},
		{ 1, 3, 0, 0, 0, 0, 0, 1 }
	},

	/* An int result is in r3: char, short and int alike. */
	{
		"result char", 0, { IR_VOID }, { 0 }, 0, 0, IR_I8, 0, 0, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 1, 3, 0, 0, 0, 0, 0, 0 }
	},
	{
		"result short", 0, { IR_VOID }, { 0 }, 0, 0, IR_I16, 0, 0, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 1, 3, 0, 0, 0, 0, 0, 0 }
	},

	/* A double result is in f1. */
	{
		"result double", 0, { IR_VOID }, { 0 }, 0, 0, IR_F64, 0, 0, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 1, 1, 1, 0, 0, 0, 0, 0 }
	},

	/* A struct of 8 bytes is loaded into r3 and r4, one of 5 bytes also, one of 4 or 1 byte only into r3. */
	{
		"result struct 8", 0, { IR_VOID }, { 0 }, 0, 0, IR_BLK, 8, 0, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 2, 3, 0, 0, 0, 0, 0, 0 }
	},
	{
		"result struct 5", 0, { IR_VOID }, { 0 }, 0, 0, IR_BLK, 5, 0, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 2, 3, 0, 0, 0, 0, 0, 0 }
	},
	{
		"result struct 4", 0, { IR_VOID }, { 0 }, 0, 0, IR_BLK, 4, 0, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 1, 3, 0, 0, 0, 0, 0, 0 }
	},
	{
		"result struct 1", 0, { IR_VOID }, { 0 }, 0, 0, IR_BLK, 1, 0, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 1, 3, 0, 0, 0, 0, 0, 0 }
	},

	/* A struct of 9 bytes does not fit in two registers and comes back through the buffer in r3. */
	{
		"result struct 9", 0, { IR_VOID }, { 0 }, 0, 0, IR_BLK, 9, 1, 0, 0, 0,
		{ { 0, 0, 0, 0, 0, 0, 0, 0 } },
		{ 1, 3, 0, 0, 0, 0, 0, 1 }
	},

	/* A prototyped call of a function that is not variadic leaves bit 6 alone. */
	{
		"not variadic", 2, { IR_I32, IR_F64 }, { 0 }, 2, 0, IR_VOID, 0, 1, 1, 0, 0,
		{ { 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 1, 1, 0, 0, 0, 0, 0 } },
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* A call with no prototype sets bit 6; the arguments are placed as before. */
	{
		"unprototyped", 2, { IR_I32, IR_F64 }, { 0 }, 2, 1, IR_VOID, 0, 1, 1, 0, 1,
		{ { 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 1, 1, 0, 0, 0, 0, 0 } },
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* A call with one named argument and a floating-point argument after the ellipsis sets bit 6 and uses f1. */
	{
		"variadic float", 2, { IR_I32, IR_F64 }, { 0 }, 1, 0, IR_VOID, 0, 1, 1, 0, 1,
		{ { 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 1, 1, 0, 0, 0, 0, 0 } },
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	},

	/* A variadic call with integer arguments after the ellipsis sets bit 6 too: crxor makes it 0 when no f register is used. */
	{
		"variadic ints", 3, { IR_I32, IR_I32, IR_I64 }, { 0 }, 1, 0, IR_VOID, 0, 4, 0, 0, 1,
		{
			{ 1, 3, 0, 0, 0, 0, 0, 0 }, { 1, 4, 0, 0, 0, 0, 0, 0 },
			{ 2, 5, 0, 0, 0, 0, 0, 0 }
		},
		{ 0, 0, 0, 0, 0, 0, 0, 0 }
	}
};

/* The number of cases. */
#define LAYOUT_CASE_COUNT	(sizeof(layout_cases) / sizeof(layout_cases[0]))

/* Prints the case a failed check belongs to, since a check in a helper names the helper's line. */
static void
note_case(
	const char *name,
	unsigned index,
	unsigned long failures_before)
{
	/* Names the case only when one of its checks failed. */
	if (check_failures != failures_before)
		printf("  in case %s (argument %u)\n", name, index);
}

/* Makes an aggregate layout of a size with no leaves, which the convention does not look at. */
static void
make_agg(
	struct ir_agg *agg,
	uint64_t size)
{
	/* The size is all this target reads. */
	agg->size = size;
	agg->align = 4;
	agg->leaf_count = 0;
	agg->leaves = NULL;
	agg->flags = 0;
}

/* Checks one place against the one expected. */
static void
check_place(
	const char *name,
	unsigned index,
	const struct p32_arg_loc *actual,
	const struct p32_arg_loc *expected)
{
	unsigned long failures_before;

	/* Compares every field. */
	failures_before = check_failures;
	CHECK_U64(actual->reg_count, expected->reg_count);
	CHECK_U64(actual->reg, expected->reg);
	CHECK_I64(actual->is_fpr, expected->is_fpr);
	CHECK_I64(actual->on_stack, expected->on_stack);
	CHECK_U64(actual->stack_offset, expected->stack_offset);
	CHECK_U64(actual->stack_size, expected->stack_size);
	CHECK_I64(actual->by_reference, expected->by_reference);
	CHECK_I64(actual->by_hidden_pointer, expected->by_hidden_pointer);
	note_case(name, index, failures_before);
}

/* Makes the call of one case and checks the whole layout. */
static void
run_layout_case(
	const struct layout_case *test)
{
	struct zc_arena arena;
	struct p32_call_layout layout;
	struct ir_agg aggs[MAX_ARGS];
	const struct ir_agg *agg_pointers[MAX_ARGS];
	struct ir_agg ret_agg;
	const struct ir_agg *ret_agg_pointer;
	unsigned long failures_before;
	unsigned index;

	/* Gives every aggregate argument and the aggregate result a layout of the size of the case. */
	memset(agg_pointers, 0, sizeof(agg_pointers));
	for (index = 0;
	     index < test->count;
	     index++) {
		if (test->types[index] == IR_BLK) {
			make_agg(&aggs[index], test->agg_sizes[index]);
			agg_pointers[index] = &aggs[index];
		}
	}
	ret_agg_pointer = NULL;
	if (test->ret_type == IR_BLK) {
		make_agg(&ret_agg, test->ret_size);
		ret_agg_pointer = &ret_agg;
	}

	/* Makes the call. */
	zc_arena_init(&arena, 0);
	p32_layout_call(test->count, test->types, agg_pointers, test->fixed_count, test->unprototyped,
		test->ret_type, ret_agg_pointer, &arena, &layout);

	/* Checks the places of the arguments, then the result. */
	failures_before = check_failures;
	CHECK_U64(layout.arg_count, test->count);
	note_case(test->name, 0, failures_before);
	for (index = 0;
	     index < test->count;
	     index++)
		check_place(test->name, index, &layout.args[index], &test->args[index]);
	check_place(test->name, MAX_ARGS, &layout.ret, &test->ret);

	/* Checks the totals the caller builds the frame and bit 6 from. */
	failures_before = check_failures;
	CHECK_U64(layout.gpr_used, test->gpr_used);
	CHECK_U64(layout.fpr_used, test->fpr_used);
	CHECK_U64(layout.param_bytes, test->param_bytes);
	CHECK_I64(layout.sets_cr6, test->sets_cr6);
	note_case(test->name, MAX_ARGS + 1, failures_before);
	zc_arena_free(&arena);
}

/* Runs every case of the table. */
static void
test_layouts(void)
{
	unsigned index;

	/* Makes the call of each case and compares the layout. */
	for (index = 0;
	     index < LAYOUT_CASE_COUNT;
	     index++)
		run_layout_case(&layout_cases[index]);
}

/*
 * Checks that a call without a layout array of aggregates places scalars, and
 * that an argument array of the caller is the arena's, not the types'.
 *
 * Values referenced: [PPC32ABI] 3.2.3.1 SINGLE_GP: the first and second ints
 * are r3 and r4.
 */
static void
test_null_aggregates(void)
{
	struct zc_arena arena;
	struct p32_call_layout layout;
	enum ir_type types[2];

	/* Two ints with no aggregate array take r3 and r4. */
	types[0] = IR_I32;
	types[1] = IR_I32;
	zc_arena_init(&arena, 0);
	p32_layout_call(2, types, NULL, 2, 0, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.arg_count, 2);
	CHECK_U64(layout.args[0].reg, 3);
	CHECK_U64(layout.args[1].reg, 4);
	zc_arena_free(&arena);
}

/* The layouts of float _Complex (two floats, 8 bytes) and double _Complex (two doubles, 16 bytes; long double is binary64 too). */
static const struct ir_agg_leaf complex_float_leaves[] = { { 0, IR_F32, 0}, { 4, IR_F32, 0} };
static const struct ir_agg_leaf complex_double_leaves[] = { { 0, IR_F64, 0}, { 8, IR_F64, 0} };
static const struct ir_agg complex_float = { 8, 4, 2, complex_float_leaves, IR_AGG_COMPLEX, 4 };
static const struct ir_agg complex_double = { 16, 8, 2, complex_double_leaves, IR_AGG_COMPLEX, 8 };

/* The most arguments a complex case passes. */
#define COMPLEX_MAX_ARGS	10

/*
 * One case of a call with complex values.  Each argument is an int, a double, a long long or a complex number
 * ('i', 'd', 'l', 'f' for float _Complex, 'c' for double _Complex), and the result is one of 'v' (void), 'i', 'f' or 'c'.
 * The expected places are in the field order of struct p32_arg_loc.
 */
struct complex_case {
	const char *name;
	const char *args;
	char result;
	unsigned gpr_used;
	unsigned fpr_used;
	uint64_t param_bytes;
	struct p32_arg_loc places[COMPLEX_MAX_ARGS];
	struct p32_arg_loc ret;
};

/* The place of an int in a register, of the address of a complex in a register, and of the same two on the stack. */
#define REG(number)		{ 1, (number), 0, 0, 0, 0, 0, 0 }
#define REF_REG(number)		{ 1, (number), 0, 0, 0, 0, 1, 0 }
#define STACK(offset)		{ 0, 0, 0, 1, (offset), 4, 0, 0 }
#define REF_STACK(offset)	{ 0, 0, 0, 1, (offset), 4, 1, 0 }
#define NONE			{ 0, 0, 0, 0, 0, 0, 0, 0 }

/*
 * Values referenced: the complex types are passed like a structure of their two members, by the address of the
 * caller's copy in one word (r3..r10, then a stack word of 4 bytes), and an 8-byte one comes back in r3:r4 and a
 * 16-byte one through the buffer whose address is the hidden first argument in r3 (the named arguments then start at
 * r4).  No floating-point register carries a complex number or its address, whether the target uses the hardware
 * floating point or not, so the walk is the same for both and fr moves only for a double.
 */
static const struct complex_case complex_cases[] = {
	/* int, float _Complex: r3 and the address in r4. */
	{ "int, float complex", "if", 'v', 2, 0, 0, { REG(3), REF_REG(4) }, NONE },

	/* int, int, double _Complex, int: r3, r4, the address in r5, then r6. */
	{ "int, int, double complex, int", "iici", 'v', 4, 0, 0, { REG(3), REG(4), REF_REG(5), REG(6) }, NONE },

	/* Seven ints take r3..r9, so the address of the complex is r10, and the next int is the first stack word. */
	{ "seven ints then float complex", "iiiiiiifi", 'v', 8, 0, 4, { REG(3), REG(4), REG(5), REG(6), REG(7), REG(8), REG(9), REF_REG(10), STACK(0) }, NONE },

	/* Eight ints take r3..r10, so the address is the stack word at 0 and the next int is the word at 4. */
	{ "eight ints then float complex", "iiiiiiiifi", 'v', 8, 0, 8, { REG(3), REG(4), REG(5), REG(6), REG(7), REG(8), REG(9), REG(10), REF_STACK(0), STACK(4) }, NONE },

	/* The same with a double complex: still one word. */
	{ "eight ints then double complex", "iiiiiiiici", 'v', 8, 0, 8, { REG(3), REG(4), REG(5), REG(6), REG(7), REG(8), REG(9), REG(10), REF_STACK(0), STACK(4) }, NONE },

	/* double, float _Complex, double: f1, the address in r3, f2; the complex takes no floating-point register. */
	{ "double, float complex, double", "dfd", 'v', 1, 2, 0, { { 1, 1, 1, 0, 0, 0, 0, 0 }, REF_REG(3), { 1, 2, 1, 0, 0, 0, 0, 0 } }, NONE },

	/* double _Complex, double: the address in r3, f1. */
	{ "double complex, double", "cd", 'v', 1, 1, 0, { REF_REG(3), { 1, 1, 1, 0, 0, 0, 0, 0 } }, NONE },

	/* float _Complex, long long: the address in r3, gr = 4 is even so the pair is r5:r6. */
	{ "float complex, long long", "fl", 'v', 4, 0, 0, { REF_REG(3), { 2, 5, 0, 0, 0, 0, 0, 0 } }, NONE },

	/* float _Complex result: r3 (real) and r4 (imaginary), no hidden pointer, the first named int is r3. */
	{ "float complex result", "i", 'f', 1, 0, 0, { REG(3) }, { 2, 3, 0, 0, 0, 0, 0, 0 } },

	/* double _Complex result: the buffer in r3, the first named int is r4. */
	{ "double complex result", "i", 'c', 2, 0, 0, { REG(4) }, { 1, 3, 0, 0, 0, 0, 0, 1 } },

	/* float _Complex both ways: the argument is the address in r3. */
	{ "float complex both ways", "f", 'f', 1, 0, 0, { REF_REG(3) }, { 2, 3, 0, 0, 0, 0, 0, 0 } },

	/* double _Complex both ways: the buffer in r3, the address of the argument in r4. */
	{ "double complex both ways", "c", 'c', 2, 0, 0, { REF_REG(4) }, { 1, 3, 0, 0, 0, 0, 0, 1 } },

	/* double _Complex result with a double: the buffer is r3, the double is f1. */
	{ "double complex result, double", "d", 'c', 1, 1, 0, { { 1, 1, 1, 0, 0, 0, 0, 0 } }, { 1, 3, 0, 0, 0, 0, 0, 1 } },

	/* The hidden pointer shifts the words: seven ints fill r4..r10 and the address of a float _Complex is the stack word at 0. */
	{ "double complex result, seven ints and float complex", "iiiiiiif", 'c', 8, 0, 4, { REG(4), REG(5), REG(6), REG(7), REG(8), REG(9), REG(10), REF_STACK(0) }, { 1, 3, 0, 0, 0, 0, 0, 1 } }
};

#undef REG
#undef REF_REG
#undef STACK
#undef REF_STACK
#undef NONE

/* The number of complex cases. */
#define COMPLEX_CASE_COUNT	(sizeof(complex_cases) / sizeof(complex_cases[0]))

/* Makes the call of one complex case and checks the whole layout. */
static void
run_complex_case(
	const struct complex_case *test)
{
	struct zc_arena arena;
	struct p32_call_layout layout;
	enum ir_type types[COMPLEX_MAX_ARGS];
	const struct ir_agg *aggs[COMPLEX_MAX_ARGS];
	enum ir_type ret_type;
	const struct ir_agg *ret_agg;
	unsigned long failures_before;
	unsigned count;
	unsigned index;

	/* Turns the letters of the arguments into types and layouts. */
	count = (unsigned)strlen(test->args);
	memset(aggs, 0, sizeof(aggs));
	for (index = 0;
	     index < count;
	     index++) {
		/* Picks the type and the layout of the letter. */
		switch (test->args[index]) {
		case 'i':
			types[index] = IR_I32;
			break;
		case 'd':
			types[index] = IR_F64;
			break;
		case 'l':
			types[index] = IR_I64;
			break;
		case 'f':
			types[index] = IR_BLK;
			aggs[index] = &complex_float;
			break;
		default:
			types[index] = IR_BLK;
			aggs[index] = &complex_double;
			break;
		}
	}

	/* The result. */
	ret_type = IR_VOID;
	ret_agg = NULL;
	if (test->result == 'f') {
		ret_type = IR_BLK;
		ret_agg = &complex_float;
	} else if (test->result == 'c') {
		ret_type = IR_BLK;
		ret_agg = &complex_double;
	}

	/* Makes the call. */
	zc_arena_init(&arena, 0);
	p32_layout_call(count, types, aggs, count, 0, ret_type, ret_agg, &arena, &layout);

	/* Checks the places, the result and the totals. */
	failures_before = check_failures;
	CHECK_U64(layout.arg_count, count);
	note_case(test->name, 0, failures_before);
	for (index = 0;
	     index < count;
	     index++)
		check_place(test->name, index, &layout.args[index], &test->places[index]);
	check_place(test->name, COMPLEX_MAX_ARGS, &layout.ret, &test->ret);
	failures_before = check_failures;
	CHECK_U64(layout.gpr_used, test->gpr_used);
	CHECK_U64(layout.fpr_used, test->fpr_used);
	CHECK_U64(layout.param_bytes, test->param_bytes);
	CHECK_I64(layout.sets_cr6, 0);
	note_case(test->name, COMPLEX_MAX_ARGS + 1, failures_before);
	zc_arena_free(&arena);
}

/* Checks the complex numbers passed as arguments: by the address of a copy, in a general register or a stack word, never in a floating-point register. */
static void
test_complex_args(void)
{
	unsigned index;

	/* The cases whose result is void: the arguments are what is looked at. */
	for (index = 0;
	     index < COMPLEX_CASE_COUNT;
	     index++) {
		if (complex_cases[index].result == 'v')
			run_complex_case(&complex_cases[index]);
	}
}

/* Checks the complex numbers returned: 8 bytes in r3:r4, 16 bytes through the hidden buffer in r3. */
static void
test_complex_return(void)
{
	unsigned index;

	/* The cases that return a complex number. */
	for (index = 0;
	     index < COMPLEX_CASE_COUNT;
	     index++) {
		if (complex_cases[index].result != 'v')
			run_complex_case(&complex_cases[index]);
	}
}

/*
 * Checks the 12-byte va_list.
 *
 * Values referenced: [PPC32ABI] 6.1.3: an unsigned char gpr, an unsigned char
 * fpr, two bytes of padding, a pointer overflow_arg_area and a pointer
 * reg_save_area, with 4-byte pointers aligned to 4: the offsets are 0, 1, then
 * the pointers at 4 and 8, and the size 12.
 */
static void
test_va_list(void)
{
	/* A structure of the same members with 4-byte pointers, so that the host's pointer size does not matter. */
	struct va_list_mirror {
		unsigned char gpr;
		unsigned char fpr;
		unsigned char padding[2];
		uint32_t overflow_arg_area;
		uint32_t reg_save_area;
	};

	/* The constants of the header are the hand-derived numbers. */
	CHECK_U64(P32_VA_LIST_SIZE, 12);
	CHECK_U64(P32_VA_GPR_OFFSET, 0);
	CHECK_U64(P32_VA_FPR_OFFSET, 1);
	CHECK_U64(P32_VA_OVERFLOW_OFFSET, 4);
	CHECK_U64(P32_VA_SAVE_OFFSET, 8);

	/* A structure laid out by the rules gives the same numbers. */
	CHECK_U64(sizeof(struct va_list_mirror), P32_VA_LIST_SIZE);
	CHECK_U64(offsetof(struct va_list_mirror, gpr), P32_VA_GPR_OFFSET);
	CHECK_U64(offsetof(struct va_list_mirror, fpr), P32_VA_FPR_OFFSET);
	CHECK_U64(offsetof(struct va_list_mirror, overflow_arg_area), P32_VA_OVERFLOW_OFFSET);
	CHECK_U64(offsetof(struct va_list_mirror, reg_save_area), P32_VA_SAVE_OFFSET);
}

/* Which call the child process makes in the abort cases. */
enum abort_case {
	ABORT_CASE_VALID,
	ABORT_CASE_VOID_ARGUMENT,
	ABORT_CASE_F80_ARGUMENT,
	ABORT_CASE_F128_ARGUMENT,
	ABORT_CASE_F80_RESULT,
	ABORT_CASE_F128_RESULT,
	ABORT_CASE_BLK_WITHOUT_LAYOUT,
	ABORT_CASE_BLK_WITHOUT_ARRAY,
	ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT
};

/* Makes the call of one abort case. */
static void
make_abort_call(
	enum abort_case which)
{
	struct zc_arena arena;
	struct p32_call_layout layout;
	enum ir_type types[2];
	const struct ir_agg *aggs[2];

	/* Every case passes an int then the type under test. */
	types[0] = IR_I32;
	types[1] = IR_I32;
	aggs[0] = NULL;
	aggs[1] = NULL;
	zc_arena_init(&arena, 0);

	/* Picks the call. */
	switch (which) {
	case ABORT_CASE_VALID:
		p32_layout_call(2, types, aggs, 2, 0, IR_I32, NULL, &arena, &layout);
		break;
	case ABORT_CASE_VOID_ARGUMENT:
		types[1] = IR_VOID;
		p32_layout_call(2, types, aggs, 2, 0, IR_I32, NULL, &arena, &layout);
		break;
	case ABORT_CASE_F80_ARGUMENT:
		types[1] = IR_F80;
		p32_layout_call(2, types, aggs, 2, 0, IR_I32, NULL, &arena, &layout);
		break;
	case ABORT_CASE_F128_ARGUMENT:
		types[1] = IR_F128;
		p32_layout_call(2, types, aggs, 2, 0, IR_I32, NULL, &arena, &layout);
		break;
	case ABORT_CASE_F80_RESULT:
		p32_layout_call(2, types, aggs, 2, 0, IR_F80, NULL, &arena, &layout);
		break;
	case ABORT_CASE_F128_RESULT:
		p32_layout_call(2, types, aggs, 2, 0, IR_F128, NULL, &arena, &layout);
		break;
	case ABORT_CASE_BLK_WITHOUT_LAYOUT:
		types[1] = IR_BLK;
		p32_layout_call(2, types, aggs, 2, 0, IR_I32, NULL, &arena, &layout);
		break;
	case ABORT_CASE_BLK_WITHOUT_ARRAY:
		types[1] = IR_BLK;
		p32_layout_call(2, types, NULL, 2, 0, IR_I32, NULL, &arena, &layout);
		break;
	case ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT:
		p32_layout_call(2, types, aggs, 2, 0, IR_BLK, NULL, &arena, &layout);
		break;
	}
	zc_arena_free(&arena);
}

/* Runs one abort case in a child process and tells whether it was killed by an abort: 1 or 0. */
static int
call_aborts(
	enum abort_case which)
{
	int wait_status;
	pid_t child;
	pid_t waited;

	/* Flushes the output so that the child does not repeat it. */
	fflush(stdout);
	child = fork();
	if (child == 0) {
		/* The child makes the call with its error output thrown away, and ends normally if nothing aborts. */
		check_child_no_core();
		freopen("/dev/null", "w", stderr);
		make_abort_call(which);
		_exit(0);
	}

	/* Waits for the child and looks at how it ended. */
	waited = waitpid(child, &wait_status, 0);
	CHECK(waited == child);
	if (WIFSIGNALED(wait_status) && WTERMSIG(wait_status) == SIGABRT)
		return 1;

	/* It ended in some other way. */
	return 0;
}

/* Checks that the types and layouts the convention cannot place stop the program, and a valid call does not. */
static void
test_internal_errors(void)
{
	/* A valid call is the control: it must end normally. */
	CHECK_I64(call_aborts(ABORT_CASE_VALID), 0);

	/* long double is binary64 here, so an extended float is a mistake of the caller. */
	CHECK_I64(call_aborts(ABORT_CASE_F80_ARGUMENT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_F128_ARGUMENT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_F80_RESULT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_F128_RESULT), 1);

	/* A void argument and an aggregate with no layout are mistakes too. */
	CHECK_I64(call_aborts(ABORT_CASE_VOID_ARGUMENT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_BLK_WITHOUT_LAYOUT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_BLK_WITHOUT_ARRAY), 1);
	CHECK_I64(call_aborts(ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT), 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_layouts();
	test_null_aggregates();
	test_complex_args();
	test_complex_return();
	test_va_list();
	test_internal_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_p32_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
