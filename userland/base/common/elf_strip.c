/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements shared userland ELF stripping support.
 *
 * A file is read as raw bytes in its own class and byte order, so the result
 * does not depend on the host that runs the code.  Sections that only carry
 * debugging information, and for a linked file the symbol table, are dropped;
 * everything a loader or a linker still needs keeps its place or is moved
 * behind the fixed part of the file with every section number rewritten.
 *
 * The 32-bit and 64-bit layouts are those of the System V ABI.  A section
 * header table with extended numbering (more than 0xfeff sections) or a
 * symbol table with an extended section index is not produced by the
 * toolchain of this system and is left alone.
 */

#include "userland/base/common/elf_strip.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ELF_HEADER_SIZE_32 52U
#define ELF_HEADER_SIZE_64 64U
#define ELF_PHDR_SIZE_32 32U
#define ELF_PHDR_SIZE_64 56U
#define ELF_SHDR_SIZE_32 40U
#define ELF_SHDR_SIZE_64 64U
#define ELF_SYM_SIZE_32 16U
#define ELF_SYM_SIZE_64 24U

#define ET_REL 1U
#define ET_EXEC 2U
#define ET_DYN 3U

#define SHT_NULL 0U
#define SHT_SYMTAB 2U
#define SHT_STRTAB 3U
#define SHT_RELA 4U
#define SHT_NOBITS 8U
#define SHT_REL 9U
#define SHT_DYNSYM 11U
#define SHT_GROUP 17U
#define SHT_SYMTAB_SHNDX 18U

#define SHF_ALLOC 0x2U
#define SHF_INFO_LINK 0x40U

#define SHN_LORESERVE 0xff00U
#define SHN_ABS 0xfff1U
#define SHN_XINDEX 0xffffU

#define STB_LOCAL 0U
#define STT_SECTION 3U

/*
 * The largest section alignment this code pads to.  A larger value in a
 * file is treated as corruption, so a hostile header cannot ask for an
 * unbounded output.
 */
#define STRIP_ALIGN_LIMIT ((uint64_t)0x10000)

/*
 * The file range one program header covers.
 *
 * Whatever the loader maps from these bytes has to stay where it is, so a
 * section that overlaps a segment is never moved or removed.
 */
struct strip_segment {
	uint64_t offset;
	uint64_t size;
};

/*
 * One section of the input and the decisions made about it.
 *
 * An instance lives as long as the image it belongs to.  fixed means the
 * bytes keep their file offset, protect means the section may not be
 * removed, and remove means it is left out of the output.  group_drop marks a
 * section group, and its members, that only holds debugging sections and goes
 * as a whole; in a member it holds the number of its group.
 */
struct strip_section {
	uint32_t name;
	uint32_t type;
	uint64_t flags;
	uint64_t offset;
	uint64_t size;
	uint32_t link;
	uint32_t info;
	uint64_t addralign;
	int fixed;
	int protect;
	int remove;
	int group_drop;
	unsigned new_index;
	uint64_t new_offset;
};

/*
 * One ELF file being stripped.
 *
 * It owns the section and segment tables and the output buffer until
 * elf_strip hands the output to its caller.  data is the caller's input and
 * is only read.
 */
struct strip_image {
	const unsigned char *data;
	size_t size;
	int elf64;
	int little;
	unsigned type;
	uint64_t phoff;
	unsigned phentsize;
	unsigned phnum;
	uint64_t shoff;
	unsigned shentsize;
	unsigned shnum;
	unsigned shstrndx;
	struct strip_segment *segments;
	struct strip_section *sections;
	int debug_only;
	unsigned kept_count;
	uint64_t fixed_end;
	uint64_t new_shoff;
	uint64_t output_size;
	unsigned char *output;
};

static uint16_t get16(const unsigned char *p, int little);
static uint32_t get32(const unsigned char *p, int little);
static uint64_t get64(const unsigned char *p, int little);
static void put16(unsigned char *p, uint16_t value, int little);
static void put32(unsigned char *p, uint32_t value, int little);
static void put64(unsigned char *p, uint64_t value, int little);
static int range_ok(uint64_t offset, uint64_t length, size_t size);
static unsigned strip_header_size(const struct strip_image *image);
static unsigned strip_phdr_size(const struct strip_image *image);
static unsigned strip_shdr_size(const struct strip_image *image);
static unsigned strip_symbol_size(const struct strip_image *image);
static unsigned strip_symbol_info_offset(const struct strip_image *image);
static unsigned strip_symbol_shndx_offset(const struct strip_image *image);
static unsigned strip_symbol_value_offset(const struct strip_image *image);
static int strip_apply(const unsigned char *data, size_t size, int debug_only, unsigned char **out, size_t *out_size);
static int strip_run(struct strip_image *image);
static int strip_load_header(struct strip_image *image);
static int strip_load_sections(struct strip_image *image);
static void strip_decode_section(const struct strip_image *image, const unsigned char *entry, struct strip_section *section);
static int strip_load_segments(struct strip_image *image);
static const char *strip_section_name(const struct strip_image *image, unsigned index);
static int strip_has_bytes(const struct strip_section *section);
static int strip_overlaps_segment(const struct strip_image *image, const struct strip_section *section);
static void strip_mark_fixed(struct strip_image *image);
static int strip_mark_protected(struct strip_image *image);
static int strip_protect_symbol_targets(struct strip_image *image, const struct strip_section *table);
static int strip_protect_group_members(struct strip_image *image, const struct strip_section *group);
static int strip_mark_debug_groups(struct strip_image *image);
static int strip_group_is_debug(const struct strip_image *image, const struct strip_section *group);
static int strip_settle_groups(struct strip_image *image);
static int strip_is_group_signature(const struct strip_image *image, const struct strip_section *section, const struct strip_section *table, uint64_t symbol);
static void strip_mark_candidates(struct strip_image *image);
static int strip_is_loose_relocation(const struct strip_section *section);
static int strip_info_is_section(const struct strip_section *section);
static int strip_references(const struct strip_image *image, unsigned from, unsigned to);
static int strip_referenced_by_kept(const struct strip_image *image, unsigned index);
static int strip_gives_back(const struct strip_image *image, unsigned index);
static void strip_settle_removals(struct strip_image *image);
static unsigned strip_count_removed(const struct strip_image *image);
static int strip_plan_layout(struct strip_image *image);
static int strip_build_output(struct strip_image *image);
static void strip_clear_removed(struct strip_image *image);
static void strip_copy_headers(struct strip_image *image);
static int strip_remap_symbols(struct strip_image *image, const struct strip_section *table);
static int strip_remap_groups(struct strip_image *image, const struct strip_section *group);
static void strip_release(struct strip_image *image);

