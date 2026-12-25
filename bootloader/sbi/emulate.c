/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware's stand-in for control registers a hart lacks.
 *
 * A hart may have no time register and no scounteren; an access to either
 * then traps as an illegal instruction, and the firmware carries it out.
 * The functions here only compute: they read the instruction through a
 * caller's reader of RAM, change the saved registers and report what to do,
 * so the host tests run them as they are.
 */

#include "sbi.h"

/*
 * The fields of a CSR instruction.
 *
 * Values referenced: The RISC-V Instruction Set Manual, Volume I:
 * Unprivileged ISA, document version 20191213, chapter 9 ("Zicsr") and the
 * SYSTEM opcode in the instruction listings.
 */
#define EMULATE_OPCODE_MASK		0x7fU
#define EMULATE_OPCODE_SYSTEM		0x73U
#define EMULATE_RD_SHIFT		7
#define EMULATE_FUNCT3_SHIFT		12
#define EMULATE_RS1_SHIFT		15
#define EMULATE_CSR_SHIFT		20
#define EMULATE_REGISTER_MASK		0x1fU
#define EMULATE_FUNCT3_MASK		0x7U
#define EMULATE_FUNCT3_IMMEDIATE	0x4U
#define EMULATE_OP_WRITE		1U
#define EMULATE_OP_SET			2U
#define EMULATE_OP_CLEAR		3U

/* The bytes of one instruction and the bits of the page offset of a level. */
#define EMULATE_INSTRUCTION_BYTES	4U
#define EMULATE_PAGE_SHIFT		12
#define EMULATE_LEVEL_BITS		9
#define EMULATE_LEVELS			3
#define EMULATE_ENTRY_BYTES		8U

static enum sbi_fetch_result walk_sv39(uint64_t satp, uint64_t pc, sbi_read_ram read, void *context, uint64_t *physical);

/*
 * Carries out a CSR instruction on the time register or on a shadowed
 * scounteren.
 *
 * Procedure referenced: Unprivileged ISA 20191213, chapter 9 (what each of
 * the six CSR instructions reads and writes, and when rs1 or rd of x0 means
 * no write or no read), and Privileged Architecture 1.12, section 4.1.5
 * (scounteren.TM gates the time register in user mode).
 */
int
sbi_emulate_csr(
	struct sbi_frame *frame,
	uint32_t word,
	unsigned mode,
	struct sbi_emulation *state)
{
	uint32_t funct3;
	uint32_t operation;
	uint32_t number;
	uint32_t rd;
	uint32_t rs1;
	uint64_t operand;
	uint64_t old;
	uint64_t next;
	int writes;

	/* Only the six CSR instructions, of the SYSTEM opcode, are considered. */
	if ((word & EMULATE_OPCODE_MASK) != EMULATE_OPCODE_SYSTEM)
		return 0;

	/* The environment calls and returns of that opcode name no register operation. */
	funct3 = (word >> EMULATE_FUNCT3_SHIFT) & EMULATE_FUNCT3_MASK;
	operation = funct3 & ~EMULATE_FUNCT3_IMMEDIATE;
	if (operation == 0)
		return 0;

	/* Splits the word into its register fields. */
	rd = (word >> EMULATE_RD_SHIFT) & EMULATE_REGISTER_MASK;
	rs1 = (word >> EMULATE_RS1_SHIFT) & EMULATE_REGISTER_MASK;
	number = word >> EMULATE_CSR_SHIFT;

	/* A set or clear whose source field is zero does not write. */
	writes = 1;
	if (operation != EMULATE_OP_WRITE && rs1 == 0)
		writes = 0;

	/* The immediate forms take the field itself; the others the register it names. */
	if ((funct3 & EMULATE_FUNCT3_IMMEDIATE) != 0)
		operand = rs1;
	else if (rs1 == 0)
		operand = 0;
	else
		operand = frame->x[rs1];

	/* Finds the register's value, refusing what the mode may not do with it. */
	if (number == SBI_CSR_TIME) {
		/* The counter is read-only. */
		if (writes)
			return 0;

		/* User code needs scounteren.TM. */
		if (mode == SBI_MODE_USER && (state->scounteren & SBI_COUNTEREN_TM) == 0)
			return 0;

		/* The value read is the counter's. */
		old = state->time;
	} else if (number == SBI_CSR_SCOUNTEREN) {
		/* Only a hart without the register has a shadow, which the supervisor alone reaches. */
		if (!state->shadowed || mode != SBI_MODE_SUPERVISOR)
			return 0;

		/* The value read is the shadow's. */
		old = state->scounteren;
	} else {
		return 0;
	}

	/* Writes the shadow with the instruction's operation, keeping the three enable bits. */
	if (writes) {
		if (operation == EMULATE_OP_WRITE)
			next = operand;
		else if (operation == EMULATE_OP_SET)
			next = old | operand;
		else
			next = old & ~operand;

		/* Keeps the three enable bits. */
		state->scounteren = (uint32_t)(next & SBI_COUNTEREN_ALL);
	}

