/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stage 2 of the loader: it checks the record stage 1 left, goes on with the
 * card, loads the system (boot-plan.c) and enters the SBI firmware, which
 * enters the kernel.
 *
 * This file is the part that touches the machine: the reads of the card, the
 * memory, the console and the jump.  The console is slow, so it says only one
 * line before each file is read, one when it starts the firmware, and why it
 * stopped.
 */

#include "boot-plan.h"

/* Enters the SBI firmware (stage2.S); it does not return. */
void mp1_enter_firmware(uint64_t firmware, uint64_t device_tree) __attribute__((noreturn));

/*
 * The state of the one load.  It lives in bss, because it is too large for the
 * stack, and is filled by mp1_boot_load().  The reasons of a failure point
 * into it.
 */
static struct mp1_boot_state stage2_state;

/* The card, as stage 1 left it, for the reads of the whole load. */
static struct mp1_sd_card stage2_card;

/*
 * The result of the last read of the card, an enum mp1_sd_result, so that a
 * read error can be named in the report.  A read error stops the load at once,
 * so the last result is the one that failed.
 */
static int stage2_read_result;

static int stage2_read(void *context, uint64_t lba, uint32_t blocks, void *buffer);
static void *stage2_memory(void *context, uint64_t physical, uint64_t bytes);
static void stage2_note(void *context, const char *what, uint64_t bytes);
static void stage2_check_record(const struct mp1_record *record);
static void stage2_stop(const struct mp1_boot_failure *failure) __attribute__((noreturn));
static void stage2_put_numbers(const struct mp1_boot_failure *failure, const char *how);

/*
 * Loads the system from the card and enters the SBI firmware.
 */
void
mp1_stage2_main(
	const struct mp1_record *record)
{
	struct mp1_boot_target target;
	struct mp1_boot_failure failure;
	int status;

	/* Refuses a record that stage 1 did not write, then takes the card over. */
	stage2_check_record(record);
	mp1_sd_resume(&stage2_card, record->block_addressed, record->rca);

	/* The load reads the card, writes physical memory and speaks on the console. */
	target.read = stage2_read;
	target.read_context = &stage2_card;
	target.memory = stage2_memory;
	target.memory_context = NULL;
	target.note = stage2_note;
	target.note_context = NULL;

	/* Loads the system, or reports why it could not. */
	status = mp1_boot_load(&stage2_state, &target, &failure);
	if (status != MP1_BOOT_OK)
		stage2_stop(&failure);

	/* Gives the machine to the firmware. */
	mp1_uart_puts("loader: starting\n");
	mp1_enter_firmware(MP1_SBI_ADDRESS, MP1_DEVICE_TREE_ADDRESS);
}

/* Reads blocks of the card and remembers the result. */
static int
stage2_read(
	void *context,
	uint64_t lba,
	uint32_t blocks,
	void *buffer)
{
	int error;

	/* Keeps what the card said, for the report of a failure. */
	error = mp1_sd_read(context, lba, blocks, buffer);
	stage2_read_result = error;
	if (error != MP1_SD_OK)
		return error;

	/* Succeeded: the buffer holds the blocks. */
	return 0;
}

/* Gives physical memory, which the loader addresses as it is. */
static void *
stage2_memory(
	void *context,
	uint64_t physical,
	uint64_t bytes)
{
	(void)context;
	(void)bytes;

	/* Translation is off, so the address is the physical one. */
	return (void *)(uintptr_t)physical;
}

/* Says which file is about to be read. */
static void
stage2_note(
	void *context,
	const char *what,
	uint64_t bytes)
{
	(void)context;

	/* Writes "loader: what: N bytes". */
	mp1_uart_puts("loader: ");
	mp1_uart_puts(what);
	mp1_uart_puts(": ");
	mp1_uart_put_decimal(bytes);
	mp1_uart_puts(" bytes\n");
}

/* Stops when the record is not one stage 1 writes. */
static void
stage2_check_record(
	const struct mp1_record *record)
{
	/* The same checks as the probe stage 2 makes. */
	if (record->magic != MP1_RECORD_MAGIC)
		mp1_stop(MP1_LED_STAGE2, "record", "bad magic");
	if (record->version != MP1_RECORD_VERSION)
		mp1_stop(MP1_LED_STAGE2, "record", "unknown version");
	if (record->size != (uint32_t)sizeof(*record))
		mp1_stop(MP1_LED_STAGE2, "record", "bad size");
}

/* Writes the one line of a failure, shows its code and waits. */
static void
stage2_stop(
	const struct mp1_boot_failure *failure)
{
	const char *how;

	/* A read error is named by what the card said. */
	how = failure->how;
	if (failure->led == MP1_LED_SD_READ)
		how = mp1_sd_result_name(stage2_read_result);

	/* The code goes out first, then the line. */
	mp1_stop_begin(failure->led);
	mp1_uart_puts("loader: ");
	mp1_uart_puts(failure->what);
	mp1_uart_puts(": ");
	stage2_put_numbers(failure, how);
	mp1_uart_puts("\n");

	mp1_wait();
}

/* Writes the reason of a failure with its numbers, in the form its kind has. */
static void
stage2_put_numbers(
	const struct mp1_boot_failure *failure,
	const char *how)
{
	/* The form of each kind of detail. */
	switch (failure->detail) {
	case MP1_BOOT_DETAIL_LINE:
		mp1_uart_puts("line ");
		mp1_uart_put_decimal(failure->number[0]);
		mp1_uart_puts(": ");
		mp1_uart_puts(how);
		break;
	case MP1_BOOT_DETAIL_TOO_LARGE:
		mp1_uart_put_decimal(failure->number[0]);
		mp1_uart_puts(" bytes, at most ");
		mp1_uart_put_decimal(failure->number[1]);
		break;
	case MP1_BOOT_DETAIL_TOO_SMALL:
		mp1_uart_put_decimal(failure->number[0]);
		mp1_uart_puts(" bytes, at least ");
		mp1_uart_put_decimal(failure->number[1]);
		break;
	case MP1_BOOT_DETAIL_ROOM:
		mp1_uart_puts(how);
		mp1_uart_puts(": ");
		mp1_uart_put_decimal(failure->number[0]);
		mp1_uart_puts(" bytes, needs ");
		mp1_uart_put_decimal(failure->number[1]);
		break;
	case MP1_BOOT_DETAIL_NONE:
	default:
		mp1_uart_puts(how);
		break;
	}
}
