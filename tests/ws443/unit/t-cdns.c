/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the SoundWire manager and of the manager model it runs against.
 *
 * The expected values come from the register layout of the manager and the
 * start-up order, worked out by hand: the clock divider is the clock source
 * twice over the bus clock, less one (19.2 MHz * 2 / 19.2 MHz - 1 = 1); the
 * frame is 50 rows by 8 columns, whose register code is row index 1 in bits
 * 7:3 and column index 3 in bits 2:0 (0x0B); the stream sync period is the
 * 48 kHz frame rate over 4 kHz (12).  The register offsets in this file are
 * written out again here, apart from the driver, on purpose.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "ace-internal.h"
#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

/* The manager's window in the offsets of the io table. */
#define WINDOW		0x30100U

/* The registers of the base space. */
#define B_CONFIG	0x00U
#define B_CONTROL	0x04U
#define B_SHAPE_INIT	0x14U
#define B_UPDATE	0x18U
#define B_SSP0		0x20U
#define B_SSP1		0x28U
#define B_CLK0		0x30U
#define B_CLK1		0x38U
#define B_INTSTAT	0x44U
#define B_INTMASK	0x48U
#define B_SLAVE_STAT	0x50U
#define B_SIS0		0x54U
#define B_SIS1		0x58U
#define B_SIM0		0x5CU
#define B_SIM1		0x60U
#define B_FIFOLEVEL	0x78U
#define B_FIFOSTAT	0x7CU

/* The registers of the IP space. */
#define IP_CONFIG	0x00U
#define IP_CONTROL	0x04U
#define IP_FIFO		0x80U

#define BASE		SDWMODEL_SPACE_BASE
#define IP		SDWMODEL_SPACE_IP

/* The six identification bytes of the codec, as read from the bus. */
static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

/*
 * The world one test runs in: the manager model, the lock the bus layer would
 * hold and the manager under test.
 */
static struct sdwmodel model;
static struct mutex bus_lock;
static struct sdw_cdns cdns;
static struct sdw_bus_shape shape;

/* One write seen on the model's registers. */
struct write_record {
	enum sdwmodel_space space;
	uint32_t offset;
	uint32_t value;
};

/* The virtual time at which the current world began. */
static uint64_t clock_base;

static uint64_t
elapsed_us(void)
{
	return fake_clock_us() - clock_base;
}

static void
world_init(void)
{
	clock_base = fake_clock_us();
	fake_log_clear();
	memset(&cdns, 0, sizeof(cdns));
	sdwmodel_init(&model);
	sdwmodel_cadence_init(&model, WINDOW);
	mutex_init(&bus_lock, 100, "sdw_mutex");
	sdw_cdns_bind(&cdns, sdwmodel_io(&model), WINDOW, &bus_lock);
	memset(&shape, 0, sizeof(shape));
	shape.rows = 50;
	shape.columns = 8;
	shape.frame_rate_hz = 48000;
	shape.mclk_hz = 19200000;
	shape.clock_hz = 19200000;
}

static void
world_free(void)
{
	sdwmodel_free(&model);
}

/*
 * Collects the writes the model has seen since the trace index from.
 */
static unsigned
writes_since(
	size_t from,
	struct write_record *out,
	unsigned max)
{
	const struct sdwmodel_access *access;
	size_t index;
	unsigned count;

	count = 0;
	for (index = from; index < sdwmodel_trace_count(&model); index++) {
		access = sdwmodel_trace_at(&model, index);
		if (!access->write)
			continue;
		if (count < max) {
			out[count].space = access->space;
			out[count].offset = access->offset;
			out[count].value = access->value;
		}
		count++;
	}
	return count;
}

static void
started(void)
{
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &shape), 0);
	mutex_unlock(&bus_lock);
}

/*
 * The writes of a start-up with no delays, in the order of the design: the
 * soft reset and its commit, the clock, the frame shape and the sync period,
 * the command FIFO flush, the command accept, the wake-up unblock, the bus
 * release, the IP configuration, the commit, the interrupt masks, the
 * hardware reset release and its commit.
 */
static void
test_setup_order(void)
{
	static const struct write_record want[] = {
		{ BASE, B_CONTROL, 0x00000040U },
		{ BASE, B_UPDATE, 0x00000001U },
		{ BASE, B_CLK0, 0x00000F01U },
		{ BASE, B_CLK1, 0x00000F01U },
		{ BASE, B_SHAPE_INIT, 0x0000000BU },
		{ BASE, B_SSP0, 12U },
		{ BASE, B_SSP1, 12U },
		{ BASE, B_CONTROL, 0x00000080U },
		{ IP, IP_CONTROL, 0x00000103U },
		{ IP, IP_CONTROL, 0x00000102U },
		{ BASE, B_CONFIG, 0x00000100U },
		{ IP, IP_CONFIG, 0x001F0000U },
		{ BASE, B_UPDATE, 0x00000001U },
		{ BASE, B_SIS0, 0x00000000U },
		{ BASE, B_SIS1, 0x00000000U },
		{ BASE, B_SIM0, 0xFFFFFFFFU },
		{ BASE, B_SIM1, 0x0000FFFFU },
		{ BASE, B_INTMASK, 0x8000F700U },
		{ BASE, B_CONTROL, 0x00000010U },
		{ BASE, B_UPDATE, 0x00000001U }
	};
	struct write_record got[40];
	unsigned count;
	unsigned index;

	world_init();
	started();
	CHECK_EQ_U32(fake_failures(), 0);

	/* The writes come in the designed order with the designed values. */
	count = writes_since(0, got, 40);
	CHECK_EQ_INT(count, sizeof(want) / sizeof(want[0]));
	for (index = 0; index < count && index < sizeof(want) / sizeof(want[0]); index++) {
		CHECK_EQ_INT(got[index].space, want[index].space);
		CHECK_EQ_U32(got[index].offset, want[index].offset);
		CHECK_EQ_U32(got[index].value, want[index].value);
		if (got[index].offset != want[index].offset ||
		    got[index].value != want[index].value)
			fprintf(stderr, "write %u differs\n", index);
	}

	/* The registers end as the sequence leaves them. */
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_CLK0), 0x00000F01U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_CLK1), 0x00000F01U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_SHAPE_INIT), 0x0BU);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_CONFIG), 0x00000100U);
	CHECK_EQ_U32(sdwmodel_peek(&model, IP, IP_CONFIG), 0x001F0000U);
	CHECK_EQ_U32(sdwmodel_peek(&model, IP, IP_CONTROL), 0x00000102U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_CONTROL), 0U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_UPDATE), 0U);

	/* The watermark the hardware started with is remembered. */
	CHECK_EQ_U32(cdns.fifo_level, 2U);

	/* The model saw a complete start-up and the clock never moved. */
	CHECK(model.running);
	CHECK_EQ_U64(elapsed_us(), 0U);
	CHECK_EQ_U32(model.spin_calls, 0U);
	CHECK_EQ_U32(model.sleep_calls, 0U);

	/* The log says what link came up. */
	CHECK_EQ_U32(fake_log_count("sdw: link 0 up mclk 19200000 bus 19200000 row 50 col 8\n"), 1);
	CHECK_EQ_U32(fake_log_count("reset bits"), 0);
	world_free();
}

