/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the position-independent code of the 32-bit PowerPC: the code generator that keeps r30 for the
 * start of the global offset table.
 *
 * Three kinds of check are made.  The shape of the lowering: which functions make the table's pointer (a symbol
 * that is not bound here is read from its slot of the table, a call to a name another module may replace goes
 * through the procedure linkage table, whose stub reads the table through r30; a symbol with internal linkage and a
 * call to it need neither) and where the instruction that makes it is.  The assembly text of the allocated function
 * with its frame, written by hand from the sequence of [PPC32ABI] 5.2.5.2 (bcl 20,31; mflr r30; addis and addi of the
 * distance to _GLOBAL_OFFSET_TABLE_).  And the MIR of many functions, lowered and then allocated with the frame, is
 * run on a small machine written from the instruction descriptions of the PowerPC books, which models what position
 * independence depends on: the table is where r30 points (a slot holds the address of its symbol), the stub of a
 * call through the procedure linkage table needs r30 to hold the table's start, the link register and the
 * callee-saved registers (r30 among them) and the stack pointer must be back as they were at the return, and a
 * value that crosses a call is kept.  The results are compared with what C computes for the same operation.
 * Finally the tools themselves compile a C program as position-independent code, assemble it and link it as a
 * shared object and a position-independent executable, and the relocations and the stub are checked from the bytes.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/* The memory of the machine: GUEST_SIZE bytes from GUEST_BASE. */
#define GUEST_BASE		0x10000U
#define GUEST_SIZE		0x40000U

/* The table whose start r30 holds: the slot of symbol n (its index in the module) is at TABLE_ADDRESS + 4 * n. */
#define TABLE_ADDRESS		0x20000U

/* The address of symbol n is SYMBOLS_ADDRESS + SYMBOL_SPACING * n, plus the offset of the operand. */
#define SYMBOLS_ADDRESS	0x30000U
#define SYMBOL_SPACING		0x1000U

/* The stack pointer of a run, the link register at its start, and the value the link register gets from a call or a place read. */
#define STACK_ADDRESS		0x4e000U
#define ENTRY_LINK		0xcafe0000U
#define LOST_LINK		0xdead0001U

/* The most instructions one run may execute, and the most calls it may record. */
#define RUN_LIMIT		2000U
#define CALL_LIMIT		4U

/* The most symbols of the module. */
#define SYMBOL_LIMIT		24U

/* What one call outside the function under test saw. */
struct call_record {
	uint32_t symbol;
	uint32_t gpr[8];
};

/* The state of one run. */
struct machine {
	uint32_t regs[CG_VREG_BASE + 4096U];
	size_t reg_count;
	uint8_t memory[GUEST_SIZE];
	uint8_t initial[GUEST_SIZE];
	struct call_record calls[CALL_LIMIT];
	unsigned call_count;
	uint32_t call_result;
	uint32_t entry_regs[64];
	int pic;
	int framed;
	unsigned got_bases;
	char error[200];
};

/* One IR function under test: its module, the machine function made from it and the diagnostics. */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	const struct ir_func *ir;
	const struct cg_target_ops *ops;
	FILE *log;
	int parsed;
	int lowered;
};

/*
 * The module every function is lowered in: an undefined object, an object with internal linkage, an exported
 * object (a large one, so that an offset past 32 KB is inside it), a hidden object, an undefined function and a
 * function with internal linkage.
 */
static const char *const prefix_lines[] = {
	"declare object $ext",
	"object $loc size 64 align 4 local zero",
	"object $pub size 40000 align 4 global zero",
	"object $hid size 64 align 4 global hidden zero",
	"declare func $callee",
	"func $inner local (i32 v1) -> i32 {",
	"b0:",
	"  ret v1",
	"}",
	NULL
};

/* The functions under test: the lines of each (after the prefix), what it is, and whether it needs the table's pointer. */
struct program {
	const char *name;
	const char *const *lines;
	int needs_table;
};

static const char *const f_addr_ext[] = {
	"func $f global () -> i32 {", "b0:", "  v1 = globaladdr $ext+8", "  ret v1", "}", NULL
};
static const char *const f_addr_loc[] = {
	"func $f global () -> i32 {", "b0:", "  v1 = globaladdr $loc+4", "  ret v1", "}", NULL
};
static const char *const f_addr_far[] = {
	"func $f global () -> i32 {", "b0:", "  v1 = globaladdr $pub+36864", "  ret v1", "}", NULL
};
static const char *const f_load_ext[] = {
	"func $f global () -> i32 {", "b0:", "  v1 = load.i32 [$ext+4] align 4", "  ret v1", "}", NULL
};
static const char *const f_store_hid[] = {
	"func $f global (i32 v1) -> i32 {", "b0:", "  store.i32 [$hid+8], v1 align 4", "  ret v1", "}", NULL
};
static const char *const f_load_store_loc[] = {
	"func $f global (i32 v1) -> i32 {", "b0:",
	"  v2 = load.i32 [$loc+0] align 4", "  v3 = add.i32 v2, v1", "  store.i32 [$loc+0], v3 align 4", "  ret v3", "}", NULL
};
static const char *const f_call_ext[] = {
	"func $f global (i32 v1) -> i32 {", "b0:",
	"  v2 = call.i32 $callee(i32 v1, i32 7)", "  v3 = add.i32 v2, v1", "  ret v3", "}", NULL
};
static const char *const f_call_inner[] = {
	"func $f global (i32 v1) -> i32 {", "b0:", "  v2 = call.i32 $inner(i32 v1)", "  ret v2", "}", NULL
};
static const char *const f_mixed[] = {
	"func $f global (i32 v1) -> i32 {", "b0:",
	"  v2 = load.i32 [$ext+0] align 4",
	"  v3 = call.i32 $callee(i32 v2, i32 v1)",
	"  v4 = load.i32 [$pub+4] align 4",
	"  v5 = add.i32 v3, v4",
	"  store.i32 [$loc+8], v5 align 4",
	"  v6 = load.i32 [$hid+0] align 4",
	"  v7 = add.i32 v5, v6",
	"  ret v7", "}", NULL
};
static const char *const f_two_symbols[] = {
	"func $f global (i32 v1) -> i32 {", "b0:",
	"  v2 = globaladdr $ext+0", "  v3 = globaladdr $pub+0", "  v4 = sub.i32 v3, v2", "  v5 = add.i32 v4, v1", "  ret v5", "}", NULL
};