/*
 * Removes from an ELF file what is not needed to run or link it.
 *
 * Reads size bytes at data.  On success *out is a new malloc'd image of
 * *out_size bytes, or NULL when nothing is removed.  Returns 0, or -1 with
 * errno: EINVAL for a file that is not ELF or not strippable, ENOTSUP for a
 * form this implementation does not rewrite, ENOMEM.
 */
int
elf_strip(
	const unsigned char *data,
	size_t size,
	unsigned char **out,
	size_t *out_size)
{
	int status;

	/* Removes the debugging sections and the symbol table of a linked file. */
	status = strip_apply(data, size, 0, out, out_size);
	if (status != 0)
		return -1;

	/* Succeeded: *out is the stripped image or NULL for no change. */
	return 0;
}

/*
 * Removes the debugging sections of an ELF file and keeps the symbol table.
 *
 * Removes .debug*, .zdebug*, .line and .stab* and the relocation sections
 * that apply to them.  Reads size bytes at data.  On success *out is a new
 * malloc'd image of *out_size bytes, or NULL when nothing is removed.
 * Returns 0, or -1 with errno: EINVAL for a file that is not ELF or not
 * strippable, ENOTSUP for a form this implementation does not rewrite,
 * ENOMEM.
 */
int
elf_strip_debug(
	const unsigned char *data,
	size_t size,
	unsigned char **out,
	size_t *out_size)
{
	int status;

	/* Removes only the debugging sections. */
	status = strip_apply(data, size, 1, out, out_size);
	if (status != 0)
		return -1;

	/* Succeeded: *out is the stripped image or NULL for no change. */
	return 0;
}

/*
 * Strips one file; debug_only keeps the symbol table of a linked file.
 *
 * Returns 0, or -1 with errno as elf_strip does.
 */
static int
strip_apply(
	const unsigned char *data,
	size_t size,
	int debug_only,
	unsigned char **out,
	size_t *out_size)
{
	struct strip_image image;
	int status;
	int saved_errno;

	/* Starts with an empty answer so every failure leaves the outputs clean. */
	*out = NULL;
	*out_size = 0;

	/* Prepares the image around the caller's bytes. */
	memset(&image, 0, sizeof(image));
	image.data = data;
	image.size = size;
	image.debug_only = debug_only;

	/* Decides what to remove and builds the output image. */
	status = strip_run(&image);
	saved_errno = errno;

	/* Hands a finished output over to the caller. */
	if (status == 0 && image.output != NULL) {
		*out = image.output;
		*out_size = (size_t)image.output_size;
		image.output = NULL;
	}

	/* Releases everything the image still owns. */
	strip_release(&image);

	/* Reports why the file could not be stripped. */
	if (status != 0) {
		errno = saved_errno;
		return -1;
	}

	/* Succeeded: *out is the stripped image or NULL for no change. */
	return 0;
}

/* Runs every step from reading the headers to building the output. */
static int
strip_run(
	struct strip_image *image)
{
	int status;
	unsigned removed;

	/* Reads the ELF header. */
	status = strip_load_header(image);
	if (status != 0)
		return -1;

	/* A file without a section header table has nothing to strip. */
	if (image->shoff == 0)
		return 0;

	/* Reads the section header table. */
	status = strip_load_sections(image);
	if (status != 0)
		return -1;

	/* Reads the file ranges the loader maps. */
	status = strip_load_segments(image);
	if (status != 0)
		return -1;

	/* Marks the sections whose bytes must stay where they are. */
	strip_mark_fixed(image);

	/* Marks the sections that other parts of the file depend on. */
	status = strip_mark_protected(image);
	if (status != 0)
		return -1;

	/* Chooses what to remove and settles what that drags along. */
	strip_mark_candidates(image);
	strip_settle_removals(image);

	/* A group that only partly goes stays whole, which may need more settling. */
	while (strip_settle_groups(image))
		strip_settle_removals(image);

	/* A file that loses nothing is left as it is. */
	removed = strip_count_removed(image);
	if (removed == 0)
		return 0;

	/* Numbers the kept sections and places the moved ones. */
	status = strip_plan_layout(image);
	if (status != 0)
		return -1;

	/* Writes the new image. */
	status = strip_build_output(image);
	if (status != 0)
		return -1;

	/* Succeeded: the output holds the stripped file. */
	return 0;
}

/* Reads the identification and the header fields that describe the tables. */
static int
strip_load_header(
	struct strip_image *image)
{
	const unsigned char *data;
	unsigned header_size;
	int different;

	/* Reads the bytes through a short name. */
	data = image->data;

	/* Refuses bytes too short to hold an identification. */
	if (image->size < 16U) {
		errno = EINVAL;
		return -1;
	}

	/* Refuses a file that does not start with the ELF magic. */
	different = memcmp(data, "\177ELF", 4);
	if (different != 0) {
		errno = EINVAL;
		return -1;
	}

	/* Refuses an unknown class or byte order. */
	if ((data[4] != 1U && data[4] != 2U) ||
	    (data[5] != 1U && data[5] != 2U)) {
		errno = EINVAL;
		return -1;
	}

	/* Remembers the class and byte order that every later read depends on. */
	image->elf64 = data[4] == 2U;
	image->little = data[5] == 1U;

	/* Refuses a file too short for its own header. */
	header_size = strip_header_size(image);
	if (image->size < header_size) {
		errno = EINVAL;
		return -1;
	}

	/* Refuses core files and other kinds that are not strippable. */
	image->type = get16(data + 16, image->little);
	if (image->type != ET_REL && image->type != ET_EXEC &&
	    image->type != ET_DYN) {
		errno = EINVAL;
		return -1;
	}

	/* Reads where the program and section header tables are. */
	if (image->elf64) {
		image->phoff = get64(data + 32, image->little);
		image->shoff = get64(data + 40, image->little);
		image->phentsize = get16(data + 54, image->little);
		image->phnum = get16(data + 56, image->little);
		image->shentsize = get16(data + 58, image->little);
		image->shnum = get16(data + 60, image->little);
		image->shstrndx = get16(data + 62, image->little);
	} else {
		image->phoff = get32(data + 28, image->little);
		image->shoff = get32(data + 32, image->little);
		image->phentsize = get16(data + 42, image->little);
		image->phnum = get16(data + 44, image->little);
		image->shentsize = get16(data + 46, image->little);
		image->shnum = get16(data + 48, image->little);
		image->shstrndx = get16(data + 50, image->little);
	}

	/* Succeeded: the header describes a strippable file. */
	return 0;
}

/* Reads every section header and checks that its bytes lie in the file. */
static int
strip_load_sections(
	struct strip_image *image)
{
	const unsigned char *entry;
	struct strip_section *section;
	unsigned min_entsize;
	unsigned index;
	int in_file;
	int has_bytes;

