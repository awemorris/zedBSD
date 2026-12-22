/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the UEFI application output of the zedBSD objcopy command.
 *
 * A position-independent ELF file that holds a UEFI application is turned
 * into a PE32+ file that firmware loads.  Every loadable segment becomes one
 * PE section, the image is moved so that its first byte comes after one page
 * of headers, and the relative relocations of the ELF file become the base
 * relocation table (.reloc) that the firmware applies at the address where it
 * places the image.
 *
 * An image that relocates itself (the option for no base relocations) is
 * divided differently, in the way a loader that is itself the first code of
 * the image expects: everything from the page of the first writable section
 * on is one writable section, with the relocation tables and the zero-filled
 * data, and everything below it is one section of code that also holds the
 * read-only data.  The permissions of the segments do not matter then, so the
 * file may have any number of them.
 *
 * Values referenced: Microsoft PE/COFF specification (the COFF file header,
 * the PE32+ optional header and its data directories, the section table, the
 * base relocation block format, IMAGE_REL_BASED_DIR64,
 * IMAGE_SUBSYSTEM_EFI_APPLICATION, the section characteristics and the DLL
 * characteristics); [X64], [AAELF64] and [RVPSABI] for the relative
 * relocation types (R_X86_64_RELATIVE 8, R_AARCH64_RELATIVE 1027,
 * R_RISCV_RELATIVE 3).
 */

#include "userland/base/objcopy/objcopy.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The size of a page of the image, which is also the alignment of every section. */
#define PE_PAGE 0x1000U

/* The size of the headers; the first section starts at the next page. */
#define PE_HEADER_BYTES 0x1000U

/* The largest image the command makes, 1 GiB. */
#define PE_IMAGE_LIMIT ((uint64_t)1 << 30)

/* Where the PE signature is: e_lfanew of the MS-DOS header. */
#define PE_OFFSET 0x40U

/* Where the optional header starts: after the signature and the COFF header. */
#define PE_OPTIONAL_OFFSET 0x58U

/* The size of the PE32+ optional header with its 16 data directories. */
#define PE_OPTIONAL_BYTES 0xF0U

/* Where the section table starts. */
#define PE_SECTION_TABLE_OFFSET 0x148U

/* The size of one entry of the section table. */
#define PE_SECTION_ENTRY_BYTES 40U

/* The number of data directories the image declares. */
#define PE_DIRECTORY_COUNT 16U

/* The index of the base relocation table among the data directories. */
#define PE_DIRECTORY_BASERELOC 5U

/* The magic of the PE32+ optional header. */
#define PE_MAGIC_PE32PLUS 0x20BU

/* The subsystem of a UEFI application. */
#define PE_SUBSYSTEM_EFI_APPLICATION 10U

/*
 * The characteristics of the file: an executable image with no line numbers,
 * local symbols or debugging data, that can use addresses above 2 GiB.  The
 * relocations are not stripped, so the firmware may place the image anywhere.
 */
#define PE_FILE_CHARACTERISTICS 0x022EU

/*
 * The DLL characteristics of an image with a base relocation table: high
 * entropy addresses, a movable base and a non-executable data.
 */
#define PE_DLL_CHARACTERISTICS_MOVABLE 0x0160U

/* The characteristics of a section of code. */
#define PE_SECTION_CODE 0x60000020UL

/* The characteristics of a section of data that is read and written. */
#define PE_SECTION_DATA 0xC0000040UL

/* The characteristics of a section of data that is only read. */
#define PE_SECTION_RDATA 0x40000040UL

/* The characteristics of the base relocation section. */
#define PE_SECTION_RELOC 0x42000040UL

/* The base relocation type of a 64-bit address. */
#define PE_REL_BASED_DIR64 10U

/* The base relocation type that fills a block to a multiple of 4 bytes. */
#define PE_REL_BASED_ABSOLUTE 0U

/* The size of a relocation entry of the ELF file with an addend. */
#define PE_ELF_RELA_BYTES 24U

/* The relocation type that needs nothing done, the same on every machine. */
#define PE_ELF_RELOC_NONE 0U

/* The tags of the dynamic array that the command refuses or reads. */
#define PE_DT_RELR 36
#define PE_DT_RELRSZ 35

/* The kinds of segment: read only, executable, and writable. */
#define PE_KIND_READ 0
#define PE_KIND_CODE 1
#define PE_KIND_DATA 2
#define PE_KIND_COUNT 3

/*
 * One output format of the command and what differs between the machines.
 *
 * The table of the formats never changes.
 */
struct pe_format {
	const char *name;		/* the -O name */
	uint16_t elf_machine;		/* e_machine the input must have */
	uint16_t pe_machine;		/* the Machine of the COFF header */
	uint32_t relative_type;		/* the relative relocation type of the ELF file */
};

/*
 * One PE section being made from one loadable segment.
 *
 * start and end are the lowest address and the end of the sections of the
 * segment (in the ELF file's addresses); content_end is the end of those that
 * have bytes in the file.
 */
struct pe_group {
	int present;			/* a section of this kind is made */
	size_t segment;			/* the program header index */
	uint64_t start;
	uint64_t end;
	uint64_t content_end;
	int has_content;		/* some section has bytes in the file */
	uint32_t virtual_address;
	uint32_t virtual_size;
	uint32_t raw_size;
	uint32_t raw_offset;
	uint32_t characteristics;
	const char *name;
};

/*
 * One relative relocation of the ELF file: the place that holds a pointer and
 * the value the pointer has when the image is at its link address.
 */
