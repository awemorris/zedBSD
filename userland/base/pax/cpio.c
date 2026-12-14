/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cpio interchange format of pax (-x cpio): the octet-oriented format
 * of POSIX, which GNU cpio calls odc.
 *
 * Every member is a header of 76 bytes, the name with its terminating
 * NUL, and the contents, with no padding between them.  The archive ends
 * with a member named TRAILER!!!.  The numbers in the header are octal
 * text, so that the archive has no byte order.
 */

#include <sys/stat.h>
#include <cpio.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/pax/archive.h"

/* The largest value of a header field of six octal digits. */
#define CPIO_SHORT_MAX 0777777ULL

/* The largest value of a header field of eleven octal digits. */
#define CPIO_LONG_MAX 077777777777ULL

/* The device number every file that has no number of its own is given; real numbers are never this. */
#define CPIO_MAPPED_DEVICE 0777777ULL

/* The most a symbolic link may hold, which this reader accepts. */
#define CPIO_LINK_MAX 65536U

/* The name of the member that ends an archive. */
#define CPIO_TRAILER "TRAILER!!!"

/* The offset and the width in digits of each field of the header. */
#define CPIO_DEVICE_OFFSET 6
#define CPIO_INODE_OFFSET 12
#define CPIO_MODE_OFFSET 18
#define CPIO_UID_OFFSET 24
#define CPIO_GID_OFFSET 30
#define CPIO_NLINK_OFFSET 36
#define CPIO_RDEV_OFFSET 42
#define CPIO_MTIME_OFFSET 48
#define CPIO_NAMESIZE_OFFSET 59
#define CPIO_FILESIZE_OFFSET 65
#define CPIO_SHORT_DIGITS 6
#define CPIO_LONG_DIGITS 11

/* The mask of the bits of the mode that tell the type of the file. */
#define CPIO_TYPE_MASK 0170000

/*
 * The fields of one header, as numbers.
 *
 * One instance is filled from the header being parsed or is the source of
 * the header being formatted.
 */
struct cpio_entry {
	uint64_t device;
	uint64_t inode;
	uint64_t mode;
	uint64_t uid;
	uint64_t gid;
	uint64_t nlink;
	uint64_t rdev;
	uint64_t mtime;
	uint64_t name_size;
	uint64_t file_size;
};

/*
 * A file with links as it was met in the archive being read.
 *
 * The files an archive holds under one pair of device and i-node number
 * are links of one file; the first one met is the file, and the others
 * are made links to it.
 */
struct cpio_seen {
	uint64_t device;
	uint64_t inode;
	char *name;
	struct cpio_seen *next;
};

/*
 * A pair of device and i-node number of the system that does not fit the
 * header, and the number in the archive that stands for it.
 */
struct cpio_mapped {
	uint64_t device;
	uint64_t inode;
	uint64_t serial;
	struct cpio_mapped *next;
};

/*
 * The files with links that the archive being read has held so far.
 * Emptied when an archive is begun.
 */
static struct cpio_seen *seen_files;

/*
 * The numbers handed out to the files whose own do not fit the header, and
 * the last one handed out.  They number the files in the order the archive
 * being written meets them, from 1.
 */
static struct cpio_mapped *mapped_files;
static uint64_t mapped_serial;

static int parse_digits(const unsigned char *text, int digits, uint64_t *value);
static int parse_header(const unsigned char *bytes, struct cpio_entry *entry);
static void put_digits(char *text, int digits, uint64_t value);
static int format_header(char *bytes, const struct cpio_entry *entry);
static int map_numbers(const struct stat *status, uint64_t *device, uint64_t *inode);
static void write_refused(const char *name, const char *what);
static const char *find_seen(uint64_t device, uint64_t inode);
static int remember_seen(uint64_t device, uint64_t inode, const char *name);