/*
 * The clock divider follows the clock source: half the bus clock gives
 * divider 0 and the source too slow or not a multiple is refused.
 */
static void
test_setup_shapes(void)
{
	struct sdw_bus_shape bad;
	size_t before;

	world_init();

	/* A clock source equal to half the bus clock needs no division. */
	shape.mclk_hz = 9600000;
	started();
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_CLK0), 0x00000F00U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_CLK1), 0x00000F00U);
	world_free();

	/* A column count changes the register code and the bus clock with it. */
	world_init();
	shape.columns = 4;
	shape.clock_hz = 9600000;
	shape.mclk_hz = 9600000;
	started();
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_SHAPE_INIT), 0x09U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_CLK0), 0x00000F01U);
	world_free();

	/* Shapes that are not supported are refused before any register access. */
	world_init();
	before = sdwmodel_trace_count(&model);
	mutex_lock(&bus_lock);

	bad = shape;
	bad.rows = 51;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.columns = 0;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.columns = 7;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.columns = 18;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.frame_rate_hz = 0;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.frame_rate_hz = 47000;
	bad.clock_hz = 50U * 8U * 47000U;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.clock_hz = 19200001;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.mclk_hz = 0;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.mclk_hz = 4800000;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	bad = shape;
	bad.mclk_hz = 14400000;
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &bad), EINVAL);

	CHECK_EQ_INT(sdw_cdns_setup(NULL, &shape), EINVAL);
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, NULL), EINVAL);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(sdwmodel_trace_count(&model), before);
	world_free();
}

/*
 * The waits of the start-up: a commit that takes 120 us, one that takes
 * exactly the 500 us budget, one that takes longer, and a reset bit that
 * takes 3.5 ms, 10 ms, or never clears.
 */
static void
test_setup_waits(void)
{
	int error;

	/* Three commits of 120 us each, polled every 50 us: 150 us apiece. */
	world_init();
	model.update_delay_us = 120;
	started();
	CHECK_EQ_U64(elapsed_us(), 450U);
	world_free();

	/* A commit that finishes exactly at the budget is accepted. */
	world_init();
	model.update_delay_us = 500;
	started();
	CHECK_EQ_U64(elapsed_us(), 1500U);
	CHECK_EQ_U32(fake_log_count("not committed"), 0);
	world_free();

	/* One that finishes after it times out at 500 us and says so. */
	world_init();
	model.update_delay_us = 520;
	mutex_lock(&bus_lock);
	error = sdw_cdns_setup(&cdns, &shape);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U64(elapsed_us(), 500U);
	CHECK_EQ_U32(fake_log_count("sdw: link 0 soft reset not committed\n"), 1);
	CHECK(!model.running);
	world_free();

	/* A commit that never ends times out too. */
	world_init();
	model.update_stuck = 1;
	mutex_lock(&bus_lock);
	error = sdw_cdns_setup(&cdns, &shape);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U64(elapsed_us(), 500U);
	world_free();

	/* A hardware reset bit that clears after 3.5 ms is polled every ms. */
	world_init();
	model.hw_reset_delay_us = 3500;
	started();
	CHECK_EQ_U64(elapsed_us(), 4000U);
	CHECK_EQ_U32(fake_log_count("reset bits"), 0);
	world_free();

	/* One that clears exactly at the 10 ms budget is accepted. */
	world_init();
	model.hw_reset_delay_us = 10000;
	started();
	CHECK_EQ_U64(elapsed_us(), 10000U);
	CHECK_EQ_U32(fake_log_count("reset bits"), 0);
	world_free();

	/* One that never clears is logged and start-up still succeeds. */
	world_init();
	model.hw_reset_stuck = 1;
	mutex_lock(&bus_lock);
	error = sdw_cdns_setup(&cdns, &shape);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U64(elapsed_us(), 10000U);
	CHECK_EQ_U32(fake_log_count("sdw: link 0 reset bits 0x10\n"), 1);
	CHECK_EQ_U32(fake_log_count("sdw: link 0 up"), 1);
	world_free();
}

/*
 * A bit that should have cleared by itself and did not is logged; the
 * start-up goes on.
 */
static void
test_setup_stuck_bits(void)
{
	world_init();

	/* The IP software reset bit and the clock stop clear bit stay set. */
	sdwmodel_poke(&model, IP, IP_CONTROL, 0x00000121U);
	sdwmodel_poke(&model, BASE, B_CONTROL, 0x00000004U);
	started();
	CHECK_EQ_U32(fake_log_count("sdw: link 0 reset bits 0x24\n"), 1);
	CHECK_EQ_U32(fake_log_count("sdw: link 0 up"), 1);
	world_free();
}

