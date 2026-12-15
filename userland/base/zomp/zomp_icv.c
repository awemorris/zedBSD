/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ICVs of the OpenMP runtime: the environment variables, the initial
 * data environment, the inheritance by a new team, the environment display,
 * and the helpers every module shares.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "zomp_icv.h"

/*
 * The process's global ICVs.
 *
 * Written once by zomp_icv_init under pthread_once, read-only afterwards;
 * all zero before.
 */
struct zomp_global_icv zomp_global;

/*
 * Fills global with the defaults and the environment's values.
 */
int
zomp_icv_load(
	struct zomp_global_icv *global,
	zomp_env_lookup lookup,
	void *arg,
	int32_t num_procs,
	int32_t levels_supported)
{
	UNUSED_PARAMETER(global);
	UNUSED_PARAMETER(lookup);
	UNUSED_PARAMETER(arg);
	UNUSED_PARAMETER(num_procs);
	UNUSED_PARAMETER(levels_supported);

	ZOMP_STUB();
}

/*
 * Fills zomp_global from the process environment, once.
 */
void
zomp_icv_init(
	int32_t levels_supported)
{
	UNUSED_PARAMETER(levels_supported);

	ZOMP_STUB();
}

/*
 * Copies the initial task's ICVs.
 */
void
zomp_icv_initial_task(
	struct zomp_task_icv *icv)
{
	UNUSED_PARAMETER(icv);

	ZOMP_STUB();
}

/*
 * Makes the ICVs of an implicit task of a new team.
 */
void
zomp_icv_child(
	struct zomp_task_icv *child,
	const struct zomp_task_icv *parent,
	uint32_t team_size)
{
	UNUSED_PARAMETER(child);
	UNUSED_PARAMETER(parent);
	UNUSED_PARAMETER(team_size);

	ZOMP_STUB();
}

/*
 * Writes the OpenMP environment display.
 */
void
zomp_icv_display(
	const struct zomp_global_icv *global,
	const struct zomp_task_icv *task,
	int verbose,
	FILE *out)
{
	UNUSED_PARAMETER(global);
	UNUSED_PARAMETER(task);
	UNUSED_PARAMETER(verbose);
	UNUSED_PARAMETER(out);

	ZOMP_STUB();
}

/*
 * Reports a fatal condition of the runtime on the standard error and aborts.
 */
void
zomp_fatal(
	const char *format,
	...)
{
	va_list arguments;

	/* Writes the one line that says why the program stops. */
	va_start(arguments, format);
	fputs("libzomp: ", stderr);
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);

	/* Stops the program: the runtime cannot go on correctly. */
	abort();
}

/*
 * Lets a polling thread give way to others now and then.
 */
void
zomp_spin_hint(
	uint32_t iteration)
{
	UNUSED_PARAMETER(iteration);

	ZOMP_STUB();
}
