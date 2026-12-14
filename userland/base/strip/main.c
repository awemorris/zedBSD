/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD strip userland command.
 *
 * Each operand is an ELF object, executable or shared object, or an archive
 * of such files.  Debugging sections are removed from all of them, and the
 * symbol table as well from an executable or shared object, so the effect is
 * that of linking with the option that omits symbols.  An archive has the
 * same done to each object it holds, and keeps its symbol index when it had
 * one.  A file that has nothing to remove is left untouched.
 */

#include "userland/base/common/archive.h"
#include "userland/base/common/elf_strip.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ARCHIVE_MAGIC "!<arch>\n"
#define ELF_MAGIC "\177ELF"

/*
 * The name that diagnostics start with.
 *
 * It is fixed for the life of the process; the command has no way to be
 * invoked under another name.
 */
static const char *program = "strip";

static void usage(void);
static void report(const char *path, const char *member, const char *message);
static int strip_path(const char *path);
static int read_whole_file(int fd, const struct stat *status, unsigned char **data, size_t *size);
static int strip_elf_file(const char *path, const struct stat *status, const unsigned char *data, size_t size);
static int strip_archive_file(const char *path, const struct stat *status, const unsigned char *data, size_t size);
static int strip_archive_members(const char *path, struct archive_file *archive, int *stripped);
static int is_index_member(const struct archive_member *member);
static void claim_named_members(struct archive_file *archive);
static void remove_member(struct archive_file *archive, size_t index);
static int replace_file(const char *path, const struct stat *status, const unsigned char *data, size_t size);
static int write_all(int fd, const unsigned char *data, size_t size);

/*
 * Runs the strip command.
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

	/* Rejects any option; the command has none. */
	option = getopt(argc, argv, "");
	if (option != -1) {
		usage();
		return 2;
	}

	/* Requires at least one file. */
	if (optind >= argc) {
		usage();
		return 2;
	}

	/* Strips each operand, carrying on after a failure. */
	failed = 0;
	for (index = optind; index < argc; index++) {
		status = strip_path(argv[index]);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether every operand was stripped. */
	return failed;
}

/* Writes the usage line. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: %s file...\n", program);
}

/* Writes one diagnostic, naming the archive member when there is one. */
static void
report(
	const char *path,
	const char *member,
	const char *message)
{
	/* A member of an archive is named as archive(member). */
	if (member != NULL) {
		fprintf(stderr, "%s: %s(%s): %s\n", program, path, member, message);
		return;
	}

	/* A plain file. */
	fprintf(stderr, "%s: %s: %s\n", program, path, message);
}

/* Strips one operand and reports whether it failed. */
static int
strip_path(
	const char *path)
{
	struct stat file_status;
	unsigned char *data;
	size_t size;
	int fd;
	int status;
	int is_archive;
	int is_elf;
	int regular;
	int different;

	/* Opens the file for reading. */
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		report(path, NULL, strerror(errno));
		return 1;
	}

	/* Looks at what kind of file it is. */
	status = fstat(fd, &file_status);
	if (status != 0) {
		report(path, NULL, strerror(errno));
		close(fd);
		return 1;
	}

	/* Refuses anything but a regular file. */
	regular = S_ISREG(file_status.st_mode);
	if (!regular) {
		report(path, NULL, "not a regular file");
		close(fd);
		return 1;
	}

	/* Reads the whole file, since it is rewritten as a whole. */
	status = read_whole_file(fd, &file_status, &data, &size);
	close(fd);
	if (status != 0) {
		report(path, NULL, strerror(errno));
		return 1;
	}

	/* Tells an archive from anything else by its first bytes. */
	is_archive = 0;
	if (size >= 8U) {
		different = memcmp(data, ARCHIVE_MAGIC, 8);
		if (different == 0)
			is_archive = 1;
	}

	/* Tells an ELF file from anything else by its first bytes. */
	is_elf = 0;
	if (size >= 4U) {
		different = memcmp(data, ELF_MAGIC, 4);
		if (different == 0)
			is_elf = 1;
	}

	/* Strips the file in the way its kind needs. */
	if (is_archive) {
		status = strip_archive_file(path, &file_status, data, size);
	} else if (is_elf) {
		status = strip_elf_file(path, &file_status, data, size);
	} else {
		report(path, NULL, "not a strippable file");
		status = 1;
	}

	/* The contents are no longer needed. */
	free(data);

	/* Reports whether the file was stripped. */
	return status;
}