struct pe_place {
	uint64_t place;
	uint64_t addend;
};

/*
 * The state of one conversion.
 *
 * It lives on the stack of objcopy_write_efi and owns the section and
 * relocation arrays until the conversion ends.
 */
struct pe_work {
	const struct elf_file *file;
	const struct objcopy_options *options;
	const struct pe_format *format;
	struct pe_group groups[PE_KIND_COUNT];	/* indexed by kind */
	int order[PE_KIND_COUNT];		/* the kinds of the present groups, lowest address first */
	size_t order_count;
	int *section_kind;			/* per ELF section: its kind, or -1 */
	uint64_t lowest;			/* lowest address of any loaded section */
	uint64_t highest;			/* end of the highest loaded section */
	uint64_t shift;				/* added to an ELF address to give the RVA, modulo 2^64 */
	struct pe_place *places;
	size_t place_count;
	uint32_t reloc_address;			/* RVA of .reloc, 0 when there is none */
	uint32_t reloc_size;			/* bytes of .reloc */
	uint32_t image_size;			/* SizeOfImage */
	uint64_t file_size;			/* bytes of the output file */
};

/*
 * The formats the command knows.
 *
 * The values are the machine numbers of ELF and of PE/COFF, and the relative
 * relocation type of each machine.
 */
static const struct pe_format pe_formats[] = {
	{ "efi-app-x86_64", ELF_FILE_EM_X86_64, 0x8664U, 8U },
	{ "efi-app-aarch64", ELF_FILE_EM_AARCH64, 0xAA64U, 1027U },
	{ "efi-app-riscv64", ELF_FILE_EM_RISCV, 0x5064U, 3U }
};

static void pe_refuse(const struct objcopy_options *options, const char *format, ...);
static const struct pe_format *pe_find_format(const char *name);
static int pe_check_file(struct pe_work *work);
static int pe_scan_sections(struct pe_work *work);
static int pe_layout(struct pe_work *work);
static int pe_read_places(struct pe_work *work);
static int pe_read_dynamic(struct pe_work *work, uint64_t *rela_address, uint64_t *rela_size);
static int pe_file_offset(const struct elf_file *file, uint64_t address, uint64_t size, uint64_t *offset);
static int pe_compare_places(const void *left, const void *right);
static int pe_build(struct pe_work *work, unsigned char **out, size_t *out_size);
static void pe_write_headers(const struct pe_work *work, unsigned char *image);
static uint64_t pe_reloc_bytes(const struct pe_work *work);
static void pe_write_reloc(const struct pe_work *work, unsigned char *image);
static uint64_t pe_page_down(uint64_t value);
static uint64_t pe_page_up(uint64_t value);
static uint64_t pe_load64(const unsigned char *bytes);
static void pe_store16(unsigned char *bytes, uint16_t value);
static void pe_store32(unsigned char *bytes, uint32_t value);
static void pe_store64(unsigned char *bytes, uint64_t value);

/*
 * Makes a PE32+ UEFI application from a position-independent ELF file.
 *
 * The format name of the options picks the machine.  On success *out is a new
 * malloc'd file of *out_size bytes.
 */
int
objcopy_write_efi(
	const struct elf_file *file,
	const struct objcopy_options *options,
	unsigned char **out,
	size_t *out_size)
{
	struct pe_work work;
	int error;

	/* Starts with nothing laid out. */
	memset(&work, 0, sizeof(work));
	work.file = file;
	work.options = options;

	/* Picks the machine from the format name. */
	work.format = pe_find_format(options->output_format);
	if (work.format == NULL) {
		pe_refuse(options, "unsupported output format");
		return EINVAL;
	}

	/* Checks the file as a whole. */
	error = pe_check_file(&work);
	if (error != 0)
		return error;

	/* Gives every loaded section to the section of its segment. */
	error = pe_scan_sections(&work);
	if (error != 0) {
		free(work.section_kind);
		return error;
	}

	/* Decides where each section goes in the image. */
	error = pe_layout(&work);
	if (error != 0) {
		free(work.section_kind);
		return error;
	}

	/* Reads the relocations that the image needs. */
	error = pe_read_places(&work);
	if (error != 0) {
		free(work.section_kind);
		free(work.places);
		return error;
	}

	/* Makes the output file. */
	error = pe_build(&work, out, out_size);
	free(work.section_kind);
	free(work.places);
	if (error != 0)
		return error;

	/* Succeeded: the PE file is made. */
	return 0;
}

/* Finds the format of an output format name; NULL when the name is not one. */
static const struct pe_format *
pe_find_format(
	const char *name)
{
	size_t index;
	int different;

	/* A missing name is no format. */
	if (name == NULL)
		return NULL;

	/* Looks for the name in the table. */
	for (index = 0;
	     index < sizeof(pe_formats) / sizeof(pe_formats[0]);
	     index++) {
		different = strcmp(pe_formats[index].name, name);
		if (different == 0)
			return &pe_formats[index];
	}

	/* The name is not in the table. */
	return NULL;
}

/* Copies the reason of a refusal into the caller's message buffer. */
static void
pe_refuse(
	const struct objcopy_options *options,
	const char *format,
	...)
{
	va_list arguments;

	/* The caller may not want the reason. */
	if (options->message == NULL || options->message_size == 0)
		return;

	/* Stores the reason, cut to fit. */
	va_start(arguments, format);
	vsnprintf(options->message, options->message_size, format, arguments);
	va_end(arguments);
}

