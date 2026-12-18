/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display's DMC firmware (see dmc.h).
 *
 * The file is read as little-endian bytes at fixed offsets; nothing in it
 * is trusted: every length, count, offset and address is checked against
 * the file's size and the ranges the hardware gives each DMC before a
 * byte of it is copied or written.
 */

#include "dmc.h"
#include "de-regs.h"
#include "power-well.h"
#include "../platform.h"

#include <kern/klog.h>
#include <kern/sched.h>

#include <uapi/errno.h>

/* Marks a parameter the function receives but does not need. */
#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/*
 * The clock gate register whose bits 15 and 14 turn off the clock gating of
 * the DMCs of pipes A and B.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_display_regs.h lines 442 to 445 (GEN9_CLKGATE_DIS_0, MTL_PIPEDMC_GATING_DIS()).
 */
#define XE_DMC_CLOCK_GATE0		0x46530U
#define XE_DMC_CLOCK_GATE0_PIPE_A	0x00008000U
#define XE_DMC_CLOCK_GATE0_PIPE_B	0x00004000U

/*
 * Where the fields of a firmware file are, in bytes: the signature
 * header (its length in dwords, the firmware version, its own size), the
 * package header (its length in dwords, its version, the entry count,
 * its size before the entries) and one entry (its DMC, stepping,
 * substepping and program offset in dwords, its size), and each
 * program's header (shared part: the header length, the header version,
 * the program size in dwords; version 3: where the program goes, the
 * register count, addresses and values, its size; version 1: the
 * register count, addresses and values, its size).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (struct intel_css_header,
 * struct intel_package_header, struct intel_fw_info,
 * struct intel_dmc_header_base, struct intel_dmc_header_v1,
 * struct intel_dmc_header_v3).
 */
#define XE_DMC_CSS_LENGTH		4U
#define XE_DMC_CSS_VERSION		88U
#define XE_DMC_CSS_SIZE			128U
#define XE_DMC_PACKAGE_LENGTH		0U
#define XE_DMC_PACKAGE_VERSION		1U
#define XE_DMC_PACKAGE_ENTRIES		12U
#define XE_DMC_PACKAGE_SIZE		16U
#define XE_DMC_ENTRY_ID			1U
#define XE_DMC_ENTRY_STEPPING		2U
#define XE_DMC_ENTRY_SUBSTEPPING	3U
#define XE_DMC_ENTRY_OFFSET		4U
#define XE_DMC_ENTRY_SIZE		12U
#define XE_DMC_HEADER_LENGTH_AT		4U
#define XE_DMC_HEADER_VERSION_AT	5U
#define XE_DMC_HEADER_DWORDS_AT		12U
#define XE_DMC_HEADER_BASE_SIZE		20U
#define XE_DMC_V3_START			20U
#define XE_DMC_V3_COUNT			92U
#define XE_DMC_V3_ADDRESS		96U
#define XE_DMC_V3_VALUE			176U
#define XE_DMC_V3_SIZE			256U
#define XE_DMC_V1_COUNT			20U
#define XE_DMC_V1_ADDRESS		24U
#define XE_DMC_V1_VALUE			56U
#define XE_DMC_V1_SIZE			128U

/*
 * The most entries a package of each version lists, and the most
 * registers a version 1 header names.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (PACKAGE_MAX_FW_INFO_ENTRIES,
 * PACKAGE_V2_MAX_FW_INFO_ENTRIES, DMC_V1_MAX_MMIO_COUNT).
 */
#define XE_DMC_V1_ENTRIES		20U
#define XE_DMC_V2_ENTRIES		32U
#define XE_DMC_V1_REGISTERS		8U

/*
 * The stepping a package entry names for any stepping, and the steppings
 * a revision spells: four digits to a letter, from A0 up to J3; a later
 * revision is spelt as any stepping.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/xe_step_types.h (STEP_NAME_LIST: A0 to J3) and
 * drivers/gpu/drm/i915/display/intel_display_device.c
 * (probe_gmdid_display(): STEP_A0 plus the GMD_ID's revision).
 */