enum program_id {
	P_ADDR_EXT, P_ADDR_LOC, P_ADDR_FAR, P_LOAD_EXT, P_STORE_HID, P_LOAD_STORE_LOC, P_CALL_EXT, P_CALL_INNER, P_MIXED,
	P_TWO_SYMBOLS, P_COUNT
};

static const struct program programs[P_COUNT] = {
	{ "address of an extern object", f_addr_ext, 1 },
	{ "address of an internal object", f_addr_loc, 0 },
	{ "address of a far offset", f_addr_far, 1 },
	{ "load of an extern object", f_load_ext, 1 },
	{ "store to a hidden object", f_store_hid, 1 },
	{ "load and store of an internal object", f_load_store_loc, 0 },
	{ "call of an extern function", f_call_ext, 1 },
	{ "call of an internal function", f_call_inner, 0 },
	{ "loads, a call and a store", f_mixed, 1 },
	{ "two symbols", f_two_symbols, 1 }
};

/* Joins lines with a newline after each. */
static void
join_lines(
	struct zc_buf *out,
	const char *const *lines)
{
	size_t index;

	for (index = 0;
	     lines[index] != NULL;
	     index++) {
		zc_buf_puts(out, lines[index]);
		zc_buf_putc(out, '\n');
	}
}

/* Copies the diagnostics of a fixture to the output, so that a failure says why. */
static void
show_log(
	FILE *log)
{
	char line[512];

	/* The log is read from its start; the diagnostics keep writing to its end afterwards. */
	fflush(log);
	rewind(log);
	while (fgets(line, (int)sizeof(line), log) != NULL)
		printf("  log: %s", line);

	fseek(log, 0, SEEK_END);
}

/* Parses the prefix and the lines of a program into a fresh module of the ppc32 target, as position-independent code or not. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines,
	int pic)
{
	struct zc_buf text;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	fx->log = tmpfile();
	zc_diag_init(&fx->diag, "test_p32_isel_pic", fx->log);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_ppc32, &fx->diag);
	fx->module.pic = pic;
	fx->ops = &p32_cg_target_ops;
	if (pic)
		fx->ops = &p32_cg_target_ops_pic;

	/* Reads the text. */
	zc_buf_init(&text);
	join_lines(&text, prefix_lines);
	join_lines(&text, lines);
	status = ir_parse((const char *)text.data, text.length, "case.ir", &fx->module);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
	else
		show_log(fx->log);

	zc_buf_free(&text);
}

/* Lowers the function f, builds its flow graph and checks the machine rules of the result. */
static void
fixture_lower(
	struct fixture *fx)
{
	uint32_t symbol;
	int status;

	/* The IR function. */
	symbol = ir_symbol_find(&fx->module, "f");
	CHECK(symbol != IR_NONE);
	if (symbol == IR_NONE)
		return;

	fx->ir = ir_symbol_at(&fx->module, symbol)->func;

	/* Lowers it as the code generator would. */
	cg_func_init(&fx->func, &fx->arena, "f");
	status = fx->ops->lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(fx->log);
		return;
	}

	fx->lowered = 1;
	cg_func_compute_cfg(&fx->func, fx->ops);
	status = cg_verify(&fx->func, fx->ops, 0, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		show_log(fx->log);
}

/* Allocates the registers and lays the frame out; returns 1 when the function is ready to run or to print. */
static int
fixture_allocate(
	struct fixture *fx)
{
	int status;

	status = cg_allocate(&fx->func, fx->ops, 0, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(fx->log);
		return 0;
	}

	fx->ops->finish_frame(&fx->func);
	status = cg_verify(&fx->func, fx->ops, 1, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(fx->log);
		return 0;
	}

	return 1;
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct fixture *fx)
{
	/* The machine function first, since its arena holds the maps. */
	if (fx->lowered)
		cg_func_free(&fx->func);

	zc_arena_free(&fx->arena);
	ir_module_free(&fx->module);
	if (fx->log != NULL)
		fclose(fx->log);
}

/* Counts the instructions of an opcode in the function, and finds whether the first of the entry block is that opcode. */
static unsigned
count_opcode(
	const struct cg_func *func,
	uint32_t opcode,
	int *first_in_entry)
{
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned count;

	count = 0;
	*first_in_entry = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			if (cg_inst_at(block, inst_number)->opcode != opcode)
				continue;

			count++;
			if (block_number == 0 && inst_number == 0)
				*first_in_entry = 1;
		}
	}

	return count;
}

/* Returns the next pseudo-random number (xorshift64). */
static uint64_t
next_random(
	uint64_t *state)
{
	uint64_t value;

	value = *state;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	*state = value;

	/* Succeeded: the number. */
	return value;
}

/* The address of the symbol n of the module. */
static uint32_t
symbol_base(
	uint32_t n)
{
	return SYMBOLS_ADDRESS + SYMBOL_SPACING * n;
}

/* Reads a register. */
static uint32_t
reg_get(
	const struct machine *m,
	cg_reg reg)
{
	if (reg >= m->reg_count)
		return 0;

	return m->regs[reg];
}

/* Writes a register. */
static void
reg_put(
	struct machine *m,
	cg_reg reg,
	uint32_t value)
{
	if (reg >= m->reg_count) {
		strcpy(m->error, "register out of range");
		return;
	}

	m->regs[reg] = value;
}

/* Returns the value of a register or immediate operand. */
static uint32_t
opd_get(
	const struct machine *m,
	const struct cg_inst *inst,
	unsigned position)
{
	if (inst->op[position].kind == CG_OPD_REG)
		return reg_get(m, inst->op[position].u.reg);

	return (uint32_t)inst->op[position].u.imm;
}

/* Returns the effective address of a memory operand: the base plus the displacement, and for a slot of the table the distance of the slot from its start. */
static uint32_t
effective_address(
	const struct machine *m,
	const struct cg_operand *operand)
{
	uint32_t address;

	address = reg_get(m, operand->u.mem.base) + (uint32_t)operand->u.mem.disp;
	if (operand->u.mem.symbol != 0)
		address += 4U * (operand->u.mem.symbol - 1U);

	return address;
}

/* Reads a big-endian word of the memory; an address outside it is an error. */
static uint32_t
guest_read(
	struct machine *m,
	uint32_t address)
{
	uint32_t value;

	if (address < GUEST_BASE || (uint64_t)address + 4U > (uint64_t)GUEST_BASE + GUEST_SIZE || (address & 3U) != 0) {
		sprintf(m->error, "load outside the memory or unaligned at %lx", (unsigned long)address);
		return 0;
	}

	value = (uint32_t)m->memory[address - GUEST_BASE] << 24;
	value |= (uint32_t)m->memory[address - GUEST_BASE + 1U] << 16;
	value |= (uint32_t)m->memory[address - GUEST_BASE + 2U] << 8;
	value |= (uint32_t)m->memory[address - GUEST_BASE + 3U];
	return value;
}