/*
 * Tells whether 76 bytes are the header of a cpio archive's member.
 *
 * It is the magic and then only octal digits, which a ustar header, whose
 * name field would have to be 76 octal digits to look the same, is not.
 */
int
cpio_header_is_valid(
	const unsigned char *bytes)
{
	struct cpio_entry entry;
	int error;

	/* The magic comes first. */
	if (memcmp(bytes, "070707", 6) != 0)
		return 0;

	/* The numbers after it are all octal digits. */
	error = parse_header(bytes, &entry);
	if (error != 0)
		return 0;

	/* Succeeded: this is a header. */
	return 1;
}

/*
 * Forgets what an archive being read or written held, before the next
 * archive is begun.
 */
void
cpio_reset(
	void)
{
	struct cpio_seen *seen;
	struct cpio_mapped *mapped;

	/* The files with links. */
	while (seen_files != NULL) {
		seen = seen_files;
		seen_files = seen->next;
		free(seen->name);
		free(seen);
	}

	/* The numbers handed out. */
	while (mapped_files != NULL) {
		mapped = mapped_files;
		mapped_files = mapped->next;
		free(mapped);
	}
	mapped_serial = 0;
}

/*
 * Writes one member: its header, its name and its contents.
 *
 * The type is the ustar type letter (0, 2, 5 or 6), the link target is
 * what a symbolic link holds, and the input is the open file of a regular
 * member, from which size bytes are copied.  Returns 0, 1 when the file
 * cannot be given a header and is left out (the reason is reported), or -1
 * when the archive cannot be written.
 */