/* Reads a regular file into a new buffer. */
static int
read_whole_file(
	int fd,
	const struct stat *status,
	unsigned char **data,
	size_t *size)
{
	unsigned char *buffer;
	size_t length;
	size_t allocation;
	size_t done;
	ssize_t count;

	/* Refuses a file larger than memory can hold. */
	if (status->st_size < 0 || (uintmax_t)status->st_size > SIZE_MAX) {
		errno = EFBIG;
		return -1;
	}

	/* An empty file still gets a one-byte buffer, so the allocation is never empty. */
	length = (size_t)status->st_size;
	allocation = length;
	if (allocation == 0U)
		allocation = 1U;

	/* Allocates a buffer for the contents. */
	buffer = malloc(allocation);
	if (buffer == NULL)
		return -1;

	/* Reads until the whole file is in. */
	done = 0;
	while (done < length) {
		count = read(fd, buffer + done, length - done);

		/* Starts over when a signal interrupted the read. */
		if (count < 0 && errno == EINTR)
			continue;

		/* A failure, or a file that is shorter than it was a moment ago. */
		if (count <= 0) {
			/* End of file before the expected length is an I/O error. */
			if (count == 0)
				errno = EIO;

			/* The partial contents are useless. */
			free(buffer);
			return -1;
		}

		/* Counts the bytes that arrived. */
		done += (size_t)count;
	}

	/* Hands the contents to the caller. */
	*data = buffer;
	*size = done;

	/* Succeeded: the file's bytes are in the buffer. */
	return 0;
}

/* Strips an ELF file and replaces it when something was removed. */
static int
strip_elf_file(
	const char *path,
	const struct stat *status,
	const unsigned char *data,
	size_t size)
{
	unsigned char *stripped;
	size_t stripped_size;
	int result;

	/* Removes what is not needed to run or link the file. */
	result = elf_strip(data, size, &stripped, &stripped_size);
	if (result != 0) {
		report(path, NULL, strerror(errno));
		return 1;
	}

	/* A file with nothing to remove is left as it is. */
	if (stripped == NULL)
		return 0;

	/* Puts the stripped file in the place of the original. */
	result = replace_file(path, status, stripped, stripped_size);
	if (result != 0) {
		report(path, NULL, strerror(errno));
		free(stripped);
		return 1;
	}

	/* The stripped bytes are in the file now. */
	free(stripped);

	/* Succeeded: the file is stripped. */
	return 0;
}

/* Strips every object of an archive and rewrites the archive. */
static int
strip_archive_file(
	const char *path,
	const struct stat *status,
	const unsigned char *data,
	size_t size)
{
	struct archive_file archive;
	size_t index;
	int had_index;
	int stripped;
	int failed;
	int result;

	/* Reads the archive's members. */
	result = archive_read_memory(data, size, &archive);
	if (result != 0) {
		report(path, NULL, "invalid archive");
		return 1;
	}

	/* Takes back the members the reader mistook for special ones. */
	claim_named_members(&archive);

	/* Remembers whether the archive had a symbol index, which has to be rebuilt. */
	had_index = 0;
	for (index = 0; index < archive.count; index++) {
		result = is_index_member(&archive.members[index]);
		if (result)
			had_index = 1;
	}

	/* Strips each object member. */
	stripped = 0;
	failed = strip_archive_members(path, &archive, &stripped);

	/* An archive in which nothing changed is left as it is. */
	if (!stripped) {
		archive_free(&archive);
		return failed;
	}

	/*
	 * Drops the special members: the old index describes the old offsets,
	 * and the long name table is not needed because the writer stores long
	 * names in front of each member.
	 */
	index = 0;
	while (index < archive.count) {
		if (archive.members[index].special)
			remove_member(&archive, index);
		else
			index++;
	}

	/* Builds a new index when the archive had one. */
	if (had_index) {
		result = archive_build_symbol_index(&archive);
		if (result != 0) {
			report(path, NULL, strerror(errno));
			archive_free(&archive);
			return 1;
		}
	}

	/* Writes the archive in place of the original. */
	result = archive_write_atomic(path, &archive);
	if (result != 0) {
		report(path, NULL, strerror(errno));
		archive_free(&archive);
		return 1;
	}

	/* The archive is on disk, so the copy in memory is no longer needed. */
	archive_free(&archive);

	/* The writer leaves the file open to everyone, so gives back the original permissions. */
	result = chmod(path, status->st_mode & 07777);
	if (result != 0) {
		report(path, NULL, strerror(errno));
		return 1;
	}

	/* Succeeded: the archive is written; a member may still have been refused. */
	return failed;
}

/* Strips each object member of an archive in memory. */
static int
strip_archive_members(
	const char *path,
	struct archive_file *archive,
	int *stripped)
{
	struct archive_member *member;
	unsigned char *output;
	size_t output_size;
	size_t index;
	int failed;
	int result;
	int different;

	/* Visits every member; the special ones are handled by the caller. */
	failed = 0;
	for (index = 0; index < archive->count; index++) {
		member = &archive->members[index];

		/* A special member is not an object. */
		if (member->special)
			continue;

		/* A member too short to be ELF is kept as it is. */
		if (member->size < 4U)
			continue;

		/* A member that is not ELF is kept as it is. */
		different = memcmp(member->data, ELF_MAGIC, 4);
		if (different != 0)
			continue;

		/* Removes what is not needed from the object. */
		result = elf_strip(member->data, member->size, &output, &output_size);

		/* An object this command cannot rewrite is kept and reported. */
		if (result != 0 && (errno == EINVAL || errno == ENOTSUP)) {
			report(path, member->name, strerror(errno));
			failed = 1;
			continue;
		}

		/* Any other failure leaves the archive unusable. */
		if (result != 0) {
			report(path, member->name, strerror(errno));
			failed = 1;
			*stripped = 0;
			return failed;
		}

		/* An object with nothing to remove is kept as it is. */
		if (output == NULL)
			continue;

		/* The member takes the stripped bytes. */
		free(member->data);
		member->data = output;
		member->size = output_size;
		*stripped = 1;
	}

	/* Reports whether a member was refused. */
	return failed;
}

