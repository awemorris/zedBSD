/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The unzip program: lists (-l), tests (-t), writes to standard output (-p)
 * or extracts the entries of a ZIP archive.
 *
 *	unzip [-l | -t | -p] [-n | -o] [-q] [-j] [-O charset] [-d directory] archive [pattern ...]
 *
 * A pattern is a shell pattern compared with each entry's path and with the
 * directories it is in, so that naming a directory takes what is under it.
 * Extraction writes one line per item on standard output, at once, so that a
 * program reading it can show the progress.
 */

#include "userland/base/unzip/unzip.h"

#include <errno.h>
#include <fnmatch.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* What one run does with the entries. */
enum unzip_mode {
	UNZIP_MODE_EXTRACT,
	UNZIP_MODE_LIST,
	UNZIP_MODE_TEST,
	UNZIP_MODE_PIPE
};

/*
 * One run's command line: the mode, the options of the destination, and the
 * patterns with whether each matched any entry.
 */
struct unzip_run {
	enum unzip_mode mode;
	struct unzip_options options;
	int charset;
	const char *directory;
	const char *path;
	char **patterns;
	int pattern_count;
	char *used;
};

static int parse_arguments(struct unzip_run *run, int argc, char **argv);
static int usage(void);
static int run_list(struct unzip_run *run, const struct unzip_archive *archive);
static int run_read(struct unzip_run *run, const struct unzip_archive *archive);
static int read_one(struct unzip_run *run, const struct unzip_archive *archive, const struct unzip_entry *entry);
static int run_extract(struct unzip_run *run, const struct unzip_archive *archive);
static int extract_one(struct unzip_run *run, struct unzip_place *place, const struct unzip_archive *archive, const struct unzip_entry *entry);
static int selected(struct unzip_run *run, const struct unzip_entry *entry);
static int match_patterns(struct unzip_run *run, const char *name);
static int report_unmatched(const struct unzip_run *run);
static int output_sink(void *context, const unsigned char *bytes, size_t count);
static int rank(int status);

/*
 * Runs unzip.
 */
int
main(
	int argc,
	char **argv)
{
	struct unzip_run run;
	struct unzip_archive archive;
	int status;
	int one;
	int error;

	/* Patterns and dates follow the user's locale, and each line goes out at once. */
	(void)setlocale(LC_ALL, "");
	(void)setvbuf(stdout, NULL, _IOLBF, BUFSIZ);

	/* The command line. */
	memset(&run, 0, sizeof(run));
	status = parse_arguments(&run, argc, argv);
	if (status != UNZIP_SUCCESS)
		return status;

	/* The archive's directory and names. */
	status = unzip_open(&archive, run.path);
	if (status != UNZIP_SUCCESS) {
		unzip_close(&archive);
		return status;
	}
	status = unzip_names(&archive, run.charset);
	if (status != UNZIP_SUCCESS) {
		unzip_report("names", "out of memory");
		unzip_close(&archive);
		return status;
	}

	/* Which patterns found something. */
	run.used = calloc((size_t)run.pattern_count + 1U, 1);
	if (run.used == NULL) {
		unzip_report(run.path, "out of memory");
		unzip_close(&archive);
		return UNZIP_FAILED;
	}

	/* What was asked. */
	if (run.mode == UNZIP_MODE_LIST)
		status = run_list(&run, &archive);
	else if (run.mode == UNZIP_MODE_EXTRACT)
		status = run_extract(&run, &archive);
	else
		status = run_read(&run, &archive);

	/* Patterns that matched nothing are worth a warning. */
	one = report_unmatched(&run);
	status = unzip_worse(status, one);
	free(run.used);
	unzip_close(&archive);

	/* Lines that could not be written fail the run too. */
	error = fflush(stdout);
	if (error == 0)
		error = ferror(stdout);
	if (error != 0) {
		one = UNZIP_FAILED;
		if (errno == ENOSPC)
			one = UNZIP_DISK_FULL;
		status = unzip_worse(status, one);
	}

	/* Reports the worst thing that happened. */
	return status;
}

/*
 * Orders two exit statuses and reports the worse one.
 *
 * A full disk is worst, then a damaged archive, then an entry that failed,
 * then a warning.
 */
int
unzip_worse(
	int status,
	int other)
{
	int first;
	int second;

	first = rank(status);
	second = rank(other);

	/* The higher rank wins. */
	if (second > first)
		return other;

	/* The first one stands. */
	return status;
}