int
cpio_write_member(
	const char *name,
	const struct stat *status,
	char type,
	const char *link_target,
	FILE *input,
	uint64_t size)
{
	struct cpio_entry entry;
	char header[CPIO_HEADER_SIZE];
	size_t name_length;
	int error;

	memset(&entry, 0, sizeof(entry));

	/* The type of the file is in the high bits of the mode. */
	entry.mode = (uint64_t)(status->st_mode & 07777);
	if (type == '0')
		entry.mode |= C_ISREG;
	else if (type == '2')
		entry.mode |= C_ISLNK;
	else if (type == '5')
		entry.mode |= C_ISDIR;
	else
		entry.mode |= C_ISFIFO;

	/* The owner, the file's own unless -o replaced it. */
	entry.uid = (uint64_t)status->st_uid;
	if (owner_override.have_uid)
		entry.uid = owner_override.uid;
	entry.gid = (uint64_t)status->st_gid;
	if (owner_override.have_gid)
		entry.gid = owner_override.gid;

	/* The number of links is only a hint, so a number past the field is cut. */
	entry.nlink = (uint64_t)status->st_nlink;
	if (entry.nlink > CPIO_SHORT_MAX)
		entry.nlink = CPIO_SHORT_MAX;

	/* The time, which must be a time since the Epoch the field holds. */
	entry.mtime = (uint64_t)status->st_mtime;
	if (status->st_mtime < 0 || entry.mtime > CPIO_LONG_MAX) {
		write_refused(name, "modification time");
		return 1;
	}

	/* The name is counted with its NUL. */
	name_length = strlen(name);
	entry.name_size = (uint64_t)name_length + 1U;
	if (entry.name_size > CPIO_SHORT_MAX) {
		write_refused(name, "name");
		return 1;
	}

	/* What follows the name: the contents of a file, or what a link holds. */
	entry.file_size = 0;
	if (type == '0')
		entry.file_size = size;
	else if (type == '2')
		entry.file_size = (uint64_t)strlen(link_target);
	if (entry.file_size > CPIO_LONG_MAX) {
		write_refused(name, "size");
		return 1;
	}

	/* An owner that does not fit leaves the file out rather than names another one. */
	if (entry.uid > CPIO_SHORT_MAX) {
		write_refused(name, "user ID");
		return 1;
	}
	if (entry.gid > CPIO_SHORT_MAX) {
		write_refused(name, "group ID");
		return 1;
	}

	/* The device and the i-node number, which tell the files that are one file. */
	error = map_numbers(status, &entry.device, &entry.inode);
	if (error != 0) {
		write_refused(name, "i-node number");
		return 1;
	}

	/* Puts the numbers into the header. */
	error = format_header(header, &entry);
	if (error != 0) {
		write_refused(name, "header");
		return 1;
	}

	/* Writes the header and the name with its NUL. */
	error = write_all(archive_file, header, sizeof(header));
	if (error != 0)
		return -1;
	error = write_all(archive_file, name, name_length + 1U);
	if (error != 0)
		return -1;

	/* Writes what a symbolic link holds. */
	if (type == '2') {
		error = write_all(archive_file, link_target, (size_t)entry.file_size);
		if (error != 0)
			return -1;
	}

	/* Writes the contents of a regular file. */
	if (type == '0') {
		error = copy_stream(input, archive_file, size);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the member is written. */
	return 0;
}

/*
 * Writes the member that ends the archive.
 */
int
cpio_write_trailer(
	void)
{
	struct cpio_entry entry;
	char header[CPIO_HEADER_SIZE];
	int error;

	/* The trailer is a file of no contents with the name that tells the end. */
	memset(&entry, 0, sizeof(entry));
	entry.nlink = 1;
	entry.name_size = (uint64_t)sizeof(CPIO_TRAILER);
	error = format_header(header, &entry);
	if (error != 0)
		return -1;

	/* Writes the header and the name with its NUL. */
	error = write_all(archive_file, header, sizeof(header));
	if (error != 0)
		return -1;
	error = write_all(archive_file, CPIO_TRAILER, sizeof(CPIO_TRAILER));
	if (error != 0)
		return -1;

	/* Succeeded: the archive is ended. */
	return 0;
}

/*
 * Reads the next member of the archive, from its header on.
 *
 * The header is the 76 bytes the caller has already read, or NULL when
 * this reads them.  The name and the target of a link are in memory the
 * caller frees.  What follows the header, size bytes, is left unread for
 * a regular member, a link to a file already met, and a member of another
 * type; a symbolic link has been read whole and has no size.  Returns 1
 * when a member was read, 0 at the trailer, or -1 when the archive is
 * cut or corrupt.
 */
int
cpio_read_member(
	const unsigned char *header_bytes,
	struct cpio_member *member)
{
	struct cpio_entry entry;
	unsigned char bytes[CPIO_HEADER_SIZE];
	char *name;
	char *linkname;
	const char *first;
	uint64_t type_bits;
	int result;
	int error;

	/* The header is read here unless the caller has it. */
	if (header_bytes == NULL) {
		result = read_all(archive_file, bytes, sizeof(bytes));
		if (result != 1)
			return -1;
		header_bytes = bytes;
	}

	/* Takes the numbers of the header. */
	error = parse_header(header_bytes, &entry);
	if (error != 0 || memcmp(header_bytes, "070707", 6) != 0) {
		fprintf(stderr, "%s: corrupt archive header\n", program_name);
		return -1;
	}

	/* The name has at least its NUL. */
	if (entry.name_size == 0) {
		fprintf(stderr, "%s: corrupt archive header\n", program_name);
		return -1;
	}

	/* Reads the name. */
	name = malloc((size_t)entry.name_size);
	if (name == NULL)
		return -1;
	result = read_all(archive_file, name, (size_t)entry.name_size);
	if (result != 1) {
		free(name);
		return -1;
	}

	/* The name ends with its NUL. */
	if (name[entry.name_size - 1U] != '\0') {
		fprintf(stderr, "%s: corrupt archive header\n", program_name);
		free(name);
		return -1;
	}

	/* The member that ends the archive. */
	if (strcmp(name, CPIO_TRAILER) == 0) {
		free(name);
		return 0;
	}

	/* The type of the file, from the high bits of the mode. */
	memset(member, 0, sizeof(*member));
	type_bits = entry.mode & CPIO_TYPE_MASK;
	member->type = '?';
	if (type_bits == C_ISREG || type_bits == C_ISCTG)
		member->type = '0';
	else if (type_bits == C_ISDIR)
		member->type = '5';
	else if (type_bits == C_ISLNK)
		member->type = '2';
	else if (type_bits == C_ISFIFO)
		member->type = '6';
	else if (type_bits == C_ISCHR)
		member->type = '3';
	else if (type_bits == C_ISBLK)
		member->type = '4';
	member->mode = entry.mode & 07777;
	member->uid = entry.uid;
	member->gid = entry.gid;
	member->mtime = entry.mtime;
	member->size = entry.file_size;
	member->name = name;
	linkname = NULL;

	/* A symbolic link holds its target as its contents, which are read here. */
	if (member->type == '2') {
		if (entry.file_size > CPIO_LINK_MAX) {
			fprintf(stderr, "%s: corrupt archive header\n", program_name);
			free(name);
			return -1;
		}
		linkname = malloc((size_t)entry.file_size + 1U);
		if (linkname == NULL) {
			free(name);
			return -1;
		}
		result = read_all(archive_file, linkname, (size_t)entry.file_size);
		if (result != 1) {
			free(name);
			free(linkname);
			return -1;
		}
		linkname[entry.file_size] = '\0';
		member->size = 0;
	}

	/* A file with links that was met before is a link to it, however much it holds. */
	if (member->type == '0' && entry.nlink > 1U) {
		first = find_seen(entry.device, entry.inode);
		if (first != NULL) {
			member->type = '1';
			linkname = strdup(first);
			if (linkname == NULL) {
				free(name);
				return -1;
			}
		} else {
			error = remember_seen(entry.device, entry.inode, name);
			if (error != 0) {
				free(name);
				return -1;
			}
		}
	}
	member->linkname = linkname;

	/* Succeeded: the caller has a member. */
	return 1;
}

/*
 * Places a file opened for update just before the member that ends the
 * archive it holds, so new members replace it.  Returns 0, or -1 when the
 * archive cannot be read to its end.
 */
int
cpio_position_for_append(
	FILE *file)
{
	struct cpio_entry entry;
	unsigned char bytes[CPIO_HEADER_SIZE];
	char *name;
	off_t position;
	int result;
	int error;
	int at_trailer;

	/* Passes over the members one at a time. */
	for (;;) {
		position = ftello(file);
		if (position < 0)
			return -1;

		/* Reads the header. */
		result = read_all(file, bytes, sizeof(bytes));
		if (result != 1)
			return -1;
		error = parse_header(bytes, &entry);
		if (error != 0 || memcmp(bytes, "070707", 6) != 0)
			return -1;
		if (entry.name_size == 0)
			return -1;

		/* Reads the name. */
		name = malloc((size_t)entry.name_size);
		if (name == NULL)
			return -1;
		result = read_all(file, name, (size_t)entry.name_size);
		if (result != 1) {
			free(name);
			return -1;
		}
		at_trailer = name[entry.name_size - 1U] == '\0' && strcmp(name, CPIO_TRAILER) == 0;
		free(name);

		/* The new members begin where the trailer begins. */
		if (at_trailer) {
			error = fseeko(file, position, SEEK_SET);
			return error;
		}

		/* Passes over the contents. */
		if (entry.file_size > (uint64_t)INT64_MAX)
			return -1;
		error = fseeko(file, (off_t)entry.file_size, SEEK_CUR);
		if (error != 0)
			return -1;
	}
}

/*
 * Takes an octal number of a given number of digits; every one must be a
 * digit.  Returns 0, or -1.
 */
static int
parse_digits(
	const unsigned char *text,
	int digits,
	uint64_t *value)
{
	uint64_t result;
	int index;

	/* Each digit is shifted in below the ones before it. */
	result = 0;
	for (index = 0; index < digits; index++) {
		if (text[index] < '0' || text[index] > '7')
			return -1;
		result = result * 8U + (uint64_t)(text[index] - '0');
	}
	*value = result;

	/* Succeeded: every character was an octal digit. */
	return 0;
}

/*
 * Takes the numbers of a header whose magic the caller has looked at.
 * Returns 0, or -1 when a field holds something else than octal digits.
 */
static int
parse_header(
	const unsigned char *bytes,
	struct cpio_entry *entry)
{
	int error;

	/* Each field, in the order of the header. */
	error = parse_digits(bytes + CPIO_DEVICE_OFFSET, CPIO_SHORT_DIGITS, &entry->device);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_INODE_OFFSET, CPIO_SHORT_DIGITS, &entry->inode);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_MODE_OFFSET, CPIO_SHORT_DIGITS, &entry->mode);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_UID_OFFSET, CPIO_SHORT_DIGITS, &entry->uid);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_GID_OFFSET, CPIO_SHORT_DIGITS, &entry->gid);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_NLINK_OFFSET, CPIO_SHORT_DIGITS, &entry->nlink);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_RDEV_OFFSET, CPIO_SHORT_DIGITS, &entry->rdev);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_MTIME_OFFSET, CPIO_LONG_DIGITS, &entry->mtime);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_NAMESIZE_OFFSET, CPIO_SHORT_DIGITS, &entry->name_size);
	if (error != 0)
		return -1;
	error = parse_digits(bytes + CPIO_FILESIZE_OFFSET, CPIO_LONG_DIGITS, &entry->file_size);
	if (error != 0)
		return -1;

	/* Succeeded: every field was read. */
	return 0;
}

