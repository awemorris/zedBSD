/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the frame and the spill code of the 64-bit PowerPC.
 *
 * Each text test builds an allocated machine function by hand, lays out its
 * frame with p64_finish_frame and prints every instruction as "block: OPCODE
 * operands" (destination first; "%name.N" a register accessed with N bytes,
 * "[%base+disp].N" memory, "$n" an immediate) for comparison with lines written
 * by hand.  The offsets are derived from the frame rules of the ELF V2 ABI: the
 * header of 32 bytes at the bottom of every frame, the largest parameter save area
 * of a call above it, then the callee-saved registers the function uses (general
 * registers first, each in the order of its number), then the slots from the
 * largest alignment down, the whole rounded up to 16 bytes; the caller's save
 * area for this function starts at 32 above the frame.
 *
 * The run tests execute the prologue, a body and the epilogue of whole functions
 * on a small machine of memory and registers: the body writes into every slot
 * and over the outgoing area as a callee would, clobbers every register it
 * uses, and after the return the stack pointer, the link register, the
 * callee-saved registers and the caller's memory must be what they were.
 * That covers the layout (nothing the body writes overlaps a save), the large
 * frames and the frames addressed from r31.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/* The size of the memory of the machine, where the stack of the caller starts in it, and how much of it above that the checks watch. */
#define MEMORY_SIZE		0x80000UL
#define CALLER_STACK		0x60000UL
#define CALLER_AREA		0x1000UL

/* The most instructions the machine runs in one function. */
#define STEP_LIMIT		2000

/* The most slots and saved registers a run case has. */
#define CASE_SLOTS		4
#define CASE_SAVED		6

/* A machine function and its arena. */
struct frame_fixture {
	struct zc_arena arena;
	struct cg_func func;
};

/* The state of the small machine: the registers by hardware number, the link register and the memory. */
struct machine {
	uint64_t gpr[32];
	uint64_t fpr[32];
	uint64_t lr;
	unsigned char *memory;
	uint64_t marker_r1;		/* r1 when the body's first instruction was reached */
	int marker_seen;
	int failed;
};

/* One function a run test builds and the frame it expects. */
struct run_case {
	const char *name;
	unsigned slot_count;
	uint64_t slot_size[CASE_SLOTS];
	unsigned slot_align[CASE_SLOTS];
	int has_psa;			/* the function reads the parameter save area its caller made */
	int has_call;
	uint64_t call_psa;
	int has_alloca;
	cg_reg saved[CASE_SAVED];	/* callee-saved registers the body uses */
	unsigned saved_count;
	uint64_t expected_size;		/* the frame size the layout must have chosen */
};

/* Returns the name of a machine opcode. */
static const char *
opcode_name(
	uint32_t opcode)
{
	/* The opcodes the frame code reads or writes. */
	switch (opcode) {
	case PPC_LI: return "LI";
	case PPC_LIS: return "LIS";
	case PPC_ADDI: return "ADDI";
	case PPC_ADDIS: return "ADDIS";
	case PPC_ADD: return "ADD";
	case PPC_SUBF: return "SUBF";
	case PPC_ORI: return "ORI";
	case PPC_MR: return "MR";
	case PPC_LOAD: return "LOAD";
	case PPC_STORE: return "STORE";
	case PPC_STU: return "STU";
	case PPC_LFD: return "LFD";
	case PPC_STFD: return "STFD";
	case PPC_BL: return "BL";
	case PPC_BCTRL: return "BCTRL";
	case PPC_BLR: return "BLR";
	case PPC_B: return "B";
	case PPC_MFLR: return "MFLR";
	case PPC_MTLR: return "MTLR";
	case PPC_ALLOCA_ADDR: return "ALLOCA_ADDR";
	case PPC_NOP_AFTER_CALL: return "NOP_AFTER_CALL";
	case PPC_SYNC: return "SYNC";
	case PPC_FMR: return "FMR";
	default: return "?";
	}
}

/* Writes one operand of an instruction. */
static void
print_operand(
	struct zc_buf *out,
	const struct cg_operand *operand)
{
	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		zc_buf_printf(out, "%%%s.%u", ppc_register_name(operand->u.reg, operand->size), operand->size);
		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "$%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "[s%ld%+ld].%u", (long)operand->u.mem.slot, (long)operand->u.mem.disp, operand->size);
		else
			zc_buf_printf(out, "[%%%s%+ld].%u", ppc_register_name(operand->u.mem.base, 8), (long)operand->u.mem.disp, operand->size);

		break;

	case CG_OPD_SYM:
		zc_buf_printf(out, "$sym%lu", (unsigned long)operand->u.sym.symbol);
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%lu", (unsigned long)operand->u.block);
		break;

	default:
		zc_buf_puts(out, "?");
		break;
	}
}

/* Writes the whole machine function, one instruction a line as "block: OPCODE operands", with a NUL at the end. */
static void
print_function(
	struct zc_buf *out,
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;

	/* Each block in order, each instruction of it in order. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			zc_buf_printf(out, "%u: %s", (unsigned)block_number, opcode_name(inst->opcode));
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (position == 0)
					zc_buf_putc(out, ' ');
				else
					zc_buf_puts(out, ", ");

				print_operand(out, &inst->op[position]);
			}

			zc_buf_putc(out, '\n');
		}
	}

	/* Ends the text so that it can be compared as a string. */
	zc_buf_putc(out, 0);
}

/* Compares two texts line by line and reports the first line that differs, naming the case. */
static void
compare_text(
	const char *name,
	const char *actual,
	const char *expected)
{
	char actual_line[256];
	char expected_line[256];
	size_t length;
	unsigned line_number;
	unsigned long failures_before;

	line_number = 1;
	failures_before = check_failures;

	/* Walks both texts a line at a time; a text that ends early differs from one that goes on. */
	while (*actual != '\0' || *expected != '\0') {
		length = strcspn(actual, "\n");
		if (length > sizeof(actual_line) - 1)
			length = sizeof(actual_line) - 1;

		memcpy(actual_line, actual, length);
		actual_line[length] = '\0';
		actual += strcspn(actual, "\n");
		if (*actual == '\n')
			actual++;

		length = strcspn(expected, "\n");
		if (length > sizeof(expected_line) - 1)
			length = sizeof(expected_line) - 1;

		memcpy(expected_line, expected, length);
		expected_line[length] = '\0';
		expected += strcspn(expected, "\n");
		if (*expected == '\n')
			expected++;

		CHECK_STR(actual_line, expected_line);
		if (check_failures != failures_before) {
			printf("  in case %s, line %u\n", name, line_number);
			return;
		}

		line_number++;
	}
}