/* Writes a big-endian word of the memory. */
static void
guest_write(
	struct machine *m,
	uint32_t address,
	uint32_t value)
{
	if (address < GUEST_BASE || (uint64_t)address + 4U > (uint64_t)GUEST_BASE + GUEST_SIZE || (address & 3U) != 0) {
		sprintf(m->error, "store outside the memory or unaligned at %lx", (unsigned long)address);
		return;
	}

	m->memory[address - GUEST_BASE] = (uint8_t)(value >> 24);
	m->memory[address - GUEST_BASE + 1U] = (uint8_t)(value >> 16);
	m->memory[address - GUEST_BASE + 2U] = (uint8_t)(value >> 8);
	m->memory[address - GUEST_BASE + 3U] = (uint8_t)value;
}

/* The address of a symbol operand, as the halves of an address name it. */
static uint32_t
operand_address(
	const struct cg_operand *operand)
{
	return symbol_base(operand->u.sym.symbol - 1U) + (uint32_t)operand->u.sym.addend;
}

/* The registers a call or a transfer of control destroys: what a callee may use. */
static void
destroy_caller_saved(
	struct machine *m)
{
	unsigned number;

	for (number = 0;
	     number < 8;
	     number++)
		reg_put(m, PPC_R3 + number, 0xdead0000U + number);

	reg_put(m, PPC_R11, 0xdead0011U);
	reg_put(m, PPC_R12, 0xdead0012U);
	reg_put(m, PPC_R0, 0xdead0000U);
}

/* Executes one MIR instruction other than a branch: returns 0, or -1 with the error set. */
static int
execute_data(
	struct machine *m,
	const struct cg_inst *inst)
{
	struct call_record *record;
	uint32_t address;
	unsigned number;

	/* Executes by the opcode. */
	switch (inst->opcode) {
	case PPC_LI:
		reg_put(m, inst->op[0].u.reg, (uint32_t)inst->op[1].u.imm);
		break;

	case PPC_LIS:
		if (inst->op[1].kind == CG_OPD_SYM)
			reg_put(m, inst->op[0].u.reg, ((operand_address(&inst->op[1]) + 0x8000U) >> 16) << 16);
		else
			reg_put(m, inst->op[0].u.reg, (uint32_t)inst->op[1].u.imm << 16);
		break;

	case PPC_ADDI:
		/* The immediate of addi is a signed 16-bit number. */
		if (inst->op[1].kind != CG_OPD_MEM && inst->op[2].kind == CG_OPD_IMM && (inst->op[2].u.imm < -32768 || inst->op[2].u.imm > 32767)) {
			strcpy(m->error, "addi immediate out of range");
			return -1;
		}

		if (inst->op[1].kind == CG_OPD_MEM)
			reg_put(m, inst->op[0].u.reg, effective_address(m, &inst->op[1]));
		else if (inst->op[2].kind == CG_OPD_SYM)
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + (uint32_t)(((int32_t)(operand_address(&inst->op[2]) & 0xffffU) ^ 0x8000) - 0x8000));
		else
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + (uint32_t)inst->op[2].u.imm);
		break;

	case PPC_ADDIS:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + ((uint32_t)inst->op[2].u.imm << 16));
		break;

	case PPC_ORI:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) | (uint32_t)inst->op[2].u.imm);
		break;

	case PPC_ADD:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + opd_get(m, inst, 2));
		break;

	case PPC_SUBF:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 2) - opd_get(m, inst, 1));
		break;

	case PPC_MR:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1));
		break;

	case PPC_LOAD:
		if (inst->op[1].u.mem.symbol != 0 && (inst->op[1].u.mem.ref != CG_REF_GOT || inst->op[1].u.mem.base != PPC_R30)) {
			strcpy(m->error, "a symbol memory operand that is not a slot of the table");
			return -1;
		}

		reg_put(m, inst->op[0].u.reg, guest_read(m, effective_address(m, &inst->op[1])));
		break;

	case PPC_STORE:
		guest_write(m, effective_address(m, &inst->op[0]), reg_get(m, inst->op[1].u.reg));
		break;

	case PPC_STU:
		/* stwu: the word goes to the address, which becomes the base. */
		address = effective_address(m, &inst->op[0]);
		guest_write(m, address, reg_get(m, inst->op[1].u.reg));
		reg_put(m, inst->op[0].u.mem.base, address);
		break;

	case PPC_MFLR:
		reg_put(m, inst->op[0].u.reg, reg_get(m, PPC_LR));
		break;

	case PPC_MTLR:
		reg_put(m, PPC_LR, reg_get(m, inst->op[0].u.reg));
		break;

	case PPC_GOT_BASE:
		/* The call to the next word and the additions make the table's start in the register, and the call overwrites the link register. */
		reg_put(m, inst->op[0].u.reg, TABLE_ADDRESS);
		reg_put(m, PPC_LR, LOST_LINK);
		m->got_bases++;
		break;

	case PPC_PCREL_ADDR:
		reg_put(m, inst->op[0].u.reg, operand_address(&inst->op[1]));
		reg_put(m, PPC_LR, LOST_LINK);
		break;

	case PPC_BL:
		/* The stub of a call through the procedure linkage table reads the table through r30. */
		if (m->pic && inst->op[0].u.sym.ref == CG_REF_CALL && reg_get(m, PPC_R30) != TABLE_ADDRESS) {
			strcpy(m->error, "a call through the procedure linkage table without the table's pointer in r30");
			return -1;
		}

		if (m->call_count >= CALL_LIMIT) {
			strcpy(m->error, "too many calls");
			return -1;
		}

		record = &m->calls[m->call_count];
		m->call_count++;
		record->symbol = inst->op[0].u.sym.symbol - 1U;
		for (number = 0;
		     number < 8;
		     number++)
			record->gpr[number] = reg_get(m, PPC_R3 + number);

		/* The callee may use every register of the convention, and the link register no longer holds what the caller's caller gave. */
		destroy_caller_saved(m);
		reg_put(m, PPC_LR, LOST_LINK);
		reg_put(m, PPC_R3, m->call_result);
		break;

	default:
		sprintf(m->error, "no semantics for opcode %lu", (unsigned long)inst->opcode);
		return -1;
	}

	/* Succeeded unless an access went wrong. */
	if (m->error[0] != '\0')
		return -1;

	return 0;
}

