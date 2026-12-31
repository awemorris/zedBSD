/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The macro assembler's x86_64 machine, for the System V ABI (zedBSD and
 * Linux) and for the Microsoft x64 calling convention (Windows).
 *
 * The fixed registers are callee-saved ones in both (RUN rbx, REGS r12,
 * CONSTS r13, TAG r14), so they survive the C calls; the temporaries are
 * caller-saved and RET is rax, the same register as T0:
 *
 *			System V		Microsoft x64
 *	T0, T1, T2	rax, rcx, rdx		the same
 *	T3, T4, T5	rsi, rdi, r8		r8, r9, r10
 *	this file's	r10, r11		r11
 *	F0 to F3	xmm0 to xmm3		the same
 *	this file's	xmm15			xmm5
 *	left alone	r9, r15			rsi, rdi, r15, xmm6 to xmm15
 *
 * This file's registers hold what an operation needs on the way (a shift's
 * value, a cycle of a call's arguments).  The ABI's argument registers are
 * named only in x86_arguments.
 *
 * The entry builds a frame with rbp, pushes the fixed registers and keeps
 * two scratch slots of 8 bytes in the native frame, sized so that the stack
 * is aligned to 16 bytes at every call the code makes.  The slots are at the
 * frame's bottom, in the Microsoft convention above the shadow space of 32
 * bytes that every called function may write.
 *
 * Windows unwinds a stack through a unit by the shape of its code, so a unit
 * for the Microsoft convention keeps to two rules.  The entry moves rsp for
 * the last time before it sets rbp, so that rbp alone gives the frame back
 * wherever the locals have moved rsp to.  And no unit holds a jmp with a
 * rel32 that leaves the unit or goes back to its first byte, nor a jmp to a
 * register with REX.W: the system's unwinder reads those three as the end of
 * an exit; nor does a unit hold a jmp through memory.  Code leaves a unit by
 * a call, or by jmp rax without REX.W (vm_masm_enter_unit).  The unwind data after the code (vm_masm_unwind) says
 * what the entry pushes and takes, the same for every unit: machine code may
 * go on from one unit into another within the frame the first one built, so an
 * entry that changes changes for all of them, with the data.
 */

#include "masm.h"

#include <errno.h>
#include <stdint.h>

#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_SYSV || VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64

/* The physical registers, by their numbers in the encodings. */
#define X86_RAX		0U
#define X86_RCX		1U
#define X86_RDX		2U
#define X86_RBX		3U
#define X86_RSP		4U
#define X86_RBP		5U
#define X86_RSI		6U
#define X86_RDI		7U
#define X86_R8		8U
#define X86_R9		9U
#define X86_R10		10U
#define X86_R11		11U
#define X86_R12		12U
#define X86_R13		13U
#define X86_R14		14U

/* The double register that belongs to this file: one that a called function need not keep. */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
#define X86_XMM_SPARE	5U
#else
#define X86_XMM_SPARE	15U
#endif

/* The prefixes that choose what an instruction of the 0F table works on: a scalar double or single, or packed ones. */
#define X86_PREFIX_NONE		0U
#define X86_PREFIX_SCALAR	0xf2U
#define X86_PREFIX_SINGLE	0xf3U
#define X86_PREFIX_PACKED	0x66U

/* The one kind of waiting place: a 32-bit displacement from the end of its field. */
#define X86_FIXUP_REL32		1U

/* The most machine code of one unit. */
#define X86_CODE_MAX		((size_t)4U * 1024U * 1024U)

/* The bytes of the scratch slots and of what is below them, at the bottom of the native frame. */
#define X86_SCRATCH_BYTES	(VM_MASM_SCRATCH_OFFSET + 8U * VM_MASM_SCRATCH_SLOTS)

/* The bytes of the entry's code up to the end of the mov that sets rbp, in the Microsoft convention. */
#define X86_WIN64_PROLOG_BYTES	15U

/* The bytes of the frame below the pushed registers, which the unwind data names, in the Microsoft convention. */
#define X86_WIN64_FRAME_BYTES	48U

/* The alignment of the unwind data, and the byte the code is filled with up to it (int3). */
#define X86_UNWIND_ALIGN	4U
#define X86_UNWIND_FILL		0xccU

/* No index register in a memory operand. */
#define X86_NO_INDEX		(-1)

/* The physical register of each virtual one. */
static const unsigned char x86_registers[VM_MASM_REG_COUNT] = {
	X86_RBX,	/* VM_MASM_RUN */
	X86_R12,	/* VM_MASM_REGS */
	X86_R13,	/* VM_MASM_CONSTS */
	X86_R14,	/* VM_MASM_TAG */
	X86_RAX,	/* VM_MASM_T0 */
	X86_RCX,	/* VM_MASM_T1 */
	X86_RDX,	/* VM_MASM_T2 */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
	X86_R8,		/* VM_MASM_T3 */
	X86_R9,		/* VM_MASM_T4 */
	X86_R10,	/* VM_MASM_T5 */
#else
	X86_RSI,	/* VM_MASM_T3 */
	X86_RDI,	/* VM_MASM_T4 */
	X86_R8,		/* VM_MASM_T5 */
#endif
	X86_RAX		/* VM_MASM_RET */
};

/*
 * The argument registers of a C call, in order, and the registers the entry
 * receives its arguments in.
 * Values referenced: System V Application Binary Interface, AMD64
 * Architecture Processor Supplement (version 1.0) (the INTEGER class's
 * registers rdi, rsi, rdx, rcx, r8, r9; rbx, rbp, r12 to r15 preserved across
 * a call).
 * Values referenced: Microsoft, x64 calling convention and x64 ABI conventions
 * (the first four integer arguments in rcx, rdx, r8, r9, with 32 bytes of
 * shadow space for them above the return address and a fifth argument above
 * it; rbx, rbp, rdi, rsi, rsp, r12 to r15 and xmm6 to xmm15 nonvolatile).
 */
static const unsigned char x86_arguments[VM_MASM_ARGS_MAX] = {
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
	X86_RCX,
	X86_RDX,
	X86_R8,
	X86_R9
#else
	X86_RDI,
	X86_RSI,
	X86_RDX,
	X86_RCX
#endif
};

/* The callee-saved registers the entry pushes after rbp, in the order of the pushes. */
static const unsigned char x86_saved[] = {
	X86_RBX,
	X86_R12,
	X86_R13,
	X86_R14
};

#ifdef VM_MASM_UNWIND
/*
 * What tells the system how to give back the frame of a unit: the operations
 * of the entry from the last to the first, each with the offset of the
 * instruction after it.
 * Values referenced: Microsoft, x64 exception handling (UNWIND_INFO: version 1
 * and no flags, the entry's size, the count of codes, the frame register and
 * its offset; UNWIND_CODE: the offset, then the operation in the low 4 bits
 * and its value in the high ones; UWOP_PUSH_NONVOL 0, UWOP_ALLOC_SMALL 2 of
 * 8 * value + 8 bytes, UWOP_SET_FPREG 3; an even number of codes).
 */
static const unsigned char x86_unwind[VM_MASM_UNWIND_BYTES] = {
	0x01U, X86_WIN64_PROLOG_BYTES, 7U, X86_RBP,
	15U, 0x03U,					/* mov rbp, rsp */
	12U, (((X86_WIN64_FRAME_BYTES - 8U) / 8U) << 4) | 2U,	/* sub rsp, 48 */
	8U, X86_R14 << 4,				/* push r14 */
	6U, X86_R13 << 4,				/* push r13 */
	4U, X86_R12 << 4,				/* push r12 */
	2U, X86_RBX << 4,				/* push rbx */
	1U, X86_RBP << 4,				/* push rbp */
	0U, 0U						/* no operation: the codes are even in number */
};
#endif

#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
/* The shadow space and the scratch slots, with no place for an argument on the stack. */
_Static_assert(VM_MASM_ARGS_MAX <= 4U, "a fifth argument's place is scratch slot 0");
_Static_assert(X86_SCRATCH_BYTES == 48U, "the shadow space and the scratch slots are 48 bytes");
#endif

/* The virtual double registers are xmm0 and on, below this file's own (and so below xmm6, which is the caller's). */
_Static_assert((unsigned)VM_MASM_FREG_COUNT <= X86_XMM_SPARE, "the spare double register is no virtual one");

/*
 * The most locals and the entry's frame (the return address, rbp, the saved
 * registers, the shadow space, the scratch slots and at most 8 bytes of
 * padding) stay below a page.
 */
_Static_assert(8U * VM_MASM_LOCALS_MAX + 8U * (2U + sizeof(x86_saved) / sizeof(x86_saved[0])) + X86_SCRATCH_BYTES + 8U < 4096U,
    "the locals and an entry's frame fit a page");

/*
 * The condition of each comparison, as the low 4 bits of a Jcc's opcode.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (Jcc: E 4, NE 5, L C, LE E, G F, GE D, B 2,
 * BE 6, A 7, AE 3 in 0F 80+cc).
 */
static const unsigned char x86_conditions[VM_MASM_COND_COUNT] = {
	0x4U,	/* VM_MASM_EQ */
	0x5U,	/* VM_MASM_NE */
	0xcU,	/* VM_MASM_LTS */
	0xeU,	/* VM_MASM_LES */
	0xfU,	/* VM_MASM_GTS */
	0xdU,	/* VM_MASM_GES */
	0x2U,	/* VM_MASM_LTU */
	0x6U,	/* VM_MASM_LEU */
	0x7U,	/* VM_MASM_GTU */
	0x3U	/* VM_MASM_GEU */
};

/*
 * The opcode of each arithmetic operation of two singles, after the prefix F3,
 * in the order of enum vm_masm_arithmetic.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ADDSS, F3 0F 58 /r; SUBSS, F3 0F 5C /r;
 * MULSS, F3 0F 59 /r; DIVSS, F3 0F 5E /r).
 */
static const unsigned x86_single_opcodes[VM_MASM_ARITHMETIC_COUNT] = {
	0x0f58U,	/* VM_MASM_FADD */
	0x0f5cU,	/* VM_MASM_FSUB */
	0x0f59U,	/* VM_MASM_FMUL */
	0x0f5eU		/* VM_MASM_FDIV */
};

