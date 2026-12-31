/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the 32-bit big-endian PowerPC ELF output (-O elf32-powerpc) of
 * the objcopy command.
 *
 * Open Firmware on 64-bit PowerPC Macs reads only ELF32 containers, so the
 * 64-bit kernel executable is wrapped in a 32-bit big-endian PowerPC ELF
 * container with its section contents, section order, and segment alignments
 * preserved and its symbol table narrowed to Elf32_Sym.
 */

#include "userland/base/objcopy/objcopy.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ELF32_HEADER_SIZE 52U
#define ELF64_HEADER_SIZE 64U
#define ELF32_PHDR_SIZE 32U
#define ELF64_PHDR_SIZE 56U
#define ELF32_SHDR_SIZE 40U
#define ELF64_SHDR_SIZE 64U
#define ELF32_SYM_SIZE 16U
#define ELF64_SYM_SIZE 24U

#define ELF32_ALIGN_LIMIT ((uint64_t)1 << 30)

/*
 * Planned layout of one ELF32 output image converted from an ELF64 input.
 *
 * Holds the per-section output offsets, sizes, alignments, and whether each
 * section keeps its input file offset or is placed after the loaded part.
 */
struct elf32_plan {
	uint64_t *offsets;
	uint64_t *sizes;
	uint64_t *aligns;
	uint64_t *entsizes;
	uint64_t *ph_offsets;
	uint64_t *ph_filesz;
	uint64_t *ph_memsz;
	unsigned char *moves;
	uint64_t shoff;
	uint64_t total;
};

static void elf32_refuse(const struct objcopy_options *options, const char *format, ...);
static int elf32_fits32(uint64_t value);
static void elf32_put16(unsigned char *out, uint16_t value);
static void elf32_put32(unsigned char *out, uint32_t value);
static int elf32_validate_input(const struct elf_file *file, const struct objcopy_options *options);
static int elf32_validate_symtab(const struct elf_file *file, size_t section_index, const struct objcopy_options *options);
static int elf32_plan_layout(const struct elf_file *file, struct elf32_plan *plan, const struct objcopy_options *options);
static void elf32_free_plan(struct elf32_plan *plan);
static void elf32_write_ehdr(const struct elf_file *file, const struct elf32_plan *plan, unsigned char *image);
static void elf32_write_phdrs(const struct elf_file *file, const struct elf32_plan *plan, unsigned char *image);
static void elf32_write_shdrs(const struct elf_file *file, const struct elf32_plan *plan, unsigned char *image);
static void elf32_write_symtab(const struct elf_file *file, size_t section_index, unsigned char *dest);

/*
 * Converts a big-endian 64-bit PowerPC ELF executable into a 32-bit
 * big-endian PowerPC ELF executable.
 *
 * On success *out is a new malloc'd image of *out_size bytes.
 */
