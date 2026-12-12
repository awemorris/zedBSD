/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How the Updates page reads what sysinst prints (updates-check.h).
 *
 * The check keeps only what the page decides on: the AVAILABLE field of the
 * kernel and of the root file system, and how many packages are to be
 * updated or installed.  A line that does not have the shape of a row is
 * not one, and is left out; the exit status of the command is what tells a
 * check that failed.
 */

#include "updates-check.h"

#include <string.h>

/* A word of the progress of "sysinst upgrade" and the kind of line it makes. */
struct se_step_word {
	const char *text;
	unsigned kind;
};

/*
 * The steps that stand alone on their line.
 *
 * "checking" is the word the earlier sysinst printed for what "update" is
 * now; both are read so that the page works with either.
 */
static const struct se_step_word se_step_words[] = {
	{ "update", SE_LINE_UPDATE },
	{ "checking", SE_LINE_UPDATE },
	{ "staging", SE_LINE_STAGING },
	{ "applying", SE_LINE_APPLYING },
	{ "kernel", SE_LINE_KERNEL },
	{ "pruning", SE_LINE_PRUNING },
	{ "defaults", SE_LINE_DEFAULTS },
	{ "packages", SE_LINE_PACKAGES },
	{ NULL, SE_LINE_IGNORED }
};

/* The words after which what is being downloaded follows ("download kernel TAG", "downloading TAG"). */
static const char *const se_download_words[] = {
	"download ",
	"downloading ",
	NULL
};

/* The field of a row that is not an update: "-" is the newest installed, "?" is not known. */
static const char se_check_newest[] = "-";
static const char se_check_unknown[] = "?";

static void se_check_copy(char *out, size_t capacity, const char *start, size_t length);
static void se_check_count_package(struct se_check *check, const char *available);

/*
 * Empties a check before the output of a command is read into it.
 */
void
se_check_reset(
	struct se_check *check)
{
	/* Nothing is known yet. */
	memset(check, 0, sizeof(*check));
}

/*
 * Reads one line of "sysinst list -u" into a check.
 *
 * A row of the kernel or the root file system keeps its AVAILABLE field.
 * A row of any other name is a package, counted when a newer version is
 * there or it is missing.
 */
void
se_check_line(
	struct se_check *check,
	const char *line)
{
	const char *version;
	const char *available;
	const char *end;
	char text[SE_CHECK_TEXT];
	size_t name_length;
	size_t available_length;
	int same;

	/* The first field ends at a tab; a line without one is not a row. */
	version = strchr(line, '\t');
	if (version == NULL)
		return;
	name_length = (size_t)(version - line);
	version++;

	/* The second field ends at a tab too. */
	available = strchr(version, '\t');
	if (available == NULL)
		return;
	available++;

	/* The third field ends at a tab or the line's end (the comment may be left out). */
	end = strchr(available, '\t');
	if (end == NULL)
		end = available + strlen(available);
	available_length = (size_t)(end - available);

	/* The kernel's row (the name is six characters, which is checked before they are compared). */
	same = 1;
	if (name_length == 6U)
		same = strncmp(line, "kernel", 6U);
	if (same == 0) {
		se_check_copy(check->kernel, sizeof(check->kernel), available, available_length);
		return;
	}

	/* The root file system's row. */
	same = 1;
	if (name_length == 6U)
		same = strncmp(line, "rootfs", 6U);
	if (same == 0) {
		se_check_copy(check->rootfs, sizeof(check->rootfs), available, available_length);
		return;
	}

	/* A package's row. */
	se_check_copy(text, sizeof(text), available, available_length);
	se_check_count_package(check, text);
}

/*
 * Reports what a check came to once its command ended without failing.
 *
 * It is unknown when the kernel's or the root file system's AVAILABLE is
 * "?", for sysinst could not tell whether there is a release.  Otherwise
 * it is available when either part has a newer tag (the root file system's
 * is the one named, the kernel's when that is the only one) or a package is
 * to be updated or installed, and current when nothing is.  The tag is
 * empty when only packages are to be updated.
 */
