/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of what the macro assembler's code does.
 *
 * vm_masm_check writes a small function for every operation of masm.h with
 * the registers it may be given, in every overlap (the result in an input's
 * register, an input twice, all the same, all apart), puts the functions in
 * a code region of its own, runs them on this machine with values at the
 * edges and at random (from a fixed seed, so every run is the same), and
 * compares what they leave with the same operations written in C.
 *
 * Each function enters through vm_masm_prologue, loads the temporaries and
 * RET from memory, does its operation, stores every virtual register and
 * leaves through vm_masm_epilogue.  The memory it works in is one block of
 * words, compared whole with what the C model expects, so a store that went
 * astray inside the block is seen too.  The functions are put one after
 * another and sealed once; when enough of them wait they are run and the
 * region is flushed for the next.
 *
 * The code is always entered through a guard, a short piece of the machine's
 * own code: it keeps the registers that a C function is to give back, puts
 * marks in them, calls the code, notes what the registers hold then and
 * gives C its own again.  So code that loses such a register is found by the
 * marks, whatever the C compiler keeps there, and the test goes on.  The
 * modes of the machine that a C function leaves as they are, the rounding of
 * doubles among them, are noted before the code and after it.  The guard is
 * the one part that names a machine's registers: a machine needs its line in
 * MASM_CHECK_NATIVE, its guard (check_write_guard), the counts of what that
 * keeps, and the bits of its modes (check_lost).  Whether RET is another
 * name of a temporary is found by running a function first.
 *
 * In the Microsoft x64 calling convention a called function may write the 32
 * bytes above its return address, its home space, which the caller is to
 * have left for it.  A compiled function seldom does, so there the code calls
 * each C function through a stub (check_write_home) that fills them first:
 * code that keeps something of its own there loses it.
 *
 * The locals of the native frame are tested with the scratch slots: a take, a
 * C function given their addresses, one given a local's address beside
 * registers' values, the loads and the drop, at counts and slots around the
 * edges of the encodings.  Another unit's code is also gone
 * on in after a take, a drop and a call that fills the scratch slots.
 *
 * The groups, by the number vm_masm_check gives when one fails, are the
 * CHECK_GROUP_ constants.  Its detail is then, in decimal digits from the
 * right: 5 of the case's number in its group's list (the constant, the
 * condition, the shift or the arguments; or CHECK_LOST and more, below), 3 of
 * the input's number, 2 each of b, a and dst (enum vm_masm_reg), and the
 * operation (enum masm_check_op).  The operations stay below 90, so that a
 * script's number holds every digit.  It is a negative errno value when the
 * functions could not be made or put, and the number of calls made when every
 * group passed: the tables here alone give that number, so it is the same on
 * every machine, and who runs the test compares it with the one it expects.
 *
 * In a build whose macro assembler writes for no machine, or for one that is
 * not the build's own, the test only says that it cannot run.
 */

#include "vm/jit/abi.h"
#include "vm/jit/masm.h"
#include "vm/jit/jit.h"
#include "base/base.h"
#include "base/os-system.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Whether the code the macro assembler writes runs on the machine this build is for. */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_SYSV && defined(__x86_64__) && !defined(_WIN32)
#define MASM_CHECK_NATIVE	1
#elif VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64 && (defined(__x86_64__) || defined(_M_X64))
#define MASM_CHECK_NATIVE	1	/* on any system: the convention is the compiler's to follow (VM_JIT_ABI) */
#elif VM_MASM_ARCH == VM_MASM_ARCH_ARM64 && defined(__aarch64__)
#define MASM_CHECK_NATIVE	1
#elif VM_MASM_ARCH == VM_MASM_ARCH_RISCV64 && defined(__riscv) && __riscv_xlen == 64
#define MASM_CHECK_NATIVE	1
#else
#define MASM_CHECK_NATIVE	0
#endif

#if MASM_CHECK_NATIVE

/* The groups, in the order they run: what vm_masm_check gives when one fails. */
#define CHECK_GROUP_MOVES	1	/* the entry and the exit's status, the moves and the constants */
#define CHECK_GROUP_REGISTERS	2	/* the operations on two registers */
#define CHECK_GROUP_CONSTANTS	3	/* the operations on a register and a constant, or on one register */
#define CHECK_GROUP_OVERFLOWS	4	/* the operations that branch on an overflow */
#define CHECK_GROUP_BRANCHES	5	/* the comparisons, the jumps, and labels bound before and after */
#define CHECK_GROUP_REMAINDER	6
#define CHECK_GROUP_MEMORY	7	/* the loads and the stores */
#define CHECK_GROUP_CALLS	8	/* the scratch slots and the C calls */
#define CHECK_GROUP_NESTED	9	/* machine code called from machine code: the registers the exit gives back */

#define CHECK_GROUP_DOUBLES	10	/* the operations on doubles and singles */

/* The words of the block the functions work in, and where in it REGS and CONSTS point. */
#define CHECK_WORDS		128U
#define CHECK_REGISTERS		48U
#define CHECK_CONSTS		80U

/* The word the loads and stores with any base reach, and the word nested machine code stores in. */
#define CHECK_TARGET		24U
#define CHECK_SPARE		28U

/*
 * The words from REGS: what each of T0 to T5 and RET holds before the
 * operation, each virtual register after it, which way a branch went, the
 * scratch slots at the end, and the double registers.
 */
#define CHECK_IN		0U
#define CHECK_OUT		8U
#define CHECK_FLAG		(CHECK_OUT + (unsigned)VM_MASM_REG_COUNT)
#define CHECK_SLOTS		(CHECK_FLAG + 1U)
#define CHECK_OUT_END		(CHECK_SLOTS + VM_MASM_SCRATCH_SLOTS)
#define CHECK_OUT_DOUBLES	CHECK_OUT_END

/* The numbers of the functions the code calls, and how many numbers there are (0 is none's). */
#define CHECK_CALLEE		1U
#define CHECK_NEGATIVE_CALLEE	2U
#define CHECK_INNER		3U
#define CHECK_AFTER_CALLEE	4U
#define CHECK_ENTER_CALLEE	5U
#define CHECK_MIXED_CALLEE	6U
#define CHECK_CALLEES		7U

/* The last slot's place in the list of a locals' case. */
#define CHECK_FRAME_LAST	UINT32_MAX

/* The constant table's entries that are doubles: a near one and one past a small displacement. */
#define CHECK_CONST_DOUBLE	4U
#define CHECK_CONST_DOUBLE_FAR	21U

/* What the functions give: the status of most, the constants they store, and the C functions' results. */
#define CHECK_STATUS		7
#define CHECK_STORED32		(-2134835218)
#define CHECK_STORED8		0xa5U
#define CHECK_NOT_TAKEN		1
#define CHECK_TAKEN		2
#define CHECK_MARK		0x5107
#define CHECK_STATUS_WRONG	8
#define CHECK_RESULT		UINT64_C(0xc0de0123fedc4567)
#define CHECK_WRITTEN		UINT64_C(0x5afe000000000000)
#define CHECK_NEGATIVE		(-5)

/* The functions that wait to be run, and the limits of one's code and of its labels' test. */
#define CHECK_CASES		256U
#define CHECK_UNIT_MAX		((size_t)16U * 1024U)
#define CHECK_LABELS		20U

/*
 * The entries of the constant table of its own that the far doubles use: past
 * what one instruction's displacement reaches on every machine (the loads'
 * offsets of 12 bits, signed or scaled by 8).
 */
#define CHECK_FAR_CONSTS	4100U

/* The padding a far branch's target may be past, in words of one add, above which the label is marked far. */
#define CHECK_PAD_SHORT		50U
#define CHECK_PAD_LONG		1300U

/* The random constants of 64 bits the moves are tried with. */
#define CHECK_WIDE_RANDOM	64U

/* The word at CHECK_SPARE, from REGS: in the block and no word the function writes at its end. */
#define CHECK_SPARE_DISP	(((int32_t)CHECK_SPARE - (int32_t)CHECK_REGISTERS) * 8)

/* The alignment the functions are put at, and the time the region is given (any but 0, which is not known). */
#define CHECK_ALIGN		16U
#define CHECK_NOW		1U

/* The sources a call's argument may have: each virtual register, three constants and the scratch slots. */
#define CHECK_SOURCE_IMM	((unsigned)VM_MASM_REG_COUNT)
#define CHECK_SOURCE_SLOT	(CHECK_SOURCE_IMM + 3U)
#define CHECK_SOURCES		(CHECK_SOURCE_SLOT + VM_MASM_SCRATCH_SLOTS)

/* How far a scratch slot may be from the frame of the C function it is given to. */
#define CHECK_STACK_NEAR	((uintptr_t)1U << 20)

/* The entries of a table. */
#define CHECK_COUNT(table)	((unsigned)(sizeof(table) / sizeof((table)[0])))

/*
 * What the guard keeps: the registers a C function gives back, without the
 * stack pointer and with it as the last, and the machine's modes it leaves as
 * they are.  Its words are the callers' values, the marks, what the registers
 * held after the code, and the modes before and after it.
 */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_SYSV
#define CHECK_KEPT		6U
#define CHECK_MODES		3U
#elif VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
#define CHECK_KEPT		28U	/* 8 general registers, and xmm6 to xmm15 of 2 words each */
#define CHECK_MODES		3U
#define CHECK_KEPT_GENERAL	8U	/* the words of the general registers, which come first */
#define CHECK_KEPT_XMM		6U	/* the first of the xmm registers among them */
#define CHECK_XMM_COUNT		10U
#elif VM_MASM_ARCH == VM_MASM_ARCH_ARM64
#define CHECK_KEPT		19U	/* x19 to x29 and d8 to d15 */
#define CHECK_MODES		1U
#define CHECK_KEPT_X		11U	/* the x registers among them, which come first */
#endif
#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64
#define CHECK_KEPT		26U
#define CHECK_MODES		1U
#endif
#define CHECK_KEPT_ALL		(CHECK_KEPT + 1U)
#define CHECK_KEPT_MARKS	CHECK_KEPT_ALL
#define CHECK_KEPT_SEEN		(2U * CHECK_KEPT_ALL)
#define CHECK_KEPT_MODES	(3U * CHECK_KEPT_ALL)
#define CHECK_KEPT_MODES_SEEN	(CHECK_KEPT_MODES + CHECK_MODES)
#define CHECK_KEPT_WORDS	(CHECK_KEPT_MODES_SEEN + CHECK_MODES)
#define CHECK_KEPT_MARK		UINT64_C(0x6b65707400000001)

#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
/* The words of the home space a caller leaves a called function, and what the stubs fill them with. */
#define CHECK_HOME_WORDS	4U
#define CHECK_HOME_MARK		UINT64_C(0x686f6d65686f6d65)
#endif

/*
 * The case's number in the detail when a register or a mode was not given
 * back: this and its place in the guard's list, where the modes come after the
 * registers; and the place that says none was lost.
 */
#define CHECK_LOST		90000U
#define CHECK_LOST_NONE		(CHECK_KEPT_ALL + CHECK_MODES)

/* The bits of a double: the sign's, and a positive infinity's (a NaN has more below the sign). */
#define CHECK_SIGN_BIT		(UINT64_C(1) << 63)
#define CHECK_INFINITY		UINT64_C(0x7ff0000000000000)

/* The same of a single, and the NaN an operation on singles is given as when it gives one. */
#define CHECK_SINGLE_SIGN_BIT	0x80000000U
#define CHECK_SINGLE_INFINITY	0x7f800000U
#define CHECK_SINGLE_NAN	0x7fc00000

/* The kinds of an operation on singles: the four of enum vm_masm_arithmetic, and the square root. */
#define CHECK_SINGLE_SQRT	((unsigned)VM_MASM_ARITHMETIC_COUNT)
#define CHECK_SINGLE_KINDS	(CHECK_SINGLE_SQRT + 1U)

/* The kinds of a conversion, from the double or single in fa or the register a to fdst, or to the register dst. */
#define CHECK_CONVERT_PROMOTE	0	/* a single to a double */
#define CHECK_CONVERT_DEMOTE	1	/* a double to a single */
#define CHECK_CONVERT_FROM_I64	2	/* an int64 to a double */
#define CHECK_CONVERT_FROM_I64_SINGLE	3	/* an int64 to a single */
#define CHECK_CONVERT_TO_I64	4	/* a double in int64's range to an int64 */
#define CHECK_CONVERT_KINDS	5U

/* The largest double below 2 to the 63, and 2 to the 63. */
#define CHECK_INT64_DOUBLE_MAX	9223372036854774784.0
#define CHECK_INT64_DOUBLE_END	9223372036854775808.0

/* The operations, in runs that the code and the model treat alike. */
enum masm_check_op {
	/* One result in dst, from b and a constant alone (check_result). */
	CHECK_MOV,
	CHECK_MOV_IMM,
	CHECK_MOV_IMM32,
	CHECK_ADD,
	CHECK_SUB,
	CHECK_AND,
	CHECK_OR,
	CHECK_XOR,
	CHECK_ADD32,
	CHECK_SUB32,
	CHECK_AND32,
	CHECK_OR32,
	CHECK_XOR32,
	CHECK_SHL32,
	CHECK_SHR32,
	CHECK_SAR32,
	CHECK_MUL32,
	CHECK_MUL,
	CHECK_SHL,
	CHECK_SHR,
	CHECK_SAR,
	CHECK_ROTR32,
	CHECK_ROTR,
	CHECK_ADDI,
	CHECK_ANDI,
	CHECK_ORI,
	CHECK_XORI,
	CHECK_SHLI,
	CHECK_SHRI,
	CHECK_SARI,
	CHECK_NOT32,
	CHECK_ZEXT32,
	CHECK_SEXT32,

	/* The ones that branch to a label: the flag's word says whether they did. */
	CHECK_ADD32_OVF,
	CHECK_SUB32_OVF,
	CHECK_ADD32I_OVF,
	CHECK_BRANCH,
	CHECK_BRANCH32,
	CHECK_BRANCH_IMM,
	CHECK_BRANCH32_IMM,
	CHECK_CALL_INT,		/* a C call of an int function, whose result is compared */

	/* Those on their own. */
	CHECK_REMAINDER,
	CHECK_DIVIDE,		/* a division, whose kind and width are the constant */
	CHECK_LOOP_BRANCH,	/* a conditional branch back */
	CHECK_LOOP_JUMP,	/* a jump back, left by a branch forward */
	CHECK_MANY_LABELS,	/* more labels and waiting places than the first tables hold */
	CHECK_FAR_BRANCH,	/* a conditional branch over padding, forward or back */
	CHECK_FAR_OVERFLOW,	/* an overflow's branch over it */
	CHECK_FAR_JUMP,		/* a jump over it */

	/* The memory. */
	CHECK_LOAD64,
	CHECK_LOAD32U,
	CHECK_LOAD32S,
	CHECK_LOAD8U,
	CHECK_STORE64,
	CHECK_STORE32,
	CHECK_STORE8,
	CHECK_STORE32_IMM,
	CHECK_STORE8_IMM,
	CHECK_LOAD64_INDEX,
	CHECK_STORE64_INDEX,

	/* The native frame. */
	CHECK_SCRATCH,
	CHECK_CALL,
	CHECK_NESTED,
	CHECK_EXIT,		/* a jump to the exit with a status of its own */
	CHECK_FIND_RESULT,	/* a constant to RET, to see which temporary it is */
	CHECK_PLACES,		/* a function of two places the entry may go to */
	CHECK_ENTER_UNIT,	/* machine code that goes on in other machine code (vm_masm_enter_unit) */
	CHECK_FRAME,		/* the locals of the native frame, with the scratch slots */

	/* The doubles. */
	CHECK_FMOV_FROM,
	CHECK_FMOV_TO,
	CHECK_FADD,
	CHECK_FSUB,
	CHECK_FMUL,
	CHECK_FDIV,
	CHECK_FSQRT,
	CHECK_FNEG,
	CHECK_FCVT_FROM_I32,
	CHECK_FCVT_TO_I32,
	CHECK_FLOAD_CONST,
	CHECK_FBRANCH,
	CHECK_FMEMORY,		/* a double loaded and stored */
	CHECK_F32,		/* an operation on singles, whose kind is the constant */
	CHECK_FBRANCH32,	/* fbranch32 */
	CHECK_CONVERT		/* a conversion, whose kind is the constant */
};

/*
 * One function of the test: the operation, its operands and where its code
 * was put.  It lives until the functions that wait are run.
 */
struct masm_check_case {
	enum masm_check_op op;
	enum vm_masm_reg dst;	/* the result, or the register a store writes */
	enum vm_masm_reg a;	/* the first input, or the base */
	enum vm_masm_reg b;	/* the second input, or the index */
	enum vm_masm_cond cond;
	enum vm_masm_fcond fcond;
	enum vm_masm_freg fdst;	/* the double the operation gives */
	enum vm_masm_freg fa;	/* its first input */
	enum vm_masm_freg fb;	/* its second */
	unsigned shift;		/* an index's shift, a scratch slot, or the count of a call's arguments */
	int64_t value;		/* a constant, a displacement, the entry's place, a padding, or a call's sources as digits of CHECK_SOURCES */
	int32_t stored;		/* the constant a store writes */
	uint32_t entry;		/* the far constant table's entry a double is loaded from, else 0 */
	int far_call;		/* whether its calls are put in a register: the assembler is given no range */
	uint32_t number;	/* the detail's last digits */
	uint32_t inputs;	/* how many times it is run */
	void *place;		/* its code, whose first byte is the entry */
	size_t body;		/* the offset the entry goes to */
};

/* The state of a test: its region, the functions that wait, and the memory and the model of the one that runs. */
struct masm_check {
	struct vm_jit_region region;
	struct vm_jit_region guard_region;	/* the guard's and the stubs', which no flush empties */
	void *guard;				/* the guard's code */
	uint64_t kept[CHECK_KEPT_WORDS];	/* the guard's words */
	struct masm_check_case cases[CHECK_CASES];
	unsigned count;
	enum vm_masm_reg result_home;		/* the temporary RET is another name of, or RET */
	uint64_t random;			/* the generator's state, never 0 */
	int64_t runs;
	int64_t detail;
	uint64_t values[VM_MASM_REG_COUNT];	/* the model of the registers, each at check_home's place */
	uint64_t doubles[VM_MASM_FREG_COUNT];	/* the model of the double registers, as their bits */
	uint64_t words[CHECK_WORDS];		/* the memory the code works in */
	uint64_t expected[CHECK_WORDS];		/* what is to be in it afterwards */
	void *inner;				/* the nested machine code, and its offset after the entry */
	size_t inner_body;
	uint64_t *far_consts;			/* the constant table of CHECK_FAR_CONSTS entries of its own */
};

/* What the C function the code calls saw. */
struct masm_check_seen {
	unsigned slots;				/* bit i: argument i is a scratch slot's address (set before the call) */
	uint64_t arguments[VM_MASM_ARGS_MAX];
	uint64_t contents[VM_MASM_ARGS_MAX];	/* the word at a slot's address, before the function writes there */
	uint64_t mixed[VM_MASM_ARGS_MAX];	/* what a call of a local's address beside registers' values was given */
	uint64_t after;				/* a scratch slot's address once the locals are given back */
	uint64_t enter_registers;		/* what a unit's code is to be given before it goes on: */
	uint64_t enter_consts;			/* REGS, CONSTS */
	uint64_t enter_target;			/* and the code */
};

/*
 * A C function the code calls, in the member of its own type: the assignment
 * checks its calling convention, which a cast would hide.  Its address is read
 * through any, which C never calls.
 */
union check_function {
	vm_jit_function any;
	uint64_t (VM_JIT_ABI *callee)(uint64_t first, uint64_t second, uint64_t third, uint64_t fourth);
	int (VM_JIT_ABI *callee_negative)(void);
	void (VM_JIT_ABI *frame_after)(uint64_t address);
	uint64_t (VM_JIT_ABI *enter_target)(uint64_t *slots);
	void (VM_JIT_ABI *mixed_callee)(uint64_t *local, uint64_t first, uint64_t second, uint64_t third);
};

