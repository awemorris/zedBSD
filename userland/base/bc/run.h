/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the trees of bc and writes what its statements answer.
 */

#ifndef KERN_BC_RUN_H
#define KERN_BC_RUN_H

#include "userland/base/bc/array.h"
#include "userland/base/bc/decimal.h"
#include "userland/base/bc/program.h"

#include <stddef.h>

/* One variable of the program. */
struct bc_variable {
	char *name;
	struct bc_decimal value;
};

/* One array of the program; its name is apart from the variables'. */
struct bc_named_array {
	char *name;
	struct bc_array array;
};

/*
 * The state of the program from one line to the next: the variables, the
 * arrays, the functions, scale, ibase and obase, the column of the output
 * line, the source of the lines being run, and whether a statement failed.
 * While functions run it also holds the value being returned and how deep
 * the calls and the evaluation are.
 */
struct bc_machine {
	struct bc_variable *variables;
	size_t count;
	size_t capacity;
	struct bc_named_array *arrays;
	size_t array_count;
	size_t array_capacity;
	struct bc_function *functions;
	struct bc_decimal returned;
	unsigned depth;		/* of calls */
	unsigned nesting;	/* of statements and expressions, over all calls */
	int library;		/* the functions defined now are the library's */
	size_t scale;
	unsigned ibase;
	unsigned obase;
	size_t column;
	const char *source;
	int failed;
};

void bc_machine_init(struct bc_machine *machine);
void bc_machine_free(struct bc_machine *machine);

/*
 * Runs the statements of a line, taking the functions they define.  Returns 0
 * to go on and -1 when a statement failed, which is reported and ends the
 * line.
 */
int bc_run(struct bc_machine *machine, struct bc_node *tree);

/* Stops the run at its next statement; a signal handler may call this. */
void bc_run_interrupt(void);

#endif
