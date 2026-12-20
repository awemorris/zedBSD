/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the ELF output of the zedBSD objcopy command.
 *
 * The new file is made from the old one in three steps: decide which
 * sections go, make the new contents of the sections that change (the symbol
 * tables, the relocation tables that name symbols, the section groups), and
 * lay the file out again.  What a loader maps keeps its place in the file;
 * the sections that do not occupy memory are written after it.  Section
 * numbers are renumbered everywhere they are stored: the headers, the symbol
 * table, the relocation tables and the groups.
 *
 * The file is read and written as bytes in its own class and byte order, so
 * the result does not depend on the host.  A file with extended section
 * numbering (0xff00 sections or more) or an extended section index table is
 * refused.
 */

#include "userland/base/objcopy/objcopy.h"
#include "userland/base/common/elf_strip.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ELF_HEADER_SIZE_32 52U
#define ELF_HEADER_SIZE_64 64U
#define SECTION_HEADER_SIZE_32 40U
#define SECTION_HEADER_SIZE_64 64U
#define SYMBOL_SIZE_32 16U
#define SYMBOL_SIZE_64 24U
#define RELOCATION_SIZE_32 8U
#define RELOCATION_SIZE_64 16U
#define RELOCATION_ADDEND_SIZE_32 12U
#define RELOCATION_ADDEND_SIZE_64 24U

/* The marker of a symbol that has no place in the new symbol table. */
#define SYMBOL_DROPPED ((size_t)-1)

/*
 * The largest output the command makes, 4 GiB.  A larger string table or
 * file than the input could be asked for by a damaged file whose many
 * symbols all name one long string, so the size is limited.
 */
#define OUTPUT_LIMIT ((uint64_t)1 << 32)

/*
 * The largest section alignment the layout pads to.  A larger value in a
 * file is treated as damage.
 */
#define ALIGN_LIMIT ((uint64_t)1 << 30)

/*
 * Everything one rewrite knows about the file and the decisions made so far.
 *
 * It lives for the length of one objcopy_rewrite_elf call and owns every
 * array it points to.  The arrays are indexed by the section number of the
 * input file.  content[i] is NULL while the bytes of section i are the
 * input's; once the section's bytes change it is the new bytes, content_size[i]
 * long.  symbol_map[i] is set only for a symbol table that lost symbols, and
 * holds for each old symbol its new index or SYMBOL_DROPPED.
 */
struct rewrite {
	const struct elf_file *file;
	const struct objcopy_options *options;
	size_t count;
	unsigned char *removed;
	size_t *new_index;
	size_t new_count;
	uint32_t *new_link;
	uint32_t *new_info;
	unsigned char **content;
	uint64_t *content_size;
	size_t **symbol_map;
	uint64_t *new_offset;
	unsigned char *moves;
	int changed;
};

/*
 * What is decided about one symbol table before it is written.
 *
 * It lives for the length of one table's rewrite.  map holds, for each old
 * symbol, its place in the new table or SYMBOL_DROPPED; referenced marks the
 * symbols a relocation or a group names.  kept is the number of symbols that
 * stay and locals the number of those before the first non-local one.
 * dropped, renamed and remapped say that some symbol was dropped, renamed or
 * pointed at another section number.
 */
struct symbol_plan {
	size_t *map;
	unsigned char *referenced;
	size_t symbol_count;
	size_t strings;
	size_t kept;
	size_t locals;
	size_t symbol_size;
	size_t entry_size;
	size_t shndx_offset;
	uint64_t strings_size;
	int dropped;
	int renamed;
	int remapped;
};

static uint16_t get16(const unsigned char *bytes, int big_endian);
static uint32_t get32(const unsigned char *bytes, int big_endian);
static uint64_t get64(const unsigned char *bytes, int big_endian);
static void put16(unsigned char *bytes, uint16_t value, int big_endian);
static void put32(unsigned char *bytes, uint32_t value, int big_endian);
static void put64(unsigned char *bytes, uint64_t value, int big_endian);
static void refuse(const struct objcopy_options *options, const char *text);
static void refuse_removal(const struct objcopy_options *options, const char *name, const char *why);
static void refuse_referrer(const struct objcopy_options *options, const char *name, const char *referrer);
static int name_listed(const struct objcopy_names *list, const char *name);
static int is_debug_name(const char *name);
static int info_is_section(const struct elf_file *file, const struct elf_file_section *section);
static int rewrite_open(struct rewrite *state, const struct elf_file *file, const struct objcopy_options *options);
static void rewrite_release(struct rewrite *state);
static int rewrite_mark_removals(struct rewrite *state);
static void rewrite_cascade_removals(struct rewrite *state);
static int rewrite_number_sections(struct rewrite *state);
static int rewrite_check_references(struct rewrite *state);
static int rewrite_symbol_tables(struct rewrite *state);
static int rewrite_symbol_table(struct rewrite *state, size_t table);
static int rewrite_plan_symbols(struct rewrite *state, size_t table, struct symbol_plan *plan);
static int rewrite_build_symbols(struct rewrite *state, size_t table, struct symbol_plan *plan);
static int rewrite_mark_referenced(struct rewrite *state, size_t table, unsigned char *referenced);
static const char *rewrite_symbol_name(const struct rewrite *state, size_t table, size_t strings, const struct elf_file_symbol *symbol);
static int rewrite_strings_shared(const struct rewrite *state, size_t table, size_t strings);
static int rewrite_relocations(struct rewrite *state);
static int rewrite_groups(struct rewrite *state);
static int rewrite_layout(struct rewrite *state, unsigned char **out, size_t *out_size);
static void rewrite_write_header(const struct rewrite *state, unsigned char *image, uint64_t section_offset);
static void rewrite_write_section(const struct rewrite *state, unsigned char *image, size_t index, size_t position);
static int rewrite_strip(const struct objcopy_options *options, unsigned char **image, size_t *image_size, const unsigned char *input, size_t input_size);

/*
 * Makes a new ELF file from an ELF file with the requested sections removed
 * and symbols renamed.
 *
 * Sections come out in this order of reasons: the names of the remove list,
 * every section but the names of the only list (when it has any; the section
 * name table always stays), and the debugging sections when strip_debug is
 * set.  A relocation section goes with the section it applies to.  The
 * strip_all option then applies what the strip command does to the result.
 */
