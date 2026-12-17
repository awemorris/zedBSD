/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A fake SoundWire manager and peripherals: the skeleton.
 *
 * The Cadence manager has two register spaces, the IP space and the
 * base space, which the model keeps apart; an access to an offset not
 * allowed in a space is a test failure, and a read or write that names the
 * wrong space shows up as such.  Every access is traced.  The peripherals
 * hold the registers the driver must get right first: the device id, the
 * device number, the address pages and the interrupt mask.  The sequencing
 * of the manager (start order, command FIFO, bank switch) is added by the
 * phases that implement those parts.
 */

#ifndef ACE_TEST_SDWMODEL_H
#define ACE_TEST_SDWMODEL_H

#include <stddef.h>
#include <stdint.h>

#include "ace-io.h"

#define SDWMODEL_SPACE_SIZE	0x10000U
#define SDWMODEL_REGS_SIZE	0x10000U
#define SDWMODEL_RX_MAX		64U
#define SDWMODEL_RANGES_MAX	16U
#define SDWMODEL_PERIPHERALS	4U
#define SDWMODEL_COMMANDS_MAX	2048U

enum sdwmodel_space {
	SDWMODEL_SPACE_BASE = 0,
	SDWMODEL_SPACE_IP = 1
};

struct sdwmodel_access {
	enum sdwmodel_space space;
	unsigned write;
	uint32_t offset;
	uint32_t value;
	uint64_t time_us;
};

/*
 * One response word in the manager's response FIFO.  It can be read once
 * ready_us has passed.  A word that survives is not removed by a flush of
 * the FIFOs: it stands for a response that was still in flight.
 */
struct sdwmodel_response {
	uint32_t word;
	uint64_t ready_us;
	int survives;
};

/*
 * One byte of a peripheral's paged address space (an address of 0x8000 or
 * more).  The space is sparse: an address that was never written reads as 0.
 */
struct sdwmodel_byte {
	uint32_t address;
	uint8_t value;
};

/*
 * A hook on the bytes of a peripheral's address space.  It is called with
 * the logical address of every byte read (write 0, the byte the peripheral
 * would answer in *value, which the hook may replace) and of every byte
 * written (write 1, after the byte was stored).  It lets a test put a device
 * behind the peripheral's registers.
 */
typedef void (*sdwmodel_hook_fn)(void *context, unsigned write, uint32_t address, uint8_t *value);

/*
 * One peripheral.  present is 0 for one that is not attached.
 *
 * The first 0x8000 addresses are the byte registers in regs (the control
 * port registers among them); the paged address space is the sparse table.
 * interrupt_mask is the set of interrupt sources the driver is expected to
 * have enabled once it initialised the peripheral, not a register: the
 * register is regs[0x41], which starts at 0 unless a test sets it.
 * int1_sticky is a set of bits of the interrupt status register that come
 * back after they were cleared.  fail_skip commands are let through before
 * nak_count and silent_count start to apply.  ignore_number makes the
 * peripheral accept a device number and not move to it.  reset_* describe a write that makes the
 * peripheral reset: it leaves the bus gone_us after the write and returns
 * back_us after it, at the default device number with its pages and bank
 * back at their reset values.
 */
struct sdwmodel_peripheral {
	int present;
	uint8_t device_id[6];
	uint8_t device_number;
	uint8_t page1;
	uint8_t page2;
	uint8_t interrupt_mask;
	unsigned nak_count;
	unsigned silent_count;
	int alert;
	uint8_t *regs;
	uint8_t int1_sticky;
	unsigned fail_skip;
	int ignore_number;
	uint8_t bank;
	unsigned page_writes;
	unsigned reads;
	unsigned writes;
	struct sdwmodel_byte *paged;
	size_t paged_count;
	size_t paged_capacity;
	int reset_armed;
	uint32_t reset_address;
	unsigned reset_gone_us;
	unsigned reset_back_us;
	int reset_pending;
	uint64_t reset_gone_at_us;
	uint64_t reset_back_at_us;
	sdwmodel_hook_fn hook;
	void *hook_context;
};

struct sdwmodel {
	uint8_t space[2][SDWMODEL_SPACE_SIZE];
	uint32_t range_start[2][SDWMODEL_RANGES_MAX];
	uint32_t range_end[2][SDWMODEL_RANGES_MAX];
	unsigned range_count[2];
	struct sdwmodel_peripheral peripheral[SDWMODEL_PERIPHERALS];
	struct sdwmodel_access *trace;
	size_t trace_count;
	size_t trace_capacity;

	/* The manager: set by sdwmodel_cadence_init. */
	int cadence;
	uint32_t window;
	struct drv_ace_io io;

	/* The start-up order: the steps seen and the last stage reached. */
	unsigned startup_seen;
	unsigned startup_stage;
	int running;

	/* The bits that clear themselves: delays and stuck injections. */
	unsigned update_delay_us;
	int update_stuck;
	int update_pending;
	uint64_t update_done_us;
	unsigned hw_reset_delay_us;
	int hw_reset_stuck;
	int hw_reset_pending;
	uint64_t hw_reset_done_us;

	/* The command and response FIFOs. */
	struct sdwmodel_response rx[SDWMODEL_RX_MAX];
	unsigned rx_count;
	uint64_t last_ready_us;
	unsigned per_word_us;
	unsigned latency_us;
	int drop_responses;
	unsigned extra_after_words;
	unsigned extra_count;
	unsigned words_written;
	unsigned flushes;
	unsigned broadcast_ack;
	unsigned command_count;
	unsigned ready_on_read;
	unsigned fifostat_reads;
	unsigned spin_calls;
	unsigned sleep_calls;
	uint32_t command_words[SDWMODEL_COMMANDS_MAX];