static unsigned x86_reg(struct vm_masm *m, enum vm_masm_reg reg);
static unsigned x86_freg(struct vm_masm *m, enum vm_masm_freg reg);
static unsigned x86_frame_bytes(uint32_t saved);
static void x86_rex(struct vm_masm *m, unsigned wide, unsigned reg, unsigned index, unsigned base, int force);
static void x86_opcode(struct vm_masm *m, unsigned opcode);
static void x86_rr(struct vm_masm *m, unsigned wide, unsigned opcode, unsigned reg, unsigned rm);
static void x86_mem(struct vm_masm *m, unsigned wide, int force, unsigned opcode, unsigned reg, unsigned base, int index, unsigned scale, int32_t disp);
static void x86_group1(struct vm_masm *m, unsigned wide, unsigned digit, unsigned rm, int32_t value);
static void x86_shift(struct vm_masm *m, unsigned digit, unsigned rm, unsigned count);
static void x86_push(struct vm_masm *m, unsigned reg);
static void x86_pop(struct vm_masm *m, unsigned reg);
static void x86_mov_imm(struct vm_masm *m, unsigned reg, int64_t value);
static void x86_alu(struct vm_masm *m, unsigned wide, unsigned opcode, int commutative, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
static void x86_mul(struct vm_masm *m, unsigned wide, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg b);
static void x86_shift_by(struct vm_masm *m, unsigned wide, unsigned digit, enum vm_masm_reg dst, enum vm_masm_reg a, enum vm_masm_reg count);
static void x86_jump_to(struct vm_masm *m, unsigned opcode, vm_masm_label label);
static void x86_jcc(struct vm_masm *m, enum vm_masm_cond cond, vm_masm_label label);
static void x86_sse(struct vm_masm *m, unsigned prefix, unsigned wide, unsigned opcode, unsigned reg, unsigned rm);
static void x86_fmov(struct vm_masm *m, unsigned dst, unsigned src);
static void x86_farith(struct vm_masm *m, unsigned prefix, unsigned opcode, int commutative, enum vm_masm_freg dst, enum vm_masm_freg a, enum vm_masm_freg b);
static void x86_fbranch(struct vm_masm *m, unsigned prefix, enum vm_masm_fcond cond, enum vm_masm_freg a, enum vm_masm_freg b, vm_masm_label label);
static void x86_funary(struct vm_masm *m, unsigned prefix, unsigned opcode, enum vm_masm_freg dst, enum vm_masm_freg a);
static void x86_fcvt_from_i64(struct vm_masm *m, unsigned prefix, enum vm_masm_freg dst, enum vm_masm_reg src);
static void x86_arguments_move(struct vm_masm *m, uint32_t count, const struct vm_masm_arg *args);
static int x86_reaches(uint64_t from, uint64_t to);
static int x86_call_reaches(const struct vm_masm *m, uint64_t address);

/*
 * Gives the most machine code of one unit.
 */
size_t
vm_masm_code_max(void)
{
	return X86_CODE_MAX;
}

/*
 * Gives the distance a conditional branch to a cold path surely reaches:
 * a rel32 reaches the whole of a unit, so the cold paths need no island.
 */
uint32_t
vm_masm_island_reach(void)
{
	return UINT32_MAX;
}

/*
 * Resolves one waiting place: the displacement from the end of its field to
 * the label.
 */
int
vm_masm_arch_patch(
	struct vm_masm *m,
	const struct vm_masm_fixup *fixup,
	uint32_t target)
{
	int64_t distance;

	/* No other kind is written. */
	if (fixup->kind != X86_FIXUP_REL32)
		return EINVAL;

	/* The displacement counts from the end of the 4 bytes of the field. */
	distance = (int64_t)target - ((int64_t)fixup->at + 4);
	if (distance < INT32_MIN || distance > INT32_MAX)
		return E2BIG;

	/* Writes it over the field. */
	vm_masm_patch32(m, fixup->at, (uint32_t)(int32_t)distance);
	return m->error;
}

/*
 * Writes a unit's entry, called from C as entry(run, registers, consts,
 * target): it builds the native frame, sets the fixed registers and jumps to
 * target.
 *
 * rbp is set right after its push for the System V ABI, where a debugger walks
 * the frames by it, and once rsp has its last value for the Microsoft
 * convention, whose unwinder gives back the frame from rbp.
 */
void
vm_masm_prologue(
	struct vm_masm *m)
{
	unsigned frame;
	size_t i;
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
	size_t begin;

	/* Where the entry begins. */
	begin = vm_masm_offset(m);
#endif

	/*
	 * push rbp; mov rbp, rsp (System V).
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (PUSH, 50+rd; MOV, REX.W 89 /r).
	 */
	x86_push(m, X86_RBP);
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_SYSV
	x86_rr(m, 1, 0x89U, X86_RSP, X86_RBP);
#endif

	/* Pushes the callee-saved registers the fixed ones live in. */
	m->saved = 0;
	for (i = 0; i < sizeof(x86_saved) / sizeof(x86_saved[0]); i++) {
		x86_push(m, x86_saved[i]);
		m->saved |= 1U << x86_saved[i];
	}

	/*
	 * sub rsp, frame: the scratch slots and what is below them, with the
	 * stack aligned to 16 at a call.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (SUB, REX.W 83 /5 ib).
	 */
	frame = x86_frame_bytes(m->saved);
	x86_group1(m, 1, 5U, X86_RSP, (int32_t)frame);

#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
	/* mov rbp, rsp (Microsoft); what describes the entry to the unwinder counts on its length. */
	x86_rr(m, 1, 0x89U, X86_RSP, X86_RBP);
	if (vm_masm_offset(m) - begin != X86_WIN64_PROLOG_BYTES)
		vm_masm_fail(m, EINVAL);
#endif

	/* The fixed registers: run, registers, the constant table and the tag. */
	x86_rr(m, 1, 0x89U, x86_arguments[0], X86_RBX);
	x86_rr(m, 1, 0x89U, x86_arguments[1], X86_R12);
	x86_rr(m, 1, 0x89U, x86_arguments[2], X86_R13);
	x86_mov_imm(m, X86_R14, (int64_t)VM_MASM_TAG_VALUE);

	/*
	 * jmp target: to the instruction the entry was asked for.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (JMP, FF /4).
	 */
	x86_rr(m, 0, 0xffU, 4U, x86_arguments[3]);
}

/*
 * Binds exit and writes a unit's exit there: the status is in RET, and the
 * native frame the entry built is taken down.
 */
void
vm_masm_epilogue(
	struct vm_masm *m,
	vm_masm_label exit)
{
	unsigned frame;
	size_t i;

	/* The exit's label. */
	vm_masm_bind(m, exit);

	/*
	 * add rsp, frame: the scratch slots and what is below them.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (ADD, REX.W 83 /0 ib).
	 */
	frame = x86_frame_bytes(m->saved);
	x86_group1(m, 1, 0U, X86_RSP, (int32_t)frame);

	/* Pops the callee-saved registers in the reverse order of the pushes. */
	for (i = sizeof(x86_saved) / sizeof(x86_saved[0]); i > 0; i--) {
		if ((m->saved & (1U << x86_saved[i - 1U])) != 0U)
			x86_pop(m, x86_saved[i - 1U]);
	}

	/*
	 * pop rbp; ret.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (POP, 58+rd; RET, the near return C3).
	 */
	x86_pop(m, X86_RBP);
	vm_masm_put8(m, 0xc3U);
}

#ifdef VM_MASM_UNWIND

/*
 * Writes the unwind data of a unit after its code, aligned, and gives its
 * offset.
 */
uint32_t
vm_masm_unwind(
	struct vm_masm *m)
{
	uint32_t offset;
	unsigned frame;
	size_t i;

	/* The data says one frame: a unit whose entry took another would be unwound wrong. */
	frame = x86_frame_bytes(m->saved);
	if (frame != X86_WIN64_FRAME_BYTES)
		vm_masm_fail(m, EINVAL);

	/* The code, filled up to the data's alignment. */
	while (vm_masm_offset(m) % X86_UNWIND_ALIGN != 0U && m->error == 0)
		vm_masm_put8(m, X86_UNWIND_FILL);

	/* The data. */
	offset = (uint32_t)vm_masm_offset(m);
	for (i = 0; i < sizeof(x86_unwind); i++)
		vm_masm_put8(m, x86_unwind[i]);
	return offset;
}

#endif

/*
 * Copies a register's 64 bits to another (nothing when they are the same).
 */
void
vm_masm_mov(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, src);

	/* The same register needs no instruction. */
	if (d == s)
		return;

	/* mov dst, src. */
	x86_rr(m, 1, 0x89U, s, d);
}

/*
 * Sets a register to a constant of 64 bits.
 */
void
vm_masm_mov_imm(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	int64_t value)
{
	unsigned d;

	/* The physical register. */
	d = x86_reg(m, dst);

	/* The shortest instruction that gives the value. */
	x86_mov_imm(m, d, value);
}

/*
 * Sets a register to a constant of 32 bits, sign-extended to 64.
 */
void
vm_masm_mov_imm32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	int32_t value)
{
	unsigned d;

	/* The physical register. */
	d = x86_reg(m, dst);

	/* The sign-extended value. */
	x86_mov_imm(m, d, (int64_t)value);
}

/*
 * Loads 64 bits from base plus disp.
 */
void
vm_masm_load64(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = x86_reg(m, dst);
	b = x86_reg(m, base);

	/*
	 * mov dst, qword ptr [base + disp].
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, REX.W 8B /r).
	 */
	x86_mem(m, 1, 0, 0x8bU, d, b, X86_NO_INDEX, 0, disp);
}

/*
 * Loads 32 bits from base plus disp, zero-extended.
 */
void
vm_masm_load32u(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = x86_reg(m, dst);
	b = x86_reg(m, base);

	/*
	 * mov dst32, dword ptr [base + disp], which clears the high half.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, 8B /r).
	 */
	x86_mem(m, 0, 0, 0x8bU, d, b, X86_NO_INDEX, 0, disp);
}