int
objcopy_rewrite_elf(
	const struct elf_file *file,
	const struct objcopy_options *options,
	unsigned char **out,
	size_t *out_size)
{
	struct rewrite state;
	unsigned char *image;
	size_t image_size;
	int error;

	/* Prepares the arrays that hold the decisions. */
	error = rewrite_open(&state, file, options);
	if (error != 0)
		return error;

	/* Decides which sections go. */
	error = rewrite_mark_removals(&state);
	if (error != 0) {
		rewrite_release(&state);
		return error;
	}

	/* Gives the sections that stay their new numbers. */
	error = rewrite_number_sections(&state);
	if (error != 0) {
		rewrite_release(&state);
		return error;
	}

	/* Makes sure no section that stays points at one that goes. */
	error = rewrite_check_references(&state);
	if (error != 0) {
		rewrite_release(&state);
		return error;
	}

	/* Makes the new symbol tables, dropping and renaming symbols. */
	error = rewrite_symbol_tables(&state);
	if (error != 0) {
		rewrite_release(&state);
		return error;
	}

	/* Makes the relocation tables that name symbols agree with them. */
	error = rewrite_relocations(&state);
	if (error != 0) {
		rewrite_release(&state);
		return error;
	}

	/* Makes the section groups agree with the new numbers. */
	error = rewrite_groups(&state);
	if (error != 0) {
		rewrite_release(&state);
		return error;
	}

	/* Writes the new file, or copies the old one when nothing changes. */
	image = NULL;
	image_size = 0;
	if (state.changed) {
		error = rewrite_layout(&state, &image, &image_size);
		if (error != 0) {
			rewrite_release(&state);
			return error;
		}
	}

	/* The decisions are no longer needed. */
	rewrite_release(&state);

	/* Applies the strip command's work when it was asked for. */
	error = rewrite_strip(options, &image, &image_size, file->data, file->size);
	if (error != 0) {
		free(image);
		return error;
	}

	/* A file that nothing changed is copied as it is. */
	if (image == NULL) {
		image = malloc(file->size + 1U);
		if (image == NULL)
			return ENOMEM;

		memcpy(image, file->data, file->size);
		image_size = file->size;
	}

	/* Hands the new file to the caller. */
	*out = image;
	*out_size = image_size;

	/* Succeeded: the new file is made. */
	return 0;
}

/* Reads a 16-bit number of the file's byte order. */
static uint16_t
get16(
	const unsigned char *bytes,
	int big_endian)
{
	/* The first byte is the high one in a big endian file. */
	if (big_endian)
		return (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);

	/* The first byte is the low one in a little endian file. */
	return (uint16_t)(((uint16_t)bytes[1] << 8) | bytes[0]);
}

/* Reads a 32-bit number of the file's byte order. */
static uint32_t
get32(
	const unsigned char *bytes,
	int big_endian)
{
	uint32_t high;
	uint32_t low;

	/* The two halves in the file's order. */
	if (big_endian) {
		high = get16(bytes, 1);
		low = get16(bytes + 2, 1);
	} else {
		low = get16(bytes, 0);
		high = get16(bytes + 2, 0);
	}

	/* Joins the halves. */
	return (high << 16) | low;
}

/* Reads a 64-bit number of the file's byte order. */
static uint64_t
get64(
	const unsigned char *bytes,
	int big_endian)
{
	uint64_t high;
	uint64_t low;

	/* The two halves in the file's order. */
	if (big_endian) {
		high = get32(bytes, 1);
		low = get32(bytes + 4, 1);
	} else {
		low = get32(bytes, 0);
		high = get32(bytes + 4, 0);
	}

	/* Joins the halves. */
	return (high << 32) | low;
}

/* Stores a 16-bit number in the file's byte order. */
static void
put16(
	unsigned char *bytes,
	uint16_t value,
	int big_endian)
{
	/* The high byte goes first in a big endian file. */
	if (big_endian) {
		bytes[0] = (unsigned char)(value >> 8);
		bytes[1] = (unsigned char)(value & 0xffU);
	} else {
		bytes[0] = (unsigned char)(value & 0xffU);
		bytes[1] = (unsigned char)(value >> 8);
	}
}

/* Stores a 32-bit number in the file's byte order. */
static void
put32(
	unsigned char *bytes,
	uint32_t value,
	int big_endian)
{
	/* The high half goes first in a big endian file. */
	if (big_endian) {
		put16(bytes, (uint16_t)(value >> 16), 1);
		put16(bytes + 2, (uint16_t)(value & 0xffffU), 1);
	} else {
		put16(bytes, (uint16_t)(value & 0xffffU), 0);
		put16(bytes + 2, (uint16_t)(value >> 16), 0);
	}
}

/* Stores a 64-bit number in the file's byte order. */
static void
put64(
	unsigned char *bytes,
	uint64_t value,
	int big_endian)
{
	/* The high half goes first in a big endian file. */
	if (big_endian) {
		put32(bytes, (uint32_t)(value >> 32), 1);
		put32(bytes + 4, (uint32_t)(value & 0xffffffffU), 1);
	} else {
		put32(bytes, (uint32_t)(value & 0xffffffffU), 0);
		put32(bytes + 4, (uint32_t)(value >> 32), 0);
	}
}

/* Copies the reason of a refusal into the caller's message buffer. */
static void
refuse(
	const struct objcopy_options *options,
	const char *text)
{
	/* The caller may not want the reason. */
	if (options->message == NULL || options->message_size == 0)
		return;

	/* Stores the reason, cut to fit. */
	snprintf(options->message, options->message_size, "%s", text);
}

/* Refuses to remove a section, saying why it has to stay. */
static void
refuse_removal(
	const struct objcopy_options *options,
	const char *name,
	const char *why)
{
	/* The caller may not want the reason. */
	if (options->message == NULL || options->message_size == 0)
		return;

	/* Stores the reason, cut to fit. */
	snprintf(options->message, options->message_size, "cannot remove '%s': %s", name, why);
}

/* Refuses to remove a section that another section that stays refers to. */
static void
refuse_referrer(
	const struct objcopy_options *options,
	const char *name,
	const char *referrer)
{
	/* The caller may not want the reason. */
	if (options->message == NULL || options->message_size == 0)
		return;

	/* Stores the reason, cut to fit. */
	snprintf(options->message, options->message_size, "cannot remove '%s': section '%s' refers to it", name, referrer);
}

/* Tells whether a name is in a list of names. */
static int
name_listed(
	const struct objcopy_names *list,
	const char *name)
{
	size_t index;
	int different;

	/* Looks for the name in the list. */
	for (index = 0;
	     index < list->count;
	     index++) {
		different = strcmp(list->names[index], name);
		if (different == 0)
			return 1;
	}

	/* The name is not in the list. */
	return 0;
}

