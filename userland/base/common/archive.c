/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements shared userland archive support.
 */

#include "userland/base/common/archive.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ARCHIVE_MAGIC "!<arch>\n"
#define ARCHIVE_HEADER_SIZE 60
#ifndef EFTYPE
#define EFTYPE EINVAL
#endif

static int parse_number(const unsigned char *field, size_t width, unsigned base, uint64_t *value);
static char *copy_name(const unsigned char *name, size_t length);
static int special_field(const char *field, const char *name);
static char *gnu_name(const unsigned char *table, size_t table_size, uint64_t offset);
static int append_member(struct archive_file *archive, struct archive_member *member);
static int write_all(int fd, const void *buffer, size_t size);
static int write_member(int fd, const struct archive_member *member, size_t name_offset);
static int needs_name_table(const struct archive_member *member);
static void fill_name_table(const struct archive_file *archive, unsigned char *table);
static int write_name_table(int fd, const unsigned char *table, size_t size);
static int put_field(char *field, size_t width, uint64_t value, unsigned base);

/*
 * Implements the archive read memory operation.
 */
int
archive_read_memory(
	const void *buffer,
	size_t size,
	struct archive_file *archive)
{
	char *end_local;
	unsigned long n_local;
	char *end_local1;
	unsigned long n_local2;
	struct archive_member member;
	const unsigned char *header;
	const unsigned char *contents;
	uint64_t raw_size, value;
	size_t name_length;
	char field[17];
	const unsigned char *data;
	const unsigned char *long_names;
	size_t long_names_size;
	size_t offset;

	data = buffer;
	long_names = NULL;
	long_names_size = 0;
	offset = 8;

	memset(archive, 0, sizeof(*archive));

	/* Checks the current data size. */
	if (size < 8 || memcmp(data, ARCHIVE_MAGIC, 8)) {
		errno = EFTYPE;

		/* Reports operation failure. */
		return -1;
	}
	while (offset < size) {
		name_length = 0;

		memset(&member, 0, sizeof(member));

		/* Checks the current data size. */
		if (size - offset < ARCHIVE_HEADER_SIZE) {
			errno = EFTYPE;
			goto fail;
		}
		header = data + offset;

		/* Handles a failed parse number operation. */
		if (header[58] != '`' || header[59] != '\n' ||
		    parse_number(header + 48, 10, 10, &raw_size) ||
		    raw_size > SIZE_MAX) {
			errno = EFTYPE;
			goto fail;
		}
		offset += ARCHIVE_HEADER_SIZE;

		/* Handles the raw size condition. */
		if ((size_t)raw_size > size - offset) {
			errno = EFTYPE;
			goto fail;
		}
		contents = data + offset;
		memcpy(field, header, 16);
		field[16] = '\0';

		/* Selects the matching value. */
		if (!strcmp(field, "/               ")) {
			member.name = strdup("/");
		} else if (!strcmp(field, "//              ")) {
			member.name = strdup("//");
		} else if (!memcmp(field, "#1/", 3)) {
			/* Continue while the operation condition remains true. */
			n_local = strtoul(field + 3, &end_local, 10);
			while (*end_local == ' ')
				end_local++;

			/* Handles the end local condition. */
			if (*end_local || n_local > raw_size) {
				errno = EFTYPE;
				goto fail;
			}
			name_length = (size_t)n_local;
			member.name = copy_name(contents, name_length);
		} else if (field[0] == '/' && field[1] >= '0' &&
			   field[1] <= '9') {
			/* Continue while the operation condition remains true. */
			n_local2 = strtoul(field + 1, &end_local1, 10);
			while (*end_local1 == ' ')
				end_local1++;

			/* Handles the end local1 condition. */
			if (*end_local1)
				member.name = NULL;
			else
				member.name =
				    gnu_name(long_names, long_names_size, n_local2);
		} else {
			member.name = copy_name(header, 16);
		}

		/* Handles the member condition. */
		if (!member.name) {
			/* Handles the reported system error. */
			if (!errno)
				errno = EFTYPE;
			goto fail;
		}
		member.special = special_field(field, member.name);

		/* Handles a failed parse number operation. */
		if (parse_number(header + 16, 12, 10, &member.mtime) ||
		    parse_number(header + 28, 6, 10, &value) ||
		    value > UINT_MAX) {
			errno = EFTYPE;
			free(member.name);
			goto fail;
		}
		member.uid = (unsigned)value;

		/* Handles a failed parse number operation. */
		if (parse_number(header + 34, 6, 10, &value) ||
		    value > UINT_MAX) {
			errno = EFTYPE;
			free(member.name);
			goto fail;
		}
		member.gid = (unsigned)value;

		/* Handles a failed parse number operation. */
		if (parse_number(header + 40, 8, 8, &value) ||
		    value > UINT_MAX) {
			errno = EFTYPE;
			free(member.name);
			goto fail;
		}
		member.mode = (unsigned)value;
		member.size = (size_t)raw_size - name_length;
		member.data = malloc(member.size ? member.size : 1);

		/* Handles the member condition. */
		if (!member.data) {
			free(member.name);
			goto fail;
		}
		memcpy(member.data, contents + name_length, member.size);

		/* Selects the matching value. */
		if (!strcmp(field, "//              ")) {
			long_names = member.data;
			long_names_size = member.size;
		}

		/* Handles the append member condition. */
		if (append_member(archive, &member)) {
			free(member.name);
			free(member.data);
			goto fail;
		}
		offset += (size_t)raw_size;

		/* Checks the current offset. */
		if (offset & 1) {
			/* Checks the current offset. */
			if (offset == size || data[offset] != '\n') {
				errno = EFTYPE;
				goto fail;
			}
			offset++;
		}
	}