	/* An extended section count or name index needs a form not rewritten here. */
	if (image->shnum == 0U || image->shstrndx == SHN_XINDEX) {
		errno = ENOTSUP;
		return -1;
	}

	/* Refuses a section header table that cannot be what it claims. */
	min_entsize = strip_shdr_size(image);
	in_file = range_ok(image->shoff,
			   (uint64_t)image->shnum * image->shentsize,
			   image->size);
	if (image->shentsize < min_entsize || !in_file ||
	    image->shstrndx >= image->shnum) {
		errno = EINVAL;
		return -1;
	}

	/* Allocates the table of section records. */
	image->sections = calloc(image->shnum, sizeof(*image->sections));
	if (image->sections == NULL) {
		errno = ENOMEM;
		return -1;
	}

	/* Decodes every section header and checks what it claims. */
	for (index = 0; index < image->shnum; index++) {
		entry = image->data + image->shoff + (uint64_t)index * image->shentsize;
		section = &image->sections[index];
		strip_decode_section(image, entry, section);

		/* A symbol table with extended indexes needs a form not rewritten here. */
		if (section->type == SHT_SYMTAB_SHNDX) {
			errno = ENOTSUP;
			return -1;
		}

		/* A section with no bytes in the file has no range to check. */
		in_file = 1;
		has_bytes = strip_has_bytes(section);
		if (has_bytes) {
			in_file = range_ok(section->offset, section->size, image->size);
		}

		/* Refuses a section whose bytes are outside the file. */
		if (!in_file) {
			errno = EINVAL;
			return -1;
		}

		/* Refuses an alignment large enough to inflate the output. */
		if (section->addralign > STRIP_ALIGN_LIMIT) {
			errno = EINVAL;
			return -1;
		}
	}

	/* Succeeded: every section record is decoded and in range. */
	return 0;
}

/* Decodes one section header in the file's class and byte order. */
static void
strip_decode_section(
	const struct strip_image *image,
	const unsigned char *entry,
	struct strip_section *section)
{
	/* The name, as an offset into the section name table. */
	section->name = get32(entry, image->little);

	/* What kind of section this is. */
	section->type = get32(entry + 4, image->little);

	/* The flags, offset, size, link, info and alignment. */
	if (image->elf64) {
		section->flags = get64(entry + 8, image->little);
		section->offset = get64(entry + 24, image->little);
		section->size = get64(entry + 32, image->little);
		section->link = get32(entry + 40, image->little);
		section->info = get32(entry + 44, image->little);
		section->addralign = get64(entry + 48, image->little);
	} else {
		section->flags = get32(entry + 8, image->little);
		section->offset = get32(entry + 16, image->little);
		section->size = get32(entry + 20, image->little);
		section->link = get32(entry + 24, image->little);
		section->info = get32(entry + 28, image->little);
		section->addralign = get32(entry + 32, image->little);
	}
}

/* Reads the file range of every program header. */
static int
strip_load_segments(
	struct strip_image *image)
{
	const unsigned char *entry;
	struct strip_segment *segment;
	unsigned min_entsize;
	unsigned index;
	int in_file;

	/* A file without program headers maps nothing. */
	if (image->phnum == 0U)
		return 0;

	/* Refuses a program header table that cannot be what it claims. */
	min_entsize = strip_phdr_size(image);
	in_file = range_ok(image->phoff,
			   (uint64_t)image->phnum * image->phentsize,
			   image->size);
	if (image->phentsize < min_entsize || !in_file) {
		errno = EINVAL;
		return -1;
	}

	/* Allocates the table of segment ranges. */
	image->segments = calloc(image->phnum, sizeof(*image->segments));
	if (image->segments == NULL) {
		errno = ENOMEM;
		return -1;
	}

	/* Decodes the file range of every program header. */
	for (index = 0; index < image->phnum; index++) {
		entry = image->data + image->phoff + (uint64_t)index * image->phentsize;
		segment = &image->segments[index];

		/* The segment's file offset and file size. */
		if (image->elf64) {
			segment->offset = get64(entry + 8, image->little);
			segment->size = get64(entry + 32, image->little);
		} else {
			segment->offset = get32(entry + 4, image->little);
			segment->size = get32(entry + 16, image->little);
		}

		/* Refuses a segment whose bytes are outside the file. */
		in_file = range_ok(segment->offset, segment->size, image->size);
		if (!in_file) {
			errno = EINVAL;
			return -1;
		}
	}

	/* Succeeded: every segment range is in the file. */
	return 0;
}

/* Looks a section's name up in the section name table, or "" when it is unusable. */
static const char *
strip_section_name(
	const struct strip_image *image,
	unsigned index)
{
	const struct strip_section *names;
	const unsigned char *start;
	const unsigned char *terminator;
	uint64_t room;
	int has_bytes;

	/* Finds the section that holds the names. */
	names = &image->sections[image->shstrndx];

	/* A name table that holds no bytes names nothing. */
	has_bytes = strip_has_bytes(names);
	if (!has_bytes)
		return "";

	/* A name that starts outside the table names nothing. */
	if (image->sections[index].name >= names->size)
		return "";

	/* Looks for the terminator inside the table. */
	start = image->data + names->offset + image->sections[index].name;
	room = names->size - image->sections[index].name;
	terminator = memchr(start, 0, (size_t)room);

	/* A name without a terminator inside the table names nothing. */
	if (terminator == NULL)
		return "";

	/* Reports the name. */
	return (const char *)start;
}

/* Tells whether a section occupies bytes of the file. */
static int
strip_has_bytes(
	const struct strip_section *section)
{
	/* An unused entry has no contents, whatever its size field says. */
	if (section->type == SHT_NULL)
		return 0;

	/* A section that is zero-filled at load time has no bytes in the file. */
	if (section->type == SHT_NOBITS)
		return 0;

	/* Every other section keeps its contents in the file. */
	return 1;
}

/*
 * Tells whether a section name is one of the debugging sections.
 *
 * Those are .debug*, .zdebug*, .line and .stab*.
 */
int
elf_strip_is_debug_name(
	const char *name)
{
	int different;

	/* DWARF sections, plain. */
	different = strncmp(name, ".debug", 6);
	if (different == 0)
		return 1;

	/* DWARF sections, compressed. */
	different = strncmp(name, ".zdebug", 7);
	if (different == 0)
		return 1;

	/* The older line number section. */
	different = strcmp(name, ".line");
	if (different == 0)
		return 1;

	/* The older stabs sections and their strings. */
	different = strncmp(name, ".stab", 5);
	if (different == 0)
		return 1;

	/* Not a debugging section. */
	return 0;
}