/*
 * Every public function checks the lock on entry and touches nothing without
 * it.
 */
static void
test_lock_checks(void)
{
	struct sdw_cdns_events events;
	uint32_t words[1];
	uint32_t responses[1];
	size_t before;

	world_init();
	started();
	before = sdwmodel_trace_count(&model);
	words[0] = 0x20000000U;

	fake_expect_begin();
	CHECK_EQ_INT(sdw_cdns_setup(&cdns, &shape), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);

	fake_expect_begin();
	sdw_cdns_stop(&cdns);
	CHECK_EQ_U32(fake_expect_end(), 1);

	fake_expect_begin();
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, responses), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);

	fake_expect_begin();
	CHECK_EQ_U32(sdw_cdns_slave_status(&cdns), 0U);
	CHECK_EQ_U32(fake_expect_end(), 1);

	fake_expect_begin();
	CHECK_EQ_INT(sdw_cdns_service(&cdns, &events), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);

	fake_expect_begin();
	CHECK_EQ_INT(sdw_cdns_pdi_config(&cdns, 2, 2, 0), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);

	fake_expect_begin();
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, NULL, 0), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);

	fake_expect_begin();
	sdw_cdns_channel_enable(&cdns, 2, 0, 3);
	CHECK_EQ_U32(fake_expect_end(), 1);

	fake_expect_begin();
	CHECK_EQ_U32(sdw_cdns_active_bank(&cdns), 0U);
	CHECK_EQ_U32(fake_expect_end(), 1);

	/* Nothing was read or written. */
	CHECK_EQ_INT(sdwmodel_trace_count(&model), before);
	world_free();
}

/*
 * The model refuses what the design forbids.  These checks show the model
 * itself catches each fault, so a driver test that passes means something.
 */
static void
test_model_rules(void)
{
	const struct drv_ace_io *io;
	uint32_t word;

	world_init();
	io = sdwmodel_io(&model);

	/* A command before the manager was started. */
	fake_expect_begin();
	io->write32(io->context, WINDOW + 0x4000U + IP_FIFO, 0x20000000U);
	CHECK(fake_expect_end() >= 1);
	world_free();

	/* A start-up step before the soft reset. */
	world_init();
	io = sdwmodel_io(&model);
	fake_expect_begin();
	io->write32(io->context, WINDOW + B_CLK0, 1);
	CHECK_EQ_U32(fake_expect_end(), 1);
	world_free();

	/* The clock registers after the command flush: out of order. */
	world_init();
	io = sdwmodel_io(&model);
	io->write32(io->context, WINDOW + B_CONTROL, 0x40);
	io->write32(io->context, WINDOW + B_UPDATE, 1);
	io->write32(io->context, WINDOW + B_CLK0, 1);
	io->write32(io->context, WINDOW + B_CONTROL, 0x80);
	fake_expect_begin();
	io->write32(io->context, WINDOW + B_SSP0, 12);
	CHECK_EQ_U32(fake_expect_end(), 1);
	world_free();

	/* MMASTER in the IP configuration. */
	world_init();
	io = sdwmodel_io(&model);
	io->write32(io->context, WINDOW + B_CONTROL, 0x40);
	fake_expect_begin();
	io->write32(io->context, WINDOW + 0x4000U + IP_CONFIG, 0x80);
	CHECK_EQ_U32(fake_expect_end(), 1);
	world_free();

	/* The response watermark in the interrupt mask. */
	world_init();
	io = sdwmodel_io(&model);
	fake_expect_begin();
	io->write32(io->context, WINDOW + B_INTMASK, 0x4);
	CHECK(fake_expect_end() >= 1);
	world_free();

	/* A commit before the steps it commits were taken. */
	world_init();
	io = sdwmodel_io(&model);
	io->write32(io->context, WINDOW + B_CONTROL, 0x40);
	io->write32(io->context, WINDOW + B_UPDATE, 1);
	fake_expect_begin();
	io->write32(io->context, WINDOW + B_CLK0, 1);
	io->write32(io->context, WINDOW + B_UPDATE, 1);
	CHECK_EQ_U32(fake_expect_end(), 1);
	world_free();

	/* Widths: the manager's registers are 32 bit only. */
	world_init();
	io = sdwmodel_io(&model);
	fake_expect_begin();
	(void)io->read8(io->context, WINDOW + B_CONTROL);
	io->write16(io->context, WINDOW + B_CONTROL, 1);
	CHECK_EQ_U32(fake_expect_end(), 2);

	/* A register in the wrong space is not there. */
	fake_expect_begin();
	word = io->read32(io->context, WINDOW + 0x4000U + B_FIFOSTAT);
	CHECK_EQ_U32(word, 0U);
	word = io->read32(io->context, WINDOW + IP_FIFO);
	CHECK_EQ_U32(word, 0U);
	CHECK_EQ_U32(fake_expect_end(), 2);

	/* Reading the response FIFO with nothing ready. */
	fake_expect_begin();
	(void)io->read32(io->context, WINDOW + 0x4000U + IP_FIFO);
	CHECK_EQ_U32(fake_expect_end(), 1);

	/* The status registers are read only. */
	fake_expect_begin();
	io->write32(io->context, WINDOW + B_FIFOSTAT, 1);
	io->write32(io->context, WINDOW + B_SLAVE_STAT, 1);
	CHECK_EQ_U32(fake_expect_end(), 2);
	world_free();
}

/* Tells whether an access is a read of the response window. */
static int
is_response_read(
	const struct sdwmodel_access *access)
{
	if (access->space != IP || access->write)
		return 0;
	if (access->offset < IP_FIFO || access->offset >= IP_FIFO + 0x28U)
		return 0;
	return 1;
}

