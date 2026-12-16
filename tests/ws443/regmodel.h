/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A fake BAR0 for the ACE controller: a 1 MiB array behind a struct
 * drv_ace_io.
 *
 * Each register can carry a width and a rule for the side effect of a write.
 * An access of another width than the registered one, an access outside the
 * registered ranges, a write of a shared register outside update_shared32, a
 * start of a stream that was not prepared, a start from a wrong fragment, and
 * an access to the link window while the link power bit is down are test
 * failures.  Every access is traced.  Time is the fake kernel's virtual
 * clock, advanced by spin_us and sleep_us.
 */

#ifndef ACE_TEST_REGMODEL_H
#define ACE_TEST_REGMODEL_H

#include <stddef.h>
#include <stdint.h>

#include "ace-io.h"

#define REGMODEL_BAR_SIZE	0x100000U
#define REGMODEL_RULES_MAX	256U
#define REGMODEL_RANGES_MAX	32U
#define REGMODEL_STREAMS_MAX	32U

struct regmodel;

/*
 * The side effect of a write: called after the value is stored.
 */
typedef void (*regmodel_write_rule_t)(
	struct regmodel *model,
	uint32_t offset,
	uint32_t value,
	void *context);

struct regmodel_rule {
	uint32_t offset;
	unsigned width;
	int shared;
	regmodel_write_rule_t on_write;
	void *context;
};

struct regmodel_trace {
	unsigned write;
	unsigned width;
	unsigned shared;
	unsigned under_irq_lock;
	uint32_t offset;
	uint32_t value;
};

/*
 * The registers of one stream, with the offsets from the register map.
 */
struct regmodel_stream {
	uint32_t ctl_offset;
	uint32_t run_mask;
	uint32_t srst_mask;
	uint32_t sts_offset;
	uint32_t bcis_mask;
	uint32_t cbl_offset;
	uint32_t lvi_offset;
	uint32_t bdlpl_offset;
	uint32_t bdlpu_offset;
	uint32_t dpib_offset;
	uint32_t pcmsycm_offset;
	unsigned tag;
	/* The expectation for the first fragment of a start. */
	int expect_set;
	uint64_t expect_ring_bus;
	uint32_t expect_fragment_bytes;
	uint32_t expect_first_fragment;
};

/*
 * A window of the link registers that is only reachable while the link power
 * bit is set.
 */
struct regmodel_window {
	uint32_t start;
	uint32_t end;
	uint32_t spa_offset;
	uint32_t spa_mask;
};

/*
 * Reads the first entry of a buffer descriptor list; the test supplies it
 * because the list is in the test's coherent memory.
 */
typedef int (*regmodel_bdl_reader_t)(
	void *context,
	uint64_t bdl_bus,
	uint64_t *entry_address);

/*
 * Tells whether a bus address a stream's buffer list points to is still
 * allocated; a DMA into a ring that was freed is a failure.
 */
typedef int (*regmodel_dma_check_t)(
	void *context,
	uint64_t bus_address);

struct regmodel {
	uint8_t bar[REGMODEL_BAR_SIZE];
	struct drv_ace_io io;
	struct spinlock *irq_lock;
	struct regmodel_rule rules[REGMODEL_RULES_MAX];
	unsigned rule_count;
	uint32_t range_start[REGMODEL_RANGES_MAX];
	uint32_t range_end[REGMODEL_RANGES_MAX];
	unsigned range_count;
	struct regmodel_stream streams[REGMODEL_STREAMS_MAX];
	unsigned stream_count;
	struct regmodel_window windows[REGMODEL_RANGES_MAX];
	unsigned window_count;
	uint32_t gctl_offset;
	uint32_t crst_mask;
	uint32_t losidv_offset;
	regmodel_bdl_reader_t bdl_reader;
	void *bdl_context;
	regmodel_dma_check_t dma_check;
	void *dma_context;
	struct regmodel_trace *trace;
	size_t trace_count;
	size_t trace_capacity;
	unsigned stale_position_reads;
	int strict_stale;
	unsigned undeclared;
};

/*
 * Initialises a model: an all-zero BAR, no range, no rule.  irq_lock is the
 * controller's spinlock, so update_shared32 can tell whether it runs under
 * it; NULL turns that check off.
 */
void
regmodel_init(
	struct regmodel *model,
	struct spinlock *irq_lock);

/*
 * Releases the trace.
 */
void
regmodel_free(
	struct regmodel *model);

/*
 * The io table to hand to the driver.
 */
const struct drv_ace_io *
regmodel_io(
	struct regmodel *model);

/*
 * Allows the offsets from start up to but not including end.  An access
 * outside every allowed range is a failure.
 */
void
regmodel_range(
	struct regmodel *model,
	uint32_t start,
	uint32_t end);

/*
 * Registers a register's width and, optionally, the effect of a write.  A
 * shared register may only be written through update_shared32.
 */
void
regmodel_register(
	struct regmodel *model,
	const struct regmodel_rule *rule);

/*
 * Describes a stream so the start invariants are checked; the controller's
 * reset register, so a reset clears the streams; and a link window.
 */
void
regmodel_add_stream(
	struct regmodel *model,
	const struct regmodel_stream *stream);

void
regmodel_set_controller(
	struct regmodel *model,
	uint32_t gctl_offset,
	uint32_t crst_mask,
	uint32_t losidv_offset);

void
regmodel_add_window(
	struct regmodel *model,
	const struct regmodel_window *window);

void
regmodel_set_bdl_reader(
	struct regmodel *model,
	regmodel_bdl_reader_t reader,
	void *context);

void
regmodel_set_dma_check(
	struct regmodel *model,
	regmodel_dma_check_t check,
	void *context);

/*
 * Sets what the first fragment of the next start of a stream must be.
 */
void
regmodel_expect_start(
	struct regmodel *model,
	unsigned stream_index,
	uint64_t ring_bus,
	uint32_t fragment_bytes,
	uint32_t first_fragment);

/*
 * Resets the controller as a write of 0 to the reset bit does: the stream
 * registers, the stream-to-tag map and the link stream ids go to 0.  When
 * positions_all_ones is set the position registers read all ones, as after a
 * controller reset or D3hot.
 */
void
regmodel_controller_reset(
	struct regmodel *model,
	int positions_all_ones);

/*
 * Moves a running stream's position register on by bytes, wrapping at its
 * ring, and raises the buffer completion bit when the move crosses a
 * fragment.
 */
void
regmodel_dma_advance(
	struct regmodel *model,
	unsigned stream_index,
	uint32_t bytes);

/*
 * The trace.
 */
size_t
regmodel_trace_count(
	const struct regmodel *model);

const struct regmodel_trace *
regmodel_trace_at(
	const struct regmodel *model,
	size_t index);

void
regmodel_trace_clear(
	struct regmodel *model);

/*
 * Plain access for a test to set or read a register without a trace.
 */
uint32_t
regmodel_peek(
	const struct regmodel *model,
	uint32_t offset,
	unsigned width);

void
regmodel_poke(
	struct regmodel *model,
	uint32_t offset,
	unsigned width,
	uint32_t value);

#endif