#define XE_DMC_ANY_STEP			'*'
#define XE_DMC_STEP_DIGITS		4U
#define XE_DMC_STEP_COUNT		40U

static uint32_t xe_dmc_le32(const uint8_t *bytes, size_t offset);
static int xe_dmc_entry_fits(const uint8_t *entry, char stepping, char substepping);
static void xe_dmc_choose(struct xe_dmc *dmc, const uint8_t *entries, unsigned count, unsigned package_version, char stepping, char substepping);
static int xe_dmc_registers_in_range(unsigned id, unsigned header_version, const uint32_t *address, uint32_t count);
static int xe_dmc_start_in_range(unsigned id, unsigned header_version, uint32_t start, size_t bytes);
static void xe_dmc_program(struct xe_dmc *dmc, uint32_t max_bytes, unsigned id, const uint8_t *data, size_t rem, struct xe_dmc_store *store);
static uint32_t xe_dmc_base(unsigned id);
static uint32_t xe_dmc_register_value(const struct xe_dmc *dmc, unsigned id, unsigned index);

/*
 * Prepares an empty parse: no program, no version, no load done.
 */
void
drv_xe_dmc_init(
	struct xe_dmc *dmc)
{
	unsigned id;
	unsigned index;

	/* Nothing found in a file yet. */
	dmc->version = 0U;
	dmc->file_refused = XE_DMC_FILE_OK;
	dmc->file_found = 0U;
	dmc->package_version = 0U;
	dmc->entries = 0U;

	/* No DMC has a program. */
	for (id = 0U; id < XE_DMC_COUNT; id++) {
		dmc->program[id].chosen = 0;
		dmc->program[id].offset = 0U;
		dmc->program[id].refused = XE_DMC_TAKEN;
		dmc->program[id].header_version = 0U;
		dmc->program[id].start = 0U;
		dmc->program[id].dwords = 0U;
		dmc->program[id].payload = NULL;
		dmc->program[id].registers = 0U;
		for (index = 0U; index < XE_DMC_MAX_REGISTERS; index++) {
			dmc->program[id].address[index] = 0U;
			dmc->program[id].value[index] = 0U;
		}
	}

	/* No load done. */
	dmc->program_writes = 0U;
	dmc->register_writes = 0U;
	dmc->handler_writes = 0U;
	dmc->program_sum = 0ULL;
	dmc->register_sum = 0ULL;
	dmc->main_readback = 0U;
	dmc->loaded = 0;
}

/*
 * Parses a firmware file: the signature header (its length must be its
 * own), the package header (version 1 lists only the main DMC, version 2
 * every DMC; its length must cover its room for entries), the entry of
 * each DMC for the stepping (the first that fits), and each chosen
 * program, copied into the owner's storage.  Returns 0 once the main
 * DMC's program is taken, EINVAL for a file refused as a whole
 * (file_refused says why), or ENOENT without a main program (each
 * program's refused says why).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (parse_dmc_fw(),
 * parse_dmc_fw_css(), parse_dmc_fw_package(), dmc_set_fw_offset()).
 */
int
drv_xe_dmc_parse(
	struct xe_dmc *dmc,
	unsigned revision,
	uint32_t max_bytes,
	const uint8_t *data,
	size_t size,
	struct xe_dmc_store *store)
{
	const uint8_t *package;
	uint32_t length;
	size_t package_size;
	size_t done;
	size_t at;
	unsigned most;
	unsigned count;
	unsigned id;
	char stepping;
	char substepping;
	int main_taken;

	/* Starts from an empty parse. */
	drv_xe_dmc_init(dmc);

	/* Refuses a missing file. */
	if (data == NULL || size == 0U) {
		dmc->file_refused = XE_DMC_FILE_NONE;
		return EINVAL;
	}

	/* The signature header must fit. */
	if (size < XE_DMC_CSS_SIZE) {
		dmc->file_refused = XE_DMC_FILE_CSS_LENGTH;
		return EINVAL;
	}