/* Tells whether a section name is one of the debugging sections. */
static int
is_debug_name(
	const char *name)
{
	int different;

	/* The DWARF sections and their compressed spelling. */
	different = strncmp(name, ".debug", 6);
	if (different == 0)
		return 1;
	different = strncmp(name, ".zdebug", 7);
	if (different == 0)
		return 1;

	/* The line table of the older formats. */
	different = strcmp(name, ".line");
	if (different == 0)
		return 1;

	/* The stabs sections. */
	different = strncmp(name, ".stab", 5);
	if (different == 0)
		return 1;

	/* The name is not that of a debugging section. */
	return 0;
}

/*
 * Tells whether the sh_info of a section holds the number of another section.
 *
 * A relocation section names the section it applies to; so does any
 * section with SHF_INFO_LINK.  The info of a symbol table and of a group is a
 * symbol number.
 */
static int
info_is_section(
	const struct elf_file *file,
	const struct elf_file_section *section)
{
	/* The info of these is a symbol number, whatever the flags say. */
	if (section->type == ELF_FILE_SHT_SYMTAB)
		return 0;
	if (section->type == ELF_FILE_SHT_DYNSYM)
		return 0;
	if (section->type == ELF_FILE_SHT_GROUP)
		return 0;

	/* A relocation section of an object file always applies to a section. */
	if (section->type == ELF_FILE_SHT_REL || section->type == ELF_FILE_SHT_RELA) {
		if (file->header.type == ELF_FILE_ET_REL)
			return 1;
	}

	/* The flag says that the info names a section. */
	if ((section->flags & ELF_FILE_SHF_INFO_LINK) != 0)
		return 1;

	/* The info is a plain number. */
	return 0;
}

/* Allocates the arrays of a rewrite and checks that the file can be rewritten. */
static int
rewrite_open(
	struct rewrite *state,
	const struct elf_file *file,
	const struct objcopy_options *options)
{
	size_t index;
	size_t slots;

	/* Starts with nothing allocated. */
	memset(state, 0, sizeof(*state));
	state->file = file;
	state->options = options;
	state->count = file->section_count;

	/* Refuses the forms this command does not rewrite. */
	if (state->count >= ELF_FILE_SHN_LORESERVE) {
		refuse(options, "extended section numbering is not supported");
		return EINVAL;
	}
	for (index = 0;
	     index < state->count;
	     index++) {
		if (file->sections[index].type == ELF_FILE_SHT_SYMTAB_SHNDX) {
			refuse(options, "extended section index tables are not supported");
			return EINVAL;
		}
	}

	/* The section name table must be one of the sections. */
	if (state->count != 0 && file->header.shstrndx >= state->count) {
		refuse(options, "section name string table index is out of range");
		return EINVAL;
	}

	/* One slot more than the sections, so that an empty file allocates too. */
	slots = state->count + 1U;

	/* Allocates the arrays, one at a time. */
	state->removed = calloc(slots, sizeof(*state->removed));
	if (state->removed == NULL)
		goto nomem;

	state->new_index = calloc(slots, sizeof(*state->new_index));
	if (state->new_index == NULL)
		goto nomem;

	state->new_link = calloc(slots, sizeof(*state->new_link));
	if (state->new_link == NULL)
		goto nomem;

	state->new_info = calloc(slots, sizeof(*state->new_info));
	if (state->new_info == NULL)
		goto nomem;

	state->content = calloc(slots, sizeof(*state->content));
	if (state->content == NULL)
		goto nomem;

	state->content_size = calloc(slots, sizeof(*state->content_size));
	if (state->content_size == NULL)
		goto nomem;

	state->symbol_map = calloc(slots, sizeof(*state->symbol_map));
	if (state->symbol_map == NULL)
		goto nomem;

	state->new_offset = calloc(slots, sizeof(*state->new_offset));
	if (state->new_offset == NULL)
		goto nomem;

	state->moves = calloc(slots, sizeof(*state->moves));
	if (state->moves == NULL)
		goto nomem;

	/* The links and infos stay what they are until a decision changes them. */
	for (index = 0;
	     index < state->count;
	     index++) {
		state->new_link[index] = file->sections[index].link;
		state->new_info[index] = file->sections[index].info;
	}

	/* Succeeded: the arrays are ready. */
	return 0;

nomem:
	/* Gives back what was allocated. */
	rewrite_release(state);
	return ENOMEM;
}

/* Frees every array of a rewrite. */
static void
rewrite_release(
	struct rewrite *state)
{
	size_t index;

	/* The new contents and the symbol maps are owned one by one. */
	if (state->content != NULL) {
		for (index = 0;
		     index < state->count;
		     index++)
			free(state->content[index]);
	}
	if (state->symbol_map != NULL) {
		for (index = 0;
		     index < state->count;
		     index++)
			free(state->symbol_map[index]);
	}

	/* The arrays themselves. */
	free(state->removed);
	free(state->new_index);
	free(state->new_link);
	free(state->new_info);
	free(state->content);
	free(state->content_size);
	free(state->symbol_map);
	free(state->new_offset);
	free(state->moves);

	/* Leaves nothing dangling for a second release. */
	memset(state, 0, sizeof(*state));
}

/* Decides which sections go, from the options. */
static int
rewrite_mark_removals(
	struct rewrite *state)
{
	const struct objcopy_options *options;
	const char *name;
	size_t index;
	size_t names_index;
	int listed;

	/* Looks at each section but the null section. */
	options = state->options;
	names_index = state->file->header.shstrndx;

	/* An object file loses the relocations of every section the only list leaves out. */
	if (options->only.count != 0 && state->file->header.type == ELF_FILE_ET_REL) {
		refuse(options, "the only-section option cannot be used on a relocatable object");
		return EINVAL;
	}

	/* Marks the sections the options remove. */
	for (index = 1;
	     index < state->count;
	     index++) {
		name = elf_file_section_name(state->file, index);

		/* The section name table always stays, so removing it by name is an error. */
		if (index == names_index) {
			listed = name_listed(&options->remove, name);
			if (listed) {
				refuse(options, "cannot remove the section name string table");
				return EINVAL;
			}
			continue;
		}

		/* A name on the remove list goes. */
		listed = name_listed(&options->remove, name);
		if (listed) {
			state->removed[index] = 1;
			continue;
		}

		/* With an only list, a name that is not on it goes. */
		if (options->only.count != 0) {
			listed = name_listed(&options->only, name);
			if (!listed) {
				state->removed[index] = 1;
				continue;
			}
		}

		/* The debugging sections go when asked. */
		if (options->strip_debug) {
			listed = is_debug_name(name);
			if (listed)
				state->removed[index] = 1;
		}
	}