/* Rounds an address down to a page. */
static uint64_t
pe_page_down(
	uint64_t value)
{
	/* The page is a power of two. */
	return value & ~((uint64_t)PE_PAGE - 1U);
}

/* Rounds an address up to a page. */
static uint64_t
pe_page_up(
	uint64_t value)
{
	/* The page is a power of two. */
	return (value + PE_PAGE - 1U) & ~((uint64_t)PE_PAGE - 1U);
}

/* Reads a little endian 64-bit value. */
static uint64_t
pe_load64(
	const unsigned char *bytes)
{
	uint64_t value;
	size_t index;

	/* Takes the bytes from the highest to the lowest. */
	value = 0;
	for (index = 8;
	     index > 0;
	     index--)
		value = (value << 8) | bytes[index - 1U];

	/* The value of the eight bytes. */
	return value;
}

/* Stores a little endian 16-bit value. */
static void
pe_store16(
	unsigned char *bytes,
	uint16_t value)
{
	/* The low byte comes first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
}

/* Stores a little endian 32-bit value. */
static void
pe_store32(
	unsigned char *bytes,
	uint32_t value)
{
	size_t index;

	/* The low byte comes first. */
	for (index = 0;
	     index < 4;
	     index++)
		bytes[index] = (unsigned char)((value >> (8U * index)) & 0xffU);
}

/* Stores a little endian 64-bit value. */
static void
pe_store64(
	unsigned char *bytes,
	uint64_t value)
{
	size_t index;

	/* The low byte comes first. */
	for (index = 0;
	     index < 8;
	     index++)
		bytes[index] = (unsigned char)((value >> (8U * index)) & 0xffU);
}

/*
 * Checks what the whole file must be: the class, the type, the machine and the
 * permissions of the segments.
 */
static int
pe_check_file(
	struct pe_work *work)
{
	const struct elf_file *file;
	const struct elf_file_segment *segment;
	size_t index;
	size_t load_count;

	/* The file is read through this name. */
	file = work->file;

	/* Only a 64-bit little endian file is converted. */
	if (!file->is64 || file->big_endian) {
		pe_refuse(work->options, "not a 64-bit little-endian ELF file");
		return EINVAL;
	}

	/* Only a position-independent file has relocations the firmware can apply. */
	if (file->header.type != ELF_FILE_ET_DYN) {
		pe_refuse(work->options, "not a position-independent file (ET_DYN)");
		return EINVAL;
	}

	/* The machine must be the one the format names. */
	if (file->header.machine != work->format->elf_machine) {
		pe_refuse(work->options, "machine does not match %s", work->format->name);
		return EINVAL;
	}

	/* The sections give the contents; a file without them cannot be converted. */
	if (file->section_count == 0) {
		pe_refuse(work->options, "no section table");
		return EINVAL;
	}

	/* Looks at every segment. */
	load_count = 0;
	for (index = 0;
	     index < file->segment_count;
	     index++) {
		segment = &file->segments[index];

		/* Thread-local storage has no meaning to the firmware. */
		if (segment->type == ELF_FILE_PT_TLS) {
			pe_refuse(work->options, "thread-local storage is not supported");
			return EINVAL;
		}

		/* Counts the segments that are loaded. */
		if (segment->type != ELF_FILE_PT_LOAD)
			continue;
		load_count++;

		/* Memory that is writable and executable is refused. */
		if ((segment->flags & ELF_FILE_PF_W) != 0 && (segment->flags & ELF_FILE_PF_X) != 0) {
			pe_refuse(work->options, "segment is both writable and executable");
			return EINVAL;
		}
	}

	/* A file with nothing to load makes no image. */
	if (load_count == 0) {
		pe_refuse(work->options, "no loadable segment");
		return EINVAL;
	}

	/* Succeeded: the file has the shape that can be converted. */
	return 0;
}

/*
 * Gives each section that occupies memory to the segment that holds it, and
 * collects the range of every segment and of the whole image.
 */
static int
pe_scan_sections(
	struct pe_work *work)
{
	const struct elf_file *file;
	const struct elf_file_section *section;
	const struct elf_file_segment *segment;
	struct pe_group *group;
	uint64_t address;
	uint64_t end;
	uint64_t split;
	size_t index;
	size_t load;
	size_t count;
	int kind;
	int found;
	int have_split;

	/* The file is read through this name. */
	file = work->file;

	/* An image that relocates itself is divided at the page of its first writable section. */
	have_split = 0;
	split = 0;
	if (work->options->no_base_relocations) {
		for (index = 0;
		     index < file->section_count;
		     index++) {
			section = &file->sections[index];
			if ((section->flags & ELF_FILE_SHF_ALLOC) == 0)
				continue;
			if ((section->flags & ELF_FILE_SHF_WRITE) == 0)
				continue;
			if (section->size == 0)
				continue;
			if (!have_split || section->addr < split)
				split = section->addr;
			have_split = 1;
		}
		split = pe_page_down(split);
	}

	/* Allocates the kind of every section. */
	work->section_kind = malloc(file->section_count * sizeof(*work->section_kind));
	if (work->section_kind == NULL)
		return ENOMEM;

	/* Looks at every section. */
	count = 0;
	for (index = 0;
	     index < file->section_count;
	     index++) {
		work->section_kind[index] = -1;
		section = &file->sections[index];

		/* Only sections that occupy memory are loaded. */
		if ((section->flags & ELF_FILE_SHF_ALLOC) == 0)
			continue;

		/* An empty section has nothing to place. */
		if (section->size == 0)
			continue;

		/* Refuses a section whose end wraps around the address space. */
		address = section->addr;
		end = address + section->size;
		if (end < address) {
			pe_refuse(work->options, "section address range overflows");
			return EINVAL;
		}

		/* Finds the loadable segment that holds the whole section. */
		found = 0;
		for (load = 0;
		     load < file->segment_count;
		     load++) {
			segment = &file->segments[load];
			if (segment->type != ELF_FILE_PT_LOAD)
				continue;
			if (address < segment->vaddr)
				continue;
			if (end > segment->vaddr + segment->memsz)
				continue;
			found = 1;
			break;
		}
		if (!found) {
			pe_refuse(work->options, "section '%s' is not in a loadable segment", elf_file_section_name(file, index));
			return EINVAL;
		}

		/* The kind of the segment decides the section of the image; an image that relocates itself is divided by address. */
		if (work->options->no_base_relocations) {
			if (have_split && address >= split)
				kind = PE_KIND_DATA;
			else
				kind = PE_KIND_CODE;
		} else if ((segment->flags & ELF_FILE_PF_X) != 0) {
			kind = PE_KIND_CODE;
		} else if ((segment->flags & ELF_FILE_PF_W) != 0) {
			kind = PE_KIND_DATA;
		} else {
			kind = PE_KIND_READ;
		}
		/* An image that relocates itself cannot run code from its writable part. */
		if (kind == PE_KIND_DATA && work->options->no_base_relocations && (section->flags & ELF_FILE_SHF_EXECINSTR) != 0) {
			pe_refuse(work->options, "executable section '%s' is above the first writable page", elf_file_section_name(file, index));
			return EINVAL;
		}
		group = &work->groups[kind];

		/* Two segments of one kind cannot be told apart by the image. */
		if (!work->options->no_base_relocations && group->present && group->segment != load) {
			pe_refuse(work->options, "more than one loadable segment has the same permissions");
			return EINVAL;
		}

		/* Starts the group at the first section it gets. */
		if (!group->present) {
			group->present = 1;
			group->segment = load;
			group->start = address;
			group->end = end;
		}

		/* Widens the range of the group. */
		if (address < group->start)
			group->start = address;
		if (end > group->end)
			group->end = end;

		/* A section with bytes in the file widens the part that has contents. */
		if (section->type != ELF_FILE_SHT_NOBITS) {
			if (!group->has_content || end > group->content_end)
				group->content_end = end;
			group->has_content = 1;
		}

		/* Widens the range of the image. */
		if (count == 0 || address < work->lowest)
			work->lowest = address;
		if (count == 0 || end > work->highest)
			work->highest = end;
		count++;
		work->section_kind[index] = kind;
	}

	/* Succeeded: the sections are given to their segments. */
	return 0;
}

/*
 * Decides the address, the size and the place in the file of every section
 * of the image, and checks the entry point.
 */
static int
pe_layout(
	struct pe_work *work)
{
	const struct elf_file *file;
	const struct elf_file_section *section;
	struct pe_group *group;
	struct pe_group *next;
	uint64_t span;
	uint64_t size;
	uint64_t raw_end;
	uint64_t entry;
	size_t index;
	size_t inner;
	int kind;
	int swap;
	int in_code;

	/* The file is read through this name. */
	file = work->file;

	/* Orders the present groups by address, lowest first. */
	work->order_count = 0;
	for (kind = 0;
	     kind < PE_KIND_COUNT;
	     kind++) {
		if (!work->groups[kind].present)
			continue;
		work->order[work->order_count] = kind;
		work->order_count++;
	}
	for (index = 1;
	     index < work->order_count;
	     index++) {
		for (inner = index;
		     inner > 0;
		     inner--) {
			if (work->groups[work->order[inner - 1U]].start <= work->groups[work->order[inner]].start)
				break;
			swap = work->order[inner - 1U];
			work->order[inner - 1U] = work->order[inner];
			work->order[inner] = swap;
		}
	}

	/* The entry point must be in a section of code. */
	entry = file->header.entry;
	in_code = 0;
	for (index = 0;
	     index < file->section_count;
	     index++) {
		if (work->section_kind[index] != PE_KIND_CODE)
			continue;
		section = &file->sections[index];
		if (entry < section->addr)
			continue;
		if (entry - section->addr >= section->size)
			continue;
		in_code = 1;
		break;
	}
	if (!in_code) {
		pe_refuse(work->options, "entry point 0x%llx is not in executable code", (unsigned long long)entry);
		return EINVAL;
	}

	/* Refuses an image that would be larger than the limit. */
	span = work->highest - pe_page_down(work->lowest);
	if (span > PE_IMAGE_LIMIT) {
		pe_refuse(work->options, "image is larger than 1 GiB");
		return EINVAL;
	}

	/* The shift puts the page of the lowest address right after the headers. */
	work->shift = (uint64_t)PE_HEADER_BYTES - pe_page_down(work->lowest);

	/* The image that makes its own relocations must start where it was linked. */
	if (work->options->no_base_relocations && work->shift != 0) {
		pe_refuse(work->options, "--no-base-relocations needs the image to start at 0x1000 (it starts at 0x%llx)", (unsigned long long)work->lowest);
		return EINVAL;
	}

	/* Places the sections one after the other. */
	for (index = 0;
	     index < work->order_count;
	     index++) {
		group = &work->groups[work->order[index]];

		/* The section starts at the page of its lowest address. */
		group->virtual_address = (uint32_t)pe_page_down(group->start + work->shift);

		/* Two sections cannot share a page; their permissions differ. */
		if (index != 0) {
			next = &work->groups[work->order[index - 1U]];
			if (group->virtual_address < pe_page_up(next->end + work->shift)) {
				pe_refuse(work->options, "sections of different permissions share the page at 0x%llx", (unsigned long long)(group->virtual_address));
				return EINVAL;
			}
		}

		/* The name and the characteristics follow the permissions. */
		if (work->order[index] == PE_KIND_CODE) {
			group->name = ".text";
			group->characteristics = (uint32_t)PE_SECTION_CODE;
		} else if (work->order[index] == PE_KIND_DATA) {
			group->name = ".data";
			group->characteristics = (uint32_t)PE_SECTION_DATA;
		} else {
			group->name = ".rdata";
			group->characteristics = (uint32_t)PE_SECTION_RDATA;
		}
	}

	/* Sizes each section: up to the next one, the last one up to its end. */
	for (index = 0;
	     index < work->order_count;
	     index++) {
		group = &work->groups[work->order[index]];
		if (index + 1U < work->order_count) {
			next = &work->groups[work->order[index + 1U]];
			size = (uint64_t)next->virtual_address - group->virtual_address;
		} else {
			size = pe_page_up(group->end + work->shift) - group->virtual_address;
		}
		group->virtual_size = (uint32_t)size;

		/* The bytes in the file are the part with contents, in whole pages. */
		group->raw_size = 0;
		group->raw_offset = 0;
		if (group->has_content) {
			raw_end = pe_page_up(group->content_end + work->shift);
			size = raw_end - group->virtual_address;
			if (size > group->virtual_size)
				size = group->virtual_size;
			group->raw_size = (uint32_t)size;
			group->raw_offset = group->virtual_address;
		}

		/* The code of an image that relocates itself is the whole of the bytes below its data. */
		if (work->options->no_base_relocations && work->order[index] == PE_KIND_CODE) {
			group->raw_size = group->virtual_size;
			group->raw_offset = group->virtual_address;
		}
	}

	/* Succeeded: the sections are laid out. */
	return 0;
}

/*
 * Tells where a range of the memory of the file is in the file itself, for a
 * range that lies in the bytes a loadable segment has in the file.
 *
 * Returns 0 and fills offset, or -1 when no segment holds the range.
 */
static int
pe_file_offset(
	const struct elf_file *file,
	uint64_t address,
	uint64_t size,
	uint64_t *offset)
{
	const struct elf_file_segment *segment;
	size_t index;

	/* Looks for the loadable segment that holds the range in its file bytes. */
	for (index = 0;
	     index < file->segment_count;
	     index++) {
		segment = &file->segments[index];
		if (segment->type != ELF_FILE_PT_LOAD)
			continue;
		if (address < segment->vaddr)
			continue;
		if (size > segment->filesz)
			continue;
		if (address - segment->vaddr > segment->filesz - size)
			continue;
		*offset = segment->offset + (address - segment->vaddr);
		return 0;
	}

	/* No segment holds the range. */
	return -1;
}

/*
 * Reads the dynamic array: refuses what a firmware loader cannot give and
 * returns where the table of relocations with addends is.
 */
static int
pe_read_dynamic(
	struct pe_work *work,
	uint64_t *rela_address,
	uint64_t *rela_size)
{
	const struct elf_file *file;
	const struct elf_file_section *section;
	uint64_t value;
	uint64_t entry_size;
	uint64_t section_total;
	size_t count;
	size_t index;
	int64_t tag;
	int error;
	int relocation_sections;

	/* The file is read through this name. */
	file = work->file;

	/* Without a table nothing is relocated. */
	*rela_address = 0;
	*rela_size = 0;
	entry_size = PE_ELF_RELA_BYTES;
	count = elf_file_dynamic_count(file);

	/* Reads every entry of the array. */
	for (index = 0;
	     index < count;
	     index++) {
		error = elf_file_dynamic(file, index, &tag, &value);
		if (error != 0)
			break;

		/* A needed library cannot be loaded by firmware. */
		if (tag == ELF_FILE_DT_NEEDED) {
			pe_refuse(work->options, "needs a shared object (DT_NEEDED)");
			return EINVAL;
		}

		/* The relocations without addends are not read. */
		if (tag == ELF_FILE_DT_REL || tag == ELF_FILE_DT_RELSZ) {
			pe_refuse(work->options, "relocations without addends (DT_REL) are not supported");
			return EINVAL;
		}

		/* The packed relative relocations are not read either. */
		if (tag == PE_DT_RELR || tag == PE_DT_RELRSZ) {
			pe_refuse(work->options, "packed relocations (DT_RELR) are not supported");
			return EINVAL;
		}

		/* Binding through a table of jump slots needs a symbol lookup. */
		if ((tag == ELF_FILE_DT_JMPREL || tag == ELF_FILE_DT_PLTRELSZ) && value != 0) {
			pe_refuse(work->options, "jump slot relocations (DT_JMPREL) are not supported");
			return EINVAL;
		}

		/* The table of relocations with addends. */
		if (tag == ELF_FILE_DT_RELA)
			*rela_address = value;
		if (tag == ELF_FILE_DT_RELASZ)
			*rela_size = value;
		if (tag == ELF_FILE_DT_RELAENT)
			entry_size = value;
	}

	/* Every entry of the table has the size of one relocation with an addend. */
	if (entry_size != PE_ELF_RELA_BYTES) {
		pe_refuse(work->options, "relocation entry size is not %u", PE_ELF_RELA_BYTES);
		return EINVAL;
	}
	if (*rela_size % PE_ELF_RELA_BYTES != 0) {
		pe_refuse(work->options, "relocation table size is not a multiple of %u", PE_ELF_RELA_BYTES);
		return EINVAL;
	}

	/* The relocation sections that are loaded must be the table the array names. */
	relocation_sections = 0;
	section_total = 0;
	for (index = 0;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];
		if (section->type != ELF_FILE_SHT_RELA)
			continue;
		if ((section->flags & ELF_FILE_SHF_ALLOC) == 0)
			continue;
		relocation_sections = 1;
		section_total += section->size;
	}
	if (relocation_sections && section_total != *rela_size) {
		pe_refuse(work->options, "relocation sections do not match the dynamic table");
		return EINVAL;
	}

	/* Succeeded: the table is known. */
	return 0;
}