/* Runs a function until it returns: 0 with the result in r3, or -1 with the error text set. */
static int
run_function(
	struct machine *m,
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned steps;

	block_number = 0;
	inst_number = 0;
	steps = 0;

	/* Executes instructions one at a time, following jumps. */
	for (;;) {
		steps++;
		if (steps > RUN_LIMIT) {
			strcpy(m->error, "step limit");
			return -1;
		}

		block = cg_block_at(func, block_number);
		if (inst_number >= cg_inst_count(block)) {
			strcpy(m->error, "fell off the end of a block");
			return -1;
		}

		inst = cg_inst_at(block, inst_number);
		if (inst->opcode == PPC_B) {
			block_number = inst->op[0].u.block;
			inst_number = 0;
			continue;
		}

		if (inst->opcode == PPC_BLR)
			return 0;

		if (execute_data(m, inst) != 0)
			return -1;

		inst_number++;
	}
}

/* Starts a run: the memory, the table, the symbols' contents and the registers, from a seed. */
static void
machine_start(
	struct machine *m,
	const struct fixture *fx,
	int framed,
	uint64_t *seed)
{
	uint32_t number;
	unsigned reg;

	/* The memory: random in the symbols' area, the table's slots hold their symbols' addresses. */
	memset(m->error, 0, sizeof(m->error));
	m->call_count = 0;
	m->got_bases = 0;
	m->pic = fx->module.pic;
	m->framed = framed;
	m->reg_count = CG_VREG_BASE + fx->func.vreg_count + 8U;
	for (number = 0;
	     number < GUEST_SIZE;
	     number++)
		m->memory[number] = (uint8_t)next_random(seed);

	for (number = 0;
	     number < SYMBOL_LIMIT;
	     number++)
		guest_write(m, TABLE_ADDRESS + 4U * number, symbol_base(number));

	memcpy(m->initial, m->memory, sizeof(m->memory));

	/* The registers: random, so that a register a function assumes or keeps wrongly shows. */
	for (reg = 0;
	     reg < m->reg_count;
	     reg++)
		m->regs[reg] = (uint32_t)next_random(seed);

	m->regs[PPC_R1] = STACK_ADDRESS;
	m->regs[PPC_LR] = ENTRY_LINK;
	m->call_result = (uint32_t)next_random(seed);
	for (reg = 0;
	     reg < 64;
	     reg++)
		m->entry_regs[reg] = m->regs[reg];

	/* The caller's frame: the back chain at r1 (written by the function's own prologue when it makes a frame). */
	guest_write(m, STACK_ADDRESS, 0x4f000U);
}

/* Reads the initial word of the memory at an address of a symbol's area (from before the run). */
static uint32_t
initial_word(
	const struct machine *m,
	uint32_t address)
{
	return ((uint32_t)m->initial[address - GUEST_BASE] << 24) | ((uint32_t)m->initial[address - GUEST_BASE + 1U] << 16) |
	       ((uint32_t)m->initial[address - GUEST_BASE + 2U] << 8) | (uint32_t)m->initial[address - GUEST_BASE + 3U];
}

/* The sample values of a parameter: the edges of 32 bits, and random ones. */
static uint32_t
sample_value(
	unsigned run,
	uint64_t *seed)
{
	static const uint32_t edges[] = { 0, 1, 0x7fffU, 0x8000U, 0xffffU, 0x10000U, 0x7fffffffU, 0x80000000U, 0xffffffffU };

	if (run < sizeof(edges) / sizeof(edges[0]))
		return edges[run];

	return (uint32_t)next_random(seed);
}

/* Counts of what the runs covered, for the summary. */
static unsigned long total_runs;
static unsigned long pic_runs;
static unsigned long framed_runs;

/* The machine every run uses; it is large, so it is not on the stack. */
static struct machine the_machine;

/*
 * Checks one run of a program against what C computes: the result in r3, the memory it stored to, the calls it made,
 * and (for a function with its frame) that the link register, the stack pointer and the callee-saved registers are as
 * they were at the entry.  The symbols are numbered by their place in the module.
 */
static void
check_run(
	struct machine *m,
	const struct fixture *fx,
	enum program_id id,
	uint32_t argument,
	int framed,
	const char *what)
{
	uint32_t ext;
	uint32_t loc;
	uint32_t pub;
	uint32_t hid;
	uint32_t callee;
	uint32_t inner;
	uint32_t expected;
	uint32_t value;
	uint32_t other;
	unsigned reg;

	ext = ir_symbol_find(&fx->module, "ext");
	loc = ir_symbol_find(&fx->module, "loc");
	pub = ir_symbol_find(&fx->module, "pub");
	hid = ir_symbol_find(&fx->module, "hid");
	callee = ir_symbol_find(&fx->module, "callee");
	inner = ir_symbol_find(&fx->module, "inner");

	/* What C computes for the function. */
	expected = 0;
	switch (id) {
	case P_ADDR_EXT:
		expected = symbol_base(ext) + 8U;
		break;

	case P_ADDR_LOC:
		expected = symbol_base(loc) + 4U;
		break;

	case P_ADDR_FAR:
		expected = symbol_base(pub) + 36864U;
		break;

	case P_LOAD_EXT:
		expected = initial_word(m, symbol_base(ext) + 4U);
		break;

	case P_STORE_HID:
		expected = argument;
		CHECK_U64(guest_read(m, symbol_base(hid) + 8U), argument);
		break;

	case P_LOAD_STORE_LOC:
		expected = initial_word(m, symbol_base(loc) + 0U) + argument;
		CHECK_U64(guest_read(m, symbol_base(loc) + 0U), expected);
		break;

	case P_CALL_EXT:
		expected = m->call_result + argument;
		CHECK_U64(m->call_count, 1);
		CHECK_U64(m->calls[0].symbol, callee);
		CHECK_U64(m->calls[0].gpr[0], argument);
		CHECK_U64(m->calls[0].gpr[1], 7);
		break;

	case P_CALL_INNER:
		expected = m->call_result;
		CHECK_U64(m->call_count, 1);
		CHECK_U64(m->calls[0].symbol, inner);
		CHECK_U64(m->calls[0].gpr[0], argument);
		break;

	case P_MIXED:
		value = m->call_result + initial_word(m, symbol_base(pub) + 4U);
		other = initial_word(m, symbol_base(hid) + 0U);
		expected = value + other;
		CHECK_U64(m->call_count, 1);
		CHECK_U64(m->calls[0].symbol, callee);
		CHECK_U64(m->calls[0].gpr[0], initial_word(m, symbol_base(ext) + 0U));
		CHECK_U64(m->calls[0].gpr[1], argument);
		CHECK_U64(guest_read(m, symbol_base(loc) + 8U), value);
		break;

	case P_TWO_SYMBOLS:
		expected = symbol_base(pub) - symbol_base(ext) + argument;
		break;

	default:
		break;
	}

	CHECK_U64(reg_get(m, PPC_R3), expected);
	if (reg_get(m, PPC_R3) != expected)
		printf("  in %s of %s with %lx\n", what, programs[id].name, (unsigned long)argument);

	/* A function with its frame gives back what it was given. */
	if (framed) {
		CHECK_U64(reg_get(m, PPC_R1), STACK_ADDRESS);
		CHECK_U64(reg_get(m, PPC_LR), ENTRY_LINK);
		for (reg = PPC_R14;
		     reg <= PPC_R31;
		     reg++) {
			CHECK_U64(reg_get(m, reg), m->entry_regs[reg]);
			if (reg_get(m, reg) != m->entry_regs[reg])
				printf("  r%u was not kept in %s of %s\n", reg, what, programs[id].name);
		}
	}
}

