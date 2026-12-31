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
void report_loader_not_kept(const char *reason);
void report_loader_advice(const char *text);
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

/*
 * The progress of one download.  begin starts it (what is "kernel TAG" or
 * "NAME VERSION"), progress tells the bytes so far, end closes it: complete
 * says that all came.  On a terminal the line is written over again; elsewhere
 * begin writes the one line there is.  With -m none of the three writes.
 */
void report_progress_begin(const char *what, uint64_t total);
void report_progress(uint64_t done);
void report_progress_end(int complete);

/* Tells whether report_progress() is of any use: a person's terminal. */
int report_on_terminal(void);

/* "fetching NAME-VERSION" for a program; a person is told by the progress. */
void report_package_fetch(const char *name, const char *version);

/* A package that is installed already, and one that has no newer version. */
void report_package_present(const char *name, const char *version);
void report_package_current(const char *name, const char *version);

/* The start and the end of putting one package in place; old is the version it replaces, or NULL. */
void report_package_begin(const char *name, const char *old, const char *version);
void report_package_done(const char *name, const char *old, const char *version);
void report_package_removed(const char *name, const char *version);

/*
 * A row of "list": the version installed, what is available ("-" the newest is
 * installed, "?" not known, else the newer version), and a comment, in which a
 * tab or a line end is written as a blank.  On a person's terminal the rows are
 * a table with a head, and end tells what they come to; anywhere else a row is
 * the four fields with a tab between, and end writes nothing.
 */
void report_row(const char *name, const char *version, const char *available, const char *comment);
void report_rows_end(void);

/* What "update" found, and what "clean" removed. */
void report_found_releases(unsigned count);
void report_found_packages(unsigned long count);
void report_cleaned(unsigned count);

#endif
