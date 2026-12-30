/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What sysinst tells of its work.
 *
 * Every line about the progress and the end of a command is written here, in
 * one of two forms: sentences for a person (the default), or, after "sysinst
 * -m", the lines that other programs read.  The second form is a contract
 * (sysinst(8)): a line of it is never changed, only added.  No sentence for a
 * person starts with a word of that form (STEP, BYTES, PLAN, WARN, NOTE, DONE,
 * FAIL), so that a program that forgets -m does not take one for the other.
 */

#ifndef USERLAND_BASE_SYSINST_REPORT_H
#define USERLAND_BASE_SYSINST_REPORT_H

#include <stdint.h>

/* The environment variable that tells the sysinst an upgrade brought to write sentences; without it that one writes lines. */
#define REPORT_ENVIRONMENT	"SYSINST_OUTPUT"
#define REPORT_ENVIRONMENT_PERSON	"person"

/* The steps of an upgrade. */
enum report_step {
	REPORT_STEP_UPDATE,
	REPORT_STEP_STAGING,
	REPORT_STEP_APPLYING,
	REPORT_STEP_KERNEL,
	REPORT_STEP_LOADER,
	REPORT_STEP_PRUNING,
	REPORT_STEP_DEFAULTS,
	REPORT_STEP_PACKAGES
};

/* How an upgrade that is told to have ended did. */
enum report_ending {
	/* Nothing was newer. */
	REPORT_ENDING_CURRENT,

	/* Only packages changed. */
	REPORT_ENDING_UPGRADED,

	/* The kernel or the root file system was put in place. */
	REPORT_ENDING_RESTART,

	/* The same, and a later step failed. */
	REPORT_ENDING_RESTART_PARTIAL
};

void report_set_machine(int machine);
int report_is_machine(void);

void report_step(enum report_step step);
void report_download(const char *part, const char *tag, uint64_t size);
void report_warning(const char *format, ...);
void report_loader_kept(const char *reason);
void report_loader_updated(const char *path);
void report_part_current(const char *part, const char *tag);
void report_part_absent(const char *part);
void report_packages_current(void);
void report_unchanged(void);
void report_ending(enum report_ending ending);

/*
 * The plan: a line for each thing that will change, then the end of it.
 * old is the version installed, or NULL when the package is new (a part whose
 * version is not known is given "unknown").  shared says that the part is in
 * the file counted for the part before it.
 */
void report_plan_part(const char *part, const char *old, const char *tag, const char *asset, uint64_t size, int shared);
void report_plan_default(const char *name);
void report_plan_package(const char *name, const char *old, const char *version, uint64_t size);
void report_plan_end(int dry_run);

#endif