int
objcopy_write_elf32(
	const struct elf_file *file,
	const struct objcopy_options *options,
	unsigned char **out,
	size_t *out_size)
{
	struct elf32_plan plan;
	unsigned char *image;
	size_t index;
	uint64_t hdr_end;
	uint64_t input_hdr_end;
	uint64_t copy_start;
	uint64_t copy_len;
	int error;

	/* Validates input architecture, headers, section types, and 32-bit value ranges. */
	error = elf32_validate_input(file, options);
	if (error != 0)
		return error;

	/* Computes the file offsets and sizes of segments, sections, and tables. */
	memset(&plan, 0, sizeof(plan));
	error = elf32_plan_layout(file, &plan, options);
	if (error != 0) {
		elf32_free_plan(&plan);
		return error;
	}

	/* Allocates the zero-filled output buffer. */
	image = calloc(1, (size_t)plan.total + 1U);
	if (image == NULL) {
		elf32_free_plan(&plan);
		return ENOMEM;
	}

	/* Copies the non-NOBITS segment ranges that keep their input placement. */
	hdr_end = ELF32_HEADER_SIZE + (uint64_t)file->segment_count * ELF32_PHDR_SIZE;
	input_hdr_end = ELF64_HEADER_SIZE + (uint64_t)file->segment_count * ELF64_PHDR_SIZE;
	for (index = 0;
	     index < file->segment_count;
	     index++) {
		if (file->segments[index].type == ELF_FILE_PT_NULL ||
		    file->segments[index].type == ELF_FILE_PT_PHDR)
			continue;
		if (plan.ph_filesz[index] == 0)
			continue;

		/* Avoids copying the ELF64 header bytes over the ELF32 header area. */
		copy_start = 0;
		if (plan.ph_offsets[index] == 0) {
			if (file->segments[index].filesz <= input_hdr_end)
				continue;
			copy_start = input_hdr_end;
		}
		if (plan.ph_offsets[index] + copy_start < hdr_end)
			copy_start = hdr_end - plan.ph_offsets[index];
		if (copy_start >= file->segments[index].filesz)
			continue;
		copy_len = file->segments[index].filesz - copy_start;
		memcpy(image + (size_t)(plan.ph_offsets[index] + copy_start),
		       file->data + (size_t)(file->segments[index].offset + copy_start),
		       (size_t)copy_len);
	}

	/* Copies or converts every section's contents into its planned output offset. */
	for (index = 1;
	     index < file->section_count;
	     index++) {
		if (file->sections[index].type == ELF_FILE_SHT_NOBITS ||
		    file->sections[index].type == ELF_FILE_SHT_NULL)
			continue;
		if (plan.sizes[index] == 0)
			continue;
		if (file->sections[index].type == ELF_FILE_SHT_SYMTAB) {
			elf32_write_symtab(file,
					   index,
					   image + (size_t)plan.offsets[index]);
			continue;
		}
		memcpy(image + (size_t)plan.offsets[index],
		       file->data + (size_t)file->sections[index].offset,
		       (size_t)plan.sizes[index]);
	}

	/* Writes the 32-bit ELF header, program headers, and section headers. */
	elf32_write_ehdr(file, &plan, image);
	elf32_write_phdrs(file, &plan, image);
	elf32_write_shdrs(file, &plan, image);

	/* Publishes the completed image and releases temporary plan arrays. */
	*out = image;
	*out_size = (size_t)plan.total;
	elf32_free_plan(&plan);

	return 0;
}

/* Stores a formatted refusal reason into options->message when available. */
static void
elf32_refuse(
	const struct objcopy_options *options,
	const char *format,
	...)
{
	va_list args;

	if (options == NULL || options->message == NULL || options->message_size == 0)
		return;

	va_start(args, format);
	vsnprintf(options->message, options->message_size, format, args);
	va_end(args);
}

/* Tells whether a 64-bit unsigned value fits in 32 bits. */
static int
elf32_fits32(
	uint64_t value)
{
	if (value > 0xffffffffULL)
		return 0;

	return 1;
}

/* Writes a 16-bit big-endian value. */
static void
elf32_put16(
	unsigned char *out,
	uint16_t value)
{
	out[0] = (unsigned char)((value >> 8) & 0xffU);
	out[1] = (unsigned char)(value & 0xffU);
}

/* Writes a 32-bit big-endian value. */
static void
elf32_put32(
	unsigned char *out,
	uint32_t value)
{
	out[0] = (unsigned char)((value >> 24) & 0xffU);
	out[1] = (unsigned char)((value >> 16) & 0xffU);
	out[2] = (unsigned char)((value >> 8) & 0xffU);
	out[3] = (unsigned char)(value & 0xffU);
}