/*
 * Loads 32 bits from base plus disp, sign-extended.
 */
void
vm_masm_load32s(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = x86_reg(m, dst);
	b = x86_reg(m, base);

	/*
	 * movsxd dst, dword ptr [base + disp].
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOVSXD, REX.W 63 /r).
	 */
	x86_mem(m, 1, 0, 0x63U, d, b, X86_NO_INDEX, 0, disp);
}

/*
 * Loads 8 bits from base plus disp, zero-extended.
 */
void
vm_masm_load8u(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = x86_reg(m, dst);
	b = x86_reg(m, base);

	/*
	 * movzx dst32, byte ptr [base + disp].
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOVZX, 0F B6 /r).
	 */
	x86_mem(m, 0, 0, 0x0fb6U, d, b, X86_NO_INDEX, 0, disp);
}

/*
 * Stores 64 bits at base plus disp.
 */
void
vm_masm_store64(
	struct vm_masm *m,
	enum vm_masm_reg src,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned s;
	unsigned b;

	/* The physical registers. */
	s = x86_reg(m, src);
	b = x86_reg(m, base);

	/*
	 * mov qword ptr [base + disp], src.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, REX.W 89 /r).
	 */
	x86_mem(m, 1, 0, 0x89U, s, b, X86_NO_INDEX, 0, disp);
}

/*
 * Stores the low 32 bits of src at base plus disp.
 */
void
vm_masm_store32(
	struct vm_masm *m,
	enum vm_masm_reg src,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned s;
	unsigned b;

	/* The physical registers. */
	s = x86_reg(m, src);
	b = x86_reg(m, base);

	/*
	 * mov dword ptr [base + disp], src32.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, 89 /r).
	 */
	x86_mem(m, 0, 0, 0x89U, s, b, X86_NO_INDEX, 0, disp);
}

/*
 * Stores the low 8 bits of src at base plus disp.
 */
void
vm_masm_store8(
	struct vm_masm *m,
	enum vm_masm_reg src,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned s;
	unsigned b;
	int force;

	/* The physical registers. */
	s = x86_reg(m, src);
	b = x86_reg(m, base);

	/*
	 * The low bytes of rsp, rbp, rsi and rdi are named only with a REX
	 * prefix; without one the same numbers name ah, ch, dh and bh.
	 */
	force = 0;
	if (s >= X86_RSP && s <= X86_RDI)
		force = 1;

	/*
	 * mov byte ptr [base + disp], src8.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, 88 /r; the byte registers SPL,
	 * BPL, SIL, DIL with any REX prefix).
	 */
	x86_mem(m, 0, force, 0x88U, s, b, X86_NO_INDEX, 0, disp);
}

/*
 * Stores a constant of 32 bits at base plus disp.
 */
void
vm_masm_store32_imm(
	struct vm_masm *m,
	enum vm_masm_reg base,
	int32_t disp,
	int32_t value)
{
	unsigned b;

	/* The physical register. */
	b = x86_reg(m, base);

	/*
	 * mov dword ptr [base + disp], value.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, C7 /0 id).
	 */
	x86_mem(m, 0, 0, 0xc7U, 0U, b, X86_NO_INDEX, 0, disp);
	vm_masm_put32(m, (uint32_t)value);
}

/*
 * Stores a constant of 8 bits at base plus disp.
 */
void
vm_masm_store8_imm(
	struct vm_masm *m,
	enum vm_masm_reg base,
	int32_t disp,
	uint8_t value)
{
	unsigned b;

	/* The physical register. */
	b = x86_reg(m, base);

	/*
	 * mov byte ptr [base + disp], value.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, C6 /0 ib).
	 */
	x86_mem(m, 0, 0, 0xc6U, 0U, b, X86_NO_INDEX, 0, disp);
	vm_masm_put8(m, value);
}

/*
 * Loads 64 bits from base plus index shifted left by shift (0 to 3) plus
 * disp.
 */
void
vm_masm_load64_index(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg base,
	enum vm_masm_reg index,
	unsigned shift,
	int32_t disp)
{
	unsigned d;
	unsigned b;
	unsigned i;

	/* The physical registers. */
	d = x86_reg(m, dst);
	b = x86_reg(m, base);
	i = x86_reg(m, index);

	/* A scale the SIB byte cannot give. */
	if (shift > 3U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* mov dst, qword ptr [base + index * scale + disp]. */
	x86_mem(m, 1, 0, 0x8bU, d, b, (int)i, shift, disp);
}

/*
 * Stores 64 bits at base plus index shifted left by shift (0 to 3) plus
 * disp.
 */
void
vm_masm_store64_index(
	struct vm_masm *m,
	enum vm_masm_reg src,
	enum vm_masm_reg base,
	enum vm_masm_reg index,
	unsigned shift,
	int32_t disp)
{
	unsigned s;
	unsigned b;
	unsigned i;

	/* The physical registers. */
	s = x86_reg(m, src);
	b = x86_reg(m, base);
	i = x86_reg(m, index);

	/* A scale the SIB byte cannot give. */
	if (shift > 3U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* mov qword ptr [base + index * scale + disp], src. */
	x86_mem(m, 1, 0, 0x89U, s, b, (int)i, shift, disp);
}

/*
 * Loads a scratch slot of the native frame.
 */
void
vm_masm_load_scratch(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	uint32_t slot)
{
	unsigned d;

	/* The physical register. */
	d = x86_reg(m, dst);

	/* A slot the frame does not have. */
	if (slot >= VM_MASM_SCRATCH_SLOTS) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* mov dst, qword ptr [rsp + scratch]. */
	x86_mem(m, 1, 0, 0x8bU, d, X86_RSP, X86_NO_INDEX, 0, (int32_t)VM_MASM_SCRATCH_AT(slot));
}

/*
 * Stores a register in a scratch slot of the native frame.
 */
void
vm_masm_store_scratch(
	struct vm_masm *m,
	enum vm_masm_reg src,
	uint32_t slot)
{
	unsigned s;

	/* The physical register. */
	s = x86_reg(m, src);

	/* A slot the frame does not have. */
	if (slot >= VM_MASM_SCRATCH_SLOTS) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* mov qword ptr [rsp + scratch], src. */
	x86_mem(m, 1, 0, 0x89U, s, X86_RSP, X86_NO_INDEX, 0, (int32_t)VM_MASM_SCRATCH_AT(slot));
}

/*
 * Takes the locals: moves rsp down by their bytes.
 */
void
vm_masm_frame_take(
	struct vm_masm *m,
	uint32_t slots)
{
	uint32_t bytes;

	/* The bytes, a multiple of 16; none for no slot or a take that may not be made. */
	bytes = vm_masm_locals_take(m, slots);
	if (bytes == 0U)
		return;

	/*
	 * sub rsp, bytes.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (SUB, REX.W 83 /5 ib and 81 /5 id).
	 */
	x86_group1(m, 1, 5U, X86_RSP, (int32_t)bytes);
}

/*
 * Gives the locals back: moves rsp up by their bytes.
 */
void
vm_masm_frame_drop(
	struct vm_masm *m,
	uint32_t slots)
{
	uint32_t bytes;

	/* The bytes the take moved rsp by. */
	bytes = vm_masm_locals_drop(m, slots);
	if (bytes == 0U)
		return;

	/*
	 * add rsp, bytes.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (ADD, REX.W 83 /0 ib and 81 /0 id).
	 */
	x86_group1(m, 1, 0U, X86_RSP, (int32_t)bytes);
}

/*
 * Loads a local's slot.
 */
void
vm_masm_load_local(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	uint32_t slot)
{
	unsigned d;
	int taken;

	/* The physical register. */
	d = x86_reg(m, dst);

	/* A slot the unit has not taken. */
	taken = vm_masm_local_taken(m, (int64_t)slot);
	if (!taken)
		return;

	/* mov dst, qword ptr [rsp + local]. */
	x86_mem(m, 1, 0, 0x8bU, d, X86_RSP, X86_NO_INDEX, 0, (int32_t)VM_MASM_LOCAL_AT(slot));
}

/*
 * Stores a register in a local's slot.
 */
void
vm_masm_store_local(
	struct vm_masm *m,
	enum vm_masm_reg src,
	uint32_t slot)
{
	unsigned s;
	int taken;

	/* The physical register. */
	s = x86_reg(m, src);

	/* A slot the unit has not taken. */
	taken = vm_masm_local_taken(m, (int64_t)slot);
	if (!taken)
		return;

	/* mov qword ptr [rsp + local], src. */
	x86_mem(m, 1, 0, 0x89U, s, X86_RSP, X86_NO_INDEX, 0, (int32_t)VM_MASM_LOCAL_AT(slot));
}

/*
 * Adds two registers' 64 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ADD, REX.W 01 /r).
 */
void
vm_masm_add(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 1, 0x01U, 1, dst, a, b);
}

/*
 * Subtracts b from a in 64 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SUB, REX.W 29 /r).
 */
void
vm_masm_sub(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 1, 0x29U, 0, dst, a, b);
}

/*
 * Ands two registers' 64 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (AND, REX.W 21 /r).
 */
void
vm_masm_and(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 1, 0x21U, 1, dst, a, b);
}

/*
 * Ors two registers' 64 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (OR, REX.W 09 /r).
 */
void
vm_masm_or(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 1, 0x09U, 1, dst, a, b);
}

/*
 * Exclusive-ors two registers' 64 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (XOR, REX.W 31 /r).
 */
void
vm_masm_xor(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 1, 0x31U, 1, dst, a, b);
}

/*
 * Adds a sign-extended constant to a register's 64 bits.
 */
void
vm_masm_addi(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);

	/*
	 * In place: add dst, value.  Into another register: lea dst, [a + value].
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (ADD, REX.W 83 /0 ib and 81 /0 id; LEA,
	 * REX.W 8D /r).
	 */
	if (d == s) {
		x86_group1(m, 1, 0U, d, value);
	} else {
		x86_mem(m, 1, 0, 0x8dU, d, s, X86_NO_INDEX, 0, value);
	}
}