/*
 * Writes a number as octal digits, filling the width with zeros.  The
 * caller has seen that it fits.
 */
static void
put_digits(
	char *text,
	int digits,
	uint64_t value)
{
	int index;

	/* The last digit is the lowest. */
	for (index = digits - 1; index >= 0; index--) {
		text[index] = (char)('0' + (int)(value % 8U));
		value /= 8U;
	}
}

/*
 * Makes the header of a member from its numbers.  Returns 0, or -1 when a
 * number does not fit its field.
 */
static int
format_header(
	char *bytes,
	const struct cpio_entry *entry)
{
	/* A number past its field would be cut and name another file. */
	if (entry->device > CPIO_SHORT_MAX)
		return -1;
	if (entry->inode > CPIO_SHORT_MAX)
		return -1;
	if (entry->mode > CPIO_SHORT_MAX)
		return -1;
	if (entry->uid > CPIO_SHORT_MAX)
		return -1;
	if (entry->gid > CPIO_SHORT_MAX)
		return -1;
	if (entry->nlink > CPIO_SHORT_MAX)
		return -1;
	if (entry->rdev > CPIO_SHORT_MAX)
		return -1;
	if (entry->mtime > CPIO_LONG_MAX)
		return -1;
	if (entry->name_size > CPIO_SHORT_MAX)
		return -1;
	if (entry->file_size > CPIO_LONG_MAX)
		return -1;

	/* The magic, then each field in the order of the header. */
	memcpy(bytes, "070707", 6);
	put_digits(bytes + CPIO_DEVICE_OFFSET, CPIO_SHORT_DIGITS, entry->device);
	put_digits(bytes + CPIO_INODE_OFFSET, CPIO_SHORT_DIGITS, entry->inode);
	put_digits(bytes + CPIO_MODE_OFFSET, CPIO_SHORT_DIGITS, entry->mode);
	put_digits(bytes + CPIO_UID_OFFSET, CPIO_SHORT_DIGITS, entry->uid);
	put_digits(bytes + CPIO_GID_OFFSET, CPIO_SHORT_DIGITS, entry->gid);
	put_digits(bytes + CPIO_NLINK_OFFSET, CPIO_SHORT_DIGITS, entry->nlink);
	put_digits(bytes + CPIO_RDEV_OFFSET, CPIO_SHORT_DIGITS, entry->rdev);
	put_digits(bytes + CPIO_MTIME_OFFSET, CPIO_LONG_DIGITS, entry->mtime);
	put_digits(bytes + CPIO_NAMESIZE_OFFSET, CPIO_SHORT_DIGITS, entry->name_size);
	put_digits(bytes + CPIO_FILESIZE_OFFSET, CPIO_LONG_DIGITS, entry->file_size);

	/* Succeeded: the header is made. */
	return 0;
}

