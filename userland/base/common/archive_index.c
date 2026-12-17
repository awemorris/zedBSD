/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the shared archive symbol index.
 *
 * The index is the first member of an archive, named "/", and holds the
 * number of symbols, the offset of the member that defines each symbol, and
 * the symbol names.  Every number is stored in big-endian order.
 */

#include "userland/base/common/archive.h"
#include "userland/base/common/elf_symbols.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * One global symbol of the archive and the member that defines it.
 *
 * The name points into a symbol table that the caller keeps alive while the
 * index is being built.
 */
struct index_symbol {
	const char *name;
	size_t member;
};

static int collect_symbols(const struct archive_file *archive, struct elf_symbol_table *tables, struct index_symbol **symbols, size_t *symbol_count, size_t *names_size);
static int make_index_member(const struct archive_file *archive, const struct index_symbol *symbols, size_t symbol_count, size_t names_size, struct archive_member *index_member);
static int insert_front(struct archive_file *archive, struct archive_member *member);
static void put_be32(unsigned char *destination, uint32_t value);
static size_t stored_member_size(const struct archive_member *member);

/*
 * Builds the symbol index of an archive and puts it first.
 *
 * Every member that is an ELF object contributes its global and weak defined
 * symbols.  The archive must not hold an index already.
 */
int
archive_build_symbol_index(
	struct archive_file *archive)
{
	struct elf_symbol_table *tables;
	struct index_symbol *symbols;
	struct archive_member index_member;
	size_t member_count;
	size_t table_count;
	size_t symbol_count;
	size_t names_size;
	size_t member;
	int saved_errno;
	int status;

	/* Remembers how many members the tables are for, before the index is added. */
	member_count = archive->count;
	symbols = NULL;
	symbol_count = 0;
	names_size = 0;
	memset(&index_member, 0, sizeof(index_member));

	/* An empty archive still gets one table, so the allocation is never empty. */
	table_count = member_count;
	if (table_count == 0U)
		table_count = 1U;

	/* Allocates one symbol table per member. */
	tables = calloc(table_count, sizeof(*tables));
	if (tables == NULL)
		return -1;

	/* Reads the symbols of every member. */
	status = collect_symbols(archive, tables, &symbols, &symbol_count, &names_size);

	/* Builds the index member from the symbols. */
	if (status == 0) {
		status = make_index_member(archive, symbols, symbol_count, names_size, &index_member);
	}

	/* Puts the index member in front of the others. */
	if (status == 0) {
		status = insert_front(archive, &index_member);
	}

	/* Releases what the build used; a member that was not inserted is freed too. */
	saved_errno = errno;
	for (member = 0; member < member_count; member++)
		elf_symbols_free(&tables[member]);

	/* The tables, the symbol list and a member that was not inserted are freed. */
	free(tables);
	free(symbols);
	free(index_member.name);
	free(index_member.data);
	errno = saved_errno;

	/* Reports why the index could not be built. */
	if (status != 0)
		return -1;

	/* Succeeded: the archive starts with its symbol index. */
	return 0;
}

/* Reads each member's symbols and lists the global ones in member order. */
static int
collect_symbols(
	const struct archive_file *archive,
	struct elf_symbol_table *tables,
	struct index_symbol **symbols,
	size_t *symbol_count,
	size_t *names_size)
{
	struct elf_symbol_record *symbol;
	struct index_symbol *grown;
	size_t name_length;
	size_t member;
	size_t item;
	int status;

	/* Visits every member in order, so each member's symbols stay together. */
	for (member = 0; member < archive->count; member++) {
		/* Reads the member's symbols. */
		status = elf_symbols_read(archive->members[member].data,
					  archive->members[member].size, 0,
					  &tables[member]);

		/* A member that is not an object has no symbols to index. */
		if (status != 0 && (errno == EINVAL || errno == ENOENT))
			continue;

		/* Any other failure ends the build. */
		if (status != 0)
			return -1;

		/* Lists the member's global and weak defined symbols. */
		for (item = 0; item < tables[member].count; item++) {
			symbol = &tables[member].symbols[item];

			/* Local, undefined and unnamed symbols are not indexed. */
			if ((symbol->binding != 1U && symbol->binding != 2U) ||
			    symbol->section == 0U || symbol->name[0] == '\0')
				continue;

			/* Refuses counts that cannot be represented. */
			name_length = strlen(symbol->name) + 1U;
			if (*symbol_count == SIZE_MAX / sizeof(**symbols) ||
			    *names_size > SIZE_MAX - name_length) {
				errno = EOVERFLOW;
				return -1;
			}

			/* Makes room for one more symbol. */
			grown = realloc(*symbols, (*symbol_count + 1U) * sizeof(**symbols));
			if (grown == NULL)
				return -1;

			/* The list now lives in the larger block. */
			*symbols = grown;

			/* Records the symbol and the member that defines it. */
			(*symbols)[*symbol_count].name = symbol->name;
			(*symbols)[*symbol_count].member = member;
			(*symbol_count)++;
			*names_size += name_length;
		}
	}

	/* Succeeded: the symbols are listed. */
	return 0;
}