/*
 * Ands a register's 64 bits with a sign-extended constant.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (AND, REX.W 83 /4 ib and 81 /4 id).
 */
void
vm_masm_andi(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	unsigned d;

	/* Copies a into dst, then ands in place. */
	vm_masm_mov(m, dst, a);
	d = x86_reg(m, dst);
	x86_group1(m, 1, 4U, d, value);
}

/*
 * Ors a register's 64 bits with a sign-extended constant.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (OR, REX.W 83 /1 ib and 81 /1 id).
 */
void
vm_masm_ori(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	unsigned d;

	/* Copies a into dst, then ors in place. */
	vm_masm_mov(m, dst, a);
	d = x86_reg(m, dst);
	x86_group1(m, 1, 1U, d, value);
}

/*
 * Exclusive-ors a register's 64 bits with a sign-extended constant.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (XOR, REX.W 83 /6 ib and 81 /6 id).
 */
void
vm_masm_xori(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value)
{
	unsigned d;

	/* Copies a into dst, then exclusive-ors in place. */
	vm_masm_mov(m, dst, a);
	d = x86_reg(m, dst);
	x86_group1(m, 1, 6U, d, value);
}

/*
 * Shifts a register's 64 bits left by a constant (0 to 63).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SHL, REX.W C1 /4 ib).
 */
void
vm_masm_shli(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	unsigned d;

	/* Copies a into dst, then shifts in place. */
	vm_masm_mov(m, dst, a);
	d = x86_reg(m, dst);
	x86_shift(m, 4U, d, count);
}

/*
 * Shifts a register's 64 bits right by a constant (0 to 63), with zeros.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SHR, REX.W C1 /5 ib).
 */
void
vm_masm_shri(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	unsigned d;

	/* Copies a into dst, then shifts in place. */
	vm_masm_mov(m, dst, a);
	d = x86_reg(m, dst);
	x86_shift(m, 5U, d, count);
}

/*
 * Shifts a register's 64 bits right by a constant (0 to 63), with the sign.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SAR, REX.W C1 /7 ib).
 */
void
vm_masm_sari(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	unsigned count)
{
	unsigned d;

	/* Copies a into dst, then shifts in place. */
	vm_masm_mov(m, dst, a);
	d = x86_reg(m, dst);
	x86_shift(m, 7U, d, count);
}

/*
 * Multiplies a by b.
 */
void
vm_masm_mul(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_mul(m, 1U, dst, a, b);
}

/*
 * Shifts a left by count's low 6 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SAL/SHL, REX.W D3 /4).
 */
void
vm_masm_shl(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	x86_shift_by(m, 1U, 4U, dst, a, count);
}

/*
 * Shifts a right by count's low 6 bits, with zeros.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SHR, REX.W D3 /5).
 */
void
vm_masm_shr(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	x86_shift_by(m, 1U, 5U, dst, a, count);
}

/*
 * Shifts a right by count's low 6 bits, with the sign.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SAR, REX.W D3 /7).
 */
void
vm_masm_sar(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	x86_shift_by(m, 1U, 7U, dst, a, count);
}

/*
 * Rotates a right by count's low 6 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ROR, REX.W D3 /1).
 */
void
vm_masm_rotr(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	x86_shift_by(m, 1U, 1U, dst, a, count);
}

/*
 * Adds two registers' low 32 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ADD, 01 /r; a 32-bit result clears the
 * high half).
 */
void
vm_masm_add32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 0, 0x01U, 1, dst, a, b);
}

/*
 * Subtracts b's low 32 bits from a's.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SUB, 29 /r).
 */
void
vm_masm_sub32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 0, 0x29U, 0, dst, a, b);
}

/*
 * Ands two registers' low 32 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (AND, 21 /r).
 */
void
vm_masm_and32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 0, 0x21U, 1, dst, a, b);
}

/*
 * Ors two registers' low 32 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (OR, 09 /r).
 */
void
vm_masm_or32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 0, 0x09U, 1, dst, a, b);
}

/*
 * Exclusive-ors two registers' low 32 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (XOR, 31 /r).
 */
void
vm_masm_xor32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_alu(m, 0, 0x31U, 1, dst, a, b);
}

/*
 * Shifts a's low 32 bits left by count's low 5 bits.
 */
void
vm_masm_shl32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	x86_shift_by(m, 0U, 4U, dst, a, count);
}

/*
 * Shifts a's low 32 bits right by count's low 5 bits, with zeros.
 */
void
vm_masm_shr32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	x86_shift_by(m, 0U, 5U, dst, a, count);
}

/*
 * Shifts a's low 32 bits right by count's low 5 bits, with the sign.
 */
void
vm_masm_sar32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	x86_shift_by(m, 0U, 7U, dst, a, count);
}

/*
 * Multiplies a's low 32 bits by b's.
 */
void
vm_masm_mul32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	x86_mul(m, 0U, dst, a, b);
}

/*
 * Rotates a's low 32 bits right by count's low 5 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ROR, D3 /1).
 */
void
vm_masm_rotr32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	x86_shift_by(m, 0U, 1U, dst, a, count);
}

/*
 * Inverts a's low 32 bits.
 */
void
vm_masm_not32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);

	/* Copies a's low half into dst. */
	if (d != s)
		x86_rr(m, 0, 0x89U, s, d);

	/*
	 * not dst32, which clears the high half.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (NOT, F7 /2).
	 */
	x86_rr(m, 0, 0xf7U, 2U, d);
}

/*
 * Copies a's low 32 bits with the high half cleared.
 */
void
vm_masm_zext32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);

	/*
	 * mov dst32, a32, also when they are the same register.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOV, 89 /r).
	 */
	x86_rr(m, 0, 0x89U, s, d);
}

/*
 * Copies a's low 32 bits sign-extended to 64.
 */
void
vm_masm_sext32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);

	/*
	 * movsxd dst, a32.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (MOVSXD, REX.W 63 /r).
	 */
	x86_rr(m, 1, 0x63U, d, s);
}

/*
 * Adds two registers' low 32 bits and branches to label on a signed
 * overflow.
 */
void
vm_masm_add32_ovf(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	/* The sum, then jo label (the overflow does not depend on the order). */
	x86_alu(m, 0, 0x01U, 1, dst, a, b);
	x86_jump_to(m, 0x0f80U, label);
}

/*
 * Subtracts b's low 32 bits from a's and branches to label on a signed
 * overflow.
 */
void
vm_masm_sub32_ovf(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);
	t = x86_reg(m, b);

	/*
	 * dst is b but not a: negating b first would lose the overflow of
	 * INT32_MIN, so the difference is made in r11 and copied.
	 */
	if (d == t && d != s) {
		x86_rr(m, 0, 0x89U, s, X86_R11);
		x86_rr(m, 0, 0x29U, t, X86_R11);
		x86_rr(m, 0, 0x89U, X86_R11, d);
	} else {
		x86_alu(m, 0, 0x29U, 0, dst, a, b);
	}

	/*
	 * jo label (a mov leaves the flags).
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (JO, 0F 80 cd).
	 */
	x86_jump_to(m, 0x0f80U, label);
}

/*
 * Adds a constant to a register's low 32 bits and branches to label on a
 * signed overflow.
 */
void
vm_masm_add32i_ovf(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	int32_t value,
	vm_masm_label label)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);

	/* Copies a's low half into dst. */
	if (d != s)
		x86_rr(m, 0, 0x89U, s, d);

	/* add dst32, value; jo label. */
	x86_group1(m, 0, 0U, d, value);
	x86_jump_to(m, 0x0f80U, label);
}

/*
 * Gives the remainder of T0 by T1 in T0, losing T2.
 */
void
vm_masm_srem32(
	struct vm_masm *m)
{
	/*
	 * cdq; idiv ecx; mov eax, edx: T0 is eax, T1 ecx and T2 edx.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (CDQ, 99; IDIV, F7 /7, the remainder in
	 * EDX; MOV, 89 /r).
	 */
	vm_masm_put8(m, 0x99U);
	x86_rr(m, 0, 0xf7U, 7U, X86_RCX);
	x86_rr(m, 0, 0x89U, X86_RDX, X86_RAX);
}

/*
 * Divides T0 by T1 (T0 is rax, T1 rcx and T2 rdx) and gives the quotient or
 * the remainder in T0.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CDQ, 99, and CQO, REX.W 99, which extend
 * eax or rax into edx or rdx; IDIV, F7 /7; DIV, F7 /6; the quotient in the
 * accumulator, the remainder in rdx; XOR, 31 /r).
 */