	/*
	 * The manager's active bank, and what the bank switch does: a
	 * broadcast write of the frame control register of the idle bank
	 * switches both sides, unless bank_no_switch is set.
	 */
	unsigned mgr_bank;
	int bank_no_switch;
	unsigned bank_switches;

	/* Bits ORed into the manager's peripheral status, to show a value a peripheral cannot. */
	uint32_t status_or;

	/* The length of every sleep the driver made (the first 256), and how many there were. */
	unsigned sleep_log[256];
	unsigned sleep_log_count;

	/* Called before every sleep of the driver, with the time not yet advanced. */
	void (*sleep_hook)(void *context);
	void *sleep_hook_context;
};

/*
 * Turns on the manager's behaviour.  window is the offset the manager's
 * base register space has in the offsets of the io table that sdwmodel_io
 * returns; the IP space is 0x4000 above it.  The allowed registers are set
 * for the start-up, the interrupts and the command FIFOs.
 */
void
sdwmodel_cadence_init(
	struct sdwmodel *model,
	uint32_t window);

/*
 * The io table to hand to the driver.  Only 32-bit accesses exist; a 8-bit
 * or 16-bit access, or a shared update, is a failure.
 */
const struct drv_ace_io *
sdwmodel_io(
	struct sdwmodel *model);

/*
 * Sets or reads a register without a trace and without side effects.
 */
void
sdwmodel_poke(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset,
	uint32_t value);

uint32_t
sdwmodel_peek(
	const struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset);

/*
 * Sets causes in the interrupt status registers: the manager's causes, and
 * the per-peripheral causes of the first or second register (which is 0 or
 * 1).
 */
void
sdwmodel_raise(
	struct sdwmodel *model,
	uint32_t intstat_bits);

void
sdwmodel_raise_slave(
	struct sdwmodel *model,
	unsigned which,
	uint32_t bits);

/*
 * Puts a response word in the FIFO that shows up after delay_us of virtual
 * time and survives a flush: a response that arrives late.
 */
void
sdwmodel_inject_response(
	struct sdwmodel *model,
	uint32_t word,
	unsigned delay_us,
	int survives);

/*
 * Pads the response FIFO with count junk words once words_written command
 * words have been written since the call: the status that runs past the
 * batch.
 */
void
sdwmodel_pad_after(
	struct sdwmodel *model,
	unsigned words,
	unsigned count);

/*
 * The number of command words the model decoded, and the nth of them.
 */
unsigned
sdwmodel_command_count(
	const struct sdwmodel *model);

uint32_t
sdwmodel_command_word(
	const struct sdwmodel *model,
	unsigned index);

/*
 * The number of ready responses and the number of responses that are in the
 * FIFO at all.
 */
unsigned
sdwmodel_rx_ready(
	struct sdwmodel *model);

void
sdwmodel_init(
	struct sdwmodel *model);

void
sdwmodel_free(
	struct sdwmodel *model);

/*
 * Allows the offsets from start up to but not including end in a space.
 */
void
sdwmodel_allow(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t start,
	uint32_t end);

/*
 * A 32-bit access to the manager.  A failure is recorded for an offset that
 * is not allowed in the space.
 */
uint32_t
sdwmodel_read32(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset);

void
sdwmodel_write32(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset,
	uint32_t value);

/*
 * Attaches a peripheral with its device id (six bytes, as read from the
 * bus) at a slot.
 */
void
sdwmodel_attach(
	struct sdwmodel *model,
	unsigned slot,
	const uint8_t device_id[6]);

/*
 * Reads and sets a byte of a peripheral's address space without a command:
 * the logical address is the register address below 0x8000, or the paged
 * address above.  A word is four bytes, least significant first.
 */
void
sdwmodel_peripheral_set_byte(
	struct sdwmodel *model,
	unsigned slot,
	uint32_t address,
	uint8_t value);

uint8_t
sdwmodel_peripheral_get_byte(
	const struct sdwmodel *model,
	unsigned slot,
	uint32_t address);

void
sdwmodel_peripheral_set_word(
	struct sdwmodel *model,
	unsigned slot,
	uint32_t address,
	uint32_t value);

uint32_t
sdwmodel_peripheral_get_word(
	const struct sdwmodel *model,
	unsigned slot,
	uint32_t address);

/*
 * Puts a peripheral back to what a bus reset leaves: the default device
 * number, page registers at 0, bank 0 and the control port registers at
 * their reset values.  The paged address space is kept.
 */
void
sdwmodel_peripheral_reset(
	struct sdwmodel *model,
	unsigned slot);

/*
 * Makes a write to the paged or unpaged address reset the peripheral: it is
 * gone from the bus gone_us of virtual time later and is back, reset, back_us
 * later.
 */
void
sdwmodel_peripheral_arm_reset(
	struct sdwmodel *model,
	unsigned slot,
	uint32_t address,
	unsigned gone_us,
	unsigned back_us);

/*
 * Sets the function the model calls at the start of every sleep the driver
 * makes through the io table, or removes it with NULL.
 */
void
sdwmodel_set_sleep_hook(
	struct sdwmodel *model,
	void (*hook)(void *context),
	void *context);

/*
 * Sets the hook of a peripheral's address space, or removes it with NULL.
 */
void
sdwmodel_peripheral_set_hook(
	struct sdwmodel *model,
	unsigned slot,
	sdwmodel_hook_fn hook,
	void *context);

/*
 * The number of writes a peripheral received to its two page registers.
 */
unsigned
sdwmodel_peripheral_page_writes(
	const struct sdwmodel *model,
	unsigned slot);

size_t
sdwmodel_trace_count(
	const struct sdwmodel *model);

const struct sdwmodel_access *
sdwmodel_trace_at(
	const struct sdwmodel *model,
	size_t index);

#endif