	/* The relocations of a section that goes go with it. */
	rewrite_cascade_removals(state);

	/* A loaded section of a linked file cannot go: the program headers still map it. */
	if (state->file->header.type == ELF_FILE_ET_EXEC || state->file->header.type == ELF_FILE_ET_DYN) {
		for (index = 1;
		     index < state->count;
		     index++) {
			if (state->removed[index] && (state->file->sections[index].flags & ELF_FILE_SHF_ALLOC) != 0) {
				refuse_removal(options, elf_file_section_name(state->file, index), "section is loaded");
				return EINVAL;
			}
		}
	}

	/* Succeeded: the removals are decided. */
	return 0;
}

/* Removes the relocation sections whose target section is removed. */
static void
rewrite_cascade_removals(
	struct rewrite *state)
{
	const struct elf_file_section *section;
	size_t index;
	int again;
	int is_section;

	/* Repeats until no section is newly marked. */
	again = 1;
	while (again) {
		again = 0;

		/* Looks at each relocation section that is still kept. */
		for (index = 1;
		     index < state->count;
		     index++) {
			section = &state->file->sections[index];
			if (state->removed[index])
				continue;
			if (section->type != ELF_FILE_SHT_REL && section->type != ELF_FILE_SHT_RELA)
				continue;

			/* Only a relocation section that names its target is looked at. */
			is_section = info_is_section(state->file, section);
			if (!is_section)
				continue;
			if (section->info == 0 || section->info >= state->count)
				continue;

			/* A relocation section whose target goes, goes too. */
			if (state->removed[section->info]) {
				state->removed[index] = 1;
				again = 1;
			}
		}
	}
}

/* Gives the sections that stay their numbers in the new file. */
static int
rewrite_number_sections(
	struct rewrite *state)
{
	size_t index;
	size_t next;

	/* Numbers the sections that stay, in their old order. */
	next = 0;
	for (index = 0;
	     index < state->count;
	     index++) {
		if (state->removed[index])
			continue;

		state->new_index[index] = next;
		next++;
	}
	state->new_count = next;

	/* Anything removed means the file has to be written again. */
	if (next != state->count)
		state->changed = 1;

	/* Succeeded: the numbers are given. */
	return 0;
}

/* Checks that every section that stays points at sections that stay. */
static int
rewrite_check_references(
	struct rewrite *state)
{
	const struct elf_file_section *section;
	const struct objcopy_options *options;
	size_t index;
	int is_section;

	/* Looks at the link and the info of each section that stays. */
	options = state->options;
	for (index = 1;
	     index < state->count;
	     index++) {
		if (state->removed[index])
			continue;
		section = &state->file->sections[index];

		/* The link names a section. */
		if (section->link != 0) {
			if (section->link >= state->count) {
				refuse(options, "section header link is out of range");
				return EINVAL;
			}
			if (state->removed[section->link]) {
				refuse_referrer(options, elf_file_section_name(state->file, section->link), elf_file_section_name(state->file, index));
				return EINVAL;
			}
			state->new_link[index] = (uint32_t)state->new_index[section->link];
		}

		/* The info names a section for some kinds of section. */
		is_section = info_is_section(state->file, section);
		if (is_section && section->info != 0) {
			if (section->info >= state->count) {
				refuse(options, "section header info is out of range");
				return EINVAL;
			}
			if (state->removed[section->info]) {
				refuse_referrer(options, elf_file_section_name(state->file, section->info), elf_file_section_name(state->file, index));
				return EINVAL;
			}
			state->new_info[index] = (uint32_t)state->new_index[section->info];
		}
	}

	/* Succeeded: no kept section points at a removed one. */
	return 0;
}

/* Makes the new contents of every symbol table that changes. */
static int
rewrite_symbol_tables(
	struct rewrite *state)
{
	const struct elf_file_section *section;
	size_t index;
	int error;

	/* Visits each symbol table that stays. */
	for (index = 1;
	     index < state->count;
	     index++) {
		if (state->removed[index])
			continue;
		section = &state->file->sections[index];
		if (section->type != ELF_FILE_SHT_SYMTAB && section->type != ELF_FILE_SHT_DYNSYM)
			continue;

		/* Renumbers, drops and renames the symbols of the table. */
		error = rewrite_symbol_table(state, index);
		if (error != 0)
			return error;
	}

	/* Succeeded: the symbol tables are done. */
	return 0;
}

/*
 * Marks the symbols of a table that the relocations and groups that stay
 * refer to.
 */
static int
rewrite_mark_referenced(
	struct rewrite *state,
	size_t table,
	unsigned char *referenced)
{
	const struct elf_file_section *section;
	struct elf_file_relocation relocation;
	size_t symbol_count;
	size_t index;
	size_t entry;
	size_t entries;
	int error;

	/* Looks at every relocation section that stays and uses the table. */
	symbol_count = elf_file_entry_count(state->file, table);
	for (index = 1;
	     index < state->count;
	     index++) {
		if (state->removed[index])
			continue;
		section = &state->file->sections[index];
		if (section->link != table)
			continue;

		/* A group names the symbol that signs it. */
		if (section->type == ELF_FILE_SHT_GROUP) {
			if (section->info < symbol_count)
				referenced[section->info] = 1;
			continue;
		}

		/* Only relocation sections name symbols otherwise. */
		if (section->type != ELF_FILE_SHT_REL && section->type != ELF_FILE_SHT_RELA)
			continue;

		/* Marks the symbol of each entry. */
		entries = elf_file_entry_count(state->file, index);
		for (entry = 0;
		     entry < entries;
		     entry++) {
			/* Reads one relocation entry. */
			error = elf_file_relocation(state->file, index, entry, &relocation);
			if (error != 0) {
				refuse(state->options, "damaged relocation section");
				return EINVAL;
			}

			/* A relocation names a symbol of the table. */
			if (relocation.symbol >= symbol_count) {
				refuse(state->options, "a relocation names a symbol outside the symbol table");
				return EINVAL;
			}
			referenced[relocation.symbol] = 1;
		}
	}

	/* Succeeded: the references are marked. */
	return 0;
}