/* Validates the input ELF64 file for conversion to elf32-powerpc. */
static int
elf32_validate_input(
	const struct elf_file *file,
	const struct objcopy_options *options)
{
	const struct elf_file_section *section;
	const struct elf_file_segment *segment;
	size_t index;
	int error;

	/* Requires a big-endian 64-bit PowerPC executable. */
	if (!file->is64 ||
	    !file->big_endian ||
	    file->header.machine != ELF_FILE_EM_PPC64 ||
	    file->header.type != ELF_FILE_ET_EXEC) {
		elf32_refuse(options, "-O elf32-powerpc needs a big-endian PowerPC64 executable");
		return EINVAL;
	}

	/* Refuses malformed ELF64 header sizes or counts exceeding ELF32 limits. */
	if (file->header.ehsize != ELF64_HEADER_SIZE) {
		elf32_refuse(options, "unexpected ELF64 header size");
		return EINVAL;
	}
	if (file->segment_count > 0 && file->header.phentsize != ELF64_PHDR_SIZE) {
		elf32_refuse(options, "unexpected ELF64 program header entry size");
		return EINVAL;
	}
	if (file->section_count > 0 && file->header.shentsize != ELF64_SHDR_SIZE) {
		elf32_refuse(options, "unexpected ELF64 section header entry size");
		return EINVAL;
	}
	if (file->section_count > 65535U || file->segment_count > 65535U ||
	    file->section_count >= ELF_FILE_SHN_LORESERVE ||
	    file->segment_count >= ELF_FILE_PN_XNUM) {
		elf32_refuse(options, "header count exceeds ELF32 limit");
		return EINVAL;
	}
	if (file->section_count > 0 &&
	    (file->header.shstrndx >= file->section_count ||
	     file->header.shstrndx >= ELF_FILE_SHN_LORESERVE)) {
		elf32_refuse(options, "invalid section name string table index");
		return EINVAL;
	}

	/* Checks the entry point and program header offset fit in 32 bits. */
	if (!elf32_fits32(file->header.entry) || !elf32_fits32(file->header.phoff)) {
		elf32_refuse(options, "value does not fit in ELF32");
		return EINVAL;
	}

	/* Checks every segment's fields fit in 32 bits and its alignment is sane. */
	for (index = 0;
	     index < file->segment_count;
	     index++) {
		segment = &file->segments[index];
		if (!elf32_fits32(segment->offset) ||
		    !elf32_fits32(segment->vaddr) ||
		    !elf32_fits32(segment->paddr) ||
		    !elf32_fits32(segment->filesz) ||
		    !elf32_fits32(segment->memsz) ||
		    !elf32_fits32(segment->align)) {
			elf32_refuse(options, "value does not fit in ELF32");
			return EINVAL;
		}
		if (segment->align > ELF32_ALIGN_LIMIT) {
			elf32_refuse(options, "segment alignment is too large");
			return EINVAL;
		}
	}

	/* Checks every section for unsupported types, malformed entry sizes, and 32-bit overflow. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];
		if (section->type == ELF_FILE_SHT_REL ||
		    section->type == ELF_FILE_SHT_RELA ||
		    section->type == ELF_FILE_SHT_DYNAMIC) {
			elf32_refuse(options, "relocation and dynamic sections are not supported in elf32-powerpc");
			return EINVAL;
		}
		if (!elf32_fits32(section->flags) ||
		    !elf32_fits32(section->addr) ||
		    !elf32_fits32(section->offset) ||
		    !elf32_fits32(section->size) ||
		    !elf32_fits32(section->addralign) ||
		    !elf32_fits32(section->entsize)) {
			elf32_refuse(options, "value does not fit in ELF32");
			return EINVAL;
		}
		if (section->addralign > ELF32_ALIGN_LIMIT) {
			elf32_refuse(options, "section alignment is too large");
			return EINVAL;
		}
		if (section->type == ELF_FILE_SHT_SYMTAB) {
			error = elf32_validate_symtab(file, index, options);
			if (error != 0)
				return error;
		}
		if (section->type == ELF_FILE_SHT_SYMTAB_SHNDX &&
		    section->entsize != 4U) {
			elf32_refuse(options, "unexpected SHT_SYMTAB_SHNDX entry size");
			return EINVAL;
		}
	}

	return 0;
}

/* Validates an ELF64 SHT_SYMTAB section and verifies every symbol fits ELF32. */
static int
elf32_validate_symtab(
	const struct elf_file *file,
	size_t section_index,
	const struct objcopy_options *options)
{
	const struct elf_file_section *section;
	struct elf_file_symbol sym;
	size_t count;
	size_t index;
	int error;

	/* Enforces the exact ELF64 symbol entry size. */
	section = &file->sections[section_index];
	if (section->entsize != ELF64_SYM_SIZE || (section->size % ELF64_SYM_SIZE) != 0) {
		elf32_refuse(options, "unexpected ELF64 symbol entry size");
		return EINVAL;
	}

	/* Checks every symbol's value and size fit in 32 bits. */
	count = (size_t)(section->size / ELF64_SYM_SIZE);
	for (index = 0;
	     index < count;
	     index++) {
		error = elf_file_symbol(file, section_index, index, &sym);
		if (error != 0) {
			elf32_refuse(options, "corrupt symbol table entry");
			return EINVAL;
		}
		if (!elf32_fits32(sym.value) || !elf32_fits32(sym.size)) {
			elf32_refuse(options, "value does not fit in ELF32");
			return EINVAL;
		}
		if (sym.shndx >= ELF_FILE_SHN_LORESERVE &&
		    sym.shndx != ELF_FILE_SHN_ABS &&
		    sym.shndx != ELF_FILE_SHN_COMMON) {
			elf32_refuse(options, "unsupported symbol section index for ELF32");
			return EINVAL;
		}
	}

	return 0;
}

/* Computes output offsets and sizes while keeping segment alignment and section order. */
static int
elf32_plan_layout(
	const struct elf_file *file,
	struct elf32_plan *plan,
	const struct objcopy_options *options)
{
	const struct elf_file_section *section;
	const struct elf_file_segment *segment;
	uint64_t hdr_end;
	uint64_t input_hdr_end;
	uint64_t fixed_end;
	uint64_t running;
	uint64_t end;
	uint64_t align;
	uint64_t size;
	uint64_t min_alloc;
	uint64_t max_palign;
	uint64_t shift;
	size_t index;

	/* Allocates planning arrays sized for the input's sections and segments. */
	if (file->section_count > 0) {
		plan->offsets = calloc(file->section_count, sizeof(*plan->offsets));
		plan->sizes = calloc(file->section_count, sizeof(*plan->sizes));
		plan->aligns = calloc(file->section_count, sizeof(*plan->aligns));
		plan->entsizes = calloc(file->section_count, sizeof(*plan->entsizes));
		plan->moves = calloc(file->section_count, sizeof(*plan->moves));
		if (plan->offsets == NULL ||
		    plan->sizes == NULL ||
		    plan->aligns == NULL ||
		    plan->entsizes == NULL ||
		    plan->moves == NULL)
			return ENOMEM;
	}
	if (file->segment_count > 0) {
		plan->ph_offsets = calloc(file->segment_count, sizeof(*plan->ph_offsets));
		plan->ph_filesz = calloc(file->segment_count, sizeof(*plan->ph_filesz));
		plan->ph_memsz = calloc(file->segment_count, sizeof(*plan->ph_memsz));
		if (plan->ph_offsets == NULL ||
		    plan->ph_filesz == NULL ||
		    plan->ph_memsz == NULL)
			return ENOMEM;
	}

	hdr_end = ELF32_HEADER_SIZE + (uint64_t)file->segment_count * ELF32_PHDR_SIZE;
	input_hdr_end = ELF64_HEADER_SIZE + (uint64_t)file->segment_count * ELF64_PHDR_SIZE;

	/* Initializes segment sizes and checks if any loaded content starts before the ELF32 headers end. */
	min_alloc = UINT64_MAX;
	max_palign = 1;
	for (index = 0;
	     index < file->segment_count;
	     index++) {
		segment = &file->segments[index];
		plan->ph_offsets[index] = segment->offset;
		plan->ph_filesz[index] = segment->filesz;
		plan->ph_memsz[index] = segment->memsz;

		if (segment->type == ELF_FILE_PT_PHDR) {
			plan->ph_offsets[index] = ELF32_HEADER_SIZE;
			plan->ph_filesz[index] = (uint64_t)file->segment_count * ELF32_PHDR_SIZE;
			plan->ph_memsz[index] = plan->ph_filesz[index];
			continue;
		}
		if (segment->type == ELF_FILE_PT_NULL)
			continue;
		if (segment->align > max_palign)
			max_palign = segment->align;
		if (segment->offset == 0 && segment->filesz <= input_hdr_end) {
			/* A header-only segment shrinks with the ELF32 header and phdrs. */
			plan->ph_filesz[index] = hdr_end;
			if (segment->memsz == segment->filesz)
				plan->ph_memsz[index] = hdr_end;
			continue;
		}
		if (segment->filesz > 0 && segment->offset > 0 && segment->offset < min_alloc)
			min_alloc = segment->offset;
	}

	for (index = 1;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];
		if ((section->flags & ELF_FILE_SHF_ALLOC) != 0 &&
		    section->type != ELF_FILE_SHT_NOBITS &&
		    section->offset < min_alloc)
			min_alloc = section->offset;
	}

	/* Shifts loaded offsets by a multiple of p_align only if input data collided with ELF32 header space. */
	shift = 0;
	if (min_alloc < hdr_end) {
		shift = hdr_end - min_alloc;
		if (max_palign > 1)
			shift = (shift + max_palign - 1U) / max_palign * max_palign;
		for (index = 0;
		     index < file->segment_count;
		     index++) {
			segment = &file->segments[index];
			if (segment->type == ELF_FILE_PT_NULL || segment->type == ELF_FILE_PT_PHDR)
				continue;
			if (segment->offset == 0 && segment->filesz <= input_hdr_end)
				continue;
			if (segment->offset == 0 && segment->filesz > input_hdr_end) {
				elf32_refuse(options, "segment overlaps ELF32 headers");
				return EINVAL;
			}
			plan->ph_offsets[index] += shift;
			if (!elf32_fits32(plan->ph_offsets[index])) {
				elf32_refuse(options, "value does not fit in ELF32");
				return EINVAL;
			}
		}
	}

	/* Finds the end of the fixed loaded part of the file. */
	fixed_end = hdr_end;
	for (index = 0;
	     index < file->segment_count;
	     index++) {
		segment = &file->segments[index];
		if (segment->type == ELF_FILE_PT_NULL)
			continue;
		end = plan->ph_offsets[index] + plan->ph_filesz[index];
		if (end > fixed_end)
			fixed_end = end;
	}

	for (index = 1;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];
		if ((section->flags & ELF_FILE_SHF_ALLOC) == 0 ||
		    section->type == ELF_FILE_SHT_NOBITS)
			continue;
		end = section->offset + shift + section->size;
		if (end > fixed_end)
			fixed_end = end;
	}

	/* Computes each section's ELF32 size, entsize, alignment, and output offset. */
	running = fixed_end;
	for (index = 1;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];
		plan->sizes[index] = section->size;
		plan->aligns[index] = section->addralign;
		plan->entsizes[index] = section->entsize;

		if (section->type == ELF_FILE_SHT_SYMTAB) {
			plan->sizes[index] = (section->size / ELF64_SYM_SIZE) * ELF32_SYM_SIZE;
			plan->entsizes[index] = ELF32_SYM_SIZE;
			if (plan->aligns[index] > 4U)
				plan->aligns[index] = 4U;
		}

		if (section->type == ELF_FILE_SHT_NOBITS) {
			plan->offsets[index] = section->offset + shift;
			if (!elf32_fits32(plan->offsets[index])) {
				elf32_refuse(options, "value does not fit in ELF32");
				return EINVAL;
			}
			continue;
		}

		/* Keeps allocated sections and untouched sections inside the fixed region in place. */
		size = plan->sizes[index];
		if ((section->flags & ELF_FILE_SHF_ALLOC) != 0) {
			plan->offsets[index] = section->offset + shift;
			if (!elf32_fits32(plan->offsets[index])) {
				elf32_refuse(options, "value does not fit in ELF32");
				return EINVAL;
			}
			continue;
		}
		end = section->offset + section->size;
		if (size == section->size && section->offset >= hdr_end && end <= fixed_end && size != 0) {
			plan->offsets[index] = section->offset;
			continue;
		}

		/* Places resized or trailing non-allocated sections after the fixed region. */
		align = plan->aligns[index];
		if (align > 1U && size != 0)
			running = (running + align - 1U) / align * align;
		plan->moves[index] = 1;
		plan->offsets[index] = running;
		running += size;
		if (!elf32_fits32(running) || running >= (uint64_t)SIZE_MAX) {
			elf32_refuse(options, "value does not fit in ELF32");
			return EINVAL;
		}
	}

	/* Places the ELF32 section header table at the end, 4-byte aligned. */
	if (file->section_count == 0) {
		plan->shoff = 0;
		plan->total = running;
	} else {
		plan->shoff = (running + 3U) / 4U * 4U;
		plan->total = plan->shoff + (uint64_t)file->section_count * ELF32_SHDR_SIZE;
	}
	if (!elf32_fits32(plan->total) || plan->total >= (uint64_t)SIZE_MAX) {
		elf32_refuse(options, "value does not fit in ELF32");
		return EINVAL;
	}

	return 0;
}

