/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The name tables of the arm64 instruction decoder of the zedBSD objdump
 * command, as dis-arm64.c reads them.
 *
 * The decoder follows the encoding diagrams of the A64 instruction set
 * description, which fix the meaning of every bit of the 32-bit word.  What the
 * diagrams leave to a table (the names of the system registers, of the hints,
 * of the cache and TLB operations, and of the floating-point operations) is
 * here.
 */

#ifndef USERLAND_BASE_OBJDUMP_DIS_ARM64_H
#define USERLAND_BASE_OBJDUMP_DIS_ARM64_H

#include <stddef.h>

/*
 * One name of a system register.  The key is the five fields op0, op1, CRn, CRm
 * and op2 that the MRS and MSR instructions carry, packed as the instruction
 * packs them in bits 20:5 of the word.
 */
struct dis_arm64_system_register {
	unsigned int key;		/* bits 20:5 of the instruction word */
	const char *name;
};

/*
 * One operation of the SYS instruction that has a name: a cache operation (IC,
 * DC), an address translation (AT) or a TLB operation (TLBI).  The key is op1,
 * CRn, CRm and op2 packed as the instruction packs them in bits 18:5 of the
 * word (without op0, which is 1 for all of them).
 */
struct dis_arm64_system_operation {
	unsigned int key;		/* bits 18:5 of the instruction word */
	const char *mnemonic;		/* "ic", "dc", "at" or "tlbi" */
	const char *name;		/* the operation, such as "ivau" */
	int uses_register;		/* the operation takes the register Xt */
};

/*
 * One name of a hint: the value of CRm and op2 (bits 11:5 of the word) of the
 * HINT instruction.
 */
struct dis_arm64_hint {
	unsigned int key;		/* bits 11:5 of the instruction word */
	const char *name;
};

/*
 * One field of the processor state that the MSR instruction with an
 * immediate writes: op1 and op2 (bits 18:16 and 7:5 of the word, packed as
 * op1 * 8 + op2).
 */
struct dis_arm64_state_field {
	unsigned int key;		/* op1 * 8 + op2 */
	const char *name;
};

/* The condition codes, in the order of the 4-bit condition field. */
extern const char *const dis_arm64_conditions[16];

/* The barrier options, in the order of the 4-bit CRm field; NULL where the field has no name. */
extern const char *const dis_arm64_barrier_options[16];

/* The names of the shifts of a register, in the order of the 2-bit shift field. */
extern const char *const dis_arm64_shifts[4];

/* The names of the extensions of a register, in the order of the 3-bit option field. */
extern const char *const dis_arm64_extends[8];

/* The names of the system registers, ended by a row with no name. */
extern const struct dis_arm64_system_register dis_arm64_system_registers[];

/* The named operations of SYS, ended by a row with no name. */
extern const struct dis_arm64_system_operation dis_arm64_system_operations[];

/* The named hints, ended by a row with no name. */
extern const struct dis_arm64_hint dis_arm64_hints[];

/* The fields of the processor state, ended by a row with no name. */
extern const struct dis_arm64_state_field dis_arm64_state_fields[];

/* The names of the floating-point operations with two source registers, in the order of the 4-bit opcode field; NULL where there is none. */
extern const char *const dis_arm64_fp_two_source[16];

/* The names of the floating-point operations with one source register that keep the type, in the order of the 6-bit opcode field; NULL where there is none. */
extern const char *const dis_arm64_fp_one_source[64];

/* The names of the conversions between floating point and integer in the order of rmode * 8 + opcode, for the rows that convert a floating-point value to an integer; NULL where there is none. */
extern const char *const dis_arm64_fp_to_integer[32];

/* The names of the instructions of the load and store exclusive group, in the order of o2, L, o1 and o0 (4 bits). */
extern const char *const dis_arm64_exclusive[16];

/* The names of the one-source integer operations, in the order of the 6-bit opcode field of the group with opcode2 0; NULL where there is none. */
extern const char *const dis_arm64_one_source[8];

/* The names of the pointer authentication operations with one source register, in the order of the 6-bit opcode field of the group with opcode2 1; NULL where there is none. */
extern const char *const dis_arm64_pointer_authentication[32];

#endif