/*
 * Finds the name a symbol has in the new table: the new name when the symbol
 * is renamed, the old one otherwise, or NULL when it has no name.  A symbol
 * whose name lies outside its string table is reported through the options
 * and also answered with NULL; the caller tells the cases apart by the
 * symbol's name offset.
 */
static const char *
rewrite_symbol_name(
	const struct rewrite *state,
	size_t table,
	size_t strings,
	const struct elf_file_symbol *symbol)
{
	const struct objcopy_renames *renames;
	const char *name;
	size_t index;
	int different;

	/* A symbol with no name offset has no name. */
	if (symbol->name == 0)
		return NULL;

	/* Reads the old name from the string table. */
	name = elf_file_string(state->file, strings, symbol->name);
	if (name == NULL)
		return NULL;

	/* Only the symbols of the .symtab are renamed. */
	if (state->file->sections[table].type != ELF_FILE_SHT_SYMTAB)
		return name;

	/* Looks for the symbol among the renames. */
	renames = &state->options->renames;
	for (index = 0;
	     index < renames->count;
	     index++) {
		different = strcmp(renames->old_names[index], name);
		if (different == 0)
			return renames->new_names[index];
	}

	/* The symbol keeps its name. */
	return name;
}

/*
 * Decides, for each symbol of a table that stays, whether it stays and what
 * its place and name are in the new table.
 *
 * A symbol of a section that is removed is an error unless it is the section
 * symbol, which is dropped when no relocation or group refers to it.
 */
static int
rewrite_plan_symbols(
	struct rewrite *state,
	size_t table,
	struct symbol_plan *plan)
{
	const struct elf_file_section *section;
	struct elf_file_symbol symbol;
	const char *name;
	const char *old_name;
	size_t index;
	int is_symtab;
	int error;

	/* The table, its strings and the layout of one symbol. */
	section = &state->file->sections[table];
	plan->entry_size = (size_t)section->entsize;
	plan->symbol_size = SYMBOL_SIZE_32;
	plan->shndx_offset = 14;
	if (state->file->is64) {
		plan->symbol_size = SYMBOL_SIZE_64;
		plan->shndx_offset = 6;
	}
	if (section->link == 0 || section->link >= state->count) {
		refuse(state->options, "symbol table has no string table");
		return EINVAL;
	}
	plan->strings = section->link;
	if (state->file->sections[plan->strings].type != ELF_FILE_SHT_STRTAB) {
		refuse(state->options, "symbol table has no string table");
		return EINVAL;
	}
	plan->symbol_count = elf_file_entry_count(state->file, table);
	if (plan->symbol_count != 0 && plan->entry_size < plan->symbol_size) {
		refuse(state->options, "symbol entry size is too small");
		return EINVAL;
	}

	/* Finds out which symbols the relocations and groups use. */
	plan->referenced = calloc(plan->symbol_count + 1U, 1);
	if (plan->referenced == NULL)
		return ENOMEM;

	error = rewrite_mark_referenced(state, table, plan->referenced);
	if (error != 0)
		return error;

	/* Allocates the map from old symbol numbers to new ones. */
	plan->map = malloc((plan->symbol_count + 1U) * sizeof(*plan->map));
	if (plan->map == NULL)
		return ENOMEM;

	/* Decides for each symbol whether it stays, and counts the new strings. */
	is_symtab = section->type == ELF_FILE_SHT_SYMTAB;
	plan->strings_size = 1;
	for (index = 0;
	     index < plan->symbol_count;
	     index++) {
		/* Reads the symbol. */
		error = elf_file_symbol(state->file, table, index, &symbol);
		if (error != 0) {
			refuse(state->options, "damaged symbol table");
			return EINVAL;
		}

		/* The symbol takes the next free place unless it is dropped below. */
		plan->map[index] = plan->kept;

		/* The null symbol and symbols of no section need no decision. */
		if (index != 0 && symbol.shndx != ELF_FILE_SHN_UNDEF && symbol.shndx < ELF_FILE_SHN_LORESERVE) {
			if (symbol.shndx >= state->count) {
				refuse(state->options, "symbol section index is out of range");
				return EINVAL;
			}

			/* A symbol of a removed section cannot stay, but its section symbol can be dropped. */
			if (state->removed[symbol.shndx]) {
				if (symbol.type != ELF_FILE_STT_SECTION || !is_symtab) {
					refuse_removal(state->options, elf_file_section_name(state->file, symbol.shndx), "symbols refer to it");
					return EINVAL;
				}
				if (plan->referenced[index]) {
					refuse_removal(state->options, elf_file_section_name(state->file, symbol.shndx), "relocations refer to it");
					return EINVAL;
				}
				plan->map[index] = SYMBOL_DROPPED;
				plan->dropped = 1;
				continue;
			}

			/* A symbol of a kept section follows the section to its new number. */
			if (state->new_index[symbol.shndx] != symbol.shndx)
				plan->remapped = 1;
		}

		/* Counts the symbol, and its name for the new strings. */
		plan->kept++;
		if (index < section->info)
			plan->locals++;
		name = rewrite_symbol_name(state, table, plan->strings, &symbol);
		if (symbol.name != 0 && name == NULL) {
			refuse(state->options, "symbol name is outside its string table");
			return EINVAL;
		}
		if (name == NULL)
			continue;
		plan->strings_size += (uint64_t)strlen(name) + 1U;
		if (plan->strings_size >= OUTPUT_LIMIT || plan->strings_size >= (uint64_t)SIZE_MAX) {
			refuse(state->options, "string table would be too large");
			return EINVAL;
		}

		/* A name that is not the one in the old strings is a rename. */
		old_name = elf_file_string(state->file, plan->strings, symbol.name);
		if (name != old_name)
			plan->renamed = 1;
	}

	/* Succeeded: every symbol has its place. */
	return 0;
}

/*
 * Writes the new symbol table and, when symbols are renamed, the new strings
 * of a table, following a plan.
 */
static int
rewrite_build_symbols(
	struct rewrite *state,
	size_t table,
	struct symbol_plan *plan)
{
	const struct elf_file_section *section;
	struct elf_file_symbol symbol;
	const char *name;
	unsigned char *symbols;
	unsigned char *strings_bytes;
	size_t index;
	size_t name_position;
	size_t length;
	size_t place;
	int big_endian;
	int error;

	/* The new symbol table has one entry for each symbol that stays. */
	section = &state->file->sections[table];
	big_endian = state->file->big_endian;
	symbols = malloc(plan->kept * plan->entry_size + 1U);
	if (symbols == NULL)
		return ENOMEM;