/*
 * Chooses the device and the i-node number a file has in the archive.
 *
 * They are the file's own when both fit their fields, so that an archive
 * made by another program and one made here agree.  A file whose numbers
 * do not fit is given the reserved device number and a number in the
 * order the archive meets such files, the same for one file met again, so
 * that no two files of the archive share a pair and the links of one file
 * do.  Returns 0, or -1 when the numbers ran out.
 */
static int
map_numbers(
	const struct stat *status,
	uint64_t *device,
	uint64_t *inode)
{
	struct cpio_mapped *mapped;
	uint64_t real_device;
	uint64_t real_inode;

	/* The numbers of the file in the system. */
	real_device = (uint64_t)status->st_dev;
	real_inode = (uint64_t)status->st_ino;

	/* Both fit, and the device is not the reserved one: they stand. */
	if (real_device < CPIO_MAPPED_DEVICE && real_inode <= CPIO_SHORT_MAX) {
		*device = real_device;
		*inode = real_inode;
		return 0;
	}

	/* A file already given a number keeps it. */
	for (mapped = mapped_files; mapped != NULL; mapped = mapped->next) {
		if (mapped->device == real_device && mapped->inode == real_inode) {
			*device = CPIO_MAPPED_DEVICE;
			*inode = mapped->serial;
			return 0;
		}
	}

	/* A new file takes the next number. */
	if (mapped_serial >= CPIO_SHORT_MAX)
		return -1;
	mapped = malloc(sizeof(*mapped));
	if (mapped == NULL)
		return -1;
	mapped_serial++;
	mapped->device = real_device;
	mapped->inode = real_inode;
	mapped->serial = mapped_serial;
	mapped->next = mapped_files;
	mapped_files = mapped;
	*device = CPIO_MAPPED_DEVICE;
	*inode = mapped->serial;

	/* Succeeded: the file has its numbers. */
	return 0;
}

