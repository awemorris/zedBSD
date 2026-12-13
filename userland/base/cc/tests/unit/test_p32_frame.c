/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the frame, the spill code and the dynamic stack allocation of the 32-bit PowerPC.
 *
 * Each text test builds an allocated machine function by hand, lays out its
 * frame with p32_finish_frame and prints every instruction as "block: OPCODE
 * operands" (destination first; "%name.N" a register accessed with N bytes,
 * "[%base+disp].N" memory, "$n" an immediate) for comparison with lines written
 * by hand.  The offsets are derived from the frame rules of the 32-bit System V ABI: the
 * header of 8 bytes at the bottom of every frame (the back chain and the word the callee
 * saves its link register in), the largest parameter area of a call above it, the
 * whole rounded up to 16 bytes (so that a dynamic allocation above it is aligned), then the
 * callee-saved registers the function uses (floating ones first, 8 bytes each, then general ones,
 * 4 bytes each), then the slots from the largest alignment down, the whole rounded up to 16 bytes.
 * The link register is saved at 4 above the stack pointer of the caller.
 *
 * The run tests execute the prologue, a body and the epilogue of whole functions
 * on a small machine of memory and registers: the body writes into every slot
 * and over the outgoing area as a callee would, clobbers every register it
 * uses, and after the return the stack pointer, the link register, the
 * callee-saved registers and the caller's memory must be what they were.
 * That covers the layout (nothing the body writes overlaps a save), the large
 * frames and the frames addressed from r31.
 *
 * The pipeline tests take IR through the lowering, the register allocation (with
 * spills) and the frame layout, and run the result on the same machine: functions
 * with many parameters on the stack that allocate dynamically and call another
 * function, a variable argument function that does the same before it fetches its
 * arguments, and a function with floating parameters that outnumber the registers.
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
#define STEP_LIMIT		20000

/* The most slots and saved registers a run case has. */
#define CASE_SLOTS		4
#define CASE_SAVED		6

/* What a call to another function returns in r3, and the word the caller leaves at its stack pointer. */
#define CALL_RESULT		0x000F4243UL
#define CALLER_CHAIN		0x7A7B0000UL

/* The most arguments a pipeline case passes. */
#define ARGUMENT_LIMIT		64

/* A machine function and its arena. */
struct frame_fixture {
	struct zc_arena arena;
	struct cg_func func;
};

/* The state of the small machine: the registers by hardware number, the link register, the condition and the memory. */
struct machine {
	uint32_t gpr[32];
	uint64_t fpr[32];
	uint32_t lr;
	int less;
	int greater;
	int equal;
	unsigned char *memory;
	uint32_t marker_r1;		/* r1 when the body's first instruction was reached */
	int marker_seen;
	int failed;
	unsigned calls;			/* the number of calls run */
	unsigned expected_words;	/* the integer arguments a call must be given, in the order of the ABI for words only */
	uint32_t expected[ARGUMENT_LIMIT];
	int bad_arguments;		/* a call saw arguments other than expected */
};