	/* Refuses a header length other than the signature header's. */
	length = xe_dmc_le32(data, XE_DMC_CSS_LENGTH) * 4U;
	if (length != XE_DMC_CSS_SIZE) {
		dmc->file_refused = XE_DMC_FILE_CSS_LENGTH;
		dmc->file_found = length;
		return EINVAL;
	}

	/* The firmware's version. */
	dmc->version = xe_dmc_le32(data, XE_DMC_CSS_VERSION);

	/* The package header must fit. */
	package = data + XE_DMC_CSS_SIZE;
	if (size - XE_DMC_CSS_SIZE < XE_DMC_PACKAGE_SIZE) {
		dmc->file_refused = XE_DMC_FILE_PACKAGE_LENGTH;
		return EINVAL;
	}

	/* The package's version decides how many entries it has room for. */
	dmc->package_version = package[XE_DMC_PACKAGE_VERSION];
	if (dmc->package_version == 1U) {
		most = XE_DMC_V1_ENTRIES;
	} else if (dmc->package_version == 2U) {
		most = XE_DMC_V2_ENTRIES;
	} else {
		dmc->file_refused = XE_DMC_FILE_PACKAGE_VERSION;
		dmc->file_found = dmc->package_version;
		return EINVAL;
	}

	/* The room for the entries must fit. */
	package_size = XE_DMC_PACKAGE_SIZE + (size_t)most * XE_DMC_ENTRY_SIZE;
	if (size - XE_DMC_CSS_SIZE < package_size) {
		dmc->file_refused = XE_DMC_FILE_PACKAGE_LENGTH;
		return EINVAL;
	}

	/* Refuses a package whose own length disagrees. */
	if ((size_t)package[XE_DMC_PACKAGE_LENGTH] * 4U != package_size) {
		dmc->file_refused = XE_DMC_FILE_PACKAGE_LENGTH;
		dmc->file_found = (uint32_t)package[XE_DMC_PACKAGE_LENGTH] * 4U;
		return EINVAL;
	}

	/* Takes at most the entries the version has room for, and chooses each DMC's entry for the stepping. */
	count = xe_dmc_le32(package, XE_DMC_PACKAGE_ENTRIES);
	if (count > most)
		count = most;
	dmc->entries = count;
	drv_xe_dmc_stepping(revision, &stepping, &substepping);
	xe_dmc_choose(dmc, package + XE_DMC_PACKAGE_SIZE, count, dmc->package_version, stepping, substepping);

	/* Parses each chosen program; its offset counts dwords after the two headers. */
	done = XE_DMC_CSS_SIZE + package_size;
	for (id = 0U; id < XE_DMC_COUNT; id++) {
		if (!dmc->program[id].chosen)
			continue;

		/* An offset past the file is refused. */
		at = done + (size_t)dmc->program[id].offset * 4U;
		if (dmc->program[id].offset > (size - done) / 4U || at > size) {
			dmc->program[id].refused = XE_DMC_BEYOND;
			continue;
		}

		/* Takes the program of the DMC. */
		xe_dmc_program(dmc, max_bytes, id, data + at, size - at, store);
	}

	/* The main DMC's program is what a load needs. */
	main_taken = drv_xe_dmc_has(dmc, XE_DMC_MAIN);
	if (!main_taken)
		return ENOENT;

	/* Succeeded: the main program is taken. */
	return 0;
}

/*
 * Reports nonzero when a DMC's program was taken.
 */
int
drv_xe_dmc_has(
	const struct xe_dmc *dmc,
	unsigned id)
{
	/* A DMC the package does not name has none. */
	if (id >= XE_DMC_COUNT)
		return 0;

	/* Only a copied program counts. */
	if (dmc->program[id].payload == NULL)
		return 0;

	/* Succeeded: the program is there. */
	return 1;
}

