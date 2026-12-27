/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Counts for a measuring build only (JSB_COUNT), written to standard error
 * once in a while as cumulative lines.  Never part of a build that is given out.
 */

#ifndef VM_JIT_COUNT_H
#define VM_JIT_COUNT_H

#include <stdint.h>

#ifdef JSB_COUNT
extern uint64_t jsb_call[8];		/* calls of script functions: machine code, too few calls yet, refused or too long, old generation, a stub's first */
extern uint64_t jsb_step[256];		/* exits to the step by opcode */
extern uint64_t jsb_inside[256];	/* what the machine code calls by opcode */
extern uint64_t jsb_deopt[256][4];	/* exits of versions by opcode: operand, result double, loop, outcome given up */
extern uint64_t jsb_refuse[16];		/* the optimizing compiler's refusals by reason */
extern uint64_t jsb_refuse_op[256];	/* and by the opcode of reason 6 */
extern uint64_t jsb_epoch, jsb_epoch_why[8], jsb_sim[3][4];
struct vm_object;
void jsb_mark_chain(const struct vm_object *object);
int jsb_changed(const struct vm_object *object, unsigned why);
extern uint64_t jsb_ic2[2][5][8];
extern uint64_t jsb_ic[4][32];		/* what the caches met: get, put, global */
#define JSB(x) (void)(x)
#else
#define JSB(x) (void)0
#endif

#endif