void
vm_masm_divide(
	struct vm_masm *m,
	enum vm_masm_division kind,
	int wide)
{
	unsigned size;

	/* A kind that is not one. */
	if ((unsigned)kind >= (unsigned)VM_MASM_DIVISION_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The size of the operands, as x86_rr takes it. */
	size = 0U;
	if (wide != 0)
		size = 1U;

	/* The dividend's high half: its sign (cdq or cqo), or zeros (xor edx, edx). */
	if (kind == VM_MASM_DIVS || kind == VM_MASM_REMS) {
		if (size != 0U)
			vm_masm_put8(m, 0x48U);
		vm_masm_put8(m, 0x99U);
		x86_rr(m, size, 0xf7U, 7U, X86_RCX);
	} else {
		x86_rr(m, 0U, 0x31U, X86_RDX, X86_RDX);
		x86_rr(m, size, 0xf7U, 6U, X86_RCX);
	}

	/* The remainder is in rdx. */
	if (kind == VM_MASM_REMS || kind == VM_MASM_REMU)
		x86_rr(m, size, 0x89U, X86_RDX, X86_RAX);
}

/*
 * Compares a with b in 64 bits and branches to label when cond holds.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CMP, REX.W 39 /r, which sets the flags of
 * a minus b).
 */
void
vm_masm_branch(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	unsigned s;
	unsigned t;

	/* The physical registers. */
	s = x86_reg(m, a);
	t = x86_reg(m, b);

	/* cmp a, b; jcc label. */
	x86_rr(m, 1, 0x39U, t, s);
	x86_jcc(m, cond, label);
}

/*
 * Compares a's low 32 bits with b's and branches to label when cond holds.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CMP, 39 /r).
 */
void
vm_masm_branch32(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	enum vm_masm_reg a,
	enum vm_masm_reg b,
	vm_masm_label label)
{
	unsigned s;
	unsigned t;

	/* The physical registers. */
	s = x86_reg(m, a);
	t = x86_reg(m, b);

	/* cmp a32, b32; jcc label. */
	x86_rr(m, 0, 0x39U, t, s);
	x86_jcc(m, cond, label);
}

/*
 * Compares a with a sign-extended constant in 64 bits and branches to label
 * when cond holds.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CMP, REX.W 83 /7 ib and 81 /7 id).
 */
void
vm_masm_branch_imm(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	enum vm_masm_reg a,
	int32_t value,
	vm_masm_label label)
{
	unsigned s;

	/* The physical register. */
	s = x86_reg(m, a);

	/* cmp a, value; jcc label. */
	x86_group1(m, 1, 7U, s, value);
	x86_jcc(m, cond, label);
}

/*
 * Compares a's low 32 bits with a constant and branches to label when cond
 * holds.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CMP, 83 /7 ib and 81 /7 id).
 */
void
vm_masm_branch32_imm(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	enum vm_masm_reg a,
	int32_t value,
	vm_masm_label label)
{
	unsigned s;

	/* The physical register. */
	s = x86_reg(m, a);

	/* cmp a32, value; jcc label. */
	x86_group1(m, 0, 7U, s, value);
	x86_jcc(m, cond, label);
}

/*
 * Jumps to label.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (JMP, E9 cd).
 */
void
vm_masm_jump(
	struct vm_masm *m,
	vm_masm_label label)
{
	x86_jump_to(m, 0xe9U, label);
}

/*
 * Copies a register's 64 bits to a double register.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOVQ, 66 REX.W 0F 6E /r).
 */
void
vm_masm_fmov_from(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_freg(m, dst);
	s = x86_reg(m, src);

	/* movq dst, src. */
	x86_sse(m, X86_PREFIX_PACKED, 1, 0x0f6eU, d, s);
}

/*
 * Copies a double register's 64 bits to a register.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOVQ, 66 REX.W 0F 7E /r).
 */
void
vm_masm_fmov_to(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_freg(m, src);

	/* movq dst, src: the double register is the instruction's reg operand. */
	x86_sse(m, X86_PREFIX_PACKED, 1, 0x0f7eU, s, d);
}

/*
 * Adds two doubles.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ADDSD, F2 0F 58 /r).
 */
void
vm_masm_fadd(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	x86_farith(m, X86_PREFIX_SCALAR, 0x0f58U, 1, dst, a, b);
}

/*
 * Subtracts the double b from a.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SUBSD, F2 0F 5C /r).
 */
void
vm_masm_fsub(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	x86_farith(m, X86_PREFIX_SCALAR, 0x0f5cU, 0, dst, a, b);
}

/*
 * Multiplies two doubles.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MULSD, F2 0F 59 /r).
 */
void
vm_masm_fmul(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	x86_farith(m, X86_PREFIX_SCALAR, 0x0f59U, 1, dst, a, b);
}

/*
 * Divides the double a by b.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (DIVSD, F2 0F 5E /r).
 */
void
vm_masm_fdiv(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	x86_farith(m, X86_PREFIX_SCALAR, 0x0f5eU, 0, dst, a, b);
}

/*
 * Turns a double's sign bit over.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (PCMPEQD, 66 0F 76 /r; PSLLQ, 66 0F 73 /6
 * ib; XORPD, 66 0F 57 /r).
 */
void
vm_masm_fneg(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_freg(m, dst);
	s = x86_freg(m, a);

	/* The sign bit alone: every bit (a register equals itself), shifted up by 63. */
	x86_sse(m, X86_PREFIX_PACKED, 0, 0x0f76U, X86_XMM_SPARE, X86_XMM_SPARE);
	x86_sse(m, X86_PREFIX_PACKED, 0, 0x0f73U, 6U, X86_XMM_SPARE);
	vm_masm_put8(m, 63U);

	/* The value with that bit turned over. */
	x86_fmov(m, d, s);
	x86_sse(m, X86_PREFIX_PACKED, 0, 0x0f57U, d, X86_XMM_SPARE);
}

/*
 * Makes the double of the int32 in a register's low 32 bits.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (XORPS, 0F 57 /r; CVTSI2SD, F2 0F 2A /r,
 * which keeps the high half of its destination).
 */
void
vm_masm_fcvt_from_i32(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_freg(m, dst);
	s = x86_reg(m, src);

	/* The destination cleared, so that the conversion does not wait for what was in it. */
	x86_sse(m, X86_PREFIX_NONE, 0, 0x0f57U, d, d);

	/* cvtsi2sd dst, src32. */
	x86_sse(m, X86_PREFIX_SCALAR, 0, 0x0f2aU, d, s);
}

/*
 * Makes the int32 of a double's whole part in a register's low 32 bits; a
 * NaN, and one out of range, give the least int32 (the exception is masked).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CVTTSD2SI, F2 0F 2C /r).
 */
void
vm_masm_fcvt_to_i32(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_freg(m, src);

	/* cvttsd2si dst32, src. */
	x86_sse(m, X86_PREFIX_SCALAR, 0, 0x0f2cU, d, s);
}

/*
 * Makes the double of a single.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CVTSS2SD, F3 0F 5A /r).
 */
void
vm_masm_fpromote(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	/* cvtss2sd dst, a. */
	x86_funary(m, X86_PREFIX_SINGLE, 0x0f5aU, dst, a);
}

/*
 * Makes the single of a double.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CVTSD2SS, F2 0F 5A /r).
 */
void
vm_masm_fdemote(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	/* cvtsd2ss dst, a. */
	x86_funary(m, X86_PREFIX_SCALAR, 0x0f5aU, dst, a);
}

/*
 * Makes the double of a register's int64.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CVTSI2SD r64, F2 REX.W 0F 2A /r).
 */
void
vm_masm_fcvt_from_i64(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	/* cvtsi2sd dst, src64. */
	x86_fcvt_from_i64(m, X86_PREFIX_SCALAR, dst, src);
}

/*
 * Makes the single of a register's int64.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CVTSI2SS r64, F3 REX.W 0F 2A /r).
 */
void
vm_masm_fcvt32_from_i64(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	/* cvtsi2ss dst, src64. */
	x86_fcvt_from_i64(m, X86_PREFIX_SINGLE, dst, src);
}

/*
 * Makes the int64 of a double's whole part; a NaN, and one out of range, give
 * the least int64 (the exception is masked).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (CVTTSD2SI r64, F2 REX.W 0F 2C /r).
 */
void
vm_masm_fcvt_to_i64(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_freg(m, src);

	/* cvttsd2si dst64, src. */
	x86_sse(m, X86_PREFIX_SCALAR, 1, 0x0f2cU, d, s);
}

/*
 * Loads a double from the constant table.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOVSD, F2 0F 10 /r).
 */
void
vm_masm_fload_const(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	uint32_t index)
{
	unsigned d;

	/* An entry past what a displacement reaches. */
	if (index > (uint32_t)(INT32_MAX / 8)) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* movsd dst, qword ptr [CONSTS + 8 * index]. */
	d = x86_freg(m, dst);
	vm_masm_put8(m, X86_PREFIX_SCALAR);
	x86_mem(m, 0, 0, 0x0f10U, d, X86_R13, X86_NO_INDEX, 0, (int32_t)(index * 8U));
}

/*
 * Compares two doubles and branches to label when cond holds.
 *
 * The comparison sets the flags as one of numbers without a sign does, and
 * ZF, PF and CF together when either is a NaN.  So "above" and "above or
 * equal" are false with a NaN, and "below" is asked as "above" of the
 * operands the other way round; an equality looks at PF too.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (UCOMISD, 66 0F 2E /r; Jcc: JP rel8 7A cb,
 * JP rel32 0F 8A cd, JE 84, JNE 85, JA 87, JAE 83).
 */
void
vm_masm_fbranch(
	struct vm_masm *m,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	x86_fbranch(m, X86_PREFIX_PACKED, cond, a, b, label);
}

/*
 * Loads a double from memory.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOVSD, F2 0F 10 /r).
 */
void
vm_masm_fload64(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = x86_freg(m, dst);
	b = x86_reg(m, base);

	/* movsd dst, qword ptr [base + disp]: the prefix comes before the REX prefix x86_mem writes. */
	vm_masm_put8(m, X86_PREFIX_SCALAR);
	x86_mem(m, 0, 0, 0x0f10U, d, b, X86_NO_INDEX, 0, disp);
}

/*
 * Stores a double to memory.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOVSD, F2 0F 11 /r).
 */
void
vm_masm_fstore64(
	struct vm_masm *m,
	enum vm_masm_freg src,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned s;
	unsigned b;

	/* The physical registers. */
	s = x86_freg(m, src);
	b = x86_reg(m, base);

	/* movsd qword ptr [base + disp], src. */
	vm_masm_put8(m, X86_PREFIX_SCALAR);
	x86_mem(m, 0, 0, 0x0f11U, s, b, X86_NO_INDEX, 0, disp);
}

/*
 * Takes the square root of a double.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SQRTSD, F2 0F 51 /r).
 */
void
vm_masm_fsqrt(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	x86_funary(m, X86_PREFIX_SCALAR, 0x0f51U, dst, a);
}

/*
 * Loads a single from memory.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOVSS, F3 0F 10 /r).
 */
void
vm_masm_fload32(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_reg base,
	int32_t disp)
{
	unsigned d;
	unsigned b;

	/* The physical registers. */
	d = x86_freg(m, dst);
	b = x86_reg(m, base);

	/* movss dst, dword ptr [base + disp]. */
	vm_masm_put8(m, X86_PREFIX_SINGLE);
	x86_mem(m, 0, 0, 0x0f10U, d, b, X86_NO_INDEX, 0, disp);
}

/*
 * Copies a single's 32 bits to a register, whose high half becomes 0.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOVD, 66 0F 7E /r; a 32-bit destination
 * clears the high half of the 64-bit register).
 */
void
vm_masm_fmov32_to(
	struct vm_masm *m,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_freg(m, src);

	/* movd dst32, src: the double register is the instruction's reg operand. */
	x86_sse(m, X86_PREFIX_PACKED, 0, 0x0f7eU, s, d);
}

/*
 * Does the arithmetic of op on two singles.
 */
void
vm_masm_farith32(
	struct vm_masm *m,
	enum vm_masm_arithmetic op,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	int commutative;

	/* Not an operation. */
	if ((unsigned)op >= (unsigned)VM_MASM_ARITHMETIC_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The sum and the product do not depend on the order of their operands. */
	commutative = 0;
	if (op == VM_MASM_FADD || op == VM_MASM_FMUL)
		commutative = 1;

	/* The operation of the F3 prefix. */
	x86_farith(m, X86_PREFIX_SINGLE, x86_single_opcodes[op], commutative, dst, a, b);
}

/*
 * Takes the square root of a single.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SQRTSS, F3 0F 51 /r).
 */
void
vm_masm_fsqrt32(
	struct vm_masm *m,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	x86_funary(m, X86_PREFIX_SINGLE, 0x0f51U, dst, a);
}

/*
 * Compares two singles and branches to label when cond holds.  The flags are
 * set as fbranch's comparison of doubles sets them.
 */
void
vm_masm_fbranch32(
	struct vm_masm *m,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	x86_fbranch(m, X86_PREFIX_NONE, cond, a, b, label);
}

/*
 * Calls the C function at address, number callee, with the arguments in the
 * ABI's argument registers: straight with a relative call where that reaches,
 * else through rax.
 */
void
vm_masm_call(
	struct vm_masm *m,
	uint32_t callee,
	uint64_t address,
	uint32_t count,
	const struct vm_masm_arg *args)
{
	uint32_t i;
	uint32_t at;
	unsigned d;
	int reaches;
	int taken;

	/* More arguments than the call takes, or no function. */
	if (count > VM_MASM_ARGS_MAX || address == 0U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* Arguments that are not there. */
	if (count > 0U && args == NULL) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* Moves the registers' values first, as one parallel move. */
	x86_arguments_move(m, count, args);

	/* Then the constants and the slots' addresses, which read no register. */
	for (i = 0; i < count; i++) {
		d = x86_arguments[i];
		if (args[i].kind == VM_MASM_ARG_IMM) {
			/* The constant, sign-extended to 64 bits by its caller. */
			x86_mov_imm(m, d, args[i].value);
		} else if (args[i].kind == VM_MASM_ARG_SCRATCH) {
			/* A slot the frame does not have. */
			if (args[i].value < 0 || args[i].value >= (int64_t)VM_MASM_SCRATCH_SLOTS) {
				vm_masm_fail(m, EINVAL);
				return;
			}

			/* lea d, [rsp + scratch]. */
			x86_mem(m, 1, 0, 0x8dU, d, X86_RSP, X86_NO_INDEX, 0, (int32_t)VM_MASM_SCRATCH_AT((uint32_t)args[i].value));
		} else if (args[i].kind == VM_MASM_ARG_LOCAL) {
			/* A slot the unit has not taken. */
			taken = vm_masm_local_taken(m, args[i].value);
			if (!taken)
				return;

			/* lea d, [rsp + local]. */
			x86_mem(m, 1, 0, 0x8dU, d, X86_RSP, X86_NO_INDEX, 0, (int32_t)VM_MASM_LOCAL_AT((uint32_t)args[i].value));
		}
	}

	/*
	 * call rel32 where the function is near enough, the displacement left
	 * for the linking; else mov rax, address and call rax.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (CALL, E8 cd; CALL, FF /2).
	 */
	reaches = x86_call_reaches(m, address);
	if (reaches) {
		at = (uint32_t)vm_masm_offset(m);
		vm_masm_put8(m, 0xe8U);
		vm_masm_put32(m, 0U);
		vm_masm_put_site(m, at, callee, address);
		return;
	}
	x86_mov_imm(m, X86_RAX, (int64_t)address);
	x86_rr(m, 0, 0xffU, 2U, X86_RAX);
	m->far_calls++;
}

/*
 * Goes on in another unit's code: REGS from scratch slot 0, CONSTS from slot
 * 1, then a jump to the address in RET.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOV, 8B /r; JMP, FF /4).
 */
void
vm_masm_enter_unit(
	struct vm_masm *m)
{
	unsigned registers;
	unsigned consts;
	unsigned target;

	/* The other unit's frame and table, then its code. */
	registers = x86_reg(m, VM_MASM_REGS);
	consts = x86_reg(m, VM_MASM_CONSTS);
	target = x86_reg(m, VM_MASM_RET);
	x86_mem(m, 1, 0, 0x8bU, registers, X86_RSP, X86_NO_INDEX, 0, (int32_t)VM_MASM_SCRATCH_AT(0U));
	x86_mem(m, 1, 0, 0x8bU, consts, X86_RSP, X86_NO_INDEX, 0, (int32_t)VM_MASM_SCRATCH_AT(1U));
	x86_rr(m, 0, 0xffU, 4U, target);
}

/* Gives how far a relative call reaches. */
uint64_t
vm_masm_call_reach(void)
{
	return UINT64_C(0x80000000);
}

/* A call reaches the whole of the region: no relay. */
size_t
vm_masm_relay_size(
	uint32_t count,
	int use_far)
{
	(void)count;
	(void)use_far;
	return 0;
}

/* No relay to be near. */
uint32_t
vm_masm_relay_reach(void)
{
	return 0;
}

/* No relay has a far form. */
int
vm_masm_relay_far(
	const uint64_t *addresses,
	uint32_t count,
	uint64_t low,
	uint64_t high)
{
	(void)addresses;
	(void)count;
	(void)low;
	(void)high;
	return 0;
}

/* No relay: nothing is written. */
int
vm_masm_relay(
	unsigned char *bytes,
	uint64_t place,
	const uint64_t *addresses,
	uint32_t count,
	int use_far)
{
	(void)bytes;
	(void)place;
	(void)addresses;
	(void)count;
	(void)use_far;
	return 0;
}

/*
 * Writes the displacement of every call into the code's copy at bytes, which
 * runs at place: EINVAL for a site that is no call or one that does not
 * reach.
 */
int
vm_masm_link(
	const struct vm_masm_site *sites,
	uint32_t count,
	unsigned char *bytes,
	uint64_t place,
	uint64_t relay,
	int use_far)
{
	uint64_t next;
	uint32_t displacement;
	uint32_t at;
	uint32_t i;
	int reaches;

	/* No relay is used. */
	(void)relay;
	(void)use_far;

	/* Each call: the displacement counts from the instruction after it. */
	for (i = 0; i < count; i++) {
		at = sites[i].at;
		if (bytes[at] != 0xe8U)
			return EINVAL;
		next = place + at + 5U;
		reaches = x86_reaches(next, sites[i].address);
		if (!reaches)
			return EINVAL;
		displacement = (uint32_t)(sites[i].address - next);
		bytes[at + 1U] = (unsigned char)(displacement & 0xffU);
		bytes[at + 2U] = (unsigned char)((displacement >> 8) & 0xffU);
		bytes[at + 3U] = (unsigned char)((displacement >> 16) & 0xffU);
		bytes[at + 4U] = (unsigned char)((displacement >> 24) & 0xffU);
	}

	/* Succeeded. */
	return 0;
}

/* Tells whether a 32-bit displacement from from reaches to. */
static int
x86_reaches(
	uint64_t from,
	uint64_t to)
{
	/* Forward, at most the largest positive displacement; backward, the largest negative one. */
	if (to >= from)
		return to - from <= (uint64_t)INT32_MAX;
	return from - to <= (uint64_t)INT32_MAX + 1U;
}

/* Tells whether a relative call at any place of the range reaches address. */
static int
x86_call_reaches(
	const struct vm_masm *m,
	uint64_t address)
{
	int low;
	int high;

	/* A range with room for no call reaches nothing. */
	if (m->place_high < m->place_low || m->place_high - m->place_low < 5U)
		return 0;

	/* The farthest places: the call that ends first and the one that ends last. */
	low = x86_reaches(m->place_low + 5U, address);
	high = x86_reaches(m->place_high, address);
	return low && high;
}

/*
 * Gives a virtual register's physical one, failing the assembler (and
 * giving rax) for a register that is not one.
 */
static unsigned
x86_reg(
	struct vm_masm *m,
	enum vm_masm_reg reg)
{
	/* Not a virtual register. */
	if ((unsigned)reg >= (unsigned)VM_MASM_REG_COUNT) {
		vm_masm_fail(m, EINVAL);
		return X86_RAX;
	}

	/* The table's register. */
	return x86_registers[reg];
}

/* Gives the physical double register of a virtual one (F0 to F3 are xmm0 to xmm3). */
static unsigned
x86_freg(
	struct vm_masm *m,
	enum vm_masm_freg reg)
{
	/* Not a virtual register. */
	if ((unsigned)reg >= (unsigned)VM_MASM_FREG_COUNT) {
		vm_masm_fail(m, EINVAL);
		return 0;
	}

	/* The same number. */
	return (unsigned)reg;
}

/*
 * Gives the bytes the entry takes from rsp after its pushes: the scratch
 * slots, what is below them and the padding that makes rsp a multiple of 16
 * at a call.
 */
static unsigned
x86_frame_bytes(
	uint32_t saved)
{
	unsigned pushes;
	unsigned frame;
	unsigned reg;

	/* rbp and each saved register. */
	pushes = 1U;
	for (reg = 0; reg < 16U; reg++) {
		if ((saved & (1U << reg)) != 0U)
			pushes++;
	}

	/*
	 * At the entry rsp is 8 past a multiple of 16 (the call pushed the
	 * return address); each push takes 8 more.
	 */
	frame = X86_SCRATCH_BYTES;
	while ((8U + 8U * pushes + frame) % 16U != 0U)
		frame += 8U;
	return frame;
}

/*
 * Writes a REX prefix when one is needed (a 64-bit operand, an extended
 * register) or forced (a byte register named only with one).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (REX prefix, 0100WRXB).
 */
static void
x86_rex(
	struct vm_masm *m,
	unsigned wide,
	unsigned reg,
	unsigned index,
	unsigned base,
	int force)
{
	unsigned rex;

	/* The prefix's bits. */
	rex = 0U;
	if (wide != 0U)
		rex |= 0x8U;
	if ((reg & 8U) != 0U)
		rex |= 0x4U;
	if ((index & 8U) != 0U)
		rex |= 0x2U;
	if ((base & 8U) != 0U)
		rex |= 0x1U;

	/* No prefix when no bit is set and none is forced. */
	if (rex == 0U && force == 0)
		return;
	vm_masm_put8(m, 0x40U | rex);
}

/*
 * Writes an opcode of one byte, or of two (0F and another) when it is above
 * 0xff.
 */
static void
x86_opcode(
	struct vm_masm *m,
	unsigned opcode)
{
	/* The escape byte of a two-byte opcode. */
	if (opcode > 0xffU)
		vm_masm_put8(m, opcode >> 8);

	/* The opcode's last byte. */
	vm_masm_put8(m, opcode & 0xffU);
}

/*
 * Writes an instruction whose operands are two registers (or a register
 * and an opcode extension in reg).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ModR/M, mod 11 for a register operand).
 */
static void
x86_rr(
	struct vm_masm *m,
	unsigned wide,
	unsigned opcode,
	unsigned reg,
	unsigned rm)
{
	/* The prefix, the opcode, and the ModR/M byte of two registers. */
	x86_rex(m, wide, reg, 0U, rm, 0);
	x86_opcode(m, opcode);
	vm_masm_put8(m, 0xc0U | ((reg & 7U) << 3) | (rm & 7U));
}

/*
 * Writes an instruction with a memory operand at base (plus index times
 * 1 << scale when index is not X86_NO_INDEX) plus disp.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ModR/M and SIB: mod 00, 01 with disp8, 10
 * with disp32; rm 100 for a SIB byte, which rsp and r12 as a base need; mod
 * 00 with base 101, rbp and r13, means no base, so they take a disp8 of 0;
 * index 100 means no index).
 */
static void
x86_mem(
	struct vm_masm *m,
	unsigned wide,
	int force,
	unsigned opcode,
	unsigned reg,
	unsigned base,
	int index,
	unsigned scale,
	int32_t disp)
{
	unsigned mod;
	unsigned index_bits;

	/* rsp cannot be an index: its number means no index. */
	if (index == (int)X86_RSP) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The size of the displacement: none, a byte, or 4 bytes. */
	if (disp == 0 && (base & 7U) != X86_RBP) {
		mod = 0U;
	} else if (disp >= -128 && disp <= 127) {
		mod = 1U;
	} else {
		mod = 2U;
	}

	/* The index's bits for the prefix and the SIB byte. */
	index_bits = 4U;
	if (index != X86_NO_INDEX)
		index_bits = (unsigned)index;

	/* The prefix and the opcode. */
	x86_rex(m, wide, reg, index_bits & 8U, base, force);
	x86_opcode(m, opcode);

	/* The ModR/M byte, and a SIB byte for an index or a base of rsp or r12. */
	if (index == X86_NO_INDEX && (base & 7U) != X86_RSP) {
		vm_masm_put8(m, (mod << 6) | ((reg & 7U) << 3) | (base & 7U));
	} else {
		vm_masm_put8(m, (mod << 6) | ((reg & 7U) << 3) | 4U);
		vm_masm_put8(m, (scale << 6) | ((index_bits & 7U) << 3) | (base & 7U));
	}

	/* The displacement. */
	if (mod == 1U) {
		vm_masm_put8(m, (uint32_t)(disp & 0xff));
	} else if (mod == 2U) {
		vm_masm_put32(m, (uint32_t)disp);
	}
}

/*
 * Writes an instruction of the first group (add, or, and, sub, xor, cmp by
 * the opcode extension digit) on a register and a sign-extended constant.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (83 /digit ib with a sign-extended imm8, 81
 * /digit id).
 */
static void
x86_group1(
	struct vm_masm *m,
	unsigned wide,
	unsigned digit,
	unsigned rm,
	int32_t value)
{
	/* A constant that fits a byte takes the short form. */
	if (value >= -128 && value <= 127) {
		x86_rr(m, wide, 0x83U, digit, rm);
		vm_masm_put8(m, (uint32_t)(value & 0xff));
		return;
	}

	/* Any other takes 4 bytes. */
	x86_rr(m, wide, 0x81U, digit, rm);
	vm_masm_put32(m, (uint32_t)value);
}

/*
 * Writes a shift of a register's 64 bits by a constant (shl 4, shr 5, sar 7
 * by the opcode extension digit).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (SAL/SAR/SHL/SHR, REX.W C1 /digit ib).
 */
static void
x86_shift(
	struct vm_masm *m,
	unsigned digit,
	unsigned rm,
	unsigned count)
{
	/* A count past the register's bits. */
	if (count > 63U) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The shift and its count. */
	x86_rr(m, 1, 0xc1U, digit, rm);
	vm_masm_put8(m, count);
}

/*
 * Pushes a register.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (PUSH, 50+rd with REX.B for r8 to r15).
 */
static void
x86_push(
	struct vm_masm *m,
	unsigned reg)
{
	x86_rex(m, 0, 0U, 0U, reg, 0);
	vm_masm_put8(m, 0x50U + (reg & 7U));
}

/*
 * Pops a register.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (POP, 58+rd with REX.B for r8 to r15).
 */
static void
x86_pop(
	struct vm_masm *m,
	unsigned reg)
{
	x86_rex(m, 0, 0U, 0U, reg, 0);
	vm_masm_put8(m, 0x58U + (reg & 7U));
}

/*
 * Sets a physical register to a constant with the shortest of three forms.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOV, B8+rd id, which clears the high half;
 * REX.W C7 /0 id, sign-extended; REX.W B8+rd io).
 */
static void
x86_mov_imm(
	struct vm_masm *m,
	unsigned reg,
	int64_t value)
{
	/* A value of 32 bits without a sign: mov reg32, value. */
	if (value >= 0 && value <= (int64_t)UINT32_MAX) {
		x86_rex(m, 0, 0U, 0U, reg, 0);
		vm_masm_put8(m, 0xb8U + (reg & 7U));
		vm_masm_put32(m, (uint32_t)value);
		return;
	}

	/* A negative value of 32 bits: mov reg, value sign-extended. */
	if (value >= INT32_MIN && value < 0) {
		x86_rr(m, 1, 0xc7U, 0U, reg);
		vm_masm_put32(m, (uint32_t)(int32_t)value);
		return;
	}

	/* Any other: movabs reg, value. */
	x86_rex(m, 1, 0U, 0U, reg, 0);
	vm_masm_put8(m, 0xb8U + (reg & 7U));
	vm_masm_put64(m, (uint64_t)value);
}

/*
 * Writes a three-operand operation (opcode op r/m, reg) as x86's two-operand
 * form, wide for 64 bits or not for 32.
 */
static void
x86_alu(
	struct vm_masm *m,
	unsigned wide,
	unsigned opcode,
	int commutative,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);
	t = x86_reg(m, b);

	/* dst is a: op dst, b. */
	if (d == s) {
		x86_rr(m, wide, opcode, t, d);
		return;
	}

	/* dst is b of a commutative operation: op dst, a. */
	if (d == t && commutative != 0) {
		x86_rr(m, wide, opcode, s, d);
		return;
	}

	/*
	 * dst is b of a subtraction: neg dst; add dst, a.
	 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
	 * Manual (325462-093US), Volume 2 (NEG, F7 /3; ADD, 01 /r).
	 */
	if (d == t) {
		x86_rr(m, wide, 0xf7U, 3U, d);
		x86_rr(m, wide, 0x01U, s, d);
		return;
	}

	/* dst is neither: mov dst, a; op dst, b. */
	x86_rr(m, wide, 0x89U, s, d);
	x86_rr(m, wide, opcode, t, d);
}

/*
 * Writes a three-operand multiplication, wide for 64 bits or not for 32.
 * imul's destination is the ModR/M reg field, so it is not written by
 * x86_alu, whose destination is rm.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (IMUL r, r/m, 0F AF /r).
 */
static void
x86_mul(
	struct vm_masm *m,
	unsigned wide,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg b)
{
	unsigned d;
	unsigned s;
	unsigned t;
	unsigned first;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);
	t = x86_reg(m, b);

	/* dst is b: the product does not depend on the order, so b comes first. */
	if (d == t) {
		first = s;
		s = t;
		t = first;
	}

	/* mov dst, a; imul dst, b. */
	if (d != s)
		x86_rr(m, wide, 0x89U, s, d);
	x86_rr(m, wide, 0x0fafU, d, t);
}

/*
 * Writes a shift or a rotation by a register's count, wide for 64 bits or not
 * for 32 (ror 1, shl 4, shr 5, sar 7 by the opcode extension digit): the value
 * is shifted in r11, since the count must be in cl.  While rcx holds the
 * count, its own value is kept in r10, or, in the Microsoft convention, where
 * r10 is a temporary, in the count's register.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (ROR/SAL/SAR/SHL/SHR, D3 /digit, the count
 * in CL masked to 5 bits for a 32-bit operand and to 6 for a 64-bit one; XCHG,
 * REX.W 87 /r).
 */
static void
x86_shift_by(
	struct vm_masm *m,
	unsigned wide,
	unsigned digit,
	enum vm_masm_reg dst,
	enum vm_masm_reg a,
	enum vm_masm_reg count)
{
	unsigned d;
	unsigned s;
	unsigned c;

	/* The physical registers. */
	d = x86_reg(m, dst);
	s = x86_reg(m, a);
	c = x86_reg(m, count);

	/* The value into r11 before rcx may change. */
	x86_rr(m, wide, 0x89U, s, X86_R11);

	/* The shift, with the count in ecx and rcx kept when it held another value. */
	if (c == X86_RCX) {
		x86_rr(m, wide, 0xd3U, digit, X86_R11);
	} else {
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
		x86_rr(m, 1, 0x87U, X86_RCX, c);
		x86_rr(m, wide, 0xd3U, digit, X86_R11);
		x86_rr(m, 1, 0x87U, X86_RCX, c);
#else
		x86_rr(m, 1, 0x89U, X86_RCX, X86_R10);
		x86_rr(m, 0, 0x89U, c, X86_RCX);
		x86_rr(m, wide, 0xd3U, digit, X86_R11);
		x86_rr(m, 1, 0x89U, X86_R10, X86_RCX);
#endif
	}

	/* The result into dst, after rcx is back (dst may be rcx or the count's register). */
	x86_rr(m, wide, 0x89U, X86_R11, d);
}

/*
 * Writes a jump or a branch (opcode, then a rel32) that waits for label.
 */
static void
x86_jump_to(
	struct vm_masm *m,
	unsigned opcode,
	vm_masm_label label)
{
	uint32_t at;

	/* The opcode, then a field the finish fills. */
	x86_opcode(m, opcode);
	at = (uint32_t)vm_masm_offset(m);
	vm_masm_put32(m, 0U);
	vm_masm_wait(m, label, at, X86_FIXUP_REL32);
}

/*
 * Writes a conditional branch to label.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (Jcc, 0F 80+cc cd).
 */
static void
x86_jcc(
	struct vm_masm *m,
	enum vm_masm_cond cond,
	vm_masm_label label)
{
	/* Not a condition. */
	if ((unsigned)cond >= (unsigned)VM_MASM_COND_COUNT) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* jcc label. */
	x86_jump_to(m, 0x0f80U | x86_conditions[cond], label);
}

/*
 * Writes an SSE instruction whose operands are two registers: its prefix
 * comes before the REX prefix.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (Instruction Format: a mandatory prefix,
 * then REX, then the opcode).
 */
static void
x86_sse(
	struct vm_masm *m,
	unsigned prefix,
	unsigned wide,
	unsigned opcode,
	unsigned reg,
	unsigned rm)
{
	/* The prefix, if the instruction has one. */
	if (prefix != X86_PREFIX_NONE)
		vm_masm_put8(m, prefix);

	/* The rest as any instruction of two registers. */
	x86_rr(m, wide, opcode, reg, rm);
}

/*
 * Copies a physical double register to another (nothing when they are the
 * same).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (MOVAPS, 0F 28 /r).
 */
static void
x86_fmov(
	struct vm_masm *m,
	unsigned dst,
	unsigned src)
{
	/* The same register needs no instruction. */
	if (dst == src)
		return;

	/* movaps dst, src: the whole register, so nothing of the old one is waited for. */
	x86_sse(m, X86_PREFIX_NONE, 0, 0x0f28U, dst, src);
}

/*
 * Writes a three-operand operation on doubles or singles (by the prefix) as
 * x86's two-operand form.
 */
static void
x86_farith(
	struct vm_masm *m,
	unsigned prefix,
	unsigned opcode,
	int commutative,
	enum vm_masm_freg dst,
	enum vm_masm_freg a,
	enum vm_masm_freg b)
{
	unsigned d;
	unsigned s;
	unsigned t;

	/* The physical registers. */
	d = x86_freg(m, dst);
	s = x86_freg(m, a);
	t = x86_freg(m, b);

	/* dst is b and not a: op dst, a when the order does not matter, else b is kept aside. */
	if (d == t && d != s) {
		if (commutative != 0) {
			x86_sse(m, prefix, 0, opcode, d, s);
			return;
		}
		x86_fmov(m, X86_XMM_SPARE, t);
		t = X86_XMM_SPARE;
	}

	/* a in dst: op dst, b. */
	x86_fmov(m, d, s);
	x86_sse(m, prefix, 0, opcode, d, t);
}

/*
 * Writes a comparison of two double registers, of doubles (the packed prefix)
 * or of singles (no prefix), and the branch or branches of cond.
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (UCOMISD, 66 0F 2E /r; UCOMISS, 0F 2E /r;
 * Jcc: JP rel8 7A cb, JP rel32 0F 8A cd, JE 84, JNE 85, JA 87, JAE 83).
 */
static void
x86_fbranch(
	struct vm_masm *m,
	unsigned prefix,
	enum vm_masm_fcond cond,
	enum vm_masm_freg a,
	enum vm_masm_freg b,
	vm_masm_label label)
{
	unsigned s;
	unsigned t;

	/* The physical registers, the other way round for "less". */
	s = x86_freg(m, a);
	t = x86_freg(m, b);
	if (cond == VM_MASM_FLT || cond == VM_MASM_FLE) {
		s = x86_freg(m, b);
		t = x86_freg(m, a);
	}

	/* ucomisd or ucomiss s, t, as the prefix says. */
	x86_sse(m, prefix, 0, 0x0f2eU, s, t);

	/* The branch or the two of them. */
	switch (cond) {
	case VM_MASM_FEQ:
		/* jp over the 6 bytes of je label. */
		vm_masm_put8(m, 0x7aU);
		vm_masm_put8(m, 6U);
		x86_jump_to(m, 0x0f84U, label);
		break;
	case VM_MASM_FNE:
		x86_jump_to(m, 0x0f85U, label);
		x86_jump_to(m, 0x0f8aU, label);
		break;
	case VM_MASM_FLT:
	case VM_MASM_FGT:
		x86_jump_to(m, 0x0f87U, label);
		break;
	case VM_MASM_FLE:
	case VM_MASM_FGE:
		x86_jump_to(m, 0x0f83U, label);
		break;
	case VM_MASM_FUNORD:
		x86_jump_to(m, 0x0f8aU, label);
		break;
	default:
		/* Not a condition. */
		vm_masm_fail(m, EINVAL);
		break;
	}
}

/*
 * Writes the conversion of a register's int64 to a double or a single (by the
 * prefix).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (XORPS, 0F 57 /r; CVTSI2SD and CVTSI2SS
 * r64, REX.W 0F 2A /r, which keep the high part of their destination).
 */
static void
x86_fcvt_from_i64(
	struct vm_masm *m,
	unsigned prefix,
	enum vm_masm_freg dst,
	enum vm_masm_reg src)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_freg(m, dst);
	s = x86_reg(m, src);

	/* The destination cleared, so that the conversion does not wait for what was in it. */
	x86_sse(m, X86_PREFIX_NONE, 0, 0x0f57U, d, d);

	/* cvtsi2sd or cvtsi2ss dst, src64. */
	x86_sse(m, prefix, 1, 0x0f2aU, d, s);
}