/*
 * Loads the taken programs into the DMCs.
 *
 * The event handlers of each DMC with a program are turned off first;
 * the programs are written, dword by dword, with preemption off; then
 * each program's registers, a pipe DMC's event handlers written as off.
 * The flip queue's second windows are given their pipes, the DC state
 * debug masks are set, and the main program's first dword is read back.
 * The pipe DMCs of pipes A and B keep their clock gating off on display 14.
 * Without a main program nothing is written.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (intel_dmc_load_program(),
 * dmc_load_program(), disable_all_event_handlers(),
 * disable_event_handler(), dmc_load_mmio(), dmc_mmiodata(),
 * disable_dmc_evt(), assert_dmc_loaded(),
 * gen9_set_dc_state_debugmask()).
 *
 * Procedure referenced: Linux 7.2
 * drivers/gpu/drm/i915/display/intel_dmc.c lines 486 to 503 and 916 to 944
 * (mtl_pipedmc_clock_gating_wa(), pipedmc_clock_gating_wa(),
 * intel_dmc_load_program()).
 */
void
drv_xe_dmc_load(
	struct xe_dmc *dmc,
	struct xe_de *de)
{
	const struct xe_dmc_program *program;
	uint32_t address;
	uint32_t value;
	uint32_t base;
	uint32_t off;
	uint32_t first;
	unsigned id;
	unsigned handler;
	unsigned index;
	int has;

	/* Starts the counts of this load. */
	dmc->program_writes = 0U;
	dmc->register_writes = 0U;
	dmc->handler_writes = 0U;
	dmc->program_sum = 0ULL;
	dmc->register_sum = 0ULL;
	dmc->main_readback = 0U;
	dmc->loaded = 0;

	/* Nothing to load without the main program. */
	has = drv_xe_dmc_has(dmc, XE_DMC_MAIN);
	if (!has)
		return;

	/* Pipes A and B's DMCs keep their clock gating off from the first load on (display 14). */
	if ((drv_xe_de_traits(de) & XE_DISPLAY_PIPEDMC_GATE) != 0U)
		(void)drv_xe_de_rmw(de, XE_DMC_CLOCK_GATE0, 0U, XE_DMC_CLOCK_GATE0_PIPE_A | XE_DMC_CLOCK_GATE0_PIPE_B);

	/* Turns every event handler of each DMC with a program off: its control to a never-running event, its address to none. */
	for (id = 0U; id < XE_DMC_COUNT; id++) {
		has = drv_xe_dmc_has(dmc, id);
		if (!has)
			continue;

		base = xe_dmc_base(id);
		off = drv_xe_dmc_handler_off();
		for (handler = 0U; handler < XE_DE_DMC_HANDLERS; handler++) {
			drv_xe_de_write(de, base + XE_DE_DMC_HANDLER_CONTROL + 4U * handler, off);
			drv_xe_de_write(de, base + XE_DE_DMC_HANDLER_ADDRESS + 4U * handler, 0U);
			dmc->handler_writes += 2U;
		}
	}

	/* Writes the programs with preemption off, folding each write into an order-sensitive sum. */
	kern_preempt_disable();

	for (id = 0U; id < XE_DMC_COUNT; id++) {
		program = &dmc->program[id];
		if (program->payload == NULL)
			continue;

		/* Writes each dword at its place in the program storage. */
		for (index = 0U; index < program->dwords; index++) {
			address = program->start + 4U * index;
			value = xe_dmc_le32(program->payload, 4U * (size_t)index);
			drv_xe_de_write(de, address, value);
			dmc->program_sum = dmc->program_sum * 1000003ULL + address + (uint64_t)value * 7ULL;
			dmc->program_writes++;
		}
	}

	kern_preempt_enable();

	/* Writes each program's registers, with the event handlers that must stay off written as off. */
	for (id = 0U; id < XE_DMC_COUNT; id++) {
		program = &dmc->program[id];
		if (program->payload == NULL)
			continue;

		/* Writes each register of the header. */
		for (index = 0U; index < program->registers; index++) {
			address = program->address[index];
			value = xe_dmc_register_value(dmc, id, index);
			drv_xe_de_write(de, address, value);
			dmc->register_sum = dmc->register_sum * 1000003ULL + address + (uint64_t)value * 7ULL;
			dmc->register_writes++;
		}
	}