/* Tells whether a section's bytes overlap the bytes of any segment. */
static int
strip_overlaps_segment(
	const struct strip_image *image,
	const struct strip_section *section)
{
	const struct strip_segment *segment;
	uint64_t section_end;
	uint64_t segment_end;
	unsigned index;
	int has_bytes;

	/* A section with no bytes in the file overlaps nothing. */
	has_bytes = strip_has_bytes(section);
	if (!has_bytes || section->size == 0U)
		return 0;

	/* Compares the section's range with every segment's range. */
	section_end = section->offset + section->size;
	for (index = 0; index < image->phnum; index++) {
		segment = &image->segments[index];
		segment_end = segment->offset + segment->size;

		/* A segment with no bytes in the file maps nothing. */
		if (segment->size == 0U)
			continue;

		/* Two ranges overlap when each starts before the other ends. */
		if (section->offset < segment_end && segment->offset < section_end)
			return 1;
	}

	/* No segment maps these bytes. */
	return 0;
}

/* Marks the sections whose bytes keep their file offset. */
static void
strip_mark_fixed(
	struct strip_image *image)
{
	struct strip_section *section;
	unsigned index;
	int overlaps;

	/* The null section is the empty entry every table starts with. */
	image->sections[0].fixed = 1;

	/* Everything a loader maps, or that shares bytes with a mapped segment, stays. */
	for (index = 1; index < image->shnum; index++) {
		section = &image->sections[index];

		/* A section the loader maps. */
		if ((section->flags & SHF_ALLOC) != 0U) {
			section->fixed = 1;
			continue;
		}

		/* A section that lies inside bytes a segment maps. */
		overlaps = strip_overlaps_segment(image, section);
		if (overlaps)
			section->fixed = 1;
	}
}

/* Marks the sections that the rest of the file refers to. */
static int
strip_mark_protected(
	struct strip_image *image)
{
	struct strip_section *section;
	unsigned index;
	int status;

	/* The null section and the section name table are always needed. */
	image->sections[0].protect = 1;
	image->sections[image->shstrndx].protect = 1;

	/* A group of debugging sections only is dropped as a whole. */
	status = strip_mark_debug_groups(image);
	if (status != 0)
		return -1;

	/* Looks at every symbol table and section group for sections they name. */
	for (index = 1; index < image->shnum; index++) {
		section = &image->sections[index];

		/* A relocatable file's symbols may name any section of the file. */
		if (image->type == ET_REL && section->type == SHT_SYMTAB) {
			status = strip_protect_symbol_targets(image, section);
			if (status != 0)
				return -1;
		}

		/* A section group lists the sections that must stay together. */
		if (section->type == SHT_GROUP) {
			status = strip_protect_group_members(image, section);
			if (status != 0)
				return -1;
		}
	}

	/* Succeeded: every referenced section is marked. */
	return 0;
}

/* Protects the section each non-section symbol of a table is defined in. */
static int
strip_protect_symbol_targets(
	struct strip_image *image,
	const struct strip_section *table)
{
	const unsigned char *entry;
	unsigned symbol_size;
	unsigned shndx_offset;
	unsigned info_offset;
	uint64_t count;
	uint64_t index;
	unsigned shndx;
	unsigned info;
	unsigned bind;
	unsigned kind;

	/* Finds the layout of one symbol in this class. */
	symbol_size = strip_symbol_size(image);
	shndx_offset = strip_symbol_shndx_offset(image);
	info_offset = strip_symbol_info_offset(image);
	count = table->size / symbol_size;

	/* A symbol that is not a local section symbol keeps its section alive. */
	for (index = 0; index < count; index++) {
		entry = image->data + table->offset + index * symbol_size;
		shndx = get16(entry + shndx_offset, image->little);

		/* A symbol that is undefined, absolute or common names no section. */
		if (shndx == 0U || shndx >= SHN_LORESERVE)
			continue;

		/* A symbol defined in a section that does not exist is corrupt. */
		if (shndx >= image->shnum) {
			errno = EINVAL;
			return -1;
		}

		/* A local section symbol can be pointed at the absolute section instead. */
		info = entry[info_offset];
		bind = info >> 4;
		kind = info & 0xfU;
		if (bind == STB_LOCAL && kind == STT_SECTION)
			continue;

		/* The signature of a group that goes is dropped with it. */
		if (strip_is_group_signature(image, &image->sections[shndx], table, index))
			continue;

		/* Any other symbol would be left naming nothing. */
		image->sections[shndx].protect = 1;
	}

	/* Succeeded: the symbols' sections are marked. */
	return 0;
}

/* Protects every section a section group lists. */
static int
strip_protect_group_members(
	struct strip_image *image,
	const struct strip_section *group)
{
	const unsigned char *words;
	uint64_t count;
	uint64_t index;
	uint32_t member;

	/* The members of a group that goes need not stay. */
	if (group->group_drop)
		return 0;

	/* A group is a flags word followed by section numbers. */
	words = image->data + group->offset;
	count = group->size / 4U;

	/* Marks each member after the flags word. */
	for (index = 1; index < count; index++) {
		member = get32(words + index * 4U, image->little);

		/* A member that is not a section is corrupt. */
		if (member >= image->shnum) {
			errno = EINVAL;
			return -1;
		}

		/* The group lists it, so the section has to stay. */
		image->sections[member].protect = 1;
	}

	/* Succeeded: the group's members are marked. */
	return 0;
}

/*
 * Marks the section groups that hold debugging sections only.
 *
 * Removing the debugging sections of such a group leaves an empty group, so
 * the group goes with them.  Only a relocatable file does this.
 */
static int
strip_mark_debug_groups(
	struct strip_image *image)
{
	struct strip_section *group;
	const unsigned char *words;
	uint64_t count;
	uint64_t item;
	unsigned index;
	uint32_t member;
	int debug;

	/* Only a relocatable file keeps its symbol table and its groups. */
	if (image->type != ET_REL)
		return 0;

	/* Looks at every section group. */
	for (index = 1; index < image->shnum; index++) {
		group = &image->sections[index];
		if (group->type != SHT_GROUP)
			continue;

		/* A group needs a flags word and at least one member. */
		count = group->size / 4U;
		if (count < 2U)
			continue;

		/* The group goes only when each of its members is debugging. */
		debug = strip_group_is_debug(image, group);
		if (debug < 0)
			return -1;
		if (!debug)
			continue;

		/* Marks the group and its members. */
		words = image->data + group->offset;
		group->group_drop = (int)index;
		group->remove = 1;
		for (item = 1; item < count; item++) {
			member = get32(words + item * 4U, image->little);
			image->sections[member].group_drop = (int)index;
		}
	}

	/* Succeeded: the groups that go are marked. */
	return 0;
}

