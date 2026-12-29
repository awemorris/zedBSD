/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The intermediate representation between the front end and the code
 * generators.
 *
 * A function is a list of basic blocks, each ending in one terminator, over
 * typed virtual registers that are not in SSA form (a register may be
 * assigned any number of times; there are no phi nodes).  Integer types
 * carry no signedness: the operations do.  Aggregates live only in memory
 * and cross calls as BLK values described by their scalar leaves.  The
 * module has a text form for tests, an interpreter used as the reference in
 * tests, and the -O1 passes.
 *
 * The passes that only -O2 and -Os run are selected one by one: a bit of
 * ir_pass per pass, a set for the module (from the level and the options of
 * the command line) and a set per function, which the stages after the
 * choice read.  A function whose set is empty is compiled as -O1 compiles
 * it.
 *
 * The frame slots of a function carry the lexical scope their object lives
 * in, a tree made by the front end.  A frame that shares space between
 * scopes places a scope's slots above those of its parents, so that two
 * slots share bytes only when neither scope holds the other, which means
 * their objects are never alive at once.  A pass after the front end must
 * therefore never move a store into a slot out of the slot's scope.
 */

#ifndef ZCC_IR_IR_H
#define ZCC_IR_IR_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"

typedef uint32_t ir_vreg;		/* 0 = no register; 1.. = function's registers */

/*
 * The type of an IR value: integers without signedness (operations carry it),
 * the floating formats, and BLK for an aggregate that lives in memory.
 */
enum ir_type {
	IR_VOID, IR_I8, IR_I16, IR_I32, IR_I64,
	IR_F32, IR_F64, IR_F80, IR_F128,
	IR_BLK,				/* aggregate in memory; size and layout in an ir_agg */
	IR_I128				/* a 128-bit integer: lives only between the front end and ir_wide_run */
};

/*
 * The 128-bit integer type exists only inside the front end.
 *
 * The front end writes IR_I128 registers, operations, parameters, results
 * and call arguments, and ir_wide_run, which runs at the end of the
 * translation of a unit and before ir_verify, rewrites all of them into
 * 64-bit halves: no other pass, back end or interpreter sees the type, and
 * ir_verify rejects it.  An immediate operand of an IR_I128 instruction
 * stands for its 64 bits zero-extended to 128; a wider constant is an
 * IR_CONST.  IR_I128 is not an integer type of ir_type_is_int.
 */

/*
 * One scalar part of an aggregate, for calling-convention classification.
 *
 * A bit-field is one leaf of its declared integer type at the first byte that
 * holds its bits, with bit_bytes the bytes from there that hold them; the
 * declared type may reach past those bytes and is not read or written there.
 */
struct ir_agg_leaf {
	uint64_t offset;
	enum ir_type type;		/* I8..I64, F32..F128; a bit-field: I8..I64 */
	unsigned bit_bytes;		/* a bit-field: 1..8 bytes from offset hold its bits; 0 for any other leaf */
};

/* Flags of an aggregate layout (struct ir_agg). */
#define IR_AGG_COMPLEX	1U	/* a C99 _Complex value: two leaves of one floating type (x86_64 COMPLEX_X87 for long double) */
#define IR_AGG_UNION	2U	/* a union, or contains one: the RISC-V floating-point flattening does not apply */

/*
 * How a narrow integer argument, parameter or result is widened by the caller,
 * from the C type's signedness, as the x86_64 and RISC-V calling conventions require.
 */
enum ir_ext {
	IR_EXT_NONE,		/* not a narrow integer (I32 on riscv64 is always sign-extended by the ABI) */
	IR_EXT_SIGN,
	IR_EXT_ZERO
};

/*
 * The layout of a struct, union or array passed or returned by value. Leaves
 * list every scalar member in offset order (union members overlap); aggregates
 * larger than 64 bytes carry no leaves, since every ABI here passes them in
 * memory.
 */
struct ir_agg {
	uint64_t size;
	unsigned align;			/* the alignment of the objects, which bounds the width of the accesses to them */
	unsigned leaf_count;
	const struct ir_agg_leaf *leaves;	/* module arena */
	unsigned flags;			/* IR_AGG_* */
	unsigned abi_align;		/* the alignment the calling conventions place the value by: the natural alignment of a struct or union, at least align */
};

/*
 * What an instruction operand is.
 */
enum ir_operand_kind {
	IR_OPD_NONE,
	IR_OPD_VREG,
	IR_OPD_IMM,			/* integer immediate (bits, interpreted with the instruction type) */
	IR_OPD_GLOBAL,			/* address of a module symbol plus offset */
	IR_OPD_BLOCK			/* a block of the current function (terminators) */
};

/*
 * One operand of an instruction: a register, an immediate, a symbol address,
 * or a block.
 */
struct ir_operand {
	enum ir_operand_kind kind;
	union {
		ir_vreg vreg;
		uint64_t imm;
		struct {
			uint32_t symbol;	/* index into module symbols */
			int64_t offset;
		} global;
		uint32_t block;
	} u;
};

/*
 * The operations of the IR. Every block ends in exactly one terminator.
 */
enum ir_op {
	/* values */
	IR_COPY,	/* result = a0 (VREG, IMM or GLOBAL) */
	IR_CONST,	/* result = constant; integer: imm_low; float: imm_low/imm_high object bits */
	IR_SLOTADDR,	/* result(I64) = address of frame slot `slot` */
	IR_GLOBALADDR,	/* result(I64) = address of a0 (GLOBAL) */
	/* integer arithmetic (type = operand and result type) */
	IR_ADD, IR_SUB, IR_MUL, IR_SDIV, IR_UDIV, IR_SREM, IR_UREM,
	IR_AND, IR_OR, IR_XOR, IR_SHL, IR_LSHR, IR_ASHR, IR_NEG, IR_NOT,
	IR_MULHU, IR_MULHS, IR_ROTL,
	/* floating arithmetic */
	IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV, IR_FNEG,
	/* comparisons: result is I32 0 or 1; type = operand type */
	IR_ICMP, IR_FCMP,
	/* conversions: type = result type, from_type = operand type */
	IR_SEXT, IR_ZEXT, IR_TRUNC,
	IR_SITOFP, IR_UITOFP, IR_FPTOSI, IR_FPTOUI, IR_FPEXT, IR_FPTRUNC,
	/* memory: address = a0 + offset */
	IR_LOAD,	/* result = *(type *)address */
	IR_STORE,	/* *(type *)address = a1 */
	IR_MEMCPY,	/* copy size bytes from a1 to a0; align = common alignment */
	IR_MEMSET,	/* set size bytes at a0 to the low byte of a1 */
	IR_ALLOCA,	/* result(I64) = new stack block of a0 bytes, aligned to align */
	IR_STACKSAVE,	/* result(I64) = the stack position (C99 VLA scopes) */
	IR_STACKRESTORE,	/* a0 = a position from IR_STACKSAVE; frees later IR_ALLOCA blocks */
	IR_FRAMEADDR,	/* result(I64) = the frame pointer of the current function */
	IR_RETADDR,	/* result(I64) = the return address of the current function */
	/* atomics (C11/C17 _Atomic; type = I8..I64; order = memory_order) */
	IR_ATOMIC_LOAD,	/* result = *a0 */
	IR_ATOMIC_STORE,	/* *a0 = a1 */
	IR_ATOMIC_RMW,	/* result = old *a0; *a0 = old rmw_op a1 */
	IR_CMPXCHG,	/* result(I32) = (*a0 == *a1) ? (*a0 = a2, 1) : (*a1 = *a0, 0); order and failure_order */
	IR_FENCE,	/* order; flags IR_FLAG_SIGNAL_FENCE for atomic_signal_fence */
	/* calls and variable arguments */
	IR_CALL,
	IR_VASTART,	/* a0 = address of a va_list object */
	IR_VAARG,	/* scalar: result = next argument of `type`; IR_BLK: copy it to a1 (agg) */
	IR_VACOPY,	/* *a0 = *a1 (va_list objects) */
	IR_VAEND,	/* a0 */
	/* inline assembly */
	IR_ASM,		/* inline_asm; flags IR_FLAG_VOLATILE; no result */
	/* terminators (last instruction of every block, and only there) */
	IR_BR,		/* a0 = BLOCK */
	IR_CBR,		/* a0 = condition (I32, nonzero = true), a1 = true BLOCK, a2 = false BLOCK */
	IR_SWITCH,	/* switch_table */
	IR_RET,		/* a0 = value, or address of the aggregate for IR_BLK, or NONE for void */
	IR_UNREACHABLE
};