	/* The flip queue's W2 select, where the DMCs have a flip queue (display 20). */
	if ((drv_xe_de_traits(de) & XE_DISPLAY_NO_FLIPQ) == 0U)
		drv_xe_de_write(de, XE_DE_DMC_W2_SELECT, XE_DE_DMC_W2_PIPES);

	/* Sets the DC state debug masks, which are never cleared, and reads the word back to post the write. */
	(void)drv_xe_de_rmw(de, XE_DE_DC_DEBUG, 0U, XE_DE_DC_DEBUG_CORES | XE_DE_DC_DEBUG_MEMORY_UP);
	(void)drv_xe_de_read(de, XE_DE_DC_DEBUG);

	/* The main program's storage starts with its first dword when the load took. */
	program = &dmc->program[XE_DMC_MAIN];
	first = xe_dmc_le32(program->payload, 0U);
	dmc->main_readback = drv_xe_de_read(de, program->start);
	if (dmc->main_readback != first)
		return;

	/* Succeeded: the whole load ran and reads back. */
	dmc->loaded = 1;
}

/*
 * Spells a display revision as a package entry names its stepping: the
 * letter (a fourth of the revision) and the digit (the rest), or two
 * wildcards past J3.
 */
void
drv_xe_dmc_stepping(
	unsigned revision,
	char *stepping,
	char *substepping)
{
	/* A revision past the named steppings is named by wildcards. */
	if (revision >= XE_DMC_STEP_COUNT) {
		*stepping = XE_DMC_ANY_STEP;
		*substepping = XE_DMC_ANY_STEP;
		return;
	}

	/* The letter and the digit. */
	*stepping = (char)('A' + revision / XE_DMC_STEP_DIGITS);
	*substepping = (char)('0' + revision % XE_DMC_STEP_DIGITS);
}

/*
 * Reports the control word of an event handler that never runs: the
 * always-false event on a rising edge.
 */
uint32_t
drv_xe_dmc_handler_off(void)
{
	uint32_t word;

	/* The trigger and the event. */
	word = XE_DE_DMC_TRIGGER_RISING << XE_DE_DMC_TRIGGER_SHIFT;
	word |= XE_DE_DMC_EVENT_NEVER << XE_DE_DMC_EVENT_SHIFT;

	/* Succeeded: the word. */
	return word;
}

/* Reads a little-endian dword of the file. */
static uint32_t
xe_dmc_le32(
	const uint8_t *bytes,
	size_t offset)
{
	uint32_t value;

	/* The lowest byte first. */
	value = (uint32_t)bytes[offset];
	value |= (uint32_t)bytes[offset + 1U] << 8;
	value |= (uint32_t)bytes[offset + 2U] << 16;
	value |= (uint32_t)bytes[offset + 3U] << 24;

	/* Succeeded: the dword. */
	return value;
}

/*
 * Reports nonzero when a package entry is for the stepping: any
 * substepping of the stepping, exactly, the substepping of a wildcard
 * stepping, or any stepping at all.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (fw_info_matches_stepping()).
 */
static int
xe_dmc_entry_fits(
	const uint8_t *entry,
	char stepping,
	char substepping)
{
	char entry_stepping;
	char entry_substepping;

	/* The entry's stepping and substepping. */
	entry_stepping = (char)entry[XE_DMC_ENTRY_STEPPING];
	entry_substepping = (char)entry[XE_DMC_ENTRY_SUBSTEPPING];

	/* Any substepping of the stepping. */
	if (entry_substepping == XE_DMC_ANY_STEP && entry_stepping == stepping)
		return 1;

	/* Exactly the stepping and the substepping. */
	if (entry_stepping == stepping && entry_substepping == substepping)
		return 1;

	/* A wildcard stepping of the display with the entry's substepping. */
	if (stepping == XE_DMC_ANY_STEP && entry_substepping == substepping)
		return 1;

	/* Any stepping at all. */
	if (entry_stepping == XE_DMC_ANY_STEP && entry_substepping == XE_DMC_ANY_STEP)
		return 1;

	/* The entry is for another stepping. */
	return 0;
}

