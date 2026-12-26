/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writing of the command line, the ramdisk's range and the SoC's clock
 * rates into the places a device tree already holds for them.
 */

#ifndef KERN_BOOTLOADER_MP1_FDT_FILL_H
#define KERN_BOOTLOADER_MP1_FDT_FILL_H

#include <stddef.h>
#include <stdint.h>

#include "mp1.h"

/* The results of mp1_fdt_fill(). */
#define MP1_FDT_OK			0
#define MP1_FDT_FAILED			(-1)

/*
 * What goes into the tree: the command line, without its end mark counted in
 * command_line_bytes, the ramdisk's first address and the address after its
 * last byte, which are written as zero when there is no ramdisk, and the CPU
 * and peripheral clock rates in hertz as the SoC reports them.  A rate
 * outside MP1_CLOCK_HZ_MIN to MP1_CLOCK_HZ_MAX is not believed, and the
 * tree's own stays.
 */
struct mp1_fdt_values {
	const char *command_line;
	uint32_t command_line_bytes;
	uint32_t has_ramdisk;
	uint64_t ramdisk_start;
	uint64_t ramdisk_end;
	uint32_t cpu_hz;
	uint32_t peripheral_hz;
};

/*
 * What became of a clock rate: the tree said it already, it was written over
 * the tree's, or it is not believed and the tree's values stay.
 */
enum mp1_fdt_rate {
	MP1_FDT_RATE_SAME = 0,
	MP1_FDT_RATE_WRITTEN,
	MP1_FDT_RATE_IGNORED
};

/* What became of the two clock rates. */
struct mp1_fdt_rates {
	enum mp1_fdt_rate cpu;
	enum mp1_fdt_rate peripheral;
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
 * Checks the tree of at most bytes bytes and writes values into it: the
 * command line and the ramdisk's range into /chosen, the CPU clock rate into
 * /cpus/timebase-frequency and every cpu node's clock-frequency, and the
 * peripheral one into the clock-frequency of /clock-periph and, if it has
 * one, of the serial port.  Only the values of those properties change.
 *
 * A tree refused before the first write is unchanged.  One refused later has
 * been written to: the written tree is checked to its end, and where a damaged
 * tree's strings block lies over a written value, the walk that writes the cpu
 * nodes can fail before that.  rates says, on success, what became of each
 * clock rate.
 */
int mp1_fdt_fill(uint8_t *tree, size_t bytes, const struct mp1_fdt_values *values, struct mp1_fdt_rates *rates, struct mp1_fdt_error *error);

#endif