/*
 * The condition of an integer or floating comparison.
 */
enum ir_cond {
	IR_EQ, IR_NE, IR_SLT, IR_SLE, IR_SGT, IR_SGE, IR_ULT, IR_ULE, IR_UGT, IR_UGE,
	IR_FEQ,		/* ordered and equal */
	IR_FNE,		/* unordered or not equal (C's != ) */
	IR_FLT, IR_FLE, IR_FGT, IR_FGE	/* ordered and ... (false on NaN) */
};

#define IR_FLAG_VOLATILE	1U
#define IR_FLAG_SIGNAL_FENCE	2U
#define IR_FLAG_TRAP		4U	/* IR_UNREACHABLE: the end of the block is a trapping instruction */

/*
 * The flags of an inline assembly statement (struct ir_asm).
 */
#define IR_ASM_BASIC		1U	/* the text is written as it is: no operands, no clobbers, no expansion */
#define IR_ASM_MEMORY		2U	/* the "memory" clobber: memory is read and written in ways the operands do not show */

/*
 * The flags of one operand of an inline assembly statement.
 */
#define IR_ASM_OPD_OUT		1U	/* an output: written by the statement */
#define IR_ASM_OPD_EARLY	2U	/* an output written before every input is read: no input shares its register */

/* The most operands one statement has (outputs, inputs and the inputs '+' implies) and the most clobbers. */
#define IR_ASM_MAX_OPERANDS	30
#define IR_ASM_MAX_CLOBBERS	64

/*
 * One operand of an inline assembly statement.
 *
 * letter is one of the letters of the target's table (ir_asm_target), m, i
 * or n, or '0' to '9' for an input that shares the register of that output.
 * The value is:
 *   - an output of a register letter: the address of a slot the statement's
 *     result is stored into (type is the result's type);
 *   - m (output or input): the address of the memory (type is IR_VOID);
 *   - a register input or a matching input: the value (VREG, IMM or GLOBAL);
 *   - i and n: an IMM of the given integer type.
 */
struct ir_asm_operand {
	char letter;
	unsigned flags;			/* IR_ASM_OPD_* */
	enum ir_type type;		/* I8 to I64, F32, F64; IR_VOID for m */
	struct ir_operand value;
	const char *reg;		/* the canonical name of the register a register variable fixes, or NULL */
};

/*
 * An inline assembly statement (IR_ASM).
 *
 * text is the template: in a basic statement it is written as it is; in
 * an extended one "%%" is one '%', and '%', an optional modifier letter
 * (one of the modifiers of the target's table) and a decimal operand number
 * name an operand.  operands holds the outputs first (output_count of
 * them), then the inputs.  clobbers are the canonical register names of the
 * target's table ("rax" to "r15", "xmm0" to "xmm15" on x86_64; "x0" to "x30",
 * "v0" to "v31" on arm64).
 * Everything lives in the module arena.
 */
struct ir_asm {
	const char *text;
	unsigned flags;			/* IR_ASM_* */
	unsigned operand_count;
	unsigned output_count;
	struct ir_asm_operand *operands;
	const char **clobbers;
	unsigned clobber_count;
};

/*
 * Every letter an operand of any target may have: the registers of each
 * target's table, m, i, n and the digits.  The text form of the IR reads
 * these; which of them a target allows is the table's (ir_asm_target).
 */
#define IR_ASM_LETTERS		"rabcdSDQxfwmin0123456789"

/*
 * Whether the asm may clobber a register.
 */
enum ir_asm_reserved {
	IR_ASM_FREE = 0,		/* the asm may clobber it */
	IR_ASM_RESERVED_STACK,		/* stack or frame pointer: no clobber may name it */
	IR_ASM_RESERVED_OTHER		/* another register the compiler keeps: no clobber may name it */
};

/*
 * One spelling of a register a clobber may use, and the canonical name the
 * IR keeps for it.
 */
struct ir_asm_spelling {
	const char *spelling;		/* what the source may write */
	const char *name;		/* the canonical name the IR keeps */
	unsigned char reserved;		/* enum ir_asm_reserved */
};

/*
 * The inline assembly of one target: its constraint letters, the registers
 * it names and the operand modifiers it knows.  The front end and the IR
 * verifier read the same table.
 */
struct ir_asm_target {
	enum zc_arch arch;
	const char *general_letters;	/* letters for a general register */
	const char *vector_letters;	/* letters for a floating or vector register */
	const char *fixed_letters;	/* letters that name one register */
	const char *const *fixed_names;	/* canonical name per fixed letter */
	const struct ir_asm_spelling *spellings;	/* ends with a NULL spelling */
	const char *general_modifiers;	/* modifiers for a general register */
	const char *vector_modifiers;	/* modifiers for a vector register */
	const char *constant_modifiers;	/* modifiers for i and n */
	const char *register_synonyms;	/* letters the front end reads as r */
	const char *constant_letters;	/* constant letters dropped beside another alternative */
};

/* Returns the table of a target that has asm statements, or NULL. */
const struct ir_asm_target *ir_asm_target_of(enum zc_arch arch);

/* Returns the register a constraint letter fixes, or NULL. */
const char *ir_asm_fixed_name(const struct ir_asm_target *target, int letter);

/* Returns the canonical name of a register a clobber spells (and whether it is free), or NULL. */
const char *ir_asm_register_name(const struct ir_asm_target *target, const char *spelling, unsigned char *reserved);

/* Tells whether a name is the canonical name of a register an asm may clobber. */
int ir_asm_is_clobber_name(const struct ir_asm_target *target, const char *name);

/* Tells whether a canonical register name is a floating or vector register of the target. */
int ir_asm_register_is_vector(const struct ir_asm_target *target, const char *name);

/*
 * C11 7.17.3 memory_order, in the order of the standard's enumeration.
 */
enum ir_memory_order {
	IR_ORDER_RELAXED, IR_ORDER_CONSUME, IR_ORDER_ACQUIRE,
	IR_ORDER_RELEASE, IR_ORDER_ACQ_REL, IR_ORDER_SEQ_CST
};

/*
 * The operation of an atomic read-modify-write.
 */
enum ir_rmw_op {
	IR_RMW_XCHG, IR_RMW_ADD, IR_RMW_SUB, IR_RMW_AND, IR_RMW_OR, IR_RMW_XOR
};

/*
 * One argument of a call.
 */
struct ir_call_arg {
	struct ir_operand value;	/* scalar value, or the address of the aggregate for IR_BLK */
	enum ir_type type;
	enum ir_ext ext;		/* I8/I16/I32 arguments: the C type's signedness */
	const struct ir_agg *agg;	/* IR_BLK only */
};

/*
 * The calling convention of a call or a function, when it is not the one of
 * the target.
 *
 * IR_CC_DEFAULT is the convention the target's ABI names.  IR_CC_MS_X64 is
 * the Microsoft x64 convention, which only a module for x86_64 may use: the
 * first four arguments in RCX, RDX, R8 and R9 (XMM0 to XMM3 for floating
 * point), a 32 byte shadow area above the return address, and RSI, RDI and
 * XMM6 to XMM15 kept by the callee.  IR_CC_REGPARM1 to IR_CC_REGPARM3 are the
 * i386 regparm convention: the first one to three integer arguments travel
 * in EAX, EDX and ECX; a module for i386 only, and never a variadic function
 * or call.  The interpreter ignores the convention, and a copy of a call or
 * of a body keeps it.
 */
enum ir_call_conv {
	IR_CC_DEFAULT = 0,
	IR_CC_MS_X64 = 1,
	IR_CC_REGPARM1 = 2,
	IR_CC_REGPARM2 = 3,
	IR_CC_REGPARM3 = 4
};

/* The number of argument registers an IR_CC_REGPARM convention names: 1 to 3, else 0. */
#define IR_CC_REGPARM_COUNT(cc)	((cc) >= IR_CC_REGPARM1 && (cc) <= IR_CC_REGPARM3 ? (unsigned)((cc) - IR_CC_REGPARM1) + 1U : 0U)

