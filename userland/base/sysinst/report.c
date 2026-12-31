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
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* The longest text of a size, with its unit. */
#define REPORT_SIZE_MAX		32

/* The longest name of what is downloaded, and the longest line of its progress. */
#define REPORT_WHAT_MAX		256
#define REPORT_LINE_MAX		384

/* The width of a terminal that does not tell its own, and how often a line of progress is written over, in ms. */
#define REPORT_WIDTH_DEFAULT	80
#define REPORT_PERIOD_MS	200

/*
 * The bytes of a row of the table of "list" before its comment (the name and
 * the two versions, each with the blank after it), and the shortest comment
 * that is worth its column.
 */
#define REPORT_ROW_FIXED	57
#define REPORT_COMMENT_MIN	10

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

/*
 * The download whose line is being written over on a terminal: whether there is
 * one, its name, its whole and done bytes, the bytes of the text on the line
 * now, and when it was last written.  report_progress_begin() fills them and
 * report_progress_end() ends it.
 */
static int report_progress_active;
static char report_progress_what[REPORT_WHAT_MAX];
static uint64_t report_progress_total;
static uint64_t report_progress_done;
static size_t report_progress_length;
static uint64_t report_progress_time;

/*
 * The table of "list" on a terminal: the rows written, those with a newer
 * version and those whose newer version is not known, and the bytes a comment
 * may take (0 when there is no column for it).  The first row sets the width
 * and writes the head; report_rows_end() ends the table.
 */
static unsigned report_rows;
static unsigned report_rows_newer;
static unsigned report_rows_unknown;
static size_t report_rows_comment;

/* The texts of the steps, in the order of enum report_step. */
static const struct report_step_text report_step_texts[] = {
	{ "update", "Checking for updates..." },
	{ "staging", "Unpacking and checking the files..." },
	{ "applying", "Replacing the system files..." },
	{ "kernel", "Installing the kernel..." },
	{ "loader", "Updating the boot loader..." },
	{ "pruning", "Removing old files..." },
	{ "defaults", "Checking the default packages..." },
	{ "packages", "Updating the packages..." }
};

static void report_size_text(uint64_t size, char *text, size_t capacity);
static void report_plan_head(void);
static void report_progress_draw(void);
static uint64_t report_milliseconds(void);
static int report_width(void);
static void report_field(const char *text, size_t length);
static void report_rows_head(void);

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
	char what[REPORT_WHAT_MAX];

	/* A program is told the step; the bytes that come are told by the download. */
	if (report_machine) {
		printf("STEP download %s %s\n", part, tag);
		fflush(stdout);
		return;
	}

	/* A person is told by the progress of the download. */
	snprintf(what, sizeof(what), "%s %s", part, tag);
	report_progress_begin(what, size);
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
 * Writes why the boot loader being replaced was not kept as BOOTX64.OLD.
 */
void
report_loader_not_kept(
	const char *reason)
{
	/* The upgrade goes on either way. */
	if (report_machine)
		printf("NOTE loader-not-kept: %s\n", reason);
	else
		printf("The previous boot loader was not kept: %s.\n", reason);
	fflush(stdout);
}

/*
 * Writes what to do about a boot loader that was not brought to the kernel's
 * release.
 */