/* Starts an empty machine function with one block. */
static void
fixture_open(
	struct frame_fixture *fx)
{
	/* The arena first, then the function that lives in it, with its entry block. */
	memset(fx, 0, sizeof(*fx));
	zc_arena_init(&fx->arena, 0);
	cg_func_init(&fx->func, &fx->arena, "f");
	cg_block_new(&fx->func);
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct frame_fixture *fx)
{
	/* The machine function first, since its arena holds the tables. */
	cg_func_free(&fx->func);
	zc_arena_free(&fx->arena);
}

/* Appends an instruction of up to three operands to a block; operands that are none are not counted. */
static void
add(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;
	unsigned count;

	/* The operands used are those up to the last one given. */
	count = 0;
	if (first.kind != CG_OPD_NONE)
		count = 1;

	if (second.kind != CG_OPD_NONE)
		count = 2;

	if (third.kind != CG_OPD_NONE)
		count = 3;

	inst = cg_append(block, opcode, count, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Returns a register operand of 8 bytes. */
static struct cg_operand
r8(
	cg_reg reg)
{
	return cg_opd_reg(reg, 8);
}

/* Returns a register operand of a size. */
static struct cg_operand
rs(
	cg_reg reg,
	unsigned size)
{
	return cg_opd_reg(reg, size);
}

/* Returns an immediate operand. */
static struct cg_operand
imm(
	int64_t value)
{
	return cg_opd_imm(value, 8);
}

/* Returns the memory operand of a slot. */
static struct cg_operand
slot_at(
	uint32_t slot,
	int64_t disp,
	unsigned size)
{
	return cg_opd_slot(slot, disp, size);
}

/* Returns the memory operand of a register and a displacement. */
static struct cg_operand
at(
	cg_reg base,
	int64_t disp,
	unsigned size)
{
	return cg_opd_mem(base, CG_REG_NONE, 1, disp, size);
}

/* Appends the return, which reads r3. */
static void
add_return(
	struct cg_block *block)
{
	add(block, PPC_BLR, imm(1), cg_opd_none(), cg_opd_none());
}

/* Appends a direct call with a packed operand and the nop after it. */
static void
add_call(
	struct cg_block *block,
	int64_t packed)
{
	add(block, PPC_BL, cg_opd_sym(1, 0, CG_REF_CALL), imm(packed), cg_opd_none());
	add(block, PPC_NOP_AFTER_CALL, cg_opd_none(), cg_opd_none(), cg_opd_none());
}

/* Lays out the frame of a fixture and compares the printed function with the lines, ended by NULL. */
static void
expect_frame(
	const char *name,
	struct frame_fixture *fx,
	const char *const *lines)
{
	struct zc_buf actual;
	struct zc_buf expected;
	size_t number;

	/* The text after the frame layout and the text written by hand. */
	p64_finish_frame(&fx->func);
	zc_buf_init(&actual);
	print_function(&actual, &fx->func);
	zc_buf_init(&expected);
	for (number = 0;
	     lines[number] != NULL;
	     number++) {
		zc_buf_puts(&expected, lines[number]);
		zc_buf_putc(&expected, '\n');
	}

	zc_buf_putc(&expected, 0);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
}

/* A function that calls nothing, saves nothing and has no slot has no frame: its text is what it was. */
static void
test_no_frame(void)
{
	static const char *const expected[] = {
		"0: ADD %r3.8, %r3.8, %r4.8",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_ADD, r8(PPC_R3), r8(PPC_R3), r8(PPC_R4));
	add_return(block);
	expect_frame("no frame", &fx, expected);
	fixture_close(&fx);
}

/* A register that is not saved does not make a frame, even when an instruction names r0 or the displacement of an access has to be rewritten. */
static void
test_unsaved_registers(void)
{
	static const char *const expected[] = {
		"0: MR %r0.8, %r3.8",
		"0: LOAD %r3.4, [%r5-32768].4",
		"0: LOAD %r3.4, [%r5+32767].4",
		"0: ADDIS %r3.8, %r5.8, $1",
		"0: LOAD %r3.4, [%r3-32768].4",
		"0: ADDIS %r3.8, %r5.8, $-1",
		"0: LOAD %r3.4, [%r3+32767].4",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* The displacements at the edge of 16 bits are kept, and the ones one past it add the high half to the base first: 32768 is 1 * 65536 - 32768, and -32769 is -1 * 65536 + 32767. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_MR, r8(PPC_R0), r8(PPC_R3), cg_opd_none());
	add(block, PPC_LOAD, rs(PPC_R3, 4), at(PPC_R5, -32768, 4), cg_opd_none());
	add(block, PPC_LOAD, rs(PPC_R3, 4), at(PPC_R5, 32767, 4), cg_opd_none());
	add(block, PPC_LOAD, rs(PPC_R3, 4), at(PPC_R5, 32768, 4), cg_opd_none());
	add(block, PPC_LOAD, rs(PPC_R3, 4), at(PPC_R5, -32769, 4), cg_opd_none());
	add_return(block);
	expect_frame("unsaved registers", &fx, expected);
	fixture_close(&fx);
}

/* A leaf function with a slot has a frame of the 32-byte header and the slot, and no link register save. */
static void
test_leaf_with_slot(void)
{
	static const char *const expected[] = {
		"0: STU [%r1-48].8, %r1.8",
		"0: LOAD %r3.8, [%r1+32].8",
		"0: ADDI %r1.8, %r1.8, $48",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/* The header is 32 bytes, the slot of 16 sits above it and the frame is 48. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 16, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, r8(PPC_R3), slot_at(slot, 0, 8), cg_opd_none());
	add_return(block);
	expect_frame("leaf with slot", &fx, expected);
	fixture_close(&fx);
}

/* A function that calls reserves the header and saves the link register in its caller's frame. */
static void
test_call_frame(void)
{
	static const char *const expected[] = {
		"0: MFLR %r0.8",
		"0: STORE [%r1+16].8, %r0.8",
		"0: STU [%r1-32].8, %r1.8",
		"0: BL $sym1, $0",
		"0: NOP_AFTER_CALL",
		"0: ADDI %r1.8, %r1.8, $32",
		"0: LOAD %r0.8, [%r1+16].8",
		"0: MTLR %r0.8",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* A call with no arguments reserves nothing above the header. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 0);
	add_return(block);
	expect_frame("call frame", &fx, expected);
	fixture_close(&fx);
}

/* Checks the size of the outgoing area: a call with arguments reserves at least 64 bytes, and the largest of the calls counts. */
static void
test_outgoing_area(void)
{
	static const char *const expected_default[] = {
		"0: MFLR %r0.8",
		"0: STORE [%r1+16].8, %r0.8",
		"0: STU [%r1-96].8, %r1.8",
		"0: BL $sym1, $3",
		"0: NOP_AFTER_CALL",
		"0: ADDI %r1.8, %r1.8, $96",
		"0: LOAD %r0.8, [%r1+16].8",
		"0: MTLR %r0.8",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_largest[] = {
		"0: MFLR %r0.8",
		"0: STORE [%r1+16].8, %r0.8",
		"0: STU [%r1-240].8, %r1.8",
		"0: BL $sym1, $51203",
		"0: NOP_AFTER_CALL",
		"0: BL $sym1, $16386",
		"0: NOP_AFTER_CALL",
		"0: BCTRL $18434",
		"0: ADDI %r1.8, %r1.8, $240",
		"0: LOAD %r0.8, [%r1+16].8",
		"0: MTLR %r0.8",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_growing[] = {
		"0: MFLR %r0.8",
		"0: STORE [%r1+16].8, %r0.8",
		"0: STU [%r1-144].8, %r1.8",
		"0: BL $sym1, $16386",
		"0: NOP_AFTER_CALL",
		"0: BL $sym1, $26626",
		"0: NOP_AFTER_CALL",
		"0: ADDI %r1.8, %r1.8, $144",
		"0: LOAD %r0.8, [%r1+16].8",
		"0: MTLR %r0.8",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_indirect[] = {
		"0: MFLR %r0.8",
		"0: STORE [%r1+16].8, %r0.8",
		"0: STU [%r1-112].8, %r1.8",
		"0: BCTRL $18434",
		"0: ADDI %r1.8, %r1.8, $112",
		"0: LOAD %r0.8, [%r1+16].8",
		"0: MTLR %r0.8",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* A call whose packed operand names three argument registers but no size (as the calls of memcpy and memset do) still reserves 64 bytes: 32 + 64 = 96. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 3);
	add_return(block);
	expect_frame("outgoing default", &fx, expected_default);
	fixture_close(&fx);

	/* Of three calls the largest area counts: 3 + (200 << 8) = 51203 has 200 bytes, so 32 + 200 = 232, rounded up to 240. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 3 + (200 << 8));
	add_call(block, 2 + (64 << 8));
	add(block, PPC_BCTRL, imm(2 + (72 << 8)), cg_opd_none(), cg_opd_none());
	add_return(block);
	expect_frame("outgoing largest", &fx, expected_largest);
	fixture_close(&fx);

	/* A call with a larger area after a smaller one, less than twice as large: 32 + 104 = 136, rounded up to 144. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 2 + (64 << 8));
	add_call(block, 2 + (104 << 8));
	add_return(block);
	expect_frame("outgoing growing", &fx, expected_growing);
	fixture_close(&fx);

	/* An indirect call with a 72-byte area: 32 + 72 = 104, rounded up to 112. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_BCTRL, imm(2 + (72 << 8)), cg_opd_none(), cg_opd_none());
	add_return(block);
	expect_frame("outgoing indirect", &fx, expected_indirect);
	fixture_close(&fx);
}

/* Checks the saves of the callee-saved registers: the registers the allocation used, general ones then floating ones, and none of the others. */
static void
test_callee_saved(void)
{
	static const char *const expected[] = {
		"0: MFLR %r0.8",
		"0: STORE [%r1+16].8, %r0.8",
		"0: STU [%r1-64].8, %r1.8",
		"0: STORE [%r1+32].8, %r14.8",
		"0: STORE [%r1+40].8, %r20.8",
		"0: STFD [%r1+48].8, %f14.8",
		"0: STFD [%r1+56].8, %f31.8",
		"0: BL $sym1, $0",
		"0: NOP_AFTER_CALL",
		"0: LOAD %r14.8, [%r1+32].8",
		"0: LOAD %r20.8, [%r1+40].8",
		"0: LFD %f14.8, [%r1+48].8",
		"0: LFD %f31.8, [%r1+56].8",
		"0: ADDI %r1.8, %r1.8, $64",
		"0: LOAD %r0.8, [%r1+16].8",
		"0: MTLR %r0.8",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_named[] = {
		"0: STU [%r1-48].8, %r1.8",
		"0: STORE [%r1+32].8, %r15.8",
		"0: STORE [%r1+40].8, %r16.8",
		"0: MR %r15.8, %r3.8",
		"0: LOAD %r4.8, [%r16+8].8",
		"0: LOAD %r15.8, [%r1+32].8",
		"0: LOAD %r16.8, [%r1+40].8",
		"0: ADDI %r1.8, %r1.8, $48",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* The allocation used r14, r20, f14 and f31 (and r5 and f2, which belong to the caller and are not saved): four saves after the 32-byte header, so the frame is 64. */
	fixture_open(&fx);
	fx.func.used_callee_saved = ((uint64_t)1 << PPC_R14) | ((uint64_t)1 << PPC_R20) | ((uint64_t)1 << PPC_F14) | ((uint64_t)1 << PPC_F31) | ((uint64_t)1 << PPC_R5) | ((uint64_t)1 << PPC_F2);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 0);
	add_return(block);
	expect_frame("callee saved", &fx, expected);
	fixture_close(&fx);

	/* Registers the instructions name are saved even when the allocation did not record them: r15 as a register, r16 as a base. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_MR, r8(PPC_R15), r8(PPC_R3), cg_opd_none());
	add(block, PPC_LOAD, r8(PPC_R4), at(PPC_R16, 8, 8), cg_opd_none());
	add_return(block);
	expect_frame("named registers", &fx, expected_named);
	fixture_close(&fx);
}

/* Checks the spill code and the save of f31, the scratch register of the floating class, in a function that spills. */
static void
test_spill(void)
{
	static const char *const expected_spill[] = {
		"0: STORE [s0+0].8, %r3.8",
		"0: LOAD %r4.8, [s0+0].8",
		"0: LFD %f1.8, [s0+0].8",
		"0: STFD [s0+0].8, %f2.8",
		NULL
	};
	static const char *const expected_frame[] = {
		"0: STU [%r1-48].8, %r1.8",
		"0: STFD [%r1+32].8, %f31.8",
		"0: STORE [%r1+40].8, %r3.8",
		"0: LOAD %r4.8, [%r1+40].8",
		"0: LFD %f1.8, [%r1+40].8",
		"0: STFD [%r1+40].8, %f2.8",
		"0: LFD %f31.8, [%r1+32].8",
		"0: ADDI %r1.8, %r1.8, $48",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	struct zc_buf actual;
	struct zc_buf expected;
	uint32_t slot;
	size_t number;

	/* The four forms of the spill code, before any frame layout: the slot is still a slot. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 8, 8);
	cg_slot_at(&fx.func, slot)->is_spill = 1;
	block = cg_block_at(&fx.func, 0);
	p64_spill_code(&fx.func, &block->insts, PPC_R3, PPC_CLASS_GPR, (int32_t)slot, 0);
	p64_spill_code(&fx.func, &block->insts, PPC_R4, PPC_CLASS_GPR, (int32_t)slot, 1);
	p64_spill_code(&fx.func, &block->insts, PPC_F1, PPC_CLASS_FPR, (int32_t)slot, 1);
	p64_spill_code(&fx.func, &block->insts, PPC_F2, PPC_CLASS_FPR, (int32_t)slot, 0);
	zc_buf_init(&actual);
	print_function(&actual, &fx.func);
	zc_buf_init(&expected);
	for (number = 0;
	     expected_spill[number] != NULL;
	     number++) {
		zc_buf_puts(&expected, expected_spill[number]);
		zc_buf_putc(&expected, '\n');
	}

	zc_buf_putc(&expected, 0);
	compare_text("spill code", (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);

	/* The frame of a function that spills saves f31: the frame is the header, the save and the slot. */
	add_return(block);
	expect_frame("spill frame", &fx, expected_frame);
	fixture_close(&fx);
}

/* Checks that the slots are placed from the largest alignment down, each at its alignment, and the frame is rounded to 16. */
static void
test_slot_layout(void)
{
	static const char *const expected[] = {
		"0: STU [%r1-64].8, %r1.8",
		"0: STORE [%r1+60].1, %r3.4",
		"0: STORE [%r1+56].4, %r3.4",
		"0: STORE [%r1+48].8, %r3.8",
		"0: STORE [%r1+40].8, %r3.8",
		"0: STORE [%r1+63].1, %r3.4",
		"0: ADDI %r1.8, %r1.8, $64",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot0;
	uint32_t slot1;
	uint32_t slot2;
	uint32_t slot3;
	uint32_t slot4;

	/* Sizes and alignments (1, 1), (4, 4), (8, 8), (16, 16), (3, 1): s3 at 32, s2 at 48, s1 at 56, s0 at 60, s4 at 61, so the end is 64. */
	fixture_open(&fx);
	slot0 = cg_slot_new(&fx.func, 1, 1);
	slot1 = cg_slot_new(&fx.func, 4, 4);
	slot2 = cg_slot_new(&fx.func, 8, 8);
	slot3 = cg_slot_new(&fx.func, 16, 16);
	slot4 = cg_slot_new(&fx.func, 3, 1);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_STORE, slot_at(slot0, 0, 1), rs(PPC_R3, 4), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot1, 0, 4), rs(PPC_R3, 4), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot2, 0, 8), r8(PPC_R3), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot3, 8, 8), r8(PPC_R3), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot4, 2, 1), rs(PPC_R3, 4), cg_opd_none());
	add_return(block);
	expect_frame("slot layout", &fx, expected);
	fixture_close(&fx);
}

/* Checks the slot of size zero that stands for the parameter save area the caller made: it is above the frame and the caller's header. */
static void
test_parameter_save_area(void)
{
	static const char *const expected_none[] = {
		"0: LOAD %r3.8, [%r1+40].8",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_frame[] = {
		"0: STU [%r1-48].8, %r1.8",
		"0: LOAD %r3.8, [%r1+88].8",
		"0: LOAD %r4.8, [%r1+32].8",
		"0: ADDI %r1.8, %r1.8, $48",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t area;
	uint32_t slot;

	/* With no frame the area is at 32 above r1: the second doubleword is at 40. */
	fixture_open(&fx);
	area = cg_slot_new(&fx.func, 0, 16);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, r8(PPC_R3), slot_at(area, 8, 8), cg_opd_none());
	add_return(block);
	expect_frame("parameter area without frame", &fx, expected_none);
	fixture_close(&fx);

	/* With a frame of 48 the area is at 48 + 32 = 80: the second doubleword is at 88. */
	fixture_open(&fx);
	area = cg_slot_new(&fx.func, 0, 16);
	slot = cg_slot_new(&fx.func, 16, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, r8(PPC_R3), slot_at(area, 8, 8), cg_opd_none());
	add(block, PPC_LOAD, r8(PPC_R4), slot_at(slot, 0, 8), cg_opd_none());
	add_return(block);
	expect_frame("parameter area with frame", &fx, expected_frame);
	fixture_close(&fx);
}

/* Checks the function that moves r1: r31 is saved like any callee-saved register, set to r1 after the saves, the slots and the caller's area are addressed from it, and r31 is restored last. */
static void
test_frame_pointer(void)
{
	static const char *const expected[] = {
		"0: MFLR %r0.8",
		"0: STORE [%r1+16].8, %r0.8",
		"0: STU [%r1-128].8, %r1.8",
		"0: STORE [%r1+96].8, %r14.8",
		"0: STORE [%r1+104].8, %r31.8",
		"0: MR %r31.8, %r1.8",
		"0: BL $sym1, $16386",
		"0: NOP_AFTER_CALL",
		"0: ALLOCA_ADDR %r6.8, $96",
		"0: STORE [%r31+112].8, %r3.8",
		"0: LOAD %r4.8, [%r31+168].8",
		"0: LOAD %r14.8, [%r31+96].8",
		"0: ADDI %r1.8, %r31.8, $128",
		"0: LOAD %r31.8, [%r31+104].8",
		"0: LOAD %r0.8, [%r1+16].8",
		"0: MTLR %r0.8",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_leaf[] = {
		"0: STU [%r1-48].8, %r1.8",
		"0: STORE [%r1+32].8, %r31.8",
		"0: MR %r31.8, %r1.8",
		"0: ALLOCA_ADDR %r3.8, $32",
		"0: ADDI %r1.8, %r31.8, $48",
		"0: LOAD %r31.8, [%r31+32].8",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t area;
	uint32_t slot;

	/* A call with a 64-byte area (96 with the header), r14 and r31 saved after it, a slot of 8 above them: 96 + 16 + 8 = 120, so 128; the caller's area is at 128 + 32 = 160. */
	fixture_open(&fx);
	area = cg_slot_new(&fx.func, 0, 16);
	slot = cg_slot_new(&fx.func, 8, 8);
	fx.func.needs_frame_pointer = 1;
	fx.func.used_callee_saved = (uint64_t)1 << PPC_R14;
	block = cg_block_at(&fx.func, 0);
	add_call(block, 2 + (64 << 8));
	add(block, PPC_ALLOCA_ADDR, r8(PPC_R6), cg_opd_none(), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot, 0, 8), r8(PPC_R3), cg_opd_none());
	add(block, PPC_LOAD, r8(PPC_R4), slot_at(area, 8, 8), cg_opd_none());
	add_return(block);
	expect_frame("frame pointer", &fx, expected);
	fixture_close(&fx);

	/* A leaf with a dynamic allocation: only r31 is saved, there is no link register save, and the allocation starts above the 32-byte header. */
	fixture_open(&fx);
	fx.func.needs_frame_pointer = 1;
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_ALLOCA_ADDR, r8(PPC_R3), cg_opd_none(), cg_opd_none());
	add_return(block);
	expect_frame("frame pointer leaf", &fx, expected_leaf);
	fixture_close(&fx);
}

/* Checks that every return gets an epilogue, including a return that is the first instruction of its block, and the prologue goes at the top of the entry block. */
static void
test_several_returns(void)
{
	static const char *const expected[] = {
		"0: STU [%r1-48].8, %r1.8",
		"0: LI %r3.8, $1",
		"0: B b2",
		"1: LI %r3.8, $2",
		"1: ADDI %r1.8, %r1.8, $48",
		"1: BLR $1",
		"2: ADDI %r1.8, %r1.8, $48",
		"2: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* Three blocks, a slot, and two returns. */
	fixture_open(&fx);
	cg_block_new(&fx.func);
	cg_block_new(&fx.func);
	cg_slot_new(&fx.func, 16, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LI, r8(PPC_R3), imm(1), cg_opd_none());
	add(block, PPC_B, cg_opd_block(2), cg_opd_none(), cg_opd_none());
	block = cg_block_at(&fx.func, 1);
	add(block, PPC_LI, r8(PPC_R3), imm(2), cg_opd_none());
	add_return(block);
	block = cg_block_at(&fx.func, 2);
	add_return(block);
	expect_frame("several returns", &fx, expected);
	fixture_close(&fx);
}

/* Checks the frames at the edge of what one store-with-update reaches, and the frames past it, where the size is made in a register. */
static void
test_large_frames(void)
{
	static const char *const expected_largest_small[] = {
		"0: STU [%r1-32752].8, %r1.8",
		"0: STORE [%r1+32].8, %r3.8",
		"0: STORE [%r1+32744].8, %r4.8",
		"0: ADDI %r1.8, %r1.8, $32752",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_first_large[] = {
		"0: MR %r12.8, %r1.8",
		"0: LIS %r11.8, $0",
		"0: ORI %r11.8, %r11.8, $32768",
		"0: SUBF %r1.8, %r11.8, %r1.8",
		"0: STORE [%r1+0].8, %r12.8",
		"0: STORE [%r1+32].8, %r3.8",
		"0: ADDIS %r1.8, %r1.8, $1",
		"0: ADDI %r1.8, %r1.8, $-32768",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_far_slot[] = {
		"0: MR %r12.8, %r1.8",
		"0: LIS %r11.8, $1",
		"0: ORI %r11.8, %r11.8, $4512",
		"0: SUBF %r1.8, %r11.8, %r1.8",
		"0: STORE [%r1+0].8, %r12.8",
		"0: ADDIS %r3.8, %r1.8, $1",
		"0: LOAD %r3.4, [%r3+4494].4",
		"0: ADDIS %r11.8, %r1.8, $1",
		"0: STORE [%r11+4494].4, %r5.4",
		"0: ADDIS %r12.8, %r1.8, $1",
		"0: STORE [%r12+4494].4, %r11.4",
		"0: ADDIS %r11.8, %r1.8, $1",
		"0: LFD %f1.8, [%r11+4496].8",
		"0: ADDIS %r5.8, %r1.8, $1",
		"0: ADDI %r5.8, %r5.8, $4494",
		"0: ADDI %r6.8, %r1.8, $32",
		"0: ADDIS %r1.8, %r1.8, $1",
		"0: ADDI %r1.8, %r1.8, $4512",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot0;
	uint32_t slot1;

	/* One slot of 32720 bytes after the header: the frame is exactly 32752, the most one store-with-update takes. */
	fixture_open(&fx);
	slot0 = cg_slot_new(&fx.func, 32720, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_STORE, slot_at(slot0, 0, 8), r8(PPC_R3), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot0, 32712, 8), r8(PPC_R4), cg_opd_none());
	add_return(block);
	expect_frame("frame 32752", &fx, expected_largest_small);
	fixture_close(&fx);

	/* One slot of 32736: the frame is 32768, one step more, so it is made with r11 and the back chain is written by hand. */
	fixture_open(&fx);
	slot0 = cg_slot_new(&fx.func, 32736, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_STORE, slot_at(slot0, 0, 8), r8(PPC_R3), cg_opd_none());
	add_return(block);
	expect_frame("frame 32768", &fx, expected_first_large);
	fixture_close(&fx);

	/* A slot of 8 and one of 70000 bytes: the frame is 70048 = 65536 + 4512; accesses past the 16 bits of a displacement add the high half first. */
	fixture_open(&fx);
	slot0 = cg_slot_new(&fx.func, 8, 8);
	slot1 = cg_slot_new(&fx.func, 70000, 1);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, rs(PPC_R3, 4), slot_at(slot1, 69990, 4), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot1, 69990, 4), rs(PPC_R5, 4), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot1, 69990, 4), rs(PPC_R11, 4), cg_opd_none());
	add(block, PPC_LFD, r8(PPC_F1), slot_at(slot1, 69992, 8), cg_opd_none());
	add(block, PPC_ADDI, r8(PPC_R5), slot_at(slot1, 69990, 8), cg_opd_none());
	add(block, PPC_ADDI, r8(PPC_R6), slot_at(slot0, 0, 8), cg_opd_none());
	add_return(block);
	expect_frame("frame with a far slot", &fx, expected_far_slot);
	fixture_close(&fx);
}

/* Returns a pattern of one byte for the memory of the machine from its address. */
static unsigned char
pattern_byte(
	unsigned long address)
{
	/* A prime period, so that no two nearby words look alike. */
	return (unsigned char)((address * 7UL + address / 251UL) % 251UL);
}

/* Reads a big endian value of size bytes at an address, or records a failure when it is outside the memory. */
static uint64_t
machine_read(
	struct machine *m,
	uint64_t address,
	unsigned size)
{
	uint64_t value;
	unsigned number;

	/* An address outside the memory is a failure of the frame code. */
	if (address + size > MEMORY_SIZE) {
		m->failed = 1;
		return 0;
	}

	value = 0;
	for (number = 0;
	     number < size;
	     number++)
		value = (value << 8) | (uint64_t)m->memory[address + number];

	/* Succeeded: the value. */
	return value;
}

/* Writes a big endian value of size bytes at an address, or records a failure when it is outside the memory. */
static void
machine_write(
	struct machine *m,
	uint64_t address,
	unsigned size,
	uint64_t value)
{
	unsigned number;

	/* An address outside the memory is a failure of the frame code. */
	if (address + size > MEMORY_SIZE) {
		m->failed = 1;
		return;
	}

	for (number = 0;
	     number < size;
	     number++)
		m->memory[address + number] = (unsigned char)(value >> (8 * (size - 1 - number)));
}

/* Returns the hardware number of a general register of the code generator's numbering. */
static unsigned
hardware(
	cg_reg reg)
{
	/* r0 is numbered after the others; every other general register is its own number. */
	if (reg == PPC_R0)
		return 0;

	return (unsigned)reg;
}

/*
 * Returns the address of a memory operand: its base register plus the displacement, checking what the instruction can hold.
 *
 * The displacement must fit 16 signed bits, a doubleword access of a general register has a multiple of 4, and the base is
 * not r0 (which a base field reads as zero).
 */
static uint64_t
machine_address(
	struct machine *m,
	const struct cg_operand *operand,
	int doubleword_form)
{
	int64_t displacement;

	/* A slot must have been replaced by a register. */
	if (operand->kind != CG_OPD_MEM || operand->u.mem.slot >= 0 || operand->u.mem.base == CG_REG_NONE || operand->u.mem.base == PPC_R0 || operand->u.mem.index != CG_REG_NONE) {
		m->failed = 1;
		return 0;
	}

	displacement = operand->u.mem.disp;
	if (displacement < -32768 || displacement > 32767)
		m->failed = 1;

	if (doubleword_form && operand->size == 8 && (displacement & 3) != 0)
		m->failed = 1;

	/* Succeeded: the address. */
	return m->gpr[hardware(operand->u.mem.base)] + (uint64_t)displacement;
}

/*
 * Runs a single block of machine instructions up to its return.
 *
 * A call is run as a callee would leave things: the registers of the caller's
 * share are garbage, the link register is garbage, and the doublewords from the
 * link register save word to the end of the parameter save area it was given are
 * written over.  The first SYNC is the mark of the end of the prologue: the
 * stack pointer there is recorded.
 */
static void
machine_run(
	struct machine *m,
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_operand *op;
	uint32_t index;
	unsigned steps;
	unsigned number;
	uint64_t address;
	uint64_t packed;
	uint64_t area;

	block = cg_block_at(func, 0);
	steps = 0;

	/* Executes the instructions in order until the return. */
	for (index = 0;
	     index < cg_inst_count(block) && !m->failed;
	     index++) {
		inst = cg_inst_at(block, index);
		op = inst->op;
		steps++;
		if (steps > STEP_LIMIT) {
			m->failed = 1;
			break;
		}

		switch (inst->opcode) {
		case PPC_LI:
			m->gpr[hardware(op[0].u.reg)] = (uint64_t)op[1].u.imm;
			break;

		case PPC_LIS:
			m->gpr[hardware(op[0].u.reg)] = (uint64_t)(op[1].u.imm * 65536);
			break;

		case PPC_ORI:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] | (uint64_t)op[2].u.imm;
			break;

		case PPC_ADDI:
			if (inst->operand_count != 3 || op[1].kind != CG_OPD_REG || op[1].u.reg == PPC_R0 || op[2].u.imm < -32768 || op[2].u.imm > 32767) {
				m->failed = 1;
				break;
			}

			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] + (uint64_t)op[2].u.imm;
			break;

		case PPC_ADDIS:
			if (inst->operand_count != 3 || op[1].kind != CG_OPD_REG || op[1].u.reg == PPC_R0 || op[2].u.imm < -32768 || op[2].u.imm > 32767) {
				m->failed = 1;
				break;
			}

			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] + (uint64_t)(op[2].u.imm * 65536);
			break;

		case PPC_SUBF:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[2].u.reg)] - m->gpr[hardware(op[1].u.reg)];
			break;

		case PPC_MR:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)];
			break;

		case PPC_FMR:
			m->fpr[op[0].u.reg - PPC_F0] = m->fpr[op[1].u.reg - PPC_F0];
			break;

		case PPC_MFLR:
			m->gpr[hardware(op[0].u.reg)] = m->lr;
			break;

		case PPC_MTLR:
			m->lr = m->gpr[hardware(op[0].u.reg)];
			break;

		case PPC_LOAD:
			address = machine_address(m, &op[1], 1);
			m->gpr[hardware(op[0].u.reg)] = machine_read(m, address, op[1].size);
			break;

		case PPC_STORE:
			address = machine_address(m, &op[0], 1);
			machine_write(m, address, op[0].size, m->gpr[hardware(op[1].u.reg)]);
			break;

		case PPC_STU:
			address = machine_address(m, &op[0], 1);
			machine_write(m, address, op[0].size, m->gpr[hardware(op[1].u.reg)]);
			m->gpr[hardware(op[0].u.mem.base)] = address;
			break;

		case PPC_LFD:
			address = machine_address(m, &op[1], 0);
			m->fpr[op[0].u.reg - PPC_F0] = machine_read(m, address, 8);
			break;

		case PPC_STFD:
			address = machine_address(m, &op[0], 0);
			machine_write(m, address, 8, m->fpr[op[1].u.reg - PPC_F0]);
			break;

		case PPC_ALLOCA_ADDR:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[1] + (uint64_t)op[1].u.imm;
			break;

		case PPC_SYNC:
			if (!m->marker_seen) {
				m->marker_seen = 1;
				m->marker_r1 = m->gpr[1];
			}

			break;

		case PPC_BL:
			/* The callee writes its link register save word and its parameter save area, and leaves garbage in the registers it may. */
			packed = (uint64_t)op[1].u.imm;
			area = packed >> 8;
			if ((packed & 255U) != 0 && area < 64)
				area = 64;

			for (number = 16;
			     number < 32 + area;
			     number++) {
				if (m->gpr[1] + number < MEMORY_SIZE)
					m->memory[m->gpr[1] + number] = 0xEE;
			}

			for (number = 3; number <= 12; number++)
				m->gpr[number] = 0xBAD0BAD0UL + number;

			m->lr = 0xBADBAD01UL;
			break;

		case PPC_NOP_AFTER_CALL:
			break;

		case PPC_BLR:
			return;

		default:
			m->failed = 1;
			break;
		}
	}
}

/* Builds the function of a run case with its body: the mark, the dynamic allocation, the writes into every slot, the clobbers, the call, the caller's area. */
static void
build_run_case(
	struct frame_fixture *fx,
	const struct run_case *run)
{
	struct cg_block *block;
	uint32_t area;
	uint32_t slots[CASE_SLOTS];
	unsigned number;
	unsigned access;
	uint64_t end;

	/* The caller's parameter save area first, as a slot of size zero, then the slots. */
	block = cg_block_at(&fx->func, 0);
	area = 0;
	if (run->has_psa)
		area = cg_slot_new(&fx->func, 0, 16);

	for (number = 0;
	     number < run->slot_count;
	     number++)
		slots[number] = cg_slot_new(&fx->func, run->slot_size[number], run->slot_align[number]);

	/* The mark, which the machine reads the stack pointer at. */
	add(block, PPC_SYNC, cg_opd_none(), cg_opd_none(), cg_opd_none());

	/* A dynamic allocation moves r1 down by 64, keeping the back chain, as the lowering does. */
	if (run->has_alloca) {
		fx->func.needs_frame_pointer = 1;
		add(block, PPC_LI, r8(PPC_R5), imm(64), cg_opd_none());
		add(block, PPC_LOAD, r8(PPC_R6), at(PPC_R1, 0, 8), cg_opd_none());
		add(block, PPC_SUBF, r8(PPC_R1), r8(PPC_R5), r8(PPC_R1));
		add(block, PPC_STORE, at(PPC_R1, 0, 8), r8(PPC_R6), cg_opd_none());
		add(block, PPC_ALLOCA_ADDR, r8(PPC_R7), cg_opd_none(), cg_opd_none());
	}

	/* The registers the body uses, written with garbage. */
	for (number = 0;
	     number < run->saved_count;
	     number++) {
		fx->func.used_callee_saved |= (uint64_t)1 << run->saved[number];
		if (run->saved[number] >= PPC_F0)
			add(block, PPC_FMR, r8(run->saved[number]), r8(PPC_F1), cg_opd_none());
		else
			add(block, PPC_LI, r8(run->saved[number]), imm(0x7777), cg_opd_none());
	}

	/* Every slot is written at its start and at its end, with an access the slot's alignment allows. */
	add(block, PPC_LI, r8(PPC_R3), imm(0x5A5A), cg_opd_none());
	for (number = 0;
	     number < run->slot_count;
	     number++) {
		access = run->slot_align[number];
		if (access > 8)
			access = 8;

		add(block, PPC_STORE, slot_at(slots[number], 0, access), rs(PPC_R3, 8), cg_opd_none());
		end = (run->slot_size[number] - access) / access * access;
		add(block, PPC_STORE, slot_at(slots[number], (int64_t)end, access), rs(PPC_R3, 8), cg_opd_none());
	}

	/* The call writes over the outgoing area. */
	if (run->has_call)
		add_call(block, (int64_t)(2 + (run->call_psa << 8)));

	/* The doubleword of the caller's area after the first is read, and kept in r4 to the return. */
	if (run->has_psa)
		add(block, PPC_LOAD, r8(PPC_R4), slot_at(area, 8, 8), cg_opd_none());

	add_return(block);
}

/*
 * Lays out the frame of a run case's function and runs it on the machine from the state a caller leaves: checks that the stack
 * pointer and the link register and every callee-saved register are what they were, that the caller's memory is unchanged,
 * that the frame has the size expected and a back chain, and that the caller's area was read from the right place.
 */
static void
run_case(
	const struct run_case *run)
{
	struct frame_fixture fx;
	struct machine m;
	unsigned char *initial;
	uint64_t original_gpr[32];
	uint64_t original_fpr[32];
	uint64_t address;
	uint64_t original_lr;
	uint64_t expected_area;
	unsigned number;
	unsigned long failures_before;

	/* The function, with its frame laid out. */
	fixture_open(&fx);
	build_run_case(&fx, run);
	p64_finish_frame(&fx.func);

	/* The state a caller leaves: distinct values in every register, a pattern in all of memory, the stack pointer at a 16-byte multiple. */
	memset(&m, 0, sizeof(m));
	m.memory = malloc(MEMORY_SIZE);
	initial = malloc(MEMORY_SIZE);
	CHECK(m.memory != NULL && initial != NULL);
	if (m.memory == NULL || initial == NULL) {
		free(m.memory);
		free(initial);
		fixture_close(&fx);
		return;
	}

	for (address = 0;
	     address < MEMORY_SIZE;
	     address++)
		m.memory[address] = pattern_byte((unsigned long)address);

	memcpy(initial, m.memory, MEMORY_SIZE);
	for (number = 0;
	     number < 32;
	     number++) {
		m.gpr[number] = 0x11110000UL + number * 0x101UL;
		m.fpr[number] = 0x22220000UL + number * 0x303UL;
	}

	m.gpr[1] = CALLER_STACK;
	m.lr = 0x0A0B0C0DUL;
	memcpy(original_gpr, m.gpr, sizeof(m.gpr));
	memcpy(original_fpr, m.fpr, sizeof(m.fpr));
	original_lr = m.lr;
	failures_before = check_failures;

	/* Runs the whole function. */
	machine_run(&m, &fx.func);
	CHECK_I64(m.failed, 0);
	CHECK_I64(m.marker_seen, 1);

	/* The frame has the size the layout rules give and a multiple of 16; the back chain of the caller is at the new stack pointer unless a dynamic allocation put calls and a block over it (the frame is given back from r31, not through it). */
	CHECK_U64(CALLER_STACK - m.marker_r1, run->expected_size);
	CHECK_U64(m.marker_r1 & 15U, 0);
	if (run->expected_size != 0 && !run->has_alloca)
		CHECK_U64(machine_read(&m, m.marker_r1, 8), CALLER_STACK);

	/* The stack pointer, the link register and every callee-saved register are what the caller left. */
	CHECK_U64(m.gpr[1], CALLER_STACK);
	CHECK_U64(m.lr, original_lr);
	for (number = 14;
	     number <= 31;
	     number++) {
		CHECK_U64(m.gpr[number], original_gpr[number]);
		CHECK_U64(m.fpr[number], original_fpr[number]);
	}

	/* The caller's memory is unchanged, except the word where the link register was saved. */
	for (address = CALLER_STACK;
	     address < CALLER_STACK + CALLER_AREA;
	     address++) {
		if (address >= CALLER_STACK + 16 && address < CALLER_STACK + 24)
			continue;

		if (m.memory[address] != initial[address]) {
			CHECK(m.memory[address] == initial[address]);
			printf("  in case %s: the byte at caller stack + %lu changed\n", run->name, (unsigned long)(address - CALLER_STACK));
			break;
		}
	}

	/* The doubleword of the caller's area that was read is the one at 32 + 8 above the caller's stack pointer. */
	if (run->has_psa) {
		expected_area = 0;
		for (number = 0;
		     number < 8;
		     number++)
			expected_area = (expected_area << 8) | (uint64_t)initial[CALLER_STACK + 40 + number];

		CHECK_U64(m.gpr[4], expected_area);
	}

	if (check_failures != failures_before)
		printf("  in run case %s\n", run->name);

	free(m.memory);
	free(initial);
	fixture_close(&fx);
}

/* Runs the whole functions: a leaf, a function with calls and saves, one with a dynamic allocation, and the frames at and past the edge of the small form. */
static void
test_run_frames(void)
{
	static const struct run_case cases[] = {
		{ "leaf", 2, { 16, 8, 0, 0 }, { 8, 8, 0, 0 }, 1, 0, 0, 0, { 0, 0, 0, 0, 0, 0 }, 0, 64 },
		{ "calls and saves", 3, { 8, 4, 16, 0 }, { 8, 4, 16, 0 }, 1, 1, 64, 0, { PPC_R14, PPC_R20, PPC_F14, PPC_F31, 0, 0 }, 4, 160 },
		{ "frame pointer", 2, { 8, 24, 0, 0 }, { 8, 8, 0, 0 }, 1, 1, 72, 1, { PPC_R15, PPC_F20, 0, 0, 0, 0 }, 2, 176 },
		{ "frame pointer without calls", 1, { 40, 0, 0, 0 }, { 16, 0, 0, 0 }, 1, 0, 0, 1, { PPC_R14, 0, 0, 0, 0, 0 }, 1, 96 },
		{ "32752", 1, { 32720, 0, 0, 0 }, { 8, 0, 0, 0 }, 1, 0, 0, 0, { 0, 0, 0, 0, 0, 0 }, 0, 32752 },
		{ "32768", 1, { 32736, 0, 0, 0 }, { 8, 0, 0, 0 }, 1, 0, 0, 0, { 0, 0, 0, 0, 0, 0 }, 0, 32768 },
		{ "32832 with a call", 1, { 32736, 0, 0, 0 }, { 8, 0, 0, 0 }, 1, 1, 64, 0, { 0, 0, 0, 0, 0, 0 }, 0, 32832 },
		{ "70128", 2, { 8, 70000, 0, 0 }, { 8, 1, 0, 0 }, 1, 1, 64, 0, { PPC_R14, PPC_R31, PPC_F14, 0, 0, 0 }, 3, 70128 },
		{ "large with frame pointer", 2, { 8, 70000, 0, 0 }, { 8, 1, 0, 0 }, 1, 1, 64, 1, { PPC_R14, PPC_F31, 0, 0, 0, 0 }, 2, 70128 }
	};
	unsigned number;

	/* Every case is run from the state a caller leaves. */
	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++)
		run_case(&cases[number]);
}

int
main(void)
{
	test_no_frame();
	test_unsaved_registers();
	test_leaf_with_slot();
	test_call_frame();
	test_outgoing_area();
	test_callee_saved();
	test_spill();
	test_slot_layout();
	test_parameter_save_area();
	test_frame_pointer();
	test_several_returns();
	test_large_frames();
	test_run_frames();
	return check_report("test_p64_frame");
}