/*
 * Writes a name from an archive, with the control characters that could
 * steer a terminal replaced.
 */
void
unzip_print_name(
	FILE *stream,
	const char *name)
{
	const unsigned char *bytes;

	/* Takes the bytes one at a time. */
	for (bytes = (const unsigned char *)name; *bytes != '\0'; bytes++) {
		if (*bytes < 0x20U || *bytes == 0x7fU) {
			fputc('?', stream);
		} else if (*bytes == 0xc2U && bytes[1] >= 0x80U && bytes[1] <= 0x9fU) {
			/* A C1 control written in UTF-8. */
			fputc('?', stream);
			bytes++;
		} else {
			fputc(*bytes, stream);
		}
	}
}

/*
 * Writes a message about a name on standard error.
 */
void
unzip_report(
	const char *name,
	const char *reason)
{
	fputs("unzip: ", stderr);
	unzip_print_name(stderr, name);
	fprintf(stderr, ": %s\n", reason);
}

/* Reads the options and operands; returns an exit status. */
static int
parse_arguments(
	struct unzip_run *run,
	int argc,
	char **argv)
{
	int option;
	int modes;
	int skip;
	int keep;
	int error;
	int wrong;
	int status;

	/* Each option in turn. */
	modes = 0;
	wrong = 0;
	skip = 0;
	keep = 0;
	for (;;) {
		option = getopt(argc, argv, "ltpnoqjO:d:");
		if (option == -1)
			break;

		/* What each letter asks for. */
		switch (option) {
		case 'l':
			run->mode = UNZIP_MODE_LIST;
			modes++;
			break;
		case 't':
			run->mode = UNZIP_MODE_TEST;
			modes++;
			break;
		case 'p':
			run->mode = UNZIP_MODE_PIPE;
			modes++;
			break;
		case 'n':
			skip = 1;
			break;
		case 'o':
			keep = 1;
			run->options.overwrite = 1;
			break;
		case 'q':
			run->options.quiet = 1;
			break;
		case 'j':
			run->options.junk = 1;
			break;
		case 'O':
			error = unzip_charset_parse(optarg, &run->charset);
			if (error != 0) {
				unzip_report(optarg, "unknown character set");
				return UNZIP_USAGE;
			}
			break;
		case 'd':
			run->directory = optarg;
			break;
		default:
			wrong = 1;
			break;
		}
	}

	/* One mode, one answer to names already there, and an archive. */
	if (modes > 1)
		wrong = 1;
	if (skip != 0 && keep != 0)
		wrong = 1;
	if (optind >= argc)
		wrong = 1;
	if (wrong != 0) {
		status = usage();
		return status;
	}
	if (run->directory == NULL)
		run->directory = ".";
	run->path = argv[optind];
	run->patterns = argv + optind + 1;
	run->pattern_count = argc - optind - 1;

	/* Succeeded: the command line is understood. */
	return UNZIP_SUCCESS;
}

/* Writes how to call unzip. */
static int
usage(void)
{
	fputs("usage: unzip [-l | -t | -p] [-n | -o] [-q] [-j] [-O charset] [-d directory] archive [pattern ...]\n", stderr);

	/* The status of a wrong call. */
	return UNZIP_USAGE;
}

/* Lists the entries with their sizes and times. */
static int
run_list(
	struct unzip_run *run,
	const struct unzip_archive *archive)
{
	const struct unzip_entry *entry;
	const struct tm *parts;
	struct tm when;
	unsigned long long total;
	unsigned long count;
	size_t i;
	int status;
	int chosen;

	/* The heading. */
	printf("  Length      Date    Time    Name\n");
	printf("---------  ---------- -----   ----\n");

	/* One line per chosen entry. */
	total = 0;
	count = 0;
	status = UNZIP_SUCCESS;
	for (i = 0; i < archive->count; i++) {
		entry = &archive->entries[i];
		chosen = selected(run, entry);
		if (chosen == 0)
			continue;
		memset(&when, 0, sizeof(when));
		parts = localtime_r(&entry->mtime, &when);
		if (parts == NULL)
			when.tm_year = -1900;
		printf("%9llu  %04d-%02d-%02d %02d:%02d   ",
		       (unsigned long long)entry->size,
		       when.tm_year + 1900,
		       when.tm_mon + 1,
		       when.tm_mday,
		       when.tm_hour,
		       when.tm_min);
		unzip_print_name(stdout, entry->name);
		fputc('\n', stdout);
		total += (unsigned long long)entry->size;
		count++;
		if (entry->broken != 0) {
			unzip_report(entry->name, "the entry does not lie inside the archive");
			status = UNZIP_BROKEN;
		}
	}

	/* The sum. */
	printf("---------                     -------\n");
	printf("%9llu                     %lu file%s\n", total, count, count == 1 ? "" : "s");

	/* Reports a damaged entry. */
	return status;
}