/* Compares two places by address, for qsort. */
static int
pe_compare_places(
	const void *left,
	const void *right)
{
	const struct pe_place *left_place;
	const struct pe_place *right_place;

	/* The two places. */
	left_place = (const struct pe_place *)left;
	right_place = (const struct pe_place *)right;

	/* Lower address first. */
	if (left_place->place < right_place->place)
		return -1;
	if (left_place->place > right_place->place)
		return 1;

	/* The same address. */
	return 0;
}

/*
 * Reads the relative relocations of the file into a sorted list of places,
 * and checks every one of them.
 */
static int
pe_read_places(
	struct pe_work *work)
{
	const struct elf_file *file;
	const struct elf_file_section *section;
	const unsigned char *entry;
	uint64_t rela_address;
	uint64_t rela_size;
	uint64_t table_offset;
	uint64_t place;
	uint64_t info;
	uint32_t type;
	size_t count;
	size_t index;
	size_t inner;
	size_t used;
	int error;
	int inside;

	/* The file is read through this name. */
	file = work->file;

	/* Reads the dynamic array. */
	error = pe_read_dynamic(work, &rela_address, &rela_size);
	if (error != 0)
		return error;

	/* A file with no table of relocations has no places to fix. */
	if (rela_size == 0)
		return 0;