/* One function a run test builds and the frame it expects. */
struct run_case {
	const char *name;
	unsigned slot_count;
	uint64_t slot_size[CASE_SLOTS];
	unsigned slot_align[CASE_SLOTS];
	int reads_caller;		/* the function reads the parameter area its caller made, through the word at r1 */
	int has_call;
	uint64_t call_params;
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
	/* The opcodes the frame code reads or writes, and those the lowering of the pipeline cases makes. */
	switch (opcode) {
	case PPC_LI: return "LI";
	case PPC_LIS: return "LIS";
	case PPC_ADDI: return "ADDI";
	case PPC_ADDIS: return "ADDIS";
	case PPC_ADD: return "ADD";
	case PPC_SUBF: return "SUBF";
	case PPC_ORI: return "ORI";
	case PPC_RLWINM: return "RLWINM";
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
	case PPC_BC: return "BC";
	case PPC_CMPLI: return "CMPLI";
	case PPC_MFLR: return "MFLR";
	case PPC_MTLR: return "MTLR";
	case PPC_ALLOCA_ADDR: return "ALLOCA_ADDR";
	case PPC_SYNC: return "SYNC";
	case PPC_FMR: return "FMR";
	case PPC_FADD: return "FADD";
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
		if (operand->u.reg >= CG_VREG_BASE)
			zc_buf_printf(out, "v%u.%u", (unsigned)(operand->u.reg - CG_VREG_BASE), operand->size);
		else
			zc_buf_printf(out, "%%%s.%u", ppc_register_name(operand->u.reg, operand->size), operand->size);

		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "$%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "[s%ld%+ld].%u", (long)operand->u.mem.slot, (long)operand->u.mem.disp, operand->size);
		else if (operand->u.mem.base >= CG_VREG_BASE)
			zc_buf_printf(out, "[v%u%+ld].%u", (unsigned)(operand->u.mem.base - CG_VREG_BASE), (long)operand->u.mem.disp, operand->size);
		else
			zc_buf_printf(out, "[%%%s%+ld].%u", ppc_register_name(operand->u.mem.base, 4), (long)operand->u.mem.disp, operand->size);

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

/* Compares the printed function with the lines, ended by NULL. */
static void
compare_function(
	const char *name,
	const struct cg_func *func,
	const char *const *lines)
{
	struct zc_buf actual;
	struct zc_buf expected;
	size_t number;

	/* The text of the function and the text written by hand. */
	zc_buf_init(&actual);
	print_function(&actual, func);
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

/* Returns a register operand of a word. */
static struct cg_operand
rw(
	cg_reg reg)
{
	return cg_opd_reg(reg, 4);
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

/* Appends a direct call with a packed operand. */
static void
add_call(
	struct cg_block *block,
	int64_t packed)
{
	add(block, PPC_BL, cg_opd_sym(1, 0, CG_REF_CALL), imm(packed), cg_opd_none());
}

/* Lays out the frame of a fixture and compares the printed function with the lines, ended by NULL. */
static void
expect_frame(
	const char *name,
	struct frame_fixture *fx,
	const char *const *lines)
{
	p32_finish_frame(&fx->func);
	compare_function(name, &fx->func, lines);
}

/* A function that calls nothing, saves nothing and has no slot has no frame: its text is what it was. */
static void
test_no_frame(void)
{
	static const char *const expected[] = {
		"0: ADD %r3.4, %r3.4, %r4.4",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_ADD, rw(PPC_R3), rw(PPC_R3), rw(PPC_R4));
	add_return(block);
	expect_frame("no frame", &fx, expected);
	fixture_close(&fx);
}

/* A register that is not saved does not make a frame, even when an instruction names r0 or the displacement of an access has to be rewritten. */
static void
test_unsaved_registers(void)
{
	static const char *const expected[] = {
		"0: MR %r0.4, %r3.4",
		"0: LOAD %r3.4, [%r5-32768].4",
		"0: LOAD %r3.4, [%r5+32767].4",
		"0: ADDIS %r3.4, %r5.4, $1",
		"0: LOAD %r3.4, [%r3-32768].4",
		"0: ADDIS %r3.4, %r5.4, $-1",
		"0: LOAD %r3.4, [%r3+32767].4",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* The displacements at the edge of 16 bits are kept, and the ones one past it add the high half to the base first: 32768 is 1 * 65536 - 32768, and -32769 is -1 * 65536 + 32767. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_MR, rw(PPC_R0), rw(PPC_R3), cg_opd_none());
	add(block, PPC_LOAD, rw(PPC_R3), at(PPC_R5, -32768, 4), cg_opd_none());
	add(block, PPC_LOAD, rw(PPC_R3), at(PPC_R5, 32767, 4), cg_opd_none());
	add(block, PPC_LOAD, rw(PPC_R3), at(PPC_R5, 32768, 4), cg_opd_none());
	add(block, PPC_LOAD, rw(PPC_R3), at(PPC_R5, -32769, 4), cg_opd_none());
	add_return(block);
	expect_frame("unsaved registers", &fx, expected);
	fixture_close(&fx);
}

/* A leaf function with a slot has a frame of the 16-byte header area and the slot, and no link register save. */
static void
test_leaf_with_slot(void)
{
	static const char *const expected[] = {
		"0: STU [%r1-32].4, %r1.4",
		"0: LOAD %r3.4, [%r1+16].4",
		"0: ADDI %r1.4, %r1.4, $32",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_byte[] = {
		"0: STU [%r1-32].4, %r1.4",
		"0: LOAD %r3.4, [%r1+16].1",
		"0: ADDI %r1.4, %r1.4, $32",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_empty[] = {
		"0: LI %r3.4, $1",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/* The outgoing area is the 8-byte header rounded to 16, the slot of 16 sits above it and the frame is 32. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 16, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, rw(PPC_R3), slot_at(slot, 0, 4), cg_opd_none());
	add_return(block);
	expect_frame("leaf with slot", &fx, expected);
	fixture_close(&fx);

	/* A slot of one byte makes a frame; a slot of size zero (nothing in it) does not. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 1, 1);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, rw(PPC_R3), slot_at(slot, 0, 1), cg_opd_none());
	add_return(block);
	expect_frame("leaf with a byte", &fx, expected_byte);
	fixture_close(&fx);

	fixture_open(&fx);
	cg_slot_new(&fx.func, 0, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LI, rw(PPC_R3), imm(1), cg_opd_none());
	add_return(block);
	expect_frame("leaf with an empty slot", &fx, expected_empty);
	fixture_close(&fx);
}

/* A function that reads the word at r1 has a frame, because only the prologue puts the caller's stack pointer there. */
static void
test_reads_back_chain(void)
{
	static const char *const expected[] = {
		"0: STU [%r1-16].4, %r1.4",
		"0: LOAD %r11.4, [%r1+0].4",
		"0: LOAD %r3.4, [%r11+8].4",
		"0: ADDI %r1.4, %r1.4, $16",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, rw(PPC_R11), at(PPC_R1, 0, 4), cg_opd_none());
	add(block, PPC_LOAD, rw(PPC_R3), at(PPC_R11, 8, 4), cg_opd_none());
	add_return(block);
	expect_frame("reads the back chain", &fx, expected);
	fixture_close(&fx);
}

/* A function that calls reserves the header and saves the link register in its caller's frame. */
static void
test_call_frame(void)
{
	static const char *const expected[] = {
		"0: MFLR %r0.4",
		"0: STORE [%r1+4].4, %r0.4",
		"0: STU [%r1-16].4, %r1.4",
		"0: BL $sym1, $0",
		"0: ADDI %r1.4, %r1.4, $16",
		"0: LOAD %r0.4, [%r1+4].4",
		"0: MTLR %r0.4",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* A call with no arguments reserves nothing above the header, which is rounded to 16. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 0);
	add_return(block);
	expect_frame("call frame", &fx, expected);
	fixture_close(&fx);
}

/* Checks the size of the outgoing area: the header and the parameter area of the largest call, rounded up to 16. */
static void
test_outgoing_area(void)
{
	static const char *const expected_registers[] = {
		"0: MFLR %r0.4",
		"0: STORE [%r1+4].4, %r0.4",
		"0: STU [%r1-16].4, %r1.4",
		"0: BL $sym1, $3",
		"0: ADDI %r1.4, %r1.4, $16",
		"0: LOAD %r0.4, [%r1+4].4",
		"0: MTLR %r0.4",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_word[] = {
		"0: MFLR %r0.4",
		"0: STORE [%r1+4].4, %r0.4",
		"0: STU [%r1-32].4, %r1.4",
		"0: BL $sym1, $3075",
		"0: ADDI %r1.4, %r1.4, $32",
		"0: LOAD %r0.4, [%r1+4].4",
		"0: MTLR %r0.4",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_largest[] = {
		"0: MFLR %r0.4",
		"0: STORE [%r1+4].4, %r0.4",
		"0: STU [%r1-208].4, %r1.4",
		"0: BL $sym1, $51203",
		"0: BL $sym1, $16386",
		"0: BCTRL $18434",
		"0: ADDI %r1.4, %r1.4, $208",
		"0: LOAD %r0.4, [%r1+4].4",
		"0: MTLR %r0.4",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_growing[] = {
		"0: MFLR %r0.4",
		"0: STORE [%r1+4].4, %r0.4",
		"0: STU [%r1-112].4, %r1.4",
		"0: BL $sym1, $16386",
		"0: BL $sym1, $26626",
		"0: ADDI %r1.4, %r1.4, $112",
		"0: LOAD %r0.4, [%r1+4].4",
		"0: MTLR %r0.4",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_indirect[] = {
		"0: MFLR %r0.4",
		"0: STORE [%r1+4].4, %r0.4",
		"0: STU [%r1-80].4, %r1.4",
		"0: BCTRL $18434",
		"0: ADDI %r1.4, %r1.4, $80",
		"0: LOAD %r0.4, [%r1+4].4",
		"0: MTLR %r0.4",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* A call whose packed operand names three argument registers but no size (as the calls of memcpy and memset do): 8 rounded to 16. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 3);
	add_return(block);
	expect_frame("outgoing registers only", &fx, expected_registers);
	fixture_close(&fx);

	/* A call with one stack word: 8 + 4 = 12, rounded up to 16 would be 16, but the area starts after the header: 8 + 8 = 16, 8 + 12 = 20 rounds to 32. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 3 + (12 << 8));
	add_return(block);
	expect_frame("outgoing one word", &fx, expected_word);
	fixture_close(&fx);

	/* Of three calls the largest area counts: 3 + (200 << 8) = 51203 has 200 bytes, so 8 + 200 = 208 exactly. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 3 + (200 << 8));
	add_call(block, 2 + (64 << 8));
	add(block, PPC_BCTRL, imm(2 + (72 << 8)), cg_opd_none(), cg_opd_none());
	add_return(block);
	expect_frame("outgoing largest", &fx, expected_largest);
	fixture_close(&fx);

	/* A call with a larger area after a smaller one: 8 + 104 = 112 exactly. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 2 + (64 << 8));
	add_call(block, 2 + (104 << 8));
	add_return(block);
	expect_frame("outgoing growing", &fx, expected_growing);
	fixture_close(&fx);

	/* An indirect call with a 72-byte area: 8 + 72 = 80. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_BCTRL, imm(2 + (72 << 8)), cg_opd_none(), cg_opd_none());
	add_return(block);
	expect_frame("outgoing indirect", &fx, expected_indirect);
	fixture_close(&fx);
}

/* Checks the saves of the callee-saved registers: the registers the allocation used, floating ones then general ones, and none of the others. */
static void
test_callee_saved(void)
{
	static const char *const expected[] = {
		"0: MFLR %r0.4",
		"0: STORE [%r1+4].4, %r0.4",
		"0: STU [%r1-48].4, %r1.4",
		"0: STFD [%r1+16].8, %f14.8",
		"0: STFD [%r1+24].8, %f31.8",
		"0: STORE [%r1+32].4, %r14.4",
		"0: STORE [%r1+36].4, %r20.4",
		"0: BL $sym1, $0",
		"0: LFD %f14.8, [%r1+16].8",
		"0: LFD %f31.8, [%r1+24].8",
		"0: LOAD %r14.4, [%r1+32].4",
		"0: LOAD %r20.4, [%r1+36].4",
		"0: ADDI %r1.4, %r1.4, $48",
		"0: LOAD %r0.4, [%r1+4].4",
		"0: MTLR %r0.4",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_named[] = {
		"0: STU [%r1-32].4, %r1.4",
		"0: STORE [%r1+16].4, %r15.4",
		"0: STORE [%r1+20].4, %r16.4",
		"0: MR %r15.4, %r3.4",
		"0: LOAD %r4.4, [%r16+8].4",
		"0: LOAD %r15.4, [%r1+16].4",
		"0: LOAD %r16.4, [%r1+20].4",
		"0: ADDI %r1.4, %r1.4, $32",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_index[] = {
		"0: STU [%r1-32].4, %r1.4",
		"0: STFD [%r1+16].8, %f31.8",
		"0: STORE [%r1+24].4, %r17.4",
		"0: LOAD %r4.4, [%r5+0].4",
		"0: FMR %f31.8, %f1.8",
		"0: LFD %f31.8, [%r1+16].8",
		"0: LOAD %r17.4, [%r1+24].4",
		"0: ADDI %r1.4, %r1.4, $32",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* The allocation used r14, r20, f14 and f31 (and r5 and f2, which belong to the caller and are not saved): the saves are at 16, 24, 32 and 36, the end is 40, so the frame is 48. */
	fixture_open(&fx);
	fx.func.used_callee_saved = ((uint64_t)1 << PPC_R14) | ((uint64_t)1 << PPC_R20) | ((uint64_t)1 << PPC_F14) | ((uint64_t)1 << PPC_F31) | ((uint64_t)1 << PPC_R5) | ((uint64_t)1 << PPC_F2);
	block = cg_block_at(&fx.func, 0);
	add_call(block, 0);
	add_return(block);
	expect_frame("callee saved", &fx, expected);
	fixture_close(&fx);

	/* Registers the instructions name are saved even when the allocation did not record them: r15 as a register, r16 as a base; the end is 24, so the frame is 32. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_MR, rw(PPC_R15), rw(PPC_R3), cg_opd_none());
	add(block, PPC_LOAD, rw(PPC_R4), at(PPC_R16, 8, 4), cg_opd_none());
	add_return(block);
	expect_frame("named registers", &fx, expected_named);
	fixture_close(&fx);

	/* The index of an address and the last floating register count too: r17 as an index, f31 as a value; f31 at 16, r17 at 24, the end 28, so the frame is 32. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, rw(PPC_R4), cg_opd_mem(PPC_R5, PPC_R17, 1, 0, 4), cg_opd_none());
	add(block, PPC_FMR, rs(PPC_F31, 8), rs(PPC_F1, 8), cg_opd_none());
	add_return(block);
	expect_frame("named index and f31", &fx, expected_index);
	fixture_close(&fx);
}

/* Checks the spill code of both classes and a frame that holds their slots; the scratch registers are caller-saved, so none is saved. */
static void
test_spill(void)
{
	static const char *const expected_spill[] = {
		"0: STORE [s0+0].4, %r3.4",
		"0: LOAD %r4.4, [s0+0].4",
		"0: LFD %f1.8, [s1+0].8",
		"0: STFD [s1+0].8, %f2.8",
		NULL
	};
	static const char *const expected_frame[] = {
		"0: STU [%r1-32].4, %r1.4",
		"0: STORE [%r1+24].4, %r3.4",
		"0: LOAD %r4.4, [%r1+24].4",
		"0: LFD %f1.8, [%r1+16].8",
		"0: STFD [%r1+16].8, %f2.8",
		"0: ADDI %r1.4, %r1.4, $32",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t general;
	uint32_t floating;

	/* The four forms of the spill code, before any frame layout: the slot is still a slot. */
	fixture_open(&fx);
	general = cg_slot_new(&fx.func, 4, 4);
	floating = cg_slot_new(&fx.func, 8, 8);
	cg_slot_at(&fx.func, general)->is_spill = 1;
	cg_slot_at(&fx.func, floating)->is_spill = 1;
	block = cg_block_at(&fx.func, 0);
	p32_spill_code(&fx.func, &block->insts, PPC_R3, PPC_CLASS_GPR, (int32_t)general, 0);
	p32_spill_code(&fx.func, &block->insts, PPC_R4, PPC_CLASS_GPR, (int32_t)general, 1);
	p32_spill_code(&fx.func, &block->insts, PPC_F1, PPC_CLASS_FPR, (int32_t)floating, 1);
	p32_spill_code(&fx.func, &block->insts, PPC_F2, PPC_CLASS_FPR, (int32_t)floating, 0);
	compare_function("spill code", &fx.func, expected_spill);

	/* The frame: the outgoing area of 16, the doubleword slot at 16, the word slot at 24, the end 28, rounded to 32. */
	add_return(block);
	expect_frame("spill frame", &fx, expected_frame);
	fixture_close(&fx);
}

/* Checks that the slots are placed from the largest alignment down, each at its alignment, and the frame is rounded to 16. */
static void
test_slot_layout(void)
{
	static const char *const expected[] = {
		"0: STU [%r1-48].4, %r1.4",
		"0: STORE [%r1+44].1, %r3.4",
		"0: STORE [%r1+40].4, %r3.4",
		"0: STORE [%r1+32].4, %r3.4",
		"0: STORE [%r1+24].4, %r3.4",
		"0: STORE [%r1+47].1, %r3.4",
		"0: ADDI %r1.4, %r1.4, $48",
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

	/* Sizes and alignments (1, 1), (4, 4), (8, 8), (16, 16), (3, 1) from 16: s3 at 16, s2 at 32, s1 at 40, s0 at 44, s4 at 45, so the end is 48. */
	fixture_open(&fx);
	slot0 = cg_slot_new(&fx.func, 1, 1);
	slot1 = cg_slot_new(&fx.func, 4, 4);
	slot2 = cg_slot_new(&fx.func, 8, 8);
	slot3 = cg_slot_new(&fx.func, 16, 16);
	slot4 = cg_slot_new(&fx.func, 3, 1);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_STORE, slot_at(slot0, 0, 1), rw(PPC_R3), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot1, 0, 4), rw(PPC_R3), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot2, 0, 4), rw(PPC_R3), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot3, 8, 4), rw(PPC_R3), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot4, 2, 1), rw(PPC_R3), cg_opd_none());
	add_return(block);
	expect_frame("slot layout", &fx, expected);
	fixture_close(&fx);
}

/* Checks the function that moves r1: r31 is saved like any callee-saved register, set to r1 after the saves, the slots are addressed from it, and r31 is restored last. */
static void
test_frame_pointer(void)
{
	static const char *const expected[] = {
		"0: MFLR %r0.4",
		"0: STORE [%r1+4].4, %r0.4",
		"0: STU [%r1-96].4, %r1.4",
		"0: STORE [%r1+80].4, %r14.4",
		"0: STORE [%r1+84].4, %r31.4",
		"0: MR %r31.4, %r1.4",
		"0: BL $sym1, $16386",
		"0: ALLOCA_ADDR %r6.4, $80",
		"0: STORE [%r31+88].4, %r3.4",
		"0: LOAD %r14.4, [%r31+80].4",
		"0: ADDI %r1.4, %r31.4, $96",
		"0: LOAD %r31.4, [%r31+84].4",
		"0: LOAD %r0.4, [%r1+4].4",
		"0: MTLR %r0.4",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_leaf[] = {
		"0: STU [%r1-32].4, %r1.4",
		"0: STORE [%r1+16].4, %r31.4",
		"0: MR %r31.4, %r1.4",
		"0: ALLOCA_ADDR %r3.4, $16",
		"0: ADDI %r1.4, %r31.4, $32",
		"0: LOAD %r31.4, [%r31+16].4",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/* A call with a 64-byte area (80 with the header), r14 and r31 saved after it at 80 and 84, a slot of 8 above them at 88: the end 96 is the frame. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 8, 8);
	fx.func.needs_frame_pointer = 1;
	fx.func.used_callee_saved = (uint64_t)1 << PPC_R14;
	block = cg_block_at(&fx.func, 0);
	add_call(block, 2 + (64 << 8));
	add(block, PPC_ALLOCA_ADDR, rw(PPC_R6), cg_opd_none(), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot, 0, 4), rw(PPC_R3), cg_opd_none());
	add_return(block);
	expect_frame("frame pointer", &fx, expected);
	fixture_close(&fx);

	/* An instruction that takes the block of an allocation is enough, without the function's flag: the frame is the same as the leaf below. */
	fixture_open(&fx);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_ALLOCA_ADDR, rw(PPC_R3), cg_opd_none(), cg_opd_none());
	add_return(block);
	expect_frame("allocation without the flag", &fx, expected_leaf);
	fixture_close(&fx);

	/* A leaf with a dynamic allocation: only r31 is saved, there is no link register save, and the allocation starts above the 16-byte header area. */
	fixture_open(&fx);
	fx.func.needs_frame_pointer = 1;
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_ALLOCA_ADDR, rw(PPC_R3), cg_opd_none(), cg_opd_none());
	add_return(block);
	expect_frame("frame pointer leaf", &fx, expected_leaf);
	fixture_close(&fx);
}

/* Checks that every return gets an epilogue, including a return that is the first instruction of its block, and the prologue goes at the top of the entry block. */
static void
test_several_returns(void)
{
	static const char *const expected[] = {
		"0: STU [%r1-32].4, %r1.4",
		"0: LI %r3.4, $1",
		"0: B b2",
		"1: LI %r3.4, $2",
		"1: ADDI %r1.4, %r1.4, $32",
		"1: BLR $1",
		"2: ADDI %r1.4, %r1.4, $32",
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
	add(block, PPC_LI, rw(PPC_R3), imm(1), cg_opd_none());
	add(block, PPC_B, cg_opd_block(2), cg_opd_none(), cg_opd_none());
	block = cg_block_at(&fx.func, 1);
	add(block, PPC_LI, rw(PPC_R3), imm(2), cg_opd_none());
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
		"0: STU [%r1-32752].4, %r1.4",
		"0: STORE [%r1+16].4, %r3.4",
		"0: STORE [%r1+32748].4, %r4.4",
		"0: ADDI %r1.4, %r1.4, $32752",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_first_large[] = {
		"0: MR %r12.4, %r1.4",
		"0: LIS %r11.4, $0",
		"0: ORI %r11.4, %r11.4, $32768",
		"0: SUBF %r1.4, %r11.4, %r1.4",
		"0: STORE [%r1+0].4, %r12.4",
		"0: STORE [%r1+16].4, %r3.4",
		"0: ADDIS %r1.4, %r1.4, $1",
		"0: ADDI %r1.4, %r1.4, $-32768",
		"0: BLR $1",
		NULL
	};
	static const char *const expected_far_slot[] = {
		"0: MR %r12.4, %r1.4",
		"0: LIS %r11.4, $1",
		"0: ORI %r11.4, %r11.4, $4496",
		"0: SUBF %r1.4, %r11.4, %r1.4",
		"0: STORE [%r1+0].4, %r12.4",
		"0: ADDIS %r3.4, %r1.4, $1",
		"0: LOAD %r3.4, [%r3+4478].4",
		"0: ADDIS %r11.4, %r1.4, $1",
		"0: STORE [%r11+4478].4, %r5.4",
		"0: ADDIS %r12.4, %r1.4, $1",
		"0: STORE [%r12+4478].4, %r11.4",
		"0: ADDIS %r11.4, %r1.4, $1",
		"0: LFD %f1.8, [%r11+4480].8",
		"0: ADDIS %r5.4, %r1.4, $1",
		"0: ADDI %r5.4, %r5.4, $4478",
		"0: ADDI %r6.4, %r1.4, $16",
		"0: ADDIS %r1.4, %r1.4, $1",
		"0: ADDI %r1.4, %r1.4, $4496",
		"0: BLR $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot0;
	uint32_t slot1;

	/* One slot of 32736 bytes after the 16-byte outgoing area: the frame is exactly 32752, the most one store-with-update takes. */
	fixture_open(&fx);
	slot0 = cg_slot_new(&fx.func, 32736, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_STORE, slot_at(slot0, 0, 4), rw(PPC_R3), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot0, 32732, 4), rw(PPC_R4), cg_opd_none());
	add_return(block);
	expect_frame("frame 32752", &fx, expected_largest_small);
	fixture_close(&fx);

	/* One slot of 32752: the frame is 32768, one step more, so it is made with r11 and the back chain is written by hand. */
	fixture_open(&fx);
	slot0 = cg_slot_new(&fx.func, 32752, 8);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_STORE, slot_at(slot0, 0, 4), rw(PPC_R3), cg_opd_none());
	add_return(block);
	expect_frame("frame 32768", &fx, expected_first_large);
	fixture_close(&fx);

	/* A slot of 8 at 16 and one of 70000 bytes at 24 end at 70024, so the frame is 70032 = 65536 + 4496; accesses past the 16 bits of a displacement add the high half first (70014 = 65536 + 4478). */
	fixture_open(&fx);
	slot0 = cg_slot_new(&fx.func, 8, 8);
	slot1 = cg_slot_new(&fx.func, 70000, 1);
	block = cg_block_at(&fx.func, 0);
	add(block, PPC_LOAD, rw(PPC_R3), slot_at(slot1, 69990, 4), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot1, 69990, 4), rw(PPC_R5), cg_opd_none());
	add(block, PPC_STORE, slot_at(slot1, 69990, 4), rw(PPC_R11), cg_opd_none());
	add(block, PPC_LFD, rs(PPC_F1, 8), slot_at(slot1, 69992, 8), cg_opd_none());
	add(block, PPC_ADDI, rw(PPC_R5), slot_at(slot1, 69990, 4), cg_opd_none());
	add(block, PPC_ADDI, rw(PPC_R6), slot_at(slot0, 0, 4), cg_opd_none());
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

/* Reads a big endian value of size bytes at an address, or records a failure when it is outside the memory or not aligned to its size. */
static uint64_t
machine_read(
	struct machine *m,
	uint64_t address,
	unsigned size)
{
	uint64_t value;
	unsigned number;

	/* An address outside the memory, or one that an access of this size does not have, is a failure of the frame code. */
	if (address + size > MEMORY_SIZE || (address % size) != 0) {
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

/* Writes a big endian value of size bytes at an address, or records a failure when it is outside the memory or not aligned to its size. */
static void
machine_write(
	struct machine *m,
	uint64_t address,
	unsigned size,
	uint64_t value)
{
	unsigned number;

	/* An address outside the memory, or one that an access of this size does not have, is a failure of the frame code. */
	if (address + size > MEMORY_SIZE || (address % size) != 0) {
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
 * The displacement must fit 16 signed bits and the base is not r0 (which a base field reads as zero).
 */
static uint32_t
machine_address(
	struct machine *m,
	const struct cg_operand *operand)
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

	/* Succeeded: the address. */
	return m->gpr[hardware(operand->u.mem.base)] + (uint32_t)displacement;
}

/* Sets the less, greater and equal bits of the condition register from two values. */
static void
machine_compare(
	struct machine *m,
	int64_t left,
	int64_t right)
{
	m->less = left < right;
	m->greater = left > right;
	m->equal = left == right;
}

/* Tells whether a condition holds of the bits of the condition register. */
static int
machine_condition(
	const struct machine *m,
	int64_t condition)
{
	switch (condition) {
	case PPC_CC_LT: return m->less;
	case PPC_CC_GE: return !m->less;
	case PPC_CC_GT: return m->greater;
	case PPC_CC_LE: return !m->greater;
	case PPC_CC_EQ: return m->equal;
	case PPC_CC_NE: return !m->equal;
	default: return 0;
	}
}

/*
 * Runs a function of one or more blocks up to its return.
 *
 * A call is run as a callee would leave things: the registers of the caller's share are garbage, the link
 * register is garbage, and the words from the link register save word to the end of the parameter area it was
 * given are written over.  A call also checks the integer arguments it is given against the expected ones,
 * and returns CALL_RESULT in r3.  The first SYNC is the mark of the end of the prologue: the stack pointer
 * there is recorded.
 */
static void
machine_run(
	struct machine *m,
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_operand *op;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned steps;
	unsigned number;
	unsigned shift;
	unsigned mask_begin;
	unsigned mask_end;
	uint32_t value;
	uint32_t mask;
	uint32_t address;
	uint64_t packed;
	uint64_t area;
	double left;
	double right;
	double sum;

	block_number = 0;
	inst_number = 0;
	steps = 0;

	/* Executes the instructions in order until the return. */
	while (!m->failed) {
		steps++;
		if (steps > STEP_LIMIT) {
			m->failed = 1;
			break;
		}

		block = cg_block_at(func, block_number);
		if (inst_number >= cg_inst_count(block)) {
			m->failed = 1;
			break;
		}

		inst = cg_inst_at(block, inst_number);
		op = inst->op;
		inst_number++;

		switch (inst->opcode) {
		case PPC_LI:
			m->gpr[hardware(op[0].u.reg)] = (uint32_t)op[1].u.imm;
			break;

		case PPC_LIS:
			m->gpr[hardware(op[0].u.reg)] = (uint32_t)(op[1].u.imm * 65536);
			break;

		case PPC_ORI:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] | (uint32_t)op[2].u.imm;
			break;

		case PPC_ADDI:
			if (inst->operand_count != 3 || op[1].kind != CG_OPD_REG || op[1].u.reg == PPC_R0 || op[2].u.imm < -32768 || op[2].u.imm > 32767) {
				m->failed = 1;
				break;
			}

			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] + (uint32_t)op[2].u.imm;
			break;

		case PPC_ADDIS:
			if (inst->operand_count != 3 || op[1].kind != CG_OPD_REG || op[1].u.reg == PPC_R0 || op[2].u.imm < -32768 || op[2].u.imm > 32767) {
				m->failed = 1;
				break;
			}

			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] + (uint32_t)(op[2].u.imm * 65536);
			break;

		case PPC_ADD:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] + m->gpr[hardware(op[2].u.reg)];
			break;

		case PPC_SUBF:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[2].u.reg)] - m->gpr[hardware(op[1].u.reg)];
			break;

		case PPC_MR:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)];
			break;

		case PPC_RLWINM:
			/* Rotates left and keeps the bits from mb to me, counted from the most significant. */
			shift = (unsigned)op[2].u.imm;
			mask_begin = (unsigned)(op[3].u.imm >> 8);
			mask_end = (unsigned)(op[3].u.imm & 31);
			value = m->gpr[hardware(op[1].u.reg)];
			if (shift != 0)
				value = (value << shift) | (value >> (32 - shift));

			mask = 0;
			for (number = mask_begin;
			     number <= mask_end;
			     number++)
				mask |= (uint32_t)0x80000000UL >> number;

			m->gpr[hardware(op[0].u.reg)] = value & mask;
			break;

		case PPC_CMPLI:
			machine_compare(m, (int64_t)m->gpr[hardware(op[0].u.reg)], op[1].u.imm);
			break;

		case PPC_BC:
			if (machine_condition(m, op[1].u.imm)) {
				block_number = op[2].u.block;
				inst_number = 0;
			}

			break;

		case PPC_B:
			block_number = op[0].u.block;
			inst_number = 0;
			break;

		case PPC_FMR:
			m->fpr[op[0].u.reg - PPC_F0] = m->fpr[op[1].u.reg - PPC_F0];
			break;

		case PPC_FADD:
			memcpy(&left, &m->fpr[op[1].u.reg - PPC_F0], sizeof(left));
			memcpy(&right, &m->fpr[op[2].u.reg - PPC_F0], sizeof(right));
			sum = left + right;
			memcpy(&m->fpr[op[0].u.reg - PPC_F0], &sum, sizeof(sum));
			break;

		case PPC_MFLR:
			m->gpr[hardware(op[0].u.reg)] = m->lr;
			break;

		case PPC_MTLR:
			m->lr = m->gpr[hardware(op[0].u.reg)];
			break;

		case PPC_LOAD:
			address = machine_address(m, &op[1]);
			m->gpr[hardware(op[0].u.reg)] = (uint32_t)machine_read(m, address, op[1].size);
			break;

		case PPC_STORE:
			address = machine_address(m, &op[0]);
			machine_write(m, address, op[0].size, m->gpr[hardware(op[1].u.reg)]);
			break;

		case PPC_STU:
			address = machine_address(m, &op[0]);
			machine_write(m, address, op[0].size, m->gpr[hardware(op[1].u.reg)]);
			m->gpr[hardware(op[0].u.mem.base)] = address;
			break;

		case PPC_LFD:
			address = machine_address(m, &op[1]);
			m->fpr[op[0].u.reg - PPC_F0] = machine_read(m, address, 8);
			break;

		case PPC_STFD:
			address = machine_address(m, &op[0]);
			machine_write(m, address, 8, m->fpr[op[1].u.reg - PPC_F0]);
			break;

		case PPC_ALLOCA_ADDR:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[1] + (uint32_t)op[1].u.imm;
			break;

		case PPC_SYNC:
			if (!m->marker_seen) {
				m->marker_seen = 1;
				m->marker_r1 = m->gpr[1];
			}

			break;

		case PPC_BL:
			/* The arguments the call was given, when the case says which they are. */
			packed = (uint64_t)op[1].u.imm;
			for (number = 0;
			     number < m->expected_words;
			     number++) {
				if (number < 8)
					value = m->gpr[3 + number];
				else
					value = (uint32_t)machine_read(m, (uint64_t)m->gpr[1] + 8 + 4 * (number - 8), 4);

				if (value != m->expected[number])
					m->bad_arguments = 1;
			}

			/* The callee writes its link register save word and its parameter area, and leaves garbage in the registers it may. */
			area = packed >> 8;
			for (number = 4;
			     number < 8 + area;
			     number++) {
				if ((uint64_t)m->gpr[1] + number < MEMORY_SIZE)
					m->memory[m->gpr[1] + number] = 0xEE;
			}

			for (number = 3; number <= 12; number++)
				m->gpr[number] = 0xBAD0BAD0UL + number;

			for (number = 0; number <= 13; number++)
				m->fpr[number] = ((uint64_t)0xBAD0BAD0UL << 32 | 0xBAD0BAD0UL) + number;

			m->gpr[0] = 0xBAD0BAD0UL;
			m->gpr[3] = (uint32_t)CALL_RESULT;
			m->lr = 0xBADBAD01UL;
			m->calls++;
			break;

		case PPC_BLR:
			return;

		default:
			m->failed = 1;
			break;
		}
	}
}

/* Starts a machine in the state a caller leaves: distinct values in every register, a pattern in all of memory, the stack pointer at a 16-byte multiple and a word at it. */
static int
machine_start(
	struct machine *m,
	unsigned char **initial)
{
	uint64_t address;
	unsigned number;

	memset(m, 0, sizeof(*m));
	m->memory = malloc(MEMORY_SIZE);
	*initial = malloc(MEMORY_SIZE);
	CHECK(m->memory != NULL && *initial != NULL);
	if (m->memory == NULL || *initial == NULL) {
		free(m->memory);
		free(*initial);
		return -1;
	}

	for (address = 0;
	     address < MEMORY_SIZE;
	     address++)
		m->memory[address] = pattern_byte((unsigned long)address);

	for (number = 0;
	     number < 32;
	     number++) {
		m->gpr[number] = 0x11110000UL + number * 0x101UL;
		m->fpr[number] = ((uint64_t)0x22220000UL << 32) + number * 0x303UL;
	}

	m->gpr[1] = (uint32_t)CALLER_STACK;
	m->lr = 0x0A0B0C0DUL;
	machine_write(m, CALLER_STACK, 4, CALLER_CHAIN);
	memcpy(*initial, m->memory, MEMORY_SIZE);
	return 0;
}

/* Checks that the machine is as a returning function must leave it: the stack pointer, the link register, the callee-saved registers and the caller's memory except its link register save word. */
static void
check_restored(
	const char *name,
	const struct machine *m,
	const unsigned char *initial,
	const struct machine *start)
{
	uint64_t address;
	unsigned number;

	CHECK_U64(m->gpr[1], CALLER_STACK);
	CHECK_U64(m->lr, start->lr);
	for (number = 14;
	     number <= 31;
	     number++) {
		CHECK_U64(m->gpr[number], start->gpr[number]);
		CHECK_U64(m->fpr[number], start->fpr[number]);
	}

	for (address = CALLER_STACK;
	     address < CALLER_STACK + CALLER_AREA;
	     address++) {
		if (address >= CALLER_STACK + 4 && address < CALLER_STACK + 8)
			continue;

		if (m->memory[address] != initial[address]) {
			CHECK(m->memory[address] == initial[address]);
			printf("  in case %s: the byte at caller stack + %lu changed\n", name, (unsigned long)(address - CALLER_STACK));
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
	uint32_t slots[CASE_SLOTS];
	unsigned number;
	unsigned access;
	uint64_t end;

	block = cg_block_at(&fx->func, 0);
	for (number = 0;
	     number < run->slot_count;
	     number++)
		slots[number] = cg_slot_new(&fx->func, run->slot_size[number], run->slot_align[number]);

	/* The mark, which the machine reads the stack pointer at. */
	add(block, PPC_SYNC, cg_opd_none(), cg_opd_none(), cg_opd_none());

	/* A dynamic allocation moves r1 down by 64, keeping the back chain, as the lowering does, and writes a pattern over its block. */
	if (run->has_alloca) {
		fx->func.needs_frame_pointer = 1;
		add(block, PPC_LI, rw(PPC_R6), imm(64), cg_opd_none());
		add(block, PPC_LOAD, rw(PPC_R7), at(PPC_R1, 0, 4), cg_opd_none());
		add(block, PPC_SUBF, rw(PPC_R1), rw(PPC_R6), rw(PPC_R1));
		add(block, PPC_STORE, at(PPC_R1, 0, 4), rw(PPC_R7), cg_opd_none());
		add(block, PPC_ALLOCA_ADDR, rw(PPC_R8), cg_opd_none(), cg_opd_none());
		add(block, PPC_LIS, rw(PPC_R9), imm(0x7777), cg_opd_none());
		add(block, PPC_ORI, rw(PPC_R9), rw(PPC_R9), imm(0x7777));
		add(block, PPC_STORE, at(PPC_R8, 0, 4), rw(PPC_R9), cg_opd_none());
		add(block, PPC_STORE, at(PPC_R8, 60, 4), rw(PPC_R9), cg_opd_none());
	}

	/* The registers the body uses, written with garbage. */
	for (number = 0;
	     number < run->saved_count;
	     number++) {
		fx->func.used_callee_saved |= (uint64_t)1 << run->saved[number];
		if (run->saved[number] >= PPC_F0)
			add(block, PPC_FMR, rs(run->saved[number], 8), rs(PPC_F1, 8), cg_opd_none());
		else
			add(block, PPC_LI, rw(run->saved[number]), imm(0x7777), cg_opd_none());
	}

	/* Every slot is written at its start and at its end, with an access the slot's alignment allows. */
	add(block, PPC_LI, rw(PPC_R3), imm(0x5A5A), cg_opd_none());
	for (number = 0;
	     number < run->slot_count;
	     number++) {
		access = run->slot_align[number];
		if (access > 4)
			access = 4;

		add(block, PPC_STORE, slot_at(slots[number], 0, access), rw(PPC_R3), cg_opd_none());
		end = (run->slot_size[number] - access) / access * access;
		add(block, PPC_STORE, slot_at(slots[number], (int64_t)end, access), rw(PPC_R3), cg_opd_none());
	}

	/* The call writes over the outgoing area. */
	if (run->has_call)
		add_call(block, (int64_t)(2 + (run->call_params << 8)));

	/* After the call the block of the allocation and the first slot are read back. */
	if (run->has_alloca) {
		add(block, PPC_ALLOCA_ADDR, rw(PPC_R10), cg_opd_none(), cg_opd_none());
		add(block, PPC_LOAD, rw(PPC_R11), at(PPC_R10, 0, 4), cg_opd_none());
		add(block, PPC_LOAD, rw(PPC_R12), at(PPC_R10, 60, 4), cg_opd_none());
	}

	access = run->slot_align[0];
	if (access > 4)
		access = 4;

	add(block, PPC_LOAD, rw(PPC_R6), slot_at(slots[0], 0, access), cg_opd_none());

	/* The word of the caller's area after the first is read through the word at r1, and kept in r4 to the return. */
	if (run->reads_caller) {
		add(block, PPC_LOAD, rw(PPC_R5), at(PPC_R1, 0, 4), cg_opd_none());
		add(block, PPC_LOAD, rw(PPC_R4), at(PPC_R5, 12, 4), cg_opd_none());
	}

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
	struct machine start;
	unsigned char *initial;
	uint32_t expected_area;
	uint32_t expected_slot;
	unsigned access;
	unsigned number;
	unsigned long failures_before;

	/* The function, with its frame laid out. */
	fixture_open(&fx);
	build_run_case(&fx, run);
	p32_finish_frame(&fx.func);

	if (machine_start(&m, &initial) != 0) {
		fixture_close(&fx);
		return;
	}

	start = m;
	failures_before = check_failures;

	/* Runs the whole function. */
	machine_run(&m, &fx.func);
	CHECK_I64(m.failed, 0);
	CHECK_I64(m.marker_seen, 1);

	/* The frame has the size the layout rules give and a multiple of 16; the back chain of the caller is at the new stack pointer unless a dynamic allocation put calls and a block over it (the frame is given back from r31, not through it). */
	CHECK_U64(CALLER_STACK - m.marker_r1, run->expected_size);
	CHECK_U64(m.marker_r1 & 15U, 0);
	if (run->expected_size != 0 && !run->has_alloca)
		CHECK_U64(machine_read(&m, m.marker_r1, 4), CALLER_STACK);

	check_restored(run->name, &m, initial, &start);

	/* The word of the caller's area that was read is the one at 8 + 4 above the caller's stack pointer. */
	if (run->reads_caller) {
		expected_area = 0;
		for (number = 0;
		     number < 4;
		     number++)
			expected_area = (expected_area << 8) | (uint32_t)initial[CALLER_STACK + 12 + number];

		CHECK_U64(m.gpr[4], expected_area);
	}

	/* The block of the allocation holds what was written, so that nothing the call or the slots wrote reached it, and the first slot holds what was written there. */
	if (run->has_alloca) {
		CHECK_U64(m.gpr[11], 0x77777777UL);
		CHECK_U64(m.gpr[12], 0x77777777UL);
	}

	access = run->slot_align[0];
	if (access > 4)
		access = 4;

	expected_slot = 0x5A5AU;
	if (access == 1)
		expected_slot &= 0xFFU;

	if (access == 2)
		expected_slot &= 0xFFFFU;

	CHECK_U64(m.gpr[6], expected_slot);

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
		{ "leaf", 2, { 16, 8, 0, 0 }, { 8, 8, 0, 0 }, 1, 0, 0, 0, { 0, 0, 0, 0, 0, 0 }, 0, 48 },
		{ "calls and saves", 3, { 8, 4, 16, 0 }, { 8, 4, 16, 0 }, 1, 1, 64, 0, { PPC_R14, PPC_R20, PPC_F14, PPC_F31, 0, 0 }, 4, 144 },
		{ "frame pointer", 2, { 8, 24, 0, 0 }, { 8, 8, 0, 0 }, 1, 1, 72, 1, { PPC_R15, PPC_F20, 0, 0, 0, 0 }, 2, 128 },
		{ "frame pointer without calls", 1, { 40, 0, 0, 0 }, { 16, 0, 0, 0 }, 1, 0, 0, 1, { PPC_R14, 0, 0, 0, 0, 0 }, 1, 80 },
		{ "32752", 1, { 32736, 0, 0, 0 }, { 8, 0, 0, 0 }, 1, 0, 0, 0, { 0, 0, 0, 0, 0, 0 }, 0, 32752 },
		{ "32768", 1, { 32752, 0, 0, 0 }, { 8, 0, 0, 0 }, 1, 0, 0, 0, { 0, 0, 0, 0, 0, 0 }, 0, 32768 },
		{ "32832 with a call", 1, { 32752, 0, 0, 0 }, { 8, 0, 0, 0 }, 1, 1, 64, 0, { 0, 0, 0, 0, 0, 0 }, 0, 32832 },
		{ "70112", 2, { 8, 70000, 0, 0 }, { 8, 1, 0, 0 }, 1, 1, 64, 0, { PPC_R14, PPC_R31, PPC_F14, 0, 0, 0 }, 3, 70112 },
		{ "large with frame pointer", 2, { 8, 70000, 0, 0 }, { 8, 1, 0, 0 }, 1, 1, 64, 1, { PPC_R14, PPC_F31, 0, 0, 0, 0 }, 2, 70112 }
	};
	unsigned number;

	/* Every case is run from the state a caller leaves. */
	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++)
		run_case(&cases[number]);
}

/* One IR function taken through the lowering, the allocation and the frame layout. */
struct pipeline {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	FILE *log;
	int lowered;
};

/* Copies the diagnostics of a pipeline to the output, so that a failure says why. */
static void
show_log(
	FILE *log)
{
	char line[512];

	/* The log is read from its start. */
	fflush(log);
	rewind(log);
	while (fgets(line, (int)sizeof(line), log) != NULL)
		printf("  log: %s", line);
}

/* Parses the IR text and lowers the function f of it as the code generator would, up to the allocation when allocate is 0, to the frame when it is 1: 0, or -1. */
static int
pipeline_open(
	struct pipeline *p,
	const char *text,
	int allocate)
{
	const struct ir_func *ir;
	uint32_t symbol;
	int status;

	memset(p, 0, sizeof(*p));
	p->log = tmpfile();
	zc_diag_init(&p->diag, "test_p32_frame", p->log);
	zc_arena_init(&p->arena, 0);
	ir_module_init(&p->module, &zc_target_ppc32, &p->diag);

	/* Reads the text and finds the function. */
	status = ir_parse(text, strlen(text), "case.ir", &p->module);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(p->log);
		return -1;
	}

	symbol = ir_symbol_find(&p->module, "f");
	CHECK(symbol != IR_NONE);
	if (symbol == IR_NONE)
		return -1;

	ir = ir_symbol_at(&p->module, symbol)->func;
	cg_func_init(&p->func, &p->arena, "f");
	p->lowered = 1;
	status = p32_cg_target_ops.lower_function(&p->func, &p->module, ir, &p->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(p->log);
		return -1;
	}

	status = cg_verify(&p->func, &p32_cg_target_ops, 0, &p->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(p->log);
		return -1;
	}

	if (!allocate)
		return 0;

	/* Assigns registers (with the spills) and lays out the frame. */
	cg_func_compute_cfg(&p->func, &p32_cg_target_ops);
	status = cg_allocate(&p->func, &p32_cg_target_ops, 1, &p->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(p->log);
		return -1;
	}

	p32_cg_target_ops.finish_frame(&p->func);
	status = cg_verify(&p->func, &p32_cg_target_ops, 1, &p->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(p->log);
		return -1;
	}

	return 0;
}

/* Prints the IR text and the machine function of a pipeline, for a case that failed. */
static void
dump_pipeline(
	const struct pipeline *p,
	const char *text)
{
	struct zc_buf out;

	printf("%s", text);
	zc_buf_init(&out);
	print_function(&out, &p->func);
	printf("%s", (const char *)out.data);
	zc_buf_free(&out);
}

/* Frees what a pipeline holds. */
static void
pipeline_close(
	struct pipeline *p)
{
	if (p->lowered)
		cg_func_free(&p->func);

	zc_arena_free(&p->arena);
	ir_module_free(&p->module);
	if (p->log != NULL)
		fclose(p->log);
}

/* Checks the machine code of the lowering of the dynamic stack allocation against lines written by hand. */
static void
test_alloca_text(void)
{
	static const char *const constant_ir =
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = alloca 40 align 8\n"
		"  ret v2\n"
		"}\n";
	static const char *const constant_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: LI v2.4, $48",
		"1: LOAD v3.4, [%r1+0].4",
		"1: SUBF %r1.4, v2.4, %r1.4",
		"1: STORE [%r1+0].4, v3.4",
		"1: ALLOCA_ADDR v1.4",
		"1: MR %r3.4, v1.4",
		"1: BLR $1",
		NULL
	};
	static const char *const variable_ir =
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = alloca v1 align 4\n"
		"  ret v2\n"
		"}\n";
	static const char *const variable_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: ADDI v2.4, v0.4, $15",
		"1: RLWINM v2.4, v2.4, $0, $27",
		"1: LOAD v3.4, [%r1+0].4",
		"1: SUBF %r1.4, v2.4, %r1.4",
		"1: STORE [%r1+0].4, v3.4",
		"1: ALLOCA_ADDR v1.4",
		"1: MR %r3.4, v1.4",
		"1: BLR $1",
		NULL
	};
	static const char *const aligned_ir =
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v1 = alloca 8 align 64\n"
		"  ret v1\n"
		"}\n";
	static const char *const aligned_expected[] = {
		"0: B b1",
		"1: LI v1.4, $80",
		"1: LOAD v2.4, [%r1+0].4",
		"1: SUBF %r1.4, v1.4, %r1.4",
		"1: STORE [%r1+0].4, v2.4",
		"1: ALLOCA_ADDR v0.4",
		"1: ADDI v0.4, v0.4, $63",
		"1: RLWINM v0.4, v0.4, $0, $25",
		"1: MR %r3.4, v0.4",
		"1: BLR $1",
		NULL
	};
	static const char *const stack_ir =
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = stacksave\n"
		"  v3 = alloca v1 align 4\n"
		"  stackrestore v2\n"
		"  ret v1\n"
		"}\n";
	static const char *const stack_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: MR v1.4, %r1.4",
		"1: ADDI v3.4, v0.4, $15",
		"1: RLWINM v3.4, v3.4, $0, $27",
		"1: LOAD v4.4, [%r1+0].4",
		"1: SUBF %r1.4, v3.4, %r1.4",
		"1: STORE [%r1+0].4, v4.4",
		"1: ALLOCA_ADDR v2.4",
		"1: MR %r1.4, v1.4",
		"1: MR %r3.4, v0.4",
		"1: BLR $1",
		NULL
	};
	static const char *const sixteen_ir =
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v1 = alloca 40 align 16\n"
		"  ret v1\n"
		"}\n";
	static const char *const sixteen_expected[] = {
		"0: B b1",
		"1: LI v1.4, $48",
		"1: LOAD v2.4, [%r1+0].4",
		"1: SUBF %r1.4, v1.4, %r1.4",
		"1: STORE [%r1+0].4, v2.4",
		"1: ALLOCA_ADDR v0.4",
		"1: MR %r3.4, v0.4",
		"1: BLR $1",
		NULL
	};
	static const char *const variable_aligned_ir =
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = alloca v1 align 32\n"
		"  ret v2\n"
		"}\n";
	static const char *const variable_aligned_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: ADDI v2.4, v0.4, $47",
		"1: RLWINM v2.4, v2.4, $0, $27",
		"1: LOAD v3.4, [%r1+0].4",
		"1: SUBF %r1.4, v2.4, %r1.4",
		"1: STORE [%r1+0].4, v3.4",
		"1: ALLOCA_ADDR v1.4",
		"1: ADDI v1.4, v1.4, $31",
		"1: RLWINM v1.4, v1.4, $0, $26",
		"1: MR %r3.4, v1.4",
		"1: BLR $1",
		NULL
	};
	static const char *const save_only_ir =
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = stacksave\n"
		"  ret v1\n"
		"}\n";
	static const char *const restore_only_ir =
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  stackrestore v1\n"
		"  ret v1\n"
		"}\n";
	struct pipeline p;

	/* A constant size 40 is rounded to 48 at once; the block is above the outgoing area, which the frame layout adds. */
	if (pipeline_open(&p, constant_ir, 0) == 0) {
		compare_function("alloca constant", &p.func, constant_expected);
		CHECK_I64(p.func.needs_frame_pointer, 1);
	}

	pipeline_close(&p);

	/* A size in a register gets 15 added and its low four bits cleared (bits 0 to 27 kept, counted from the most significant). */
	if (pipeline_open(&p, variable_ir, 0) == 0)
		compare_function("alloca variable", &p.func, variable_expected);

	pipeline_close(&p);

	/* An alignment of 64 asks for 64 more bytes (8 + 64 = 72 rounded to 80), then rounds the address up: add 63, clear the low 6 bits (bits 0 to 25 kept). */
	if (pipeline_open(&p, aligned_ir, 0) == 0)
		compare_function("alloca aligned", &p.func, aligned_expected);

	pipeline_close(&p);

	/* An alignment of 16 is the stack's own: no extra bytes and no rounding of the address. */
	if (pipeline_open(&p, sixteen_ir, 0) == 0)
		compare_function("alloca 16", &p.func, sixteen_expected);

	pipeline_close(&p);

	/* An alignment of 32 with a size in a register: 15 + 32 added to the size, 31 added to the address, whose low 5 bits are cleared (bits 0 to 26 kept). */
	if (pipeline_open(&p, variable_aligned_ir, 0) == 0)
		compare_function("alloca variable aligned", &p.func, variable_aligned_expected);

	pipeline_close(&p);

	/* The save and the restore alone each make the function address its frame from r31, since r1 may change under it. */
	if (pipeline_open(&p, save_only_ir, 0) == 0)
		CHECK_I64(p.func.needs_frame_pointer, 1);

	pipeline_close(&p);
	if (pipeline_open(&p, restore_only_ir, 0) == 0)
		CHECK_I64(p.func.needs_frame_pointer, 1);

	pipeline_close(&p);

	/* The saved position is r1 and the restore puts it back. */
	if (pipeline_open(&p, stack_ir, 0) == 0)
		compare_function("stacksave", &p.func, stack_expected);

	pipeline_close(&p);
}

/* Returns the packed operand of the first call of a machine function, or -1. */
static int64_t
first_call_packed(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;

	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode == PPC_BL)
				return inst->op[1].u.imm;

			if (inst->opcode == PPC_BCTRL)
				return inst->op[0].u.imm;
		}
	}

	return -1;
}

/* Checks the packed operand of a call: the argument registers, the floating registers and, from bit 8, the bytes of the parameter area. */
static void
test_call_packed(void)
{
	static const char *const words_ir =
		"declare func $g\n"
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = call.i32 $g(i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1)\n"
		"  ret v2\n"
		"}\n";
	static const char *const mixed_ir =
		"declare func $g\n"
		"func $f global (f64 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = call.i32 $g(f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, f64 v1, i32 3)\n"
		"  ret v2\n"
		"}\n";
	static const char *const none_ir =
		"declare func $g\n"
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.i32 $g()\n"
		"  ret v1\n"
		"}\n";
	struct pipeline p;

	/* Eleven words: eight in registers (gpr 8) and three on the stack, 12 bytes. */
	if (pipeline_open(&p, words_ir, 0) == 0)
		CHECK_I64(first_call_packed(&p.func), 8 + (12 << 8));

	pipeline_close(&p);

	/* Nine doubles and a word: eight doubles in f1 to f8 (fpr 8), the ninth double 8 bytes on the stack, the word in r3 (gpr 1). */
	if (pipeline_open(&p, mixed_ir, 0) == 0)
		CHECK_I64(first_call_packed(&p.func), 1 + (8 << 4) + (8 << 8));

	pipeline_close(&p);

	/* No arguments: nothing. */
	if (pipeline_open(&p, none_ir, 0) == 0)
		CHECK_I64(first_call_packed(&p.func), 0);

	pipeline_close(&p);
}

/* Builds the IR of a function of count word parameters that allocates, calls another function with the first passed of them and returns the sum of everything. */
static void
build_words_ir(
	struct zc_buf *out,
	unsigned count,
	unsigned passed)
{
	unsigned number;
	unsigned next;
	unsigned sum;

	zc_buf_puts(out, "declare func $g\nfunc $f global (");
	for (number = 1;
	     number <= count;
	     number++)
		zc_buf_printf(out, "%si32 v%u", number == 1 ? "" : ", ", number);

	zc_buf_puts(out, ") -> i32 {\nb0:\n");

	/* The block gets the first and the last parameter, then the call, then the block is read back. */
	next = count + 1;
	zc_buf_printf(out, "  v%u = alloca 40 align 8\n", next);
	zc_buf_printf(out, "  store.i32 [v%u+0], v1 align 4\n", next);
	zc_buf_printf(out, "  store.i32 [v%u+4], v%u align 4\n", next, count);
	zc_buf_printf(out, "  v%u = call.i32 $g(", next + 1);
	for (number = 1;
	     number <= passed;
	     number++)
		zc_buf_printf(out, "%si32 v%u", number == 1 ? "" : ", ", number);

	zc_buf_puts(out, ")\n");
	zc_buf_printf(out, "  v%u = load.i32 [v%u+0] align 4\n", next + 2, next);
	zc_buf_printf(out, "  v%u = load.i32 [v%u+4] align 4\n", next + 3, next);

	/* The sum of the result, the two words read back and every parameter. */
	sum = next + 1;
	next += 4;
	zc_buf_printf(out, "  v%u = add.i32 v%u, v%u\n", next, sum, sum + 1);
	sum = next;
	next++;
	zc_buf_printf(out, "  v%u = add.i32 v%u, v%u\n", next, sum, sum - 1);
	sum = next;
	next++;
	for (number = 1;
	     number <= count;
	     number++) {
		zc_buf_printf(out, "  v%u = add.i32 v%u, v%u\n", next, sum, number);
		sum = next;
		next++;
	}

	zc_buf_printf(out, "  ret v%u\n}\n", sum);
}

/* Prepares a machine for a function of word parameters: they are in registers and the caller's parameter area as the ABI says. */
static void
set_word_arguments(
	struct machine *m,
	const uint32_t *words,
	unsigned count)
{
	unsigned number;

	for (number = 0;
	     number < count;
	     number++) {
		if (number < 8)
			m->gpr[3 + number] = words[number];
		else
			machine_write(m, CALLER_STACK + 8 + 4 * (number - 8), 4, words[number]);
	}
}

/* Runs a function of count word parameters from build_words_ir, and checks its result and what it leaves. */
static void
run_words(
	const char *name,
	unsigned count,
	unsigned passed,
	int expect_spills)
{
	struct pipeline p;
	struct machine m;
	struct machine start;
	struct zc_buf text;
	unsigned char *initial;
	uint32_t words[ARGUMENT_LIMIT];
	uint32_t expected;
	unsigned number;
	unsigned long failures_before;
	uint32_t slot_number;
	int has_spill;

	zc_buf_init(&text);
	build_words_ir(&text, count, passed);
	zc_buf_putc(&text, 0);
	failures_before = check_failures;
	if (pipeline_open(&p, (const char *)text.data, 1) != 0) {
		pipeline_close(&p);
		zc_buf_free(&text);
		return;
	}

	/* The function must have spilled when the case is meant to make it. */
	has_spill = 0;
	for (slot_number = 0;
	     slot_number < cg_slot_count(&p.func);
	     slot_number++) {
		if (cg_slot_at(&p.func, slot_number)->is_spill)
			has_spill = 1;
	}

	CHECK_I64(has_spill, expect_spills);

	/* Distinct values for every parameter, and the expected result in the same arithmetic. */
	expected = (uint32_t)CALL_RESULT;
	for (number = 0;
	     number < count;
	     number++) {
		words[number] = 0x01010101UL * (number + 1) + 0x1234UL * number;
		expected += words[number];
	}

	expected += words[0] + words[count - 1];
	if (machine_start(&m, &initial) == 0) {
		set_word_arguments(&m, words, count);
		memcpy(initial, m.memory, MEMORY_SIZE);
		start = m;
		m.expected_words = passed;
		for (number = 0;
		     number < passed;
		     number++)
			m.expected[number] = words[number];

		machine_run(&m, &p.func);
		CHECK_I64(m.failed, 0);
		CHECK_I64(m.calls, 1);
		CHECK_I64(m.bad_arguments, 0);
		CHECK_U64(m.gpr[3], expected);
		check_restored(name, &m, initial, &start);
		free(m.memory);
		free(initial);
	}

	if (check_failures != failures_before) {
		printf("  in pipeline case %s\n", name);
		dump_pipeline(&p, (const char *)text.data);
	}

	pipeline_close(&p);
	zc_buf_free(&text);
}

/* Functions with parameters in the caller's area that allocate and call: every parameter is still right after the call, the frame holds, and nothing the caller owns changes. */
static void
test_words_after_alloca(void)
{
	/* 14 parameters: 8 in registers, 6 on the stack, all passed on: an outgoing area of 24 bytes. */
	run_words("14 words", 14, 14, 0);

	/* 12 and 10: a call whose last arguments are on the stack, and one that fits the registers and 2 stack words. */
	run_words("12 words", 12, 12, 0);
	run_words("10 words", 10, 10, 0);

	/* Only the registers are passed on: no outgoing area at all. */
	run_words("10 words, 8 passed", 10, 8, 0);

	/* 44 parameters live across the call: more than the registers that survive it, so some are spilled; 20 are passed on, 48 bytes of them on the stack. */
	run_words("44 words", 44, 20, 1);
}

/* Builds the IR of a variable argument function that moves the stack (with a save and a restore when restore is set), calls another, then fetches count word arguments and returns the sum with the result of the call. */
static void
build_variadic_ir(
	struct zc_buf *out,
	unsigned count,
	unsigned named,
	int restore)
{
	unsigned number;
	unsigned next;
	unsigned sum;

	zc_buf_puts(out, "declare func $g\nfunc $f global (");
	for (number = 1;
	     number <= named;
	     number++)
		zc_buf_printf(out, "i32 v%u, ", number);

	zc_buf_printf(out, "...) -> i32 {\n  slot s0 size 12 align 4 taken\nb0:\n  v%u = slotaddr s0\n", named + 1);
	next = named + 2;
	if (restore) {
		zc_buf_printf(out, "  v%u = stacksave\n", next);
		zc_buf_printf(out, "  v%u = alloca 100 align 4\n", next + 1);
		zc_buf_printf(out, "  store.i32 [v%u+96], v1 align 4\n", next + 1);
		zc_buf_printf(out, "  stackrestore v%u\n", next);
		next += 2;
	}

	zc_buf_printf(out, "  v%u = alloca 24 align 16\n", next);
	zc_buf_printf(out, "  store.i32 [v%u+0], v1 align 4\n", next);
	zc_buf_printf(out, "  v%u = call.i32 $g()\n", next + 1);
	zc_buf_printf(out, "  vastart [v%u]\n", named + 1);
	sum = next + 1;
	next += 2;
	for (number = 0;
	     number < count;
	     number++) {
		zc_buf_printf(out, "  v%u = vaarg.i32 [v%u]\n", next, named + 1);
		zc_buf_printf(out, "  v%u = add.i32 v%u, v%u\n", next + 1, sum, next);
		sum = next + 1;
		next += 2;
	}

	zc_buf_printf(out, "  ret v%u\n}\n", sum);
}

/* Runs a variable argument function that fetches count words after it moved the stack and made a call. */
static void
run_variadic(
	const char *name,
	unsigned count,
	unsigned named,
	int restore)
{
	struct pipeline p;
	struct machine m;
	struct machine start;
	struct zc_buf text;
	unsigned char *initial;
	uint32_t words[ARGUMENT_LIMIT];
	uint32_t expected;
	unsigned number;
	unsigned long failures_before;

	zc_buf_init(&text);
	build_variadic_ir(&text, count, named, restore);
	zc_buf_putc(&text, 0);
	failures_before = check_failures;
	if (pipeline_open(&p, (const char *)text.data, 1) != 0) {
		pipeline_close(&p);
		zc_buf_free(&text);
		return;
	}

	/* The named parameters and the unnamed ones are given as a caller does: r3 to r10, then the caller's area. */
	expected = (uint32_t)CALL_RESULT;
	words[0] = 0x00AA0000UL;
	for (number = 1;
	     number < named + count;
	     number++) {
		words[number] = 0x10203040UL * number + 7UL * number;
		if (number >= named)
			expected += words[number];
	}

	if (machine_start(&m, &initial) == 0) {
		set_word_arguments(&m, words, named + count);
		memcpy(initial, m.memory, MEMORY_SIZE);
		start = m;
		machine_run(&m, &p.func);
		CHECK_I64(m.failed, 0);
		CHECK_I64(m.calls, 1);
		CHECK_U64(m.gpr[3], expected);
		check_restored(name, &m, initial, &start);
		free(m.memory);
		free(initial);
	}

	if (check_failures != failures_before)
		printf("  in pipeline case %s\n", name);

	pipeline_close(&p);
	zc_buf_free(&text);
}

/* A variable argument function fetches arguments after it moved the stack and made a call: the registers it saved and the words the caller put on the stack are all found. */
static void
test_variadic_after_alloca(void)
{
	/* 12 fetches: 7 unnamed words come from the registers, 5 from the caller's area. */
	run_variadic("variadic 12", 12, 1, 0);

	/* The same after the stack was saved, extended and restored. */
	run_variadic("variadic 12 restored", 12, 1, 1);

	/* Only the registers, and exactly one word on the stack. */
	run_variadic("variadic 7", 7, 1, 0);
	run_variadic("variadic 8", 8, 1, 0);

	/* Named parameters on the stack too: the unnamed words start after them (10 named: 2 words on the stack, then 5 more). */
	run_variadic("variadic after named stack words", 5, 10, 0);
	run_variadic("variadic after named stack words restored", 5, 10, 1);
}

/* Builds the IR of a function of count double parameters that allocates, calls another and returns the sum of all of them. */
static void
build_doubles_ir(
	struct zc_buf *out,
	unsigned count)
{
	unsigned number;
	unsigned next;
	unsigned sum;

	zc_buf_puts(out, "declare func $g\nfunc $f global (");
	for (number = 1;
	     number <= count;
	     number++)
		zc_buf_printf(out, "%sf64 v%u", number == 1 ? "" : ", ", number);

	zc_buf_puts(out, ") -> f64 {\nb0:\n");
	next = count + 1;
	zc_buf_printf(out, "  v%u = alloca 16 align 8\n", next);
	zc_buf_printf(out, "  call.void $g()\n");
	sum = 1;
	next++;
	for (number = 2;
	     number <= count;
	     number++) {
		zc_buf_printf(out, "  v%u = fadd.f64 v%u, v%u\n", next, sum, number);
		sum = next;
		next++;
	}

	zc_buf_printf(out, "  ret v%u\n}\n", sum);
}

/* Functions with more double parameters than registers: the ones past f8 are in the caller's area, many are live across a call, so floating registers are saved and spilled. */
static void
test_doubles_after_alloca(void)
{
	static const unsigned counts[] = { 10, 20, 44 };
	struct pipeline p;
	struct machine m;
	struct machine start;
	struct zc_buf text;
	unsigned char *initial;
	double values[ARGUMENT_LIMIT];
	double expected;
	double result;
	unsigned case_number;
	unsigned count;
	unsigned number;
	unsigned long failures_before;
	uint32_t slot_number;
	int has_spill;

	for (case_number = 0;
	     case_number < sizeof(counts) / sizeof(counts[0]);
	     case_number++) {
		count = counts[case_number];
		zc_buf_init(&text);
		build_doubles_ir(&text, count);
		zc_buf_putc(&text, 0);
		failures_before = check_failures;
		if (pipeline_open(&p, (const char *)text.data, 1) != 0) {
			pipeline_close(&p);
			zc_buf_free(&text);
			continue;
		}

		has_spill = 0;
		for (slot_number = 0;
		     slot_number < cg_slot_count(&p.func);
		     slot_number++) {
			if (cg_slot_at(&p.func, slot_number)->is_spill)
				has_spill = 1;
		}

		/* The largest case has more live doubles than floating registers, so it spills. */
		if (count == 44)
			CHECK_I64(has_spill, 1);

		expected = 0.0;
		for (number = 0;
		     number < count;
		     number++) {
			values[number] = 1.5 * (double)(number + 1) + 0.25;
			if (number == 0)
				expected = values[0];
			else
				expected += values[number];
		}

		if (machine_start(&m, &initial) == 0) {
			/* The first eight are in f1 to f8; the others are doublewords in the caller's area. */
			for (number = 0;
			     number < count;
			     number++) {
				if (number < 8)
					memcpy(&m.fpr[1 + number], &values[number], sizeof(double));
				else
					machine_write(&m, CALLER_STACK + 8 + 8 * (number - 8), 8, 0);
			}

			for (number = 8;
			     number < count;
			     number++) {
				uint64_t bits;

				memcpy(&bits, &values[number], sizeof(bits));
				machine_write(&m, CALLER_STACK + 8 + 8 * (number - 8), 8, bits);
			}

			memcpy(initial, m.memory, MEMORY_SIZE);
			start = m;
			machine_run(&m, &p.func);
			CHECK_I64(m.failed, 0);
			CHECK_I64(m.calls, 1);
			memcpy(&result, &m.fpr[1], sizeof(result));
			CHECK(result == expected);
			check_restored("doubles", &m, initial, &start);
			free(m.memory);
			free(initial);
		}

		if (check_failures != failures_before)
			printf("  in pipeline case doubles %u\n", count);

		pipeline_close(&p);
		zc_buf_free(&text);
	}
}

int
main(void)
{
	test_no_frame();
	test_unsaved_registers();
	test_leaf_with_slot();
	test_reads_back_chain();
	test_call_frame();
	test_outgoing_area();
	test_callee_saved();
	test_spill();
	test_slot_layout();
	test_frame_pointer();
	test_several_returns();
	test_large_frames();
	test_run_frames();
	test_alloca_text();
	test_call_packed();
	test_words_after_alloca();
	test_variadic_after_alloca();
	test_doubles_after_alloca();
	return check_report("test_p32_frame");
}
