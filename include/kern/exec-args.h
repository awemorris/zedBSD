/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel copy of the argument and environment vectors of an exec.
 *
 * The strings of both vectors are read from user memory into one block that
 * grows as the strings arrive, so a call with a few short arguments takes a
 * small block and a call with a large command line takes only what it needs.
 * The pointer tables handed to the loader are built once, after both vectors
 * are in.
 */

#ifndef KERN_KERN_EXEC_ARGS_H
#define KERN_KERN_EXEC_ARGS_H

#include <stddef.h>
#include <stdint.h>

/*
 * One exec's copied argument and environment vectors.
 *
 * The object lives on the stack of the system call that reads the vectors
 * and owns the blocks it points to until exec_args_release() runs.  A zero
 * object (after exec_args_init) owns nothing and is safe to release.
 *
 * Items are recorded in the order they arrive: every argument first, then
 * every environment string.  argv and envp point into table once
 * exec_args_finish() has built it, and are NULL before that.
 */
struct exec_args {
	/* The block that holds the copied strings, and its size in bytes. */
	char *strings;
	size_t capacity;

	/* How many bytes of the block hold strings. */
	size_t used;

	/*
	 * The offset in the block where each item's string starts, argument
	 * items first.  Offsets stay valid when the block moves.
	 */
	size_t *offsets;
	size_t offset_capacity;
	size_t item_count;

	/* How many arguments and how many environment strings were copied. */
	size_t argc;
	size_t envc;

	/* Which vectors have been copied already. */
	int argv_copied;
	int envp_copied;

	/* The tables for the loader, built by exec_args_finish(). */
	char **table;
	char **argv;
	char **envp;
};

/*
 * Prepares an object that owns nothing.
 */
void
exec_args_init(
	struct exec_args *args);

/*
 * Copies one NULL-terminated string vector from user memory.
 *
 * The argument vector must be copied first, then the environment vector.
 * An absent address is an error for the argument vector unless optional is
 * set, and an empty argument vector is EINVAL.  The strings and the pointer
 * tables together must fit KERN_ARG_MAX, counted as the user's pointer size
 * per entry plus the terminating null of each vector, or E2BIG is reported.
 */
int
exec_args_copy_vector(
	struct exec_args *args,
	uintptr_t address,
	int is_environment,
	int optional);

/*
 * Builds the pointer tables once both vectors have been copied.
 *
 * On success argv and envp point at NULL-terminated tables whose entries
 * point into the copied strings.
 */
int
exec_args_finish(
	struct exec_args *args);

/*
 * Gives back everything the object owns.
 */
void
exec_args_release(
	struct exec_args *args);

#endif