	/* Reports successful completion. */
	return 0;
fail:
	archive_free(archive);

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the archive read operation.
 */
int
archive_read(
	const char *path,
	struct archive_file *archive)
{
	ssize_t n;
	struct stat st;
	unsigned char *data;
	size_t done;
	int fd, result;

	done = 0;

	fd = open(path, O_RDONLY);

	/* Checks the file descriptor. */
	if (fd < 0)
		return -1;

	/* Handles a failed fstat operation. */
	if (fstat(fd, &st) || st.st_size < 0 ||
	    (uintmax_t)st.st_size > SIZE_MAX) {
		close(fd);

		/* Handles the reported system error. */
		if (!errno)
			errno = EOVERFLOW;

		/* Reports operation failure. */
		return -1;
	}
	data = malloc(st.st_size ? (size_t)st.st_size : 1);

	/* Handles the data condition. */
	if (!data) {
		close(fd);

		/* Reports operation failure. */
		return -1;
	}
	while (done < (size_t)st.st_size) {
		n = read(fd, data + done, (size_t)st.st_size - done);

		/* Handles the reported system error. */
		if (n < 0 && errno == EINTR)
			continue;

		/* Checks the current item count. */
		if (n <= 0) {
			/* Checks the current item count. */
			if (!n)
				errno = EFTYPE;
			free(data);
			close(fd);

			/* Reports operation failure. */
			return -1;
		}
		done += (size_t)n;
	}
	close(fd);
	result = archive_read_memory(data, done, archive);
	free(data);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the archive write atomic operation.
 */
int
archive_write_atomic(
	const char *path,
	const struct archive_file *archive)
{
	size_t i_index_for;
	char *temporary;
	unsigned char *table;
	size_t table_size;
	size_t name_offset;
	size_t length;
	int table_written;
	int fd;
	int saved;

	length = strlen(path);
	fd = -1;
	table = NULL;

	/* Checks the current data length. */
	if (length > SIZE_MAX - 16) {
		errno = ENAMETOOLONG;

		/* Reports operation failure. */
		return -1;
	}
	temporary = malloc(length + 16);

	/* Handles the temporary condition. */
	if (!temporary)
		return -1;
	snprintf(temporary, length + 16, "%s.tmp.XXXXXX", path);
	fd = mkstemp(temporary);

	/* Checks the file descriptor. */
	if (fd < 0)
		goto fail;

	/* Handles the fchmod condition. */
	if (fchmod(fd, 0666) || write_all(fd, ARCHIVE_MAGIC, 8))
		goto fail;

	/* Lays out the long names, which are kept in one table of the archive. */
	table_size = archive_name_table_size(archive);
	if (table_size == SIZE_MAX) {
		errno = EOVERFLOW;
		goto fail;
	}
	if (table_size) {
		table = malloc(table_size);
		if (!table)
			goto fail;
		fill_name_table(archive, table);
	}
	table_written = 0;
	name_offset = 0;

	/* Process each remaining element. */
	for (i_index_for = 0; i_index_for < archive->count; i_index_for++) {
		/* The name table follows the symbol index, before the first ordinary member. */
		if (table_size && !table_written &&
		    !archive->members[i_index_for].special) {
			if (write_name_table(fd, table, table_size))
				goto fail;
			table_written = 1;
		}

		/* Handles a failed write member operation. */
		if (write_member(fd, &archive->members[i_index_for], name_offset))
			goto fail;
		if (needs_name_table(&archive->members[i_index_for]))
			name_offset += strlen(archive->members[i_index_for].name) + 2U;
	}

	/*
	 * Closes the file without forcing it to the device: the rename below
	 * makes the replacement atomic, and durability is left to the file
	 * system's own write-back, as other archivers do.
	 */
	if (close(fd)) {
		fd = -1;
		goto fail;
	}
	fd = -1;

	/* Handles the rename condition. */
	if (rename(temporary, path))
		goto fail;
	free(temporary);
	free(table);

	/* Reports successful completion. */
	return 0;
fail:
	saved = errno;

	/* Checks the file descriptor. */
	if (fd >= 0)
		close(fd);
	unlink(temporary);
	free(temporary);
	free(table);
	errno = saved;

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the archive free operation.
 */
void
archive_free(
	struct archive_file *archive)
{
	size_t i_index_for;

	/* Process each remaining element. */
	for (i_index_for = 0; i_index_for < archive->count; i_index_for++) {
		free(archive->members[i_index_for].name);
		free(archive->members[i_index_for].data);
	}
	free(archive->members);
	memset(archive, 0, sizeof(*archive));
}

/*
 * Implements the archive basename operation.
 */
const char *
archive_basename(
	const char *path)
{
	const char *slash;

	slash = strrchr(path, '/');

	/* Returns the computed result. */
	return slash ? slash + 1 : path;
}

/* Supports the parse number operation. */
static int
parse_number(
	const unsigned char *field,
	size_t width,
	unsigned base,
	uint64_t *value)
{
	unsigned digit;
	size_t i;
	uint64_t result;

	/* Continue while the operation condition remains true. */
	i = 0;
	result = 0;
	while (i < width && field[i] == ' ')
		i++;

	/* Checks the current index. */
	if (i == width) {
		*value = 0;
		/* Reports successful completion. */
		return 0;
	}

	/* Process each element required by the operation. */
	for (; i < width && field[i] != ' '; i++) {
		/* Handles the field condition. */
		if (field[i] < '0' || field[i] > '9')
			return -1;
		digit = field[i] - '0';

		/* Handles the digit condition. */
		if (digit >= base || result > (UINT64_MAX - digit) / base)
			return -1;
		result = result * base + digit;
	}
	while (i < width) {
		/* Handles the field condition. */
		if (field[i++] != ' ')
			return -1;
	}
	*value = result;
	/* Reports successful completion. */
	return 0;
}

/* Supports the copy name operation. */
static char *
copy_name(
	const unsigned char *name,
	size_t length)
{
	char *result;

	/* Process each remaining element. */
	while (length && (name[length - 1] == ' ' || name[length - 1] == '/' ||
			  name[length - 1] == '\0'))
		length--;
	result = malloc(length + 1);

	/* Checks the operation result. */
	if (!result)
		return NULL;
	memcpy(result, name, length);
	result[length] = '\0';

	/* Returns the computed result. */
	return result;
}

/*
 * Tells whether a member is an index or a name table.
 *
 * Only the GNU symbol table "/", the GNU long name table "//", the 64-bit
 * symbol table "/SYM64/" and the BSD index "__.SYMDEF..." are special.  A
 * header name such as "/123", which refers to the long name table, is an
 * ordinary member.
 */
static int
special_field(
	const char *field,
	const char *name)
{
	/* The GNU symbol table and the long name table. */
	if (!strcmp(field, "/               ") ||
	    !strcmp(field, "//              "))
		return 1;

	/* The 64-bit GNU symbol table. */
	if (!memcmp(field, "/SYM64/", 7))
		return 1;

	/* The BSD index, with or without the sorted marker. */
	if (!strncmp(name, "__.SYMDEF", 9))
		return 1;

	/* Everything else is an ordinary member. */
	return 0;
}

/* Supports the gnu name operation. */
static char *
gnu_name(
	const unsigned char *table,
	size_t table_size,
	uint64_t offset)
{
	char *function_result;
	size_t end;

	/* Checks the current offset. */
	if (offset >= table_size)
		return NULL;

	/* Process each remaining element. */
	end = (size_t)offset;
	while (end < table_size && table[end] != '\n' && table[end] != '\0')
		end++;

	/* Obtains the copy name result. */
	function_result = copy_name(table + (size_t)offset, end - (size_t)offset);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the append member operation. */
static int
append_member(
	struct archive_file *archive,
	struct archive_member *member)
{
	struct archive_member *members;

	/* Handles the archive condition. */
	if (archive->count == SIZE_MAX / sizeof(*members)) {
		errno = EOVERFLOW;

		/* Reports operation failure. */
		return -1;
	}
	members =
	    realloc(archive->members, (archive->count + 1) * sizeof(*members));

	/* Handles the members condition. */
	if (!members)
		return -1;
	archive->members = members;
	archive->members[archive->count++] = *member;

	/* Reports successful completion. */
	return 0;
}

/* Supports the write all operation. */
static int
write_all(
	int fd,
	const void *buffer,
	size_t size)
{
	ssize_t n;
	const unsigned char *p;

	/* Process each remaining element. */
	p = buffer;
	while (size) {
		n = write(fd, p, size);

		/* Checks the current item count. */
		if (n < 0) {
			/* Handles the reported system error. */
			if (errno == EINTR)
				continue;

			/* Reports operation failure. */
			return -1;
		}
		p += (size_t)n;
		size -= (size_t)n;
	}

	/* Reports successful completion. */
	return 0;
}

/* Tells whether the name of a member is kept in the name table. */
static int
needs_name_table(
	const struct archive_member *member)
{
	/* A special member has its own header name. */
	if (member->special)
		return 0;

	/* A name that does not fit the 16-byte field with its slash, or has a slash or a space. */
	return strlen(member->name) > 15 || strchr(member->name, '/') != NULL ||
	       strchr(member->name, ' ') != NULL;
}

/*
 * Gives the size of the name table of an archive, or 0 when no name needs it.
 *
 * The table is the contents of the "//" member: each long name, then a slash
 * and a newline.  The caller that builds a symbol index needs the size to
 * place the members.
 */
size_t
archive_name_table_size(
	const struct archive_file *archive)
{
	size_t i;
	size_t length;
	size_t size;

	size = 0;
	for (i = 0; i < archive->count; i++) {
		if (!needs_name_table(&archive->members[i]))
			continue;
		length = strlen(archive->members[i].name);
		if (length > SIZE_MAX - 2U || size > SIZE_MAX - length - 2U)
			return SIZE_MAX;
		size += length + 2U;
	}

	/* Reports the size of the table. */
	return size;
}

/* Fills the name table; its size is given by archive_name_table_size. */
static void
fill_name_table(
	const struct archive_file *archive,
	unsigned char *table)
{
	size_t i;
	size_t length;
	size_t size;

	size = 0;
	for (i = 0; i < archive->count; i++) {
		if (!needs_name_table(&archive->members[i]))
			continue;
		length = strlen(archive->members[i].name);
		memcpy(table + size, archive->members[i].name, length);
		table[size + length] = '/';
		table[size + length + 1U] = '\n';
		size += length + 2U;
	}
}

/* Writes the "//" member that holds the name table. */
static int
write_name_table(
	int fd,
	const unsigned char *table,
	size_t size)
{
	char header[ARCHIVE_HEADER_SIZE];

	memset(header, ' ', sizeof(header));
	memcpy(header, "//", 2);
	if (put_field(header + 16, 12, 0, 10) ||
	    put_field(header + 28, 6, 0, 10) ||
	    put_field(header + 34, 6, 0, 10) ||
	    put_field(header + 40, 8, 0, 8) ||
	    put_field(header + 48, 10, size, 10)) {
		errno = EOVERFLOW;
		return -1;
	}
	header[58] = '`';
	header[59] = '\n';

	/* The contents are followed by a newline when their size is odd. */
	if (write_all(fd, header, sizeof(header)) ||
	    write_all(fd, table, size) ||
	    ((size & 1) && write_all(fd, "\n", 1)))
		return -1;

	/* Reports successful completion. */
	return 0;
}

/*
 * Removes the members that are an index or a name table.
 *
 * An index describes the old layout and the name table is written again from
 * the names of the members, so the callers that rewrite an archive drop them.
 */
void
archive_drop_special_members(
	struct archive_file *archive)
{
	size_t index;

	/* Visits every member; the ones behind a removed member move up. */
	index = 0;
	while (index < archive->count) {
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

/* Supports the write member operation. */
static int
write_member(
	int fd,
	const struct archive_member *member,
	size_t name_offset)
{
	char header[ARCHIVE_HEADER_SIZE];
	size_t name_length;
	int length;

	name_length = strlen(member->name);
	memset(header, ' ', sizeof(header));

	/* Handles the member condition. */
	if (member->special) {
		/* An index keeps its own name in the header. */
		if (name_length > 16) {
			errno = EINVAL;
			return -1;
		}
		memcpy(header, member->name, name_length);
	} else if (needs_name_table(member)) {
		/* The header names the offset of the name in the name table. */
		length = snprintf(header, 16, "/%zu", name_offset);
		if (length < 0 || length > 15) {
			errno = EOVERFLOW;
			return -1;
		}
		memset(header + length, ' ', 16 - (size_t)length);
	} else {
		memcpy(header, member->name, name_length);
		header[name_length] = '/';
	}

	/* Handles a failed put field operation. */
	if (put_field(header + 16, 12, member->mtime, 10) ||
	    put_field(header + 28, 6, member->uid, 10) ||
	    put_field(header + 34, 6, member->gid, 10) ||
	    put_field(header + 40, 8, member->mode, 8) ||
	    put_field(header + 48, 10, member->size, 10)) {
		errno = EOVERFLOW;

		/* Reports operation failure. */
		return -1;
	}
	header[58] = '`';
	header[59] = '\n';

	/* Handles a failed write all operation. */
	if (write_all(fd, header, sizeof(header)) ||
	    (member->size && write_all(fd, member->data, member->size)) ||
	    ((member->size & 1) && write_all(fd, "\n", 1)))

		/* Reports operation failure. */
		return -1;

	/* Reports successful completion. */
	return 0;
}

/* Supports the put field operation. */
static int
put_field(
	char *field,
	size_t width,
	uint64_t value,
	unsigned base)
{
	char number[32];
	int length;

	/* Handles the base condition. */
	if (base == 8) {
		length = snprintf(number, sizeof(number), "%llo",
				  (unsigned long long)value);
	} else {
		length = snprintf(number, sizeof(number), "%llu",
				  (unsigned long long)value);
	}

	/* Checks the current data length. */
	if (length < 0 || (size_t)length > width)
		return -1;
	memcpy(field, number, (size_t)length);
	memset(field + length, ' ', width - (size_t)length);

	/* Reports successful completion. */
	return 0;
}