/*
 * The description of one call: callee, arguments and result (module arena).
 */
struct ir_call {
	struct ir_operand callee;	/* GLOBAL (direct) or VREG (pointer) */
	unsigned arg_count;
	unsigned fixed_count;		/* arguments before "..."; == arg_count when not variadic */
	int variadic;			/* callee type has "..." */
	int unprototyped;		/* callee declared without a prototype (C90 6.3.2.2) */
	enum ir_call_conv call_conv;	/* the callee's convention; IR_CC_DEFAULT by default */
	struct ir_call_arg *args;	/* module arena */
	enum ir_type ret_type;		/* IR_VOID, scalar, or IR_BLK */
	enum ir_ext ret_ext;
	const struct ir_agg *ret_agg;	/* IR_BLK only */
	struct ir_operand ret_address;	/* IR_BLK only: where the callee's result is stored */
	uint32_t scope;			/* the scope of func->scopes the call is made in; 0 when it is not known */
};

/*
 * One case of a switch: value and target block.
 */
struct ir_case {
	uint64_t value;
	uint32_t block;
};

/*
 * The case table of a switch (module arena).
 */
struct ir_switch {
	unsigned case_count;
	struct ir_case *cases;		/* module arena, sorted by value as unsigned, unique */
	uint32_t default_block;
};

/*
 * One instruction. Fields not used by the operation stay zero.
 */
struct ir_inst {
	enum ir_op op;
	enum ir_type type;
	enum ir_type from_type;		/* conversions only */
	enum ir_cond cond;		/* IR_ICMP, IR_FCMP */
	ir_vreg result;			/* 0 when the instruction has none */
	struct ir_operand a[3];
	int64_t offset;			/* IR_LOAD, IR_STORE address offset */
	uint32_t slot;			/* IR_SLOTADDR */
	uint64_t imm_low;		/* IR_CONST */
	uint64_t imm_high;		/* IR_CONST of F80/F128 */
	uint64_t size;			/* IR_MEMCPY, IR_MEMSET */
	unsigned align;			/* IR_MEMCPY, IR_MEMSET, IR_ALLOCA, IR_LOAD, IR_STORE */
	unsigned flags;			/* IR_FLAG_* */
	const struct ir_agg *agg;	/* IR_VAARG of IR_BLK */
	enum ir_memory_order order;	/* atomics and IR_FENCE */
	enum ir_memory_order failure_order;	/* IR_CMPXCHG */
	enum ir_rmw_op rmw_op;		/* IR_ATOMIC_RMW */
	struct ir_call *call;		/* IR_CALL */
	struct ir_switch *switch_table;	/* IR_SWITCH */
	struct ir_asm *inline_asm;	/* IR_ASM */
	struct zc_loc loc;
};

/*
 * One basic block: instructions ending in a terminator.
 */
struct ir_block {
	uint32_t index;			/* position in func->blocks */
	struct zc_vec insts;		/* struct ir_inst; the last is the terminator */
};

/*
 * One frame slot of a function.
 */
struct ir_slot {
	uint64_t size;
	unsigned align;
	int address_taken;		/* set by the front end when & escapes; -O1 promotes the others */
	const char *name;		/* for listings only; may be NULL */
	uint32_t scope;			/* the scope of func->scopes the object lives in; 0, the root, shares space with no other slot */
};

/*
 * One object a frame places, for ir_frame_place.
 */
struct ir_frame_object {
	uint64_t size;		/* 0: the object has no place, and offset is left as it was */
	unsigned align;		/* a power of two */
	uint32_t scope;		/* the scope of the table of parents the object lives in */
	uint64_t offset;	/* set by ir_frame_place: from the start of the frame */
};

/*
 * One parameter of a function, as the body sees it.
 */
struct ir_param {
	enum ir_type type;
	enum ir_ext ext;
	ir_vreg vreg;			/* scalar parameter value */
	uint32_t slot;			/* IR_BLK: the slot the backend fills from the ABI locations, of the layout's size and at least the layout's alignment, or 16 when the layout asks for more (the front end raises it to that of the type, up to 16 but on x86_64, whose back end rounds the address of a slot aligned to more) */
	const struct ir_agg *agg;	/* IR_BLK only */
};

/*
 * How a function may be copied into its callers.
 */
enum ir_inline_mode {
	IR_INLINE_DEFAULT,		/* by size */
	IR_INLINE_HINT,			/* declared inline: a larger size is allowed */
	IR_INLINE_NEVER,		/* __attribute__((noinline)) */
	IR_INLINE_ALWAYS		/* __attribute__((always_inline)): any size */
};

/*
 * The passes that are switched on one by one, one bit each, in sets kept in
 * uint32_t.  A pass is named on the command line by the name ir_pass_by_name
 * reads, and a pass with no bit in a function's set leaves the function as
 * -O1 makes it.
 */
enum ir_pass {
	IR_PASS_SHORT_BRANCH = 1 << 0,		/* "short-branch": the short form of a near branch */
	IR_PASS_PUSH_SAVES = 1 << 1,		/* "push-saves": callee-saved registers saved by push and pop */
	IR_PASS_SIZE_INLINE = 1 << 2,		/* "size-inline": the smaller inlining limits of -Os */
	IR_PASS_NO_FUNCTION_ALIGN = 1 << 3,	/* "no-function-align": no padding of functions to 16 bytes */
	IR_PASS_SLOT_SHARE = 1 << 4,		/* "slot-share": frame slots of different scopes share space */
	IR_PASS_CONST_ARITH = 1 << 5,		/* "const-arith": multiplication and division by constants */
	IR_PASS_COPY_TARGET = 1 << 6,		/* "copy-target": a value made straight in its variable's register */
	IR_PASS_WIDE_COPY = 1 << 7,		/* "wide-copy": copies of the whole register */
	IR_PASS_DROP_EXTEND = 1 << 8,		/* "drop-extend": extensions that change nothing are removed */
	IR_PASS_PLACE = 1 << 9,			/* "place": the order of the blocks and which successor is reached by falling through */
	IR_PASS_ADDRESS = 1 << 10,		/* "address": base, index and scale in one address */
	IR_PASS_FOLD_LOAD = 1 << 11,		/* "fold-load": a load folded into the instruction that uses it */
	IR_PASS_LOOP_TEST = 1 << 12,		/* "loop-test": the test of a loop copied to where the loop goes round (ir_rotate.c) */
	IR_PASS_SCHEDULE = 1 << 13,		/* "schedule": the order of the instructions inside a block, for the CPU of ir_module.tune */
	IR_PASS_PLACE_ORDER = 1 << 14,		/* "place-order": the order of the blocks of a function, placing loop tests at the bottom */
	IR_PASS_TEST_BRANCH = 1 << 15,		/* "test-branch": compare-and-branch and bit-test-and-branch */
	IR_PASS_ROTATE = 1 << 16,		/* "rotate": bit rotation patterns turned into IR_ROTL (ir_rotl.c) */
	IR_PASS_WIDE_MUL = 1 << 17,		/* "wide-mul": 128-bit multiplies using 64x64->128 high-half ops (ir_wide.c) */
	IR_PASS_COMPRESS = 1 << 18		/* "compress": 16-bit compressed instructions on riscv64 */
};

/*
 * The body of a defined function: parameters, slots, blocks and registers. Not
 * SSA: a register may be assigned any number of times.
 */