/*
 * Writes an operation that makes a double or a single of one double register
 * (SQRTSD and SQRTSS, CVTSS2SD and CVTSD2SS, by the prefix and the opcode).
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual (325462-093US), Volume 2 (XORPS, 0F 57 /r; SQRTSD and SQRTSS, 0F 51
 * /r; CVTSS2SD, F3 0F 5A /r, and CVTSD2SS, F2 0F 5A /r; all of which keep the
 * high part of their destination).
 */
static void
x86_funary(
	struct vm_masm *m,
	unsigned prefix,
	unsigned opcode,
	enum vm_masm_freg dst,
	enum vm_masm_freg a)
{
	unsigned d;
	unsigned s;

	/* The physical registers. */
	d = x86_freg(m, dst);
	s = x86_freg(m, a);

	/* A destination that is not the input cleared, so that the operation does not wait for what was in it. */
	if (d != s)
		x86_sse(m, X86_PREFIX_NONE, 0, 0x0f57U, d, d);

	/* op dst, a. */
	x86_sse(m, prefix, 0, opcode, d, s);
}

/*
 * Moves the register arguments of a call into the argument registers as one
 * parallel move: a move is written once its destination is no other pending
 * move's source, and a cycle is broken by keeping one destination's value in
 * r11.
 */
