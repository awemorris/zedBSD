/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD ranlib userland command.
 *
 * Each operand is an archive.  Its symbol index is built again from the
 * object files it holds, and the archive is written in place of the old one.
 * By default every member is written with the time 0, the owner 0:0 and the
 * mode 0644, so that the same members always make the same archive; the
 * option that keeps the values the members have turns that off.
 */

#include "userland/base/common/archive.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * The name that diagnostics start with.
 *
 * It is fixed for the life of the process; the command has no way to be
 * invoked under another name.
 */
static const char *program = "ranlib";

static void usage(void);
static void report(const char *path, const char *message);
static int index_archive(const char *path, int deterministic);
static void drop_special_members(struct archive_file *archive);
static void make_deterministic(struct archive_file *archive);

/*
 * Runs the ranlib command.
 */
int
main(
	int argc,
	char **argv)
{
	int index;
	int failed;
	int option;
	int status;
	int deterministic;
	int touch_only;

	/* Reads the options; the last of -D and -U decides the member values. */
	deterministic = 1;
	touch_only = 0;
	for (;;) {
		option = getopt(argc, argv, "DUt");
		if (option == -1)
			break;

		/* Dispatches the option. */
		switch (option) {
		case 'D':
			deterministic = 1;
			break;
		case 'U':
			deterministic = 0;
			break;
		case 't':
			touch_only = 1;
			break;
		default:
			usage();
			return 2;
		}
	}

	/* Requires at least one archive. */
	if (optind >= argc) {
		usage();
		return 2;
	}

	/* The index of an archive is always made by this command, so -t asks for nothing. */
	if (touch_only)
		return 0;

	/* Builds the index of each archive, carrying on after a failure. */
	failed = 0;
	for (index = optind; index < argc; index++) {
		status = index_archive(argv[index], deterministic);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether every archive was indexed. */
	return failed;
}

/* Writes the usage line. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: %s [-DUt] archive...\n", program);
}

/* Writes one diagnostic that names the archive. */
static void
report(
	const char *path,
	const char *message)
{
	/* Names the program, the archive and the reason. */
	fprintf(stderr, "%s: %s: %s\n", program, path, message);
}

/* Builds the symbol index of one archive and writes the archive again. */
static int
index_archive(
	const char *path,
	int deterministic)
{
	struct archive_file archive;
	struct stat file_status;
	int result;

	/* Reads the permissions the archive has now, to give them back. */
	result = stat(path, &file_status);
	if (result != 0) {
		report(path, strerror(errno));
		return 1;
	}

	/* Reads the members of the archive. */
	memset(&archive, 0, sizeof(archive));
	result = archive_read(path, &archive);
	if (result != 0) {
		report(path, strerror(errno));
		return 1;
	}

	/* The old index and name table describe the old layout, so they go. */
	drop_special_members(&archive);

	/* Builds the index from the symbols of the object members. */
	result = archive_build_symbol_index(&archive);
	if (result != 0) {
		report(path, strerror(errno));
		archive_free(&archive);
		return 1;
	}

	/* Makes the written members independent of the time and the owner when asked. */
	if (deterministic)
		make_deterministic(&archive);

	/* Writes the archive in place of the original. */
	result = archive_write_atomic(path, &archive);
	if (result != 0) {
		report(path, strerror(errno));
		archive_free(&archive);
		return 1;
	}

	/* The archive is on disk, so the copy in memory is no longer needed. */
	archive_free(&archive);

	/* The writer leaves the file open to everyone, so gives back the original permissions. */
	result = chmod(path, file_status.st_mode & 07777);
	if (result != 0) {
		report(path, strerror(errno));
		return 1;
	}

	/* Succeeded: the archive has a new index. */
	return 0;
}

/* Removes the members that are not objects: the symbol index and the name table. */
static void
drop_special_members(
	struct archive_file *archive)
{
	size_t index;

	/* Visits every member; the old index is rebuilt by the caller. */
	index = 0;
	while (index < archive->count) {
		/* A special member goes, and the members behind it move up. */
		if (archive->members[index].special) {
			free(archive->members[index].name);
			free(archive->members[index].data);
			memmove(archive->members + index,
				archive->members + index + 1,
				(archive->count - index - 1U) * sizeof(*archive->members));
			archive->count--;
		} else {
			index++;
		}
	}
}

/* Gives every object member the time 0, the owner 0:0 and the mode 0644. */
static void
make_deterministic(
	struct archive_file *archive)
{
	struct archive_member *member;
	size_t index;

	/* Visits every member. */
	for (index = 0; index < archive->count; index++) {
		member = &archive->members[index];

		/* The special members are written as the writer wants them. */
		if (member->special)
			continue;

		/* The values that the files had are replaced. */
		member->mtime = 0;
		member->uid = 0;
		member->gid = 0;
		member->mode = 0644;
	}
}