/* Tells whether every member of a group is a debugging section or its relocations. */
static int
strip_group_is_debug(
	const struct strip_image *image,
	const struct strip_section *group)
{
	const struct strip_section *section;
	const unsigned char *words;
	uint64_t count;
	uint64_t item;
	uint32_t member;
	unsigned target;
	int debug;
	int loose;

	/* A group is a flags word followed by section numbers. */
	words = image->data + group->offset;
	count = group->size / 4U;

	/* Looks at each member after the flags word. */
	for (item = 1; item < count; item++) {
		member = get32(words + item * 4U, image->little);

		/* A member that is not a section is corrupt. */
		if (member == 0U || member >= image->shnum) {
			errno = EINVAL;
			return -1;
		}
		section = &image->sections[member];

		/* A section the loader maps is not debugging information. */
		if ((section->flags & SHF_ALLOC) != 0U)
			return 0;

		/* A debugging section by its name. */
		debug = elf_strip_is_debug_name(strip_section_name(image, member));
		if (debug)
			continue;

		/* Relocations of a debugging section go with it. */
		loose = strip_is_loose_relocation(section);
		target = section->info;
		if (!loose || target == 0U || target >= image->shnum)
			return 0;
		debug = elf_strip_is_debug_name(strip_section_name(image, target));
		if (!debug)
			return 0;
	}

	/* Every member is debugging information. */
	return 1;
}

/* Keeps a group together with its members when only part of it could go. */
static int
strip_settle_groups(
	struct strip_image *image)
{
	struct strip_section *group;
	const unsigned char *words;
	uint64_t count;
	uint64_t item;
	unsigned index;
	uint32_t member;
	int changed;
	int split;

	/* Looks at each group that was meant to go. */
	changed = 0;
	for (index = 1; index < image->shnum; index++) {
		group = &image->sections[index];
		if (group->type != SHT_GROUP || !group->group_drop)
			continue;

		/* The group and its members stay or go together. */
		words = image->data + group->offset;
		count = group->size / 4U;
		split = 0;
		for (item = 1; item < count; item++) {
			member = get32(words + item * 4U, image->little);
			if (image->sections[member].remove != group->remove)
				split = 1;
		}
		if (!split)
			continue;

		/* The whole group stays. */
		group->remove = 0;
		group->protect = 1;
		group->group_drop = 0;
		for (item = 1; item < count; item++) {
			member = get32(words + item * 4U, image->little);
			image->sections[member].protect = 1;
			image->sections[member].group_drop = 0;
		}
		changed = 1;
	}

	/* Reports whether the removals have to be settled again. */
	return changed;
}

/*
 * Tells whether a symbol is the signature of the group, that goes, whose
 * section it lies in.
 *
 * The signature of a group is the symbol its sh_info names in the symbol
 * table its sh_link names.  It is of no use once the group is gone, and no
 * other symbol of the group's sections is dropped with it.
 */
static int
strip_is_group_signature(
	const struct strip_image *image,
	const struct strip_section *section,
	const struct strip_section *table,
	uint64_t symbol)
{
	const struct strip_section *group;

	/* Only a section of a group that goes. */
	if (section->group_drop <= 0)
		return 0;
	group = &image->sections[section->group_drop];

	/* Only the symbol the group names, in the table it names. */
	return group->link == (unsigned)(table - image->sections) &&
	       group->info == symbol;
}

/* Chooses the sections to remove before dependencies are settled. */
static void
strip_mark_candidates(
	struct strip_image *image)
{
	struct strip_section *section;
	struct strip_section *strings;
	const char *name;
	unsigned index;
	int debug;
	int loose;

	/* Marks debugging sections that the loader does not map. */
	for (index = 1; index < image->shnum; index++) {
		section = &image->sections[index];

		/* A section the loader maps is not debugging information. */
		if ((section->flags & SHF_ALLOC) != 0U)
			continue;

		/* The name tells whether it is a debugging section. */
		name = strip_section_name(image, index);
		debug = elf_strip_is_debug_name(name);
		if (debug)
			section->remove = 1;
	}

	/*
	 * A linked file keeps only what the loader needs, as a link with the
	 * option that omits symbols would.  The symbol table's own string table
	 * goes with it.  Removing only the debugging sections keeps the symbols.
	 */
	for (index = 1; index < image->shnum; index++) {
		/* The symbol table stays when only debugging information goes. */
		if (image->debug_only)
			break;

		section = &image->sections[index];

		/* Only linked files lose their symbol table; a linker still needs it otherwise. */
		if (image->type == ET_REL || section->type != SHT_SYMTAB)
			continue;

		/* The symbol table goes. */
		section->remove = 1;

		/* A link that names no section leaves no strings to remove. */
		if (section->link >= image->shnum)
			continue;

		/* The strings the table uses have no other reader, unless settled otherwise. */
		strings = &image->sections[section->link];
		if (strings->type == SHT_STRTAB)
			strings->remove = 1;
	}

	/* Relocations that apply to a removed section, or use a removed table, go too. */
	for (index = 1; index < image->shnum; index++) {
		section = &image->sections[index];

		/* Only relocation tables that a linker alone reads. */
		loose = strip_is_loose_relocation(section);
		if (!loose)
			continue;

		/* The section the relocations apply to is removed. */
		if (section->info < image->shnum &&
		    image->sections[section->info].remove)
			section->remove = 1;

		/* The symbol table the relocations use is removed. */
		if (section->link < image->shnum &&
		    image->sections[section->link].remove)
			section->remove = 1;
	}
}

/* Tells whether a section is a relocation table the loader does not read. */
static int
strip_is_loose_relocation(
	const struct strip_section *section)
{
	/* Only relocation sections carry relocations. */
	if (section->type != SHT_REL && section->type != SHT_RELA)
		return 0;

	/* A table that is loaded is part of the running program. */
	if ((section->flags & SHF_ALLOC) != 0U)
		return 0;

	/* A table that only a linker reads. */
	return 1;
}

/* Tells whether sh_info of a section holds a section number. */
static int
strip_info_is_section(
	const struct strip_section *section)
{
	/* Relocation sections name the section they apply to. */
	if (section->type == SHT_REL || section->type == SHT_RELA)
		return 1;

	/* Any section may say its info names a section. */
	if ((section->flags & SHF_INFO_LINK) != 0U)
		return 1;

	/* Otherwise info is a count or a symbol number. */
	return 0;
}

/* Tells whether one section's link or info names another section. */
static int
strip_references(
	const struct strip_image *image,
	unsigned from,
	unsigned to)
{
	const struct strip_section *section;
	int names_section;

	/* Looks at the section that might refer to the other. */
	section = &image->sections[from];

	/* A link that names the section. */
	if (section->link == to)
		return 1;

	/* An info that holds a section number and names the section. */
	names_section = strip_info_is_section(section);
	if (names_section && section->info == to)
		return 1;

	/* No reference. */
	return 0;
}