struct ir_func {
	uint32_t symbol;		/* the module symbol this defines */
	enum ir_type ret_type;
	enum ir_ext ret_ext;
	const struct ir_agg *ret_agg;
	int variadic;
	enum ir_call_conv call_conv;	/* the convention the body is entered by; IR_CC_DEFAULT by default */
	struct zc_vec params;		/* struct ir_param */
	struct zc_vec slots;		/* struct ir_slot */
	struct zc_vec scopes;		/* uint32_t: the parent of each scope, by number; [0] is the root, its own parent, and every other parent's number is below its child's */
	struct zc_vec blocks;		/* struct ir_block *; block 0 is the entry */
	uint32_t vreg_count;		/* registers are 1 .. vreg_count */
	struct zc_vec vreg_types;	/* enum ir_type, index = vreg */
	int calls_alloca;
	int saves_all_callee_saved;	/* __builtin_unwind_init: every callee-saved register is saved in the prologue */
	enum ir_inline_mode inline_mode;	/* how callers may copy this body; IR_INLINE_DEFAULT by default */
	int calls_returns_twice;	/* the body calls setjmp or a function like it: the front end keeps every local variable of such a function in memory, so the passes that turn a slot into a register and the passes that move a value across blocks leave it alone, and no other function copies it or takes its body; 0 by default */
	struct zc_vec omp_regions;	/* struct ir_omp_region, in the order om_region_begin made them; empty (made by ir_func_new) in a function with no OpenMP region and after outlining */
	uint32_t passes;		/* IR_PASS_* this function is compiled with; set by ir_opt_run from the module's set and range, 0 (as -O1) before */
};

/*
 * The kinds of OpenMP regions a function body can hold before outlining.
 */
enum ir_omp_kind {
	IR_OMP_PARALLEL,		/* a parallel construct: the range runs as the body of __zomp_fork */
	IR_OMP_TASK			/* a task construct (not made yet) */
};

/*
 * Flags of an OpenMP region.  The proc_bind bits use the same place and
 * values as the proc_bind bits of the runtime's fork flags (0 for no
 * clause, else the omp_proc_bind_t value: 2 primary, 3 close, 4 spread),
 * so outlining passes flags & IR_OMP_F_PROC_BIND_MASK to __zomp_fork
 * unchanged; the fork's serial bit is made from if_value, never from these
 * flags, and the other bits (UNTIED, MERGEABLE) are for the region only.
 * Bits 0 to 7 are never used by IR_OMP_F_* (the fork flags use them, as
 * the serial bit 0x1).
 *
 * Values referenced: [OMP52] 10.1.4 (proc_bind) and 18.3.1 (the values of
 * omp_proc_bind_t).
 */
#define IR_OMP_F_PROC_BIND_SHIFT	8
#define IR_OMP_F_PROC_BIND_MASK		0xf00U
#define IR_OMP_F_UNTIED			0x10000U	/* TASK: untied clause */
#define IR_OMP_F_MERGEABLE		0x20000U	/* TASK: mergeable clause */

/*
 * One value a TASK region copies into its context when the task is made.
 */
struct ir_omp_copy {
	uint32_t private_slot;		/* the slot inside the region that receives the copy */
	struct ir_operand source;	/* the address of the original: a VREG made before the region, or a GLOBAL */
	uint64_t size;
	unsigned align;
	uint32_t copy_func;		/* the symbol of a function that copies (deep copies of other languages); IR_NONE copies the bytes */
};

/*
 * One OpenMP region of a function before outlining: a range of blocks,
 * slots and registers that the region made, which outlining moves into a
 * function of its own.  Every range is [begin, end).
 *
 * om_region_begin records the begin numbers and om_region_end the end
 * numbers; everything the front end makes in between belongs to the
 * region (so a slot made inside is private to each thread).  The rules
 * every region keeps (ir_verify checks them):
 *  1. A terminator in the range jumps inside the range or to block_end.
 *  2. A block outside the range jumps into it only at block_begin.
 *  3. The slots and registers of the range are not used outside it.
 *  4. A register made outside the range is not assigned inside it.
 *  5. No IR_VASTART inside the range.
 *  6. Nested regions are inside their parent's range; siblings do not
 *     overlap; parent agrees with the nesting.
 *  7. The registers of num_threads and if_value (and of a TASK's priority
 *     and final_value) are made outside.
 *  8. No function with a region reaches ir_opt_run, ir_lower_run, a back
 *     end or the interpreter (outlining runs first); each of them checks
 *     that omp_regions is empty, so a driver that forgot the outlining
 *     pass stops instead of making serial code.
 *  9. No IR_RET inside the range (a terminator that leaves the function);
 *     IR_UNREACHABLE is allowed.
 *  10. Every region is closed: block_end, slot_end and vreg_end are not
 *     IR_NONE.  om_region_begin stores IR_NONE in them as the mark of an
 *     open region and om_region_end fills them; om_region_begin finds the
 *     parent as the innermost region still open.
 *  11. The ranges are sound: block_begin < block_end < the block count
 *     (block_end is the exit block, so it exists), slot_begin <= slot_end
 *     <= the slot count, 1 <= vreg_begin <= vreg_end <= vreg_count + 1
 *     (registers are 1 .. vreg_count; the begin and the end are each the
 *     number the next register gets, vreg_count + 1 when it is recorded).
 *
 * When outlining moves a region's description into the child function,
 * the copies vector moves with it: the child's description owns it, and
 * the parent's entry is removed without freeing it (ir_module_free frees
 * each copies vector once, through the description that holds it).
 *
 * Procedure referenced: [OMP52] 10.1 (parallel: the structured block runs
 * as the implicit task of each thread of the new team).
 */
struct ir_omp_region {
	enum ir_omp_kind kind;
	uint32_t parent;		/* the index of the enclosing region in omp_regions, IR_NONE at the outermost */
	uint32_t block_begin;		/* the entry block of the region */
	uint32_t block_end;		/* the end of the block range (not included), which is also the number of the exit block; IR_NONE while the region is open */
	uint32_t slot_begin;		/* [slot_begin, slot_end): the slots made inside, private to each thread */
	uint32_t slot_end;		/* IR_NONE while the region is open */
	ir_vreg vreg_begin;		/* [vreg_begin, vreg_end): the registers made inside */
	ir_vreg vreg_end;		/* IR_NONE while the region is open */
	struct ir_operand num_threads;	/* an I32 VREG (made before the region) or IMM, the clause's value converted to int by the front end, or NONE without the clause */
	struct ir_operand if_value;	/* an I32 VREG or IMM, 0 or 1 (the front end computed expr != 0; 0: run on one thread), or NONE without the clause */
	unsigned flags;			/* IR_OMP_F_* */
	struct ir_operand priority;	/* TASK: NONE without the clause */
	struct ir_operand final_value;	/* TASK: NONE without the clause */
	struct zc_vec copies;		/* struct ir_omp_copy (TASK); made empty by om_region_begin, owned by the description that holds it (it moves with the description into the child), freed by ir_module_free */
};

/*
 * One pointer in the data image of an object: the address of a symbol plus
 * addend.
 */
struct ir_data_reloc {
	uint64_t offset;		/* within the object; an 8-byte pointer slot */
	uint32_t symbol;
	int64_t addend;
};

/*
 * The data image of a defined object.
 */
struct ir_data {
	struct zc_buf bytes;		/* the initial image; empty for zero-filled objects */
	struct zc_vec relocs;		/* struct ir_data_reloc */
};

/*
 * Whether a symbol is visible outside the module.
 */
enum ir_linkage {
	IR_LINK_EXTERNAL,
	IR_LINK_INTERNAL
};

/*
 * Whether a symbol is a function or an object.
 */
enum ir_symbol_kind {
	IR_SYM_FUNCTION,
	IR_SYM_OBJECT
};

/*
 * One symbol of a module, defined or referenced. Symbols are numbered in
 * first-mention order, which is the order of the output.
 */
struct ir_symbol {
	const char *name;		/* the assembler-level name, interned */
	enum ir_symbol_kind kind;
	enum ir_linkage linkage;
	int defined;
	int weak;			/* __attribute__((weak)) */
	unsigned visibility;		/* ZC_STV_* */
	const char *section;		/* __attribute__((section)), or NULL */
	int keep;			/* __attribute__((used)) */
	int retain;			/* __attribute__((retain)): emits SHF_GNU_RETAIN on the section */
	const char *alias;		/* __attribute__((alias)): the name of the symbol this one is another name of, or NULL */
	int discardable;		/* internal and emitted only if referenced (static inline, C99 inline helpers) */
	int thread_local;		/* C11 _Thread_local object: IR_GLOBALADDR of it is a TLS access */
	/* objects; align also holds what __attribute__((aligned)) asks of a function, 0 for none */
	uint64_t size;
	unsigned align;
	int read_only;			/* const-qualified: .rodata, or .data.rel.ro when it holds pointers and the position is not stated to be fixed */
	int string_literal;
	struct ir_data *data;		/* NULL for an undefined object; bytes empty means .bss */
	/* functions */
	struct ir_func *func;		/* NULL for an undefined function */
};