/* Lays out the index member's bytes from the listed symbols. */
static int
make_index_member(
	const struct archive_file *archive,
	const struct index_symbol *symbols,
	size_t symbol_count,
	size_t names_size,
	struct archive_member *index_member)
{
	unsigned char *names;
	size_t data_size;
	size_t allocation;
	size_t member_offset;
	size_t stored;
	size_t length;
	size_t member;
	size_t item;

	/* Refuses counts that the index cannot represent. */
	if (symbol_count > UINT32_MAX ||
	    symbol_count > (SIZE_MAX - 4U - names_size) / 4U) {
		errno = EOVERFLOW;
		return -1;
	}

	/* Allocates the member's name and bytes. */
	data_size = 4U + symbol_count * 4U + names_size;
	allocation = data_size;
	if (allocation == 0U)
		allocation = 1U;

	/* Allocates the name and the bytes. */
	index_member->name = strdup("/");
	index_member->data = malloc(allocation);
	if (index_member->name == NULL || index_member->data == NULL)
		return -1;

	/* Describes the member as an index that the archive writer stores as is. */
	index_member->size = data_size;
	index_member->mode = 0;
	index_member->special = 1;

	/* The first word is the symbol count. */
	put_be32(index_member->data, (uint32_t)symbol_count);

	/* The first member starts after the magic, the index header and the index. */
	member_offset = 8U + 60U + data_size + (data_size & 1U);

	/* Stores, for every symbol, the offset of the member that defines it. */
	item = 0;
	for (member = 0; member < archive->count; member++) {
		/* The size this member takes in the file decides where the next starts. */
		stored = stored_member_size(&archive->members[member]);
		if (stored == SIZE_MAX || member_offset > UINT32_MAX) {
			errno = EOVERFLOW;
			return -1;
		}

		/* Every symbol of this member points at its first byte. */
		while (item < symbol_count && symbols[item].member == member) {
			put_be32(index_member->data + 4U + item * 4U,
				 (uint32_t)member_offset);
			item++;
		}

		/* Moves on to the next member. */
		if (member_offset > SIZE_MAX - stored) {
			errno = EOVERFLOW;
			return -1;
		}

		/* The next member starts after this one. */
		member_offset += stored;
	}

	/* Copies the symbol names after the offsets, in the same order. */
	names = index_member->data + 4U + symbol_count * 4U;
	for (item = 0; item < symbol_count; item++) {
		length = strlen(symbols[item].name) + 1U;
		memcpy(names, symbols[item].name, length);
		names += length;
	}

	/* Succeeded: the index member is complete. */
	return 0;
}

/* Puts a member in front of the others and takes over its storage. */
static int
insert_front(
	struct archive_file *archive,
	struct archive_member *member)
{
	struct archive_member *members;

	/* Refuses a member count that cannot grow. */
	if (archive->count == SIZE_MAX / sizeof(*members)) {
		errno = EOVERFLOW;
		return -1;
	}

	/* Makes room for one more member. */
	members = realloc(archive->members, (archive->count + 1U) * sizeof(*members));
	if (members == NULL)
		return -1;

	/* Shifts the members up and puts the new one first. */
	archive->members = members;
	memmove(members + 1, members, archive->count * sizeof(*members));
	members[0] = *member;
	archive->count++;

	/* The archive owns the name and bytes now, so the caller has nothing to free. */
	memset(member, 0, sizeof(*member));

	/* Succeeded: the member is first. */
	return 0;
}

/* Stores a 32-bit number in big-endian order. */
static void
put_be32(
	unsigned char *destination,
	uint32_t value)
{
	destination[0] = (unsigned char)(value >> 24);
	destination[1] = (unsigned char)(value >> 16);
	destination[2] = (unsigned char)(value >> 8);
	destination[3] = (unsigned char)value;
}

/* Gives the number of bytes a member takes in the archive file, header included. */
static size_t
stored_member_size(
	const struct archive_member *member)
{
	const char *spaced;
	size_t name_length;
	size_t stored;

	/* Starts from the contents. */
	name_length = strlen(member->name);
	stored = member->size;

	/* Finds out whether the name has to be stored in front of the contents. */
	spaced = strchr(member->name, ' ');

	/* A name that does not fit the header is stored in front of the contents. */
	if (name_length > 15U || spaced != NULL) {
		name_length = archive_stored_name_length(name_length);
		if (name_length == SIZE_MAX || stored > SIZE_MAX - name_length)
			return SIZE_MAX;

		/* The name takes room in front of the contents. */
		stored += name_length;
	}

	/* Refuses a size that overflows once the header and the padding are added. */
	if (stored > SIZE_MAX - 60U - (stored & 1U))
		return SIZE_MAX;

	/* The header, the contents and one padding byte for an odd size. */
	return 60U + stored + (stored & 1U);
}
