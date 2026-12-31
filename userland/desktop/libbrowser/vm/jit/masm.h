/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The macro assembler of the just-in-time compilers.
 *
 * The compilers write their machine code once, against the virtual
 * registers and operations named here; each machine's file
 * (masm-<machine>.c) turns them into that machine's instructions, chooses
 * the physical register of each virtual one, and writes the entry and the
 * exit of a unit's code.  Code is written into a growing buffer of the C
 * library's memory, and the labels are resolved when the whole of it is
 * written (vm_masm_finish).  The code does not depend on where it is put,
 * but for the calls of C functions: branches inside it are relative,
 * everything else outside it is reached through the unit's constant table,
 * whose address comes in at the entry, and each call is made straight to
 * its function, linked once the code has its place (vm_masm_link).
 *
 * A failure is kept in the assembler (its error) and makes every later
 * call do nothing, so a caller looks at the result once, at the finish.
 *
 * This header, masm.c and the machines' files read the C library's headers
 * only and call the C library only, so that a program which writes another
 * machine's code (the tests' dump of the encodings) is built from them alone
 * with VM_MASM_ARCH given from outside.
 */

#ifndef KEILAND_BROWSER_VM_JIT_MASM_H
#define KEILAND_BROWSER_VM_JIT_MASM_H

#include <stddef.h>
#include <stdint.h>

/* The machines and ABIs the macro assembler may write for. */
#define VM_MASM_ARCH_NONE		0
#define VM_MASM_ARCH_X86_64_SYSV	1
#define VM_MASM_ARCH_X86_64_WIN64	2
#define VM_MASM_ARCH_RISCV64		3
#define VM_MASM_ARCH_ARM64		4

/*
 * The machine and ABI this build writes for, decided here only.  A tool that
 * writes another machine's code gives the value from outside.  (The compilers
 * of Windows's arm64 code that mixes with x64 code name x86_64 too, and none
 * of its machine code is written.)
 */
#ifndef VM_MASM_ARCH
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_WIN32) && \
    (defined(__ZEDBSD__) || (defined(__linux__) && !defined(__ANDROID__)))
#define VM_MASM_ARCH	VM_MASM_ARCH_X86_64_SYSV
#elif (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC) && defined(_WIN32)
#define VM_MASM_ARCH	VM_MASM_ARCH_X86_64_WIN64
#elif defined(__aarch64__) && defined(__ZEDBSD__)
#define VM_MASM_ARCH	VM_MASM_ARCH_ARM64
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64 && \
    defined(__ZEDBSD__)
#define VM_MASM_ARCH	VM_MASM_ARCH_RISCV64
#else
#define VM_MASM_ARCH	VM_MASM_ARCH_NONE
#endif
#endif

/*
 * The tag of the engine's int32 values, which the entry keeps in the TAG
 * register (the engine checks that it is its VM_VALUE_INT32_TAG).
 */
#define VM_MASM_TAG_VALUE	UINT64_C(0xFFFE000000000000)

/*
 * The most arguments a C call takes, and the native frame's scratch slots of
 * 8 bytes.  In the Microsoft x64 convention a fifth argument's place on the
 * stack is that of scratch slot 0, so more arguments need another frame.
 */
#define VM_MASM_ARGS_MAX	4U
#define VM_MASM_SCRATCH_SLOTS	2U

/*
 * The native frame from the stack pointer upwards: in the Microsoft x64
 * convention the 32 bytes a called function may write (its shadow space),
 * then the scratch slots, and the locals right above them while a unit's
 * code has taken them.
 */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
#define VM_MASM_SCRATCH_OFFSET	32U
#else
#define VM_MASM_SCRATCH_OFFSET	0U
#endif
#define VM_MASM_SCRATCH_AT(slot)	(VM_MASM_SCRATCH_OFFSET + 8U * (slot))
#define VM_MASM_LOCAL_AT(slot)		VM_MASM_SCRATCH_AT(VM_MASM_SCRATCH_SLOTS + (slot))

/*
 * The most slots of the locals, as many as the compilers ask for at most.
 * Every machine takes them, gives them back and reaches each of them with one
 * instruction, and their bytes with the entry's frame stay below a page of
 * 4 KiB, so that a take needs no probe of the stack and steps over no guard
 * page itself (each machine's file checks both).
 */
#define VM_MASM_LOCALS_MAX	240U