/*
 * One translation unit in IR: the symbols in first-mention order and an arena
 * for everything they own.
 */
struct ir_module {
	const struct zc_target *target;
	struct zc_arena arena;
	struct zc_vec symbols;		/* struct ir_symbol *, in first-mention order */
	struct zc_hash symbol_index;	/* name -> (index + 1) cast to void * */
	struct zc_diag *diag;
	int may_be_shared;		/* the object may go into a shared object (-G, -shared, -fPIC): C17 TLS model choice */
	int pic;			/* 1 when the code must be position independent (a dynamic link or -fPIC and its kin); x86_64, arm64 and riscv64 do not read it */
	int fixed_address;		/* 1 when the position was stated to be fixed (-fno-pic or -fno-pie last, and no dynamic output is made), so a const object that holds pointers may be read-only data; 0 by default */
	int function_sections;		/* -ffunction-sections: a function that names no section goes to one of its own name; 0 by default */
	int data_sections;		/* -fdata-sections: an object that names no section goes to one of its own name (a string literal stays in the shared one); 0 by default */
	int has_frame_limit;		/* -Wframe-larger-than= is in force; 0 by default */
	uint64_t frame_limit;		/* the bytes a function's frame may reach without a warning, when has_frame_limit */
	int frame_limit_is_error;	/* that warning is an error (-Werror=frame-larger-than=); 0 by default */
	unsigned features;		/* ZC_FEAT_* in force; starts as the target's default_features */
	int openmp;			/* the translation unit was compiled with -fopenmp: the outlining pass may run; 0 by default */
	int omp_runtime_used;		/* 1 once an om_* builder emitted a call of the OpenMP runtime (__zomp_*); outlining then keeps a reference to the runtime's ABI mark; 0 by default */
	int no_inline;			/* -fno-inline: the body of one function is never copied into another; 0 by default */
	struct zc_vec toplevel_asm;	/* const char *, arena-owned, file-scope asm texts in source order */
	uint32_t passes;		/* IR_PASS_* the level and the options chose; 0 by default */
	enum zc_tune tune;		/* the CPU the "schedule" pass orders instructions for; ZC_TUNE_NONE by default */
	uint32_t opt_first;		/* the first function, counted from 1 among the functions with a body in symbol order, that gets the set of passes; 1 by default */
	uint32_t opt_last;		/* the last one; IR_NONE (every function) by default.  A range whose first is above its last gives no function the set */
	int opt_list;			/* 1 to write the number and name of every function with a body to the standard error; 0 by default */
};

/* "No such symbol, block or slot". */
#define IR_NONE 0xffffffffU

/*
 * The state of emission: where instructions go and which location they
 * carry.
 */
struct ir_builder {
	struct ir_module *module;
	struct ir_func *func;
	struct ir_block *block;		/* current block; NULL after a terminator until ir_builder_set_block */
	struct zc_loc loc;		/* copied into every emitted instruction */
	uint32_t scope;			/* the current scope of func->scopes, copied into every emitted call; 0 at init */
};

/*
 * Module and symbols
 */

/*
 * Initializes an empty module for target.
 *
 * target and diag are borrowed and must outlive the module.  Every name of
 * the target's runtime_functions is put in as an undefined external
 * function symbol marked discardable (emitted only when referenced).
 */
void ir_module_init(struct ir_module *module, const struct zc_target *target, struct zc_diag *diag);

/*
 * Frees the module: its arena, arrays, table, data images and functions.
 */
void ir_module_free(struct ir_module *module);

/*
 * Appends one file-scope assembly text to the module.
 *
 * The length bytes at text are copied into the module's arena, with a
 * terminating zero added.  The texts are written to the output in the order
 * they were added, after every symbol.
 */
void ir_module_add_asm(struct ir_module *module, const char *text, size_t length);

/*
 * Returns the number of the symbol named name, creating it if absent.
 *
 * A new symbol is undefined, external, of default visibility; the name is
 * copied into the module arena.  An existing symbol of another kind is an
 * internal error (the front end checks first), except that an undefined
 * runtime function the module put in becomes an object when an object of
 * its name is asked for.  Numbers follow creation
 * order, which is the output order.
 */
uint32_t ir_symbol_get(struct ir_module *module, const char *name, enum ir_symbol_kind kind);

/*
 * Returns the number of the symbol named name, or IR_NONE.
 */
uint32_t ir_symbol_find(const struct ir_module *module, const char *name);

/*
 * Returns the symbol numbered index; out of range is an internal error.
 */
struct ir_symbol *ir_symbol_at(const struct ir_module *module, uint32_t index);

/*
 * Returns the number of symbols of the module.
 */
uint32_t ir_symbol_count(const struct ir_module *module);

/*
 * Returns the number of a runtime function symbol the module was
 * initialized with (memcpy, memset, the binary128 helpers).
 *
 * A name that is not one of the target's runtime functions is an internal
 * error.
 */
uint32_t ir_module_runtime_symbol(const struct ir_module *module, const char *name);

/*
 * Defines symbol as an object of size and align and returns its new data.
 *
 * The image starts empty (zero-filled, .bss); to give initial bytes the
 * caller appends exactly size bytes (zc_buf_zero, then writes).
 */
struct ir_data *ir_data_new(struct ir_module *module, uint32_t symbol, uint64_t size, unsigned align);

/*
 * Records that the 8 bytes at offset of an object hold the address of
 * symbol plus addend.  offset + 8 must not pass the object's size; offset
 * need not be aligned (packed structs).
 */
void ir_data_add_reloc(struct ir_module *module, struct ir_data *data, uint64_t offset, uint32_t symbol, int64_t addend);

/*
 * Returns a new aggregate layout in the module arena.
 *
 * The leaves are copied and sorted by offset (equal offsets by type); an
 * aggregate larger than 64 bytes keeps no leaves.  leaves may be NULL when
 * leaf_count is 0.  abi_align is set to align.
 */
const struct ir_agg *ir_agg_new(struct ir_module *module, uint64_t size, unsigned align, unsigned leaf_count, const struct ir_agg_leaf *leaves);

/*
 * Returns the size in bytes of a value of type: 1, 2, 4, 8, 4, 8, 16, 16, 0
 * for VOID and BLK, and 16 for I128.
 */
unsigned ir_type_size(enum ir_type type);

/*
 * Tells whether type is I8 to I64: 1 or 0.
 */
int ir_type_is_int(enum ir_type type);

/*
 * Tells whether type is F32 to F128: 1 or 0.
 */
int ir_type_is_float(enum ir_type type);

/*
 * Returns the IR type of a pointer value of the module's target: IR_I32 for
 * 4-byte pointers, IR_I64 for 8-byte ones.
 */
enum ir_type ir_pointer_type(const struct ir_module *module);

/*
 * Returns the text name of a type: "i8" ... "f128", "blk", "void".
 */
const char *ir_type_name(enum ir_type type);

/*
 * Returns the text name of an operation: "add", ...
 */
const char *ir_op_name(enum ir_op op);

/*
 * Returns the text name of a condition: "eq" ... "fge".
 */
const char *ir_cond_name(enum ir_cond cond);

/*
 * Returns the text name of a memory order: "relaxed" ... "seq_cst".
 */
const char *ir_order_name(enum ir_memory_order order);

/*
 * Returns the text name of a read-modify-write operation: "xchg", "add", ...
 */
const char *ir_rmw_name(enum ir_rmw_op op);

/*
 * Functions, registers, slots, blocks
 */

/*
 * Defines symbol as a function and returns its new, empty body.
 *
 * Register 0 is a VOID placeholder; there are no blocks yet (the caller
 * makes the entry with ir_block_new).
 */
struct ir_func *ir_func_new(struct ir_module *module, uint32_t symbol, enum ir_type ret_type, const struct ir_agg *ret_agg, int variadic);

/*
 * Returns a new register of type (not VOID or BLK).
 */
ir_vreg ir_vreg_new(struct ir_func *func, enum ir_type type);

/*
 * Returns the type of a register.
 */
enum ir_type ir_vreg_type(const struct ir_func *func, ir_vreg vreg);