/* Runs one program in one form (0 lowered, 1 allocated with its frame), for many inputs; returns the number of runs. */
static void
run_program(
	enum program_id id,
	int pic,
	int framed)
{
	struct fixture fx;
	struct machine *m;
	uint64_t seed;
	unsigned run;
	int ready;
	uint32_t argument;
	int status;

	/* Lowers the function and, for the framed form, allocates its registers and lays out its frame. */
	fixture_parse(&fx, programs[id].lines, pic);
	if (fx.parsed)
		fixture_lower(&fx);

	ready = fx.lowered;
	if (ready && framed)
		ready = fixture_allocate(&fx);

	/* The inputs: the edge values first, then random ones; the contents of the memory and of the registers change from run to run. */
	m = &the_machine;
	seed = ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)(0x7f4a7c15UL + (unsigned long)id * 131U + (unsigned long)(pic * 7 + framed * 3));
	for (run = 0;
	     ready && run < 64U;
	     run++) {
		machine_start(m, &fx, framed, &seed);
		argument = sample_value(run, &seed);
		m->regs[PPC_R3] = argument;
		status = run_function(m, &fx.func);
		if (status != 0)
			printf("  in %s (%s, run %u): machine error: %s\n", programs[id].name, framed ? "framed" : "lowered", run, m->error);

		CHECK_I64(status, 0);
		if (status != 0)
			break;

		check_run(m, &fx, id, argument, framed, framed ? "the framed form" : "the lowered form");
		total_runs++;
		if (pic)
			pic_runs++;

		if (framed)
			framed_runs++;
	}

	fixture_close(&fx);
}

/*
 * The shape of the lowering: how many instructions make the table's pointer, and where.
 *
 * A function that reads a symbol that is not bound here or calls through the procedure linkage table makes the pointer
 * once, as the first instruction of its entry block; a function that touches only symbols with internal linkage makes
 * none.  Code that is not position independent never makes it, and never reads a symbol from a slot of the table.
 */
static void
test_shape(void)
{
	struct fixture fx;
	unsigned id;
	unsigned count;
	int first;

	for (id = 0;
	     id < (unsigned)P_COUNT;
	     id++) {
		/* The position-independent form. */
		fixture_parse(&fx, programs[id].lines, 1);
		if (fx.parsed)
			fixture_lower(&fx);

		if (fx.lowered) {
			count = count_opcode(&fx.func, PPC_GOT_BASE, &first);
			CHECK_U64(count, programs[id].needs_table ? 1U : 0U);
			CHECK_U64(first, programs[id].needs_table ? 1 : 0);
			if (count != (programs[id].needs_table ? 1U : 0U))
				printf("  in %s\n", programs[id].name);
		}

		fixture_close(&fx);

		/* The same function as code that is not position independent. */
		fixture_parse(&fx, programs[id].lines, 0);
		if (fx.parsed)
			fixture_lower(&fx);

		if (fx.lowered) {
			count = count_opcode(&fx.func, PPC_GOT_BASE, &first);
			CHECK_U64(count, 0);
			count = count_opcode(&fx.func, PPC_PCREL_ADDR, &first);
			CHECK_U64(count, 0);
		}

		fixture_close(&fx);
	}
}

/* Runs every program, position independent, in both forms; and some of them as code that is not position independent. */
static void
test_semantic(void)
{
	unsigned id;

	for (id = 0;
	     id < (unsigned)P_COUNT;
	     id++) {
		run_program((enum program_id)id, 1, 0);
		run_program((enum program_id)id, 1, 1);
	}

	/* Code that is not position independent gives the same results. */
	run_program(P_ADDR_EXT, 0, 0);
	run_program(P_ADDR_EXT, 0, 1);
	run_program(P_ADDR_LOC, 0, 1);
	run_program(P_LOAD_EXT, 0, 1);
	run_program(P_STORE_HID, 0, 1);
	run_program(P_CALL_EXT, 0, 1);
	run_program(P_MIXED, 0, 1);
	run_program(P_TWO_SYMBOLS, 0, 1);
}

/*
 * The text of a position-independent function: the prologue, the sequence that makes the table's pointer, a symbol
 * read from its slot, the call through the procedure linkage table, and the epilogue, with the frame.
 *
 * Written by hand.  The labels are .L<n>.<block> for a block and .L<n>.g<k> after the call that reads the place, where n
 * is the function's symbol number (written # below, and filled in with the module's own) and k the number of
 * the instruction among those of the function (the prologue's mflr, stw, stwu and stw of r30 are 0 to 3, so the first
 * is 4).  Registers: the first allocatable is r3, which holds the argument and then the result.
 *
 *  addr_ext:  return &ext + 8        a frame of 32 bytes: the link word, the 16 of the header and outgoing area, r30 at 16
 *  addr_loc:  return &loc + 4        no r30; the frame is 16 bytes (the header and the outgoing area)
 *  call_ext:  return callee(v1, 7) + v1, with the call through the procedure linkage table
 */