/* The most bytes one function's entry of a relay takes, and the room the code of one unit leaves for its relay. */
#define VM_MASM_RELAY_ENTRY_MAX	40U
#define VM_MASM_RELAY_ROOM	16384U

/*
 * A call of a C function goes straight to the function (no table of
 * addresses is read): the places to link are the assembler's sites.
 */
#define VM_MASM_CALL_SITES	1

/* The bytes of the call at a site: call rel32 on x86_64, bl and jal elsewhere. */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_SYSV || VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
#define VM_MASM_SITE_BYTES	5U
#else
#define VM_MASM_SITE_BYTES	4U
#endif

/* Whether a load and a store want an address that is a multiple of their width (riscv64). */
#if VM_MASM_ARCH == VM_MASM_ARCH_RISCV64
#define VM_MASM_ALIGNED		1
#else
#define VM_MASM_ALIGNED		0
#endif

/*
 * Windows unwinds a stack through a unit by data that describes its entry
 * (vm_masm_unwind), and these are its bytes; the other systems need none.
 */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
#define VM_MASM_UNWIND		1
#define VM_MASM_UNWIND_BYTES	20U
#endif

/* A label that is not one (vm_masm_label_new failed). */
#define VM_MASM_NO_LABEL	UINT32_MAX

/*
 * The virtual registers the compilers name.
 *
 * RUN, REGS, CONSTS and TAG are set by the entry and survive a C call; they
 * never hold a cell.  The temporaries and RET are lost at a C call.  RET may
 * be another name of a temporary, so a call's result is read before any
 * temporary is written.
 */
enum vm_masm_reg {
	VM_MASM_RUN,		/* struct interpreter * */
	VM_MASM_REGS,		/* the frame's registers */
	VM_MASM_CONSTS,		/* the unit's constant table */
	VM_MASM_TAG,		/* VM_MASM_TAG_VALUE */
	VM_MASM_T0,
	VM_MASM_T1,
	VM_MASM_T2,
	VM_MASM_T3,
	VM_MASM_T4,
	VM_MASM_T5,
	VM_MASM_RET,		/* a C call's result */
	VM_MASM_REG_COUNT
};

/*
 * The kinds of a C call's argument: a register's value, a constant, the
 * address of a scratch slot, or the address of a local's slot.
 */
enum vm_masm_arg_kind {
	VM_MASM_ARG_REG,
	VM_MASM_ARG_IMM,
	VM_MASM_ARG_SCRATCH,
	VM_MASM_ARG_LOCAL
};

/* The double registers (lost at a C call). */
enum vm_masm_freg {
	VM_MASM_F0,
	VM_MASM_F1,
	VM_MASM_F2,
	VM_MASM_F3,
	VM_MASM_FREG_COUNT
};

/* The integer conditions of a comparison of a with b: S signed, U unsigned. */
enum vm_masm_cond {
	VM_MASM_EQ,
	VM_MASM_NE,
	VM_MASM_LTS,
	VM_MASM_LES,
	VM_MASM_GTS,
	VM_MASM_GES,
	VM_MASM_LTU,
	VM_MASM_LEU,
	VM_MASM_GTU,
	VM_MASM_GEU,
	VM_MASM_COND_COUNT
};

/*
 * The conditions of a comparison of two doubles.  A NaN on either side makes
 * the first and the ordered ones false, and FNE and FUNORD true.
 */
enum vm_masm_fcond {
	VM_MASM_FEQ,
	VM_MASM_FNE,
	VM_MASM_FLT,
	VM_MASM_FLE,
	VM_MASM_FGT,
	VM_MASM_FGE,
	VM_MASM_FUNORD,
	VM_MASM_FCOND_COUNT
};

/* A place in the code that branches name before or after it is bound. */
typedef uint32_t vm_masm_label;

/*
 * One argument of a C call.
 *
 * A register passes a 64-bit value (a pointer or an engine value).  A C
 * integer of 32 bits is passed as a constant, sign-extended to 64 bits.
 */
struct vm_masm_arg {
	enum vm_masm_arg_kind kind;
	enum vm_masm_reg reg;	/* VM_MASM_ARG_REG */
	int64_t value;		/* VM_MASM_ARG_IMM: the constant; VM_MASM_ARG_SCRATCH and _LOCAL: the slot */
};

/*
 * A place in the code that waits for a label's offset: the machine's kind of
 * patch says what is written there.
 */
struct vm_masm_fixup {
	uint32_t at;		/* the offset of the instruction's field to patch */
	uint32_t label;
	uint32_t kind;
};

