/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What sysinst tells of its work, in the two forms of report.h.
 *
 * Every line on the standard output is flushed at once, and the standard
 * output is flushed before the standard error is written, so that the two
 * streams keep their order in a pipe.
 */

#include "report.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The longest text of a size, with its unit. */
#define REPORT_SIZE_MAX		32

/* The words of one step: the one a program reads, the sentence a person reads. */
struct report_step_text {
	const char *word;
	const char *sentence;
};

/* Set after -m, or for the sysinst started by an older one; it stays for the life of the process. */
static int report_machine;

/*
 * The plan that is being told to a person: whether its head was written, and
 * the bytes counted so far.  report_plan_end() empties both.
 */
static int report_plan_open;
static uint64_t report_plan_total;

/* The texts of the steps, in the order of enum report_step. */
static const struct report_step_text report_step_texts[] = {
	{ "update", "Checking for updates..." },
	{ "staging", "Unpacking and checking the files..." },
	{ "applying", "Replacing the system files..." },
	{ "kernel", "Installing the kernel..." },
	{ "loader", "Updating the boot loader and the logo..." },
	{ "pruning", "Removing old files..." },
	{ "defaults", "Checking the default packages..." },
	{ "packages", "Updating the packages..." }
};

static void report_size_text(uint64_t size, char *text, size_t capacity);
static void report_plan_head(void);

/*
 * Chooses the form of what is written: the lines for a program (machine set),
 * or the sentences for a person.
 */
void
report_set_machine(
	int machine)
{
	/* The choice holds until the next call. */
	report_machine = machine;
}

/*
 * Tells whether the lines for a program are written.
 */
int
report_is_machine(
	void)
{
	/* The choice made. */
	return report_machine;
}

/*
 * Writes the start of a step of an upgrade.
 */
void
report_step(
	enum report_step step)
{
	/* A program reads the step's word, a person the sentence. */
	if (report_machine)
		printf("STEP %s\n", report_step_texts[step].word);
	else
		printf("%s\n", report_step_texts[step].sentence);
	fflush(stdout);
}

/*
 * Writes the start of the download of a part of the base system, with its size.
 */
void
report_download(
	const char *part,
	const char *tag,
	uint64_t size)
{
	char text[REPORT_SIZE_MAX];

	/* A program is told the step; the bytes that come are told by the download. */
	if (report_machine) {
		printf("STEP download %s %s\n", part, tag);
	} else {
		report_size_text(size, text, sizeof(text));
		printf("Downloading %s %s (%s)...\n", part, tag, text);
	}
	fflush(stdout);
}

/*
 * Writes a warning about something the command went on past.
 */
void
report_warning(
	const char *format,
	...)
{
	va_list arguments;
	FILE *stream;

	/* A program reads a WARN line with the output, a person a message with the errors. */
	if (report_machine) {
		stream = stdout;
		fputs("WARN ", stream);
	} else {
		fflush(stdout);
		stream = stderr;
		fputs("sysinst: warning: ", stream);
	}
	va_start(arguments, format);
	vfprintf(stream, format, arguments);
	va_end(arguments);
	fputc('\n', stream);
	fflush(stream);
}

/*
 * Writes why the boot loader was left as it was.
 */
void
report_loader_kept(
	const char *reason)
{
	/* The upgrade goes on either way. */
	if (report_machine)
		printf("NOTE loader-not-updated: %s\n", reason);
	else
		printf("The boot loader was not updated: %s.\n", reason);
	fflush(stdout);
}

/*
 * Writes that the boot loader was replaced, and where it is.
 */
void
report_loader_updated(
	const char *path)
{
	/* The path is the one in the EFI system partition. */
	if (report_machine)
		printf("NOTE loader-updated: %s\n", path);
	else
		printf("Updated the boot loader (%s).\n", path);
	fflush(stdout);
}

/*
 * Writes that a part of the base system is at the release and stays.
 */
void
report_part_current(
	const char *part,
	const char *tag)
{
	/* The part and the release it is of. */
	if (report_machine)
		printf("%s is at %s\n", part, tag);
	else
		printf("%s is up to date (%s).\n", part, tag);
	fflush(stdout);
}

/*
 * Writes that no release has a part of the base system for this machine.
 */
void
report_part_absent(
	const char *part)
{
	/* A program is told nothing; the part is not in the plan. */
	if (report_machine)
		return;
	printf("No release has the %s for this machine.\n", part);
	fflush(stdout);
}

/*
 * Writes that no installed package has a newer version.
 */
void
report_packages_current(
	void)
{
	/* A person who is reading a plan is not told between its lines. */
	if (report_machine) {
		printf("every installed package is up to date\n");
	} else if (!report_plan_open) {
		printf("Every installed package is up to date.\n");
	}
	fflush(stdout);
}

/*
 * Writes, after a failure that came before the system was changed, that
 * nothing was changed.
 */
void
report_unchanged(
	void)
{
	/* A program reads the exit status. */
	if (report_machine)
		return;
	fflush(stdout);
	fputs("sysinst: nothing was changed\n", stderr);
}

/*
 * Writes how an upgrade ended.
 */