/* Frees arrays owned by plan. */
static void
elf32_free_plan(
	struct elf32_plan *plan)
{
	free(plan->offsets);
	free(plan->sizes);
	free(plan->aligns);
	free(plan->entsizes);
	free(plan->ph_offsets);
	free(plan->ph_filesz);
	free(plan->ph_memsz);
	free(plan->moves);
}

/* Writes the 52-byte big-endian ELF32 header. */
static void
elf32_write_ehdr(
	const struct elf_file *file,
	const struct elf32_plan *plan,
	unsigned char *image)
{
	uint32_t phoff;

	phoff = 0;
	if (file->segment_count > 0)
		phoff = ELF32_HEADER_SIZE;

	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = ELF_FILE_CLASS32;
	image[5] = ELF_FILE_DATA2MSB;
	image[6] = 1;
	image[7] = file->header.osabi;
	image[8] = file->header.abiversion;

	elf32_put16(image + 16, ELF_FILE_ET_EXEC);
	elf32_put16(image + 18, ELF_FILE_EM_PPC);
	elf32_put32(image + 20, 1U);
	elf32_put32(image + 24, (uint32_t)file->header.entry);
	elf32_put32(image + 28, phoff);
	elf32_put32(image + 32, (uint32_t)plan->shoff);
	elf32_put32(image + 36, 0U);
	elf32_put16(image + 40, ELF32_HEADER_SIZE);
	elf32_put16(image + 42, file->segment_count > 0 ? ELF32_PHDR_SIZE : 0U);
	elf32_put16(image + 44, (uint16_t)file->segment_count);
	elf32_put16(image + 46, ELF32_SHDR_SIZE);
	elf32_put16(image + 48, (uint16_t)file->section_count);
	elf32_put16(image + 50, file->header.shstrndx);
}