static unsigned
fifolevel_writes(
	size_t from,
	uint32_t *values,
	unsigned max)
{
	struct write_record all[200];
	unsigned count;
	unsigned index;
	unsigned found;

	count = writes_since(from, all, 200);
	found = 0;
	for (index = 0; index < count && index < 200; index++) {
		if (all[index].space == BASE && all[index].offset == B_FIFOLEVEL) {
			if (found < max)
				values[found] = all[index].value;
			found++;
		}
	}
	return found;
}

static void
attach_codec(
	unsigned slot,
	unsigned number)
{
	sdwmodel_attach(&model, slot, codec_id);
	model.peripheral[slot].device_number = (uint8_t)number;
}

static void
build_read(
	uint32_t *word,
	unsigned dev,
	unsigned address)
{
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, dev, address, 0, 0, word), 0);
}

/*
 * A batch of six reads of the identification bytes: the responses carry the
 * bytes, the FIFO level is written only when the batch length changes, the
 * wait is a busy wait and ends when the last response arrives.
 */
static void
test_xfer_batch(void)
{
	static const uint32_t want[6] = {
		0x3001U, 0x0101U, 0xFA01U, 0x4201U, 0x4301U, 0x0101U
	};
	uint32_t words[8];
	uint32_t responses[8];
	uint32_t levels[8];
	uint8_t data[8];
	size_t before;
	unsigned index;
	unsigned count;

	world_init();
	started();
	attach_codec(0, 1);
	before = sdwmodel_trace_count(&model);

	for (index = 0; index < 6; index++)
		build_read(&words[index], 1, 0x50 + index);

	/* The first batch of six: the level is 2, so it is written. */
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 6, responses), 0);
	mutex_unlock(&bus_lock);
	for (index = 0; index < 6; index++)
		CHECK_EQ_U32(responses[index], want[index]);
	CHECK_EQ_INT(sdw_cmd_result(responses, 6, data), 0);
	CHECK_EQ_U32(data[0], 0x30U);
	CHECK_EQ_U32(data[5], 0x01U);

	/* The command words reached the FIFO as built, in order. */
	CHECK_EQ_U32(sdwmodel_command_count(&model), 6U);
	for (index = 0; index < 6; index++)
		CHECK_EQ_U32(sdwmodel_command_word(&model, index), words[index]);

	/* Six responses at 21 us each, polled every 2 us: 126 us. */
	CHECK_EQ_U64(elapsed_us(), 126U);
	CHECK_EQ_U32(model.spin_calls, 63U);
	CHECK_EQ_U32(model.sleep_calls, 0U);
	CHECK_EQ_U32(fake_log_count("sdw: cmd batch 0 words 6 avail 6 in 126 us\n"), 1);
	CHECK_EQ_U32(sdwmodel_rx_ready(&model), 0U);

	/* A second batch of the same length writes no level. */
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 6, responses), 0);
	mutex_unlock(&bus_lock);

	/* A shorter one writes the new level. */
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 3, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(responses[2], 0xFA01U);

	/* The levels written were 6 and then 3, and nothing else. */
	count = fifolevel_writes(before, levels, 8);
	CHECK_EQ_INT(count, 2);
	CHECK_EQ_U32(levels[0], 6U);
	CHECK_EQ_U32(levels[1], 3U);
	CHECK_EQ_U32(cdns.fifo_level, 3U);

	/* Only the first eight batches are logged. */
	for (index = 0; index < 10; index++) {
		mutex_lock(&bus_lock);
		CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 3, responses), 0);
		mutex_unlock(&bus_lock);
	}
	CHECK_EQ_U32(fake_log_count("sdw: cmd batch"), 8U);
	CHECK_EQ_U32(cdns.batches, 13U);
	CHECK_EQ_U32(fake_failures(), 0U);
	world_free();
}

/*
 * The batch limits and the answers a batch can get from a peripheral.
 */
static void
test_xfer_answers(void)
{
	uint32_t words[8];
	uint32_t responses[8];
	uint32_t word;
	uint8_t data[8];
	size_t before;

	world_init();
	started();
	attach_codec(0, 1);
	sdwmodel_attach(&model, 1, codec_id);
	model.peripheral[1].device_number = 2;
	model.peripheral[1].nak_count = 1;
	sdwmodel_attach(&model, 2, codec_id);
	model.peripheral[2].device_number = 3;
	model.peripheral[2].silent_count = 1;

	/* A write then a read of the same register on device 1. */
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_WRITE, 1, 0x1234, 0x56, 1, &words[0]), 0);
	build_read(&words[1], 1, 0x1234);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 2, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(responses[0], 0x0001U);
	CHECK_EQ_U32(responses[1], 0x5601U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, 0), 0xB1123456U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, 1), 0x21123400U);

	/* A refusing peripheral answers with a negative acknowledge. */
	build_read(&words[0], 2, 0x50);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(responses[0], 0x0002U);
	CHECK_EQ_INT(sdw_cmd_result(responses, 1, data), EIO);

	/* A silent peripheral does not answer at all. */
	build_read(&words[0], 3, 0x50);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(responses[0], 0x0000U);
	CHECK_EQ_INT(sdw_cmd_result(responses, 1, data), ENODATA);

	/* A broadcast write is not acknowledged, which is normal. */
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_WRITE, 15, 0x60, 0x0B, 1, &word), 0);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, &word, 1, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(sdw_cmd_result(responses, 1, data), ENODATA);

	/* An unattached device number is silent. */
	build_read(&words[0], 9, 0x50);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(responses[0], 0U);

	/* A full batch of eight is allowed. */
	build_read(&words[0], 1, 0x50);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, responses), 0);
	mutex_unlock(&bus_lock);
	{
		unsigned index;

		for (index = 0; index < 8; index++)
			build_read(&words[index], 1, 0x50 + index);
	}
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 8, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(responses[0], 0x3001U);

	/* Bad arguments touch nothing. */
	before = sdwmodel_trace_count(&model);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 0, responses), EINVAL);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 9, responses), EINVAL);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, NULL, 1, responses), EINVAL);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, NULL), EINVAL);
	CHECK_EQ_INT(sdw_cdns_xfer(NULL, words, 1, responses), EINVAL);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(sdwmodel_trace_count(&model), before);
	CHECK_EQ_U32(fake_failures(), 0U);
	world_free();
}

