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

#define SDWMODEL_SPACE_SIZE	0x10000U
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
};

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
