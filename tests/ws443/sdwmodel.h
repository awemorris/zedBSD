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
 * One peripheral.  present is 0 for one that is not attached.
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
	uint32_t command_words[256];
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

size_t
sdwmodel_trace_count(
	const struct sdwmodel *model);

const struct sdwmodel_access *
sdwmodel_trace_at(
	const struct sdwmodel *model,
	size_t index);

#endif