static void
test_text(void)
{
	static const char *const addr_ext_expected =
		".L#.0:\n"
		"\tmflr\t%r0\n"
		"\tstw\t%r0, 4(%r1)\n"
		"\tstwu\t%r1, -32(%r1)\n"
		"\tstw\t%r30, 16(%r1)\n"
		"\tbcl\t20, 31, .L#.g4\n"
		".L#.g4:\n"
		"\tmflr\t%r30\n"
		"\taddis\t%r30, %r30, (_GLOBAL_OFFSET_TABLE_-.L#.g4)@ha\n"
		"\taddi\t%r30, %r30, (_GLOBAL_OFFSET_TABLE_-.L#.g4)@l\n"
		".L#.1:\n"
		"\tlwz\t%r3, ext@got(%r30)\n"
		"\taddi\t%r3, %r3, 8\n"
		"\tlwz\t%r30, 16(%r1)\n"
		"\taddi\t%r1, %r1, 32\n"
		"\tlwz\t%r0, 4(%r1)\n"
		"\tmtlr\t%r0\n"
		"\tblr\n";
	static const char *const addr_loc_expected =
		".L#.0:\n"
		"\tmflr\t%r0\n"
		"\tstw\t%r0, 4(%r1)\n"
		"\tstwu\t%r1, -16(%r1)\n"
		".L#.1:\n"
		"\tbcl\t20, 31, .L#.g4\n"
		".L#.g4:\n"
		"\tmflr\t%r3\n"
		"\taddis\t%r3, %r3, (loc+4-.L#.g4)@ha\n"
		"\taddi\t%r3, %r3, (loc+4-.L#.g4)@l\n"
		"\taddi\t%r1, %r1, 16\n"
		"\tlwz\t%r0, 4(%r1)\n"
		"\tmtlr\t%r0\n"
		"\tblr\n";
	static const char *const call_expected =
		".L#.0:\n"
		"\tmflr\t%r0\n"
		"\tstw\t%r0, 4(%r1)\n"
		"\tstwu\t%r1, -32(%r1)\n"
		"\tstw\t%r14, 16(%r1)\n"
		"\tstw\t%r30, 20(%r1)\n"
		"\tbcl\t20, 31, .L#.g5\n"
		".L#.g5:\n"
		"\tmflr\t%r30\n"
		"\taddis\t%r30, %r30, (_GLOBAL_OFFSET_TABLE_-.L#.g5)@ha\n"
		"\taddi\t%r30, %r30, (_GLOBAL_OFFSET_TABLE_-.L#.g5)@l\n"
		"\tmr\t%r14, %r3\n"
		".L#.1:\n"
		"\tli\t%r4, 7\n"
		"\tmr\t%r3, %r14\n"
		"\tbl\tcallee@plt\n"
		"\tadd\t%r3, %r3, %r14\n"
		"\tlwz\t%r14, 16(%r1)\n"
		"\tlwz\t%r30, 20(%r1)\n"
		"\taddi\t%r1, %r1, 32\n"
		"\tlwz\t%r0, 4(%r1)\n"
		"\tmtlr\t%r0\n"
		"\tblr\n";
	static const struct {
		enum program_id id;
		const char *expected;
	} cases[] = {
		{ P_ADDR_EXT, NULL },
		{ P_ADDR_LOC, NULL },
		{ P_CALL_EXT, NULL }
	};
	struct fixture fx;
	struct zc_buf text;
	char filled[2048];
	char number_text[16];
	unsigned number;
	const char *expected;
	const char *cursor;
	size_t length;

	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		expected = addr_ext_expected;
		if (cases[number].id == P_ADDR_LOC)
			expected = addr_loc_expected;
		else if (cases[number].id == P_CALL_EXT)
			expected = call_expected;

		fixture_parse(&fx, programs[cases[number].id].lines, 1);
		if (fx.parsed)
			fixture_lower(&fx);

		if (fx.lowered && fixture_allocate(&fx)) {
			/* The expected text with the function's symbol number put in. */
			sprintf(number_text, "%lu", (unsigned long)ir_symbol_find(&fx.module, "f"));
			length = 0;
			for (cursor = expected;
			     *cursor != '\0';
			     cursor++) {
				if (*cursor == '#') {
					strcpy(filled + length, number_text);
					length += strlen(number_text);
				} else {
					filled[length] = *cursor;
					length++;
				}
			}
			filled[length] = '\0';

			zc_buf_init(&text);
			fx.ops->emit_body(&fx.func, &fx.module, &text);
			zc_buf_putc(&text, 0);
			CHECK_STR((const char *)text.data, filled);
			if (strcmp((const char *)text.data, filled) != 0)
				printf("  in %s\n--- actual\n%s\n", programs[cases[number].id].name, (const char *)text.data);

			zc_buf_free(&text);
		}

		fixture_close(&fx);
	}
}

/* The most bytes of a file these tests keep, and the most dynamic relocations of one table they read. */
#define FILE_MAX		0x40000U
#define RELOC_MAX		32U

/* The types of dynamic relocations the loader processes on ppc32 that the program of the pipeline test makes. */
#define R_ADDR32		1U
#define R_GLOB_DAT		20U
#define R_JMP_SLOT		21U
#define R_RELATIVE		22U

/* The output file as bytes. */
struct output {
	unsigned char bytes[FILE_MAX];
	size_t length;
};

/* Where a section of an output file is, in memory and in the file. */
struct section {
	int found;
	uint32_t address;
	uint32_t offset;
	uint32_t size;
};

/* One dynamic relocation read from a table. */
struct relocation {
	uint32_t offset;
	uint32_t type;
	uint32_t symbol;
	uint32_t addend;
};

/* The name a test file gets: a directory the host allows, the process and the tag. */
static void
file_path(
	char *path,
	size_t size,
	const char *tag)
{
	const char *directory;

	/* The temporary directory of the test run. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	CHECK(strlen(directory) + strlen(tag) + 40U < size);
	sprintf(path, "%s/zcc-p32pic-%lu-%s", directory, (unsigned long)getpid(), tag);
}

/* Reads a whole file into bytes (FILE_MAX at most); returns its length, or 0. */
static size_t
read_file(
	const char *path,
	unsigned char *bytes)
{
	FILE *file;
	size_t length;

	/* The file, or nothing when it is not there. */
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	length = fread(bytes, 1, FILE_MAX, file);
	fclose(file);
	return length;
}

/* Reads a big-endian 32-bit word. */
static uint32_t
get32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* Most significant byte first. */
	value = (uint32_t)bytes[0] << 24;
	value |= (uint32_t)bytes[1] << 16;
	value |= (uint32_t)bytes[2] << 8;
	value |= (uint32_t)bytes[3];
	return value;
}

/* Reads a big-endian 16-bit half-word. */
static uint32_t
get16(
	const unsigned char *bytes)
{
	return ((uint32_t)bytes[0] << 8) | (uint32_t)bytes[1];
}