void
report_loader_advice(
	const char *text)
{
	/* The text is one line. */
	if (report_machine)
		printf("NOTE loader-advice: %s\n", text);
	else
		printf("%s\n", text);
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
 * Starts the progress of one download: its line on a terminal, and elsewhere
 * the one line that tells it.
 */
void
report_progress_begin(
	const char *what,
	uint64_t total)
{
	char text[REPORT_SIZE_MAX];
	int terminal;

	/* A program is told by the lines of the download itself. */
	if (report_machine)
		return;

	/* A pipe or a file gets one line, and nothing is written over. */
	terminal = report_on_terminal();
	if (!terminal) {
		report_size_text(total, text, sizeof(text));
		printf("Downloading %s (%s)...\n", what, text);
		fflush(stdout);
		return;
	}

	/* The line starts at nothing downloaded. */
	snprintf(report_progress_what, sizeof(report_progress_what), "%s", what);
	report_progress_total = total;
	report_progress_done = 0;
	report_progress_length = 0;
	report_progress_active = 1;
	report_progress_draw();
}

/*
 * Tells the bytes downloaded so far.
 */
void
report_progress(
	uint64_t done)
{
	uint64_t now;

	/* Only a line that is being written over changes. */
	if (!report_progress_active)
		return;

	/* A download is never told to be more than it is. */
	if (done > report_progress_total)
		done = report_progress_total;
	report_progress_done = done;

	/* The line is not written too often, but the whole is always written. */
	now = report_milliseconds();
	if (done < report_progress_total && now - report_progress_time < REPORT_PERIOD_MS)
		return;
	report_progress_draw();
}

/*
 * Ends the progress of a download: complete says that all of it came.  The line
 * that is there stays, and what follows starts on the next one.
 */
void
report_progress_end(
	int complete)
{
	/* Only a line that is being written over has to be ended. */
	if (!report_progress_active)
		return;

	/* A whole download is shown whole. */
	if (complete) {
		report_progress_done = report_progress_total;
		report_progress_draw();
	}
	fputc('\n', stdout);
	fflush(stdout);
	report_progress_active = 0;
}

/*
 * Tells whether a person's terminal is written to, where a line can be written
 * over.
 */
int
report_on_terminal(
	void)
{
	int terminal;

	/* A program reads its lines, wherever they go. */
	if (report_machine)
		return 0;

	/* The standard output is what the lines are written to. */
	terminal = isatty(STDOUT_FILENO);
	if (terminal)
		return 1;
	return 0;
}

/*
 * Writes that a package file is being fetched.
 */
void
report_package_fetch(
	const char *name,
	const char *version)
{
	/* A person is told by the progress of the download. */
	if (!report_machine)
		return;
	printf("fetching %s-%s\n", name, version);
	fflush(stdout);
}

/*
 * Writes that a package is installed already.
 */
void
report_package_present(
	const char *name,
	const char *version)
{
	/* The package stays as it is. */
	if (report_machine)
		printf("%s-%s is already installed\n", name, version);
	else
		printf("%s %s is already installed.\n", name, version);
	fflush(stdout);
}

/*
 * Writes that a package has no newer version.
 */
void
report_package_current(
	const char *name,
	const char *version)
{
	/* Nothing is to be done. */
	if (report_machine)
		printf("%s-%s is up to date\n", name, version);
	else
		printf("%s %s is up to date.\n", name, version);
	fflush(stdout);
}

/*
 * Writes that a package is being put in place, as the version it becomes.
 */
void
report_package_begin(
	const char *name,
	const char *old,
	const char *version)
{
	/* A program is told only when the package is in place. */
	if (report_machine)
		return;
	if (old == NULL)
		printf("Installing %s %s...\n", name, version);
	else
		printf("Updating %s %s -> %s...\n", name, old, version);
	fflush(stdout);
}

/*
 * Writes that a package is in place.
 */
void
report_package_done(
	const char *name,
	const char *old,
	const char *version)
{
	/* A new package, or one that replaced another version. */
	if (report_machine) {
		if (old == NULL)
			printf("installed %s-%s\n", name, version);
		else
			printf("updated %s %s -> %s\n", name, old, version);
	} else {
		if (old == NULL)
			printf("Installed %s %s.\n", name, version);
		else
			printf("Updated %s %s -> %s.\n", name, old, version);
	}
	fflush(stdout);
}

/*
 * Writes that a package was removed.
 */
void
report_package_removed(
	const char *name,
	const char *version)
{
	/* The version is "?" when the record could not be read. */
	if (report_machine)
		printf("removed %s-%s\n", name, version);
	else
		printf("Removed %s %s.\n", name, version);
	fflush(stdout);
}

/*
 * Writes one row of "list".
 */
void
report_row(
	const char *name,
	const char *version,
	const char *available,
	const char *comment)
{
	const char *shown;
	size_t length;
	int terminal;
	int current;
	int unknown;

	/* Anywhere but a person's terminal a row is its four fields, the comment whole. */
	terminal = report_on_terminal();
	if (!terminal) {
		printf("%s\t%s\t%s\t", name, version, available);
		report_field(comment, strlen(comment));
		putchar('\n');
		fflush(stdout);
		return;
	}

	/* The head comes before the first row. */
	if (report_rows == 0U)
		report_rows_head();

	/* What is available is told in words, and counted for the end of the table. */
	current = strcmp(available, "-");
	unknown = strcmp(available, "?");
	shown = available;
	report_rows++;
	if (current == 0) {
		shown = "up to date";
	} else if (unknown == 0) {
		shown = "not known";
		report_rows_unknown++;
	} else {
		report_rows_newer++;
	}

	/* Without a comment column the row ends at what is available. */
	if (report_rows_comment == 0U) {
		printf("%-20s %-17s %s\n", name, version, shown);
		fflush(stdout);
		return;
	}

	/* As much of the comment as the width holds, not cut inside a character of UTF-8. */
	length = strlen(comment);
	if (length > report_rows_comment) {
		length = report_rows_comment;
		while (length > 0U && ((unsigned char)comment[length] & 0xc0U) == 0x80U)
			length--;
	}
	printf("%-20s %-17s %-17s ", name, version, shown);
	report_field(comment, length);
	putchar('\n');
	fflush(stdout);
}

/*
 * Ends the rows of "list": on a terminal, what they come to.
 */
void
report_rows_end(
	void)
{
	/* A table with no row, and rows that are not a table, say nothing. */
	if (report_rows == 0U)
		return;

	/* The updates, then what could not be told. */
	if (report_rows_newer == 1U)
		printf("1 update is available (sysinst upgrade).\n");
	else if (report_rows_newer > 1U)
		printf("%u updates are available (sysinst upgrade).\n", report_rows_newer);
	if (report_rows_unknown > 0U)
		printf("Some are not known; sysinst list -u asks the repositories.\n");
	if (report_rows_newer == 0U && report_rows_unknown == 0U)
		printf("Everything is up to date.\n");
	fflush(stdout);

	/* The next table starts anew. */
	report_rows = 0;
	report_rows_newer = 0;
	report_rows_unknown = 0;
}

/*
 * Writes how many releases "update" found for this machine.
 */
void
report_found_releases(
	unsigned count)
{
	/* One release, or more. */
	if (report_machine)
		printf("releases: %u for this machine\n", count);
	else if (count == 1U)
		printf("Found 1 release for this machine.\n");
	else
		printf("Found %u releases for this machine.\n", count);
	fflush(stdout);
}

/*
 * Writes how many packages the repository has.
 */
void
report_found_packages(
	unsigned long count)
{
	/* One package, or more. */
	if (report_machine)
		printf("index: %lu packages\n", count);
	else if (count == 1UL)
		printf("Found 1 package in the repository.\n");
	else
		printf("Found %lu packages in the repository.\n", count);
	fflush(stdout);
}

/*
 * Writes how many downloaded files "clean" removed.
 */
void
report_cleaned(
	unsigned count)
{
	/* A person is told when there was nothing. */
	if (report_machine)
		printf("removed %u files\n", count);
	else if (count == 0U)
		printf("There was nothing to remove.\n");
	else if (count == 1U)
		printf("Removed 1 downloaded file.\n");
	else
		printf("Removed %u downloaded files.\n", count);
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

/*
 * Writes the line of the download over the one there: as much of it as the
 * width of the terminal holds, with blanks over what a longer one left.
 */
static void
report_progress_draw(
	void)
{
	char done_text[REPORT_SIZE_MAX];
	char total_text[REPORT_SIZE_MAX];
	char line[REPORT_LINE_MAX];
	size_t limit;
	size_t length;
	size_t covered;
	unsigned percent;
	int width;

	/* The width is read each time, so that a window made narrower is followed. */
	width = report_width();

	/* The last column is left free, as writing it wraps on some terminals. */
	limit = (size_t)width - 1U;

	/* How far it is; a download of nothing is whole. */
	percent = 100;
	if (report_progress_total > 0U)
		percent = (unsigned)(report_progress_done * 100U / report_progress_total);
	report_size_text(report_progress_done, done_text, sizeof(done_text));
	report_size_text(report_progress_total, total_text, sizeof(total_text));

	/* The longest of the three texts that fits, or the shortest. */
	snprintf(line, sizeof(line), "Downloading %s: %s of %s (%u%%)", report_progress_what, done_text, total_text, percent);
	length = strlen(line);
	if (length > limit) {
		snprintf(line, sizeof(line), "%s of %s (%u%%)", done_text, total_text, percent);
		length = strlen(line);
	}
	if (length > limit) {
		snprintf(line, sizeof(line), "%u%%", percent);
		length = strlen(line);
	}

	/* The line, and blanks over the rest of the one before it, which the width may have shortened. */
	fputc('\r', stdout);
	fputs(line, stdout);
	covered = report_progress_length;
	if (covered > limit)
		covered = limit;
	while (covered > length) {
		fputc(' ', stdout);
		covered--;
	}
	fflush(stdout);
	report_progress_length = length;
	report_progress_time = report_milliseconds();
}

/* Reads the clock that does not go back, in milliseconds. */
static uint64_t
report_milliseconds(
	void)
{
	struct timespec now;
	int error;

	/* A clock that cannot be read reads as zero; the whole of a download is still written at its end. */
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		return 0;

	/* Succeeded: the time in milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Reads the width of the terminal, or gives 80 when it does not tell. */
static int
report_width(
	void)
{
	struct winsize size;
	int error;

	/* A terminal that fails to answer, or answers nothing. */
	error = ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
	if (error != 0 || size.ws_col == 0)
		return REPORT_WIDTH_DEFAULT;

	/* Succeeded: the columns of the terminal. */
	return size.ws_col;
}

/* Writes the first bytes of a text, each tab or line end among them as a blank, so that a row keeps its fields. */
static void
report_field(
	const char *text,
	size_t length)
{
	size_t i;

	/* Each byte. */
	for (i = 0; i < length; i++) {
		if (text[i] == '\t' || text[i] == '\n' || text[i] == '\r')
			putchar(' ');
		else
			putchar(text[i]);
	}
}

/* Writes the head of the table of "list", and chooses whether it has a column for the comments. */
static void
report_rows_head(
	void)
{
	int room;

	/* The last column of the terminal is left free. */
	room = report_width() - 1 - REPORT_ROW_FIXED;
	report_rows_comment = 0;
	if (room >= REPORT_COMMENT_MIN)
		report_rows_comment = (size_t)room;

	/* The head, with the column or without it. */
	if (report_rows_comment == 0U)
		printf("%-20s %-17s %s\n", "NAME", "INSTALLED", "AVAILABLE");
	else
		printf("%-20s %-17s %-17s %s\n", "NAME", "INSTALLED", "AVAILABLE", "COMMENT");
}