	/* Finds the table in the file; the file is checked by elf_file_open to be whole. */
	error = pe_file_offset(file, rela_address, rela_size, &table_offset);
	if (error != 0) {
		pe_refuse(work->options, "the relocation table is not in the loaded data");
		return EINVAL;
	}
	if (table_offset > file->size || rela_size > file->size - table_offset) {
		pe_refuse(work->options, "the relocation table is not in the file");
		return EINVAL;
	}

	/* Allocates the places, as many as the table has entries. */
	count = (size_t)(rela_size / PE_ELF_RELA_BYTES);
	work->places = malloc(count * sizeof(*work->places));
	if (work->places == NULL)
		return ENOMEM;

	/* Reads every entry. */
	used = 0;
	for (index = 0;
	     index < count;
	     index++) {
		entry = file->data + table_offset + index * PE_ELF_RELA_BYTES;
		place = pe_load64(entry);
		info = pe_load64(entry + 8);
		type = (uint32_t)(info & 0xffffffffU);

		/* An entry that does nothing is skipped. */
		if (type == PE_ELF_RELOC_NONE)
			continue;

		/* Only the relative relocation can be made a base relocation. */
		if (type != work->format->relative_type) {
			pe_refuse(work->options, "relocation of type %lu at 0x%llx cannot be made a base relocation", (unsigned long)type, (unsigned long long)place);
			return EINVAL;
		}

		/* The eight bytes of the place must be bytes of a loaded section with contents. */
		inside = 0;
		for (inner = 0;
		     inner < file->section_count;
		     inner++) {
			section = &file->sections[inner];
			if (work->section_kind[inner] < 0)
				continue;
			if (section->type == ELF_FILE_SHT_NOBITS)
				continue;
			if (place < section->addr)
				continue;
			if (place - section->addr > section->size)
				continue;
			if (section->size - (place - section->addr) < 8U)
				continue;
			inside = 1;
			break;
		}
		if (!inside) {
			pe_refuse(work->options, "relocation at 0x%llx is outside the loaded data", (unsigned long long)place);
			return EINVAL;
		}

		/* Keeps the place and the value the pointer has at the link address. */
		work->places[used].place = place;
		work->places[used].addend = pe_load64(entry + 16);
		used++;
	}
	work->place_count = used;