/*
 * The wait: a busy wait for 400 us and then a sleep of 100 us, and the
 * deadline of 10 ms.  A response that comes in the last step before the
 * deadline is taken; one that never comes times out at 10 ms.
 */
static void
test_xfer_timing(void)
{
	uint32_t words[1];
	uint32_t responses[1];
	int error;

	world_init();
	started();
	attach_codec(0, 1);
	build_read(&words[0], 1, 0x50);

	/*
	 * A response ready at 5000 + 21 us: the busy wait covers 0 to 398 us
	 * (200 steps of 2), then sleeps from 400 us by 100 us: reads at 500,
	 * 600 and so on until 5100 us, 47 sleeps.
	 */
	model.latency_us = 5000;
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U64(elapsed_us(), 5100U);
	CHECK_EQ_U32(model.spin_calls, 200U);
	CHECK_EQ_U32(model.sleep_calls, 47U);
	CHECK_EQ_U32(fake_log_count("sdw: cmd batch 0 words 1 avail 1 in 5100 us\n"), 1);
	world_free();

	/*
	 * A response ready at 9960 us is there at the read at 10000 us, which
	 * is the deadline: the deadline must not be checked before the read.
	 */
	world_init();
	started();
	attach_codec(0, 1);
	build_read(&words[0], 1, 0x50);
	model.latency_us = 9939;
	mutex_lock(&bus_lock);
	error = sdw_cdns_xfer(&cdns, words, 1, responses);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U64(elapsed_us(), 10000U);
	CHECK_EQ_U32(responses[0], 0x3001U);
	CHECK_EQ_U32(cdns.timeouts, 0U);
	world_free();

	/*
	 * The reads of the status: 200 busy-wait reads (0 to 398 us in steps
	 * of 2), then one every 100 us from 400 to 10000 us (97 reads), and
	 * the status read before the words were written makes 298; the read
	 * after the deadline is the 299th.  A response that is shown from the
	 * 299th read on is taken, one from the 300th on is too late.
	 */
	world_init();
	started();
	attach_codec(0, 1);
	build_read(&words[0], 1, 0x50);
	model.ready_on_read = 299;
	model.fifostat_reads = 0;
	mutex_lock(&bus_lock);
	error = sdw_cdns_xfer(&cdns, words, 1, responses);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(responses[0], 0x3001U);
	CHECK_EQ_U64(elapsed_us(), 10000U);
	CHECK_EQ_U32(model.fifostat_reads, 299U);
	world_free();

	world_init();
	started();
	attach_codec(0, 1);
	build_read(&words[0], 1, 0x50);
	model.ready_on_read = 300;
	model.fifostat_reads = 0;
	mutex_lock(&bus_lock);
	error = sdw_cdns_xfer(&cdns, words, 1, responses);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U32(model.fifostat_reads, 299U);
	world_free();

	/* A response ready at 10050 us is too late: timeout at 10 ms. */
	world_init();
	started();
	attach_codec(0, 1);
	build_read(&words[0], 1, 0x50);
	model.latency_us = 10029;
	mutex_lock(&bus_lock);
	error = sdw_cdns_xfer(&cdns, words, 1, responses);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U64(elapsed_us(), 10000U);
	CHECK_EQ_U32(cdns.timeouts, 1U);
	CHECK_EQ_U32(fake_log_count("sdw: cmd batch"), 0U);
	world_free();
}

/*
 * After a timeout both FIFOs are emptied: the late response is drained or
 * flushed, the flush bit is written and committed.  A response that arrives
 * even later is read and thrown away by the next batch, which then gets its
 * own response, and the throwing away is logged only at counts 1, 2, 4.
 */
static void
test_xfer_timeout_and_stale(void)
{
	uint32_t words[2];
	uint32_t responses[2];
	struct write_record got[200];
	const struct sdwmodel_access *access;
	size_t before;
	size_t index;
	unsigned count;
	unsigned flushes;
	unsigned reads;
	unsigned round;
	int error;

	world_init();
	started();
	attach_codec(0, 1);
	build_read(&words[0], 1, 0x50);
	build_read(&words[1], 1, 0x51);

	/* No response within 10 ms. */
	flushes = model.flushes;
	before = sdwmodel_trace_count(&model);
	model.latency_us = 20000;
	mutex_lock(&bus_lock);
	error = sdw_cdns_xfer(&cdns, words, 2, responses);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U64(elapsed_us(), 10000U);
	CHECK_EQ_U32(cdns.timeouts, 1U);

	/* The cleanup is the flush bit then its commit, the last two writes. */
	count = writes_since(before, got, 200);
	CHECK(count >= 2);
	CHECK_EQ_U32(got[count - 2].offset, B_CONTROL);
	CHECK_EQ_U32(got[count - 2].value, 0x00000080U);
	CHECK_EQ_U32(got[count - 1].offset, B_UPDATE);
	CHECK_EQ_U32(got[count - 1].value, 0x00000001U);

	/* The FIFO is empty and the model flushed once. */
	CHECK_EQ_U32(model.flushes, flushes + 1U);
	CHECK_EQ_U32(model.rx_count, 0U);

	/* A response that was in flight and shows up after the flush. */
	model.latency_us = 0;
	for (round = 1; round <= 4; round++) {
		sdwmodel_inject_response(&model, 0x00007701U, 500, 1);
		fake_clock_advance_us(1000);
		CHECK_EQ_U32(sdwmodel_rx_ready(&model), 1U);

		before = sdwmodel_trace_count(&model);
		mutex_lock(&bus_lock);
		error = sdw_cdns_xfer(&cdns, words, 1, responses);
		mutex_unlock(&bus_lock);
		CHECK_EQ_INT(error, 0);

		/* The batch has its own response, not the stale one. */
		CHECK_EQ_U32(responses[0], 0x3001U);
		CHECK_EQ_U32(cdns.stale_responses, round);

		/*
		 * The status was read first, the one stale word was read from
		 * the FIFO before any command word was written.
		 */
		reads = 0;
		for (index = before; index < sdwmodel_trace_count(&model); index++) {
			access = sdwmodel_trace_at(&model, index);
			if (access->space == IP && access->write)
				break;
			if (is_response_read(access))
				reads++;
		}
		CHECK_EQ_U32(reads, 1U);
		access = sdwmodel_trace_at(&model, before);
		CHECK_EQ_U32(access->offset, B_FIFOSTAT);
	}

	/* Logged at the first, second and fourth, not the third. */
	CHECK_EQ_U32(fake_log_count("sdw: stale 1 responses\n"), 3U);
	CHECK_EQ_U32(fake_failures(), 0U);
	world_free();
}