/*
 * Returns a new frame slot of size and align (a power of two).
 *
 * The slot starts address_taken (the safe side); the front end clears it
 * for scalars whose address never escapes, which -O1 may promote.  name is
 * for listings and may be NULL.  The slot is in the root scope, which
 * shares space with no other slot.
 */
uint32_t ir_slot_new(struct ir_func *func, uint64_t size, unsigned align, const char *name);

/*
 * Returns the slot numbered slot.
 */
struct ir_slot *ir_slot_at(const struct ir_func *func, uint32_t slot);

/*
 * Returns a new scope of func, a child of the scope numbered parent; a
 * parent that is not a scope of the function is an internal error.
 */
uint32_t ir_scope_new(struct ir_func *func, uint32_t parent);

/*
 * Puts every slot and call of func back into the root scope and leaves the
 * root as its only scope.
 */
void ir_func_clear_scopes(struct ir_func *func);

/*
 * Places the objects of a frame from start upward by the tree of their
 * scopes and returns the end of the last byte used.
 *
 * A scope's objects are placed above the objects of its parents, the larger
 * alignment first and, among equal alignments, in the order given; scopes
 * of which neither holds the other may share bytes.  With parents NULL or
 * scope_count 1 or less, every object is in one scope.  Objects of size 0
 * get no place.  max_align, when not NULL, is set to the largest alignment
 * of a placed object (1 when there is none).
 */
uint64_t ir_frame_place(struct ir_frame_object *objects, uint32_t count, const uint32_t *parents, uint32_t scope_count, uint64_t start, unsigned *max_align);

/*
 * Adds a parameter and returns its number.
 *
 * A scalar parameter gets a new register; a BLK parameter gets a new
 * address-taken slot of the aggregate's size and alignment, which the back
 * end fills from the ABI locations.
 */
uint32_t ir_param_add(struct ir_func *func, enum ir_type type, const struct ir_agg *agg);

/*
 * Returns the parameter numbered index.
 */
struct ir_param *ir_param_at(const struct ir_func *func, uint32_t index);

/*
 * Appends a new empty block to the function and returns it.
 */
struct ir_block *ir_block_new(struct ir_func *func);

/*
 * Returns the block numbered index.
 */
struct ir_block *ir_block_at(const struct ir_func *func, uint32_t index);

/*
 * Returns the number of blocks of the function.
 */
uint32_t ir_block_count(const struct ir_func *func);

/*
 * Returns the instruction numbered index of a block.
 */
struct ir_inst *ir_inst_at(const struct ir_block *block, uint32_t index);

/*
 * Returns the number of instructions of a block.
 */
uint32_t ir_inst_count(const struct ir_block *block);

/*
 * Returns the terminator of a block, or NULL when the block is not yet
 * closed.
 */
struct ir_inst *ir_block_terminator(const struct ir_block *block);

/*
 * Tells whether op is a terminator: 1 or 0.
 */
int ir_op_is_terminator(enum ir_op op);

/*
 * Returns a new call description with arg_count zeroed arguments (module
 * arena).
 */
struct ir_call *ir_call_new(struct ir_module *module, unsigned arg_count);

/*
 * Returns a new switch table with case_count zeroed cases (module arena).
 */
struct ir_switch *ir_switch_new(struct ir_module *module, unsigned case_count);

/*
 * Allocates an inline assembly description with operand_count zeroed
 * operands and clobber_count clobber pointers (NULL), in the module arena.
 * text is NULL and flags 0; the caller fills every field.  operand_count
 * above IR_ASM_MAX_OPERANDS or clobber_count above IR_ASM_MAX_CLOBBERS is
 * an internal error.
 */
struct ir_asm *ir_asm_new(struct ir_module *module, unsigned operand_count, unsigned clobber_count);

/*
 * Operands
 */

/*
 * Returns an empty operand.
 */
struct ir_operand ir_opd_none(void);

/*
 * Returns a register operand.
 */
struct ir_operand ir_opd_vreg(ir_vreg vreg);

/*
 * Returns an integer immediate operand (bits read with the instruction's type).
 */
struct ir_operand ir_opd_imm(uint64_t value);

/*
 * Returns the operand "address of symbol plus offset".
 */
struct ir_operand ir_opd_global(uint32_t symbol, int64_t offset);

/*
 * Returns a block operand (terminators).
 */
struct ir_operand ir_opd_block(uint32_t block);

/*
 * Returns how many operand positions inst has: a[0] to a[2], and for an
 * IR_CALL with a description also the callee, every argument and the
 * result address (arg_count + 2 more); for an IR_ASM with a description
 * the value of every operand (operand_count more).  Every register and
 * block an instruction refers to is at one of these positions or in its
 * switch_table.  The positions of an operation that does not use them
 * hold IR_OPD_NONE.
 */
unsigned ir_inst_operand_count(const struct ir_inst *inst);

/*
 * Returns the operand at index, below ir_inst_operand_count: a[0] to
 * a[2], then the callee, the arguments in order and the result address of
 * a call, or the values of the operands of an asm in order.  The pointer
 * points into the instruction or into its call or asm description in the
 * module arena, so a change through it changes every
 * instruction that shares that description: change only the copies
 * ir_inst_copy made.  An index out of range is an internal error.
 */
struct ir_operand *ir_inst_operand_at(struct ir_inst *inst, unsigned index);

/*
 * Tells whether inst is a pure computation, one whose result depends on its
 * operands alone and that changes nothing else: 1 or 0.  Arithmetic,
 * comparisons and conversions with a result are; constants and addresses of
 * symbols and slots are not.
 */
int ir_inst_is_pure(const struct ir_inst *inst);

/*
 * Copies src into dst, deeply: a call description (with its argument
 * array), an inline assembly description (with its operand array; the
 * text and the clobber names are shared, they are never changed) and a
 * switch table are copied into module's arena, so dst and
 * src share nothing and either can be changed alone.  Every other field
 * is copied as it is.  dst and src must not be the same instruction.
 * Every path that copies IR instructions uses this function.
 */
void ir_inst_copy(struct ir_module *module, struct ir_inst *dst, const struct ir_inst *src);

/*
 * Emission.  Each ir_emit_* returns the result register, or 0 for an
 * operation without one.
 */

/*
 * Initializes a builder for func with no current block.
 */
void ir_builder_init(struct ir_builder *builder, struct ir_module *module, struct ir_func *func);

/*
 * Makes block the place new instructions go.
 */
void ir_builder_set_block(struct ir_builder *builder, struct ir_block *block);

/*
 * Appends a zero-filled instruction of op and type to the current block.
 *
 * The builder's location is copied in.  result stays 0: the caller sets it,
 * to a new register or to an existing one (the IR is not SSA), and sets the
 * operands.  The pointer is invalidated by the next append to the same
 * block.  No current block, or a closed one, is an internal error; a
 * terminator clears the current block.
 */
struct ir_inst *ir_emit(struct ir_builder *builder, enum ir_op op, enum ir_type type);

/*
 * Emits a constant: integer in low, floating object bits in low and high.
 */
ir_vreg ir_emit_const(struct ir_builder *builder, enum ir_type type, uint64_t low, uint64_t high);

/*
 * Emits a copy of a register, immediate or symbol address.
 */
ir_vreg ir_emit_copy(struct ir_builder *builder, enum ir_type type, struct ir_operand value);

/*
 * Emits a binary integer or floating operation.
 */
ir_vreg ir_emit_binary(struct ir_builder *builder, enum ir_op op, enum ir_type type, struct ir_operand left, struct ir_operand right);

/*
 * Emits a unary operation (IR_NEG, IR_NOT, IR_FNEG).
 */
ir_vreg ir_emit_unary(struct ir_builder *builder, enum ir_op op, enum ir_type type, struct ir_operand value);

/*
 * Emits a comparison; the result is an I32 0 or 1, type is the operands'.
 */
ir_vreg ir_emit_compare(struct ir_builder *builder, enum ir_op op, enum ir_cond cond, enum ir_type type, struct ir_operand left, struct ir_operand right);

/*
 * Emits a conversion from type from to type to.
 */
ir_vreg ir_emit_convert(struct ir_builder *builder, enum ir_op op, enum ir_type to, enum ir_type from, struct ir_operand value);

