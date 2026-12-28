/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The issue rules of the riscv64 CPUs the code generator orders instructions
 * for.  Every number of cycles the scheduler uses is here, so that a change
 * of a CPU's pipeline is a change of this table only.
 *
 * Values referenced: the timing of the Sukuna RISC processor's in-order
 * pipeline, measured on a simulation of it for data in the first-level cache.
 */

#include <stddef.h>

#include "lib/zc_target.h"
#include "riscv64/rv.h"

/*
 * The issue rules of the Sukuna RISC processor, constant for the life of the
 * program.  A row gives busy, latency, repeat and waits_memory in cycles, in
 * the order of enum rv_sched_class.  The only pair that issues together is an
 * older integer operation with a younger integer load or store.
 */
static const struct rv_tune rv_tune_sukuna = {
	{
		{ 1, 1, 0, 0 },		/* RV_SC_INT */
		{ 2, 2, 0, 1 },		/* RV_SC_SHIFT */
		{ 6, 6, 0, 1 },		/* RV_SC_MUL */
		{ 68, 68, 0, 1 },	/* RV_SC_DIV: the word forms too */
		{ 1, 4, 0, 0 },		/* RV_SC_LOAD */
		{ 1, 0, 0, 0 },		/* RV_SC_STORE */
		{ 1, 4, 0, 0 },		/* RV_SC_FLOAD */
		{ 1, 0, 0, 0 },		/* RV_SC_FSTORE */
		{ 23, 23, 0, 1 },	/* RV_SC_FARITH */
		{ 39, 39, 0, 1 },	/* RV_SC_FDIV_S */
		{ 68, 68, 0, 1 },	/* RV_SC_FDIV_D */
		{ 4, 4, 0, 1 },		/* RV_SC_FMOVE */
		{ 5, 5, 0, 1 },		/* RV_SC_FCMP */
		{ 10, 10, 0, 1 },	/* RV_SC_ITOF */
		{ 9, 9, 0, 1 },		/* RV_SC_FTOI */
		{ 5, 5, 0, 1 },		/* RV_SC_FWIDEN */
		{ 9, 9, 0, 1 },		/* RV_SC_FNARROW */
		{ 1, 0, 0, 0 }		/* RV_SC_BRANCH: not taken */
	},
	4,				/* memory_wait */
	4,				/* memory_hold */
	{
		/* The row of the older class RV_SC_INT: the columns of RV_SC_LOAD and RV_SC_STORE are set. */
		{ 0, 0, 0, 0, 1, 1 }
	}
};

/*
 * Returns the issue rules of the CPU tune names, or NULL when the CPU has no
 * table.
 */
const struct rv_tune *
rv_tune_for(
	enum zc_tune tune)
{
	/* Only the Sukuna RISC processor has a table. */
	if (tune == ZC_TUNE_SUKUNA)
		return &rv_tune_sukuna;

	/* Succeeded: no CPU is tuned for. */
	return NULL;
}