	/* Sorts the places, so that the blocks of a page are together. */
	qsort(work->places, work->place_count, sizeof(*work->places), pe_compare_places);

	/* A place that two relocations fill, wholly or in part, is a fault of the input. */
	for (index = 1;
	     index < work->place_count;
	     index++) {
		if (work->places[index].place == work->places[index - 1U].place) {
			pe_refuse(work->options, "two relocations at 0x%llx", (unsigned long long)work->places[index].place);
			return EINVAL;
		}
		if (work->places[index].place - work->places[index - 1U].place < 8U) {
			pe_refuse(work->options, "relocations at 0x%llx and 0x%llx overlap", (unsigned long long)work->places[index - 1U].place, (unsigned long long)work->places[index].place);
			return EINVAL;
		}
	}

	/* Succeeded: the places are read. */
	return 0;
}

/*
 * Writes the COFF header, the optional header and the section table into the
 * first page of the image.
 */
static void
pe_write_headers(
	const struct pe_work *work,
	unsigned char *image)
{
	const struct pe_group *group;
	unsigned char *entry;
	uint32_t code_bytes;
	uint32_t data_bytes;
	uint32_t uninitialized_bytes;
	uint32_t base_of_code;
	uint32_t section_count;
	size_t index;
	int have_code;

	/* Adds up the sizes of the sections by what they hold. */
	code_bytes = 0;
	data_bytes = 0;
	uninitialized_bytes = 0;
	base_of_code = 0;
	have_code = 0;
	for (index = 0;
	     index < work->order_count;
	     index++) {
		group = &work->groups[work->order[index]];
		if (work->order[index] == PE_KIND_CODE) {
			code_bytes += group->raw_size;
			if (!have_code)
				base_of_code = group->virtual_address;
			have_code = 1;
		} else {
			data_bytes += group->raw_size;
		}
		if (work->order[index] == PE_KIND_DATA)
			uninitialized_bytes += group->virtual_size - group->raw_size;
	}
	section_count = (uint32_t)work->order_count;

	/* The base relocation section counts with the data. */
	if (work->reloc_size != 0) {
		data_bytes += (uint32_t)pe_page_up(work->reloc_size);
		section_count++;
	}

	/* The MS-DOS header: the signature and where the PE header is. */
	image[0] = 'M';
	image[1] = 'Z';
	pe_store32(image + 0x3C, PE_OFFSET);

	/* The PE signature. */
	image[PE_OFFSET] = 'P';
	image[PE_OFFSET + 1U] = 'E';

	/* The COFF header: the machine, the sections, and the size of the optional header. */
	pe_store16(image + PE_OFFSET + 4U, work->format->pe_machine);
	pe_store16(image + PE_OFFSET + 6U, (uint16_t)section_count);
	pe_store16(image + PE_OFFSET + 20U, PE_OPTIONAL_BYTES);
	pe_store16(image + PE_OFFSET + 22U, PE_FILE_CHARACTERISTICS);

	/* The optional header: the magic and the sizes of the parts. */
	pe_store16(image + PE_OPTIONAL_OFFSET, PE_MAGIC_PE32PLUS);
	pe_store32(image + PE_OPTIONAL_OFFSET + 4U, code_bytes);
	pe_store32(image + PE_OPTIONAL_OFFSET + 8U, data_bytes);
	pe_store32(image + PE_OPTIONAL_OFFSET + 12U, uninitialized_bytes);

	/* Where the code starts and where the entry point is. */
	pe_store32(image + PE_OPTIONAL_OFFSET + 16U, (uint32_t)(work->file->header.entry + work->shift));
	pe_store32(image + PE_OPTIONAL_OFFSET + 20U, base_of_code);

	/* The base is 0: a relocation adds the address where the image is placed. */
	pe_store64(image + PE_OPTIONAL_OFFSET + 24U, 0);

	/* The alignment of sections in memory and in the file. */
	pe_store32(image + PE_OPTIONAL_OFFSET + 32U, PE_PAGE);
	pe_store32(image + PE_OPTIONAL_OFFSET + 36U, PE_PAGE);

	/* The size of the image in memory and of the headers. */
	pe_store32(image + PE_OPTIONAL_OFFSET + 56U, work->image_size);
	pe_store32(image + PE_OPTIONAL_OFFSET + 60U, PE_HEADER_BYTES);

	/* The subsystem, and the DLL characteristics that tell the image can move. */
	pe_store16(image + PE_OPTIONAL_OFFSET + 68U, PE_SUBSYSTEM_EFI_APPLICATION);
	if (!work->options->no_base_relocations)
		pe_store16(image + PE_OPTIONAL_OFFSET + 70U, PE_DLL_CHARACTERISTICS_MOVABLE);

	/* The number of data directories. */
	pe_store32(image + PE_OPTIONAL_OFFSET + 108U, PE_DIRECTORY_COUNT);

	/* The base relocation directory, when there is a table. */
	if (work->reloc_size != 0) {
		pe_store32(image + PE_OPTIONAL_OFFSET + 112U + PE_DIRECTORY_BASERELOC * 8U, work->reloc_address);
		pe_store32(image + PE_OPTIONAL_OFFSET + 112U + PE_DIRECTORY_BASERELOC * 8U + 4U, work->reloc_size);
	}

	/* The section table, in the order of the addresses. */
	for (index = 0;
	     index < work->order_count;
	     index++) {
		group = &work->groups[work->order[index]];
		entry = image + PE_SECTION_TABLE_OFFSET + index * PE_SECTION_ENTRY_BYTES;
		memcpy(entry, group->name, strlen(group->name));
		pe_store32(entry + 8, group->virtual_size);
		pe_store32(entry + 12, group->virtual_address);
		pe_store32(entry + 16, group->raw_size);
		pe_store32(entry + 20, group->raw_offset);
		pe_store32(entry + 36, group->characteristics);
	}

	/* The base relocation section follows the others. */
	if (work->reloc_size != 0) {
		entry = image + PE_SECTION_TABLE_OFFSET + work->order_count * PE_SECTION_ENTRY_BYTES;
		memcpy(entry, ".reloc", 6);
		pe_store32(entry + 8, work->reloc_size);
		pe_store32(entry + 12, work->reloc_address);
		pe_store32(entry + 16, (uint32_t)pe_page_up(work->reloc_size));
		pe_store32(entry + 20, work->reloc_address);
		pe_store32(entry + 36, (uint32_t)PE_SECTION_RELOC);
	}
}