	/* Writes the old value to rd, unless rd is x0. */
	if (rd != 0)
		frame->x[rd] = old;

	/* Succeeded: the instruction is done. */
	return 1;
}

/*
 * Reads the instruction at pc through satp's translation.
 *
 * A page whose entry is no longer valid was taken away by another hart after
 * the trap: the caller flushes and runs the instruction again, and it faults
 * as it should.
 */
enum sbi_fetch_result
sbi_fetch_word(
	uint64_t satp,
	uint64_t pc,
	sbi_read_ram read,
	void *context,
	uint32_t *word)
{
	uint64_t mode;
	uint64_t physical;
	uint64_t number;
	enum sbi_fetch_result result;
	int readable;

	/* An instruction that is not on a 4-byte boundary could cross a page. */
	if ((pc & (EMULATE_INSTRUCTION_BYTES - 1U)) != 0)
		return SBI_FETCH_REDIRECT;

	/* Without translation pc is the physical address; only Sv39 is walked. */
	mode = satp >> SBI_SATP_MODE_SHIFT;
	physical = pc;
	if (mode == SBI_SATP_MODE_SV39) {
		/* Translates pc through the tables. */
		result = walk_sv39(satp, pc, read, context, &physical);
		if (result != SBI_FETCH_OK)
			return result;
	} else if (mode != SBI_SATP_MODE_BARE) {
		return SBI_FETCH_REDIRECT;
	}

	/* Reads the word from RAM. */
	readable = read(context, physical, EMULATE_INSTRUCTION_BYTES, &number);
	if (!readable)
		return SBI_FETCH_REDIRECT;

	/* Hands the instruction to the caller. */
	*word = (uint32_t)number;

	/* Succeeded: the instruction is the caller's. */
	return SBI_FETCH_OK;
}

/*
 * Follows the three levels of an Sv39 table to the physical address of pc.
 *
 * Procedure referenced: Privileged Architecture 1.12, sections 4.3.2 and
 * 4.4 (the translation algorithm and the leaf and pointer entries).
 */
static enum sbi_fetch_result
walk_sv39(
	uint64_t satp,
	uint64_t pc,
	sbi_read_ram read,
	void *context,
	uint64_t *physical)
{
	uint64_t table;
	uint64_t entry;
	uint64_t page;
	uint64_t offset_mask;
	uint64_t index;
	uint64_t high;
	uint64_t ppn;
	int level;
	int shift;
	int readable;

	/* A virtual address is a sign extension of its bit 38. */
	high = pc >> 38;
	if (high != 0 && high != 0x3ffffffULL)
		return SBI_FETCH_REDIRECT;

	/* Walks from the root, one level per 9 bits of the address. */
	table = (satp & SBI_SATP_PPN_MASK) << EMULATE_PAGE_SHIFT;
	for (level = EMULATE_LEVELS - 1; level >= 0; level--) {
		/* Reads the level's entry, which must be RAM. */
		shift = EMULATE_PAGE_SHIFT + EMULATE_LEVEL_BITS * level;
		index = (pc >> shift) & ((1ULL << EMULATE_LEVEL_BITS) - 1U);
		readable = read(context, table + index * EMULATE_ENTRY_BYTES, EMULATE_ENTRY_BYTES, &entry);
		if (!readable)
			return SBI_FETCH_REDIRECT;

		/* A cleared entry means the page went away; writable without readable is reserved. */
		if ((entry & SBI_PTE_V) == 0)
			return SBI_FETCH_RETRY;

		/* The reserved form is no translation. */
		if ((entry & SBI_PTE_R) == 0 && (entry & SBI_PTE_W) != 0)
			return SBI_FETCH_REDIRECT;

		/* An entry with read or execute is the leaf, and ends the walk. */
		ppn = (entry >> SBI_PTE_PPN_SHIFT) & SBI_PTE_PPN_MASK;
		if ((entry & (SBI_PTE_R | SBI_PTE_X)) != 0)
			break;

		/* Otherwise the entry points at the next level's table. */
		table = ppn << EMULATE_PAGE_SHIFT;
	}

	/* The last level held a pointer, which is no translation. */
	if (level < 0)
		return SBI_FETCH_REDIRECT;

	/* A superpage's low page number bits are zero. */
	page = ppn << EMULATE_PAGE_SHIFT;
	offset_mask = (1ULL << shift) - 1U;
	if ((page & offset_mask) != 0)
		return SBI_FETCH_REDIRECT;

	/* Joins the page with pc's offset in it. */
	*physical = page | (pc & offset_mask);

	/* Succeeded: the address is translated. */
	return SBI_FETCH_OK;
}