/* Tests (-t) or writes out (-p) every chosen entry. */
static int
run_read(
	struct unzip_run *run,
	const struct unzip_archive *archive)
{
	const struct unzip_entry *entry;
	size_t i;
	int status;
	int one;
	int chosen;

	/* Reads each entry in turn. */
	status = UNZIP_SUCCESS;
	for (i = 0; i < archive->count; i++) {
		entry = &archive->entries[i];
		chosen = selected(run, entry);
		if (chosen == 0)
			continue;
		one = read_one(run, archive, entry);
		status = unzip_worse(status, one);
		if (status == UNZIP_DISK_FULL)
			break;
	}

	/* The test's verdict. */
	if (run->mode == UNZIP_MODE_TEST && status == UNZIP_SUCCESS && run->options.quiet == 0)
		printf("No errors detected.\n");

	/* Reports the worst. */
	return status;
}

/* Tests or writes out one entry. */
static int
read_one(
	struct unzip_run *run,
	const struct unzip_archive *archive,
	const struct unzip_entry *entry)
{
	int result;
	int error;
	unzip_sink sink;

	/* An entry outside the file has nothing to read. */
	if (entry->broken != 0) {
		unzip_report(entry->name, "the entry does not lie inside the archive");
		return UNZIP_BROKEN;
	}

	/* -p writes files only, -t reads everything. */
	sink = NULL;
	error = 0;
	if (run->mode == UNZIP_MODE_PIPE) {
		if (entry->directory != 0)
			return UNZIP_SUCCESS;
		sink = output_sink;
	}
	result = unzip_entry_read(archive, entry, sink, &error);
	if (result != UNZIP_READ_OK) {
		if (result == UNZIP_READ_SINK) {
			unzip_report(entry->name, strerror(error));
			if (error == ENOSPC || error == EDQUOT)
				return UNZIP_DISK_FULL;
			return UNZIP_FAILED;
		}
		unzip_report(entry->name, unzip_read_reason(result));
		if (result == UNZIP_READ_ARCHIVE)
			return UNZIP_BROKEN;
		return UNZIP_FAILED;
	}

	/* One line per tested entry. */
	if (run->mode == UNZIP_MODE_TEST && run->options.quiet == 0) {
		fputs("    testing: ", stdout);
		unzip_print_name(stdout, entry->name);
		fputs("   OK\n", stdout);
	}

	/* Succeeded: the entry read back. */
	return UNZIP_SUCCESS;
}

/* Extracts every chosen entry into the destination. */
static int
run_extract(
	struct unzip_run *run,
	const struct unzip_archive *archive)
{
	struct unzip_place place;
	const struct unzip_entry *entry;
	size_t i;
	int status;
	int one;
	int chosen;

	/* The destination. */
	status = unzip_place_open(&place, run->directory, &run->options);
	if (status != UNZIP_SUCCESS)
		return status;

	/* Each entry in the archive's order; a full disk ends the run. */
	for (i = 0; i < archive->count; i++) {
		entry = &archive->entries[i];
		chosen = selected(run, entry);
		if (chosen == 0)
			continue;
		one = extract_one(run, &place, archive, entry);
		status = unzip_worse(status, one);
		if (status == UNZIP_DISK_FULL)
			break;
	}

	/* The links and the directories' attributes. */
	one = unzip_place_finish(&place);
	status = unzip_worse(status, one);
	unzip_place_close(&place);

	/* Reports the worst. */
	return status;
}