/*
 * Reports that a file cannot be put in the archive because a number of
 * its header does not fit, and records the failure.
 */
static void
write_refused(
	const char *name,
	const char *what)
{
	fprintf(stderr, "%s: %s: %s too large for the cpio format\n", program_name, name, what);
	exit_status = 1;
}

/*
 * Finds the name of the first file met with a pair of device and i-node
 * number, or NULL when there is none.
 */
static const char *
find_seen(
	uint64_t device,
	uint64_t inode)
{
	const struct cpio_seen *seen;

	/* The files with links met so far. */
	for (seen = seen_files; seen != NULL; seen = seen->next) {
		if (seen->device == device && seen->inode == inode)
			return seen->name;
	}

	/* Succeeded: no file has this pair. */
	return NULL;
}

/*
 * Keeps the name of a file with links, which the members that are links of
 * it are made to.  Returns 0, or -1 when memory ran out.
 */
static int
remember_seen(
	uint64_t device,
	uint64_t inode,
	const char *name)
{
	struct cpio_seen *seen;

	/* Allocates the record. */
	seen = malloc(sizeof(*seen));
	if (seen == NULL)
		return -1;
	seen->name = strdup(name);
	if (seen->name == NULL) {
		free(seen);
		return -1;
	}
	seen->device = device;
	seen->inode = inode;
	seen->next = seen_files;
	seen_files = seen;

	/* Succeeded: the file is kept. */
	return 0;
}