/* Tells whether a section that stays refers to the given section. */
static int
strip_referenced_by_kept(
	const struct strip_image *image,
	unsigned index)
{
	unsigned other;
	int refers;

	/* Looks for a kept section whose link or info names this one. */
	for (other = 0; other < image->shnum; other++) {
		/* The section itself and removed sections do not count. */
		if (other == index || image->sections[other].remove)
			continue;

		/* A kept section that names this one needs it. */
		refers = strip_references(image, other, index);
		if (refers)
			return 1;
	}

	/* Nothing that stays depends on it. */
	return 0;
}

/* Tells whether a section marked for removal has to stay after all. */
static int
strip_gives_back(
	const struct strip_image *image,
	unsigned index)
{
	const struct strip_section *section;
	int referenced;
	int loose;
	int target_gone;

	/* Looks at the section marked for removal. */
	section = &image->sections[index];

	/* A protected or fixed section cannot go. */
	if (section->protect || section->fixed)
		return 1;

	/* A section that something kept refers to cannot go. */
	referenced = strip_referenced_by_kept(image, index);
	if (referenced)
		return 1;

	/* Anything but a relocation table has no further reason to stay. */
	loose = strip_is_loose_relocation(section);
	if (!loose)
		return 0;

	/* A relocation table goes only while one of the sections it ties together goes. */
	target_gone = 0;
	if (section->info < image->shnum &&
	    image->sections[section->info].remove)
		target_gone = 1;
	if (section->link < image->shnum &&
	    image->sections[section->link].remove)
		target_gone = 1;
	if (!target_gone)
		return 1;

	/* It still goes. */
	return 0;
}

/* Gives back every removal that something kept still needs. */
static void
strip_settle_removals(
	struct strip_image *image)
{
	unsigned index;
	int changed;
	int stays;

	/*
	 * Starting from the largest set, takes a section back whenever it is
	 * protected, fixed or referenced by a section that stays.  Giving one
	 * section back can require another, so the pass repeats until nothing
	 * changes.
	 */
	do {
		changed = 0;
		for (index = 1; index < image->shnum; index++) {
			/* Only a section still marked can be given back. */
			if (!image->sections[index].remove)
				continue;

			/* Takes the section back when it has to stay. */
			stays = strip_gives_back(image, index);
			if (stays) {
				image->sections[index].remove = 0;
				changed = 1;
			}
		}
	} while (changed);
}

/* Counts the sections that are going to be removed. */
static unsigned
strip_count_removed(
	const struct strip_image *image)
{
	unsigned index;
	unsigned count;

	/* Adds up the removals. */
	count = 0;
	for (index = 0; index < image->shnum; index++) {
		if (image->sections[index].remove)
			count++;
	}

	/* Reports how many sections go. */
	return count;
}

/* Numbers the kept sections and decides where each one lands in the output. */
static int
strip_plan_layout(
	struct strip_image *image)
{
	struct strip_section *section;
	uint64_t position;
	uint64_t end;
	uint64_t remainder;
	unsigned index;
	unsigned next_index;
	unsigned shdr_align;
	int has_bytes;

	/* The fixed part starts with the header. */
	position = strip_header_size(image);

	/* ...and the table of program headers. */
	if (image->phnum != 0U) {
		end = image->phoff + (uint64_t)image->phnum * image->phentsize;
		if (end > position)
			position = end;
	}

	/* ...and every byte a segment maps. */
	for (index = 0; index < image->phnum; index++) {
		end = image->segments[index].offset + image->segments[index].size;
		if (end > position)
			position = end;
	}

	/* ...and every kept section whose bytes do not move. */
	next_index = 0;
	for (index = 0; index < image->shnum; index++) {
		section = &image->sections[index];

		/* A removed section takes no number. */
		if (section->remove)
			continue;

		/* A kept section takes the next number. */
		section->new_index = next_index;
		next_index++;

		/* A section that moves is placed below. */
		if (!section->fixed)
			continue;

		/* A fixed section keeps its offset. */
		section->new_offset = section->offset;

		/* A section without bytes extends nothing. */
		has_bytes = strip_has_bytes(section);
		if (!has_bytes)
			continue;

		/* A fixed section with bytes extends the fixed part. */
		end = section->offset + section->size;
		if (end > position)
			position = end;
	}

	/* Records how many sections stay and where the fixed part ends. */
	image->kept_count = next_index;
	image->fixed_end = position;

	/* Places the kept sections that move behind the fixed part, aligned. */
	for (index = 0; index < image->shnum; index++) {
		section = &image->sections[index];

		/* Removed and fixed sections are not placed here. */
		if (section->remove || section->fixed)
			continue;

		/* Pads up to the section's alignment. */
		has_bytes = strip_has_bytes(section);
		if (section->addralign > 1U && has_bytes) {
			remainder = position % section->addralign;
			if (remainder != 0U)
				position += section->addralign - remainder;
		}

		/* The section takes the next bytes; a section without bytes only takes the place. */
		section->new_offset = position;
		if (has_bytes)
			position += section->size;
	}

	/* Places the new section header table behind everything, aligned to a word. */
	shdr_align = 4U;
	if (image->elf64)
		shdr_align = 8U;

	/* Pads up to the alignment. */
	remainder = position % shdr_align;
	if (remainder != 0U)
		position += shdr_align - remainder;

	/* The table starts here and holds one header per kept section. */
	image->new_shoff = position;
	position += (uint64_t)image->kept_count * image->shentsize;

	/* Refuses an output that cannot be addressed. */
	if (position > (uint64_t)SIZE_MAX) {
		errno = ENOMEM;
		return -1;
	}

	/* The output is exactly as long as the layout. */
	image->output_size = position;

	/* Succeeded: the layout is decided. */
	return 0;
}

/* Writes the stripped image into a new buffer. */
static int
strip_build_output(
	struct strip_image *image)
{
	struct strip_section *section;
	unsigned char *output;
	unsigned index;
	int status;
	int has_bytes;

	/* Allocates a zeroed buffer, so padding and holes are zero bytes. */
	output = calloc(1, (size_t)image->output_size);
	if (output == NULL) {
		errno = ENOMEM;
		return -1;
	}

	/* The image owns the buffer from now on. */
	image->output = output;

	/* Keeps everything in the fixed part exactly as it was. */
	memcpy(output, image->data, (size_t)image->fixed_end);

	/* Clears what removed sections left inside the fixed part. */
	strip_clear_removed(image);

