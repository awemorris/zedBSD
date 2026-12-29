/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A machine that exists only for the tests of target-independent code
 * generation: eight physical registers of one class, a handful of
 * three-address and two-address instructions, an interpreter of its MIR
 * (the reference that allocation must not change), and a generator of
 * random MIR with heavy register pressure.
 *
 * Registers: 1 and 2 are caller-saved and carry the arguments (1 also the
 * result), 3 and 4 are callee-saved, 5 and 6 are the spill scratch
 * registers, 7 is the frame base and 8 the stack pointer.
 */

#ifndef ZCC_TESTS_UNIT_CG_FAKE_H
#define ZCC_TESTS_UNIT_CG_FAKE_H

#include <stdint.h>

#include "lib/zc.h"
#include "cg/cg.h"

/*
 * The instructions of the test machine (cg_inst.opcode).
 */
enum cg_fake_op {
	FAKE_MOV = 1,	/* dst(def), src(use): a copy (is_copy) */
	FAKE_LI,	/* dst(def), IMM */
	FAKE_ADD,	/* dst(def), a(use), b(use) */
	FAKE_SUB,
	FAKE_MUL,
	FAKE_ADDT,	/* dst(def+use, tied to 1), dst(use), b(use): two-address */
	FAKE_LD,	/* dst(def), MEM: an 8-byte load */
	FAKE_ST,	/* MEM, src(use): an 8-byte store */
	FAKE_CALL,	/* SYM: clobbers 1 and 2, uses 1 and 2, defines 1 */
	FAKE_JNZ,	/* a(use), BLOCK: the first of two terminators */
	FAKE_BR,	/* BLOCK: terminator */
	FAKE_CBR,	/* a(use), BLOCK, BLOCK: terminator */
	FAKE_RET,	/* terminator; uses 1 */
	FAKE_OUT,	/* a(use): appends the value to the run's outputs */
	FAKE_LEA	/* dst(def), MEM: computes the effective address of MEM */
};

/* The code generator of the test machine. */
extern const struct cg_target_ops cg_fake_ops;

/*
 * Appends a FAKE_LEA instruction computing memory's effective address into reg.
 */
void cg_fake_address_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, const struct cg_operand *memory);

/*
 * Runs a machine function before or after allocation with args in
 * registers 1 and 2 and collects the FAKE_OUT values.
 *
 * A call to anything but the output symbol destroys the clobbered
 * registers with values from a fixed-seed generator, so a value kept in a
 * caller-saved register across a call is caught.  Returns 0, or -1 when
 * the run went wrong (an unknown opcode, a step limit, too many outputs).
 */
int cg_fake_run(const struct cg_func *func, const int64_t *args, unsigned arg_count, int64_t *outputs, unsigned *output_count, unsigned output_limit);

/*
 * Fills func with random MIR from seed: 1 to 6 blocks, 1 to 40 virtual
 * registers, size instructions, loops bounded by counters.
 */
void cg_fake_random_func(struct cg_func *func, uint64_t seed, unsigned size);

#endif