	/* The new strings are only made when a symbol is renamed. */
	strings_bytes = NULL;
	if (plan->renamed) {
		strings_bytes = malloc((size_t)plan->strings_size);
		if (strings_bytes == NULL) {
			free(symbols);
			return ENOMEM;
		}
		strings_bytes[0] = 0;
	}

	/* Writes each symbol that stays, with its new section number and name. */
	name_position = 1;
	for (index = 0;
	     index < plan->symbol_count;
	     index++) {
		if (plan->map[index] == SYMBOL_DROPPED)
			continue;
		place = plan->map[index] * plan->entry_size;

		/* Copies the entry as it was. */
		memcpy(symbols + place,
		       state->file->data + (size_t)section->offset + index * plan->entry_size,
		       plan->entry_size);

		/* Reads the symbol again for its section and name. */
		error = elf_file_symbol(state->file, table, index, &symbol);
		if (error != 0) {
			free(symbols);
			free(strings_bytes);
			refuse(state->options, "damaged symbol table");
			return EINVAL;
		}

		/* The section number the symbol points at; the null symbol points at none. */
		if (index != 0 && symbol.shndx != ELF_FILE_SHN_UNDEF && symbol.shndx < ELF_FILE_SHN_LORESERVE)
			put16(symbols + place + plan->shndx_offset, (uint16_t)state->new_index[symbol.shndx], big_endian);

		/* The new name, written into the new strings. */
		if (plan->renamed && symbol.name != 0) {
			name = rewrite_symbol_name(state, table, plan->strings, &symbol);
			length = strlen(name) + 1U;
			memcpy(strings_bytes + name_position, name, length);
			put32(symbols + place, (uint32_t)name_position, big_endian);
			name_position += length;
		}
	}

	/* The table takes its new contents. */
	free(state->content[table]);
	state->content[table] = symbols;
	state->content_size[table] = (uint64_t)plan->kept * plan->entry_size;
	state->new_info[table] = (uint32_t)plan->locals;
	state->changed = 1;

	/* The strings take theirs, when they were made again. */
	if (plan->renamed) {
		free(state->content[plan->strings]);
		state->content[plan->strings] = strings_bytes;
		state->content_size[plan->strings] = plan->strings_size;
	}

	/* A table that lost symbols keeps the map for the tables that name them. */
	if (plan->dropped) {
		state->symbol_map[table] = plan->map;
		plan->map = NULL;
	}

	/* Succeeded: the table is made. */
	return 0;
}

/*
 * Makes the new symbol table of one table that stays.
 *
 * Every symbol of a kept section gets the new section number.  When the
 * options rename symbols the table's strings are made again.  A table that
 * would come out as it went in is left alone.
 */
static int
rewrite_symbol_table(
	struct rewrite *state,
	size_t table)
{
	struct symbol_plan plan;
	int error;
	int shared;

	/* Plans the new table. */
	memset(&plan, 0, sizeof(plan));
	error = rewrite_plan_symbols(state, table, &plan);
	if (error != 0) {
		free(plan.map);
		free(plan.referenced);
		return error;
	}

	/* A table that keeps everything as it is stays as it is. */
	if (!plan.dropped && !plan.renamed && !plan.remapped) {
		free(plan.map);
		free(plan.referenced);
		return 0;
	}

	/* New strings cannot replace a string table another section uses. */
	if (plan.renamed) {
		shared = rewrite_strings_shared(state, table, plan.strings);
		if (shared) {
			refuse(state->options, "the string table of the symbols is shared");
			free(plan.map);
			free(plan.referenced);
			return EINVAL;
		}
	}

	/* Writes the new table. */
	error = rewrite_build_symbols(state, table, &plan);
	free(plan.map);
	free(plan.referenced);
	if (error != 0)
		return error;

	/* Succeeded: the table is made. */
	return 0;
}

/* Tells whether a string table serves a section other than the given table. */
static int
rewrite_strings_shared(
	const struct rewrite *state,
	size_t table,
	size_t strings)
{
	size_t index;

	/* The section name table also serves every section header. */
	if (strings == state->file->header.shstrndx)
		return 1;

	/* Another section that stays and links to the strings shares them. */
	for (index = 1;
	     index < state->count;
	     index++) {
		if (index == table || state->removed[index])
			continue;
		if (state->file->sections[index].link == strings)
			return 1;
	}

	/* The table is the only user. */
	return 0;
}

/* Makes the relocation tables name the symbols by their new numbers. */
static int
rewrite_relocations(
	struct rewrite *state)
{
	const struct elf_file_section *section;
	const size_t *map;
	unsigned char *bytes;
	unsigned char *entry;
	uint64_t info;
	uint64_t symbol;
	size_t index;
	size_t position;
	size_t entry_size;
	size_t entries;
	size_t symbol_count;
	size_t info_offset;
	size_t min_size;
	int is64;
	int big_endian;

	/* Looks at each relocation section that stays. */
	is64 = state->file->is64;
	big_endian = state->file->big_endian;
	for (index = 1;
	     index < state->count;
	     index++) {
		if (state->removed[index])
			continue;
		section = &state->file->sections[index];
		if (section->type != ELF_FILE_SHT_REL && section->type != ELF_FILE_SHT_RELA)
			continue;

		/* Only a table whose symbols were renumbered needs changing. */
		if (section->link == 0 || section->link >= state->count)
			continue;
		map = state->symbol_map[section->link];
		if (map == NULL)
			continue;

		/* The layout of one entry. */
		entry_size = (size_t)section->entsize;
		info_offset = 4;
		min_size = RELOCATION_SIZE_32;
		if (section->type == ELF_FILE_SHT_RELA)
			min_size = RELOCATION_ADDEND_SIZE_32;
		if (is64) {
			info_offset = 8;
			min_size = RELOCATION_SIZE_64;
			if (section->type == ELF_FILE_SHT_RELA)
				min_size = RELOCATION_ADDEND_SIZE_64;
		}
		entries = elf_file_entry_count(state->file, index);
		if (entries != 0 && entry_size < min_size) {
			refuse(state->options, "relocation entry size is too small");
			return EINVAL;
		}
		symbol_count = elf_file_entry_count(state->file, section->link);

		/* Copies the table to change it. */
		bytes = malloc((size_t)section->size + 1U);
		if (bytes == NULL)
			return ENOMEM;
		memcpy(bytes, state->file->data + (size_t)section->offset, (size_t)section->size);

		/* Gives each entry its symbol's new number. */
		for (position = 0;
		     position < entries;
		     position++) {
			entry = bytes + position * entry_size + info_offset;
			if (is64) {
				info = get64(entry, big_endian);
				symbol = info >> 32;
			} else {
				info = get32(entry, big_endian);
				symbol = info >> 8;
			}

			/* A relocation names a symbol of the table. */
			if (symbol >= symbol_count) {
				free(bytes);
				refuse(state->options, "a relocation names a symbol outside the symbol table");
				return EINVAL;
			}

			if (map[symbol] == SYMBOL_DROPPED) {
				free(bytes);
				refuse(state->options, "a relocation refers to a removed symbol");
				return EINVAL;
			}

			if (is64)
				put64(entry, ((uint64_t)map[symbol] << 32) | (info & 0xffffffffU), big_endian);
			else
				put32(entry, (uint32_t)(((uint64_t)map[symbol] << 8) | (info & 0xffU)), big_endian);
		}

		/* The table takes its new contents. */
		free(state->content[index]);
		state->content[index] = bytes;
		state->content_size[index] = section->size;
		state->changed = 1;
	}