/*
 * Chooses each DMC's entry: the first one that fits wins (the package
 * lists the more specific first).  A version 1 package's entries are all
 * for the main DMC.
 */
static void
xe_dmc_choose(
	struct xe_dmc *dmc,
	const uint8_t *entries,
	unsigned count,
	unsigned package_version,
	char stepping,
	char substepping)
{
	const uint8_t *entry;
	unsigned index;
	unsigned id;
	int fits;

	/* Walks the entries in order. */
	for (index = 0U; index < count; index++) {
		/* The DMC the entry is for. */
		entry = entries + (size_t)index * XE_DMC_ENTRY_SIZE;
		id = XE_DMC_MAIN;
		if (package_version > 1U)
			id = entry[XE_DMC_ENTRY_ID];

		/* An unknown DMC, or one already given an entry, is passed over. */
		if (id >= XE_DMC_COUNT)
			continue;
		if (dmc->program[id].chosen)
			continue;

		/* Takes the entry when it fits the stepping. */
		fits = xe_dmc_entry_fits(entry, stepping, substepping);
		if (fits) {
			dmc->program[id].chosen = 1;
			dmc->program[id].offset = xe_dmc_le32(entry, XE_DMC_ENTRY_OFFSET);
		}
	}
}

/*
 * Reports nonzero when every register a program's header names is in the
 * range its DMC may write: the whole DMC block for a version 1 header,
 * the main DMC's block, or the pipe DMCs' block.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (dmc_mmio_addr_sanity_check(),
 * the display 13 and later case).
 */
static int
xe_dmc_registers_in_range(
	unsigned id,
	unsigned header_version,
	const uint32_t *address,
	uint32_t count)
{
	uint32_t low;
	uint32_t high;
	uint32_t index;

	/* Picks the range of the header version and the DMC. */
	if (header_version == 1U) {
		low = XE_DE_DMC_V1_FIRST;
		high = XE_DE_DMC_V1_LAST;
	} else if (id == XE_DMC_MAIN) {
		low = XE_DE_DMC_MAIN_MMIO_FIRST;
		high = XE_DE_DMC_MAIN_MMIO_LAST;
	} else {
		low = XE_DE_DMC_PIPE_MMIO_FIRST;
		high = XE_DE_DMC_PIPE_MMIO_LAST;
	}

	/* Every register must be in the range. */
	for (index = 0U; index < count; index++) {
		if (address[index] < low || address[index] > high)
			return 0;
	}

	/* Succeeded: every register is in range. */
	return 1;
}

/*
 * Reports nonzero when a version 3 program lies wholly in its DMC's
 * program range (a version 1 program goes to the bottom of the block,
 * which is always right).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (dmc_load_addr_sanity_check()).
 */
static int
xe_dmc_start_in_range(
	unsigned id,
	unsigned header_version,
	uint32_t start,
	size_t bytes)
{
	uint32_t first;
	uint32_t last;

	/* A version 1 program has a fixed start. */
	if (header_version != 3U)
		return 1;

	/* The program range of the DMC. */
	if (id == XE_DMC_MAIN) {
		first = XE_DE_DMC_MAIN_PROGRAM_FIRST;
		last = XE_DE_DMC_MAIN_PROGRAM_LAST;
	} else if (id == XE_DMC_PIPE(0U)) {
		first = XE_DE_DMC_PIPE_A_PROGRAM_FIRST;
		last = XE_DE_DMC_PIPE_A_PROGRAM_LAST;
	} else if (id == XE_DMC_PIPE(1U)) {
		first = XE_DE_DMC_PIPE_B_PROGRAM_FIRST;
		last = XE_DE_DMC_PIPE_B_PROGRAM_LAST;
	} else if (id == XE_DMC_PIPE(2U)) {
		first = XE_DE_DMC_PIPE_C_PROGRAM_FIRST;
		last = XE_DE_DMC_PIPE_C_PROGRAM_LAST;
	} else {
		first = XE_DE_DMC_PIPE_D_PROGRAM_FIRST;
		last = XE_DE_DMC_PIPE_D_PROGRAM_LAST;
	}

	/* The start must be in the range, and so must the last byte. */
	if (start < first || start > last)
		return 0;
	if (bytes != 0U && bytes - 1U > (size_t)(last - start))
		return 0;

	/* Succeeded: the program fits its range. */
	return 1;
}