unsigned
se_check_result(
	const struct se_check *check,
	char *tag,
	size_t capacity,
	unsigned *packages)
{
	int kernel_unknown;
	int rootfs_unknown;
	int kernel_newest;
	int rootfs_newest;
	int part_is_newer;

	/* The packages are counted whatever the base system says. */
	*packages = check->packages;
	if (capacity != 0U)
		tag[0] = '\0';

	/* A part that cannot be told is not a check that worked. */
	kernel_unknown = strcmp(check->kernel, se_check_unknown);
	rootfs_unknown = strcmp(check->rootfs, se_check_unknown);
	if (kernel_unknown == 0 || rootfs_unknown == 0)
		return SE_CHECK_UNKNOWN;

	/* The tag shown is the root file system's when it has one, else the kernel's. */
	part_is_newer = 0;
	rootfs_newest = strcmp(check->rootfs, se_check_newest);
	kernel_newest = strcmp(check->kernel, se_check_newest);
	if (check->rootfs[0] != '\0' && rootfs_newest != 0) {
		part_is_newer = 1;
		se_check_copy(tag, capacity, check->rootfs, strlen(check->rootfs));
	} else if (check->kernel[0] != '\0' && kernel_newest != 0) {
		part_is_newer = 1;
		se_check_copy(tag, capacity, check->kernel, strlen(check->kernel));
	}

	/* Something is to be installed: a part or a package. */
	if (part_is_newer)
		return SE_CHECK_AVAILABLE;
	if (check->packages != 0U)
		return SE_CHECK_AVAILABLE;

	/* Succeeded: nothing is newer. */
	return SE_CHECK_CURRENT;
}

/*
 * Tells what kind of line "sysinst upgrade" printed.
 *
 * argument is set to what follows the word of the line (the release being
 * downloaded, the text of a warning, a step this page has no name for) and
 * is left alone for the kinds that carry nothing.  A line of the progress of
 * the download (a step that is a number, BYTES) and anything else is
 * ignored.
 */
unsigned
se_upgrade_line(
	const char *line,
	const char **argument)
{
	const struct se_step_word *word;
	const char *step;
	size_t length;
	int same;
	unsigned index;

	/* The ends of the run. */
	same = strcmp(line, "DONE up-to-date");
	if (same == 0)
		return SE_LINE_DONE_CURRENT;
	same = strcmp(line, "DONE upgraded");
	if (same == 0)
		return SE_LINE_DONE_UPGRADED;
	same = strcmp(line, "DONE reboot-required");
	if (same == 0)
		return SE_LINE_DONE_REBOOT;

	/* A step that went wrong without ending the run. */
	same = strncmp(line, "WARN ", 5U);
	if (same == 0) {
		*argument = line + 5;
		return SE_LINE_WARN;
	}

	/* What is not a step is not told. */
	same = strncmp(line, "STEP ", 5U);
	if (same != 0)
		return SE_LINE_IGNORED;
	step = line + 5;

	/* The steps of the download are numbers; the page shows what is downloaded instead. */
	if (step[0] >= '0' && step[0] <= '9')
		return SE_LINE_IGNORED;

	/* A step that stands alone. */
	for (word = se_step_words;
	     word->text != NULL;
	     word++) {
		same = strcmp(step, word->text);
		if (same == 0)
			return word->kind;
	}

	/* A download, with what it downloads after the word. */
	for (index = 0;
	     se_download_words[index] != NULL;
	     index++) {
		length = strlen(se_download_words[index]);
		same = strncmp(step, se_download_words[index], length);
		if (same == 0) {
			*argument = step + length;
			return SE_LINE_DOWNLOAD;
		}
	}

	/* A step this page has no name for. */
	*argument = step;
	return SE_LINE_STEP_OTHER;
}

/*
 * Copies a field into a buffer, cut where the buffer ends.
 */
static void
se_check_copy(
	char *out,
	size_t capacity,
	const char *start,
	size_t length)
{
	/* A buffer with no room keeps nothing. */
	if (capacity == 0U)
		return;

	/* The field, cut to what fits with its end. */
	if (length > capacity - 1U)
		length = capacity - 1U;
	memcpy(out, start, length);
	out[length] = '\0';
}

/*
 * Counts a package whose AVAILABLE field is a newer version or "missing".
 */
static void
se_check_count_package(
	struct se_check *check,
	const char *available)
{
	int newest;
	int unknown;

	/* "-" is the newest installed, "?" is not known, and a field that is empty says nothing. */
	newest = strcmp(available, se_check_newest);
	unknown = strcmp(available, se_check_unknown);
	if (available[0] == '\0' || newest == 0 || unknown == 0)
		return;

	/* A newer version, or "missing" for a default package that is not installed, is offered as an update. */
	check->packages++;
}