	/* Succeeded: the relocation tables are done. */
	return 0;
}

/* Makes the section groups name sections and symbols by their new numbers. */
static int
rewrite_groups(
	struct rewrite *state)
{
	const struct elf_file_section *section;
	const size_t *map;
	unsigned char *bytes;
	uint32_t member;
	size_t index;
	size_t position;
	size_t words;
	size_t symbol_count;
	int big_endian;

	/* Looks at each group that stays. */
	big_endian = state->file->big_endian;
	for (index = 1;
	     index < state->count;
	     index++) {
		if (state->removed[index])
			continue;
		section = &state->file->sections[index];
		if (section->type != ELF_FILE_SHT_GROUP)
			continue;

		/* The signature symbol keeps its meaning through the symbol map. */
		map = NULL;
		if (section->link != 0 && section->link < state->count)
			map = state->symbol_map[section->link];
		if (map != NULL) {
			symbol_count = elf_file_entry_count(state->file, section->link);
			if (section->info >= symbol_count || map[section->info] == SYMBOL_DROPPED) {
				refuse(state->options, "a group refers to a removed symbol");
				return EINVAL;
			}
			state->new_info[index] = (uint32_t)map[section->info];
		}

		/* Copies the group to change it. */
		words = (size_t)(section->size / 4U);
		bytes = malloc((size_t)section->size + 1U);
		if (bytes == NULL)
			return ENOMEM;
		memcpy(bytes, state->file->data + (size_t)section->offset, (size_t)section->size);

		/* Gives each member section its new number; word 0 holds the flags. */
		for (position = 1;
		     position < words;
		     position++) {
			member = get32(bytes + position * 4U, big_endian);
			if (member >= state->count) {
				free(bytes);
				refuse(state->options, "group member is out of range");
				return EINVAL;
			}

			if (state->removed[member]) {
				free(bytes);
				refuse_referrer(state->options, elf_file_section_name(state->file, member), elf_file_section_name(state->file, index));
				return EINVAL;
			}

			put32(bytes + position * 4U, (uint32_t)state->new_index[member], big_endian);
		}

		/* The group takes its new contents. */
		free(state->content[index]);
		state->content[index] = bytes;
		state->content_size[index] = section->size;
		state->changed = 1;
	}

	/* Succeeded: the groups are done. */
	return 0;
}

/*
 * Writes the new ELF header fields that depend on the section header table.
 */
static void
rewrite_write_header(
	const struct rewrite *state,
	unsigned char *image,
	uint64_t section_offset)
{
	int big_endian;

	/* The fields sit at different places in the two classes. */
	big_endian = state->file->big_endian;
	if (state->file->is64) {
		put64(image + 40, section_offset, big_endian);
		put16(image + 58, SECTION_HEADER_SIZE_64, big_endian);
		put16(image + 60, (uint16_t)state->new_count, big_endian);
		put16(image + 62, (uint16_t)state->new_index[state->file->header.shstrndx], big_endian);
	} else {
		put32(image + 32, (uint32_t)section_offset, big_endian);
		put16(image + 46, SECTION_HEADER_SIZE_32, big_endian);
		put16(image + 48, (uint16_t)state->new_count, big_endian);
		put16(image + 50, (uint16_t)state->new_index[state->file->header.shstrndx], big_endian);
	}
}

/* Writes the header of one section that stays at a place of the table. */
static void
rewrite_write_section(
	const struct rewrite *state,
	unsigned char *image,
	size_t index,
	size_t position)
{
	const struct elf_file_section *section;
	unsigned char *entry;
	uint64_t offset;
	uint64_t size;
	int big_endian;

	/* The new offset and size of the section's bytes. */
	section = &state->file->sections[index];
	big_endian = state->file->big_endian;
	offset = section->offset;
	if (state->moves[index])
		offset = state->new_offset[index];
	size = section->size;
	if (state->content[index] != NULL)
		size = state->content_size[index];

	/* The fields that are the same in both classes but one width. */
	if (state->file->is64) {
		entry = image + position * SECTION_HEADER_SIZE_64;
		put32(entry, section->name, big_endian);
		put32(entry + 4, section->type, big_endian);
		put64(entry + 8, section->flags, big_endian);
		put64(entry + 16, section->addr, big_endian);
		put64(entry + 24, offset, big_endian);
		put64(entry + 32, size, big_endian);
		put32(entry + 40, state->new_link[index], big_endian);
		put32(entry + 44, state->new_info[index], big_endian);
		put64(entry + 48, section->addralign, big_endian);
		put64(entry + 56, section->entsize, big_endian);
	} else {
		entry = image + position * SECTION_HEADER_SIZE_32;
		put32(entry, section->name, big_endian);
		put32(entry + 4, section->type, big_endian);
		put32(entry + 8, (uint32_t)section->flags, big_endian);
		put32(entry + 12, (uint32_t)section->addr, big_endian);
		put32(entry + 16, (uint32_t)offset, big_endian);
		put32(entry + 20, (uint32_t)size, big_endian);
		put32(entry + 24, state->new_link[index], big_endian);
		put32(entry + 28, state->new_info[index], big_endian);
		put32(entry + 32, (uint32_t)section->addralign, big_endian);
		put32(entry + 36, (uint32_t)section->entsize, big_endian);
	}
}

/*
 * Lays out the new file and writes it.
 *
 * What the loader maps, and every section that fits inside that part of the
 * file, keeps its offset: the first bytes of the file are copied as they are.
 * The sections that do not occupy memory, and the ones whose size changed,
 * are written after, each at its alignment, and the section header table
 * comes last.
 */