/*
 * A batch that finds nothing waiting reads nothing before it writes.
 */
static void
test_xfer_clean_start(void)
{
	uint32_t words[1];
	uint32_t responses[1];
	const struct sdwmodel_access *access;
	size_t before;
	size_t index;

	world_init();
	started();
	attach_codec(0, 1);
	build_read(&words[0], 1, 0x50);
	before = sdwmodel_trace_count(&model);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, responses), 0);
	mutex_unlock(&bus_lock);

	/* The first access is the status; before the first write no FIFO read. */
	access = sdwmodel_trace_at(&model, before);
	CHECK_EQ_U32(access->offset, B_FIFOSTAT);
	CHECK_EQ_U32(access->write, 0U);
	for (index = before; index < sdwmodel_trace_count(&model); index++) {
		access = sdwmodel_trace_at(&model, index);
		if (access->write)
			break;
		CHECK(!is_response_read(access));
	}
	CHECK_EQ_U32(cdns.stale_responses, 0U);
	CHECK_EQ_U32(fake_log_count("sdw: stale"), 0U);
	world_free();
}

/*
 * The status runs past the batch by two words: the extra words are read and
 * thrown away, and the next batch finds nothing stale.
 */
static void
test_xfer_extra_words(void)
{
	uint32_t words[4];
	uint32_t responses[4];
	size_t before;
	size_t index;
	unsigned reads;
	unsigned round;

	world_init();
	started();
	attach_codec(0, 1);
	for (index = 0; index < 4; index++)
		build_read(&words[index], 1, 0x50 + (unsigned)index);

	sdwmodel_pad_after(&model, 4, 2);
	before = sdwmodel_trace_count(&model);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 4, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(responses[0], 0x3001U);
	CHECK_EQ_U32(responses[3], 0x4201U);

	/* Four responses and two extra words were read. */
	reads = 0;
	for (index = before; index < sdwmodel_trace_count(&model); index++) {
		if (is_response_read(sdwmodel_trace_at(&model, index)))
			reads++;
	}
	CHECK_EQ_U32(reads, 6U);
	CHECK_EQ_U32(fake_log_count("sdw: cmd batch 0 words 4 avail 6 in 84 us\n"), 1);
	CHECK_EQ_U32(sdwmodel_rx_ready(&model), 0U);

	/* The next batches see an empty FIFO. */
	for (round = 0; round < 3; round++) {
		mutex_lock(&bus_lock);
		CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 4, responses), 0);
		mutex_unlock(&bus_lock);
	}
	CHECK_EQ_U32(cdns.stale_responses, 0U);
	CHECK_EQ_U32(fake_failures(), 0U);
	world_free();
}

/*
 * A batch where no peripheral and no manager answers: the responses are
 * dropped and the batch times out at 10 ms.
 */
static void
test_xfer_dropped(void)
{
	uint32_t words[1];
	uint32_t responses[1];
	unsigned flushes;
	int error;

	world_init();
	started();
	attach_codec(0, 1);
	build_read(&words[0], 1, 0x50);
	flushes = model.flushes;
	model.drop_responses = 1;
	mutex_lock(&bus_lock);
	error = sdw_cdns_xfer(&cdns, words, 1, responses);
	mutex_unlock(&bus_lock);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U64(elapsed_us(), 10000U);
	CHECK_EQ_U32(model.flushes, flushes + 1U);

	/* The next batch works. */
	model.drop_responses = 0;
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_xfer(&cdns, words, 1, responses), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(responses[0], 0x3001U);
	world_free();
}

/*
 * Servicing the interrupts: nothing pending, error causes counted and
 * logged at counts 1, 2 and 4, and a peripheral status change cleared in
 * the designed order with the status read afterwards.
 */