/* Tells whether a member is the archive's symbol index. */
static int
is_index_member(
	const struct archive_member *member)
{
	int different;

	/* A special member is an index, a name table or a symbol table. */
	if (!member->special)
		return 0;

	/* The index of the System V form. */
	different = strcmp(member->name, "/");
	if (different == 0)
		return 1;

	/* The index of the BSD form. */
	different = strncmp(member->name, "__.SYMDEF", 9);
	if (different == 0)
		return 1;

	/* The long name table is not an index. */
	return 0;
}

/*
 * Marks as ordinary the members whose names the reader took from a long
 * name table.
 *
 * The reader flags every member whose header name starts with a slash as
 * special, and that includes a member whose name is stored in the long name
 * table.  Such a member is an object like any other; only the symbol index
 * and the long name table themselves, which keep their slash, are special.
 */
static void
claim_named_members(
	struct archive_file *archive)
{
	struct archive_member *member;
	size_t index;
	int different;

	/* Looks at every member the reader flagged as special. */
	for (index = 0; index < archive->count; index++) {
		member = &archive->members[index];

		/* An ordinary member needs no change. */
		if (!member->special)
			continue;

		/* The index and the long name table keep a name that starts with a slash. */
		if (member->name[0] == '/')
			continue;

		/* The index of the BSD form is special too. */
		different = strncmp(member->name, "__.SYMDEF", 9);
		if (different == 0)
			continue;

		/* Anything else is a member whose name came from the long name table. */
		member->special = 0;
	}
}

/* Removes one member and frees its storage. */
static void
remove_member(
	struct archive_file *archive,
	size_t index)
{
	/* Frees what the member owns. */
	free(archive->members[index].name);
	free(archive->members[index].data);

	/* Closes the gap. */
	memmove(archive->members + index,
		archive->members + index + 1,
		(archive->count - index - 1U) * sizeof(*archive->members));
	archive->count--;
}

/* Writes new contents for a file through a temporary file and renames it over. */
static int
replace_file(
	const char *path,
	const struct stat *status,
	const unsigned char *data,
	size_t size)
{
	char *temporary;
	size_t length;
	int fd;
	int result;
	int close_result;
	int saved_errno;

	/* Allocates the name of a temporary file beside the original. */
	length = strlen(path);
	if (length > SIZE_MAX - 16U) {
		errno = ENAMETOOLONG;
		return -1;
	}

	/* Allocates the buffer for the name. */
	temporary = malloc(length + 16U);
	if (temporary == NULL)
		return -1;

	/* Fills in the name, with the placeholder that mkstemp replaces. */
	snprintf(temporary, length + 16U, "%s.strip.XXXXXX", path);

	/* Creates the temporary file, which only its owner can open. */
	fd = mkstemp(temporary);
	if (fd < 0) {
		saved_errno = errno;
		free(temporary);
		errno = saved_errno;
		return -1;
	}

	/* Writes the contents. */
	result = write_all(fd, data, size);

	/* Gives the file the permissions of the original. */
	if (result == 0)
		result = fchmod(fd, status->st_mode & 07777);

	/* Makes sure the contents are on disk before the original is replaced. */
	if (result == 0)
		result = fsync(fd);

	/* Closes the file; a failure here can mean the contents were lost. */
	close_result = close(fd);
	if (result == 0)
		result = close_result;

	/* Replaces the original in one step. */
	if (result == 0)
		result = rename(temporary, path);

	/* Removes the temporary file when it did not take the original's place. */
	saved_errno = errno;
	if (result != 0)
		unlink(temporary);

	/* The name is no longer needed. */
	free(temporary);
	errno = saved_errno;

	/* Reports whether the file was replaced. */
	if (result != 0)
		return -1;

	/* Succeeded: the file has its new contents. */
	return 0;
}

/* Writes every byte, continuing after a short write. */
static int
write_all(
	int fd,
	const unsigned char *data,
	size_t size)
{
	size_t done;
	ssize_t count;

	/* Writes until everything is out. */
	done = 0;
	while (done < size) {
		count = write(fd, data + done, size - done);

		/* Starts over when a signal interrupted the write. */
		if (count < 0 && errno == EINTR)
			continue;

		/* A failure ends the write. */
		if (count <= 0) {
			/* A write that stores nothing is an I/O error. */
			if (count == 0)
				errno = EIO;

			/* Reports the failure. */
			return -1;
		}

		/* Counts the bytes that were written. */
		done += (size_t)count;
	}

	/* Succeeded: all bytes are written. */
	return 0;
}