/* Finds a section of an ELF32 big-endian file by name; found is 0 when there is none. */
static struct section
find_section(
	const struct output *out,
	const char *wanted)
{
	struct section result;
	const unsigned char *bytes;
	const unsigned char *header;
	const unsigned char *names;
	const char *name;
	uint32_t section_offset;
	uint32_t section_count;
	uint32_t section_size;
	uint32_t string_index;
	uint32_t index;

	/* The tables of the headers. */
	memset(&result, 0, sizeof(result));
	bytes = out->bytes;
	CHECK(out->length > 52U);
	if (out->length <= 52U)
		return result;
	section_offset = get32(bytes + 32);
	section_size = get16(bytes + 46);
	section_count = get16(bytes + 48);
	string_index = get16(bytes + 50);
	CHECK(section_offset + section_count * section_size <= out->length);
	if (section_offset + section_count * section_size > out->length)
		return result;

	/* The names of the sections. */
	header = bytes + section_offset + string_index * section_size;
	names = bytes + get32(header + 16);

	/* The section named wanted (an Elf32_Shdr has the address at 12, the offset at 16 and the size at 20). */
	for (index = 1;
	     index < section_count;
	     index++) {
		header = bytes + section_offset + index * section_size;
		name = (const char *)names + get32(header);
		if (strcmp(name, wanted) != 0)
			continue;
		result.found = 1;
		result.address = get32(header + 12);
		result.offset = get32(header + 16);
		result.size = get32(header + 20);
		return result;
	}
	return result;
}

/* Returns the name of the dynamic symbol with an index, or "?" when the file has no such symbol. */
static const char *
dynamic_symbol_name(
	const struct output *out,
	uint32_t index)
{
	struct section dynsym;
	struct section dynstr;

	/* The symbol table has 16-byte entries and the name is an offset into the strings. */
	dynsym = find_section(out, ".dynsym");
	dynstr = find_section(out, ".dynstr");
	if (dynsym.found == 0 || dynstr.found == 0)
		return "?";
	if ((index + 1U) * 16U > dynsym.size)
		return "?";
	return (const char *)out->bytes + dynstr.offset + get32(out->bytes + dynsym.offset + index * 16U);
}

/* Reads the entries of a table of RELA relocations (12 bytes: the place, the symbol and type, the addend); returns how many. */
static unsigned
read_relocations(
	const struct output *out,
	const char *name,
	struct relocation *list)
{
	struct section table;
	const unsigned char *entry;
	uint32_t info;
	unsigned count;
	unsigned index;

	/* A table that the file does not have is empty. */
	table = find_section(out, name);
	if (table.found == 0)
		return 0;
	CHECK_U64(table.size % 12U, 0);
	count = table.size / 12U;
	CHECK(count <= RELOC_MAX);
	if (count > RELOC_MAX)
		count = RELOC_MAX;

	/* The place, the info word that holds the symbol above the low byte (the type), and the addend. */
	for (index = 0;
	     index < count;
	     index++) {
		entry = out->bytes + table.offset + index * 12U;
		info = get32(entry + 4);
		list[index].offset = get32(entry);
		list[index].type = info & 0xffU;
		list[index].symbol = info >> 8;
		list[index].addend = get32(entry + 8);
	}
	return count;
}

/* Finds the relocation of a type at a place; NULL when there is none. */
static const struct relocation *
find_relocation(
	const struct relocation *list,
	unsigned count,
	uint32_t type,
	uint32_t offset)
{
	unsigned index;

	/* One at a time. */
	for (index = 0;
	     index < count;
	     index++) {
		if (list[index].type == type && list[index].offset == offset)
			return &list[index];
	}
	return NULL;
}

/* Runs one of the host programs (the tools the test runner built) with arguments; returns its exit status, or -1. */
static int
run_tool(
	const char *tool,
	const char *arguments)
{
	const char *binary;
	char command[4200];
	int status;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;
	CHECK(strlen(binary) + strlen(tool) + strlen(arguments) + 32U < sizeof(command));
	sprintf(command, "'%s/%s' %s > /dev/null 2>&1", binary, tool, arguments);
	status = system(command);
	if (status == -1)
		return -1;
	return (status >> 8) & 0xff;
}

/* Compiles a C file as position-independent code with the tools' own compiler and assembles it: 0, or -1. */
static int
build_object(
	const char *tag,
	const char *source,
	char *object,
	size_t object_size)
{
	char program[256];
	char assembly[256];
	char arguments[1200];
	char sysroot[256];
	const char *directory;

	/* The files; the sysroot is any directory (the program names no header). */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	strcpy(sysroot, directory);
	file_path(program, sizeof(program), tag);
	strcat(program, ".c");
	file_path(assembly, sizeof(assembly), tag);
	strcat(assembly, ".s");
	file_path(object, object_size, tag);
	strcat(object, ".o");
	CHECK_I64(zc_file_write(program, source, strlen(source), 0644), 0);

	/* The compiler makes assembly text, and the assembler an object. */
	sprintf(arguments, "--target=powerpc-unknown-zedbsd --sysroot='%s' -fPIC -O1 -S '%s' -o '%s'", sysroot, program, assembly);
	if (run_tool("cc", arguments) != 0)
		return -1;

	sprintf(arguments, "--target=ppc32 -o '%s' '%s'", object, assembly);
	if (run_tool("as", arguments) != 0)
		return -1;

	remove(program);
	remove(assembly);
	return 0;
}

/*
 * Compiles two C files as position-independent code with the tools' own compiler, assembles them, links the first as
 * a shared object and the second as a position-independent executable against it, and checks the result from its
 * bytes: the compiler, the assembler and the linker agree.
 *
 *   lib.c   int gv = 7;  int ext(int x) { return x + 1; }
 *   main.c  extern int ext(int); extern int gv;  static int lv;  static int larr[4];  int g2;  int (*fp)(int) = ext;
 *           int *pl = &lv;  int f(int x) { lv++; larr[2] = x; return ext(x) + gv + g2 + larr[3]; }
 *           void _start(void) { f(1); }
 *
 * Worked by hand.  The program's .got has three slots in the order f reads them: slot 0 (G + 0) the PLT slot of ext
 * (JMP_SLOT against ext), slot 1 (G + 4) gv (GLOB_DAT against gv: defined in the library), slot 2 (G + 8) g2 (defined
 * here and bound here in an executable: RELATIVE, the addend is its address).  The PLT has the one stub for ext:
 * lwz r11,0(r30); mtctr r11; bctr; trap.  The words of .data: fp is ext (ADDR32 against ext) and pl is the address of lv
 * (RELATIVE).  The code that makes the table's pointer is bcl 20,31 (0x429f0005), mflr r30 (0x7fc802a6), addis r30,r30,hi
 * and addi r30,r30,lo: r30 is the address after the call plus hi * 65536 plus the sign-extended lo, and that must be
 * the table's address.  The loads of the slots are lwz rt,d(r30) (primary opcode 32, ra 30) with d 4 and 8 for the two
 * data symbols, and the call of ext is a bl (0x48000001 with the displacement) whose target is the PLT stub.
 */