static int
rewrite_layout(
	struct rewrite *state,
	unsigned char **out,
	size_t *out_size)
{
	const struct elf_file *file;
	const struct elf_file_section *section;
	unsigned char *image;
	uint64_t fixed_end;
	uint64_t running;
	uint64_t end;
	uint64_t align;
	uint64_t size;
	uint64_t table_offset;
	uint64_t total;
	uint64_t header_size;
	size_t index;
	size_t phdr_size;

	/* The part of the file that keeps its place: headers and what is mapped. */
	file = state->file;
	header_size = ELF_HEADER_SIZE_32;
	if (file->is64)
		header_size = ELF_HEADER_SIZE_64;
	fixed_end = header_size;
	if (file->header.ehsize > fixed_end)
		fixed_end = file->header.ehsize;
	phdr_size = (size_t)file->header.phentsize * file->header.phnum;
	if (phdr_size != 0) {
		end = file->header.phoff + phdr_size;
		if (end > fixed_end)
			fixed_end = end;
	}
	if (file->header.type != ELF_FILE_ET_REL) {
		/* The segments' file ranges. */
		for (index = 0;
		     index < file->segment_count;
		     index++) {
			end = file->segments[index].offset + file->segments[index].filesz;
			if (end > fixed_end)
				fixed_end = end;
		}

		/* The sections that occupy memory lie in them. */
		for (index = 1;
		     index < state->count;
		     index++) {
			section = &file->sections[index];
			if (state->removed[index])
				continue;
			if ((section->flags & ELF_FILE_SHF_ALLOC) == 0)
				continue;
			if (section->type == ELF_FILE_SHT_NOBITS)
				continue;
			end = section->offset + section->size;
			if (end > fixed_end)
				fixed_end = end;
		}
	}
	if (fixed_end > file->size)
		fixed_end = file->size;

	/* Decides which sections move behind the fixed part and where they go. */
	running = fixed_end;
	for (index = 1;
	     index < state->count;
	     index++) {
		section = &file->sections[index];
		if (state->removed[index])
			continue;

		/* Sections without bytes in the file keep their offset. */
		size = section->size;
		if (state->content[index] != NULL)
			size = state->content_size[index];
		if (section->type == ELF_FILE_SHT_NOBITS)
			continue;

		/* A section whose bytes fit in the fixed part and are as long as before stays. */
		end = section->offset + section->size;
		if (size == section->size && section->offset >= header_size && end <= fixed_end && size != 0)
			continue;

		/* Aligns, and gives the section its place after the fixed part. */
		align = section->addralign;
		if (align > ALIGN_LIMIT) {
			refuse(state->options, "section alignment is too large");
			return EINVAL;
		}
		if (align > 1 && size != 0)
			running = (running + align - 1U) / align * align;
		state->moves[index] = 1;
		state->new_offset[index] = running;
		running += size;
		if (running >= OUTPUT_LIMIT || running >= (uint64_t)SIZE_MAX) {
			refuse(state->options, "output file would be too large");
			return EINVAL;
		}
	}

	/* The section header table follows, aligned for its widest field. */
	align = 4;
	if (file->is64)
		align = 8;
	table_offset = (running + align - 1U) / align * align;
	total = table_offset + (uint64_t)state->new_count * (file->is64 ? SECTION_HEADER_SIZE_64 : SECTION_HEADER_SIZE_32);
	if (total >= OUTPUT_LIMIT || total >= (uint64_t)SIZE_MAX || (!file->is64 && total >= 0xffffffffU)) {
		refuse(state->options, "output file would be too large");
		return EINVAL;
	}

	/* Allocates the file, zeroed so that padding is zero bytes. */
	image = calloc(1, (size_t)total + 1U);
	if (image == NULL)
		return ENOMEM;

	/* Copies the part that keeps its place, then the new header fields. */
	memcpy(image, file->data, (size_t)fixed_end);
	rewrite_write_header(state, image, table_offset);

	/* Writes the bytes of each section that stays. */
	for (index = 1;
	     index < state->count;
	     index++) {
		section = &file->sections[index];
		if (state->removed[index])
			continue;
		if (section->type == ELF_FILE_SHT_NOBITS)
			continue;

		/* The bytes are the section's new contents, or the old ones. */
		if (state->moves[index]) {
			if (state->content[index] != NULL)
				memcpy(image + (size_t)state->new_offset[index], state->content[index], (size_t)state->content_size[index]);
			else
				memcpy(image + (size_t)state->new_offset[index], file->data + (size_t)section->offset, (size_t)section->size);
		} else if (state->content[index] != NULL) {
			memcpy(image + (size_t)section->offset, state->content[index], (size_t)state->content_size[index]);
		}
	}

	/* Writes the section header table; the null section is all zeros. */
	for (index = 1;
	     index < state->count;
	     index++) {
		if (state->removed[index])
			continue;
		rewrite_write_section(state, image + (size_t)table_offset, index, state->new_index[index]);
	}

	/* Hands the new file to the caller. */
	*out = image;
	*out_size = (size_t)total;

	/* Succeeded: the file is laid out. */
	return 0;
}

/*
 * Applies the strip command's work to the rewritten file, or to the input
 * when the rewrite left it as it was, when the options ask for it.
 */
static int
rewrite_strip(
	const struct objcopy_options *options,
	unsigned char **image,
	size_t *image_size,
	const unsigned char *input,
	size_t input_size)
{
	const unsigned char *source;
	size_t source_size;
	unsigned char *stripped;
	size_t stripped_size;
	int result;

	/* Nothing to do unless the options ask. */
	if (!options->strip_all)
		return 0;

	/* The rewritten file when there is one, else the input. */
	source = input;
	source_size = input_size;
	if (*image != NULL) {
		source = *image;
		source_size = *image_size;
	}

	/* Removes what is not needed to run or link the file. */
	stripped = NULL;
	stripped_size = 0;
	result = elf_strip(source, source_size, &stripped, &stripped_size);
	if (result != 0) {
		if (errno == ENOMEM)
			return ENOMEM;
		refuse(options, "the file cannot be stripped");
		return EINVAL;
	}

	/* A file with nothing to remove stays as it is. */
	if (stripped == NULL)
		return 0;

	/* The stripped file replaces the rewritten one. */
	free(*image);
	*image = stripped;
	*image_size = stripped_size;

	/* Succeeded: the file is stripped. */
	return 0;
}