	/* Copies the sections that move to their new places. */
	for (index = 0; index < image->shnum; index++) {
		section = &image->sections[index];

		/* Removed and fixed sections are not copied here. */
		if (section->remove || section->fixed)
			continue;

		/* A section without bytes has nothing to copy. */
		has_bytes = strip_has_bytes(section);
		if (!has_bytes || section->size == 0U)
			continue;

		/* Copies the section's bytes to where the layout put them. */
		memcpy(output + section->new_offset,
		       image->data + section->offset,
		       (size_t)section->size);
	}

	/* Writes the header fields and the new section header table. */
	strip_copy_headers(image);

	/* Points the symbol tables and section groups at the new numbers. */
	for (index = 0; index < image->shnum; index++) {
		section = &image->sections[index];

		/* A removed section is not in the output. */
		if (section->remove)
			continue;

		/* The symbols name sections by number. */
		if (section->type == SHT_SYMTAB || section->type == SHT_DYNSYM) {
			status = strip_remap_symbols(image, section);
			if (status != 0)
				return -1;
		}

		/* A group lists sections by number. */
		if (section->type == SHT_GROUP) {
			status = strip_remap_groups(image, section);
			if (status != 0)
				return -1;
		}
	}

	/* Succeeded: the output is complete. */
	return 0;
}

/* Zeroes the bytes of removed sections that lie inside the fixed part. */
static void
strip_clear_removed(
	struct strip_image *image)
{
	const struct strip_section *section;
	uint64_t start;
	uint64_t end;
	unsigned index;
	int has_bytes;

	/* Looks at every removed section that had bytes in the file. */
	for (index = 0; index < image->shnum; index++) {
		section = &image->sections[index];

		/* Only removed sections with bytes leave anything behind. */
		has_bytes = strip_has_bytes(section);
		if (!section->remove || !has_bytes)
			continue;

		/* Limits the range to the part that was copied. */
		start = section->offset;
		end = section->offset + section->size;
		if (end > image->fixed_end)
			end = image->fixed_end;

		/* Clears the copied bytes. */
		if (start < end)
			memset(image->output + start, 0, (size_t)(end - start));
	}
}

/* Writes the changed ELF header fields and every kept section header. */
static void
strip_copy_headers(
	struct strip_image *image)
{
	const struct strip_section *section;
	const unsigned char *source;
	unsigned char *entry;
	unsigned char *output;
	unsigned index;
	unsigned link;
	unsigned info;
	int names_section;

	/* Writes into the output buffer. */
	output = image->output;

	/* Writes where the section header table now is, how long, and which names it. */
	if (image->elf64) {
		put64(output + 40, image->new_shoff, image->little);
		put16(output + 60, (uint16_t)image->kept_count, image->little);
		put16(output + 62,
		      (uint16_t)image->sections[image->shstrndx].new_index,
		      image->little);
	} else {
		put32(output + 32, (uint32_t)image->new_shoff, image->little);
		put16(output + 48, (uint16_t)image->kept_count, image->little);
		put16(output + 50,
		      (uint16_t)image->sections[image->shstrndx].new_index,
		      image->little);
	}

	/* Writes each kept section header, with its offset, link and info updated. */
	for (index = 0; index < image->shnum; index++) {
		section = &image->sections[index];

		/* A removed section has no header in the output. */
		if (section->remove)
			continue;

		/* Starts from the original header so unchanged fields carry over. */
		source = image->data + image->shoff + (uint64_t)index * image->shentsize;
		entry = output + image->new_shoff +
			(uint64_t)section->new_index * image->shentsize;
		memcpy(entry, source, image->shentsize);

		/* Follows the section's link to its new number. */
		link = section->link;
		if (link != 0U && link < image->shnum)
			link = image->sections[link].new_index;

		/* Follows info too when it holds a section number. */
		info = section->info;
		names_section = strip_info_is_section(section);
		if (names_section && info != 0U && info < image->shnum)
			info = image->sections[info].new_index;

		/* Stores the new file offset, link and info in the class's layout. */
		if (image->elf64) {
			put64(entry + 24, section->new_offset, image->little);
			put32(entry + 40, link, image->little);
			put32(entry + 44, info, image->little);
		} else {
			put32(entry + 16, (uint32_t)section->new_offset, image->little);
			put32(entry + 24, link, image->little);
			put32(entry + 28, info, image->little);
		}
	}
}

/* Renumbers the section each symbol of a kept symbol table is defined in. */
static int
strip_remap_symbols(
	struct strip_image *image,
	const struct strip_section *table)
{
	unsigned char *entry;
	unsigned symbol_size;
	unsigned shndx_offset;
	unsigned info_offset;
	unsigned value_offset;
	uint64_t count;
	uint64_t index;
	unsigned shndx;
	unsigned info;
	unsigned bind;
	unsigned kind;

	/* Finds the layout of one symbol in this class. */
	symbol_size = strip_symbol_size(image);
	shndx_offset = strip_symbol_shndx_offset(image);
	info_offset = strip_symbol_info_offset(image);
	value_offset = strip_symbol_value_offset(image);
	count = table->size / symbol_size;

	/* Rewrites each symbol that is defined in a section of the file. */
	for (index = 0; index < count; index++) {
		entry = image->output + table->new_offset + index * symbol_size;
		shndx = get16(entry + shndx_offset, image->little);

		/* A symbol that is undefined, absolute or common names no section. */
		if (shndx == 0U || shndx >= SHN_LORESERVE)
			continue;

		/* A symbol defined in a section that does not exist is corrupt. */
		if (shndx >= image->shnum) {
			errno = EINVAL;
			return -1;
		}

		/* A symbol in a section that stays follows it to its new number. */
		if (!image->sections[shndx].remove) {
			put16(entry + shndx_offset,
			      (uint16_t)image->sections[shndx].new_index,
			      image->little);
			continue;
		}

		/*
		 * A local section symbol of a removed section is only used by
		 * relocations of removed sections, and the signature of a group
		 * that went is of no use, so each becomes an absolute symbol
		 * with no value.  Any other symbol would be left naming nothing.
		 */
		info = entry[info_offset];
		bind = info >> 4;
		kind = info & 0xfU;
		if (image->type != ET_REL ||
		    ((bind != STB_LOCAL || kind != STT_SECTION) &&
		     !strip_is_group_signature(image, &image->sections[shndx], table, index))) {
			errno = ENOTSUP;
			return -1;
		}

		/* Makes the symbol absolute, with a zero value of the class's width. */
		put16(entry + shndx_offset, SHN_ABS, image->little);
		if (image->elf64) {
			put64(entry + value_offset, 0U, image->little);
		} else {
			put32(entry + value_offset, 0U, image->little);
		}
	}

	/* Succeeded: the table names the new section numbers. */
	return 0;
}