static void
test_pipeline(void)
{
	static const char library_source[] =
		"int gv = 7;\n"
		"int ext(int x) { return x + 1; }\n";
	static const char program_source[] =
		"extern int ext(int);\nextern int gv;\nstatic int lv;\nstatic int larr[4];\nint g2;\n"
		"int (*fp)(int) = ext;\nint *pl = &lv;\n"
		"int f(int x) { lv++; larr[2] = x; return ext(x) + gv + g2 + larr[3]; }\n"
		"void _start(void) { f(1); }\n";
	static const unsigned char stub[16] = {
		0x81, 0x7e, 0x00, 0x00, 0x7d, 0x69, 0x03, 0xa6, 0x4e, 0x80, 0x04, 0x20, 0x7f, 0xe0, 0x00, 0x08
	};
	struct output *out;
	struct section text;
	struct section plt;
	struct section got;
	struct section data;
	struct relocation dyn[RELOC_MAX];
	struct relocation jump[RELOC_MAX];
	const struct relocation *found;
	const unsigned char *code;
	char library_object[300];
	char program_object[300];
	char library[300];
	char output[300];
	char arguments[1400];
	uint32_t label;
	uint32_t word;
	uint32_t displacement;
	int32_t low;
	unsigned dyn_count;
	unsigned jump_count;
	unsigned index;
	unsigned sequences;
	unsigned plt_calls;
	unsigned slot_loads[3];

	/* The two objects, and the shared object of the first. */
	if (build_object("lib", library_source, library_object, sizeof(library_object)) != 0 ||
	    build_object("main", program_source, program_object, sizeof(program_object)) != 0) {
		CHECK(0);
		return;
	}

	file_path(library, sizeof(library), "lib.so");
	sprintf(arguments, "--target=ppc32 -shared -o '%s' '%s'", library, library_object);
	CHECK_I64(run_tool("ld", arguments), 0);
	file_path(output, sizeof(output), "main.pie");
	sprintf(arguments, "--target=ppc32 -o '%s' '%s' '%s'", output, program_object, library);
	CHECK_I64(run_tool("ld", arguments), 0);
	out = zc_xmalloc(sizeof(*out));
	out->length = read_file(output, out->bytes);
	CHECK(out->length > 0x400U);
	if (out->length <= 0x400U) {
		free(out);
		return;
	}

	/* The sections the expectations rest on. */
	text = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	data = find_section(out, ".data");
	CHECK(text.found && plt.found && got.found && data.found);
	CHECK_U64(plt.size, 16);
	CHECK_U64(got.size, 12);

	/* The stub of ext, which the one PLT slot (the first word of the table) fills. */
	CHECK_MEM(out->bytes + plt.offset, stub, sizeof(stub));

	/* The run-time relocations. */
	jump_count = read_relocations(out, ".rela.plt", jump);
	CHECK_U64(jump_count, 1);
	found = find_relocation(jump, jump_count, R_JMP_SLOT, got.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext");
	dyn_count = read_relocations(out, ".rela.dyn", dyn);
	found = find_relocation(dyn, dyn_count, R_GLOB_DAT, got.address + 4U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "gv");
	found = find_relocation(dyn, dyn_count, R_RELATIVE, got.address + 8U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK(found->addend >= data.address);
	found = find_relocation(dyn, dyn_count, R_ADDR32, data.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext");
	found = find_relocation(dyn, dyn_count, R_RELATIVE, data.address + 4U);
	CHECK(found != NULL);

	/* Each sequence that makes the table's pointer ends at the table; each call that lands on the stub; the loads of the slots. */
	code = out->bytes + text.offset;
	sequences = 0;
	plt_calls = 0;
	memset(slot_loads, 0, sizeof(slot_loads));
	for (index = 0;
	     index + 16U <= text.size;
	     index += 4U) {
		word = get32(code + index);
		if (word == 0x429f0005UL && get32(code + index + 4U) == 0x7fc802a6UL &&
		    (get32(code + index + 8U) & 0xffff0000UL) == 0x3fde0000UL && (get32(code + index + 12U) & 0xffff0000UL) == 0x3bde0000UL) {
			/* The label is the address of the mflr; the halves are the distance from it to the table. */
			label = text.address + index + 4U;
			low = (int32_t)(int16_t)(get32(code + index + 12U) & 0xffffUL);
			CHECK_U64(label + (get32(code + index + 8U) & 0xffffUL) * 65536UL + (uint32_t)low, got.address);
			sequences++;
		}

		/* A bl (primary opcode 18, AA 0, LK 1): the displacement is bits 2 to 25, a signed number. */
		if ((word & 0xfc000003UL) == 0x48000001UL) {
			displacement = word & 0x03fffffcUL;
			if ((displacement & 0x02000000UL) != 0)
				displacement |= 0xfc000000UL;

			if ((uint32_t)(text.address + index + displacement) == plt.address)
				plt_calls++;
		}

		/* lwz rt, d(r30): the slots of gv and g2. */
		if ((word & 0xfc1f0000UL) == 0x801e0000UL && (word & 0xffffUL) == 4U)
			slot_loads[1]++;
		if ((word & 0xfc1f0000UL) == 0x801e0000UL && (word & 0xffffUL) == 8U)
			slot_loads[2]++;
	}

	/* f and _start each make the pointer (_start calls f, which another module may replace); f calls ext through the stub. */
	CHECK_U64(sequences, 2);
	CHECK_U64(plt_calls, 1);
	CHECK_U64(slot_loads[1], 1);
	CHECK_U64(slot_loads[2], 1);

	free(out);
	remove(output);
	remove(library);
	remove(library_object);
	remove(program_object);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_shape();
	test_semantic();
	test_text();
	test_pipeline();

	/* What was covered. */
	printf("test_p32_isel_pic: %u programs, %lu runs (position independent %lu, with a frame %lu)\n", (unsigned)P_COUNT, total_runs, pic_runs, framed_runs);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_p32_isel_pic");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