/* One call of a C function in the code: what is patched once the code's place is known. */
struct vm_masm_site {
	uint32_t at;		/* the offset of the call instruction */
	uint32_t callee;	/* the function's number among the compiler's */
	uint64_t address;	/* the function */
};

/*
 * One piece of machine code being written, with its labels and the places
 * that wait for them.  It owns its buffers until vm_masm_release.
 */
struct vm_masm {
	unsigned char *bytes;
	size_t size;
	size_t capacity;
	size_t size_max;	/* growing past it is E2BIG */
	int error;		/* 0, ENOMEM, E2BIG (too much code, a branch out of reach), EINVAL (a misuse) */
	uint32_t *labels;	/* each label's offset, UINT32_MAX until bound */
	uint32_t label_count;
	uint32_t label_capacity;
	struct vm_masm_fixup *fixups;
	uint32_t fixup_count;
	uint32_t fixup_capacity;
	uint32_t saved;		/* the machine's bits of the callee-saved registers the entry pushes */
	uint32_t far_labels;	/* the labels below this number may be far from the branches to them */
	struct vm_masm_site *sites;	/* the calls that wait for the code's place */
	uint32_t site_count;
	uint32_t site_capacity;
	uint64_t place_low;	/* the code may be put anywhere in [place_low, place_high); */
	uint64_t place_high;	/* 0 for a range not given, when no call reaches */
	uint32_t far_calls;	/* calls emitted with their function's address, as it does not reach */
	uint32_t locals;	/* the slots the unit's code has taken (a drop keeps the number) */
};

/* The assembler's management (masm.c). */
void vm_masm_init(struct vm_masm *m, size_t size_max);
void vm_masm_release(struct vm_masm *m);
vm_masm_label vm_masm_label_new(struct vm_masm *m);

/*
 * Marks every label made so far as one that a conditional branch may name
 * from far off (the compilers' instruction heads).  A machine whose
 * conditional branches reach the whole of a unit's code takes no notice of it
 * (x86_64, arm64); riscv64 writes the long form of such a branch.
 */
void vm_masm_far_labels(struct vm_masm *m);
void vm_masm_bind(struct vm_masm *m, vm_masm_label label);
size_t vm_masm_offset(const struct vm_masm *m);
int vm_masm_finish(struct vm_masm *m);
int vm_masm_supported(void);
void vm_masm_emit_bytes(struct vm_masm *m, const void *bytes, size_t count);

/* Says where the code may be put, anywhere in [low, high): what decides whether a call reaches.  Without it no call does. */
void vm_masm_place_range(struct vm_masm *m, uint64_t low, uint64_t high);

/* What the machines' files use from masm.c: writing, failing and waiting for a label. */
void vm_masm_put8(struct vm_masm *m, uint32_t byte);
void vm_masm_put32(struct vm_masm *m, uint32_t word);
void vm_masm_put64(struct vm_masm *m, uint64_t word);
void vm_masm_fail(struct vm_masm *m, int error);
void vm_masm_wait(struct vm_masm *m, vm_masm_label label, uint32_t at, uint32_t kind);
void vm_masm_patch32(struct vm_masm *m, uint32_t at, uint32_t word);
void vm_masm_put_site(struct vm_masm *m, uint32_t at, uint32_t callee, uint64_t address);
uint32_t vm_masm_locals_take(struct vm_masm *m, uint32_t slots);
uint32_t vm_masm_locals_drop(struct vm_masm *m, uint32_t slots);
int vm_masm_local_taken(struct vm_masm *m, int64_t slot);

/* What masm.c uses from the machine's file: resolving one place that waited for a label. */
int vm_masm_arch_patch(struct vm_masm *m, const struct vm_masm_fixup *fixup, uint32_t target);

/* The sizes (the machine's file). */
size_t vm_masm_code_max(void);
uint32_t vm_masm_island_reach(void);

/* The entry and the exit of a unit's code. */
void vm_masm_prologue(struct vm_masm *m);
void vm_masm_epilogue(struct vm_masm *m, vm_masm_label exit);

/*
 * Writes, after the last of a unit's code, what the system needs to give back
 * the unit's frame when it unwinds a stack, and gives its offset, which is
 * where the code ends.  Every writer of a unit, whose entry is at offset 0,
 * calls it after the exit and before the finish, and hands the offset to what
 * places the unit (vm_jit_place).  Where the system needs nothing
 * (VM_MASM_UNWIND not defined) it writes nothing and gives 0.
 */