/* Renumbers the members of a kept section group. */
static int
strip_remap_groups(
	struct strip_image *image,
	const struct strip_section *group)
{
	unsigned char *words;
	uint64_t count;
	uint64_t index;
	uint32_t member;

	/* A group is a flags word followed by section numbers. */
	words = image->output + group->new_offset;
	count = group->size / 4U;

	/* Rewrites each member after the flags word. */
	for (index = 1; index < count; index++) {
		member = get32(words + index * 4U, image->little);

		/* A member that was removed would be left naming nothing. */
		if (member >= image->shnum || image->sections[member].remove) {
			errno = EINVAL;
			return -1;
		}

		/* The member keeps its place in the group under its new number. */
		put32(words + index * 4U, image->sections[member].new_index,
		      image->little);
	}

	/* Succeeded: the group names the new section numbers. */
	return 0;
}

/* Gives the size of the ELF header in the file's class. */
static unsigned
strip_header_size(
	const struct strip_image *image)
{
	/* A 64-bit header. */
	if (image->elf64)
		return ELF_HEADER_SIZE_64;

	/* A 32-bit header. */
	return ELF_HEADER_SIZE_32;
}

/* Gives the least size of one program header in the file's class. */
static unsigned
strip_phdr_size(
	const struct strip_image *image)
{
	/* A 64-bit program header. */
	if (image->elf64)
		return ELF_PHDR_SIZE_64;

	/* A 32-bit program header. */
	return ELF_PHDR_SIZE_32;
}

/* Gives the least size of one section header in the file's class. */
static unsigned
strip_shdr_size(
	const struct strip_image *image)
{
	/* A 64-bit section header. */
	if (image->elf64)
		return ELF_SHDR_SIZE_64;

	/* A 32-bit section header. */
	return ELF_SHDR_SIZE_32;
}

/* Gives the size of one symbol table entry in the file's class. */
static unsigned
strip_symbol_size(
	const struct strip_image *image)
{
	/* A 64-bit entry. */
	if (image->elf64)
		return ELF_SYM_SIZE_64;

	/* A 32-bit entry. */
	return ELF_SYM_SIZE_32;
}

/* Gives where st_info is inside a symbol table entry. */
static unsigned
strip_symbol_info_offset(
	const struct strip_image *image)
{
	/* The 64-bit entry puts the small fields right after the name. */
	if (image->elf64)
		return 4U;

	/* The 32-bit entry puts them after the value and the size. */
	return 12U;
}

/* Gives where st_shndx is inside a symbol table entry. */
static unsigned
strip_symbol_shndx_offset(
	const struct strip_image *image)
{
	/* The 64-bit entry. */
	if (image->elf64)
		return 6U;

	/* The 32-bit entry. */
	return 14U;
}

/* Gives where st_value is inside a symbol table entry. */
static unsigned
strip_symbol_value_offset(
	const struct strip_image *image)
{
	/* The 64-bit entry puts the value after the small fields. */
	if (image->elf64)
		return 8U;

	/* The 32-bit entry puts it right after the name. */
	return 4U;
}

/* Frees the tables and any output the image still owns. */
static void
strip_release(
	struct strip_image *image)
{
	free(image->sections);
	free(image->segments);
	free(image->output);
}

/* Reads a 16-bit value in the file's byte order. */
static uint16_t
get16(
	const unsigned char *p,
	int little)
{
	unsigned value;

	/* Little-endian order. */
	if (little) {
		value = (unsigned)p[0] | ((unsigned)p[1] << 8);
		return (uint16_t)value;
	}

	/* Big-endian order. */
	value = ((unsigned)p[0] << 8) | (unsigned)p[1];
	return (uint16_t)value;
}

/* Reads a 32-bit value in the file's byte order. */
static uint32_t
get32(
	const unsigned char *p,
	int little)
{
	uint32_t value;

	/* Little-endian order. */
	if (little) {
		value = (uint32_t)p[0];
		value |= (uint32_t)p[1] << 8;
		value |= (uint32_t)p[2] << 16;
		value |= (uint32_t)p[3] << 24;
		return value;
	}

	/* Big-endian order. */
	value = (uint32_t)p[3];
	value |= (uint32_t)p[2] << 8;
	value |= (uint32_t)p[1] << 16;
	value |= (uint32_t)p[0] << 24;
	return value;
}

/* Reads a 64-bit value in the file's byte order. */
static uint64_t
get64(
	const unsigned char *p,
	int little)
{
	uint64_t value;
	uint32_t low;
	uint32_t high;

	/* Little-endian order has the low word first. */
	if (little) {
		low = get32(p, 1);
		high = get32(p + 4, 1);
	} else {
		high = get32(p, 0);
		low = get32(p + 4, 0);
	}

	/* Joins the two words. */
	value = ((uint64_t)high << 32) | low;
	return value;
}

/* Stores a 16-bit value in the file's byte order. */
static void
put16(
	unsigned char *p,
	uint16_t value,
	int little)
{
	/* Little-endian order. */
	if (little) {
		p[0] = (unsigned char)value;
		p[1] = (unsigned char)(value >> 8);
		return;
	}

	/* Big-endian order. */
	p[0] = (unsigned char)(value >> 8);
	p[1] = (unsigned char)value;
}

/* Stores a 32-bit value in the file's byte order. */
static void
put32(
	unsigned char *p,
	uint32_t value,
	int little)
{
	/* Little-endian order. */
	if (little) {
		p[0] = (unsigned char)value;
		p[1] = (unsigned char)(value >> 8);
		p[2] = (unsigned char)(value >> 16);
		p[3] = (unsigned char)(value >> 24);
		return;
	}

	/* Big-endian order. */
	p[0] = (unsigned char)(value >> 24);
	p[1] = (unsigned char)(value >> 16);
	p[2] = (unsigned char)(value >> 8);
	p[3] = (unsigned char)value;
}

/* Stores a 64-bit value in the file's byte order. */
static void
put64(
	unsigned char *p,
	uint64_t value,
	int little)
{
	uint32_t low;
	uint32_t high;

	/* Splits the value into its two words. */
	low = (uint32_t)value;
	high = (uint32_t)(value >> 32);

	/* Little-endian order has the low word first. */
	if (little) {
		put32(p, low, 1);
		put32(p + 4, high, 1);
		return;
	}

	/* Big-endian order has the high word first. */
	put32(p, high, 0);
	put32(p + 4, low, 0);
}

/* Tells whether a range of the file lies inside the file. */
static int
range_ok(
	uint64_t offset,
	uint64_t length,
	size_t size)
{
	/* The start must be inside the file. */
	if (offset > (uint64_t)size)
		return 0;

	/* The length must fit in what remains. */
	if (length > (uint64_t)size - offset)
		return 0;

	/* The whole range is inside the file. */
	return 1;
}
