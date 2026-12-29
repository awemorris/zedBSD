/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the parts of the objcopy command that work on ELF files held in
 * memory: the flat binary image, the rewritten ELF file and the PE32+ file of
 * a UEFI application.
 *
 * The three parts read a file opened by elf_file_open and never change it.  They
 * return 0, EINVAL when the file or the options cannot be honoured, or
 * ENOMEM; on EINVAL the options' message buffer, when it is given, holds a
 * sentence that names what was refused.
 */

#ifndef USERLAND_BASE_OBJCOPY_OBJCOPY_H
#define USERLAND_BASE_OBJCOPY_OBJCOPY_H

#include "userland/base/common/elf_file.h"

#include <stddef.h>

/*
 * A list of section names given on the command line.
 *
 * The strings belong to the caller and stay valid for the life of the
 * options that hold the list.
 */
struct objcopy_names {
	const char **names;
	size_t count;
};

/*
 * The symbol renames given on the command line: old_names[i] becomes
 * new_names[i].
 *
 * The strings belong to the caller.  No old name appears twice.
 */
struct objcopy_renames {
	const char **old_names;
	const char **new_names;
	size_t count;
};

/*
 * What one run of objcopy was asked to do.
 *
 * message, when not NULL, is a caller's buffer of message_size bytes that an
 * EINVAL answer fills with a one-line reason.
 */
struct objcopy_options {
	const char *output_format;	/* NULL (same as input) or "binary" or "efi-app-x86_64", "efi-app-aarch64", "efi-app-riscv64" */
	struct objcopy_names only;	/* sections to keep, none given means all */
	struct objcopy_names remove;	/* sections to remove */
	struct objcopy_renames renames;	/* symbols to rename */
	int strip_all;			/* remove what is not needed to run or link */
	int strip_debug;		/* remove the debugging sections */
	int no_base_relocations;	/* a UEFI application gets no base relocation table */
	char *message;
	size_t message_size;
};

/*
 * Makes the flat binary image of an ELF file.
 *
 * On success *out is a new malloc'd image of *out_size bytes: the sections
 * that occupy memory and have contents, placed at their load addresses
 * relative to the lowest one, with zero bytes between them.  The image is
 * empty (and *out is still a valid pointer) when no section qualifies.
 */
int objcopy_write_binary(const struct elf_file *file, const struct objcopy_options *options, unsigned char **out, size_t *out_size);

/*
 * Makes a new ELF file from an ELF file with the requested sections removed
 * and symbols renamed.
 *
 * On success *out is a new malloc'd image of *out_size bytes.
 */
int objcopy_rewrite_elf(const struct elf_file *file, const struct objcopy_options *options, unsigned char **out, size_t *out_size);

/*
 * Makes the PE32+ file of a UEFI application from a position-independent ELF
 * file.
 *
 * The output format of the options names the machine.  Each loadable segment
 * becomes one section; the relative relocations of the ELF file become the
 * base relocation table unless the options ask for none.  On success *out is
 * a new malloc'd file of *out_size bytes.
 */
int objcopy_write_efi(const struct elf_file *file, const struct objcopy_options *options, unsigned char **out, size_t *out_size);

/*
 * Converts a big-endian 64-bit PowerPC ELF executable into a 32-bit
 * big-endian PowerPC ELF executable container.
 *
 * On success *out is a new malloc'd file of *out_size bytes.
 */
int objcopy_write_elf32(const struct elf_file *file, const struct objcopy_options *options, unsigned char **out, size_t *out_size);

#endif