/* Counts the bytes of the base relocation table of the places. */
static uint64_t
pe_reloc_bytes(
	const struct pe_work *work)
{
	uint64_t page;
	uint64_t total;
	size_t index;
	size_t first;
	size_t count;

	/* Takes the places one page at a time. */
	total = 0;
	index = 0;
	while (index < work->place_count) {
		page = pe_page_down(work->places[index].place + work->shift);

		/* Counts the places of the page. */
		first = index;
		while (index < work->place_count && pe_page_down(work->places[index].place + work->shift) == page)
			index++;
		count = index - first;

		/* A block holds its header, the entries, and a pad entry when their count is odd. */
		total += 8U + 2U * count;
		if (count % 2U != 0)
			total += 2U;
	}

	/* The bytes of all the blocks. */
	return total;
}

/*
 * Writes the blocks of the base relocation table: one block for each page that
 * has a place, with one entry for each place.
 */
static void
pe_write_reloc(
	const struct pe_work *work,
	unsigned char *image)
{
	unsigned char *block;
	uint64_t page;
	uint64_t rva;
	size_t index;
	size_t first;
	size_t count;
	size_t size;
	size_t entry;
	uint32_t offset;

	/* An image with no table has nothing to write. */
	if (work->reloc_size == 0)
		return;

	/* Takes the places one page at a time. */
	offset = work->reloc_address;
	index = 0;
	while (index < work->place_count) {
		page = pe_page_down(work->places[index].place + work->shift);

		/* Counts the places of the page. */
		first = index;
		while (index < work->place_count && pe_page_down(work->places[index].place + work->shift) == page)
			index++;
		count = index - first;

		/* A block holds its header, the entries, and a pad entry when their count is odd. */
		size = 8U + 2U * count;
		if (count % 2U != 0)
			size += 2U;

		/* The page and the size of the block. */
		block = image + offset;
		pe_store32(block, (uint32_t)page);
		pe_store32(block + 4, (uint32_t)size);

		/* One 64-bit address entry for each place. */
		for (entry = 0;
		     entry < count;
		     entry++) {
			rva = work->places[first + entry].place + work->shift;
			pe_store16(block + 8U + 2U * entry, (uint16_t)((PE_REL_BASED_DIR64 << 12) | (uint32_t)(rva - page)));
		}

		/* The pad entry does nothing. */
		if (count % 2U != 0)
			pe_store16(block + 8U + 2U * count, (uint16_t)(PE_REL_BASED_ABSOLUTE << 12));

		/* The next block follows this one. */
		offset += (uint32_t)size;
	}
}