static void
test_service(void)
{
	struct sdw_cdns_events events;
	struct write_record got[20];
	size_t before;
	unsigned count;
	unsigned round;

	world_init();
	started();

	/* Nothing pending: one read, no write. */
	before = sdwmodel_trace_count(&model);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_service(&cdns, &events), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(events.intstat, 0U);
	CHECK_EQ_U32(events.slave_event, 0U);
	CHECK_EQ_INT(sdwmodel_trace_count(&model) - before, 1);
	CHECK_EQ_U32(sdwmodel_trace_at(&model, before)->offset, B_INTSTAT);

	/* A parity error: counted, logged, cleared by one write of its bits. */
	sdwmodel_raise(&model, 0x80000100U);
	before = sdwmodel_trace_count(&model);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_service(&cdns, &events), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(events.intstat, 0x80000100U);
	CHECK_EQ_U32(events.parity, 1U);
	CHECK_EQ_U32(events.ctrl_clash, 0U);
	CHECK_EQ_U32(events.data_clash, 0U);
	CHECK_EQ_U32(events.slave_event, 0U);
	CHECK_EQ_U32(cdns.parity_errors, 1U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_INTSTAT), 0U);
	count = writes_since(before, got, 20);
	CHECK_EQ_INT(count, 1);
	CHECK_EQ_U32(got[0].offset, B_INTSTAT);
	CHECK_EQ_U32(got[0].value, 0x80000100U);
	CHECK_EQ_U32(fake_log_count("sdw: parity error 1\n"), 1);

	/* Both clashes at once; repeated four times: logs at 1, 2 and 4. */
	for (round = 1; round <= 4; round++) {
		sdwmodel_raise(&model, 0x80000600U);
		mutex_lock(&bus_lock);
		CHECK_EQ_INT(sdw_cdns_service(&cdns, &events), 0);
		mutex_unlock(&bus_lock);
		CHECK_EQ_U32(events.ctrl_clash, 1U);
		CHECK_EQ_U32(events.data_clash, 1U);
		CHECK_EQ_U32(cdns.ctrl_clashes, round);
		CHECK_EQ_U32(cdns.data_clashes, round);
	}
	CHECK_EQ_U32(fake_log_count("sdw: control clash"), 3U);
	CHECK_EQ_U32(fake_log_count("sdw: control clash 3\n"), 0U);
	CHECK_EQ_U32(fake_log_count("sdw: control clash 4\n"), 1U);
	CHECK_EQ_U32(fake_log_count("sdw: data clash"), 3U);

	/* A cause that needs no action (the response watermark) is cleared. */
	sdwmodel_raise(&model, 0x80000004U);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_service(&cdns, &events), 0);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_INTSTAT), 0U);
	CHECK_EQ_U32(events.parity, 0U);

	CHECK_EQ_INT(sdw_cdns_service(&cdns, NULL), EINVAL);
	CHECK_EQ_U32(fake_failures(), 0U);
	world_free();
}

static void
test_service_slave(void)
{
	struct sdw_cdns_events events;
	struct write_record got[20];
	const struct sdwmodel_access *access;
	size_t before;
	size_t index;
	unsigned count;

	world_init();
	started();

	/* Device 0 is attached and device 3 raises an alert. */
	sdwmodel_attach(&model, 0, codec_id);
	sdwmodel_attach(&model, 1, codec_id);
	model.peripheral[1].device_number = 3;
	model.peripheral[1].alert = 1;

	/* The attach cause of device 0 and its per-peripheral cause. */
	sdwmodel_raise(&model, 0x80002000U);
	sdwmodel_raise_slave(&model, 0, 0x00000002U);
	before = sdwmodel_trace_count(&model);
	mutex_lock(&bus_lock);
	CHECK_EQ_INT(sdw_cdns_service(&cdns, &events), 0);
	mutex_unlock(&bus_lock);

	/* Device 0 state 1 in bits 1:0, device 3 state 2 in bits 7:6. */
	CHECK_EQ_U32(events.slave_event, 1U);
	CHECK_EQ_U32(events.slave_status, 0x00000081U);
	CHECK_EQ_U32(events.intstat, 0x80002000U);

	/* Everything is cleared. */
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_INTSTAT), 0U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_SIS0), 0U);

	/*
	 * The order: read the cause, clear the status cause bit, read and
	 * clear the two per-peripheral registers, read the status, clear what
	 * is left of the cause.
	 */
	count = 0;
	for (index = before; index < sdwmodel_trace_count(&model); index++) {
		access = sdwmodel_trace_at(&model, index);
		got[count].space = access->space;
		got[count].offset = access->offset;
		got[count].value = access->value;
		count++;
	}
	CHECK_EQ_INT(count, 8);
	CHECK_EQ_U32(got[0].offset, B_INTSTAT);
	CHECK_EQ_U32(got[1].offset, B_INTSTAT);
	CHECK_EQ_U32(got[1].value, 0x00002000U);
	CHECK_EQ_U32(got[2].offset, B_SIS0);
	CHECK_EQ_U32(got[3].offset, B_SIS0);
	CHECK_EQ_U32(got[3].value, 0x00000002U);
	CHECK_EQ_U32(got[4].offset, B_SIS1);
	CHECK_EQ_U32(got[5].offset, B_SIS1);
	CHECK_EQ_U32(got[6].offset, B_SLAVE_STAT);
	CHECK_EQ_U32(got[7].offset, B_INTSTAT);
	CHECK_EQ_U32(got[7].value, 0x80000000U);

	/* The status alone is also readable on request. */
	mutex_lock(&bus_lock);
	CHECK_EQ_U32(sdw_cdns_slave_status(&cdns), 0x00000081U);
	mutex_unlock(&bus_lock);
	CHECK_EQ_U32(fake_failures(), 0U);
	world_free();
}

/*
 * Stopping masks the manager causes and then the per-peripheral causes.
 */
static void
test_stop(void)
{
	struct write_record got[10];
	size_t before;
	unsigned count;

	world_init();
	started();
	before = sdwmodel_trace_count(&model);
	mutex_lock(&bus_lock);
	sdw_cdns_stop(&cdns);
	mutex_unlock(&bus_lock);
	count = writes_since(before, got, 10);
	CHECK_EQ_INT(count, 3);
	CHECK_EQ_U32(got[0].offset, B_INTMASK);
	CHECK_EQ_U32(got[0].value, 0U);
	CHECK_EQ_U32(got[1].offset, B_SIM0);
	CHECK_EQ_U32(got[1].value, 0U);
	CHECK_EQ_U32(got[2].offset, B_SIM1);
	CHECK_EQ_U32(got[2].value, 0U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, B_INTMASK), 0U);
	CHECK_EQ_U32(fake_failures(), 0U);
	world_free();
}