uint32_t vm_masm_unwind(struct vm_masm *m);

/* Moves of 64 bits. */
void vm_masm_mov(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg src);
void vm_masm_mov_imm(struct vm_masm *m, enum vm_masm_reg dst, int64_t value);
void vm_masm_mov_imm32(struct vm_masm *m, enum vm_masm_reg dst, int32_t value);

/*
 * Memory at base plus disp (and plus index shifted, for the _index forms).
 * An index's shift is 0 to 3; any other is EINVAL.  riscv64 takes only a disp
 * that is a multiple of the access's width (else EINVAL), and its templates
 * keep base (plus the shifted index) a multiple of it too.
 */
void vm_masm_load64(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg base, int32_t disp);
void vm_masm_load32u(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg base, int32_t disp);
void vm_masm_load32s(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg base, int32_t disp);
void vm_masm_load8u(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg base, int32_t disp);
void vm_masm_store64(struct vm_masm *m, enum vm_masm_reg src, enum vm_masm_reg base, int32_t disp);
void vm_masm_store32(struct vm_masm *m, enum vm_masm_reg src, enum vm_masm_reg base, int32_t disp);
void vm_masm_store8(struct vm_masm *m, enum vm_masm_reg src, enum vm_masm_reg base, int32_t disp);
void vm_masm_store32_imm(struct vm_masm *m, enum vm_masm_reg base, int32_t disp, int32_t value);
void vm_masm_store8_imm(struct vm_masm *m, enum vm_masm_reg base, int32_t disp, uint8_t value);
void vm_masm_load64_index(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg base, enum vm_masm_reg index, unsigned shift, int32_t disp);
void vm_masm_store64_index(struct vm_masm *m, enum vm_masm_reg src, enum vm_masm_reg base, enum vm_masm_reg index, unsigned shift, int32_t disp);

/*
 * The native frame's scratch slots, whose addresses the machine's file knows.
 * They are at the bottom of the frame as the stack pointer stands, so a value
 * in one does not stay across a take or a drop of the locals: it is read
 * before the next of them.
 */
void vm_masm_load_scratch(struct vm_masm *m, enum vm_masm_reg dst, uint32_t slot);
void vm_masm_store_scratch(struct vm_masm *m, enum vm_masm_reg src, uint32_t slot);

/*
 * The locals of the native frame: slots of 8 bytes that a unit's code takes
 * below the frame its entry built, above the scratch slots.  The epilogue and
 * going on in another unit (vm_masm_enter_unit) want the frame as the entry
 * built it, so each path to them gives the locals back with a drop of the
 * same count, once.  A unit's code takes once, and a drop does not forget the
 * take: code written after it, which other paths reach, still uses the
 * locals.  Neither a take nor a drop changes a virtual register, and the
 * stack stays a multiple of 16 at a call.  No slot takes no instruction.
 * A count past VM_MASM_LOCALS_MAX, a second take, a drop of another count
 * than the take's, and a load, a store or an address of a slot that is not
 * below the count taken are EINVAL.
 */
void vm_masm_frame_take(struct vm_masm *m, uint32_t slots);
void vm_masm_frame_drop(struct vm_masm *m, uint32_t slots);
void vm_masm_load_local(struct vm_masm *m, enum vm_masm_reg dst, uint32_t slot);
void vm_masm_store_local(struct vm_masm *m, enum vm_masm_reg src, uint32_t slot);

/*
 * Integer operations of 64 bits (an immediate is sign-extended).  A constant
 * shift's count is 0 to 63; any other is EINVAL.
 */