/*
 * Makes the output file: sizes it, copies the sections, fixes the places and
 * writes the base relocation table and the headers.
 */
static int
pe_build(
	struct pe_work *work,
	unsigned char **out,
	size_t *out_size)
{
	const struct elf_file *file;
	const struct elf_file_section *section;
	const struct pe_group *group;
	unsigned char *image;
	uint64_t last_end;
	uint64_t raw_end;
	uint64_t reloc_bytes;
	size_t index;

	/* The file is read through this name. */
	file = work->file;

	/* The end of the last section is where the base relocations may start. */
	last_end = PE_HEADER_BYTES;
	raw_end = PE_HEADER_BYTES;
	for (index = 0;
	     index < work->order_count;
	     index++) {
		group = &work->groups[work->order[index]];
		if ((uint64_t)group->virtual_address + group->virtual_size > last_end)
			last_end = (uint64_t)group->virtual_address + group->virtual_size;
		if (group->raw_size != 0 && (uint64_t)group->raw_offset + group->raw_size > raw_end)
			raw_end = (uint64_t)group->raw_offset + group->raw_size;
	}

	/* Counts the bytes of the base relocation table. */
	reloc_bytes = pe_reloc_bytes(work);

	/* The program that makes its own relocations has no table. */
	if (work->options->no_base_relocations)
		reloc_bytes = 0;

	/* Puts the base relocation section after the last section. */
	if (reloc_bytes != 0) {
		work->reloc_address = (uint32_t)pe_page_up(last_end);
		work->reloc_size = (uint32_t)reloc_bytes;
		last_end = (uint64_t)work->reloc_address + work->reloc_size;
		raw_end = (uint64_t)work->reloc_address + pe_page_up(reloc_bytes);
	}

	/* Refuses an image that is too large. */
	if (pe_page_up(last_end) > PE_IMAGE_LIMIT) {
		pe_refuse(work->options, "image is larger than 1 GiB");
		return EINVAL;
	}
	work->image_size = (uint32_t)pe_page_up(last_end);
	work->file_size = raw_end;

	/* Allocates the file, zeroed so that the gaps are zero bytes. */
	image = calloc(1, (size_t)work->file_size);
	if (image == NULL)
		return ENOMEM;

	/* Copies the bytes of each loaded section to its place. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		if (work->section_kind[index] < 0)
			continue;
		section = &file->sections[index];
		if (section->type == ELF_FILE_SHT_NOBITS)
			continue;
		memcpy(image + (size_t)(section->addr + work->shift),
		       file->data + (size_t)section->offset,
		       (size_t)section->size);
	}

	/* Fills each place with the value it has when the image is at the address 0. */
	if (!work->options->no_base_relocations) {
		for (index = 0;
		     index < work->place_count;
		     index++)
			pe_store64(image + (size_t)(work->places[index].place + work->shift), work->places[index].addend + work->shift);
	}

	/* Writes the table and the headers. */
	pe_write_reloc(work, image);
	pe_write_headers(work, image);

	/* Hands the file to the caller. */
	*out = image;
	*out_size = (size_t)work->file_size;

	/* Succeeded: the file is made. */
	return 0;
}