void
report_ending(
	enum report_ending ending)
{
	/* The sentences or the lines of each way of ending. */
	switch (ending) {
	case REPORT_ENDING_CURRENT:
		if (report_machine)
			printf("DONE up-to-date\n");
		else
			printf("The system is up to date.\n");
		break;
	case REPORT_ENDING_UPGRADED:
		if (report_machine)
			printf("DONE upgraded\n");
		else
			printf("The upgrade is complete. No restart is needed.\n");
		break;
	case REPORT_ENDING_RESTART:
		if (report_machine)
			printf("Upgrade complete. Please reboot to run the new kernel.\nDONE reboot-required\n");
		else
			printf("The upgrade is complete. Restart the computer to use it (reboot).\n");
		break;
	case REPORT_ENDING_RESTART_PARTIAL:
		if (report_machine) {
			printf("Upgrade complete. Please reboot to run the new kernel.\nDONE reboot-required\n");
		} else {
			printf("The system was changed, but not every step worked; see the messages above.\n");
			printf("Restart the computer (reboot), then run sysinst upgrade again.\n");
		}
		break;
	}
	fflush(stdout);
}

/*
 * Writes the line of the plan for a part of the base system.
 */
void
report_plan_part(
	const char *part,
	const char *old,
	const char *tag,
	const char *asset,
	uint64_t size,
	int shared)
{
	char text[REPORT_SIZE_MAX];
	int difference;

	/* A program reads the part, the release and the file it comes from. */
	if (report_machine) {
		printf("PLAN %s %s %s\n", part, tag, asset);
		fflush(stdout);
		return;
	}

	/* The versions, which are the same when the release is put in place again. */
	report_plan_head();
	difference = strcmp(old, tag);
	if (difference == 0)
		printf("  %-12s  %s again", part, tag);
	else
		printf("  %-12s  %s -> %s", part, old, tag);

	/* A file that serves two parts is counted for the first of them. */
	if (shared) {
		printf(", in the same file\n");
	} else {
		report_size_text(size, text, sizeof(text));
		printf(", %s\n", text);
		report_plan_total += size;
	}
	fflush(stdout);
}

/*
 * Writes the line of the plan for a default package that the system lacks.
 */
void
report_plan_default(
	const char *name)
{
	/* Its size is not known before the repository is asked. */
	if (report_machine) {
		printf("PLAN default %s\n", name);
	} else {
		report_plan_head();
		printf("  %-12s  a default package, to be installed\n", name);
	}
	fflush(stdout);
}

/*
 * Writes the line of the plan for a package that will be updated, or installed
 * with one that needs it (old is NULL).
 */
void
report_plan_package(
	const char *name,
	const char *old,
	const char *version,
	uint64_t size)
{
	char text[REPORT_SIZE_MAX];

	/* A program reads the name and the version the package will be. */
	if (report_machine) {
		printf("PLAN package %s-%s\n", name, version);
		fflush(stdout);
		return;
	}

	/* The versions and the size of the download. */
	report_plan_head();
	report_size_text(size, text, sizeof(text));
	if (old == NULL)
		printf("  %-12s  new: %s, %s\n", name, version, text);
	else
		printf("  %-12s  %s -> %s, %s\n", name, old, version, text);
	report_plan_total += size;
	fflush(stdout);
}

/*
 * Ends the plan: the total of what will be downloaded, and, for a plan that was
 * only asked for (dry_run), that nothing was changed.
 */
void
report_plan_end(
	int dry_run)
{
	char text[REPORT_SIZE_MAX];

	/* A program reads the lines of the plan, not its end. */
	if (report_machine)
		return;

	/* The total, when some line has a size. */
	if (report_plan_open && report_plan_total > 0U) {
		report_size_text(report_plan_total, text, sizeof(text));
		printf("Total: %s.\n", text);
	}

	/* What a plan that was only asked for comes to. */
	if (dry_run) {
		if (report_plan_open)
			printf("Nothing was changed (-n).\n");
		else
			printf("There is nothing to change.\n");
	}

	/* The next plan starts anew. */
	report_plan_open = 0;
	report_plan_total = 0;
	fflush(stdout);
}

/*
 * Writes a size in bytes, or in KB, MB or GB of 1000 with one decimal, as the
 * desktop writes sizes.
 */
static void
report_size_text(
	uint64_t size,
	char *text,
	size_t capacity)
{
	/* The unit that keeps the number below a thousand. */
	if (size == 1U) {
		snprintf(text, capacity, "1 byte");
	} else if (size < 1000U) {
		snprintf(text, capacity, "%llu bytes", (unsigned long long)size);
	} else if (size < 1000000U) {
		snprintf(text, capacity, "%.1f KB", (double)size / 1000.0);
	} else if (size < 1000000000U) {
		snprintf(text, capacity, "%.1f MB", (double)size / 1000000.0);
	} else {
		snprintf(text, capacity, "%.1f GB", (double)size / 1000000000.0);
	}
}

/* Writes the head of the plan before its first line. */
static void
report_plan_head(
	void)
{
	/* Once for a plan. */
	if (report_plan_open)
		return;
	printf("These will be changed:\n");
	report_plan_open = 1;
}