/*
 * A second start-up after a stop begins with the soft reset again and is
 * accepted by the model's order check.
 */
static void
test_restart(void)
{
	world_init();
	started();
	mutex_lock(&bus_lock);
	sdw_cdns_stop(&cdns);
	mutex_unlock(&bus_lock);
	started();
	CHECK_EQ_U32(fake_failures(), 0U);
	CHECK(model.running);
	CHECK_EQ_U32(fake_log_count("sdw: link 0 up"), 2U);
	world_free();
}

/*
 * The data port registers of the manager: what is written for a layout, the
 * limits of each field (the value at the limit goes through and the next one
 * is refused with no access), and the calls with no manager.
 *
 * Port 2 of bank 0 has its configuration at 0x200, the channel enable at
 * 0x204, the sample interval at 0x208, the offsets at 0x20C and the columns
 * at 0x210; bank 1 is 0x18 higher.  A word length of 16 is the code 15 in
 * bits 12:8 (0xF00), a column block 6 to 7 is (6 << 4) | 7 = 0x67, and an
 * interval of 400 is written as 399.
 */
static void
test_ports(void)
{
	struct sdw_dp_layout layout;
	struct sdw_dp_layout good;
	size_t before;

	world_init();
	sdwmodel_allow(&model, BASE, 0x100U, 0x900U);
	sdwmodel_allow(&model, BASE, 0x1100U, 0x1200U);
	started();

	memset(&good, 0, sizeof(good));
	good.manager_port = 2;
	good.peripheral_port = 5;
	good.channels = 2;
	good.bits = 16;
	good.hstart = 6;
	good.hstop = 7;
	good.offset = 33;
	good.sample_interval = 400;

	mutex_lock(&bus_lock);

	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &good, 0), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x200U) & 0x1FFFU, 0x0F00U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x208U), 399U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x20CU), 33U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x210U), 0x67U);

	/* The columns 0 to 15 are the most a block can span: the fields are four bits wide. */
	layout = good;
	layout.hstart = 0;
	layout.hstop = 15;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x210U), 0x0FU);
	layout.hstart = 15;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x210U), 0xFFU);

	/* The 32 bits and the interval of 65536 and the offset of 65535 are the largest. */
	layout = good;
	layout.bits = 32;
	layout.sample_interval = 0x10000U;
	layout.offset = 0xFFFFU;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 1), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x218U) & 0x1FFFU, 0x1F00U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x220U), 0xFFFFU);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x224U), 0xFFFFU);

	/* One past each of those is refused, and nothing is accessed. */
	before = sdwmodel_trace_count(&model);
	layout = good;
	layout.hstart = 7;
	layout.hstop = 16;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = good;
	layout.hstart = 15;
	layout.hstop = 16;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = good;
	layout.hstart = 0;
	layout.hstop = 17;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = good;
	layout.bits = 33;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = good;
	layout.sample_interval = 0x10001U;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = good;
	layout.offset = 0x10000U;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 15, &good, 0), EINVAL);
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &good, 2), EINVAL);
	CHECK_EQ_INT(sdwmodel_trace_count(&model), before);

	/* The manager's port 14 is the last. */
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 14, &good, 0), 0);

	/* The channel enable of port 2: bank 0 at 0x204, bank 1 at 0x21C. */
	sdw_cdns_channel_enable(&cdns, 2, 0, 0x81);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x204U), 0x81U);
	sdw_cdns_channel_enable(&cdns, 2, 1, 0x42);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x21CU), 0x42U);

	mutex_unlock(&bus_lock);

	/* A missing manager is refused or ignored without a fault, whatever the call. */
	before = sdwmodel_trace_count(&model);
	CHECK_EQ_U32(sdw_cdns_active_bank(NULL), 0U);
	CHECK_EQ_INT(sdw_cdns_port_write(NULL, 2, &good, 0), EINVAL);
	CHECK_EQ_INT(sdw_cdns_pdi_config(NULL, 2, 2, 0), EINVAL);
	sdw_cdns_channel_enable(NULL, 2, 0, 3);
	CHECK_EQ_INT(sdwmodel_trace_count(&model), before);
	CHECK_EQ_U32(fake_log_count("ace: assert"), 0U);

	/* Without the lock the bank and the enables are not touched and the assertion is logged. */
	fake_expect_begin();
	sdw_cdns_channel_enable(&cdns, 2, 0, 0x11);
	CHECK_EQ_U32(fake_expect_end(), 1);
	fake_expect_begin();
	CHECK_EQ_U32(sdw_cdns_active_bank(&cdns), 0U);
	CHECK_EQ_U32(fake_expect_end(), 1);
	fake_expect_begin();
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &good, 0), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);
	CHECK_EQ_INT(sdwmodel_trace_count(&model), before);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x204U), 0x81U);
	world_free();
}

typedef void (*test_function_t)(void);

struct test_case {
	const char *name;
	test_function_t run;
};

static const struct test_case cases[] = {
	{ "setup-order", test_setup_order },
	{ "setup-shapes", test_setup_shapes },
	{ "setup-waits", test_setup_waits },
	{ "setup-stuck-bits", test_setup_stuck_bits },
	{ "lock-checks", test_lock_checks },
	{ "model-rules", test_model_rules },
	{ "xfer-batch", test_xfer_batch },
	{ "xfer-answers", test_xfer_answers },
	{ "xfer-timing", test_xfer_timing },
	{ "xfer-timeout-and-stale", test_xfer_timeout_and_stale },
	{ "xfer-clean-start", test_xfer_clean_start },
	{ "xfer-extra-words", test_xfer_extra_words },
	{ "xfer-dropped", test_xfer_dropped },
	{ "service", test_service },
	{ "service-slave", test_service_slave },
	{ "stop", test_stop },
	{ "restart", test_restart },
	{ "ports", test_ports }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-cdns: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}