/* The guard: a unit's four arguments and its code.  The macro assembler's operations by their operands. */
typedef int (VM_JIT_ABI *check_guard)(void *run, uint64_t *registers, const uint64_t *consts, const void *target, wb_os_function code);
typedef void (*check_three)(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
typedef void (*check_two)(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a);
typedef void (*check_constant)(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, int32_t value);
typedef void (*check_shift)(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, unsigned count);
typedef void (*check_load)(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg base, int32_t disp);
typedef void (*check_double)(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);

/* The operations on two registers, from CHECK_ADD to CHECK_ROTR. */
static const check_three check_threes[] = {
	vm_masm_add,
	vm_masm_sub,
	vm_masm_and,
	vm_masm_or,
	vm_masm_xor,
	vm_masm_add32,
	vm_masm_sub32,
	vm_masm_and32,
	vm_masm_or32,
	vm_masm_xor32,
	vm_masm_shl32,
	vm_masm_shr32,
	vm_masm_sar32,
	vm_masm_mul32,
	vm_masm_mul,
	vm_masm_shl,
	vm_masm_shr,
	vm_masm_sar,
	vm_masm_rotr32,
	vm_masm_rotr
};

/* The operations on a register and a constant, from CHECK_ADDI to CHECK_XORI. */
static const check_constant check_constants[] = {
	vm_masm_addi,
	vm_masm_andi,
	vm_masm_ori,
	vm_masm_xori
};

/* The shifts by a constant, from CHECK_SHLI to CHECK_SARI. */
static const check_shift check_shifts[] = {
	vm_masm_shli,
	vm_masm_shri,
	vm_masm_sari
};

/* The operations on one register, from CHECK_NOT32 to CHECK_SEXT32. */
static const check_two check_twos[] = {
	vm_masm_not32,
	vm_masm_zext32,
	vm_masm_sext32
};

/* The loads and the stores of a register, from CHECK_LOAD64 to CHECK_STORE8. */
static const check_load check_loads[] = {
	vm_masm_load64,
	vm_masm_load32u,
	vm_masm_load32s,
	vm_masm_load8u,
	vm_masm_store64,
	vm_masm_store32,
	vm_masm_store8
};

/* The arithmetic of doubles, from CHECK_FADD to CHECK_FDIV. */
static const check_double check_doubles_of[] = {
	vm_masm_fadd,
	vm_masm_fsub,
	vm_masm_fmul,
	vm_masm_fdiv
};

/* The bytes each operation on memory reaches, from CHECK_LOAD64 to CHECK_STORE64_INDEX. */
static const unsigned char check_sizes[] = { 8U, 4U, 4U, 1U, 8U, 4U, 1U, 4U, 1U, 8U, 8U };

/* The values at the edges: small, at the ends of 31, 32 and 64 bits, shift counts, and int32 values with their tag. */
static const uint64_t check_edges[] = {
	UINT64_C(0),
	UINT64_C(1),
	UINT64_C(5),
	UINT64_C(31),
	UINT64_C(32),
	UINT64_C(33),
	UINT64_C(63),
	UINT64_C(64),
	UINT64_C(0x7fffffff),
	UINT64_C(0x80000000),
	UINT64_C(0xffffffff),
	UINT64_C(0x100000000),
	UINT64_C(0xffffffff80000000),
	UINT64_C(0xffffffff7fffffff),
	UINT64_C(0x7fffffffffffffff),
	UINT64_C(0x8000000000000000),
	UINT64_C(0xffffffffffffffff),
	UINT64_C(0xfffe000000000000),
	UINT64_C(0xfffe000000000001),
	UINT64_C(0xfffe00007fffffff),
	UINT64_C(0xfffe000080000000),
	UINT64_C(0xfffe0000ffffffff),
	UINT64_C(0x123456789abcdef0),
	UINT64_C(0xdeadbeefcafef00d)
};

/* The constants of 32 bits: the ends of 8, 12 and 16 bits, where machines change their encodings, and of 32. */
static const int32_t check_immediates[] = {
	0,
	1,
	-1,
	127,
	128,
	-128,
	-129,
	255,
	256,
	2047,
	2048,
	-2048,
	-2049,
	4095,
	4096,
	-4095,
	-4096,
	65535,
	65536,
	-200000,
	0x12345678,
	INT32_MAX,
	INT32_MIN
};

/* The counts of the shifts by a constant. */
static const unsigned char check_counts[] = { 0U, 1U, 3U, 31U, 32U, 33U, 48U, 63U };

/* The displacements of the loads and stores: the ends of 8, 9, 12 and 15 bits, scaled and not, and of 32. */
static const int32_t check_displacements[] = {
	0,
	1,
	4,
	8,
	-1,
	-8,
	120,
	127,
	128,
	-128,
	-129,
	-136,
	255,
	256,
	-256,
	-257,
	2047,
	2048,
	-2048,
	-2049,
	4095,
	4096,
	16380,
	16384,
	32760,
	32768,
	0x12345678,
	INT32_MAX,
	INT32_MIN
#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64
	/* The ends riscv64 takes, next to those it refuses (check_displacement_taken). */
	, 2040,
	-2056,
	4088,
	INT32_MAX - 7
#endif
};

/* The displacements of the indexed forms. */
static const int32_t check_index_displacements[] = {
	0,
	16,
	-4,
	4096
#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64
	, -8
#endif
};

/*
 * The displacements of the indexed forms past one instruction's: the ends of
 * 12 bits signed and unsigned-scaled by 4 and by 8, and of 32 bits.
 */
static const int32_t check_index_far_displacements[] = {
	2047,
	2048,
	-2048,
	-2049,
	4095,
	16380,
	16384,
	32760,
	32768,
	INT32_MAX,
	INT32_MIN
#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64
	, 2040,
	-2056,
	4088,
	INT32_MAX - 7
#endif
};

/*
 * The constants of 64 bits at the edges of the parts a machine may build them
 * from: 12 bits signed, 16 bits all 0 or all 1, and 32 bits.
 */
static const uint64_t check_wide[] = {
	UINT64_C(0x7ff),
	UINT64_C(0x800),
	UINT64_C(0xfff),
	UINT64_C(0x1000),
	UINT64_C(0x7ffff7ff),
	UINT64_C(0x7ffff800),
	UINT64_C(0xffffffff80000800),
	UINT64_C(0xfffffffffffff800),
	UINT64_C(0xfffffffffffff7ff),
	UINT64_C(0x00000000ffff0000),
	UINT64_C(0x0000ffff00000000),
	UINT64_C(0xffff000000000000),
	UINT64_C(0x000000000000ffff),
	UINT64_C(0xffffffffffff0000),
	UINT64_C(0x0000ffff0000ffff),
	UINT64_C(0xffff0000ffff0000),
	UINT64_C(0x0800080008000800),
	UINT64_C(0x7ff7ff7ff7ff7ff7),
	UINT64_C(0x8000000000000001),
	UINT64_C(0x7ffffffffffff800)
};

/* The entries of the far constant table that the far calls and the far doubles use. */
static const uint32_t check_far_entries[] = { 255U, 256U, 511U, 512U, 4095U, 4096U, 4097U };

/* The statuses of the exit's test. */
static const int32_t check_statuses[] = { 0, 1, -1, INT32_MAX, INT32_MIN };

/* The constants a call's argument may be: a C integer of 32 bits below 0, a small one, and one of 64 bits. */
static const int64_t check_arguments[] = { -5, 7, INT64_C(0x123456789abcdef0) };

/*
 * The counts of slots a case takes (odd ones too, whose bytes are rounded up
 * to 16), at the edges of the offsets' encodings and at the most; and the
 * slots it puts its value in, where the count holds them.
 */
static const uint32_t check_frame_counts[] = {
	0U, 1U, 2U, 3U, 13U, 14U, 15U, 16U, 17U, 31U, 33U, VM_MASM_LOCALS_MAX - 1U, VM_MASM_LOCALS_MAX
};
static const uint32_t check_frame_places[] = { 0U, 13U, 14U, CHECK_FRAME_LAST };

/* The registers' values a call takes beside a local's address. */
static const uint64_t check_mixed_words[VM_MASM_ARGS_MAX - 1U] = {
	UINT64_C(0x1111222233334444), UINT64_C(0x5555666677778888), UINT64_C(0x9999aaaabbbbcccc)
};

/* The doubles at the edges, as their bits. */
static const uint64_t check_double_edges[] = {
	UINT64_C(0x0000000000000000),	/* 0 */
	UINT64_C(0x8000000000000000),	/* -0 */
	UINT64_C(0x3ff0000000000000),	/* 1 */
	UINT64_C(0xbff0000000000000),	/* -1 */
	UINT64_C(0x3fe0000000000000),	/* 0.5 */
	UINT64_C(0xbff8000000000000),	/* -1.5 */
	UINT64_C(0x41dfffffffc00000),	/* 2147483647 */
	UINT64_C(0x41dfffffffe00000),	/* 2147483647.5 */
	UINT64_C(0x41e0000000000000),	/* 2147483648 */
	UINT64_C(0xc1e0000000000000),	/* -2147483648 */
	UINT64_C(0xc1e0000000200000),	/* -2147483649 */
	UINT64_C(0x4340000000000000),	/* 2 to the 53 */
	UINT64_C(0x7e37e43c8800759c),	/* 1e300 */
	UINT64_C(0x7fefffffffffffff),	/* the largest */
	UINT64_C(0x0010000000000000),	/* the smallest normal one */
	UINT64_C(0x0000000000000001),	/* the smallest */
	UINT64_C(0x7ff0000000000000),	/* the infinities */
	UINT64_C(0xfff0000000000000),
	UINT64_C(0x7ff8000000000000),	/* quiet NaNs */
	UINT64_C(0x7ff8000000000123),
	UINT64_C(0xfff8000000000000)
};

/* The singles at the edges, as their bits. */
static const uint32_t check_float_edges[] = {
	0x00000000U,	/* 0 */
	0x80000000U,	/* -0 */
	0x3f800000U,	/* 1 */
	0xbf800000U,	/* -1 */
	0x3f000000U,	/* 0.5 */
	0x3fc00000U,	/* 1.5 */
	0x4b000000U,	/* 2 to the 23 */
	0x4b7fffffU,	/* 2 to the 24, less 1 */
	0x4f000000U,	/* 2 to the 31 */
	0x7f7fffffU,	/* the largest */
	0x00800000U,	/* the smallest normal one */
	0x00000001U,	/* the smallest */
	0x7f800000U,	/* the infinities */
	0xff800000U,
	0x7fc00000U,	/* a quiet NaN */
	0x7fa00000U,	/* a signaling one */
	0x7fc00123U	/* one with a payload */
};

/*
 * What the C function the code calls saw last.  The function has only the
 * arguments under test, so it leaves them here; the test runs in one thread
 * at a time (the tools' self-test).
 */
static struct masm_check_seen check_seen;

#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
/*
 * The stub before each C function the code calls, by the function's number,
 * or 0 until it is put.  It is of the test that runs, one at a time as above.
 */
static uint64_t check_homes[CHECK_CALLEES];
#endif

static int check_put_guard(struct masm_check *check);
static void check_write_guard(struct vm_masm *m, uint64_t *words);
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
static void check_write_words(struct vm_masm *m, const uint64_t *words);
static void check_write_kept(struct vm_masm *m, int load, unsigned first);
static void check_write_stack(struct vm_masm *m, int load, unsigned word);
static void check_write_modes(struct vm_masm *m, unsigned first);
static int check_put_homes(struct masm_check *check);
static void check_write_home(struct vm_masm *m, uint64_t function);
#endif
#if VM_MASM_ARCH == VM_MASM_ARCH_ARM64
static void check_write_address(struct vm_masm *m, const uint64_t *words);
static void check_write_kept(struct vm_masm *m, int load, unsigned first);
#endif
#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64
static void check_write_i_type(struct vm_masm *m, uint32_t opcode, unsigned rd, unsigned base, int32_t offset);
static void check_write_s_type(struct vm_masm *m, uint32_t opcode, unsigned rs, unsigned base, int32_t offset);
#endif
static int check_find_result(struct masm_check *check);
static int check_moves(struct masm_check *check);
static int check_wide_moves(struct masm_check *check);
static int check_registers(struct masm_check *check);
static int check_with_constants(struct masm_check *check);
static int check_overflows(struct masm_check *check);
static int check_branches(struct masm_check *check);
static int check_far_branches(struct masm_check *check);
static int check_remainder(struct masm_check *check);
static int check_memory(struct masm_check *check);
static int check_memory_indexed(struct masm_check *check);
static int check_memory_indexed_far(struct masm_check *check);
static int check_store_constants(struct masm_check *check);
static int check_calls(struct masm_check *check);
static int check_nested(struct masm_check *check);
static int check_frames(struct masm_check *check);
static int check_doubles(struct masm_check *check);
static int check_double_moves(struct masm_check *check);
static int check_far_doubles(struct masm_check *check);
static int check_double_comparisons(struct masm_check *check, enum masm_check_op op);
static int check_double_memory(struct masm_check *check);
static int check_singles(struct masm_check *check);
static int check_conversions(struct masm_check *check);
static int check_displacement_fits(enum masm_check_op op, enum vm_masm_reg base, int32_t disp);
static int check_displacement_taken(enum masm_check_op op, int32_t disp);
static void check_case_init(struct masm_check_case *c, enum masm_check_op op, uint32_t inputs);
static int check_add(struct masm_check *check, struct masm_check_case *c);
static int check_put(struct masm_check *check, struct masm_check_case *c);
static int check_put_inner(struct masm_check *check);
static int check_place(struct masm_check *check, struct vm_jit_region *region, struct vm_masm *m, int unit, void **place);
static void check_callees(const struct masm_check *check, uint64_t *addresses);
static uint64_t check_address(uint32_t number);
static void check_reach(struct vm_masm *m, const struct vm_jit_region *region);
static int check_enter_unit(struct masm_check *check);
static void check_write_inputs(struct vm_masm *m);
static void check_write_operation(struct masm_check *check, struct vm_masm *m, struct masm_check_case *c, vm_masm_label exit);
static void check_write_places(struct vm_masm *m, struct masm_check_case *c);
static void check_write_branching(struct vm_masm *m, const struct masm_check_case *c);
static void check_write_control(struct vm_masm *m, const struct masm_check_case *c);
static void check_write_far(struct vm_masm *m, const struct masm_check_case *c);
static void check_write_memory(struct vm_masm *m, const struct masm_check_case *c);
static void check_write_call(struct vm_masm *m, const struct masm_check_case *c);
static void check_write_frame(struct vm_masm *m, const struct masm_check_case *c);
static void check_write_spare(struct vm_masm *m, enum vm_masm_reg reg, unsigned word);
static uint32_t check_frame_other(const struct masm_check_case *c);
static void check_write_nested(struct masm_check *check, struct vm_masm *m);
static void check_write_double(struct vm_masm *m, const struct masm_check_case *c);
static void check_write_single(struct vm_masm *m, const struct masm_check_case *c);
static void check_write_single_result(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_freg src);
static void check_write_convert(struct vm_masm *m, const struct masm_check_case *c);
static int32_t check_double_disp(enum vm_masm_freg reg);
static void check_write_comparison(struct vm_masm *m, const struct masm_check_case *c);
static int check_run_all(struct masm_check *check);
static int check_run(struct masm_check *check, const struct masm_check_case *c, uint32_t input);
PORTABLE_NO_SANITIZE_FUNCTION static int check_enter(struct masm_check *check, const struct masm_check_case *c);
static unsigned check_lost(const struct masm_check *check);
static uint64_t *check_table(struct masm_check *check, const struct masm_check_case *c);
static void check_set_inputs(struct masm_check *check, const struct masm_check_case *c, uint32_t input);
static void check_set_address(struct masm_check *check, const struct masm_check_case *c, uint32_t input);
static void check_set_doubles(struct masm_check *check, const struct masm_check_case *c, uint32_t input);
static void check_set_division(struct masm_check *check, const struct masm_check_case *c, uint32_t input);
static uint32_t check_model(struct masm_check *check, const struct masm_check_case *c);
static uint32_t check_model_branching(struct masm_check *check, const struct masm_check_case *c);
static uint32_t check_model_far(struct masm_check *check, const struct masm_check_case *c);
static void check_model_memory(struct masm_check *check, const struct masm_check_case *c);
static uint32_t check_model_call(struct masm_check *check, const struct masm_check_case *c);
static uint32_t check_model_frame(struct masm_check *check, const struct masm_check_case *c);
static int check_seen_frame(struct masm_check *check, const struct masm_check_case *c);
static void check_model_double(struct masm_check *check, const struct masm_check_case *c);
static double check_arithmetic(enum masm_check_op op, double a, double b);
static uint32_t check_single(const struct masm_check_case *c, uint32_t a, uint32_t b);
static float check_float_of(uint32_t bits);
static uint32_t check_single_bits(float value);
static void check_model_convert(struct masm_check *check, const struct masm_check_case *c);
static int check_seen_arguments(struct masm_check *check, const struct masm_check_case *c);
static uint64_t check_result(const struct masm_check_case *c, uint64_t a, uint64_t b);
static uint64_t check_quotient(const struct masm_check_case *c, uint64_t a, uint64_t b);
static int check_condition(enum vm_masm_cond cond, uint64_t a, uint64_t b);
static int check_fcondition(enum vm_masm_fcond cond, uint64_t a, uint64_t b);
static int check_is_nan(uint64_t bits);
static double check_double_of(uint64_t bits);
static uint64_t check_double_bits(double value);
static uint64_t check_extend(uint64_t value);
static unsigned check_source(const struct masm_check_case *c, unsigned argument);
static enum vm_masm_reg check_home(const struct masm_check *check, enum vm_masm_reg reg);
static uint64_t check_get(const struct masm_check *check, enum vm_masm_reg reg);
static void check_set(struct masm_check *check, enum vm_masm_reg reg, uint64_t value);
static int check_is_free(enum vm_masm_reg reg);
static uint64_t check_random(struct masm_check *check);
static uint64_t check_pick(struct masm_check *check);
static uint64_t check_pick_double(struct masm_check *check);
static int check_fail_error(struct masm_check *check, int error);
static int check_fail_case(struct masm_check *check, const struct masm_check_case *c, uint32_t input);
static int check_fail_lost(struct masm_check *check, const struct masm_check_case *c, uint32_t input, unsigned lost);
static uint64_t VM_JIT_ABI check_callee(uint64_t first, uint64_t second, uint64_t third, uint64_t fourth);
static int VM_JIT_ABI check_callee_negative(void);
static void VM_JIT_ABI check_frame_after(uint64_t address);
static uint64_t VM_JIT_ABI check_enter_target(uint64_t *slots);
static void VM_JIT_ABI check_mixed_callee(uint64_t *local, uint64_t first, uint64_t second, uint64_t third);

#endif

/*
 * Runs the macro assembler's code on this machine and compares what it does
 * with C.
 *
 * Gives 0 when every group passed (detail: the calls made); the number of the
 * first group that failed (detail: the case, or a negative errno value, as
 * the head of this file says); or ENOTSUP, which the groups' numbers stay
 * below on every system, in a build whose macro assembler's code does not run
 * on it.  detail may be NULL.
 */
int
vm_masm_check(
	int64_t *detail)
{
#if MASM_CHECK_NATIVE
	struct masm_check *check;
	size_t chunk;
	int group;
	int failed;

	/* The test's state, with its generator's seed. */
	check = calloc(1, sizeof(*check));
	if (check == NULL) {
		if (detail != NULL)
			*detail = -(int64_t)ENOMEM;

		return CHECK_GROUP_MOVES;
	}
	check->random = UINT64_C(0x9e3779b97f4a7c15);
	check->result_home = VM_MASM_RET;

	/* The far constant table, outside the block the functions write. */
	check->far_consts = calloc(CHECK_FAR_CONSTS, sizeof(*check->far_consts));
	if (check->far_consts == NULL) {
		free(check);
		if (detail != NULL)
			*detail = -(int64_t)ENOMEM;

		return CHECK_GROUP_MOVES;
	}

	/* Two regions of one chunk of its own, not yet reserved. */
	chunk = (size_t)VM_JIT_CHUNK_PAGES * wb_os_code_page_size();
	vm_jit_region_init(&check->region, chunk, 1U, VM_JIT_FAIL_NONE);
	vm_jit_region_init(&check->guard_region, chunk, 1U, VM_JIT_FAIL_NONE);

	/* The guard and which temporary RET is, then each group until one fails. */
	group = CHECK_GROUP_MOVES;
	failed = check_put_guard(check);
	if (failed == 0)
		failed = check_find_result(check);
	if (failed == 0)
		failed = check_moves(check);
	if (failed == 0)
		failed = check_wide_moves(check);
	if (failed == 0) {
		group = CHECK_GROUP_REGISTERS;
		failed = check_registers(check);
	}
	if (failed == 0) {
		group = CHECK_GROUP_CONSTANTS;
		failed = check_with_constants(check);
	}
	if (failed == 0) {
		group = CHECK_GROUP_OVERFLOWS;
		failed = check_overflows(check);
	}
	if (failed == 0) {
		group = CHECK_GROUP_BRANCHES;
		failed = check_branches(check);
	}
	if (failed == 0)
		failed = check_far_branches(check);
	if (failed == 0) {
		group = CHECK_GROUP_REMAINDER;
		failed = check_remainder(check);
	}
	if (failed == 0) {
		group = CHECK_GROUP_MEMORY;
		failed = check_memory(check);
	}
	if (failed == 0)
		failed = check_memory_indexed(check);
	if (failed == 0)
		failed = check_memory_indexed_far(check);
	if (failed == 0)
		failed = check_store_constants(check);
	if (failed == 0) {
		group = CHECK_GROUP_CALLS;
		failed = check_calls(check);
	}
	if (failed == 0)
		failed = check_frames(check);
	if (failed == 0) {
		group = CHECK_GROUP_NESTED;
		failed = check_nested(check);
	}
	if (failed == 0)
		failed = check_enter_unit(check);
	if (failed == 0) {
		group = CHECK_GROUP_DOUBLES;
		failed = check_doubles(check);
	}
	if (failed == 0)
		failed = check_double_moves(check);
	if (failed == 0)
		failed = check_far_doubles(check);
	if (failed == 0)
		failed = check_double_comparisons(check, CHECK_FBRANCH);
	if (failed == 0)
		failed = check_double_memory(check);
	if (failed == 0)
		failed = check_singles(check);
	if (failed == 0)
		failed = check_double_comparisons(check, CHECK_FBRANCH32);
	if (failed == 0)
		failed = check_conversions(check);

	/* What was found, and the regions and the state given back. */
	if (detail != NULL)
		*detail = check->detail;
	if (detail != NULL && failed == 0)
		*detail = check->runs;
	(void)vm_jit_region_release(&check->region, 1, CHECK_NOW);
	(void)vm_jit_region_release(&check->guard_region, 1, CHECK_NOW);
	free(check->far_consts);
	free(check);

	/* Tells which group failed. */
	if (failed != 0)
		return group;

	/* Succeeded: the machine code did what the model did. */
	return 0;
#else
	/* The macro assembler's code, if it writes any, is not this machine's. */
	if (detail != NULL)
		*detail = 0;

	return ENOTSUP;
#endif
}

#if MASM_CHECK_NATIVE

/*
 * Puts the guard in its region, and the stubs of the C functions where the
 * calling convention has a home space, and seals them: 0, or 1 with the
 * detail set.
 */
static int
check_put_guard(
	struct masm_check *check)
{
	struct vm_masm m;
	unsigned i;
	int error;

	/* A mark for each register, all apart. */
	for (i = 0; i < CHECK_KEPT; i++)
		check->kept[CHECK_KEPT_MARKS + i] = CHECK_KEPT_MARK + i;

	/* The code, put and sealed with nothing under test beside it. */
	vm_masm_init(&m, CHECK_UNIT_MAX);
	check_write_guard(&m, check->kept);
	error = check_place(check, &check->guard_region, &m, 0, &check->guard);
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
	if (error == 0)
		error = check_put_homes(check);
#endif
	if (error == 0)
		error = vm_jit_region_seal(&check->guard_region, 1, CHECK_NOW);
	if (error != 0)
		return check_fail_error(check, error);

	/* Succeeded: the code under test may be entered. */
	return 0;
}

#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_SYSV

/*
 * Writes the guard for x86_64 and the System V ABI.
 *
 * It is entered as a C function of a unit's four arguments and, fifth, the
 * unit's code.  Its words are found by their address in the code, so that
 * they are found after the unit's code whatever that did to the registers.
 */
static void
check_write_guard(
	struct vm_masm *m,
	uint64_t *words)
{
	/*
	 * mov [r11 + disp32], r and mov r, [r11 + disp32], for rbx, rbp, r12,
	 * r13, r14, r15 and rsp: the REX prefix and the ModRM byte of each.
	 * Values referenced: System V Application Binary Interface, AMD64
	 * Architecture Processor Supplement (version 1.0) (rbx, rbp, r12 to r15
	 * and rsp belong to the caller; the fifth argument in r8; the stack
	 * aligned to 16 at a call).  Intel 64 and IA-32 Architectures Software
	 * Developer's Manual (325462-093US), Volume 2 (MOV, REX.W 89 /r and
	 * REX.W 8B /r).
	 */
	static const unsigned char forms[CHECK_KEPT_ALL][2] = {
		{ 0x49U, 0x9bU },
		{ 0x49U, 0xabU },
		{ 0x4dU, 0xa3U },
		{ 0x4dU, 0xabU },
		{ 0x4dU, 0xb3U },
		{ 0x4dU, 0xbbU },
		{ 0x49U, 0xa3U }
	};
	/*
	 * The modes at [r11 + disp32], stored and loaded again: the control and
	 * status of the doubles' unit, the control word of the x87 unit, and the
	 * flags, which go through the stack.
	 * Values referenced: System V Application Binary Interface, AMD64
	 * Architecture Processor Supplement (version 1.0), 3.2.1 (the control bits
	 * of MXCSR and the x87 control word are the caller's; the direction flag
	 * is clear at a function's entry and return).  Intel 64 and IA-32
	 * Architectures Software Developer's Manual (325462-093US), Volume 2
	 * (STMXCSR 0F AE /3, LDMXCSR 0F AE /2, FNSTCW D9 /7, FLDCW D9 /5, PUSHFQ
	 * 9C, POP 8F /0, PUSH FF /6, POPFQ 9D).
	 */
	static const unsigned char control_store[] = { 0x41U, 0x0fU, 0xaeU, 0x9bU };
	static const unsigned char control_load[] = { 0x41U, 0x0fU, 0xaeU, 0x93U };
	static const unsigned char word_store[] = { 0x41U, 0xd9U, 0xbbU };
	static const unsigned char word_load[] = { 0x41U, 0xd9U, 0xabU };
	static const unsigned char flags_store[] = { 0x9cU, 0x41U, 0x8fU, 0x83U };
	static const unsigned char flags_push[] = { 0x41U, 0xffU, 0xb3U };
	static const unsigned char flags_load[] = { 0x9dU };
	/* mov r11, imm64 (REX.W B8+rd io; the address follows). */
	static const unsigned char address[] = { 0x49U, 0xbbU };
	/* sub rsp, 8 (REX.W 83 /5 ib); call r8 (FF /2); add rsp, 8 (REX.W 83 /0 ib). */
	static const unsigned char call[] = { 0x48U, 0x83U, 0xecU, 0x08U, 0x41U, 0xffU, 0xd0U, 0x48U, 0x83U, 0xc4U, 0x08U };
	/* ret (C3). */
	static const unsigned char leave[] = { 0xc3U };
	unsigned i;

	/* The caller's registers, and the stack pointer. */
	vm_masm_emit_bytes(m, address, sizeof(address));
	vm_masm_put64(m, (uint64_t)(uintptr_t)words);
	for (i = 0; i < CHECK_KEPT_ALL; i++) {
		vm_masm_put8(m, forms[i][0]);
		vm_masm_put8(m, 0x89U);
		vm_masm_put8(m, forms[i][1]);
		vm_masm_put32(m, 8U * i);
	}

	/* The modes. */
	vm_masm_emit_bytes(m, control_store, sizeof(control_store));
	vm_masm_put32(m, 8U * CHECK_KEPT_MODES);
	vm_masm_emit_bytes(m, word_store, sizeof(word_store));
	vm_masm_put32(m, 8U * (CHECK_KEPT_MODES + 1U));
	vm_masm_emit_bytes(m, flags_store, sizeof(flags_store));
	vm_masm_put32(m, 8U * (CHECK_KEPT_MODES + 2U));

	/* The marks, but for the stack pointer. */
	for (i = 0; i < CHECK_KEPT; i++) {
		vm_masm_put8(m, forms[i][0]);
		vm_masm_put8(m, 0x8bU);
		vm_masm_put8(m, forms[i][1]);
		vm_masm_put32(m, 8U * (CHECK_KEPT_MARKS + i));
	}

	/* The unit's code. */
	vm_masm_emit_bytes(m, call, sizeof(call));

	/* What the registers hold. */
	vm_masm_emit_bytes(m, address, sizeof(address));
	vm_masm_put64(m, (uint64_t)(uintptr_t)words);
	for (i = 0; i < CHECK_KEPT_ALL; i++) {
		vm_masm_put8(m, forms[i][0]);
		vm_masm_put8(m, 0x89U);
		vm_masm_put8(m, forms[i][1]);
		vm_masm_put32(m, 8U * (CHECK_KEPT_SEEN + i));
	}

	/* The modes the code left. */
	vm_masm_emit_bytes(m, control_store, sizeof(control_store));
	vm_masm_put32(m, 8U * CHECK_KEPT_MODES_SEEN);
	vm_masm_emit_bytes(m, word_store, sizeof(word_store));
	vm_masm_put32(m, 8U * (CHECK_KEPT_MODES_SEEN + 1U));
	vm_masm_emit_bytes(m, flags_store, sizeof(flags_store));
	vm_masm_put32(m, 8U * (CHECK_KEPT_MODES_SEEN + 2U));

	/* The caller's again; the unit's status is in eax still. */
	for (i = 0; i < CHECK_KEPT_ALL; i++) {
		vm_masm_put8(m, forms[i][0]);
		vm_masm_put8(m, 0x8bU);
		vm_masm_put8(m, forms[i][1]);
		vm_masm_put32(m, 8U * i);
	}

	/* The caller's modes, on its own stack. */
	vm_masm_emit_bytes(m, control_load, sizeof(control_load));
	vm_masm_put32(m, 8U * CHECK_KEPT_MODES);
	vm_masm_emit_bytes(m, word_load, sizeof(word_load));
	vm_masm_put32(m, 8U * (CHECK_KEPT_MODES + 1U));
	vm_masm_emit_bytes(m, flags_push, sizeof(flags_push));
	vm_masm_put32(m, 8U * (CHECK_KEPT_MODES + 2U));
	vm_masm_emit_bytes(m, flags_load, sizeof(flags_load));
	vm_masm_emit_bytes(m, leave, sizeof(leave));
}

#elif VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64

/*
 * Writes the guard for x86_64 and the Microsoft x64 calling convention.
 *
 * It is entered as a C function of a unit's four arguments and, fifth, the
 * unit's code.  Its words are found by their address in the code, so that
 * they are found after the unit's code whatever that did to the registers.
 */
static void
check_write_guard(
	struct vm_masm *m,
	uint64_t *words)
{
	/*
	 * The code to call, from above the caller's return address and home space,
	 * to rax, which no argument is in: mov rax, [rsp + 40].  The call, with rsp
	 * on 16 bytes and a home space for the code below the guard's own frame:
	 * sub rsp, 40; call rax; add rsp, 40.  Then the caller's flags again and
	 * the return: push [r11 + disp32]; popfq; ret.
	 * Values referenced: Microsoft, x64 calling convention (the first four
	 * integer arguments in rcx, rdx, r8, r9; 32 bytes above the return address
	 * are the called function's, and a fifth argument is above them; the stack
	 * aligned to 16 at a call).  Intel 64 and IA-32 Architectures Software
	 * Developer's Manual (325462-093US), Volume 2 (MOV, REX.W 8B /r; SUB and
	 * ADD, REX.W 83 /5 ib and /0 ib; CALL FF /2; LDMXCSR 0F AE /2; FLDCW D9 /5;
	 * PUSH FF /6; POPFQ 9D; RET C3).
	 */
	static const unsigned char code_load[] = { 0x48U, 0x8bU, 0x44U, 0x24U, 0x28U };
	static const unsigned char call[] = { 0x48U, 0x83U, 0xecU, 0x28U, 0xffU, 0xd0U, 0x48U, 0x83U, 0xc4U, 0x28U };
	static const unsigned char control_load[] = { 0x41U, 0x0fU, 0xaeU, 0x93U };
	static const unsigned char word_load[] = { 0x41U, 0xd9U, 0xabU };
	static const unsigned char flags_push[] = { 0x41U, 0xffU, 0xb3U };
	static const unsigned char leave[] = { 0x9dU, 0xc3U };

	/* The code, and the caller's registers, stack pointer and modes. */
	vm_masm_emit_bytes(m, code_load, sizeof(code_load));
	check_write_words(m, words);
	check_write_kept(m, 0, 0);
	check_write_stack(m, 0, CHECK_KEPT);
	check_write_modes(m, CHECK_KEPT_MODES);

	/* The marks, but for the stack pointer, and the unit's code. */
	check_write_kept(m, 1, CHECK_KEPT_MARKS);
	vm_masm_emit_bytes(m, call, sizeof(call));

	/* What the registers hold, and the modes the code left. */
	check_write_words(m, words);
	check_write_kept(m, 0, CHECK_KEPT_SEEN);
	check_write_stack(m, 0, CHECK_KEPT_SEEN + CHECK_KEPT);
	check_write_modes(m, CHECK_KEPT_MODES_SEEN);

	/* The caller's again; the unit's status is in eax still. */
	check_write_kept(m, 1, 0);
	check_write_stack(m, 1, CHECK_KEPT);

	/* The caller's modes, on its own stack. */
	vm_masm_emit_bytes(m, control_load, sizeof(control_load));
	vm_masm_put32(m, 8U * CHECK_KEPT_MODES);
	vm_masm_emit_bytes(m, word_load, sizeof(word_load));
	vm_masm_put32(m, 8U * (CHECK_KEPT_MODES + 1U));
	vm_masm_emit_bytes(m, flags_push, sizeof(flags_push));
	vm_masm_put32(m, 8U * (CHECK_KEPT_MODES + 2U));
	vm_masm_emit_bytes(m, leave, sizeof(leave));
}

/* Writes the guard's words' address into r11, which belongs to no caller and holds no argument. */
static void
check_write_words(
	struct vm_masm *m,
	const uint64_t *words)
{
	/*
	 * mov r11, imm64.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, REX.W B8+rd io).
	 */
	vm_masm_put8(m, 0x49U);
	vm_masm_put8(m, 0xbbU);
	vm_masm_put64(m, (uint64_t)(uintptr_t)words);
}

/*
 * Writes the store (load 0) or the load of every register the guard keeps but
 * the stack pointer, at the words from first, with their address in r11.
 */
static void
check_write_kept(
	struct vm_masm *m,
	int load,
	unsigned first)
{
	/*
	 * mov [r11 + disp32], r and mov r, [r11 + disp32], for rbx, rbp, rsi, rdi
	 * and r12 to r15: the REX prefix and the ModRM byte of each.
	 * Values referenced: Microsoft, x64 calling convention and x64 ABI
	 * conventions (rbx, rbp, rdi, rsi, rsp, r12 to r15 and xmm6 to xmm15, all
	 * 128 bits, nonvolatile).  Intel 64 and IA-32 Architectures Software
	 * Developer's Manual (325462-093US), Volume 2 (MOV, REX.W 89 /r and
	 * REX.W 8B /r).
	 */
	static const unsigned char forms[CHECK_KEPT_GENERAL][2] = {
		{ 0x49U, 0x9bU },
		{ 0x49U, 0xabU },
		{ 0x49U, 0xb3U },
		{ 0x49U, 0xbbU },
		{ 0x4dU, 0xa3U },
		{ 0x4dU, 0xabU },
		{ 0x4dU, 0xb3U },
		{ 0x4dU, 0xbbU }
	};
	unsigned opcode;
	unsigned reg;
	unsigned i;

	/* The general registers, one word each. */
	opcode = 0x89U;
	if (load != 0)
		opcode = 0x8bU;
	for (i = 0; i < CHECK_KEPT_GENERAL; i++) {
		vm_masm_put8(m, forms[i][0]);
		vm_masm_put8(m, opcode);
		vm_masm_put8(m, forms[i][1]);
		vm_masm_put32(m, 8U * (first + i));
	}

	/*
	 * The xmm registers, two words each, whatever their alignment.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOVUPS, 0F 11 /r to memory and 0F 10 /r
	 * from it; REX.B for the base r11, REX.R for xmm8 to xmm15).
	 */
	opcode = 0x11U;
	if (load != 0)
		opcode = 0x10U;
	for (i = 0; i < CHECK_XMM_COUNT; i++) {
		reg = CHECK_KEPT_XMM + i;
		vm_masm_put8(m, 0x41U | ((reg >> 3) << 2));
		vm_masm_put8(m, 0x0fU);
		vm_masm_put8(m, opcode);
		vm_masm_put8(m, 0x83U | ((reg & 7U) << 3));
		vm_masm_put32(m, 8U * (first + CHECK_KEPT_GENERAL + 2U * i));
	}
}

/* Writes the store (load 0) or the load of the stack pointer at one of the guard's words, with their address in r11. */
static void
check_write_stack(
	struct vm_masm *m,
	int load,
	unsigned word)
{
	unsigned opcode;

	/*
	 * mov [r11 + disp32], rsp and mov rsp, [r11 + disp32].
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, REX.W 89 /r and REX.W 8B /r).
	 */
	opcode = 0x89U;
	if (load != 0)
		opcode = 0x8bU;
	vm_masm_put8(m, 0x49U);
	vm_masm_put8(m, opcode);
	vm_masm_put8(m, 0xa3U);
	vm_masm_put32(m, 8U * word);
}

/* Writes the store of the modes at the guard's words from first, with their address in r11. */
static void
check_write_modes(
	struct vm_masm *m,
	unsigned first)
{
	/*
	 * The modes at [r11 + disp32]: the control and status of the doubles' unit,
	 * the control word of the x87 unit, and the flags, which go through the
	 * stack.
	 * Values referenced: Microsoft, x64 ABI conventions (the control bits of
	 * MXCSR and the x87 control word nonvolatile; the direction flag clear at a
	 * function's entry and return).  Intel 64 and IA-32 Architectures Software
	 * Developer's Manual (325462-093US), Volume 2 (STMXCSR 0F AE /3, FNSTCW
	 * D9 /7, PUSHFQ 9C, POP 8F /0).
	 */
	static const unsigned char control_store[] = { 0x41U, 0x0fU, 0xaeU, 0x9bU };
	static const unsigned char word_store[] = { 0x41U, 0xd9U, 0xbbU };
	static const unsigned char flags_store[] = { 0x9cU, 0x41U, 0x8fU, 0x83U };

	/* Each into its word. */
	vm_masm_emit_bytes(m, control_store, sizeof(control_store));
	vm_masm_put32(m, 8U * first);
	vm_masm_emit_bytes(m, word_store, sizeof(word_store));
	vm_masm_put32(m, 8U * (first + 1U));
	vm_masm_emit_bytes(m, flags_store, sizeof(flags_store));
	vm_masm_put32(m, 8U * (first + 2U));
}

/*
 * Puts a stub before each C function the code calls into the guard's region,
 * where no flush empties it, for check_address to give: 0, or an errno value.
 */
static int
check_put_homes(
	struct masm_check *check)
{
	uint64_t functions[CHECK_CALLEES];
	struct vm_masm m;
	void *stub;
	uint32_t number;
	int error;

	/* The functions' own addresses, with no stub of an earlier test known. */
	memset(check_homes, 0, sizeof(check_homes));
	for (number = 0; number < CHECK_CALLEES; number++)
		functions[number] = check_address(number);

	/* A stub for each; the numbers of none and of machine code have no function. */
	for (number = 0; number < CHECK_CALLEES; number++) {
		if (functions[number] == 0U)
			continue;
		vm_masm_init(&m, CHECK_UNIT_MAX);
		check_write_home(&m, functions[number]);
		error = check_place(check, &check->guard_region, &m, 0, &stub);
		if (error != 0)
			return error;
		check_homes[number] = (uint64_t)(uintptr_t)stub;
	}

	/* Succeeded: the stubs wait for the region's seal. */
	return 0;
}

/*
 * Writes a stub that fills the home space its caller left it and goes on in a
 * C function, whose return address and arguments it leaves as they are.
 */
static void
check_write_home(
	struct vm_masm *m,
	uint64_t function)
{
	/*
	 * mov rax, imm64 (the value follows); mov [rsp + disp8], rax (the
	 * displacement follows); jmp rax.  rax holds no argument.
	 * Values referenced: Microsoft, x64 calling convention (the 32 bytes above
	 * the return address are the called function's to write).  Intel 64 and
	 * IA-32 Architectures Software Developer's Manual (325462-093US), Volume 2
	 * (MOV, REX.W B8+rd io and REX.W 89 /r; JMP FF /4).
	 */
	static const unsigned char value[] = { 0x48U, 0xb8U };
	static const unsigned char store[] = { 0x48U, 0x89U, 0x44U, 0x24U };
	static const unsigned char jump[] = { 0xffU, 0xe0U };
	unsigned i;

	/* The home space, above the return address. */
	vm_masm_emit_bytes(m, value, sizeof(value));
	vm_masm_put64(m, CHECK_HOME_MARK);
	for (i = 0; i < CHECK_HOME_WORDS; i++) {
		vm_masm_emit_bytes(m, store, sizeof(store));
		vm_masm_put8(m, 8U * (1U + i));
	}

	/* The function. */
	vm_masm_emit_bytes(m, value, sizeof(value));
	vm_masm_put64(m, function);
	vm_masm_emit_bytes(m, jump, sizeof(jump));
}

#elif VM_MASM_ARCH == VM_MASM_ARCH_ARM64

/*
 * Writes the guard for arm64 and the AAPCS64.
 *
 * It is entered as a C function of a unit's four arguments and, fifth, the
 * unit's code.  Its words are found by their address in the code, which is
 * put in x16 again after the unit's code.  x18 is not among the registers it
 * keeps: the platform's ABI does not reserve it, so a C function may use it
 * (the macro assembler never names it).
 */
static void
check_write_guard(
	struct vm_masm *m,
	uint64_t *words)
{
	/*
	 * x30, the guard's own return, goes on the stack; sp, the modes and the
	 * marks go through x17; the unit's code is in x4, the fifth argument.
	 * Values referenced: Procedure Call Standard for the Arm 64-bit
	 * Architecture (Arm IHI 0055; x19 to x29, sp and the low halves of v8 to
	 * v15 belong to the caller, and so do FPCR's controls; sp is aligned to 16
	 * at a call).  Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; STR X30, [SP, #-16]! and LDR X30, [SP], #16,
	 * the pre-index and post-index forms; MOV to and from SP is ADD #0; STR
	 * and LDR, unsigned offset, 0xf9000000 and 0xf9400000 with imm12 scaled
	 * by 8 at bit 10; MRS 0xd53b4400 and MSR 0xd51b4400 of FPCR with Rt; BLR
	 * 0xd63f0000 and RET with Rn at bit 5).  The revisions of the two Arm
	 * documents, here and in the blocks below, are not identified; the
	 * instructions were checked with LLVM 19.1.7's disassembler.
	 */
	vm_masm_put32(m, 0xf81f0ffeU);

	/* The caller's registers, the stack pointer and the modes. */
	check_write_address(m, words);
	check_write_kept(m, 0, 0U);
	vm_masm_put32(m, 0x910003f1U);
	vm_masm_put32(m, 0xf9000211U | (CHECK_KEPT << 10));
	vm_masm_put32(m, 0xd53b4411U);
	vm_masm_put32(m, 0xf9000211U | (CHECK_KEPT_MODES << 10));

	/* The marks, and the unit's code (blr x4). */
	check_write_kept(m, 1, CHECK_KEPT_MARKS);
	vm_masm_put32(m, 0xd63f0080U);

	/* What the registers hold, and the modes the code left. */
	check_write_address(m, words);
	check_write_kept(m, 0, CHECK_KEPT_SEEN);
	vm_masm_put32(m, 0x910003f1U);
	vm_masm_put32(m, 0xf9000211U | ((CHECK_KEPT_SEEN + CHECK_KEPT) << 10));
	vm_masm_put32(m, 0xd53b4411U);
	vm_masm_put32(m, 0xf9000211U | (CHECK_KEPT_MODES_SEEN << 10));

	/* The caller's again; the unit's status is in w0 still. */
	check_write_kept(m, 1, 0U);
	vm_masm_put32(m, 0xf9400211U | (CHECK_KEPT << 10));
	vm_masm_put32(m, 0x9100023fU);
	vm_masm_put32(m, 0xf9400211U | (CHECK_KEPT_MODES << 10));
	vm_masm_put32(m, 0xd51b4411U);

	/* The guard's return. */
	vm_masm_put32(m, 0xf84107feU);
	vm_masm_put32(m, 0xd65f03c0U);
}

/* Writes the guard's words' address into x16. */
static void
check_write_address(
	struct vm_masm *m,
	const uint64_t *words)
{
	uint64_t address;
	uint32_t field;
	unsigned half;

	/*
	 * movz x16 for the first halfword and movk x16 for the others.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; MOVZ, 64-bit, 0xd2800000, and MOVK, 0xf2800000,
	 * with imm16 at bit 5 and hw at bit 21).
	 */
	address = (uint64_t)(uintptr_t)words;
	field = (uint32_t)(address & 0xffffU) << 5;
	vm_masm_put32(m, 0xd2800010U | field);
	for (half = 1; half < 4U; half++) {
		field = (uint32_t)((address >> (16U * half)) & 0xffffU) << 5;
		vm_masm_put32(m, 0xf2800010U | ((uint32_t)half << 21) | field);
	}
}

/*
 * Writes the store (load 0) or the load of every register the guard keeps, at
 * the words from first, with their address in x16.
 */
static void
check_write_kept(
	struct vm_masm *m,
	int load,
	unsigned first)
{
	uint32_t word;
	uint32_t reg;
	unsigned i;

	/*
	 * str or ldr of x19 to x29 and then of d8 to d15, each at its word.
	 * Values referenced: Arm Architecture Reference Manual for A-profile
	 * architecture (DDI 0487; STR and LDR, unsigned offset, of Xt 0xf9000000
	 * and 0xf9400000 and of Dt 0xfd000000 and 0xfd400000, with imm12 scaled
	 * by 8 at bit 10, Rn at bit 5 and Rt at bit 0).
	 */
	for (i = 0; i < CHECK_KEPT; i++) {
		if (i < CHECK_KEPT_X) {
			word = 0xf9000000U;
			reg = 19U + i;
		} else {
			word = 0xfd000000U;
			reg = 8U + i - CHECK_KEPT_X;
		}
		if (load != 0)
			word |= 0x00400000U;
		vm_masm_put32(m, word | ((uint32_t)(first + i) << 10) | (16U << 5) | reg);
	}
}

#endif

#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64

/*
 * Writes the guard for riscv64 and the LP64D ABI.
 *
 * It is entered as a C function of a unit's four arguments and, fifth, the
 * unit's code.  Its words are found by their address in the code, which t0
 * holds before and after the call, so that they are found after the unit's
 * code whatever that did to the registers.
 */
static void
check_write_guard(
	struct vm_masm *m,
	uint64_t *words)
{
	/*
	 * The integer registers of the caller's that hold marks: s0, s1 and s2
	 * to s11; and the doubles' registers the same way, fs0, fs1 and fs2 to
	 * fs11.  After them in the list come gp and tp, which no code may
	 * change and which the C code around this needs: they are not given
	 * marks, but their own values stand as their marks.
	 * Values referenced: RISC-V ELF psABI Specification (version 1.0), the
	 * integer and floating-point register conventions (s0 to s11 are x8, x9
	 * and x18 to x27, fs0 to fs11 f8, f9 and f18 to f27, sp is x2 and, like
	 * them, the caller's; gp x3 and tp x4 are not allocatable; the fifth
	 * argument in a4; the stack aligned to 16 at a call; the rounding mode
	 * in fcsr is the caller's).  The RISC-V Instruction Set Manual, Volume I
	 * (version 20240411) (LD, SD, FLD, FSD, ADDI, JALR, CSRRS and CSRRW;
	 * fcsr is CSR 0x003).
	 */
	static const unsigned char numbers[] = { 8U, 9U, 18U, 19U, 20U, 21U, 22U, 23U, 24U, 25U, 26U, 27U };
	static const unsigned char unallocatable[2] = { 3U, 4U };
	const unsigned count = CHECK_COUNT(numbers);
	const unsigned ra = 1U;
	const unsigned sp = 2U;
	const unsigned t0 = 5U;
	const unsigned t1 = 6U;
	const unsigned a4 = 14U;
	int32_t offset;
	unsigned i;

	/* A frame of the guard's own, which keeps the address it goes back to. */
	check_write_i_type(m, 0x13U, sp, sp, -16);
	check_write_s_type(m, 0x23U, ra, sp, 8);

	/* The caller's registers and the stack pointer. */
	vm_masm_mov_imm(m, VM_MASM_T0, (int64_t)(uintptr_t)words);
	for (i = 0; i < count; i++) {
		offset = (int32_t)(8U * i);
		check_write_s_type(m, 0x23U, numbers[i], t0, offset);
		offset = (int32_t)(8U * (count + i));
		check_write_s_type(m, 0x27U, numbers[i], t0, offset);
	}
	for (i = 0; i < 2U; i++) {
		offset = (int32_t)(8U * (2U * count + i));
		check_write_s_type(m, 0x23U, unallocatable[i], t0, offset);
		offset = (int32_t)(8U * (CHECK_KEPT_MARKS + 2U * count + i));
		check_write_s_type(m, 0x23U, unallocatable[i], t0, offset);
	}
	check_write_s_type(m, 0x23U, sp, t0, (int32_t)(8U * CHECK_KEPT));

	/* The modes: csrr t1, fcsr. */
	vm_masm_put32(m, 0x00302373U);
	check_write_s_type(m, 0x23U, t1, t0, (int32_t)(8U * CHECK_KEPT_MODES));

	/* The marks. */
	for (i = 0; i < count; i++) {
		offset = (int32_t)(8U * (CHECK_KEPT_MARKS + i));
		check_write_i_type(m, 0x03U, numbers[i], t0, offset);
		offset = (int32_t)(8U * (CHECK_KEPT_MARKS + count + i));
		check_write_i_type(m, 0x07U, numbers[i], t0, offset);
	}

	/* The unit's code: mv t1, a4; jalr ra, 0(t1). */
	check_write_i_type(m, 0x13U, t1, a4, 0);
	vm_masm_put32(m, 0x000300e7U);

	/* What the registers hold. */
	vm_masm_mov_imm(m, VM_MASM_T0, (int64_t)(uintptr_t)words);
	for (i = 0; i < count; i++) {
		offset = (int32_t)(8U * (CHECK_KEPT_SEEN + i));
		check_write_s_type(m, 0x23U, numbers[i], t0, offset);
		offset = (int32_t)(8U * (CHECK_KEPT_SEEN + count + i));
		check_write_s_type(m, 0x27U, numbers[i], t0, offset);
	}
	for (i = 0; i < 2U; i++) {
		offset = (int32_t)(8U * (CHECK_KEPT_SEEN + 2U * count + i));
		check_write_s_type(m, 0x23U, unallocatable[i], t0, offset);
	}
	check_write_s_type(m, 0x23U, sp, t0, (int32_t)(8U * (CHECK_KEPT_SEEN + CHECK_KEPT)));

	/* The modes the code left. */
	vm_masm_put32(m, 0x00302373U);
	check_write_s_type(m, 0x23U, t1, t0, (int32_t)(8U * CHECK_KEPT_MODES_SEEN));

	/* The caller's again; the unit's status is in a0 still. */
	for (i = 0; i < count; i++) {
		offset = (int32_t)(8U * i);
		check_write_i_type(m, 0x03U, numbers[i], t0, offset);
		offset = (int32_t)(8U * (count + i));
		check_write_i_type(m, 0x07U, numbers[i], t0, offset);
	}
	for (i = 0; i < 2U; i++) {
		offset = (int32_t)(8U * (2U * count + i));
		check_write_i_type(m, 0x03U, unallocatable[i], t0, offset);
	}

	/* The caller's modes (csrw fcsr, t1), its stack and its address: ret. */
	check_write_i_type(m, 0x03U, t1, t0, (int32_t)(8U * CHECK_KEPT_MODES));
	vm_masm_put32(m, 0x00331073U);
	check_write_i_type(m, 0x03U, sp, t0, (int32_t)(8U * CHECK_KEPT));
	check_write_i_type(m, 0x03U, ra, sp, 8);
	check_write_i_type(m, 0x13U, sp, sp, 16);
	vm_masm_put32(m, 0x00008067U);
}

/*
 * Writes an instruction of the I-type whose funct3 the opcode fixes here: LD
 * (03) and FLD (07) from an offset of a base, and ADDI (13) of an immediate.
 */
static void
check_write_i_type(
	struct vm_masm *m,
	uint32_t opcode,
	unsigned rd,
	unsigned base,
	int32_t offset)
{
	uint32_t funct3;
	uint32_t word;

	/* LD and FLD move 64 bits (3); ADDI is 0. */
	funct3 = 3U;
	if (opcode == 0x13U)
		funct3 = 0U;

	/* imm[11:0] rs1 funct3 rd opcode. */
	word = ((uint32_t)offset & 0xfffU) << 20;
	word |= (uint32_t)base << 15;
	word |= funct3 << 12;
	word |= (uint32_t)rd << 7;
	word |= opcode;
	vm_masm_put32(m, word);
}

/* Writes SD (23) or FSD (27) of a register to an offset of a base. */
static void
check_write_s_type(
	struct vm_masm *m,
	uint32_t opcode,
	unsigned rs,
	unsigned base,
	int32_t offset)
{
	uint32_t bits;
	uint32_t word;

	/* imm[11:5] rs2 rs1 funct3 imm[4:0] opcode, funct3 3 for 64 bits. */
	bits = (uint32_t)offset & 0xfffU;
	word = (bits >> 5) << 25;
	word |= (uint32_t)rs << 20;
	word |= (uint32_t)base << 15;
	word |= 3U << 12;
	word |= (bits & 0x1fU) << 7;
	word |= opcode;
	vm_masm_put32(m, word);
}

#endif

/*
 * Finds which temporary RET is another name of, by a function that writes
 * RET alone: 0, or 1 with the detail set.
 */
static int
check_find_result(
	struct masm_check *check)
{
	struct masm_check_case c;
	uint64_t *registers;
	uint64_t value;
	unsigned reg;
	unsigned found;
	unsigned lost;
	int status;
	int error;

	/* The function, put and sealed alone. */
	check_case_init(&c, CHECK_FIND_RESULT, 1U);
	error = check_put(check, &c);
	if (error == 0)
		error = vm_jit_region_seal(&check->region, 1, CHECK_NOW);
	if (error != 0)
		return check_fail_error(check, error);

	/* A run with a value in each temporary that is not the one RET gets. */
	registers = &check->words[CHECK_REGISTERS];
	for (reg = (unsigned)VM_MASM_T0; reg <= (unsigned)VM_MASM_RET; reg++)
		registers[CHECK_IN + reg - (unsigned)VM_MASM_T0] = 100U + reg;
	status = check_enter(check, &c);
	check->runs++;

	/* The registers of C given back. */
	lost = check_lost(check);
	if (lost != CHECK_LOST_NONE)
		return check_fail_lost(check, &c, 0U, lost);

	/* The exit's status and RET itself are as written. */
	if (status != CHECK_STATUS || registers[CHECK_OUT + (unsigned)VM_MASM_RET] != CHECK_MARK)
		return check_fail_case(check, &c, 0U);

	/* A temporary that changed is RET; the others are as they were loaded. */
	found = 0;
	for (reg = (unsigned)VM_MASM_T0; reg <= (unsigned)VM_MASM_T5; reg++) {
		value = registers[CHECK_OUT + reg];
		if (value == CHECK_MARK) {
			check->result_home = (enum vm_masm_reg)reg;
			found++;
		} else if (value != 100U + reg) {
			return check_fail_case(check, &c, 0U);
		}
	}

	/* RET is one register, so it is at most one temporary. */
	if (found > 1U)
		return check_fail_case(check, &c, 0U);

	/* The region empty again, for the groups. */
	error = vm_jit_region_flush(&check->region, 1, CHECK_NOW);
	if (error != 0)
		return check_fail_error(check, error);

	/* Succeeded: the model knows where RET is. */
	return 0;
}

/*
 * Tests vm_masm_enter_unit: the code of one unit goes on in another's, which
 * finds the REGS and CONSTS put in the scratch slots and leaves through its
 * own exit to the caller of the first: 0, or 1 with the detail set.  Once the
 * first puts them there itself; once, as a unit with locals does, it takes
 * them, drops them, and calls a C function that fills the slots and gives the
 * code to go on in.
 */
static int
check_enter_unit(
	struct masm_check *check)
{
	struct masm_check_case c;
	struct vm_masm m;
	struct vm_masm_arg args[1];
	vm_masm_label exit;
	uint32_t slot;
	int variant;
	void *unit;
	size_t unit_body;
	uint64_t consts;
	unsigned lost;
	int status;
	int different;
	int error;

	for (variant = 0; variant < 2; variant++) {
		/* The unit gone on in: a mark at its REGS, its CONSTS after it, and the status. */
		error = vm_jit_region_reserve(&check->region, CHECK_NOW);
		if (error != 0)
			return check_fail_error(check, error);
		vm_masm_init(&m, CHECK_UNIT_MAX);
		exit = vm_masm_label_new(&m);
		vm_masm_prologue(&m);
		unit_body = vm_masm_offset(&m);
		vm_masm_mov_imm32(&m, VM_MASM_T0, CHECK_MARK);
		vm_masm_store64(&m, VM_MASM_T0, VM_MASM_REGS, 0);
		vm_masm_store64(&m, VM_MASM_CONSTS, VM_MASM_REGS, 8);
		vm_masm_mov_imm32(&m, VM_MASM_RET, CHECK_STATUS);
		vm_masm_epilogue(&m, exit);
		error = check_place(check, &check->region, &m, 1, &unit);
		if (error != 0)
			return check_fail_error(check, error);

		/* The unit that goes on in it, with what it sets for it. */
		check_case_init(&c, CHECK_ENTER_UNIT, 1U);
		consts = (uint64_t)(uintptr_t)&check->words[CHECK_CONSTS];
		vm_masm_init(&m, CHECK_UNIT_MAX);
		exit = vm_masm_label_new(&m);
		vm_masm_prologue(&m);
		c.body = vm_masm_offset(&m);
		if (variant == 0) {
			vm_masm_mov_imm(&m, VM_MASM_T0, (int64_t)(uintptr_t)&check->words[CHECK_SPARE]);
			vm_masm_store_scratch(&m, VM_MASM_T0, 0U);
			vm_masm_mov_imm(&m, VM_MASM_T0, (int64_t)consts);
			vm_masm_store_scratch(&m, VM_MASM_T0, 1U);
			vm_masm_mov_imm(&m, VM_MASM_RET, (int64_t)(uintptr_t)((const unsigned char *)unit + unit_body));
		} else {
			/* Locals written and given back, then the call that fills the slots and gives the code. */
			vm_masm_frame_take(&m, 3U);
			for (slot = 0; slot < 3U; slot++)
				vm_masm_store_local(&m, VM_MASM_TAG, slot);
			vm_masm_frame_drop(&m, 3U);
			check_seen.enter_registers = (uint64_t)(uintptr_t)&check->words[CHECK_SPARE];
			check_seen.enter_consts = consts;
			check_seen.enter_target = (uint64_t)(uintptr_t)((const unsigned char *)unit + unit_body);
			memset(args, 0, sizeof(args));
			args[0].kind = VM_MASM_ARG_SCRATCH;
			args[0].value = 0;
			vm_masm_call(&m, CHECK_ENTER_CALLEE, check_address(CHECK_ENTER_CALLEE), 1U, args);
		}

		vm_masm_enter_unit(&m);
		vm_masm_mov_imm32(&m, VM_MASM_RET, CHECK_STATUS_WRONG);
		vm_masm_epilogue(&m, exit);
		error = check_place(check, &check->region, &m, 1, &c.place);
		if (error == 0)
			error = vm_jit_region_seal(&check->region, 1, CHECK_NOW);
		if (error != 0)
			return check_fail_error(check, error);

		/* The run, and the memory the second unit's code is to have written. */
		memcpy(check->expected, check->words, sizeof(check->expected));
		check->expected[CHECK_SPARE] = CHECK_MARK;
		check->expected[CHECK_SPARE + 1U] = consts;
		status = check_enter(check, &c);
		check->runs++;

		/* The registers of C given back, the status and the memory. */
		lost = check_lost(check);
		if (lost != CHECK_LOST_NONE)
			return check_fail_lost(check, &c, 0U, lost);
		if (status != CHECK_STATUS)
			return check_fail_case(check, &c, 0U);
		different = memcmp(check->words, check->expected, sizeof(check->words));
		if (different != 0)
			return check_fail_case(check, &c, 0U);

		/* The region empty again. */
		error = vm_jit_region_flush(&check->region, 1, CHECK_NOW);
		if (error != 0)
			return check_fail_error(check, error);
	}

	/* Succeeded: the second unit's code ran in the first's frame. */
	return 0;
}

/* Tests the entry's target, the exit's status, the moves and the constants: 0, or 1 with the detail set. */
static int
check_moves(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned dst;
	unsigned a;
	unsigned i;
	int failed;

	/* The entry to the place right after it, and to one further on. */
	for (i = 0; i < 2U; i++) {
		check_case_init(&c, CHECK_PLACES, 2U);
		c.value = i;
		c.number = i;
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* The exit reached by a jump, with each status. */
	for (i = 0; i < CHECK_COUNT(check_statuses); i++) {
		check_case_init(&c, CHECK_EXIT, 1U);
		c.value = check_statuses[i];
		c.number = i;
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* Each result a move or a constant may have. */
	for (dst = (unsigned)VM_MASM_T0; dst <= (unsigned)VM_MASM_RET; dst++) {
		/* A move from every register. */
		for (a = 0; a < (unsigned)VM_MASM_REG_COUNT; a++) {
			check_case_init(&c, CHECK_MOV, 4U);
			c.dst = (enum vm_masm_reg)dst;
			c.a = (enum vm_masm_reg)a;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}

		/* The constants of 64 bits. */
		for (i = 0; i < CHECK_COUNT(check_edges); i++) {
			check_case_init(&c, CHECK_MOV_IMM, 1U);
			c.dst = (enum vm_masm_reg)dst;
			c.value = (int64_t)check_edges[i];
			c.number = i;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}

		/* The constants of 32 bits, which are sign-extended. */
		for (i = 0; i < CHECK_COUNT(check_immediates); i++) {
			check_case_init(&c, CHECK_MOV_IMM32, 1U);
			c.dst = (enum vm_masm_reg)dst;
			c.value = check_immediates[i];
			c.number = i;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests the constants of 64 bits at the edges of the parts a machine builds
 * them from, and at random, into every result in turn: 0, or 1 with the
 * detail set.
 */
static int
check_wide_moves(
	struct masm_check *check)
{
	struct masm_check_case c;
	uint64_t value;
	unsigned i;
	int failed;

	/* The edges, then values at random from the test's seed. */
	for (i = 0; i < CHECK_COUNT(check_wide) + CHECK_WIDE_RANDOM; i++) {
		if (i < CHECK_COUNT(check_wide)) {
			value = check_wide[i];
		} else {
			value = check_random(check);
		}

		/* The function. */
		check_case_init(&c, CHECK_MOV_IMM, 1U);
		c.dst = (enum vm_masm_reg)((unsigned)VM_MASM_T0 + i % ((unsigned)VM_MASM_RET - (unsigned)VM_MASM_T0 + 1U));
		c.value = (int64_t)value;
		c.number = i;
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the operations on two registers in every overlap: 0, or 1 with the detail set. */
static int
check_registers(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned dst;
	unsigned a;
	unsigned b;
	int failed;

	/* Each operation with every result and every pair of inputs. */
	for (op = (unsigned)CHECK_ADD; op <= (unsigned)CHECK_ROTR; op++) {
		for (dst = (unsigned)VM_MASM_T0; dst <= (unsigned)VM_MASM_RET; dst++) {
			for (a = 0; a < (unsigned)VM_MASM_REG_COUNT; a++) {
				for (b = 0; b < (unsigned)VM_MASM_REG_COUNT; b++) {
					check_case_init(&c, (enum masm_check_op)op, 12U);
					c.dst = (enum vm_masm_reg)dst;
					c.a = (enum vm_masm_reg)a;
					c.b = (enum vm_masm_reg)b;
					failed = check_add(check, &c);
					if (failed != 0)
						return failed;
				}
			}
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the operations on one register, alone or with a constant: 0, or 1 with the detail set. */
static int
check_with_constants(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned dst;
	unsigned a;
	unsigned i;
	unsigned count;
	int failed;

	/* Each operation with every result and every input. */
	for (op = (unsigned)CHECK_ADDI; op <= (unsigned)CHECK_SEXT32; op++) {
		/* The constants the operation is tried with: a register alone has none. */
		count = 1U;
		if (op <= (unsigned)CHECK_XORI) {
			count = CHECK_COUNT(check_immediates);
		} else if (op <= (unsigned)CHECK_SARI) {
			count = CHECK_COUNT(check_counts);
		}

		/* The registers and the constants. */
		for (dst = (unsigned)VM_MASM_T0; dst <= (unsigned)VM_MASM_RET; dst++) {
			for (a = 0; a < (unsigned)VM_MASM_REG_COUNT; a++) {
				for (i = 0; i < count; i++) {
					check_case_init(&c, (enum masm_check_op)op, 8U);
					c.dst = (enum vm_masm_reg)dst;
					c.a = (enum vm_masm_reg)a;
					c.number = i;
					if (op <= (unsigned)CHECK_XORI) {
						c.value = check_immediates[i];
					} else if (op <= (unsigned)CHECK_SARI) {
						c.value = check_counts[i];
					}
					failed = check_add(check, &c);
					if (failed != 0)
						return failed;
				}
			}
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the operations that branch on an overflow: 0, or 1 with the detail set. */
static int
check_overflows(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned dst;
	unsigned a;
	unsigned i;
	unsigned count;
	int failed;

	/* Each operation with every result, first input, and second input or constant. */
	for (op = (unsigned)CHECK_ADD32_OVF; op <= (unsigned)CHECK_ADD32I_OVF; op++) {
		count = (unsigned)VM_MASM_REG_COUNT;
		if (op == (unsigned)CHECK_ADD32I_OVF)
			count = CHECK_COUNT(check_immediates);

		/* The registers and the constants. */
		for (dst = (unsigned)VM_MASM_T0; dst <= (unsigned)VM_MASM_RET; dst++) {
			for (a = 0; a < (unsigned)VM_MASM_REG_COUNT; a++) {
				for (i = 0; i < count; i++) {
					check_case_init(&c, (enum masm_check_op)op, 16U);
					c.dst = (enum vm_masm_reg)dst;
					c.a = (enum vm_masm_reg)a;
					if (op == (unsigned)CHECK_ADD32I_OVF) {
						c.value = check_immediates[i];
						c.number = i;
					} else {
						c.b = (enum vm_masm_reg)i;
					}
					failed = check_add(check, &c);
					if (failed != 0)
						return failed;
				}
			}
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the comparisons with every condition, and the loops and labels: 0, or 1 with the detail set. */
static int
check_branches(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned cond;
	unsigned a;
	unsigned i;
	unsigned count;
	int failed;

	/* Each comparison with every condition, first input, and second input or constant. */
	for (op = (unsigned)CHECK_BRANCH; op <= (unsigned)CHECK_BRANCH32_IMM; op++) {
		count = (unsigned)VM_MASM_REG_COUNT;
		if (op >= (unsigned)CHECK_BRANCH_IMM)
			count = CHECK_COUNT(check_immediates);

		/* The conditions, the registers and the constants. */
		for (cond = 0; cond < (unsigned)VM_MASM_COND_COUNT; cond++) {
			for (a = 0; a < (unsigned)VM_MASM_REG_COUNT; a++) {
				for (i = 0; i < count; i++) {
					check_case_init(&c, (enum masm_check_op)op, 16U);
					c.cond = (enum vm_masm_cond)cond;
					c.a = (enum vm_masm_reg)a;
					c.number = cond * 100U;
					if (op >= (unsigned)CHECK_BRANCH_IMM) {
						c.value = check_immediates[i];
						c.number += i;
					} else {
						c.b = (enum vm_masm_reg)i;
					}
					failed = check_add(check, &c);
					if (failed != 0)
						return failed;
				}
			}
		}
	}

	/* The loops, and the function of many labels. */
	for (op = (unsigned)CHECK_LOOP_BRANCH; op <= (unsigned)CHECK_MANY_LABELS; op++) {
		check_case_init(&c, (enum masm_check_op)op, 64U);
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests a conditional branch, an overflow's branch and a jump to a label
 * past a little and past some 5 KiB of padding, forward and back: 0, or 1
 * with the detail set.
 */
static int
check_far_branches(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned back;
	unsigned i;
	int failed;

	/* Each kind of branch, each way, each padding. */
	for (op = (unsigned)CHECK_FAR_BRANCH; op <= (unsigned)CHECK_FAR_JUMP; op++) {
		for (back = 0; back < 2U; back++) {
			for (i = 0; i < 2U; i++) {
				check_case_init(&c, (enum masm_check_op)op, 4U);
				c.shift = back;
				c.value = CHECK_PAD_SHORT;
				if (i != 0U)
					c.value = CHECK_PAD_LONG;
				c.number = 10U * back + i;
				failed = check_add(check, &c);
				if (failed != 0)
					return failed;
			}
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the remainder and the divisions, whose registers are fixed, with many values: 0, or 1 with the detail set. */
static int
check_remainder(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned i;
	int failed;

	/* The one function. */
	check_case_init(&c, CHECK_REMAINDER, 1000U);
	failed = check_add(check, &c);
	if (failed != 0)
		return failed;

	/* Each kind of division, of 32 bits and of 64: the constant is the kind and 4 times the width. */
	for (i = 0; i < 2U * (unsigned)VM_MASM_DIVISION_COUNT; i++) {
		check_case_init(&c, CHECK_DIVIDE, 1000U);
		c.value = i;
		c.number = i;
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* Its runs. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the loads and the stores at a base and a displacement: 0, or 1 with the detail set. */
static int
check_memory(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned data;
	unsigned data_first;
	unsigned data_end;
	unsigned base;
	unsigned i;
	int fits;
	int taken;
	int failed;

	/* Each load and store. */
	for (op = (unsigned)CHECK_LOAD64; op <= (unsigned)CHECK_STORE8_IMM; op++) {
		/* A load writes a temporary or RET, a store reads any register, and a constant needs none. */
		data_first = (unsigned)VM_MASM_T0;
		data_end = (unsigned)VM_MASM_REG_COUNT;
		if (op >= (unsigned)CHECK_STORE32_IMM) {
			data_end = data_first + 1U;
		} else if (op >= (unsigned)CHECK_STORE64) {
			data_first = 0;
		}

		/* Every register, base and displacement; TAG is never a base. */
		for (data = data_first; data < data_end; data++) {
			for (base = 0; base < (unsigned)VM_MASM_REG_COUNT; base++) {
				if (base == (unsigned)VM_MASM_TAG)
					continue;

				/* The displacements, as far as REGS and CONSTS stay in the block with them. */
				for (i = 0; i < CHECK_COUNT(check_displacements); i++) {
					taken = check_displacement_taken((enum masm_check_op)op, check_displacements[i]);
					if (taken == 0)
						continue;
					fits = check_displacement_fits((enum masm_check_op)op, (enum vm_masm_reg)base, check_displacements[i]);
					if (fits == 0)
						continue;

					/* The function. */
					check_case_init(&c, (enum masm_check_op)op, 4U);
					c.dst = (enum vm_masm_reg)data;
					c.a = (enum vm_masm_reg)base;
					c.value = check_displacements[i];
					c.number = i;
					if (op == (unsigned)CHECK_STORE8_IMM)
						c.stored = (int32_t)CHECK_STORED8;
					failed = check_add(check, &c);
					if (failed != 0)
						return failed;
				}
			}
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the load and the store with an index: 0, or 1 with the detail set. */
static int
check_memory_indexed(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned data;
	unsigned base;
	unsigned index;
	unsigned shift;
	unsigned i;
	int base_free;
	int index_free;
	int taken;
	int32_t disp;
	int failed;

	/* The load into a temporary or RET, and the store of any register. */
	for (op = (unsigned)CHECK_LOAD64_INDEX; op <= (unsigned)CHECK_STORE64_INDEX; op++) {
		data = (unsigned)VM_MASM_T0;
		if (op == (unsigned)CHECK_STORE64_INDEX)
			data = 0;

		/* Every register, base, index, shift and displacement. */
		for (; data < (unsigned)VM_MASM_REG_COUNT; data++) {
			for (base = 0; base < (unsigned)VM_MASM_REG_COUNT; base++) {
				for (index = 0; index < (unsigned)VM_MASM_REG_COUNT; index++) {
					/* TAG is never a base, and one of the two is to be set so that the address is in the block. */
					base_free = check_is_free((enum vm_masm_reg)base);
					index_free = check_is_free((enum vm_masm_reg)index);
					if (base == (unsigned)VM_MASM_TAG)
						continue;
					if (base_free == 0 && index_free == 0)
						continue;

					/* The shifts and the displacements. */
					for (i = 0; i < 4U * CHECK_COUNT(check_index_displacements); i++) {
						shift = i % 4U;
						disp = check_index_displacements[i / 4U];
						taken = check_displacement_taken((enum masm_check_op)op, disp);
						if (taken == 0)
							continue;

						/* A base that is fixed leaves what the index, shifted, must make up. */
						if (base_free == 0 && disp % (1 << shift) != 0)
							continue;

						/* The function. */
						check_case_init(&c, (enum masm_check_op)op, 2U);
						c.dst = (enum vm_masm_reg)data;
						c.a = (enum vm_masm_reg)base;
						c.b = (enum vm_masm_reg)index;
						c.shift = shift;
						c.value = disp;
						c.number = i;
						failed = check_add(check, &c);
						if (failed != 0)
							return failed;
					}
				}
			}
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests the load and the store with an index and a displacement past one
 * instruction's, with a base the case chooses: 0, or 1 with the detail set.
 */
static int
check_memory_indexed_far(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned shift;
	unsigned i;
	int taken;
	int failed;

	/* The load and the store, every shift and displacement. */
	for (op = (unsigned)CHECK_LOAD64_INDEX; op <= (unsigned)CHECK_STORE64_INDEX; op++) {
		for (shift = 0; shift < 4U; shift++) {
			for (i = 0; i < CHECK_COUNT(check_index_far_displacements); i++) {
				taken = check_displacement_taken((enum masm_check_op)op, check_index_far_displacements[i]);
				if (taken == 0)
					continue;

				check_case_init(&c, (enum masm_check_op)op, 2U);
				c.dst = VM_MASM_T0;
				if (op == (unsigned)CHECK_STORE64_INDEX)
					c.dst = VM_MASM_T3;
				c.a = VM_MASM_T1;
				c.b = VM_MASM_T2;
				c.shift = shift;
				c.value = check_index_far_displacements[i];
				c.number = 100U * shift + i;
				failed = check_add(check, &c);
				if (failed != 0)
					return failed;
			}
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests the stores of every constant, of 32 bits and of its low 8, from REGS
 * and from bases the case chooses: 0, or 1 with the detail set.
 */
static int
check_store_constants(
	struct masm_check *check)
{
	static const enum vm_masm_reg bases[] = { VM_MASM_REGS, VM_MASM_T0, VM_MASM_T1 };
	static const int32_t disps[] = { CHECK_SPARE_DISP, 0, 4096 };
	struct masm_check_case c;
	unsigned op;
	unsigned base;
	unsigned i;
	int failed;

	/* Each store of a constant, base and constant. */
	for (op = (unsigned)CHECK_STORE32_IMM; op <= (unsigned)CHECK_STORE8_IMM; op++) {
		for (base = 0; base < CHECK_COUNT(bases); base++) {
			for (i = 0; i < CHECK_COUNT(check_immediates); i++) {
				check_case_init(&c, (enum masm_check_op)op, 2U);
				c.a = bases[base];
				c.value = disps[base];
				c.stored = check_immediates[i];
				c.number = 100U * base + i;
				failed = check_add(check, &c);
				if (failed != 0)
					return failed;
			}
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests the scratch slots, and the C call with every list of arguments that
 * the sources make: 0, or 1 with the detail set.
 */
static int
check_calls(
	struct masm_check *check)
{
	struct masm_check_case c;
	uint32_t lists;
	uint32_t list;
	uint32_t number;
	unsigned dst;
	unsigned a;
	unsigned slot;
	unsigned count;
	int use_far;
	int failed;

	/* A slot stored from every register and loaded into every temporary and RET. */
	for (slot = 0; slot < VM_MASM_SCRATCH_SLOTS; slot++) {
		for (dst = (unsigned)VM_MASM_T0; dst <= (unsigned)VM_MASM_RET; dst++) {
			for (a = 0; a < (unsigned)VM_MASM_REG_COUNT; a++) {
				check_case_init(&c, CHECK_SCRATCH, 2U);
				c.dst = (enum vm_masm_reg)dst;
				c.a = (enum vm_masm_reg)a;
				c.shift = slot;
				c.number = slot;
				failed = check_add(check, &c);
				if (failed != 0)
					return failed;
			}
		}
	}

	/* The result of a C function of 32 bits, compared, with the function reached straight and put in a register. */
	for (use_far = 0; use_far < 2; use_far++) {
		check_case_init(&c, CHECK_CALL_INT, 4U);
		c.far_call = use_far;
		c.b = (enum vm_masm_reg)use_far;
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* Every list of no argument to the most: each argument from every source, the two forms of the call in turn. */
	number = 0;
	lists = 1U;
	for (count = 0; count <= VM_MASM_ARGS_MAX; count++) {
		for (list = 0; list < lists; list++) {
			check_case_init(&c, CHECK_CALL, 1U);
			c.shift = count;
			c.value = list;
			c.far_call = (int)(number % 2U);
			c.number = number;
			number++;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}

		/* One more argument. */
		lists *= CHECK_SOURCES;
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests that the exit gives back the registers the entry saved, by machine
 * code that calls machine code: the inner code
 * overwrites its scratch slots and every fixed register before it leaves,
 * and the outer one's are to be as they were.  0, or 1 with the detail set.
 */
static int
check_nested(
	struct masm_check *check)
{
	struct masm_check_case c;
	int use_far;
	int failed;
	int error;

	/* The inner code, in the region with the outer. */
	error = check_put_inner(check);
	if (error != 0)
		return check_fail_error(check, error);

	/* The outer code, with the inner reached straight and put in a register. */
	for (use_far = 0; use_far < 2; use_far++) {
		check_case_init(&c, CHECK_NESTED, 4U);
		c.far_call = use_far;
		c.b = (enum vm_masm_reg)use_far;
		c.number = (uint32_t)use_far;
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* Their runs. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests the locals of the native frame: each count of slots, with the value in
 * the first, the last and the slots at the edges of the offsets' encodings
 * that the count holds, from and into every register in turn, with the calls
 * reached straight and put in a register in turn.
 */
static int
check_frames(
	struct masm_check *check)
{
	struct masm_check_case c;
	uint32_t number;
	uint32_t slots;
	uint32_t place;
	unsigned s;
	unsigned p;
	int failed;

	number = 0;
	for (s = 0; s < CHECK_COUNT(check_frame_counts); s++) {
		slots = check_frame_counts[s];
		for (p = 0; p < CHECK_COUNT(check_frame_places); p++) {
			/*
			 * The place in this count, once each: a slot of the list
			 * below the last, then the last; no slot gives one case.
			 */
			place = check_frame_places[p];
			if (slots == 0U) {
				if (p != 0U)
					continue;
			} else if (place == CHECK_FRAME_LAST) {
				place = slots - 1U;
			} else if (place >= slots - 1U) {
				continue;
			}

			check_case_init(&c, CHECK_FRAME, 2U);
			c.value = (int64_t)slots;
			c.shift = place;
			c.a = (enum vm_masm_reg)(number % (uint32_t)VM_MASM_REG_COUNT);
			c.dst = (enum vm_masm_reg)((unsigned)VM_MASM_T0 + number % ((unsigned)VM_MASM_RET - (unsigned)VM_MASM_T0 + 1U));
			c.far_call = (int)(number % 2U);
			c.number = number;
			number++;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests the arithmetic of doubles in every overlap of its registers, and the
 * sign: 0, or 1 with the detail set.
 */
static int
check_doubles(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned registers;
	int failed;

	/* Each operation with every result and every pair of inputs (the sign's second input is not read). */
	for (op = (unsigned)CHECK_FADD; op <= (unsigned)CHECK_FNEG; op++) {
		for (registers = 0; registers < 64U; registers++) {
			check_case_init(&c, (enum masm_check_op)op, 48U);
			c.fdst = (enum vm_masm_freg)(registers / 16U);
			c.fa = (enum vm_masm_freg)(registers / 4U % 4U);
			c.fb = (enum vm_masm_freg)(registers % 4U);
			c.number = registers;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests what moves between the double registers, the others and the constant table: 0, or 1 with the detail set. */
static int
check_double_moves(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned op;
	unsigned f;
	unsigned reg;
	int failed;

	/* The moves and the conversions, each double register with every other register. */
	for (op = (unsigned)CHECK_FMOV_FROM; op <= (unsigned)CHECK_FCVT_TO_I32; op++) {
		if (op >= (unsigned)CHECK_FADD && op <= (unsigned)CHECK_FNEG)
			continue;

		/* The registers: a result is a temporary or RET. */
		for (f = 0; f < (unsigned)VM_MASM_FREG_COUNT; f++) {
			for (reg = 0; reg < (unsigned)VM_MASM_REG_COUNT; reg++) {
				if (reg < (unsigned)VM_MASM_T0 && (op == (unsigned)CHECK_FMOV_TO || op == (unsigned)CHECK_FCVT_TO_I32))
					continue;

				/* The function. */
				check_case_init(&c, (enum masm_check_op)op, 32U);
				c.fdst = (enum vm_masm_freg)f;
				c.fa = (enum vm_masm_freg)f;
				c.a = (enum vm_masm_reg)reg;
				if (reg >= (unsigned)VM_MASM_T0)
					c.dst = (enum vm_masm_reg)reg;
				c.number = f;
				failed = check_add(check, &c);
				if (failed != 0)
					return failed;
			}
		}
	}

	/* The two constants into each double register. */
	for (f = 0; f < (unsigned)VM_MASM_FREG_COUNT; f++) {
		for (reg = 0; reg < 2U; reg++) {
			check_case_init(&c, CHECK_FLOAD_CONST, 8U);
			c.fdst = (enum vm_masm_freg)f;
			c.value = CHECK_CONST_DOUBLE;
			if (reg != 0U)
				c.value = CHECK_CONST_DOUBLE_FAR;
			c.number = 10U * f + reg;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the doubles of entries of a far constant table into each double register: 0, or 1 with the detail set. */
static int
check_far_doubles(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned i;
	int failed;

	/* Each far entry. */
	for (i = 0; i < CHECK_COUNT(check_far_entries); i++) {
		check_case_init(&c, CHECK_FLOAD_CONST, 4U);
		c.fdst = (enum vm_masm_freg)(i % (unsigned)VM_MASM_FREG_COUNT);
		c.entry = check_far_entries[i];
		c.value = check_far_entries[i];
		c.number = i;
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests the comparisons of doubles or singles (op) with every condition and pair of registers: 0, or 1 with the detail set. */
static int
check_double_comparisons(
	struct masm_check *check,
	enum masm_check_op op)
{
	struct masm_check_case c;
	unsigned cond;
	unsigned registers;
	int failed;

	/* Each condition with every pair of inputs. */
	for (cond = 0; cond < (unsigned)VM_MASM_FCOND_COUNT; cond++) {
		for (registers = 0; registers < 16U; registers++) {
			check_case_init(&c, op, 96U);
			c.fcond = (enum vm_masm_fcond)cond;
			c.fa = (enum vm_masm_freg)(registers / 4U);
			c.fb = (enum vm_masm_freg)(registers % 4U);
			c.number = 100U * cond + registers;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/* Tests a double's load and store with every pair of registers: 0, or 1 with the detail set. */
static int
check_double_memory(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned registers;
	int failed;

	/* Each register loaded from each register's word. */
	for (registers = 0; registers < 16U; registers++) {
		check_case_init(&c, CHECK_FMEMORY, 32U);
		c.fdst = (enum vm_masm_freg)(registers / 4U);
		c.fa = (enum vm_masm_freg)(registers % 4U);
		c.number = registers;
		failed = check_add(check, &c);
		if (failed != 0)
			return failed;
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests the operations on singles in every overlap of their registers, each
 * result given to one of the temporaries or RET: 0, or 1 with the detail set.
 */
static int
check_singles(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned kind;
	unsigned registers;
	unsigned results;
	int failed;

	/* The registers a result may go to: the temporaries and RET. */
	results = (unsigned)VM_MASM_RET - (unsigned)VM_MASM_T0 + 1U;

	/* Each kind with every result and every pair of inputs (the square root's second input is not read). */
	for (kind = 0; kind < CHECK_SINGLE_KINDS; kind++) {
		for (registers = 0; registers < 64U; registers++) {
			check_case_init(&c, CHECK_F32, 48U);
			c.fdst = (enum vm_masm_freg)(registers / 16U);
			c.fa = (enum vm_masm_freg)(registers / 4U % 4U);
			c.fb = (enum vm_masm_freg)(registers % 4U);
			c.dst = (enum vm_masm_reg)((unsigned)VM_MASM_T0 + registers % results);
			c.value = kind;
			c.number = 100U * kind + registers;
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tests the conversions of the widths and of int64: each double register with
 * every other, or with every integer register that may hold the int64: 0, or 1
 * with the detail set.
 */
static int
check_conversions(
	struct masm_check *check)
{
	struct masm_check_case c;
	unsigned kind;
	unsigned registers;
	unsigned results;
	unsigned first;
	unsigned count;
	int failed;

	/* The registers a result may go to: the temporaries and RET. */
	results = (unsigned)VM_MASM_RET - (unsigned)VM_MASM_T0 + 1U;

	/* Each kind, with its double register in the high part of the number and the other register in the low part. */
	for (kind = 0; kind < CHECK_CONVERT_KINDS; kind++) {
		/* The other registers: a double, an integer one that holds the int64, or a result. */
		first = 0;
		count = (unsigned)VM_MASM_FREG_COUNT;
		if (kind == CHECK_CONVERT_FROM_I64 || kind == CHECK_CONVERT_FROM_I64_SINGLE)
			count = (unsigned)VM_MASM_REG_COUNT;
		if (kind == CHECK_CONVERT_TO_I64) {
			first = (unsigned)VM_MASM_T0;
			count = results;
		}

		/* One function for each pair. */
		for (registers = 0; registers < (unsigned)VM_MASM_FREG_COUNT * count; registers++) {
			check_case_init(&c, CHECK_CONVERT, 32U);
			c.value = kind;
			c.number = 100U * kind + registers;
			c.fdst = (enum vm_masm_freg)(registers / count);
			c.fa = (enum vm_masm_freg)(registers % count);
			c.dst = (enum vm_masm_reg)((unsigned)VM_MASM_T0 + registers % results);
			if (kind == CHECK_CONVERT_FROM_I64 || kind == CHECK_CONVERT_FROM_I64_SINGLE) {
				c.fa = c.fdst;
				c.a = (enum vm_masm_reg)(registers % count);
			}
			if (kind == CHECK_CONVERT_TO_I64) {
				c.fa = c.fdst;
				c.dst = (enum vm_masm_reg)(first + registers % count);
			}
			failed = check_add(check, &c);
			if (failed != 0)
				return failed;
		}
	}

	/* The functions that still wait. */
	failed = check_run_all(check);
	return failed;
}

/*
 * Tells whether the machine takes a displacement for an operation on memory:
 * riscv64 takes only a multiple of its width.
 */
static int
check_displacement_taken(
	enum masm_check_op op,
	int32_t disp)
{
#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64
	uint32_t size;

	/* The bytes of the access. */
	size = check_sizes[op - CHECK_LOAD64];
	if (((uint32_t)disp & (size - 1U)) != 0U)
		return 0;
#else
	/* Every machine here takes any displacement. */
	(void)op;
	(void)disp;
#endif

	/* Taken. */
	return 1;
}

/*
 * Tells whether an operation on memory may have a displacement from a base:
 * always when the base's value is chosen for it; with REGS and CONSTS only
 * where the address is in the block, aligned, and for a store not a word the
 * function writes afterwards.
 */
static int
check_displacement_fits(
	enum masm_check_op op,
	enum vm_masm_reg base,
	int32_t disp)
{
	int64_t offset;
	int64_t word;
	unsigned size;
	int base_free;

	/* A base that is set for the displacement. */
	base_free = check_is_free(base);
	if (base_free != 0)
		return 1;

	/* The address, from the block's start. */
	offset = (int64_t)CHECK_CONSTS * 8;
	if (base == VM_MASM_REGS)
		offset = (int64_t)CHECK_REGISTERS * 8;
	offset += disp;

	/* Outside the block. */
	if (offset < 0 || offset >= (int64_t)CHECK_WORDS * 8)
		return 0;

	/* Not aligned, which not every machine loads and stores. */
	size = check_sizes[op - CHECK_LOAD64];
	if (offset % (int64_t)size != 0)
		return 0;

	/* A load reads any word: the function writes the others after it. */
	if (op < CHECK_STORE64)
		return 1;

	/* A store to a word the function writes at its end would not be seen. */
	word = offset / 8 - (int64_t)CHECK_REGISTERS;
	if (word >= (int64_t)CHECK_OUT && word < (int64_t)CHECK_OUT_END)
		return 0;

	/* The address is one the operation may use. */
	return 1;
}

/* Sets a case's operation and the number of its runs, with T0 for every register. */
static void
check_case_init(
	struct masm_check_case *c,
	enum masm_check_op op,
	uint32_t inputs)
{
	/* No constant, shift or place. */
	memset(c, 0, sizeof(*c));

	/* The operation and its registers. */
	c->op = op;
	c->dst = VM_MASM_T0;
	c->a = VM_MASM_T0;
	c->b = VM_MASM_T0;
	c->cond = VM_MASM_EQ;
	c->fcond = VM_MASM_FEQ;
	c->fdst = VM_MASM_F0;
	c->fa = VM_MASM_F0;
	c->fb = VM_MASM_F0;
	c->inputs = inputs;
	c->stored = CHECK_STORED32;
}

/*
 * Makes a case's function and has it wait for its runs, running those that
 * wait first when there is no more room: 0, or 1 with the detail set.
 */
static int
check_add(
	struct masm_check *check,
	struct masm_check_case *c)
{
	int failed;
	int error;

	/* No room in the list. */
	if (check->count == CHECK_CASES) {
		failed = check_run_all(check);
		if (failed != 0)
			return failed;
	}

	/* The function. */
	error = check_put(check, c);

	/* No room in the region: what waits is run, which empties it. */
	if (error == ENOSPC && check->count > 0U) {
		failed = check_run_all(check);
		if (failed != 0)
			return failed;
		error = check_put(check, c);
	}

	/* The function could not be made or put. */
	if (error != 0)
		return check_fail_error(check, error);

	/* It waits. */
	check->cases[check->count] = *c;
	check->count++;

	/* Succeeded: the function waits for its runs. */
	return 0;
}

/* Writes a case's function and puts it in the region, noting where: 0, or an errno value. */
static int
check_put(
	struct masm_check *check,
	struct masm_check_case *c)
{
	struct vm_masm m;
	vm_masm_label exit;
	unsigned reg;
	unsigned slot;
	int error;

	/* The region, so that the calls can be chosen by where the code goes. */
	error = vm_jit_region_reserve(&check->region, CHECK_NOW);
	if (error != 0)
		return error;

	/* The entry, which goes to the code right after it (check_write_places chooses another place). */
	vm_masm_init(&m, CHECK_UNIT_MAX);
	if (c->far_call == 0)
		check_reach(&m, &check->region);
	exit = vm_masm_label_new(&m);
	vm_masm_prologue(&m);
	c->body = vm_masm_offset(&m);

	/* The inputs, the double registers' from T1 to T4, then the operation. */
	check_write_inputs(&m);
	if (c->op >= CHECK_FMOV_FROM) {
		for (reg = 0; reg < (unsigned)VM_MASM_FREG_COUNT; reg++)
			vm_masm_fmov_from(&m, (enum vm_masm_freg)reg, (enum vm_masm_reg)((unsigned)VM_MASM_T1 + reg));
	}
	check_write_operation(check, &m, c, exit);

	/* Every register. */
	for (reg = 0; reg < (unsigned)VM_MASM_REG_COUNT; reg++)
		vm_masm_store64(&m, (enum vm_masm_reg)reg, VM_MASM_REGS, (int32_t)(8U * (CHECK_OUT + reg)));

	/* The scratch slots, through a temporary that is stored already. */
	if (c->op == CHECK_SCRATCH || c->op == CHECK_CALL || c->op == CHECK_NESTED) {
		for (slot = 0; slot < VM_MASM_SCRATCH_SLOTS; slot++) {
			vm_masm_load_scratch(&m, VM_MASM_T5, slot);
			vm_masm_store64(&m, VM_MASM_T5, VM_MASM_REGS, (int32_t)(8U * (CHECK_SLOTS + slot)));
		}
	}

	/* The double registers, through it too. */
	if (c->op >= CHECK_FMOV_FROM) {
		for (reg = 0; reg < (unsigned)VM_MASM_FREG_COUNT; reg++) {
			vm_masm_fmov_to(&m, VM_MASM_T5, (enum vm_masm_freg)reg);
			vm_masm_store64(&m, VM_MASM_T5, VM_MASM_REGS, (int32_t)(8U * (CHECK_OUT_DOUBLES + reg)));
		}
	}

	/* The status and the exit. */
	vm_masm_mov_imm32(&m, VM_MASM_RET, CHECK_STATUS);
	vm_masm_epilogue(&m, exit);

	/* The code in the region. */
	error = check_place(check, &check->region, &m, 1, &c->place);
	if (error != 0)
		return error;

	/* Succeeded: the code waits for its seal. */
	return 0;
}

/* Writes the nested test's inner code and puts it in the region, noting where: 0, or an errno value. */
static int
check_put_inner(
	struct masm_check *check)
{
	struct vm_masm m;
	vm_masm_label exit;
	unsigned reg;
	unsigned slot;
	int error;

	/* The entry, with registers of its own. */
	vm_masm_init(&m, CHECK_UNIT_MAX);
	exit = vm_masm_label_new(&m);
	vm_masm_prologue(&m);

	/* Another status, where the entry is not to go. */
	vm_masm_mov_imm32(&m, VM_MASM_RET, CHECK_STATUS_WRONG);
	vm_masm_jump(&m, exit);
	check->inner_body = vm_masm_offset(&m);

	/* The mark at its own REGS, and then other values in its slots and in every fixed register. */
	vm_masm_store32_imm(&m, VM_MASM_REGS, 0, CHECK_MARK);
	for (slot = 0; slot < VM_MASM_SCRATCH_SLOTS; slot++)
		vm_masm_store_scratch(&m, VM_MASM_REGS, slot);
	for (reg = 0; reg < (unsigned)VM_MASM_T0; reg++)
		vm_masm_mov_imm32(&m, (enum vm_masm_reg)reg, -(int32_t)reg - 1);

	/* The status and the exit. */
	vm_masm_mov_imm32(&m, VM_MASM_RET, CHECK_STATUS);
	vm_masm_epilogue(&m, exit);

	/* The code in the region. */
	error = check_place(check, &check->region, &m, 1, &check->inner);
	if (error != 0)
		return error;

	/* Succeeded: the code waits for its seal. */
	return 0;
}

/*
 * Finishes a function's code, puts it in a region, links its calls and gives
 * the assembler back: 0, or an errno value.  A unit, whose code is of the
 * assembler's entry and exit, is made known to the system's unwinder; the
 * guard and the stubs are not, for nothing unwinds a stack through them.
 */
static int
check_place(
	struct masm_check *check,
	struct vm_jit_region *region,
	struct vm_masm *m,
	int unit,
	void **place)
{
	uint64_t addresses[CHECK_CALLEES];
	unsigned char *zeros;
	void *relay;
	uint64_t at;
	size_t relay_size;
	size_t size;
	uint32_t unwind;
	int use_far;
	int error;

	/* What the system unwinds a unit's frame by, as every compiler writes it. */
	unwind = VM_JIT_UNWIND_LEAF;
	if (unit != 0)
		unwind = vm_masm_unwind(m);

	/* The labels. */
	error = vm_masm_finish(m);

	/* The relay the calls of a machine that reaches nothing far go through, put before the code. */
	relay = NULL;
	use_far = 0;
	relay_size = 0;
	if (error == 0 && m->site_count != 0U) {
		check_callees(check, addresses);
		relay_size = vm_masm_relay_size(CHECK_CALLEES, 0);
	}
	if (error == 0 && relay_size != 0U) {
		/* Far when the code was given no range, or a function is out of the near form's reach from the region's rest. */
		at = (uint64_t)(uintptr_t)region->base + region->used;
		use_far = vm_masm_relay_far(addresses, CHECK_CALLEES, at, (uint64_t)(uintptr_t)region->base + region->reserved);
		if (m->place_high == 0U)
			use_far = 1;
		relay_size = vm_masm_relay_size(CHECK_CALLEES, use_far);

		zeros = calloc(1U, relay_size);
		if (zeros == NULL)
			error = ENOMEM;
		if (error == 0)
			error = vm_jit_region_put(region, zeros, relay_size, CHECK_ALIGN, CHECK_NOW, &relay);
		free(zeros);
		if (error == 0)
			error = vm_masm_relay(relay, (uint64_t)(uintptr_t)relay, addresses, CHECK_CALLEES, use_far);
	}

	/* The code after what was put, and its calls. */
	if (error == 0)
		error = vm_jit_region_put(region, m->bytes, m->size, CHECK_ALIGN, CHECK_NOW, place);
	if (error == 0 && m->site_count != 0U) {
		error = vm_masm_link(m->sites, m->site_count, *place, (uint64_t)(uintptr_t)*place,
		    (uint64_t)(uintptr_t)relay, use_far);
	}

	/* The code is the region's now, or nowhere. */
	size = m->size;
	vm_masm_release(m);

	/* The unit's entry in the region's table. */
	if (error == 0)
		error = vm_jit_region_unwind(region, *place, size, unwind);

	/* Tells why the code is not there. */
	if (error != 0)
		return error;

	/* Succeeded: the code waits for its seal. */
	return 0;
}

/* Gives the addresses of the functions the code calls, by their numbers. */
static void
check_callees(
	const struct masm_check *check,
	uint64_t *addresses)
{
	/* None's number, then the C functions. */
	addresses[0] = 0;
	addresses[CHECK_CALLEE] = check_address(CHECK_CALLEE);
	addresses[CHECK_NEGATIVE_CALLEE] = check_address(CHECK_NEGATIVE_CALLEE);
	addresses[CHECK_AFTER_CALLEE] = check_address(CHECK_AFTER_CALLEE);
	addresses[CHECK_ENTER_CALLEE] = check_address(CHECK_ENTER_CALLEE);
	addresses[CHECK_MIXED_CALLEE] = check_address(CHECK_MIXED_CALLEE);

	/* The inner machine code, once it is put. */
	addresses[CHECK_INNER] = 0;
	if (check->inner != NULL)
		addresses[CHECK_INNER] = (uint64_t)(uintptr_t)wb_os_code_entry(check->inner);
}

/*
 * Gives the address the code calls for a C function's number, or 0 for a
 * number with none: the function's own, or its stub's once that is put.
 */
static uint64_t
check_address(
	uint32_t number)
{
	union check_function function;
	uint64_t address;

	/* Each function by its number, in the member of its type. */
	function.any = NULL;
	switch (number) {
	case CHECK_CALLEE:
		function.callee = check_callee;
		break;
	case CHECK_NEGATIVE_CALLEE:
		function.callee_negative = check_callee_negative;
		break;
	case CHECK_AFTER_CALLEE:
		function.frame_after = check_frame_after;
		break;
	case CHECK_ENTER_CALLEE:
		function.enter_target = check_enter_target;
		break;
	case CHECK_MIXED_CALLEE:
		function.mixed_callee = check_mixed_callee;
		break;
	default:
		break;
	}

	/* What the call goes to: the one place a function's address becomes a number. */
	address = (uint64_t)(uintptr_t)function.any;
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
	if (check_homes[number] != 0U)
		address = check_homes[number];
#endif
	return address;
}

/* Tells the assembler that the code may be anywhere in the region, so that near functions are called straight. */
static void
check_reach(
	struct vm_masm *m,
	const struct vm_jit_region *region)
{
	uint64_t low;

	low = (uint64_t)(uintptr_t)region->base;
	vm_masm_place_range(m, low, low + region->reserved);
}

/* Writes the loads of the temporaries and RET (which holds what its temporary does, when it is one). */
static void
check_write_inputs(
	struct vm_masm *m)
{
	unsigned reg;

	/* Each from its word. */
	for (reg = (unsigned)VM_MASM_T0; reg <= (unsigned)VM_MASM_RET; reg++)
		vm_masm_load64(m, (enum vm_masm_reg)reg, VM_MASM_REGS, (int32_t)(8U * (CHECK_IN + reg - (unsigned)VM_MASM_T0)));
}

/* Writes a case's operation. */
static void
check_write_operation(
	struct masm_check *check,
	struct vm_masm *m,
	struct masm_check_case *c,
	vm_masm_label exit)
{
	/* The operation, those of a run together. */
	if (c->op == CHECK_MOV) {
		vm_masm_mov(m, c->dst, c->a);
	} else if (c->op == CHECK_MOV_IMM) {
		vm_masm_mov_imm(m, c->dst, c->value);
	} else if (c->op == CHECK_MOV_IMM32) {
		vm_masm_mov_imm32(m, c->dst, (int32_t)c->value);
	} else if (c->op <= CHECK_ROTR) {
		check_threes[c->op - CHECK_ADD](m, c->dst, c->a, c->b);
	} else if (c->op <= CHECK_XORI) {
		check_constants[c->op - CHECK_ADDI](m, c->dst, c->a, (int32_t)c->value);
	} else if (c->op <= CHECK_SARI) {
		check_shifts[c->op - CHECK_SHLI](m, c->dst, c->a, (unsigned)c->value);
	} else if (c->op <= CHECK_SEXT32) {
		check_twos[c->op - CHECK_NOT32](m, c->dst, c->a);
	} else if (c->op <= CHECK_CALL_INT) {
		check_write_branching(m, c);
	} else if (c->op == CHECK_REMAINDER) {
		vm_masm_srem32(m);
	} else if (c->op == CHECK_DIVIDE) {
		vm_masm_divide(m, (enum vm_masm_division)(c->value % VM_MASM_DIVISION_COUNT), (int)(c->value / VM_MASM_DIVISION_COUNT));
	} else if (c->op <= CHECK_MANY_LABELS) {
		check_write_control(m, c);
	} else if (c->op <= CHECK_FAR_JUMP) {
		check_write_far(m, c);
	} else if (c->op <= CHECK_STORE64_INDEX) {
		check_write_memory(m, c);
	} else if (c->op == CHECK_SCRATCH) {
		/* RUN in the other slot, which is to stay. */
		vm_masm_store_scratch(m, VM_MASM_RUN, 1U - c->shift);
		vm_masm_store_scratch(m, c->a, c->shift);
		vm_masm_load_scratch(m, c->dst, c->shift);
	} else if (c->op == CHECK_CALL) {
		check_write_call(m, c);
	} else if (c->op == CHECK_FRAME) {
		check_write_frame(m, c);
	} else if (c->op == CHECK_NESTED) {
		check_write_nested(check, m);
	} else if (c->op == CHECK_EXIT) {
		/* The code after the jump would store the registers and give another status. */
		vm_masm_mov_imm32(m, VM_MASM_RET, (int32_t)c->value);
		vm_masm_jump(m, exit);
	} else if (c->op == CHECK_PLACES) {
		check_write_places(m, c);
	} else if (c->op == CHECK_FBRANCH || c->op == CHECK_FBRANCH32) {
		check_write_comparison(m, c);
	} else if (c->op == CHECK_F32) {
		check_write_single(m, c);
	} else if (c->op == CHECK_CONVERT) {
		check_write_convert(m, c);
	} else if (c->op >= CHECK_FMOV_FROM) {
		check_write_double(m, c);
	} else {
		/* CHECK_FIND_RESULT. */
		vm_masm_mov_imm32(m, VM_MASM_RET, CHECK_MARK);
	}
}

/*
 * Writes the end of the code right after the entry and another place the
 * entry may go to, each noting itself in the flag's word, and has the entry
 * go to the one the case asks for.
 */
static void
check_write_places(
	struct vm_masm *m,
	struct masm_check_case *c)
{
	vm_masm_label join;

	/* The first place, whose inputs are loaded already. */
	join = vm_masm_label_new(m);
	vm_masm_store32_imm(m, VM_MASM_REGS, (int32_t)(8U * CHECK_FLAG), CHECK_NOT_TAKEN);
	vm_masm_jump(m, join);

	/* The second place, with its own. */
	if (c->value != 0)
		c->body = vm_masm_offset(m);
	check_write_inputs(m);
	vm_masm_store32_imm(m, VM_MASM_REGS, (int32_t)(8U * CHECK_FLAG), CHECK_TAKEN);
	vm_masm_bind(m, join);
}

/*
 * Writes an operation that branches to a label, and what notes in the flag's
 * word which way it went: the label is bound after other code, so a branch
 * that was not resolved is seen.
 */
static void
check_write_branching(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	vm_masm_label taken;
	vm_masm_label join;

	/* The places after the two ways, and after both. */
	taken = vm_masm_label_new(m);
	join = vm_masm_label_new(m);

	/* The operation. */
	switch (c->op) {
	case CHECK_ADD32_OVF:
		vm_masm_add32_ovf(m, c->dst, c->a, c->b, taken);
		break;
	case CHECK_SUB32_OVF:
		vm_masm_sub32_ovf(m, c->dst, c->a, c->b, taken);
		break;
	case CHECK_ADD32I_OVF:
		vm_masm_add32i_ovf(m, c->dst, c->a, (int32_t)c->value, taken);
		break;
	case CHECK_BRANCH:
		vm_masm_branch(m, c->cond, c->a, c->b, taken);
		break;
	case CHECK_BRANCH32:
		vm_masm_branch32(m, c->cond, c->a, c->b, taken);
		break;
	case CHECK_BRANCH_IMM:
		vm_masm_branch_imm(m, c->cond, c->a, (int32_t)c->value, taken);
		break;
	case CHECK_BRANCH32_IMM:
		vm_masm_branch32_imm(m, c->cond, c->a, (int32_t)c->value, taken);
		break;
	default:
		/* CHECK_CALL_INT: the C function's int is in RET's low 32 bits. */
		vm_masm_call(m, CHECK_NEGATIVE_CALLEE, check_address(CHECK_NEGATIVE_CALLEE), 0U, NULL);
		vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_RET, CHECK_NEGATIVE, taken);
		break;
	}

	/* Not taken. */
	vm_masm_store32_imm(m, VM_MASM_REGS, (int32_t)(8U * CHECK_FLAG), CHECK_NOT_TAKEN);
	vm_masm_jump(m, join);

	/* Taken. */
	vm_masm_bind(m, taken);
	vm_masm_store32_imm(m, VM_MASM_REGS, (int32_t)(8U * CHECK_FLAG), CHECK_TAKEN);
	vm_masm_bind(m, join);
}

/* Writes a loop that adds 3 to T1 for each count of T0, or the function of many labels. */
static void
check_write_control(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	vm_masm_label head;
	vm_masm_label done;
	uint32_t i;

	/* The first label: bound before the branch to it in the loops. */
	head = vm_masm_label_new(m);

	/* The branch back while T0 is not 0. */
	if (c->op == CHECK_LOOP_BRANCH) {
		vm_masm_bind(m, head);
		vm_masm_addi(m, VM_MASM_T1, VM_MASM_T1, 3);
		vm_masm_addi(m, VM_MASM_T0, VM_MASM_T0, -1);
		vm_masm_branch_imm(m, VM_MASM_NE, VM_MASM_T0, 0, head);
		return;
	}

	/* The jump back, left forward when T0 is 0. */
	if (c->op == CHECK_LOOP_JUMP) {
		done = vm_masm_label_new(m);
		vm_masm_bind(m, head);
		vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_T0, 0, done);
		vm_masm_addi(m, VM_MASM_T1, VM_MASM_T1, 3);
		vm_masm_addi(m, VM_MASM_T0, VM_MASM_T0, -1);
		vm_masm_jump(m, head);
		vm_masm_bind(m, done);
		return;
	}

	/*
	 * Many labels, all made first, with two branches to each: T1 gets i + 1
	 * for every i that T0 is not, nor is with CHECK_LABELS added.
	 */
	for (i = 1; i < CHECK_LABELS; i++)
		(void)vm_masm_label_new(m);
	for (i = 0; i < CHECK_LABELS; i++) {
		vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_T0, (int32_t)i, head + i);
		vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_T0, (int32_t)(i + CHECK_LABELS), head + i);
		vm_masm_addi(m, VM_MASM_T1, VM_MASM_T1, (int32_t)i + 1);
		vm_masm_bind(m, head + i);
	}
}

/*
 * Writes a branch of the case's kind to a label past a padding of adds that
 * no path runs, forward or back: T1 gets 2 by the way taken and 1 by the
 * other.
 */
static void
check_write_far(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	vm_masm_label target;
	vm_masm_label skip;
	vm_masm_label join;
	uint32_t i;

	/* The target first, marked far when it is past what a short branch may reach. */
	target = vm_masm_label_new(m);
	if (c->value > (int64_t)CHECK_PAD_SHORT)
		vm_masm_far_labels(m);
	skip = vm_masm_label_new(m);
	join = vm_masm_label_new(m);

	/* Back: the target and the padding come first. */
	if (c->shift != 0U) {
		vm_masm_jump(m, skip);
		vm_masm_bind(m, target);
		vm_masm_addi(m, VM_MASM_T1, VM_MASM_T1, 2);
		vm_masm_jump(m, join);
		for (i = 0; i < (uint32_t)c->value; i++)
			vm_masm_addi(m, VM_MASM_T1, VM_MASM_T1, 100);
		vm_masm_bind(m, skip);
	}

	/* The branch of the kind. */
	if (c->op == CHECK_FAR_BRANCH) {
		vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_T0, 5, target);
	} else if (c->op == CHECK_FAR_OVERFLOW) {
		vm_masm_add32_ovf(m, VM_MASM_T4, VM_MASM_T2, VM_MASM_T3, target);
	} else {
		vm_masm_jump(m, target);
	}

	/* The other way. */
	vm_masm_addi(m, VM_MASM_T1, VM_MASM_T1, 1);
	vm_masm_jump(m, join);

	/* Forward: the padding, then the target. */
	if (c->shift == 0U) {
		for (i = 0; i < (uint32_t)c->value; i++)
			vm_masm_addi(m, VM_MASM_T1, VM_MASM_T1, 100);
		vm_masm_bind(m, target);
		vm_masm_addi(m, VM_MASM_T1, VM_MASM_T1, 2);
	}
	vm_masm_bind(m, join);
}

/* Writes a load or a store. */
static void
check_write_memory(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	/* The operation: a register's, a constant's, or with an index. */
	if (c->op <= CHECK_STORE8) {
		check_loads[c->op - CHECK_LOAD64](m, c->dst, c->a, (int32_t)c->value);
	} else if (c->op == CHECK_STORE32_IMM) {
		vm_masm_store32_imm(m, c->a, (int32_t)c->value, c->stored);
	} else if (c->op == CHECK_STORE8_IMM) {
		vm_masm_store8_imm(m, c->a, (int32_t)c->value, (uint8_t)c->stored);
	} else if (c->op == CHECK_LOAD64_INDEX) {
		vm_masm_load64_index(m, c->dst, c->a, c->b, c->shift, (int32_t)c->value);
	} else {
		vm_masm_store64_index(m, c->dst, c->a, c->b, c->shift, (int32_t)c->value);
	}
}

/* Writes a C call with the arguments of a case's list, after TAG and RUN are put in the scratch slots. */
static void
check_write_call(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	struct vm_masm_arg args[VM_MASM_ARGS_MAX];
	unsigned source;
	unsigned i;

	/* What the function finds in the slots. */
	vm_masm_store_scratch(m, VM_MASM_TAG, 0U);
	vm_masm_store_scratch(m, VM_MASM_RUN, 1U);

	/* Each argument from its source. */
	memset(args, 0, sizeof(args));
	for (i = 0; i < c->shift; i++) {
		source = check_source(c, i);
		if (source < CHECK_SOURCE_IMM) {
			args[i].kind = VM_MASM_ARG_REG;
			args[i].reg = (enum vm_masm_reg)source;
		} else if (source < CHECK_SOURCE_SLOT) {
			args[i].kind = VM_MASM_ARG_IMM;
			args[i].value = check_arguments[source - CHECK_SOURCE_IMM];
		} else {
			args[i].kind = VM_MASM_ARG_SCRATCH;
			args[i].value = (int64_t)(source - CHECK_SOURCE_SLOT);
		}
	}

	/* The function, straight or through a register as the range given says. */
	vm_masm_call(m, CHECK_CALLEE, check_address(CHECK_CALLEE), c->shift, args);
}

/*
 * Writes the locals' case: a take of the case's slots, values in the locals and
 * the scratch slots, a C call given a local's address beside registers'
 * values, one given their addresses, which reads and writes them, the loads
 * afterwards, and the drop; then a scratch slot and a call given its address
 * in the frame as the entry built it again.
 */
static void
check_write_frame(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	struct vm_masm_arg args[VM_MASM_ARGS_MAX];
	uint32_t slots;
	uint32_t other;
	uint32_t k;

	/* The case's slots, its second local, and the take. */
	slots = (uint32_t)c->value;
	other = check_frame_other(c);
	vm_masm_frame_take(m, slots);

	/* The first and the last slot, then the other one and the one under test. */
	if (slots != 0U) {
		vm_masm_store_local(m, VM_MASM_TAG, 0U);
		vm_masm_store_local(m, VM_MASM_TAG, slots - 1U);
		vm_masm_store_local(m, VM_MASM_RUN, other);
		vm_masm_store_local(m, c->a, c->shift);
	}

	vm_masm_store_scratch(m, VM_MASM_CONSTS, 0U);
	vm_masm_store_scratch(m, VM_MASM_REGS, 1U);

	/*
	 * A local's address beside registers' values, one of which (T4 on
	 * x86_64, RET on arm64 and riscv64) is in the register that the address
	 * goes to.
	 */
	memset(args, 0, sizeof(args));
	if (slots != 0U) {
		vm_masm_mov_imm(m, VM_MASM_T4, (int64_t)check_mixed_words[0]);
		vm_masm_mov_imm(m, VM_MASM_RET, (int64_t)check_mixed_words[1]);
		vm_masm_mov_imm(m, VM_MASM_T1, (int64_t)check_mixed_words[2]);
		args[0].kind = VM_MASM_ARG_LOCAL;
		args[0].value = (int64_t)c->shift;
		args[1].kind = VM_MASM_ARG_REG;
		args[1].reg = VM_MASM_T4;
		args[2].kind = VM_MASM_ARG_REG;
		args[2].reg = VM_MASM_RET;
		args[3].kind = VM_MASM_ARG_REG;
		args[3].reg = VM_MASM_T1;
		vm_masm_call(m, CHECK_MIXED_CALLEE, check_address(CHECK_MIXED_CALLEE), VM_MASM_ARGS_MAX, args);
	}

	/* The call: the two locals' addresses (the scratch slots' with no local), then the scratch slots'. */
	memset(args, 0, sizeof(args));
	for (k = 0; k < VM_MASM_ARGS_MAX; k++) {
		args[k].kind = VM_MASM_ARG_SCRATCH;
		args[k].value = (int64_t)(k % VM_MASM_SCRATCH_SLOTS);
	}

	if (slots != 0U) {
		args[0].kind = VM_MASM_ARG_LOCAL;
		args[0].value = (int64_t)c->shift;
		args[1].kind = VM_MASM_ARG_LOCAL;
		args[1].value = (int64_t)other;
	}

	vm_masm_call(m, CHECK_CALLEE, check_address(CHECK_CALLEE), VM_MASM_ARGS_MAX, args);

	/* What the locals and the scratch slots hold now, into the spare words. */
	if (slots != 0U) {
		vm_masm_load_local(m, c->dst, c->shift);
		check_write_spare(m, c->dst, 0U);
		vm_masm_load_local(m, c->dst, other);
		check_write_spare(m, c->dst, 1U);
	}

	vm_masm_load_scratch(m, c->dst, 0U);
	check_write_spare(m, c->dst, 2U);
	vm_masm_load_scratch(m, c->dst, 1U);
	check_write_spare(m, c->dst, 3U);
	vm_masm_frame_drop(m, slots);

	/* The frame of the entry again: a scratch slot, and its address to a C function. */
	vm_masm_store_scratch(m, VM_MASM_RUN, 0U);
	vm_masm_load_scratch(m, c->dst, 0U);
	check_write_spare(m, c->dst, 4U);
	args[0].kind = VM_MASM_ARG_SCRATCH;
	args[0].value = 0;
	vm_masm_call(m, CHECK_AFTER_CALLEE, check_address(CHECK_AFTER_CALLEE), 1U, args);
}

/* Writes a register into the spare word, through REGS. */
static void
check_write_spare(
	struct vm_masm *m,
	enum vm_masm_reg reg,
	unsigned word)
{
	vm_masm_store64(m, reg, VM_MASM_REGS, CHECK_SPARE_DISP + (int32_t)(8U * word));
}

/* Gives the second local of a case: the first, or the last where the case's own is the first. */
static uint32_t
check_frame_other(
	const struct masm_check_case *c)
{
	/* No local at all. */
	if (c->value == 0)
		return 0;

	/* The other end. */
	if (c->shift == 0U)
		return (uint32_t)c->value - 1U;
	return 0;
}

/* Writes a call of the inner machine code as its entry is called from C. */
static void
check_write_nested(
	struct masm_check *check,
	struct vm_masm *m)
{
	struct vm_masm_arg args[VM_MASM_ARGS_MAX];
	uint64_t address;
	unsigned i;

	/* What the slots are to hold still after the call. */
	vm_masm_store_scratch(m, VM_MASM_TAG, 0U);
	vm_masm_store_scratch(m, VM_MASM_RUN, 1U);

	/* The run, the registers (the spare word), the constants and the target: all others than the outer code's. */
	memset(args, 0, sizeof(args));
	for (i = 0; i < VM_MASM_ARGS_MAX; i++)
		args[i].kind = VM_MASM_ARG_IMM;
	args[1].value = (int64_t)(uintptr_t)&check->words[CHECK_SPARE];
	args[3].value = (int64_t)((uintptr_t)check->inner + check->inner_body);

	/* The call; the status's high half is not said to be anything. */
	address = (uint64_t)(uintptr_t)wb_os_code_entry(check->inner);
	vm_masm_call(m, CHECK_INNER, address, VM_MASM_ARGS_MAX, args);
	vm_masm_zext32(m, VM_MASM_RET, VM_MASM_RET);
}

/* Writes an operation on doubles that does not branch. */
static void
check_write_double(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	int32_t disp;

	/* The operation. */
	switch (c->op) {
	case CHECK_FMOV_FROM:
		vm_masm_fmov_from(m, c->fdst, c->a);
		break;
	case CHECK_FMOV_TO:
		vm_masm_fmov_to(m, c->dst, c->fa);
		break;
	case CHECK_FNEG:
		vm_masm_fneg(m, c->fdst, c->fa);
		break;
	case CHECK_FCVT_FROM_I32:
		vm_masm_fcvt_from_i32(m, c->fdst, c->a);
		break;
	case CHECK_FCVT_TO_I32:
		/* The high half is not said to be anything. */
		vm_masm_fcvt_to_i32(m, c->dst, c->fa);
		vm_masm_zext32(m, c->dst, c->dst);
		break;
	case CHECK_FLOAD_CONST:
		vm_masm_fload_const(m, c->fdst, (uint32_t)c->value);
		break;
	case CHECK_FSQRT:
		vm_masm_fsqrt(m, c->fdst, c->fa);
		break;
	case CHECK_FMEMORY:
		/* The word fa came from, loaded into fdst and stored in the flag's word. */
		disp = check_double_disp(c->fa);
		vm_masm_fload64(m, c->fdst, VM_MASM_REGS, disp);
		vm_masm_fstore64(m, c->fdst, VM_MASM_REGS, (int32_t)(8U * CHECK_FLAG));
		break;
	default:
		/* The arithmetic. */
		check_doubles_of[c->op - CHECK_FADD](m, c->fdst, c->fa, c->fb);
		break;
	}
}

/*
 * Writes a comparison of doubles or singles, and what notes in the flag's word
 * which way it went.  Singles are loaded from the words the double registers
 * came from, and the doubles loaded back afterwards.
 */
static void
check_write_comparison(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	vm_masm_label taken;
	vm_masm_label join;
	int32_t disp_a;
	int32_t disp_b;

	/* The places of the two inputs' words. */
	disp_a = check_double_disp(c->fa);
	disp_b = check_double_disp(c->fb);

	/* The comparison. */
	taken = vm_masm_label_new(m);
	join = vm_masm_label_new(m);
	if (c->op == CHECK_FBRANCH32) {
		vm_masm_fload32(m, c->fa, VM_MASM_REGS, disp_a);
		vm_masm_fload32(m, c->fb, VM_MASM_REGS, disp_b);
		vm_masm_fbranch32(m, c->fcond, c->fa, c->fb, taken);
	} else {
		vm_masm_fbranch(m, c->fcond, c->fa, c->fb, taken);
	}

	/* Not taken. */
	vm_masm_store32_imm(m, VM_MASM_REGS, (int32_t)(8U * CHECK_FLAG), CHECK_NOT_TAKEN);
	vm_masm_jump(m, join);

	/* Taken. */
	vm_masm_bind(m, taken);
	vm_masm_store32_imm(m, VM_MASM_REGS, (int32_t)(8U * CHECK_FLAG), CHECK_TAKEN);
	vm_masm_bind(m, join);

	/* The inputs as doubles again, for the store of every register. */
	if (c->op == CHECK_FBRANCH32) {
		vm_masm_fload64(m, c->fa, VM_MASM_REGS, disp_a);
		vm_masm_fload64(m, c->fb, VM_MASM_REGS, disp_b);
	}
}

/*
 * Writes an operation on singles: the inputs loaded from the words the double
 * registers came from, the result moved to dst with a NaN made the canonical
 * one, the result's register given that, and the inputs' registers their
 * doubles again.
 */
static void
check_write_single(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	int32_t disp_a;
	int32_t disp_b;

	/* The inputs as singles. */
	disp_a = check_double_disp(c->fa);
	disp_b = check_double_disp(c->fb);
	vm_masm_fload32(m, c->fa, VM_MASM_REGS, disp_a);
	vm_masm_fload32(m, c->fb, VM_MASM_REGS, disp_b);

	/* The operation. */
	if (c->value == (int64_t)CHECK_SINGLE_SQRT) {
		vm_masm_fsqrt32(m, c->fdst, c->fa);
	} else {
		vm_masm_farith32(m, (enum vm_masm_arithmetic)c->value, c->fdst, c->fa, c->fb);
	}

	/* Its bits in dst and the result's register. */
	check_write_single_result(m, c->dst, c->fdst);

	/* The inputs' registers, but the result's, hold their doubles again. */
	if (c->fa != c->fdst)
		vm_masm_fload64(m, c->fa, VM_MASM_REGS, disp_a);
	if (c->fb != c->fdst)
		vm_masm_fload64(m, c->fb, VM_MASM_REGS, disp_b);
}

/*
 * Gives the single in src's bits to dst and back to src, the canonical NaN's
 * where it is unordered with itself.
 */
static void
check_write_single_result(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	vm_masm_label done;

	/* The bits, the canonical NaN's for a NaN. */
	done = vm_masm_label_new(m);
	vm_masm_fmov32_to(m, dst, src);
	vm_masm_fbranch32(m, VM_MASM_FEQ, src, src, done);
	vm_masm_mov_imm32(m, dst, CHECK_SINGLE_NAN);
	vm_masm_bind(m, done);
	vm_masm_fmov_from(m, src, dst);
}

/*
 * Writes a conversion: a single is loaded from the words the double registers
 * came from (the input's register gets its double again when it is not the
 * result's), and a single result is given as check_write_single_result does.
 */
static void
check_write_convert(
	struct vm_masm *m,
	const struct masm_check_case *c)
{
	int32_t disp;

	/* The operation. */
	switch (c->value) {
	case CHECK_CONVERT_PROMOTE:
		disp = check_double_disp(c->fa);
		vm_masm_fload32(m, c->fa, VM_MASM_REGS, disp);
		vm_masm_fpromote(m, c->fdst, c->fa);
		if (c->fa != c->fdst)
			vm_masm_fload64(m, c->fa, VM_MASM_REGS, disp);
		break;
	case CHECK_CONVERT_DEMOTE:
		vm_masm_fdemote(m, c->fdst, c->fa);
		check_write_single_result(m, c->dst, c->fdst);
		break;
	case CHECK_CONVERT_FROM_I64:
		vm_masm_fcvt_from_i64(m, c->fdst, c->a);
		break;
	case CHECK_CONVERT_FROM_I64_SINGLE:
		vm_masm_fcvt32_from_i64(m, c->fdst, c->a);
		check_write_single_result(m, c->dst, c->fdst);
		break;
	default:
		/* CHECK_CONVERT_TO_I64. */
		vm_masm_fcvt_to_i64(m, c->dst, c->fa);
		break;
	}
}

/* Gives the displacement from REGS of the word a double register was loaded from. */
static int32_t
check_double_disp(
	enum vm_masm_freg reg)
{
	unsigned word;

	/* The registers from T1 on are the double registers' (check_put). */
	word = CHECK_IN + (unsigned)VM_MASM_T1 + (unsigned)reg - (unsigned)VM_MASM_T0;
	return (int32_t)(8U * word);
}

/*
 * Seals the region, runs every function that waits with each of its inputs,
 * and empties the region and the list: 0, or 1 with the detail set.
 */
static int
check_run_all(
	struct masm_check *check)
{
	uint32_t input;
	unsigned i;
	int failed;
	int error;

	/* The code executable. */
	error = vm_jit_region_seal(&check->region, 1, CHECK_NOW);
	if (error != 0)
		return check_fail_error(check, error);

	/* The runs. */
	for (i = 0; i < check->count; i++) {
		for (input = 0; input < check->cases[i].inputs; input++) {
			failed = check_run(check, &check->cases[i], input);
			if (failed != 0)
				return failed;
		}
	}

	/* The region empty again, at the same addresses. */
	error = vm_jit_region_flush(&check->region, 1, CHECK_NOW);
	if (error != 0)
		return check_fail_error(check, error);
	check->count = 0;

	/* Succeeded: every function did what the model did. */
	return 0;
}

/* Runs a case's function once and compares what it left with the model: 0, or 1 with the detail set. */
static int
check_run(
	struct masm_check *check,
	const struct masm_check_case *c,
	uint32_t input)
{
	uint64_t *registers;
	uint64_t *expected;
	enum vm_masm_reg home;
	uint32_t undefined;
	unsigned reg;
	unsigned lost;
	unsigned f;
	int want;
	int status;
	int different;
	int wrong;
	int not_number;
	int not_expected;

	/* The registers' values and the memory before the run. */
	check_set_inputs(check, c, input);
	registers = &check->words[CHECK_REGISTERS];
	for (reg = (unsigned)VM_MASM_T0; reg <= (unsigned)VM_MASM_RET; reg++)
		registers[CHECK_IN + reg - (unsigned)VM_MASM_T0] = check_get(check, (enum vm_masm_reg)reg);

	/* The model: the memory and the registers after it, and the registers it says nothing of. */
	memcpy(check->expected, check->words, sizeof(check->expected));
	expected = &check->expected[CHECK_REGISTERS];
	undefined = check_model(check, c);
	if (c->op != CHECK_EXIT) {
		for (reg = 0; reg < (unsigned)VM_MASM_REG_COUNT; reg++)
			expected[CHECK_OUT + reg] = check_get(check, (enum vm_masm_reg)reg);
	}

	/* The status: a constant, but for the exit's own test. */
	want = CHECK_STATUS;
	if (c->op == CHECK_EXIT)
		want = (int)c->value;

	/* The machine code. */
	status = check_enter(check, c);
	check->runs++;

	/* The registers of C given back, and the status. */
	lost = check_lost(check);
	if (lost != CHECK_LOST_NONE)
		return check_fail_lost(check, c, input, lost);
	if (status != want)
		return check_fail_case(check, c, input);

	/* A register that is not defined may hold anything. */
	for (reg = 0; reg < (unsigned)VM_MASM_REG_COUNT; reg++) {
		home = check_home(check, (enum vm_masm_reg)reg);
		if ((undefined & (1U << (unsigned)home)) != 0U)
			expected[CHECK_OUT + reg] = registers[CHECK_OUT + reg];
	}

	/* Which NaN the arithmetic, the square root and the conversion to a double give is the machine's. */
	if ((c->op >= CHECK_FADD && c->op <= CHECK_FSQRT) || (c->op == CHECK_CONVERT && c->value == CHECK_CONVERT_PROMOTE)) {
		f = CHECK_OUT_DOUBLES + (unsigned)c->fdst;
		not_number = check_is_nan(registers[f]);
		not_expected = check_is_nan(expected[f]);
		if (not_number != 0 && not_expected != 0)
			expected[f] = registers[f];
	}

	/* The whole block. */
	different = memcmp(check->words, check->expected, sizeof(check->words));
	if (different != 0)
		return check_fail_case(check, c, input);

	/* What a called C function was given. */
	if (c->op == CHECK_CALL) {
		wrong = check_seen_arguments(check, c);
		if (wrong != 0)
			return check_fail_case(check, c, input);
	}
	if (c->op == CHECK_FRAME) {
		wrong = check_seen_frame(check, c);
		if (wrong != 0)
			return check_fail_case(check, c, input);
	}

	/* Succeeded: the code did what the model did. */
	return 0;
}

/*
 * Calls a case's code through the guard and gives its status.  The guard has
 * no type mark before it for a sanitizer to read.
 */
PORTABLE_NO_SANITIZE_FUNCTION
static int
check_enter(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	check_guard guard;
	wb_os_function code;
	const unsigned char *target;
	void *run;
	int status;

	/* The guard as the function it is, the code it calls, and where that goes after the entry. */
	guard = (check_guard)wb_os_code_entry(check->guard);
	code = wb_os_code_entry(c->place);
	target = (const unsigned char *)c->place + c->body;

	/* RUN holds any value: nothing is read through it but where a case sets it for that. */
	run = (void *)(uintptr_t)check->values[VM_MASM_RUN];

	/* Runs the machine code. */
	status = guard(run, &check->words[CHECK_REGISTERS], check_table(check, c), target, code);
	return status;
}

/*
 * Gives the place in the guard's list of the first register or mode that the
 * code entered last did not give back, or CHECK_LOST_NONE when it gave all
 * back.
 */
static unsigned
check_lost(
	const struct masm_check *check)
{
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_SYSV || VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
	/*
	 * The bits of each mode that a function leaves as they are.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 1 (MXCSR: bits 0 to 5 are the exceptions
	 * seen, the rest the controls; EFLAGS: DF is bit 10).
	 */
	static const uint64_t masks[CHECK_MODES] = {
		UINT64_C(0xffffffc0),
		UINT64_C(0xffff),
		UINT64_C(0x400)
	};
#elif VM_MASM_ARCH == VM_MASM_ARCH_ARM64
	/* FPCR is all controls: what a function sees is what it leaves. */
	static const uint64_t masks[CHECK_MODES] = {
		UINT64_MAX
	};
#elif VM_MASM_ARCH == VM_MASM_ARCH_RISCV64
	/*
	 * The rounding mode in fcsr is the caller's; the exceptions seen are not.
	 * Values referenced: The RISC-V Instruction Set Manual, Volume I (version
	 * 20240411) (fcsr: bits 0 to 4 are the exceptions seen, bits 5 to 7 the
	 * rounding mode).
	 */
	static const uint64_t masks[CHECK_MODES] = {
		UINT64_C(0xe0)
	};
#endif
	uint64_t changed;
	unsigned i;

	/* The registers that held marks. */
	for (i = 0; i < CHECK_KEPT; i++) {
		if (check->kept[CHECK_KEPT_SEEN + i] != check->kept[CHECK_KEPT_MARKS + i])
			return i;
	}

	/* The stack pointer, which is the caller's own. */
	if (check->kept[CHECK_KEPT_SEEN + CHECK_KEPT] != check->kept[CHECK_KEPT])
		return CHECK_KEPT;

	/* The modes. */
	for (i = 0; i < CHECK_MODES; i++) {
		changed = check->kept[CHECK_KEPT_MODES + i] ^ check->kept[CHECK_KEPT_MODES_SEEN + i];
		if ((changed & masks[i]) != 0U)
			return CHECK_KEPT_ALL + i;
	}

	/* All are as they were. */
	return CHECK_LOST_NONE;
}

/* Gives the constant table a case's code is entered with: the far one for a far entry, else the block's. */
static uint64_t *
check_table(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	if (c->entry != 0U)
		return check->far_consts;
	return &check->words[CHECK_CONSTS];
}

/*
 * Sets the model's registers, and the memory a case reads, for one of its
 * runs: values at the edges and at random, changed so that the operation's
 * conditions hold and that every way of it is taken.
 */
static void
check_set_inputs(
	struct masm_check *check,
	const struct masm_check_case *c,
	uint32_t input)
{
	uint64_t *consts;
	uint64_t value;
	unsigned reg;
	int is_free;

	/* The fixed registers with addresses and the tag. */
	consts = check_table(check, c);
	check_set(check, VM_MASM_REGS, (uint64_t)(uintptr_t)&check->words[CHECK_REGISTERS]);
	check_set(check, VM_MASM_CONSTS, (uint64_t)(uintptr_t)consts);
	check_set(check, VM_MASM_TAG, VM_MASM_TAG_VALUE);

	/* The others: any value, and for a call values that are surely apart. */
	for (reg = 0; reg < (unsigned)VM_MASM_REG_COUNT; reg++) {
		is_free = check_is_free((enum vm_masm_reg)reg);
		if (is_free == 0)
			continue;

		/* The value. */
		if (c->op == CHECK_CALL || c->op == CHECK_FRAME) {
			value = check_random(check);
		} else {
			value = check_pick(check);
		}
		check_set(check, (enum vm_masm_reg)reg, value);
	}

	/* What the operation's kind asks for. */
	if ((c->op >= CHECK_ADD && c->op <= CHECK_ROTR) ||
	    (c->op >= CHECK_ADD32_OVF && c->op <= CHECK_BRANCH32 && c->op != CHECK_ADD32I_OVF)) {
		/* Two inputs that are equal, or equal but for the high half, in some of the runs. */
		is_free = check_is_free(c->b);
		value = check_get(check, c->a);
		if (is_free != 0 && input % 4U == 1U) {
			check_set(check, c->b, value);
		} else if (is_free != 0 && input % 4U == 2U) {
			check_set(check, c->b, value ^ VM_MASM_TAG_VALUE);
		}
	} else if (c->op == CHECK_BRANCH_IMM || c->op == CHECK_BRANCH32_IMM) {
		/* The constant itself, or with another high half, in some of the runs. */
		is_free = check_is_free(c->a);
		if (is_free != 0 && input % 4U == 1U) {
			check_set(check, c->a, (uint64_t)c->value);
		} else if (is_free != 0 && input % 4U == 2U) {
			check_set(check, c->a, (uint64_t)c->value ^ VM_MASM_TAG_VALUE);
		}
	} else if (c->op == CHECK_REMAINDER) {
		/* The caller's promise: T0 not negative and T1 positive, whatever their high halves. */
		value = check_get(check, VM_MASM_T0) & ~UINT64_C(0x80000000);
		check_set(check, VM_MASM_T0, value);
		value = check_get(check, VM_MASM_T1) & ~UINT64_C(0x80000000);
		if ((uint32_t)value == 0U)
			value |= 3U;
		check_set(check, VM_MASM_T1, value);
	} else if (c->op == CHECK_DIVIDE) {
		check_set_division(check, c, input);
	} else if (c->op == CHECK_LOOP_BRANCH || c->op == CHECK_LOOP_JUMP) {
		/* The loop's count, at least 1. */
		value = check_random(check);
		check_set(check, VM_MASM_T0, 1U + value % 50U);
	} else if (c->op == CHECK_MANY_LABELS) {
		/* What each branch waits for, and some that none does. */
		check_set(check, VM_MASM_T0, input % (2U * CHECK_LABELS + 4U));
	} else if (c->op >= CHECK_FAR_BRANCH && c->op <= CHECK_FAR_JUMP) {
		/* The branch's way taken in every other run: T0 is 5 or not, and T2 and T3 overflow or not. */
		check_set(check, VM_MASM_T0, 5U + input % 2U);
		if (input % 2U == 1U) {
			check_set(check, VM_MASM_T2, UINT64_C(0x7fffffff));
			check_set(check, VM_MASM_T3, UINT64_C(1));
		} else {
			check_set(check, VM_MASM_T2, UINT64_C(3));
			check_set(check, VM_MASM_T3, UINT64_C(4));
		}
	} else if (c->op >= CHECK_LOAD64 && c->op <= CHECK_STORE64_INDEX) {
		check_set_address(check, c, input);
	} else if (c->op >= CHECK_FMOV_FROM) {
		check_set_doubles(check, c, input);
	}
}

/*
 * Sets the registers the double ones are loaded from and the table's doubles
 * for a run: any doubles, the same one twice in some of the runs, and for the
 * conversion to an int32 one whose whole part is an int32's value.
 */
static void
check_set_doubles(
	struct masm_check *check,
	const struct masm_check_case *c,
	uint32_t input)
{
	uint64_t bits;
	uint64_t whole;
	uint64_t chosen;
	uint32_t low;
	double value;
	unsigned f;

	/* The double registers' values. */
	for (f = 0; f < (unsigned)VM_MASM_FREG_COUNT; f++) {
		bits = check_pick_double(check);
		check->doubles[f] = bits;
	}

	/*
	 * For the singles, whose edges are rarely the low half of a double's: any
	 * high half, which the code is not to read, and a low half at the edges in
	 * half of the runs.
	 */
	if (c->op == CHECK_F32 || c->op == CHECK_FBRANCH32 || (c->op == CHECK_CONVERT && c->value == CHECK_CONVERT_PROMOTE)) {
		for (f = 0; f < (unsigned)VM_MASM_FREG_COUNT; f++) {
			bits = check_random(check);
			chosen = check_random(check);
			low = (uint32_t)(chosen >> 32);
			if ((chosen & 1U) != 0U)
				low = check_float_edges[(chosen >> 8) % CHECK_COUNT(check_float_edges)];
			check->doubles[f] = (bits & ~UINT64_C(0xffffffff)) | low;
		}
	}

	/* Two inputs that are the same. */
	if (input % 8U == 7U)
		check->doubles[c->fb] = check->doubles[c->fa];

	/* An int32 and a part of 1 that goes away from 0. */
	if (c->op == CHECK_FCVT_TO_I32) {
		whole = check_extend(check_pick(check));
		value = (double)(int64_t)whole;
		if ((int64_t)whole < 0) {
			value -= 0.25 * (double)(input % 4U);
		} else {
			value += 0.25 * (double)(input % 4U);
		}
		bits = check_double_bits(value);
		check->doubles[c->fa] = bits;
	}

	/* For a demotion, in half of the runs a double near a single: a single's value with low bits of its own. */
	if (c->op == CHECK_CONVERT && c->value == CHECK_CONVERT_DEMOTE && input % 2U != 0U) {
		chosen = check_random(check);
		low = (uint32_t)(chosen >> 32);
		value = (double)check_float_of(low);
		bits = check_double_bits(value);
		check->doubles[c->fa] = bits | (chosen & UINT64_C(0x3fffffff));
	}

	/* For an int64, one and a part of 1 that goes away from 0, kept in its range. */
	if (c->op == CHECK_CONVERT && c->value == CHECK_CONVERT_TO_I64) {
		whole = check_pick(check);
		value = (double)(int64_t)whole;
		if ((int64_t)whole < 0) {
			value -= 0.25 * (double)(input % 4U);
		} else {
			value += 0.25 * (double)(input % 4U);
		}
		if (value >= CHECK_INT64_DOUBLE_END)
			value = CHECK_INT64_DOUBLE_MAX;
		bits = check_double_bits(value);
		check->doubles[c->fa] = bits;
	}

	/* The registers they come from. */
	for (f = 0; f < (unsigned)VM_MASM_FREG_COUNT; f++)
		check_set(check, (enum vm_masm_reg)((unsigned)VM_MASM_T1 + f), check->doubles[f]);

	/* The constant table's. */
	bits = check_pick_double(check);
	check->words[CHECK_CONSTS + CHECK_CONST_DOUBLE] = bits;
	bits = check_pick_double(check);
	check->words[CHECK_CONSTS + CHECK_CONST_DOUBLE_FAR] = bits;

	/* A far entry's, in the table of its own. */
	if (c->op == CHECK_FLOAD_CONST && c->entry != 0U) {
		bits = check_pick_double(check);
		check->far_consts[c->entry] = bits;
	}
}

/*
 * Gives a division's T0 and T1 the values its caller promises: T1 is not 0 in
 * the width divided, and for the signed kinds not -1; in one run of four T0 is
 * the width's smallest signed number.  A 32-bit division keeps the random high
 * halves, which it is not to read.
 */
static void
check_set_division(
	struct masm_check *check,
	const struct masm_check_case *c,
	uint32_t input)
{
	uint64_t dividend;
	uint64_t divisor;
	uint64_t mask;
	uint64_t smallest;
	enum vm_masm_division kind;
	int is_signed;

	/* The kind, and the bits and smallest number of the width. */
	kind = (enum vm_masm_division)(c->value % VM_MASM_DIVISION_COUNT);
	mask = UINT64_C(0xffffffff);
	smallest = UINT64_C(0x80000000);
	if (c->value >= VM_MASM_DIVISION_COUNT) {
		mask = UINT64_C(0xffffffffffffffff);
		smallest = UINT64_C(0x8000000000000000);
	}

	/* Whether the kind reads its operands as signed. */
	is_signed = 0;
	if (kind == VM_MASM_DIVS || kind == VM_MASM_REMS)
		is_signed = 1;

	/* A divisor the caller could give. */
	divisor = check_get(check, VM_MASM_T1);
	if ((divisor & mask) == 0U)
		divisor |= 3U;
	if (is_signed != 0 && (divisor & mask) == mask)
		divisor &= ~UINT64_C(1);
	check_set(check, VM_MASM_T1, divisor);

	/* The smallest number to divide, in some of the runs. */
	if (input % 4U != 0U)
		return;
	dividend = check_get(check, VM_MASM_T0);
	dividend = (dividend & ~mask) | smallest;
	check_set(check, VM_MASM_T0, dividend);
}

/*
 * Gives a load's or a store's base, or its index when the base is fixed, the
 * value that brings the address to a word of the block, and puts a new value
 * in that word.
 */
static void
check_set_address(
	struct masm_check *check,
	const struct masm_check_case *c,
	uint32_t input)
{
	/* What undoes a multiplication by 1 plus an index's scale (3, 5 and 9; none for 2) modulo 2 to the 64. */
	static const uint64_t inverses[] = {
		UINT64_C(0),
		UINT64_C(0xaaaaaaaaaaaaaaab),
		UINT64_C(0xcccccccccccccccd),
		UINT64_C(0x8e38e38e38e38e39)
	};
	uint64_t block;
	uint64_t target;
	uint64_t rest;
	enum vm_masm_reg base_home;
	enum vm_masm_reg index_home;
	unsigned size;
	int base_free;

	/* The address: the target word, at each part of it that the operation's size has in turn. */
	size = check_sizes[c->op - CHECK_LOAD64];
	block = (uint64_t)(uintptr_t)check->words;
	target = block + 8U * CHECK_TARGET + (uint64_t)(input % (8U / size)) * size;
	base_free = check_is_free(c->a);

	/* No index: the base is what the displacement leaves, or gives the address itself. */
	if (c->op < CHECK_LOAD64_INDEX) {
		if (base_free != 0) {
			check_set(check, c->a, target - (uint64_t)c->value);
		} else {
			target = check_get(check, c->a) + (uint64_t)c->value;
		}

		/* The word there (the function's own inputs are written over it afterwards). */
		check->words[(target - block) / 8U] = check_pick(check);
		return;
	}

	/* The word the index reaches. */
	check->words[CHECK_TARGET] = check_pick(check);
	rest = target - (uint64_t)c->value;
	base_home = check_home(check, c->a);
	index_home = check_home(check, c->b);

	/* The base and the index in one register: it is taken 2, 3, 5 or 9 times (2 of an even rest). */
	if (base_home == index_home) {
		if (c->shift == 0U) {
			check_set(check, c->a, rest / 2U);
		} else {
			check_set(check, c->a, rest * inverses[c->shift]);
		}
		return;
	}

	/* A free base takes what any index leaves; a fixed one leaves the index a multiple of its scale. */
	if (base_free != 0) {
		check_set(check, c->a, rest - (check_get(check, c->b) << c->shift));
	} else {
		check_set(check, c->b, (rest - check_get(check, c->a)) >> c->shift);
	}
}

/*
 * Does a case's operation in C, on the model's registers and the expected
 * memory, and gives the registers it leaves undefined (bits of their homes).
 */
static uint32_t
check_model(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t *expected;
	uint64_t a;
	uint64_t b;
	uint64_t result;
	uint32_t undefined;
	uint32_t i;
	uint32_t mark;

	/* The inputs, before any register changes. */
	expected = &check->expected[CHECK_REGISTERS];
	a = check_get(check, c->a);
	b = check_get(check, c->b);
	undefined = 0;

	/* The operation, those of a run together. */
	if (c->op <= CHECK_SEXT32) {
		result = check_result(c, a, b);
		check_set(check, c->dst, result);
	} else if (c->op <= CHECK_CALL_INT) {
		undefined = check_model_branching(check, c);
	} else if (c->op == CHECK_REMAINDER) {
		/* T0 by T1, both without a sign here; T2 is lost. */
		a = check_get(check, VM_MASM_T0);
		b = check_get(check, VM_MASM_T1);
		check_set(check, VM_MASM_T0, (uint32_t)a % (uint32_t)b);
		undefined = 1U << (unsigned)VM_MASM_T2;
	} else if (c->op == CHECK_DIVIDE) {
		/* T0 by T1; T2 is lost. */
		a = check_get(check, VM_MASM_T0);
		b = check_get(check, VM_MASM_T1);
		result = check_quotient(c, a, b);
		check_set(check, VM_MASM_T0, result);
		undefined = 1U << (unsigned)VM_MASM_T2;
	} else if (c->op <= CHECK_LOOP_JUMP) {
		/* 3 for each count, which ends at 0. */
		result = check_get(check, VM_MASM_T1) + 3U * check_get(check, VM_MASM_T0);
		check_set(check, VM_MASM_T1, result);
		check_set(check, VM_MASM_T0, 0);
	} else if (c->op == CHECK_MANY_LABELS) {
		/* The sum of 1 to the labels, but for the one T0 jumped over. */
		a = check_get(check, VM_MASM_T0);
		result = check_get(check, VM_MASM_T1);
		for (i = 0; i < CHECK_LABELS; i++) {
			if (a != i && a != i + CHECK_LABELS)
				result += i + 1U;
		}
		check_set(check, VM_MASM_T1, result);
	} else if (c->op <= CHECK_FAR_JUMP) {
		undefined = check_model_far(check, c);
	} else if (c->op <= CHECK_STORE64_INDEX) {
		check_model_memory(check, c);
	} else if (c->op == CHECK_SCRATCH) {
		/* The slot and the other one. */
		expected[CHECK_SLOTS + c->shift] = a;
		expected[CHECK_SLOTS + 1U - c->shift] = check_get(check, VM_MASM_RUN);
		check_set(check, c->dst, a);
	} else if (c->op == CHECK_CALL) {
		undefined = check_model_call(check, c);
	} else if (c->op == CHECK_FRAME) {
		undefined = check_model_frame(check, c);
	} else if (c->op == CHECK_NESTED) {
		/* The mark in the spare word, the slots as they were, the status in RET, and every temporary lost. */
		mark = CHECK_MARK;
		memcpy(&check->expected[CHECK_SPARE], &mark, sizeof(mark));
		expected[CHECK_SLOTS] = check_get(check, VM_MASM_TAG);
		expected[CHECK_SLOTS + 1U] = check_get(check, VM_MASM_RUN);
		check_set(check, VM_MASM_RET, CHECK_STATUS);
		for (i = (uint32_t)VM_MASM_T0; i <= (uint32_t)VM_MASM_T5; i++)
			undefined |= 1U << i;
		undefined &= ~(1U << (unsigned)check->result_home);
	} else if (c->op == CHECK_PLACES) {
		/* The flag of the place the entry goes to. */
		mark = CHECK_NOT_TAKEN + (uint32_t)c->value;
		memcpy(&expected[CHECK_FLAG], &mark, sizeof(mark));
	} else if (c->op >= CHECK_FMOV_FROM) {
		check_model_double(check, c);
	}

	/* The registers the operation says nothing of. */
	return undefined;
}

/* Does an operation that branches in C, with the flag's word, and gives the registers it leaves undefined. */
static uint32_t
check_model_branching(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t a;
	uint64_t b;
	uint32_t flag;
	uint32_t undefined;
	int64_t exact;
	unsigned reg;
	int taken;

	/* The inputs: two registers, or a register and a constant. */
	a = check_get(check, c->a);
	b = check_get(check, c->b);
	if (c->op == CHECK_ADD32I_OVF || c->op == CHECK_BRANCH_IMM || c->op == CHECK_BRANCH32_IMM)
		b = (uint64_t)c->value;
	undefined = 0;
	taken = 0;

	/* The operation. */
	if (c->op <= CHECK_ADD32I_OVF) {
		/* The exact sum or difference of the two as int32 values. */
		exact = (int64_t)check_extend(a) + (int64_t)check_extend(b);
		if (c->op == CHECK_SUB32_OVF)
			exact = (int64_t)check_extend(a) - (int64_t)check_extend(b);

		/* One that is no int32 is an overflow, and the result is then undefined. */
		if (exact < INT32_MIN || exact > INT32_MAX) {
			taken = 1;
			undefined = 1U << (unsigned)check_home(check, c->dst);
		} else {
			check_set(check, c->dst, (uint64_t)exact & UINT64_C(0xffffffff));
		}
	} else if (c->op == CHECK_BRANCH || c->op == CHECK_BRANCH_IMM) {
		taken = check_condition(c->cond, a, b);
	} else if (c->op == CHECK_BRANCH32 || c->op == CHECK_BRANCH32_IMM) {
		/* The same sign extension keeps the order of the low halves, with a sign and without. */
		taken = check_condition(c->cond, check_extend(a), check_extend(b));
	} else {
		/* The C function's result is the constant, and every register it may lose is lost. */
		taken = 1;
		for (reg = (unsigned)VM_MASM_T0; reg <= (unsigned)VM_MASM_RET; reg++)
			undefined |= 1U << reg;
	}

	/* The flag's low half, as the code stores it. */
	flag = CHECK_NOT_TAKEN;
	if (taken != 0)
		flag = CHECK_TAKEN;
	memcpy(&check->expected[CHECK_REGISTERS + CHECK_FLAG], &flag, sizeof(flag));

	/* The registers the operation says nothing of. */
	return undefined;
}

/* Does a far branch in C: T1's sum, and T4 with an overflow's add; gives the registers left undefined. */
static uint32_t
check_model_far(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t value;
	int64_t exact;
	uint32_t undefined;
	int taken;

	/* Which way the branch goes. */
	undefined = 0;
	taken = 1;
	if (c->op == CHECK_FAR_BRANCH) {
		value = check_get(check, VM_MASM_T0);
		taken = check_condition(VM_MASM_EQ, check_extend(value), 5U);
	} else if (c->op == CHECK_FAR_OVERFLOW) {
		exact = (int64_t)check_extend(check_get(check, VM_MASM_T2)) +
		    (int64_t)check_extend(check_get(check, VM_MASM_T3));
		taken = 0;
		if (exact < INT32_MIN || exact > INT32_MAX) {
			taken = 1;
			undefined = 1U << (unsigned)check_home(check, VM_MASM_T4);
		} else {
			check_set(check, VM_MASM_T4, (uint64_t)exact & UINT64_C(0xffffffff));
		}
	}

	/* What the way adds. */
	value = check_get(check, VM_MASM_T1) + 1U;
	if (taken != 0)
		value++;
	check_set(check, VM_MASM_T1, value);

	/* The registers the branch says nothing of. */
	return undefined;
}

/* Does a load or a store in C, on the expected memory. */
static void
check_model_memory(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	unsigned char *bytes;
	uint64_t address;
	uint64_t value64;
	uint32_t value32;

	/* The address in the expected block as in the real one. */
	address = check_get(check, c->a) + (uint64_t)c->value;
	if (c->op >= CHECK_LOAD64_INDEX)
		address += check_get(check, c->b) << c->shift;
	bytes = (unsigned char *)check->expected + (size_t)(address - (uint64_t)(uintptr_t)check->words);
	value64 = check_get(check, c->dst);
	value32 = (uint32_t)value64;

	/* The operation. */
	switch (c->op) {
	case CHECK_LOAD64:
	case CHECK_LOAD64_INDEX:
		memcpy(&value64, bytes, sizeof(value64));
		check_set(check, c->dst, value64);
		break;
	case CHECK_LOAD32U:
		memcpy(&value32, bytes, sizeof(value32));
		check_set(check, c->dst, value32);
		break;
	case CHECK_LOAD32S:
		memcpy(&value32, bytes, sizeof(value32));
		check_set(check, c->dst, check_extend(value32));
		break;
	case CHECK_LOAD8U:
		check_set(check, c->dst, bytes[0]);
		break;
	case CHECK_STORE64:
	case CHECK_STORE64_INDEX:
		memcpy(bytes, &value64, sizeof(value64));
		break;
	case CHECK_STORE32:
		memcpy(bytes, &value32, sizeof(value32));
		break;
	case CHECK_STORE8:
		bytes[0] = (unsigned char)(value32 & 0xffU);
		break;
	case CHECK_STORE32_IMM:
		memcpy(bytes, &c->stored, sizeof(c->stored));
		break;
	default:
		/* CHECK_STORE8_IMM. */
		bytes[0] = (unsigned char)((uint32_t)c->stored & 0xffU);
		break;
	}
}

/*
 * Does a C call on the model: the slots as the function writes them, its
 * result, and the registers lost, which it gives.  Tells the function which
 * arguments are slots' addresses.
 */
static uint32_t
check_model_call(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t *expected;
	uint32_t undefined;
	unsigned source;
	unsigned reg;
	unsigned i;

	/* The slots before the call. */
	expected = &check->expected[CHECK_REGISTERS + CHECK_SLOTS];
	expected[0] = check_get(check, VM_MASM_TAG);
	expected[1] = check_get(check, VM_MASM_RUN);

	/* The function writes each slot it is given; the last argument stays. */
	memset(&check_seen, 0, sizeof(check_seen));
	for (i = 0; i < c->shift; i++) {
		source = check_source(c, i);
		if (source >= CHECK_SOURCE_SLOT) {
			check_seen.slots |= 1U << i;
			expected[source - CHECK_SOURCE_SLOT] = CHECK_WRITTEN + i;
		}
	}

	/*
	 * Every temporary and RET.  The model keeps their values, which are what
	 * the function is to be given (check_seen_arguments, which also looks at
	 * the result).
	 */
	undefined = 0;
	for (reg = (unsigned)VM_MASM_T0; reg <= (unsigned)VM_MASM_T5; reg++)
		undefined |= 1U << reg;
	undefined |= 1U << (unsigned)check->result_home;
	return undefined;
}

/*
 * Does the locals' case in C: the slots' addresses are read by the function it
 * calls, which writes CHECK_WRITTEN and its argument's number into each, and
 * the loads afterwards see that.  Gives the registers left undefined.
 */
static uint32_t
check_model_frame(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t *expected;
	uint32_t undefined;
	uint32_t other;
	unsigned reg;

	/* The function writes every slot it is given. */
	memset(&check_seen, 0, sizeof(check_seen));
	check_seen.slots = (1U << VM_MASM_ARGS_MAX) - 1U;

	/* The spare words: the two locals, the scratch slots, the slot after the drop. */
	expected = &check->expected[CHECK_SPARE];
	if (c->value != 0) {
		other = check_frame_other(c);
		expected[0] = CHECK_WRITTEN + (other == c->shift ? 1U : 0U);
		expected[1] = CHECK_WRITTEN + 1U;
	}

	expected[2] = CHECK_WRITTEN + 2U;
	expected[3] = CHECK_WRITTEN + 3U;
	expected[4] = check_get(check, VM_MASM_RUN);

	/* Every temporary and RET are lost at the calls. */
	undefined = 0;
	for (reg = (unsigned)VM_MASM_T0; reg <= (unsigned)VM_MASM_T5; reg++)
		undefined |= 1U << reg;
	undefined |= 1U << (unsigned)check->result_home;
	return undefined;
}

/*
 * Tells whether the locals' case's C functions were given addresses and words
 * as the frame is to have them: 0 when so.  The first scratch slot's address is
 * aligned as the stack is, to 16 bytes, and local i is at 16 + 8 * i from it.
 */
static int
check_seen_frame(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t scratch;
	uint64_t want[VM_MASM_ARGS_MAX];
	uint64_t contents[VM_MASM_ARGS_MAX];
	uint32_t slots;
	uint32_t other;
	uint32_t bytes;
	unsigned i;

	/* The scratch slots, during the take. */
	scratch = check_seen.arguments[2];
	if ((scratch & (CHECK_ALIGN - 1U)) != 0U)
		return 1;
	want[2] = scratch;
	want[3] = scratch + 8U;
	contents[2] = check_get(check, VM_MASM_CONSTS);
	contents[3] = check_get(check, VM_MASM_REGS);

	/* The two locals, or with none the scratch slots again. */
	slots = (uint32_t)c->value;
	if (slots != 0U) {
		other = check_frame_other(c);
		want[0] = scratch + 16U + 8U * (uint64_t)c->shift;
		want[1] = scratch + 16U + 8U * (uint64_t)other;
		contents[0] = check_get(check, c->a);
		contents[1] = check_get(check, VM_MASM_RUN);
		if (other == c->shift)
			contents[1] = contents[0];
	} else {
		want[0] = want[2];
		want[1] = want[3];
		contents[0] = contents[2];
		contents[1] = contents[3];
	}

	/* What the function was given and found there. */
	for (i = 0; i < VM_MASM_ARGS_MAX; i++) {
		if (check_seen.arguments[i] != want[i] || check_seen.contents[i] != contents[i])
			return 1;
	}

	/* The call of a local's address beside registers' values: the one under test, then the words in order. */
	if (slots != 0U) {
		if (check_seen.mixed[0] != scratch + 16U + 8U * (uint64_t)c->shift)
			return 1;
		for (i = 1; i < VM_MASM_ARGS_MAX; i++) {
			if (check_seen.mixed[i] != check_mixed_words[i - 1U])
				return 1;
		}
	}

	/* The drop moved the stack pointer back by the take's bytes, a multiple of 16. */
	bytes = (8U * slots + 15U) / 16U * 16U;
	if (check_seen.after != scratch + bytes)
		return 1;

	/* The frame was as the case says. */
	return 0;
}

/* Does an operation on doubles in C, on the model's registers and the expected memory. */
static void
check_model_double(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t *expected;
	uint64_t bits;
	uint64_t a;
	uint64_t b;
	uint32_t flag;
	uint32_t single;
	float first;
	float second;
	uint64_t first_bits;
	uint64_t second_bits;
	double value;
	int32_t whole;
	unsigned f;
	int holds;

	/* The inputs, before any register changes. */
	expected = &check->expected[CHECK_REGISTERS];
	a = check->doubles[c->fa];
	b = check->doubles[c->fb];

	/* The operation. */
	switch (c->op) {
	case CHECK_FMOV_FROM:
		check->doubles[c->fdst] = check_get(check, c->a);
		break;
	case CHECK_FMOV_TO:
		check_set(check, c->dst, a);
		break;
	case CHECK_FNEG:
		check->doubles[c->fdst] = a ^ CHECK_SIGN_BIT;
		break;
	case CHECK_FCVT_FROM_I32:
		bits = check_extend(check_get(check, c->a));
		value = (double)(int64_t)bits;
		check->doubles[c->fdst] = check_double_bits(value);
		break;
	case CHECK_FCVT_TO_I32:
		value = check_double_of(a);
		whole = (int32_t)value;
		check_set(check, c->dst, (uint32_t)whole);
		break;
	case CHECK_FLOAD_CONST:
		check->doubles[c->fdst] = check_table(check, c)[c->value];
		break;
	case CHECK_FBRANCH:
		holds = check_fcondition(c->fcond, a, b);
		flag = CHECK_NOT_TAKEN;
		if (holds != 0)
			flag = CHECK_TAKEN;
		memcpy(&expected[CHECK_FLAG], &flag, sizeof(flag));
		break;
	case CHECK_FSQRT:
		value = sqrt(check_double_of(a));
		check->doubles[c->fdst] = check_double_bits(value);
		break;
	case CHECK_FMEMORY:
		check->doubles[c->fdst] = a;
		expected[CHECK_FLAG] = a;
		break;
	case CHECK_CONVERT:
		check_model_convert(check, c);
		break;
	case CHECK_F32:
		single = check_single(c, (uint32_t)a, (uint32_t)b);
		check->doubles[c->fdst] = single;
		check_set(check, c->dst, single);
		break;
	case CHECK_FBRANCH32:
		/* A double holds every single exactly, a NaN as a NaN. */
		first = check_float_of((uint32_t)a);
		second = check_float_of((uint32_t)b);
		first_bits = check_double_bits((double)first);
		second_bits = check_double_bits((double)second);
		holds = check_fcondition(c->fcond, first_bits, second_bits);
		flag = CHECK_NOT_TAKEN;
		if (holds != 0)
			flag = CHECK_TAKEN;
		memcpy(&expected[CHECK_FLAG], &flag, sizeof(flag));
		break;
	default:
		/* The arithmetic. */
		value = check_arithmetic(c->op, check_double_of(a), check_double_of(b));
		check->doubles[c->fdst] = check_double_bits(value);
		break;
	}

	/* The double registers as the function stores them. */
	for (f = 0; f < (unsigned)VM_MASM_FREG_COUNT; f++)
		expected[CHECK_OUT_DOUBLES + f] = check->doubles[f];
}

/* Gives in C the result of an arithmetic operation (CHECK_FADD to CHECK_FDIV) on two doubles. */
static double
check_arithmetic(
	enum masm_check_op op,
	double a,
	double b)
{
	double result;

	/* The operation. */
	switch (op) {
	case CHECK_FADD:
		result = a + b;
		break;
	case CHECK_FSUB:
		result = a - b;
		break;
	case CHECK_FMUL:
		result = a * b;
		break;
	default:
		/* CHECK_FDIV. */
		result = a / b;
		break;
	}

	/* The double, or a NaN of any kind. */
	return result;
}

/* Gives in C the bits of an operation on singles, a NaN as the canonical one. */
static uint32_t
check_single(
	const struct masm_check_case *c,
	uint32_t a,
	uint32_t b)
{
	float x;
	float y;
	float result;
	uint32_t bits;

	/* The inputs. */
	x = check_float_of(a);
	y = check_float_of(b);

	/* The operation. */
	switch (c->value) {
	case VM_MASM_FADD:
		result = x + y;
		break;
	case VM_MASM_FSUB:
		result = x - y;
		break;
	case VM_MASM_FMUL:
		result = x * y;
		break;
	case VM_MASM_FDIV:
		result = x / y;
		break;
	default:
		/* CHECK_SINGLE_SQRT. */
		result = sqrtf(x);
		break;
	}

	/* Its bits. */
	bits = check_single_bits(result);
	return bits;
}

/* Gives a single's bits, any NaN's being the canonical one's. */
static uint32_t
check_single_bits(
	float value)
{
	uint32_t bits;

	/* The same bytes. */
	memcpy(&bits, &value, sizeof(bits));
	if ((bits & ~CHECK_SINGLE_SIGN_BIT) > CHECK_SINGLE_INFINITY)
		bits = (uint32_t)CHECK_SINGLE_NAN;
	return bits;
}

/* Does in C what a conversion's code does. */
static void
check_model_convert(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t a;
	uint64_t integer;
	uint64_t bits;
	uint32_t single;
	float narrow;
	double value;
	int64_t whole;

	/* The input's double, and the int64 of the register. */
	a = check->doubles[c->fa];
	integer = check_get(check, c->a);

	/* The conversion. */
	switch (c->value) {
	case CHECK_CONVERT_PROMOTE:
		narrow = check_float_of((uint32_t)a);
		bits = check_double_bits((double)narrow);
		check->doubles[c->fdst] = bits;
		break;
	case CHECK_CONVERT_DEMOTE:
		value = check_double_of(a);
		narrow = (float)value;
		single = check_single_bits(narrow);
		check->doubles[c->fdst] = single;
		check_set(check, c->dst, single);
		break;
	case CHECK_CONVERT_FROM_I64:
		value = (double)(int64_t)integer;
		bits = check_double_bits(value);
		check->doubles[c->fdst] = bits;
		break;
	case CHECK_CONVERT_FROM_I64_SINGLE:
		narrow = (float)(int64_t)integer;
		single = check_single_bits(narrow);
		check->doubles[c->fdst] = single;
		check_set(check, c->dst, single);
		break;
	default:
		/* CHECK_CONVERT_TO_I64. */
		value = check_double_of(a);
		whole = (int64_t)value;
		check_set(check, c->dst, (uint64_t)whole);
		break;
	}
}

/* Gives the single of its bits. */
static float
check_float_of(
	uint32_t bits)
{
	float value;

	/* The same bytes. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* Tells whether the called C function was given what a case's list says, and its result came back: 0 when so. */
static int
check_seen_arguments(
	struct masm_check *check,
	const struct masm_check_case *c)
{
	uint64_t argument;
	uint64_t want;
	unsigned source;
	unsigned slot;
	unsigned i;

	/* The function's result in RET. */
	if (check->words[CHECK_REGISTERS + CHECK_OUT + (unsigned)VM_MASM_RET] != CHECK_RESULT)
		return 1;

	/* Each argument. */
	for (i = 0; i < c->shift; i++) {
		argument = check_seen.arguments[i];
		source = check_source(c, i);

		/* A register's value or a constant. */
		if (source < CHECK_SOURCE_SLOT) {
			if (source < CHECK_SOURCE_IMM) {
				want = check_get(check, (enum vm_masm_reg)source);
			} else {
				want = (uint64_t)check_arguments[source - CHECK_SOURCE_IMM];
			}
			if (argument != want)
				return 1;
			continue;
		}

		/* A slot's address: the first slot is aligned as the stack is at the call, to 16 bytes. */
		slot = source - CHECK_SOURCE_SLOT;
		if (slot == 0U && (argument & 15U) != 0U)
			return 1;

		/* The word the function found there is the slot's. */
		want = check_get(check, VM_MASM_TAG);
		if (slot != 0U)
			want = check_get(check, VM_MASM_RUN);
		if (check_seen.contents[i] != want)
			return 1;
	}

	/* The call was made as the list says. */
	return 0;
}

/* Gives in C the result of an operation of the first run (CHECK_MOV to CHECK_SEXT32) on a and b or the constant. */
static uint64_t
check_result(
	const struct masm_check_case *c,
	uint64_t a,
	uint64_t b)
{
	uint64_t constant;
	uint64_t result;
	uint32_t low;
	unsigned count;
	unsigned long_count;

	/* The constant sign-extended, the low half of a, and a register's shift counts of 32 bits and of 64. */
	constant = (uint64_t)c->value;
	low = (uint32_t)a;
	count = (unsigned)(b & 31U);
	long_count = (unsigned)(b & 63U);
	result = 0;

	/* The operation; those of 32 bits give no high half. */
	switch (c->op) {
	case CHECK_MOV:
		result = a;
		break;
	case CHECK_MOV_IMM:
	case CHECK_MOV_IMM32:
		result = constant;
		break;
	case CHECK_ADD:
		result = a + b;
		break;
	case CHECK_SUB:
		result = a - b;
		break;
	case CHECK_AND:
		result = a & b;
		break;
	case CHECK_OR:
		result = a | b;
		break;
	case CHECK_XOR:
		result = a ^ b;
		break;
	case CHECK_ADD32:
		result = (a + b) & UINT64_C(0xffffffff);
		break;
	case CHECK_SUB32:
		result = (a - b) & UINT64_C(0xffffffff);
		break;
	case CHECK_AND32:
		result = (a & b) & UINT64_C(0xffffffff);
		break;
	case CHECK_OR32:
		result = (a | b) & UINT64_C(0xffffffff);
		break;
	case CHECK_XOR32:
		result = (a ^ b) & UINT64_C(0xffffffff);
		break;
	case CHECK_SHL32:
		result = ((uint64_t)low << count) & UINT64_C(0xffffffff);
		break;
	case CHECK_SHR32:
		result = low >> count;
		break;
	case CHECK_SAR32:
		/* The sign-extended value's low half after the shift. */
		result = (check_extend(a) >> count) & UINT64_C(0xffffffff);
		break;
	case CHECK_MUL32:
		result = (a * b) & UINT64_C(0xffffffff);
		break;
	case CHECK_MUL:
		result = a * b;
		break;
	case CHECK_SHL:
		result = a << long_count;
		break;
	case CHECK_SHR:
		result = a >> long_count;
		break;
	case CHECK_SAR:
		/* A negative value's complement takes zeros in, which are ones again. */
		result = a >> long_count;
		if ((a >> 63) != 0U)
			result = ~(~a >> long_count);
		break;
	case CHECK_ROTR32:
		/* A count of 0 moves no bit, and a shift by 32 is not one. */
		result = low;
		if (count != 0U)
			result = ((low >> count) | (low << (32U - count))) & UINT64_C(0xffffffff);
		break;
	case CHECK_ROTR:
		result = a;
		if (long_count != 0U)
			result = (a >> long_count) | (a << (64U - long_count));
		break;
	case CHECK_ADDI:
		result = a + constant;
		break;
	case CHECK_ANDI:
		result = a & constant;
		break;
	case CHECK_ORI:
		result = a | constant;
		break;
	case CHECK_XORI:
		result = a ^ constant;
		break;
	case CHECK_SHLI:
		result = a << constant;
		break;
	case CHECK_SHRI:
		result = a >> constant;
		break;
	case CHECK_SARI:
		/* A negative value's complement takes zeros in, which are ones again. */
		result = a >> constant;
		if ((a >> 63) != 0U)
			result = ~(~a >> constant);
		break;
	case CHECK_NOT32:
		result = ~a & UINT64_C(0xffffffff);
		break;
	case CHECK_ZEXT32:
		result = low;
		break;
	default:
		/* CHECK_SEXT32. */
		result = check_extend(a);
		break;
	}

	/* What dst is to hold. */
	return result;
}

/* Gives in C the result of a division of a by b, whose kind and width are the case's constant. */
static uint64_t
check_quotient(
	const struct masm_check_case *c,
	uint64_t a,
	uint64_t b)
{
	enum vm_masm_division kind;
	uint64_t result;
	int wide;
	int is_signed;

	/* The kind and the width the constant names. */
	kind = (enum vm_masm_division)(c->value % VM_MASM_DIVISION_COUNT);
	wide = 0;
	if (c->value >= VM_MASM_DIVISION_COUNT)
		wide = 1;
	is_signed = 0;
	if (kind == VM_MASM_DIVS || kind == VM_MASM_REMS)
		is_signed = 1;

	/* The operands of 32 bits, extended to 64 with their signs or with zeros. */
	if (wide == 0 && is_signed != 0) {
		a = check_extend(a);
		b = check_extend(b);
	} else if (wide == 0) {
		a &= UINT64_C(0xffffffff);
		b &= UINT64_C(0xffffffff);
	}

	/* The division; the signed kinds never divide the smallest number by -1 here. */
	result = 0;
	switch (kind) {
	case VM_MASM_DIVS:
		result = (uint64_t)((int64_t)a / (int64_t)b);
		break;
	case VM_MASM_DIVU:
		result = a / b;
		break;
	case VM_MASM_REMS:
		result = (uint64_t)((int64_t)a % (int64_t)b);
		break;
	default:
		/* VM_MASM_REMU. */
		result = a % b;
		break;
	}

	/* A 32-bit result has no high half. */
	if (wide == 0)
		result &= UINT64_C(0xffffffff);

	/* What T0 is to hold. */
	return result;
}

/* Tells whether a condition holds of two values of 64 bits: 1 or 0. */
static int
check_condition(
	enum vm_masm_cond cond,
	uint64_t a,
	uint64_t b)
{
	uint64_t signed_a;
	uint64_t signed_b;
	int equal;
	int less;
	int holds;

	/* With the sign bit turned over, the order without a sign is the order with one. */
	signed_a = a ^ (UINT64_C(1) << 63);
	signed_b = b ^ (UINT64_C(1) << 63);

	/* Whether they are equal, and whether a is less in the condition's order. */
	equal = a == b;
	less = a < b;
	if (cond == VM_MASM_LTS || cond == VM_MASM_LES || cond == VM_MASM_GTS || cond == VM_MASM_GES)
		less = signed_a < signed_b;

	/* The condition from the two. */
	switch (cond) {
	case VM_MASM_EQ:
		holds = equal;
		break;
	case VM_MASM_NE:
		holds = !equal;
		break;
	case VM_MASM_LTS:
	case VM_MASM_LTU:
		holds = less;
		break;
	case VM_MASM_LES:
	case VM_MASM_LEU:
		holds = less | equal;
		break;
	case VM_MASM_GTS:
	case VM_MASM_GTU:
		holds = !(less | equal);
		break;
	default:
		/* VM_MASM_GES and VM_MASM_GEU. */
		holds = !less;
		break;
	}

	/* Whether the branch is to be taken. */
	return holds;
}

/*
 * Tells whether a condition holds of two doubles, given as their bits: 1 or
 * 0.  It is found from the bits alone, so that it does not lean on what the C
 * compiler makes of a comparison.
 */
static int
check_fcondition(
	enum vm_masm_fcond cond,
	uint64_t a,
	uint64_t b)
{
	uint64_t place_a;
	uint64_t place_b;
	int nan_a;
	int nan_b;
	int holds;

	/* A NaN on either side is unordered, and that alone. */
	nan_a = check_is_nan(a);
	nan_b = check_is_nan(b);
	if (nan_a != 0 || nan_b != 0) {
		if (cond == VM_MASM_FNE || cond == VM_MASM_FUNORD)
			return 1;
		return 0;
	}

	/* The doubles in a row: the negative ones downwards from the middle, where both zeros are. */
	place_a = CHECK_SIGN_BIT + a;
	if ((a & CHECK_SIGN_BIT) != 0U)
		place_a = CHECK_SIGN_BIT - (a & ~CHECK_SIGN_BIT);
	place_b = CHECK_SIGN_BIT + b;
	if ((b & CHECK_SIGN_BIT) != 0U)
		place_b = CHECK_SIGN_BIT - (b & ~CHECK_SIGN_BIT);

	/* The condition from their places. */
	switch (cond) {
	case VM_MASM_FEQ:
		holds = place_a == place_b;
		break;
	case VM_MASM_FNE:
		holds = place_a != place_b;
		break;
	case VM_MASM_FLT:
		holds = place_a < place_b;
		break;
	case VM_MASM_FLE:
		holds = place_a <= place_b;
		break;
	case VM_MASM_FGT:
		holds = place_a > place_b;
		break;
	case VM_MASM_FGE:
		holds = place_a >= place_b;
		break;
	default:
		/* VM_MASM_FUNORD. */
		holds = 0;
		break;
	}

	/* Whether the branch is to be taken. */
	return holds;
}

/* Tells whether a double's bits are a NaN's. */
static int
check_is_nan(
	uint64_t bits)
{
	/* More than an infinity's below the sign. */
	if ((bits & ~CHECK_SIGN_BIT) > CHECK_INFINITY)
		return 1;

	/* A number or an infinity. */
	return 0;
}

/* Gives the double of its bits. */
static double
check_double_of(
	uint64_t bits)
{
	double value;

	/* The same bytes. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* Gives a double's bits. */
static uint64_t
check_double_bits(
	double value)
{
	uint64_t bits;

	/* The same bytes. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* Gives a value's low 32 bits sign-extended to 64. */
static uint64_t
check_extend(
	uint64_t value)
{
	uint64_t low;

	/* The low half; the sign bit turned over and taken off again fills the high half with it. */
	low = value & UINT64_C(0xffffffff);
	return (low ^ UINT64_C(0x80000000)) - UINT64_C(0x80000000);
}

/* Gives an argument's source in a case's list: the digit of its place. */
static unsigned
check_source(
	const struct masm_check_case *c,
	unsigned argument)
{
	uint64_t list;
	unsigned i;

	/* The digits below it go. */
	list = (uint64_t)c->value;
	for (i = 0; i < argument; i++)
		list /= CHECK_SOURCES;

	/* Its own. */
	return (unsigned)(list % CHECK_SOURCES);
}

/* Gives the register whose value a virtual register's is: RET's temporary for RET when it is one, else itself. */
static enum vm_masm_reg
check_home(
	const struct masm_check *check,
	enum vm_masm_reg reg)
{
	/* RET is where the first function found it. */
	if (reg == VM_MASM_RET)
		return check->result_home;

	/* Any other is itself. */
	return reg;
}

/* Gives a virtual register's value in the model. */
static uint64_t
check_get(
	const struct masm_check *check,
	enum vm_masm_reg reg)
{
	enum vm_masm_reg home;

	/* The value where the register is. */
	home = check_home(check, reg);
	return check->values[home];
}

/* Sets a virtual register's value in the model. */
static void
check_set(
	struct masm_check *check,
	enum vm_masm_reg reg,
	uint64_t value)
{
	enum vm_masm_reg home;

	/* The value where the register is. */
	home = check_home(check, reg);
	check->values[home] = value;
}

/* Tells whether a register may hold any value while the code runs: not REGS, CONSTS and TAG. */
static int
check_is_free(
	enum vm_masm_reg reg)
{
	/* The code reads its memory through the first two, and the entry sets the third. */
	if (reg == VM_MASM_REGS || reg == VM_MASM_CONSTS || reg == VM_MASM_TAG)
		return 0;

	/* The temporaries, RET and RUN. */
	return 1;
}

/*
 * Gives the generator's next value.
 * Procedure referenced: G. Marsaglia, "Xorshift RNGs", Journal of
 * Statistical Software 8(14), 2003 (the 64-bit form with the shifts 13, 7
 * and 17).
 */
static uint64_t
check_random(
	struct masm_check *check)
{
	/* The state moves on, and is the value. */
	check->random ^= check->random << 13;
	check->random ^= check->random >> 7;
	check->random ^= check->random << 17;
	return check->random;
}

/* Gives a value for a test: one at the edges three times of four, else any. */
static uint64_t
check_pick(
	struct masm_check *check)
{
	uint64_t chosen;

	/* An edge. */
	chosen = check_random(check);
	if ((chosen & 3U) != 0U)
		return check_edges[(chosen >> 8) % CHECK_COUNT(check_edges)];

	/* Any value. */
	chosen = check_random(check);
	return chosen;
}

/* Gives a double's bits for a test: one at the edges three times of four, else any but a NaN that signals. */
static uint64_t
check_pick_double(
	struct masm_check *check)
{
	uint64_t chosen;
	int not_number;

	/* An edge. */
	chosen = check_random(check);
	if ((chosen & 3U) != 0U)
		return check_double_edges[(chosen >> 8) % CHECK_COUNT(check_double_edges)];

	/* Any bits, with a NaN made a quiet one. */
	chosen = check_random(check);
	not_number = check_is_nan(chosen);
	if (not_number != 0)
		chosen |= UINT64_C(0x0008000000000000);
	return chosen;
}

/* Notes that the test could not be made, with the errno value, and gives 1. */
static int
check_fail_error(
	struct masm_check *check,
	int error)
{
	check->detail = -(int64_t)error;
	return 1;
}

/* Notes the case and the input that failed in the detail's digits, and gives 1. */
static int
check_fail_case(
	struct masm_check *check,
	const struct masm_check_case *c,
	uint32_t input)
{
	int64_t detail;

	/* From the left: the operation, dst, a, b, the input and the case's number. */
	detail = (int64_t)c->op;
	detail = detail * 100 + (int64_t)c->dst;
	detail = detail * 100 + (int64_t)c->a;
	detail = detail * 100 + (int64_t)c->b;
	detail = detail * 1000 + (int64_t)input;
	detail = detail * 100000 + (int64_t)c->number;
	check->detail = detail;
	return 1;
}

/* Notes the case and the input after which C's register at a place of the guard's list was another's, and gives 1. */
static int
check_fail_lost(
	struct masm_check *check,
	const struct masm_check_case *c,
	uint32_t input,
	unsigned lost)
{
	struct masm_check_case named;
	int failed;

	/* The register's place instead of the case's number. */
	named = *c;
	named.number = CHECK_LOST + lost;
	failed = check_fail_case(check, &named, input);
	return failed;
}

/*
 * The C function the code calls with the arguments under test: it notes them
 * and the words at the scratch slots' addresses among them, writes those
 * slots as a function with a result by address does, and gives a value.
 * Fewer arguments than it takes leave the others anything.
 */
static uint64_t VM_JIT_ABI
check_callee(
	uint64_t first,
	uint64_t second,
	uint64_t third,
	uint64_t fourth)
{
	uintptr_t frame;
	uintptr_t distance;
	uint64_t *slot;
	unsigned i;

	/* The arguments. */
	check_seen.arguments[0] = first;
	check_seen.arguments[1] = second;
	check_seen.arguments[2] = third;
	check_seen.arguments[3] = fourth;

	/* A slot is in the caller's frame, just above this one: an address that is not is no slot. */
	frame = (uintptr_t)PORTABLE_FRAME_ADDRESS();
	for (i = 0; i < VM_MASM_ARGS_MAX; i++) {
		distance = (uintptr_t)check_seen.arguments[i] - frame;
		if (distance >= CHECK_STACK_NEAR || (check_seen.arguments[i] & 7U) != 0U)
			check_seen.slots &= ~(1U << i);
	}

	/* What the slots hold, all read before any is written. */
	for (i = 0; i < VM_MASM_ARGS_MAX; i++) {
		if ((check_seen.slots & (1U << i)) != 0U) {
			slot = (uint64_t *)(uintptr_t)check_seen.arguments[i];
			check_seen.contents[i] = *slot;
		}
	}

	/* A new value in each. */
	for (i = 0; i < VM_MASM_ARGS_MAX; i++) {
		if ((check_seen.slots & (1U << i)) != 0U) {
			slot = (uint64_t *)(uintptr_t)check_seen.arguments[i];
			*slot = CHECK_WRITTEN + i;
		}
	}

	/* The result, all 64 bits of which are the caller's. */
	return CHECK_RESULT;
}

/* The C function whose int the code compares. */
static int VM_JIT_ABI
check_callee_negative(void)
{
	return CHECK_NEGATIVE;
}

/* Records a scratch slot's address once the locals are given back. */
static void VM_JIT_ABI
check_frame_after(
	uint64_t address)
{
	check_seen.after = address;
}

/*
 * What a unit's code calls before it goes on in another unit: it writes the
 * other's registers and constant table into the two slots it is given, and
 * gives its code.
 */
static uint64_t VM_JIT_ABI
check_enter_target(
	uint64_t *slots)
{
	slots[0] = check_seen.enter_registers;
	slots[1] = check_seen.enter_consts;
	return check_seen.enter_target;
}

/* Records what a call of a local's address beside registers' values was given. */
static void VM_JIT_ABI
check_mixed_callee(
	uint64_t *local,
	uint64_t first,
	uint64_t second,
	uint64_t third)
{
	check_seen.mixed[0] = (uint64_t)(uintptr_t)local;
	check_seen.mixed[1] = first;
	check_seen.mixed[2] = second;
	check_seen.mixed[3] = third;
}

#endif