/*
 * Emits the address of a frame slot (I64).
 */
ir_vreg ir_emit_slotaddr(struct ir_builder *builder, uint32_t slot);

/*
 * Emits the address of a symbol plus offset (I64).
 */
ir_vreg ir_emit_globaladdr(struct ir_builder *builder, uint32_t symbol, int64_t offset);

/*
 * Emits a load of type from address + offset; flags are IR_FLAG_*.
 */
ir_vreg ir_emit_load(struct ir_builder *builder, enum ir_type type, struct ir_operand address, int64_t offset, unsigned align, unsigned flags);

/*
 * Emits a store of value of type to address + offset; flags are IR_FLAG_*.
 */
void ir_emit_store(struct ir_builder *builder, enum ir_type type, struct ir_operand address, int64_t offset, struct ir_operand value, unsigned align, unsigned flags);

/*
 * Emits a copy of size bytes from source to destination.
 */
void ir_emit_memcpy(struct ir_builder *builder, struct ir_operand destination, struct ir_operand source, uint64_t size, unsigned align);

/*
 * Emits a fill of size bytes at destination with the low byte of byte.
 */
void ir_emit_memset(struct ir_builder *builder, struct ir_operand destination, struct ir_operand byte, uint64_t size, unsigned align);

/*
 * Emits a stack allocation of size bytes and marks the function as calling
 * alloca.
 */
ir_vreg ir_emit_alloca(struct ir_builder *builder, struct ir_operand size, unsigned align);

/*
 * Emits a save of the stack position (C99 variable-length array scopes).
 */
ir_vreg ir_emit_stacksave(struct ir_builder *builder);

/*
 * Emits a read of the frame pointer of the current function (I64).
 */
ir_vreg ir_emit_frameaddr(struct ir_builder *builder);

/*
 * Emits a read of the return address of the current function (I64).
 */
ir_vreg ir_emit_retaddr(struct ir_builder *builder);

/*
 * Emits a restore of a stack position from ir_emit_stacksave.
 */
void ir_emit_stackrestore(struct ir_builder *builder, struct ir_operand position);

/*
 * Emits an atomic load of type from address.
 */
ir_vreg ir_emit_atomic_load(struct ir_builder *builder, enum ir_type type, struct ir_operand address, enum ir_memory_order order);

/*
 * Emits an atomic store of value to address.
 */
void ir_emit_atomic_store(struct ir_builder *builder, enum ir_type type, struct ir_operand address, struct ir_operand value, enum ir_memory_order order);

/*
 * Emits an atomic read-modify-write; the result is the old value.
 */
ir_vreg ir_emit_atomic_rmw(struct ir_builder *builder, enum ir_rmw_op op, enum ir_type type, struct ir_operand address, struct ir_operand value, enum ir_memory_order order);

/*
 * Emits a compare-and-exchange; the result is an I32 1 on success.
 */
ir_vreg ir_emit_cmpxchg(struct ir_builder *builder, enum ir_type type, struct ir_operand object, struct ir_operand expected, struct ir_operand desired, enum ir_memory_order order, enum ir_memory_order failure_order);

/*
 * Emits a fence; signal_only 1 makes it an atomic_signal_fence.
 */
void ir_emit_fence(struct ir_builder *builder, enum ir_memory_order order, int signal_only);

/*
 * Emits a call; returns a new register for a scalar result, 0 for VOID and
 * BLK.  The builder's scope is recorded in the call.
 */
ir_vreg ir_emit_call(struct ir_builder *builder, struct ir_call *call);

/*
 * Emits an inline assembly statement; flags are 0 or IR_FLAG_VOLATILE.
 * The instruction has no result and type IR_VOID.
 */
void ir_emit_asm(struct ir_builder *builder, struct ir_asm *inline_asm, unsigned flags);

/*
 * Emits va_start on the va_list object at list.
 */
void ir_emit_vastart(struct ir_builder *builder, struct ir_operand list);

/*
 * Emits va_arg: a scalar returns a new register, a BLK copies the argument
 * to destination and returns 0.
 */
ir_vreg ir_emit_vaarg(struct ir_builder *builder, enum ir_type type, struct ir_operand list, struct ir_operand destination, const struct ir_agg *agg);

/*
 * Emits va_copy between two va_list objects.
 */
void ir_emit_vacopy(struct ir_builder *builder, struct ir_operand destination, struct ir_operand source);

/*
 * Emits va_end on the va_list object at list.
 */
void ir_emit_vaend(struct ir_builder *builder, struct ir_operand list);

/*
 * Ends the current block with a branch to target.
 */
void ir_emit_br(struct ir_builder *builder, struct ir_block *target);

/*
 * Ends the current block with a conditional branch (condition I32, nonzero
 * is true).
 */
void ir_emit_cbr(struct ir_builder *builder, struct ir_operand condition, struct ir_block *if_true, struct ir_block *if_false);

/*
 * Ends the current block with a switch.
 *
 * The cases are sorted by value as unsigned; a duplicate is an internal
 * error (the front end reports it first).
 */
void ir_emit_switch(struct ir_builder *builder, enum ir_type type, struct ir_operand value, struct ir_switch *table);

/*
 * Ends the current block with a return of value (NONE for void, the
 * aggregate's address for BLK).
 */
void ir_emit_ret(struct ir_builder *builder, struct ir_operand value);

/*
 * Ends the current block with unreachable.
 */
void ir_emit_unreachable(struct ir_builder *builder);
void ir_emit_trap(struct ir_builder *builder);

/*
 * Checking and text
 */

/*
 * Checks every function and object of the module against the IR rules.
 *
 * Each broken rule is one diagnostic naming the rule.  Returns 0, or -1
 * after diagnostics.
 */
int ir_verify(const struct ir_module *module, struct zc_diag *diag);

/*
 * Checks one function against the IR rules: 0, or -1 after diagnostics.
 */
int ir_verify_func(const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);

/*
 * Appends the text form of the module to out (deterministic).
 */
void ir_print(const struct ir_module *module, struct zc_buf *out);

/*
 * Appends the text form of one function to out.
 */
void ir_print_func(const struct ir_module *module, const struct ir_func *func, struct zc_buf *out);

/*
 * Reads the text form into module, which the caller initialized.
 *
 * The text is untrusted: the reader never reads outside it and always
 * ends.  name is used in messages.  Returns 0, or -1 after diagnostics
 * through the module's diag.
 */
int ir_parse(const char *text, size_t length, const char *name, struct ir_module *module);

/*
 * Interpreter
 */

/*
 * How an interpreted run ended.
 */
enum ir_interp_status {
	IR_INTERP_EXIT,		/* main returned or exit() was called */
	IR_INTERP_ABORT,	/* abort() was called */
	IR_INTERP_TRAP,		/* undefined behaviour or an unsupported operation was met */
	IR_INTERP_LIMIT		/* step, depth or memory limit */
};

/*
 * The entry, arguments and limits of one interpreted run.
 */
struct ir_interp_options {
	const char *entry;		/* "main" */
	int argc;
	const char *const *argv;	/* argv[0..argc-1] */
	uint64_t step_limit;		/* instructions; 0 means 100000000 */
	unsigned depth_limit;		/* nested calls; 0 means 10000 */
	uint64_t memory_limit;		/* bytes of heap and stack; 0 means 256 MiB */
	unsigned omp_team;		/* the team size of a __zomp_fork the interpreter runs as one thread after another (every worksharing to thread 0, barriers doing nothing); 0 and 1 mean a team of 1 */
};

/*
 * What one interpreted run produced; output is freed by
 * ir_interp_result_free.
 */
struct ir_interp_result {
	enum ir_interp_status status;
	int exit_code;			/* EXIT: main's value or exit's argument */
	char message[160];		/* TRAP and LIMIT: what and where ("trap: load out of bounds at f.c:12:5") */
	struct zc_buf output;		/* everything the program wrote with putchar and printf */
	uint64_t steps;
};

/*
 * Sets the default options: entry "main", no arguments, default limits.
 */
void ir_interp_options_init(struct ir_interp_options *options);

/*
 * Runs the module's entry in the interpreter and fills result.
 *
 * External calls are limited to the built-in set (putchar, exit, abort,
 * malloc, free, memcpy, memset, strlen and a subset of printf).  Returns 0
 * when it ran, whatever the status, or -1 when the module cannot start (no
 * entry, an undefined object) after a diagnostic.
 */
