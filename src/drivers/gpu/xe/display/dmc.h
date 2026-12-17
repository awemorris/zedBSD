/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display's DMC firmware (dmc.c).
 *
 * The DMC is the display engine's own microcontroller: it saves and
 * restores the display around the DC states, and each pipe has one more
 * for the pipe's events.  A firmware file is a package: a signature
 * header, a list of entries (which DMC and which display stepping each
 * program is for), and the programs, each with its own header naming
 * where the program goes and the registers to write after it.  The parse
 * picks each DMC's entry for the stepping and copies its program into the
 * owner's storage, so it outlives the file.  The load writes the programs
 * and their registers with every event handler off first; the pipe DMCs'
 * handlers stay off (the driver uses none of their events).
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_DMC_H
#define DRIVERS_GPU_XE_DISPLAY_DMC_H

#include <stddef.h>
#include <stdint.h>

struct xe_de;

/* The DMCs: the main one, then the pipe DMCs of pipes A to D. */
#define XE_DMC_MAIN			0U
#define XE_DMC_PIPE(pipe)		(1U + (pipe))
#define XE_DMC_COUNT			5U

/* The most registers a program's header may name. */
#define XE_DMC_MAX_REGISTERS		20U

/*
 * Why a DMC's program was not taken: its entry's offset is past the
 * file, the file ends inside its header or program, its header version
 * or length is unknown, it names no register or too many, or one outside
 * the DMC's range, the program is empty, larger than the display takes
 * or goes outside its DMC's program range, or the owner's storage is full.
 */
#define XE_DMC_TAKEN			0
#define XE_DMC_BEYOND			1
#define XE_DMC_TRUNCATED		2
#define XE_DMC_HEADER_VERSION		3
#define XE_DMC_HEADER_LENGTH		4
#define XE_DMC_REGISTER_COUNT		5
#define XE_DMC_OUT_OF_RANGE		6
#define XE_DMC_EMPTY			7
#define XE_DMC_TOO_BIG			8
#define XE_DMC_BAD_START		9
#define XE_DMC_NO_ROOM			10

/*
 * Why a file was refused as a whole: none given, its signature header's
 * length, its package header's version or length.
 */
#define XE_DMC_FILE_OK			0
#define XE_DMC_FILE_NONE		1
#define XE_DMC_FILE_CSS_LENGTH		2
#define XE_DMC_FILE_PACKAGE_VERSION	3
#define XE_DMC_FILE_PACKAGE_LENGTH	4

/*
 * One DMC's program as the parse found it: whether the package had an
 * entry for the stepping and where its header starts (dwords after the
 * package), why it was not taken, the header version, where the program
 * goes and how many dwords it has, the copy in the owner's storage (NULL
 * when not taken), and the registers its header writes after it.
 */
struct xe_dmc_program {
	int chosen;
	uint32_t offset;
	int refused;
	unsigned header_version;
	uint32_t start;
	uint32_t dwords;
	const uint8_t *payload;
	uint32_t registers;
	uint32_t address[XE_DMC_MAX_REGISTERS];
	uint32_t value[XE_DMC_MAX_REGISTERS];
};

/*
 * The owner's storage the programs are copied into: the bytes, their
 * size and how many are used.
 */
struct xe_dmc_store {
	uint8_t *bytes;
	size_t room;
	size_t used;
};

/*
 * A parsed DMC firmware and what its last load wrote: the firmware
 * version (major in the upper half), why the file was refused and the
 * length or version found, the package version and entry count, each
 * DMC's program, and the load's counts (program dwords, header
 * registers, event handler words) with two order-sensitive sums of what
 * was written, the program's first dword read back after the load, and
 * whether the whole load ran.
 */
struct xe_dmc {
	uint32_t version;
	int file_refused;
	uint32_t file_found;
	unsigned package_version;
	unsigned entries;
	struct xe_dmc_program program[XE_DMC_COUNT];
	unsigned program_writes;
	unsigned register_writes;
	unsigned handler_writes;
	uint64_t program_sum;
	uint64_t register_sum;
	uint32_t main_readback;
	int loaded;
};

/* Prepares an empty parse: no program, no version, no load done. */
void
drv_xe_dmc_init(
	struct xe_dmc *dmc);

/*
 * Parses a firmware file for a display of the given revision, copying
 * each chosen program into the storage; max_bytes is the largest program
 * the display version takes.  Returns 0 once the main DMC's program is
 * taken, EINVAL for a file refused as a whole, or ENOENT without a main
 * program.
 */
int
drv_xe_dmc_parse(
	struct xe_dmc *dmc,
	unsigned revision,
	uint32_t max_bytes,
	const uint8_t *data,
	size_t size,
	struct xe_dmc_store *store);

/* Reports nonzero when a DMC's program was taken. */
int
drv_xe_dmc_has(
	const struct xe_dmc *dmc,
	unsigned id);

/*
 * Loads the taken programs into the DMCs; without a main program nothing
 * is written.  loaded tells whether the load ran and the main program's
 * first dword reads back.
 */
void
drv_xe_dmc_load(
	struct xe_dmc *dmc,
	struct xe_de *de);

/*
 * Loads the taken programs into the DMCs again for the display core's
 * power up, as drv_xe_dmc_load() does (the handlers off, the programs,
 * the header registers, the flip queue's select and the debug control),
 * then sets and clears the clock gating workaround bit of the south
 * display clock gate.
 *
 * Preconditions: the display gate and XE_DC_SLEEP are held; power well 1
 * is on.
 *
 * Output: loaded as drv_xe_dmc_load() leaves it.  When the main program's
 * first dword does not read back (loaded 0) the DC states are allowed no
 * more (drv_xe_de_dc_allow(de, 0): the put of XE_DC_SLEEP then enables
 * none) and a line is logged.
 *
 * Returns 0, ENOENT without a main program (nothing written), or EIO when
 * the load did not read back.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (intel_dmc_load_program()) and
 * intel_display_power.c (icl_display_core_init(): the display 20
 * workaround of the south display clock gate).
 */
int
drv_xe_dmc_reload(
	struct xe_dmc *dmc,
	struct xe_de *de);

/* Spells a display revision as a package entry names its stepping (host-tested). */
void
drv_xe_dmc_stepping(
	unsigned revision,
	char *stepping,
	char *substepping);

/* Reports the control word of an event handler that never runs (host-tested). */
uint32_t
drv_xe_dmc_handler_off(void);

#endif /* DRIVERS_GPU_XE_DISPLAY_DMC_H */