void vm_masm_add(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_sub(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_and(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_or(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_xor(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_addi(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, int32_t value);
void vm_masm_andi(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, int32_t value);
void vm_masm_ori(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, int32_t value);
void vm_masm_xori(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, int32_t value);
void vm_masm_shli(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, unsigned count);
void vm_masm_shri(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, unsigned count);
void vm_masm_sari(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, unsigned count);

/* A shift's or a rotation's count is a register whose low 6 bits count. */
void vm_masm_mul(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_shl(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
void vm_masm_shr(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
void vm_masm_sar(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
void vm_masm_rotr(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);

/*
 * Integer operations of 32 bits: they read the low 32 bits of their inputs
 * only, and leave the high 32 bits of the result 0 (but sext32).  A shift's
 * or a rotation's count is a register whose low 5 bits count.
 */
void vm_masm_add32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_sub32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_and32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_or32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_xor32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_shl32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
void vm_masm_shr32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
void vm_masm_sar32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
void vm_masm_mul32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
void vm_masm_rotr32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
void vm_masm_not32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a);
void vm_masm_zext32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a);
void vm_masm_sext32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a);

/* Signed 32-bit operations that branch to label on an overflow (dst is then undefined). */
void vm_masm_add32_ovf(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b, vm_masm_label label);
void vm_masm_sub32_ovf(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b, vm_masm_label label);
void vm_masm_add32i_ovf(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_reg a, int32_t value, vm_masm_label label);

/*
 * The remainder of T0 by T1 into T0, losing T2.  The caller makes sure that
 * T0 is not negative and T1 is positive.
 */
void vm_masm_srem32(struct vm_masm *m);

/* The kinds of a division: signed or unsigned, the quotient or the remainder. */
enum vm_masm_division {
	VM_MASM_DIVS,
	VM_MASM_DIVU,
	VM_MASM_REMS,
	VM_MASM_REMU,
	VM_MASM_DIVISION_COUNT
};

/*
 * Divides T0 by T1, 64 bits when wide is not 0 or else the low 32 bits of
 * each, and gives the quotient or the remainder in T0 (of 32 bits, with the
 * high half 0), losing T2.  The caller makes sure that T1 is not 0, and for
 * the signed kinds that it is not -1: the machines differ there, and one traps.
 */
void vm_masm_divide(struct vm_masm *m, enum vm_masm_division kind, int wide);

/* Branches (the 32-bit forms compare the low 32 bits; an immediate is sign-extended). */
void vm_masm_branch(struct vm_masm *m, enum vm_masm_cond cond, enum vm_masm_reg a, enum vm_masm_reg b, vm_masm_label label);
void vm_masm_branch32(struct vm_masm *m, enum vm_masm_cond cond, enum vm_masm_reg a, enum vm_masm_reg b, vm_masm_label label);
void vm_masm_branch_imm(struct vm_masm *m, enum vm_masm_cond cond, enum vm_masm_reg a, int32_t value, vm_masm_label label);
void vm_masm_branch32_imm(struct vm_masm *m, enum vm_masm_cond cond, enum vm_masm_reg a, int32_t value, vm_masm_label label);
void vm_masm_jump(struct vm_masm *m, vm_masm_label label);

/*
 * Doubles.  The moves copy the 64 bits as they are.  The arithmetic is IEEE
 * 754's binary64, rounded to nearest; which NaN it gives is the machine's.
 */
void vm_masm_fmov_from(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_reg src);
void vm_masm_fmov_to(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_freg src);
void vm_masm_fadd(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);
void vm_masm_fsub(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);
void vm_masm_fmul(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);
void vm_masm_fdiv(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);

/* Turns the sign bit over, a NaN's too. */
void vm_masm_fneg(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a);

/*
 * Between a double and the int32 in a register's low 32 bits.  To an int32 it
 * cuts the fraction off.  Of a NaN, and where what is left is no int32's
 * value, it gives some int32 without a trap: which one differs between the
 * machines.  The high 32 bits it leaves are not defined.
 */
void vm_masm_fcvt_from_i32(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_reg src);
void vm_masm_fcvt_to_i32(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_freg src);

/* Between the widths of floating point: exact to a double, rounded to nearest to a single.  Which NaN is the machine's. */
void vm_masm_fpromote(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a);
void vm_masm_fdemote(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a);

/*
 * Between a double or a single and the int64 of a register, rounded once to
 * nearest.  To an int64 it cuts the fraction off; a number out of range gives
 * INT64_MIN or INT64_MAX and a NaN some int64, without a trap.
 */
void vm_masm_fcvt_from_i64(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_reg src);
void vm_masm_fcvt32_from_i64(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_reg src);
void vm_masm_fcvt_to_i64(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_freg src);

/* Loads the constant table's entry index (0 to INT32_MAX / 8; any other is EINVAL) as a double's bits. */
void vm_masm_fload_const(struct vm_masm *m, enum vm_masm_freg dst, uint32_t index);

/* Compares two doubles and branches. */
void vm_masm_fbranch(struct vm_masm *m, enum vm_masm_fcond cond, enum vm_masm_freg a, enum vm_masm_freg b, vm_masm_label label);

/*
 * A double from memory at base plus disp, to memory, and its square root,
 * rounded to nearest.  The rule of disp is load64's.
 */
void vm_masm_fload64(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_reg base, int32_t disp);
void vm_masm_fstore64(struct vm_masm *m, enum vm_masm_freg src, enum vm_masm_reg base, int32_t disp);
void vm_masm_fsqrt(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a);

/* The arithmetic of two values: addition, subtraction, multiplication and division. */
enum vm_masm_arithmetic {
	VM_MASM_FADD,
	VM_MASM_FSUB,
	VM_MASM_FMUL,
	VM_MASM_FDIV,
	VM_MASM_ARITHMETIC_COUNT
};

/*
 * Singles (IEEE 754's binary32), which a double register holds in the
 * machine's own way: one comes in by fload32 or as the result of an operation
 * on singles, and goes out by fmov32_to, which leaves the high half of dst 0.
 * The rest of the register is not said to be anything.  A disp of fload32 is
 * as load32's: riscv64 takes only a multiple of 4.  The arithmetic and the
 * square root are rounded to nearest; which NaN they give is the machine's.
 * The comparisons are fbranch's, with singles.
 */
void vm_masm_fload32(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_reg base, int32_t disp);
void vm_masm_fmov32_to(struct vm_masm *m, enum vm_masm_reg dst, enum vm_masm_freg src);
void vm_masm_farith32(struct vm_masm *m, enum vm_masm_arithmetic op, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);
void vm_masm_fsqrt32(struct vm_masm *m, enum vm_masm_freg dst, enum vm_masm_freg a);
void vm_masm_fbranch32(struct vm_masm *m, enum vm_masm_fcond cond, enum vm_masm_freg a, enum vm_masm_freg b, vm_masm_label label);

/*
 * Calls the C function at address, number callee among the compiler's, with
 * args[0..count), count at most VM_MASM_ARGS_MAX: the registers' values are
 * moved into the ABI's argument registers as one parallel move, then the
 * constants and the slots' addresses (scratch and local) are written.  The
 * result is in RET (a C int in its low 32 bits); every temporary, RET and
 * double register is lost.
 *
 * The call is straight to the function when it reaches from every place the
 * code may be put (vm_masm_place_range), and a site is then left for
 * vm_masm_link; else the function's address is put in a register and called
 * through it.  A machine whose call reaches nothing far (riscv64) calls a
 * relay (vm_masm_relay) by the number callee, and leaves a site always.
 */
void vm_masm_call(struct vm_masm *m, uint32_t callee, uint64_t address, uint32_t count, const struct vm_masm_arg *args);

/*
 * Goes on in another unit's machine code, whose frame has the same shape (the
 * locals are given back first): REGS is read from scratch slot 0 and CONSTS
 * from slot 1, and the address in RET is jumped to.
 */
void vm_masm_enter_unit(struct vm_masm *m);

/* How far a call reaches (0 for a machine without the assembler): where the code region is to be. */
uint64_t vm_masm_call_reach(void);

/*
 * The relay of a machine whose call does not reach the C functions: its size
 * for count functions (0 where none is needed), how far from its start a call
 * may be, and whether a relay in [low, high) is to use its far form, which
 * reaches every address.
 */
size_t vm_masm_relay_size(uint32_t count, int use_far);
uint32_t vm_masm_relay_reach(void);
int vm_masm_relay_far(const uint64_t *addresses, uint32_t count, uint64_t low, uint64_t high);

/* Writes the relay that runs at place into bytes: entry i goes to addresses[i] (0 for none).  0, or an error. */
int vm_masm_relay(unsigned char *bytes, uint64_t place, const uint64_t *addresses, uint32_t count, int use_far);

/*
 * Writes the calls of code that runs at place into bytes, the code's copy:
 * the only place that computes an address from where code is.  relay and far
 * are those of the relay the calls go through (0 where there is none).  0, or
 * EINVAL when a call does not reach.
 */
int vm_masm_link(const struct vm_masm_site *sites, uint32_t count, unsigned char *bytes, uint64_t place, uint64_t relay, int use_far);

/*
 * Runs the code of every operation above on this machine and compares it with
 * C: 0, the number of the group that failed, or ENOTSUP where the code is not
 * this machine's.  It is masm-check.c's, which needs the engine's code region:
 * a program of the macro assembler alone does not have it.
 */
int vm_masm_check(int64_t *detail);

#endif
