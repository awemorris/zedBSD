/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writing of the command line and the ramdisk's range into the places a
 * device tree already holds for them.
 */

#ifndef KERN_BOOTLOADER_MP1_FDT_FILL_H
#define KERN_BOOTLOADER_MP1_FDT_FILL_H

#include <stddef.h>
#include <stdint.h>

/* The results of mp1_fdt_fill(). */
#define MP1_FDT_OK			0
#define MP1_FDT_FAILED			(-1)

/*
 * What goes into the tree: the command line, without its end mark counted in
 * command_line_bytes, and the ramdisk's first address and the address after
 * its last byte, which are written as zero when there is no ramdisk.
 */
struct mp1_fdt_values {
	const char *command_line;
	uint32_t command_line_bytes;
	uint32_t has_ramdisk;
	uint64_t ramdisk_start;
	uint64_t ramdisk_end;
};

/*
 * Why a tree was not filled.  counted says that length, the bytes a property
 * has, and needed, the bytes it must have, are part of the reason.
 */
struct mp1_fdt_error {
	const char *how;
	uint32_t counted;
	uint32_t length;
	uint32_t needed;
};

/*
 * Checks the tree of at most bytes bytes and writes values into its /chosen
 * node; only the values of the three properties change.  The written tree is
 * checked to its end: a tree refused there has been written to, and one
 * refused earlier is unchanged.
 */
int mp1_fdt_fill(uint8_t *tree, size_t bytes, const struct mp1_fdt_values *values, struct mp1_fdt_error *error);

#endif