/*
 * Parses one DMC's program header and takes its program: the header's
 * version and length, its registers (count and range), where the
 * program goes, and the program itself (it must not be empty, must fit in
 * the file and in the DMC's program range, must not exceed the display's
 * largest, and must fit in the owner's storage).  A program not taken has
 * refused set.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (parse_dmc_fw_header()).
 */
static void
xe_dmc_program(
	struct xe_dmc *dmc,
	uint32_t max_bytes,
	unsigned id,
	const uint8_t *data,
	size_t rem,
	struct xe_dmc_store *store)
{
	struct xe_dmc_program *program;
	size_t header_size;
	size_t header_length;
	size_t address_at;
	size_t value_at;
	size_t bytes;
	size_t index;
	uint32_t most_registers;
	uint32_t count;
	uint32_t start;
	unsigned version;
	int in_range;

	/* The shared part of the header must fit. */
	program = &dmc->program[id];
	if (rem < XE_DMC_HEADER_BASE_SIZE) {
		program->refused = XE_DMC_TRUNCATED;
		return;
	}

	/* The layout of the version: version 3 counts its length in dwords, version 1 in bytes. */
	version = data[XE_DMC_HEADER_VERSION_AT];
	if (version == 3U) {
		header_size = XE_DMC_V3_SIZE;
		header_length = (size_t)data[XE_DMC_HEADER_LENGTH_AT] * 4U;
		most_registers = XE_DMC_MAX_REGISTERS;
		address_at = XE_DMC_V3_ADDRESS;
		value_at = XE_DMC_V3_VALUE;
	} else if (version == 1U) {
		header_size = XE_DMC_V1_SIZE;
		header_length = data[XE_DMC_HEADER_LENGTH_AT];
		most_registers = XE_DMC_V1_REGISTERS;
		address_at = XE_DMC_V1_ADDRESS;
		value_at = XE_DMC_V1_VALUE;
	} else {
		program->refused = XE_DMC_HEADER_VERSION;
		return;
	}

	/* The whole header must fit. */
	if (rem < header_size) {
		program->refused = XE_DMC_TRUNCATED;
		return;
	}

	/* Refuses a header whose length is not its version's. */
	if (header_length != header_size) {
		program->refused = XE_DMC_HEADER_LENGTH;
		return;
	}

	/* The register count and where the program goes. */
	start = XE_DE_DMC_V1_FIRST;
	if (version == 3U) {
		count = xe_dmc_le32(data, XE_DMC_V3_COUNT);
		start = xe_dmc_le32(data, XE_DMC_V3_START);
	} else {
		count = xe_dmc_le32(data, XE_DMC_V1_COUNT);
	}

	/* Refuses no register or more than the header holds. */
	if (count == 0U || count > most_registers) {
		program->refused = XE_DMC_REGISTER_COUNT;
		return;
	}

	/* Reads the registers. */
	for (index = 0U; index < count; index++) {
		program->address[index] = xe_dmc_le32(data, address_at + 4U * index);
		program->value[index] = xe_dmc_le32(data, value_at + 4U * index);
	}

	/* Refuses registers outside the DMC's range. */
	in_range = xe_dmc_registers_in_range(id, version, program->address, count);
	if (!in_range) {
		program->refused = XE_DMC_OUT_OF_RANGE;
		return;
	}

	/* The program follows the header: it must not be empty and must fit in the file. */
	bytes = (size_t)xe_dmc_le32(data, XE_DMC_HEADER_DWORDS_AT) * 4U;
	if (bytes == 0U) {
		program->refused = XE_DMC_EMPTY;
		return;
	}
	if (rem - header_length < bytes) {
		program->refused = XE_DMC_TRUNCATED;
		return;
	}

	/* Refuses a program larger than the display takes. */
	if (bytes > max_bytes) {
		program->refused = XE_DMC_TOO_BIG;
		return;
	}