static void
x86_arguments_move(
	struct vm_masm *m,
	uint32_t count,
	const struct vm_masm_arg *args)
{
	unsigned sources[VM_MASM_ARGS_MAX];
	unsigned targets[VM_MASM_ARGS_MAX];
	unsigned pending;
	unsigned i;
	unsigned j;
	unsigned k;
	int blocked;

	/* The moves that change a register, checking each argument's kind. */
	pending = 0;
	for (i = 0; i < count; i++) {
		if (args[i].kind == VM_MASM_ARG_REG) {
			sources[pending] = x86_reg(m, args[i].reg);
			targets[pending] = x86_arguments[i];
			if (sources[pending] != targets[pending])
				pending++;
		} else if (args[i].kind != VM_MASM_ARG_IMM && args[i].kind != VM_MASM_ARG_SCRATCH &&
		    args[i].kind != VM_MASM_ARG_LOCAL) {
			/* Not a kind of argument. */
			vm_masm_fail(m, EINVAL);
			return;
		}
	}

	/* Writes the moves until none is left. */
	while (pending > 0U) {
		/* Finds a move whose destination no other pending move reads. */
		for (i = 0; i < pending; i++) {
			blocked = 0;
			for (j = 0; j < pending; j++) {
				if (j != i && sources[j] == targets[i])
					blocked = 1;
			}
			if (blocked == 0)
				break;
		}

		/* Writes it and takes it out of the pending ones. */
		if (i < pending) {
			x86_rr(m, 1, 0x89U, sources[i], targets[i]);
			sources[i] = sources[pending - 1U];
			targets[i] = targets[pending - 1U];
			pending--;
			continue;
		}

		/*
		 * Every destination is another move's source: the destinations
		 * are distinct and as many as the sources, so the sources are
		 * the same registers, and none is r11 (what an earlier cycle
		 * left there was read before its last move).  Keeps the first
		 * move's destination in r11 for the moves that read it.
		 */
		x86_rr(m, 1, 0x89U, targets[0], X86_R11);
		for (k = 0; k < pending; k++) {
			if (sources[k] == targets[0])
				sources[k] = X86_R11;
		}
	}
}

#endif
