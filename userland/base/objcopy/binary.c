/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the flat binary output of the zedBSD objcopy command.
 *
 * The image is what a loader that knows no ELF would copy into memory: every
 * section that occupies memory and has contents, laid out by load address.
 */

#include "userland/base/objcopy/objcopy.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The largest image the command makes, 1 GiB.  A flat image is allocated
 * whole, so a file whose sections are far apart is refused instead of
 * exhausting memory.
 */
#define BINARY_IMAGE_LIMIT ((uint64_t)1 << 30)

static int binary_name_listed(const struct objcopy_names *list, const char *name);
static int binary_selected(const struct elf_file *file, const struct objcopy_options *options, size_t index);
static void binary_refuse(const struct objcopy_options *options, const char *text);

/*
 * Makes the flat binary image of an ELF file.
 *
 * The sections taken are those with SHF_ALLOC that are not SHT_NOBITS and
 * have a size, limited to the names of the options' only list when it has
 * any, and without the names of the remove list.  Each goes to its load
 * address; byte 0 of the image is the lowest of those addresses.
 */
int
objcopy_write_binary(
	const struct elf_file *file,
	const struct objcopy_options *options,
	unsigned char **out,
	size_t *out_size)
{
	uint64_t lowest;
	uint64_t highest;
	uint64_t address;
	uint64_t end;
	uint64_t span;
	size_t index;
	size_t taken;
	unsigned char *image;

	/* Finds the lowest and the highest address the chosen sections cover. */
	lowest = 0;
	highest = 0;
	taken = 0;
	for (index = 0;
	     index < file->section_count;
	     index++) {
		/* Skips a section that has no place in the image. */
		if (!binary_selected(file, options, index))
			continue;

		/* The load address of the section and the end of its bytes. */
		address = elf_file_section_load_address(file, index);
		end = address + file->sections[index].size;

		/* Refuses a section whose end wraps around the address space. */
		if (end < address) {
			binary_refuse(options, "section load address range overflows");
			return EINVAL;
		}

		/* Widens the covered range. */
		if (taken == 0 || address < lowest)
			lowest = address;
		if (taken == 0 || end > highest)
			highest = end;
		taken++;
	}

	/* Refuses an image that is too large to allocate. */
	span = 0;
	if (taken != 0)
		span = highest - lowest;
	if (span > BINARY_IMAGE_LIMIT) {
		binary_refuse(options, "binary image would be larger than 1 GiB");
		return EINVAL;
	}

	/* Allocates the image, zeroed so that the gaps are zero bytes. */
	image = calloc(1, (size_t)span + 1U);
	if (image == NULL)
		return ENOMEM;

	/* Copies each chosen section to its place in the image. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		/* Skips a section that has no place in the image. */
		if (!binary_selected(file, options, index))
			continue;

		/* The bytes come from the file, which elf_file_open checked. */
		address = elf_file_section_load_address(file, index);
		memcpy(image + (size_t)(address - lowest),
		       file->data + (size_t)file->sections[index].offset,
		       (size_t)file->sections[index].size);
	}

	/* Hands the image to the caller. */
	*out = image;
	*out_size = (size_t)span;

	/* Succeeded: the image is made. */
	return 0;
}

/* Tells whether a name is in a list of names. */
static int
binary_name_listed(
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

/* Tells whether a section goes into the image. */
static int
binary_selected(
	const struct elf_file *file,
	const struct objcopy_options *options,
	size_t index)
{
	const struct elf_file_section *section;
	const char *name;
	int listed;

	/* Only sections that occupy memory have a load address. */
	section = &file->sections[index];
	if ((section->flags & ELF_FILE_SHF_ALLOC) == 0)
		return 0;

	/* A section with no contents in the file adds nothing to copy. */
	if (section->type == ELF_FILE_SHT_NOBITS)
		return 0;

	/* An empty section adds nothing either. */
	if (section->size == 0)
		return 0;

	/* The only list, when there is one, names every section that stays. */
	name = elf_file_section_name(file, index);
	if (options->only.count != 0) {
		listed = binary_name_listed(&options->only, name);
		if (!listed)
			return 0;
	}

	/* A section on the remove list stays out. */
	listed = binary_name_listed(&options->remove, name);
	if (listed)
		return 0;

	/* The section goes into the image. */
	return 1;
}

/* Copies the reason of a refusal into the caller's message buffer. */
static void
binary_refuse(
	const struct objcopy_options *options,
	const char *text)
{
	/* The caller may not want the reason. */
	if (options->message == NULL || options->message_size == 0)
		return;

	/* Stores the reason, cut to fit. */
	snprintf(options->message, options->message_size, "%s", text);
}