	/* Refuses a program outside its DMC's range. */
	in_range = xe_dmc_start_in_range(id, version, start, bytes);
	if (!in_range) {
		program->refused = XE_DMC_BAD_START;
		return;
	}

	/* Refuses a program the owner's storage has no room for. */
	if (bytes > store->room - store->used) {
		program->refused = XE_DMC_NO_ROOM;
		return;
	}

	/* Copies the program into the storage and records it with its registers. */
	for (index = 0U; index < bytes; index++)
		store->bytes[store->used + index] = data[header_length + index];
	program->payload = &store->bytes[store->used];
	program->dwords = (uint32_t)(bytes / 4U);
	program->registers = count;
	program->start = start;
	program->header_version = version;
	store->used += bytes;
}

/* Reports the base of a DMC's register block: the main DMC's, or a pipe DMC's. */
static uint32_t
xe_dmc_base(
	unsigned id)
{
	/* The main DMC has its own block. */
	if (id == XE_DMC_MAIN)
		return XE_DE_DMC_MAIN_BASE;

	/* Succeeded: the pipe DMC's block. */
	return XE_DE_DMC_PIPE_BASE + XE_DE_DMC_PIPE_STRIDE * (id - 1U);
}

/*
 * Reports the value a program's register is written with: a pipe DMC's
 * event handler control is written as off (the driver uses none of the
 * pipe DMCs' events); every other register takes the header's value.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (disable_dmc_evt(),
 * is_dmc_evt_ctl_reg(); the main DMC's exceptions are Tiger Lake's and
 * Alder Lake-S's only).
 */
static uint32_t
xe_dmc_register_value(
	const struct xe_dmc *dmc,
	unsigned id,
	unsigned index)
{
	uint32_t address;
	uint32_t first;

	/* The main DMC's registers keep their values. */
	address = dmc->program[id].address[index];
	if (id == XE_DMC_MAIN)
		return dmc->program[id].value[index];

	/* A pipe DMC's register that is not an event handler control keeps its value. */
	first = xe_dmc_base(id) + XE_DE_DMC_HANDLER_CONTROL;
	if (address < first || address >= first + 4U * XE_DE_DMC_HANDLERS)
		return dmc->program[id].value[index];

	/* Succeeded: the pipe DMC's handler stays off. */
	return drv_xe_dmc_handler_off();
}

/*
 * Loads the programs into the DMCs again for the display core's power up
 * and toggles the south display clock gate's workaround bit.  When the
 * load does not read back, no DC state is allowed any more: the sleep's
 * put then enables none.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (intel_dmc_load_program()) and
 * intel_display_power.c (icl_display_core_init(): the display 20
 * workaround of the south display clock gate).
 */
int
drv_xe_dmc_reload(
	struct xe_dmc *dmc,
	struct xe_de *de)
{
	int has;

	/* Without a main program nothing is written. */
	has = drv_xe_dmc_has(dmc, XE_DMC_MAIN);
	if (!has)
		return ENOENT;

	/* The programs, the header registers, the flip queue's select where there is one and the debug masks, as at the start. */
	drv_xe_dmc_load(dmc, de);

	/* The south display clock gate's GMBUS bit is set and then cleared (display 20's workaround). */
	if ((drv_xe_de_traits(de) & XE_DISPLAY_NO_GMBUS_GATE) == 0U) {
		(void)drv_xe_de_rmw(de, XE_DE_SOUTH_CLOCK_GATE, 0U, XE_DE_SOUTH_GMBUS_GATE);
		(void)drv_xe_de_rmw(de, XE_DE_SOUTH_CLOCK_GATE, XE_DE_SOUTH_GMBUS_GATE, 0U);
	}

	/* A program that does not read back leaves the DC states not allowed. */
	if (!dmc->loaded) {
		drv_xe_de_dc_allow(de, 0U);
		kern_logf("xe: display: the DMC program did not load again; no DC state is allowed\n");
		return EIO;
	}

	/* Succeeded: the DMC runs its program again. */
	return 0;
}