int ir_interp_run(const struct ir_module *module, const struct ir_interp_options *options, struct ir_interp_result *result);

/*
 * Frees the output of a result.
 */
void ir_interp_result_free(struct ir_interp_result *result);

/*
 * -O1 passes.  Each pass returns how many changes it made.
 */

/*
 * Returns the set of passes a level of optimization runs: level is 0, 1 or 2
 * and size is 1 for -Os.  Levels 0 and 1 run none.
 */
uint32_t ir_passes_for(int level, int size);

/*
 * Returns the bit of the pass the command line calls name, or 0 for a name of
 * no pass.
 */
uint32_t ir_pass_by_name(const char *name);

/*
 * Optimizes every function of the module at level.
 *
 * Level 0 does nothing but what the general-registers rule below needs;
 * level 1 runs the passes below to a fixed point, at most 8 rounds.  At any
 * level, the module's set of passes is first given to every function with a
 * body in its range (and written by opt_list).
 *
 * Where the code may only use the general registers
 * (ZC_FEAT_GENERAL_REGS_ONLY), at any level and after the passes, the
 * floating constants of a block of a function with a floating value are
 * folded, a float or double constant is stored as the integer of its bytes,
 * and the dead code that leaves behind is removed.
 */
void ir_opt_run(struct ir_module *module, int level);

/*
 * Copies the test of each loop to the end of the loop, where it goes round,
 * so that a round takes one conditional branch instead of a branch to the
 * test and the test's own branch; returns the number of copies made.
 *
 * A function whose set of passes lacks IR_PASS_LOOP_TEST, or that calls a
 * function that returns twice, is left as it is.  Only a test of at most 8
 * instructions made of pure computations, loads, constants and copies is
 * copied, at most twice for one loop.  The blocks whose tests were copied
 * are left in place; ir_opt_simplify_cfg merges them into the block that
 * enters the loop.
 */
unsigned ir_copy_loop_tests(struct ir_func *func);

/*
 * Folds constant address additions within each basic block into subsequent
 * additions and scalar load/store offsets when the combined offset fits the
 * target; returns how many instructions were rewritten.
 *
 * Only runs when func->passes includes IR_PASS_ADDRESS.
 */
unsigned ir_fold_offsets(const struct ir_module *module, struct ir_func *func);

/*
 * Reorders the blocks of func to turn branches into fallthroughs and place
 * loop tests at the bottom of loops; returns how many blocks changed place.
 *
 * Only runs when func->passes includes IR_PASS_PLACE_ORDER.
 */
unsigned ir_place_blocks(struct ir_func *func);

/*
 * Updates every block's index and every terminator target in func according to
 * new_index[old] after blocks are removed or reordered.
 */
void ir_renumber_blocks(struct ir_func *func, const uint32_t *new_index);

/*
 * Rewrites the operations the module's target and features cannot do in
 * instructions into calls of the runtime functions (libgcc and compiler-rt
 * names): software floating point when ZC_FEAT_SOFT_FLOAT is set, and on
 * 32-bit targets the 64-bit integer division, remainder, multiplication,
 * variable shifts and conversions between 64-bit integers and floating
 * point.
 *
 * Runs after ir_opt_run and before cg_compile; the module verifies before
 * and after.  Changes nothing for x86_64, arm64 and riscv64.  Returns 0, or
 * -1 after a diagnostic.
 */
int ir_lower_run(struct ir_module *module);

/*
 * Pads over-aligned frame slots and inserts address rounding after their
 * IR_SLOTADDR instructions for targets other than x86_64.
 *
 * Runs after ir_opt_run and ir_lower_run and before cg_compile; the module
 * verifies before and after.  Leaves x86_64 unchanged, as its instruction
 * selector rounds over-aligned slot addresses directly.
 */
void ir_align_slots(struct ir_module *module);

/*
 * Rewrites every 128-bit integer of the module into 64-bit halves.
 *
 * Each IR_I128 register becomes two IR_I64 registers (the low half keeps
 * the number of the register), every operation on one becomes operations on
 * the halves, and a 128-bit parameter, result or call argument becomes an
 * IR_BLK of 16 bytes aligned to 16 whose two leaves are I64 at offsets 0 and
 * 8, which the three 64-bit targets pass the way their ABIs pass __int128.
 * Division, remainder and the conversions to and from floating point become
 * calls of the runtime functions (__divti3, __floattidf, ...).  No block is
 * added or removed.  Runs once per translation unit, before ir_verify.
 *
 * A function that uses 128-bit integers and holds an OpenMP region is
 * refused.  Returns 0, or -1 after a diagnostic.
 */
int ir_wide_run(struct ir_module *module);

/*
 * Removes unreachable blocks, folds constant branches, threads empty
 * blocks and merges straight-line blocks; returns the change count.
 */
unsigned ir_opt_simplify_cfg(struct ir_func *func);

/*
 * Folds operations on known constants, keeping operations that would trap;
 * returns the change count.
 */
unsigned ir_opt_fold(const struct ir_module *module, struct ir_func *func);

/*
 * Promotes scalar slots whose address does not escape to registers; returns
 * the change count.
 */
unsigned ir_opt_promote(struct ir_func *func);

/*
 * Propagates copies within each block; returns the change count.
 */
unsigned ir_opt_copy_propagate(struct ir_func *func);

/*
 * Rewrites a computation or a load whose value is already in a register
 * (computed, loaded or stored there earlier on every path into the block,
 * along chains of blocks that have one predecessor) as a copy of that
 * register; returns the change count.
 */
unsigned ir_opt_cse(struct ir_func *func);

/*
 * Removes computations whose results are never used and that have no side
 * effect; returns the change count.
 */
unsigned ir_opt_dead_code(struct ir_func *func);

/*
 * Replaces a register that is a copy of another register, or of an integer
 * constant, by its source in every use the copy reaches, including uses in
 * other blocks; the source must hold the same value wherever the copy is
 * read. A function that calls setjmp is left alone. Returns the number of
 * operands replaced.
 */
unsigned ir_opt_single_copies(struct ir_func *func);

/*
 * Redirects a branch whose target block only tests a value that the branching
 * block has just set to a constant straight to the side of the test that the
 * constant selects; the tested block is left for ir_opt_simplify_cfg to
 * remove. A function that calls setjmp is left alone. Returns the number of
 * branches redirected.
 */
unsigned ir_opt_thread_constant(struct ir_func *func);

/*
 * Clears the address_taken mark of every slot that ir_opt_promote could now
 * promote (its address no longer escapes); promotion itself is left to the
 * next ir_opt_promote. A function that calls setjmp is left alone. Returns
 * the number of slots released.
 */
unsigned ir_opt_release_slots(struct ir_func *func);

/*
 * Runs the whole optimization pipeline on one function; the module gives the
 * target and the symbols that calls refer to.
 */
void ir_opt_function(const struct ir_module *module, struct ir_func *func);

/*
 * Rewrites integer divisions and remainders by constant divisors in func
 * into shifts, masks and multiplication, and products with a constant power
 * of two into shifts; returns the number of instructions replaced.
 */
unsigned ir_divide_function(const struct ir_module *module, struct ir_func *func);

/*
 * Rewrites shift-and-or bit rotation idioms in func into IR_ROTL for x86_64
 * and arm64 when func->passes includes IR_PASS_ROTATE; returns the number of
 * instructions replaced.
 */
unsigned ir_find_rotates(const struct ir_module *module, struct ir_func *func);

/*
 * Computes the upper 64 bits of the 128-bit product of left and right.
 *
 * When is_signed is nonzero, both operands are interpreted as two's-complement
 * signed 64-bit integers; otherwise they are interpreted as unsigned 64-bit
 * integers.
 */
uint64_t ir_mulh64(uint64_t left, uint64_t right, int is_signed);

/*
 * Optimizes every function of the module, the callees before their callers,
 * and copies the bodies of small functions, of functions called once and of
 * functions declared always_inline into the calls that name them.  The
 * module must not be marked no_inline; ir_opt_run calls this itself.
 */
void ir_inline_run(struct ir_module *module);

#endif