/* Writes the 32-byte big-endian program headers. */
static void
elf32_write_phdrs(
	const struct elf_file *file,
	const struct elf32_plan *plan,
	unsigned char *image)
{
	const struct elf_file_segment *segment;
	unsigned char *entry;
	size_t index;

	for (index = 0;
	     index < file->segment_count;
	     index++) {
		segment = &file->segments[index];
		entry = image + ELF32_HEADER_SIZE + index * ELF32_PHDR_SIZE;
		elf32_put32(entry + 0, segment->type);
		elf32_put32(entry + 4, (uint32_t)plan->ph_offsets[index]);
		elf32_put32(entry + 8, (uint32_t)segment->vaddr);
		elf32_put32(entry + 12, (uint32_t)segment->paddr);
		elf32_put32(entry + 16, (uint32_t)plan->ph_filesz[index]);
		elf32_put32(entry + 20, (uint32_t)plan->ph_memsz[index]);
		elf32_put32(entry + 24, segment->flags);
		elf32_put32(entry + 28, (uint32_t)segment->align);
	}
}

/* Writes the 40-byte big-endian section headers. */
static void
elf32_write_shdrs(
	const struct elf_file *file,
	const struct elf32_plan *plan,
	unsigned char *image)
{
	const struct elf_file_section *section;
	unsigned char *entry;
	size_t index;

	for (index = 0;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];
		entry = image + (size_t)plan->shoff + index * ELF32_SHDR_SIZE;
		elf32_put32(entry + 0, section->name);
		elf32_put32(entry + 4, section->type);
		elf32_put32(entry + 8, (uint32_t)section->flags);
		elf32_put32(entry + 12, (uint32_t)section->addr);
		elf32_put32(entry + 16, (uint32_t)plan->offsets[index]);
		elf32_put32(entry + 20, (uint32_t)plan->sizes[index]);
		elf32_put32(entry + 24, section->link);
		elf32_put32(entry + 28, section->info);
		elf32_put32(entry + 32, (uint32_t)plan->aligns[index]);
		elf32_put32(entry + 36, (uint32_t)plan->entsizes[index]);
	}
}

/* Converts an ELF64 SHT_SYMTAB section into ELF32 SHT_SYMTAB entries. */
static void
elf32_write_symtab(
	const struct elf_file *file,
	size_t section_index,
	unsigned char *dest)
{
	const struct elf_file_section *section;
	const unsigned char *src;
	unsigned char *dst;
	struct elf_file_symbol sym;
	size_t count;
	size_t index;
	unsigned char info;
	unsigned char other;

	section = &file->sections[section_index];
	count = (size_t)(section->size / ELF64_SYM_SIZE);
	for (index = 0;
	     index < count;
	     index++) {
		src = file->data + (size_t)section->offset + index * ELF64_SYM_SIZE;
		dst = dest + index * ELF32_SYM_SIZE;
		elf_file_symbol(file, section_index, index, &sym);
		info = src[4];
		other = src[5];

		elf32_put32(dst + 0, sym.name);
		elf32_put32(dst + 4, (uint32_t)sym.value);
		elf32_put32(dst + 8, (uint32_t)sym.size);
		dst[12] = info;
		dst[13] = other;
		elf32_put16(dst + 14, (uint16_t)sym.shndx);
	}
}