/* Extracts one entry when its name keeps it inside. */
static int
extract_one(
	struct unzip_run *run,
	struct unzip_place *place,
	const struct unzip_archive *archive,
	const struct unzip_entry *entry)
{
	const char *target;
	const char *slash;
	char *clean;
	int error;
	int status;

	/* An entry outside the file has nothing to extract. */
	if (entry->broken != 0) {
		unzip_report(entry->name, "the entry does not lie inside the archive");
		return UNZIP_BROKEN;
	}

	/* A name that would leave the destination is not extracted. */
	clean = NULL;
	error = -1;
	if (entry->nul == 0)
		error = unzip_name_clean(entry->name, &clean);
	if (error == -2) {
		unzip_report(entry->name, "out of memory");
		return UNZIP_FAILED;
	}
	if (error != 0) {
		unzip_report(entry->name, "unsafe name, not extracted");
		return UNZIP_FAILED;
	}

	/* -j keeps the last part only and makes no directories. */
	target = clean;
	if (run->options.junk != 0) {
		if (entry->directory != 0 || clean[0] == '\0') {
			free(clean);
			return UNZIP_SUCCESS;
		}
		slash = strrchr(clean, '/');
		if (slash != NULL)
			target = slash + 1;
	}

	/* Puts it in place. */
	status = unzip_place_entry(place, archive, entry, target);
	free(clean);

	/* Reports how it went. */
	return status;
}

/* Says whether an entry matches the patterns, all of them when there are none. */
static int
selected(
	struct unzip_run *run,
	const struct unzip_entry *entry)
{
	char *clean;
	int error;
	int matched;

	/* No patterns choose everything. */
	if (run->pattern_count == 0)
		return 1;

	/* The cleaned path when there is one, the name as it is otherwise. */
	clean = NULL;
	error = unzip_name_clean(entry->name, &clean);
	if (error == 0)
		matched = match_patterns(run, clean);
	else
		matched = match_patterns(run, entry->name);
	free(clean);

	/* Reports the choice. */
	return matched;
}

/* Compares a path and each directory it is in with every pattern. */
static int
match_patterns(
	struct unzip_run *run,
	const char *name)
{
	char *part;
	char *pattern;
	size_t length;
	size_t end;
	int i;
	int matched;
	int different;

	/* A copy that can be cut at each '/'. */
	part = strdup(name);
	if (part == NULL)
		return 0;

	/* Every pattern is tried, so that each learns whether it was used. */
	matched = 0;
	for (i = 0; i < run->pattern_count; i++) {
		pattern = run->patterns[i];
		length = strlen(pattern);
		if (length > 1U && pattern[length - 1U] == '/')
			pattern[length - 1U] = '\0';

		/* The whole path, then each directory above it. */
		memcpy(part, name, strlen(name) + 1U);
		for (end = strlen(name); end > 0; end--) {
			if (name[end] != '\0' && name[end] != '/')
				continue;
			part[end] = '\0';
			different = fnmatch(pattern, part, 0);
			if (different != 0)
				different = strcmp(pattern, part);
			if (different == 0) {
				matched = 1;
				run->used[i] = 1;
				break;
			}
		}
	}
	free(part);

	/* Reports whether any matched. */
	return matched;
}

/* Warns about every pattern no entry matched. */
static int
report_unmatched(
	const struct unzip_run *run)
{
	int i;
	int status;

	/* Each pattern that was never used. */
	status = UNZIP_SUCCESS;
	for (i = 0; i < run->pattern_count; i++) {
		if (run->used[i] != 0)
			continue;
		unzip_report(run->patterns[i], "not found in the archive");
		status = UNZIP_WARNING;
	}

	/* Reports a warning when there was one. */
	return status;
}

/* Writes an entry's bytes to standard output; context keeps the error number. */
static int
output_sink(
	void *context,
	const unsigned char *bytes,
	size_t count)
{
	int *failure;
	size_t done;
	ssize_t wrote;

	failure = context;

	/* Writes until all of it went. */
	done = 0;
	while (done < count) {
		wrote = write(STDOUT_FILENO, bytes + done, count - done);
		if (wrote < 0 && errno == EINTR)
			continue;
		if (wrote <= 0) {
			*failure = EIO;
			if (wrote < 0)
				*failure = errno;
			return -1;
		}
		done += (size_t)wrote;
	}

	/* Succeeded: the bytes are written. */
	return 0;
}

/* The place of an exit status in the order of badness. */
static int
rank(
	int status)
{
	/* From harmless to worst. */
	switch (status) {
	case UNZIP_SUCCESS:
		return 0;
	case UNZIP_WARNING:
		return 1;
	case UNZIP_FAILED:
		return 2;
	case UNZIP_BROKEN:
		return 3;
	default:
		break;
	}

	/* A full disk. */
	return 4;
}
