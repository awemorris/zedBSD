/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the codec's SPI master: its set-up, and the transfers that
 * carry a frame to a speaker amplifier, against the SoundWire manager model
 * with the codec behind it and the model of the SPI master on the codec.
 *
 * The expected register writes are worked out by hand from the master's
 * registers (addresses in hex):
 *   - the set-up writes the two FIFO block sizes (16224 and 16228) with 15,
 *     the watchdog (16018) with 0, the stall enable (16024) with 0x10000 and
 *     the clock divider (16004) with 3, sets the function bit of GPIO1 (6040,
 *     which read 0, becomes 1), raises the pin's level (6034, which read 1
 *     for an input, becomes 0x101) and then makes it an output (0x100),
 *     frees the master's own select (16014) and enables the block (10104);
 *   - a transfer to chip select 0 moves the master's own select to the one
 *     that has no pin (16010 = 1) and pulls GPIO1 low (6034 = 0), and gives
 *     the pin back at the end (6034 = 0x100); a transfer to chip select 1
 *     selects the master's own (16010 = 0) and forces it (16014 = 1), and
 *     clears the force at the end (16014 = 0);
 *   - a write phase writes the command 0 to 16208, the length minus one to
 *     1620C, starts with 16200 = 1, fills TX_DATA (16400) with the words of
 *     the block, the first byte lowest, and ends the block with 1622C = 1;
 *   - a read phase writes the command 1 to 16208, the length minus one to
 *     16220, starts with 16200 = 1, reads RX_DATA (16600) and ends the block
 *     with 1622C = 0x10;
 *   - a block is 16 bytes, so 40 bytes are three blocks of 4, 4 and 2
 *     words.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "ampmodel.h"
#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

#include "ace-internal.h"

#define WINDOW		0x30100U

#define R_TRAN_CONFIG6	0x00016224U
#define R_TRAN_CONFIG7	0x00016228U
#define R_SPI_CONFIG3	0x00016018U
#define R_SPI_CONFIG4	0x00016024U
#define R_CLK_CONFIG1	0x00016004U
#define R_GPIO_FN_SEL	0x00006040U
#define R_GPIO_CTRL1	0x00006034U
#define R_SPI_CONFIG1	0x00016010U
#define R_SPI_CONFIG2	0x00016014U
#define R_BLOCK_EN2	0x00010104U
#define R_TRAN_CONFIG1	0x00016200U
#define R_TRAN_CONFIG3	0x00016208U
#define R_TRAN_CONFIG4	0x0001620CU
#define R_TRAN_CONFIG5	0x00016220U
#define R_TRAN_CONFIG8	0x0001622CU
#define R_TX_DATA	0x00016400U

static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

static struct sdwmodel model;
static struct sdw_cdns cdns;
static struct sdw_bus bus;
static struct cs42l43 codec;
static struct ampspi spi;

struct expect {
	uint32_t address;
	uint32_t value;
};

static void
hook_trouble(
	void *context,
	unsigned dev_num)
{
	(void)context;
	(void)dev_num;
}

/*
 * Builds the world: a started bus with the codec numbered 1 and the SPI
 * master behind it, in raw mode.
 */
static void
world(void)
{
	struct sdw_bus_hooks hooks;
	struct sdw_bus_shape shape;
	struct sdw_adr expected;
	unsigned dev_num;

	fake_log_clear();
	memset(&cdns, 0, sizeof(cdns));
	memset(&bus, 0, sizeof(bus));
	memset(&codec, 0, sizeof(codec));
	sdwmodel_init(&model);
	sdwmodel_cadence_init(&model, WINDOW);
	sdwmodel_attach(&model, 0, codec_id);

	hooks.trouble = hook_trouble;
	hooks.context = NULL;
	CHECK_EQ_INT(sdw_bus_init(&bus, &cdns, sdwmodel_io(&model), WINDOW, &hooks), 0);

	memset(&shape, 0, sizeof(shape));
	shape.rows = 50;
	shape.columns = 8;
	shape.frame_rate_hz = 48000;
	shape.mclk_hz = 19200000;
	shape.clock_hz = 19200000;
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);

	memset(&expected, 0, sizeof(expected));
	expected.version = 3;
	expected.manufacturer = 0x01FA;
	expected.part = 0x4243;
	expected.class_code = 1;
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(dev_num, 1);

	cs42l43_bind(&codec, &bus, dev_num);
	ampspi_init(&spi, &model, 0);
	spi.raw = 1;
	spi.lock = &codec.spi_mutex;
}

static void
world_free(void)
{
	sdwmodel_free(&model);
}

/*
 * Checks the writes the master saw since first against a list.
 */
static void
check_writes(
	unsigned first,
	const struct expect *want,
	unsigned count)
{
	unsigned index;

	CHECK_EQ_INT(spi.write_count - first, count);
	for (index = 0; index < count && first + index < spi.write_count &&
	     first + index < AMPSPI_WRITES_MAX; index++) {
		if (spi.writes[first + index].address != want[index].address ||
		    spi.writes[first + index].value != want[index].value)
			fake_fail(__FILE__, __LINE__,
				  "write %u: got 0x%x = 0x%x, want 0x%x = 0x%x", index,
				  (unsigned)spi.writes[first + index].address,
				  (unsigned)spi.writes[first + index].value,
				  (unsigned)want[index].address, (unsigned)want[index].value);
	}
}

static int
transfer(
	unsigned cs,
	const uint8_t *tx,
	size_t tx_len,
	uint8_t *rx,
	size_t rx_len)
{
	int error;

	cs42l43_spi_lock(&codec);
	error = cs42l43_spi_transfer(&codec, cs, tx, tx_len, rx, rx_len);
	cs42l43_spi_unlock(&codec);
	return error;
}

static void
test_init(void)
{
	static const struct expect want[] = {
		{ R_TRAN_CONFIG6, 15U },
		{ R_TRAN_CONFIG7, 15U },
		{ R_SPI_CONFIG3, 0U },
		{ R_SPI_CONFIG4, 0x10000U },
		{ R_CLK_CONFIG1, 3U },
		{ R_GPIO_FN_SEL, 1U },
		{ R_GPIO_CTRL1, 0x101U },
		{ R_GPIO_CTRL1, 0x100U },
		{ R_SPI_CONFIG2, 0U },
		{ R_BLOCK_EN2, 1U }
	};

	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	check_writes(0, want, 10);
	CHECK_EQ_U32(codec.spi_gpio, 0x100U);
	CHECK_EQ_U32(ampspi_reg(&spi, R_BLOCK_EN2), 1);
	CHECK_EQ_U32(ampspi_reg(&spi, R_GPIO_CTRL1), 0x100U);
	CHECK_EQ_INT(spi.selected, -1);

	/* The pin function bits other than GPIO1's are kept. */
	world_free();
	world();
	sdwmodel_peripheral_set_word(&model, 0, R_GPIO_FN_SEL, 0x00000A00U);
	sdwmodel_peripheral_set_word(&model, 0, R_GPIO_CTRL1, 0x0A000001U);
	spi.reg[13] = 0x0A000001U;
	spi.reg[14] = 0x00000A00U;
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	CHECK_EQ_U32(ampspi_reg(&spi, R_GPIO_FN_SEL), 0x00000A01U);
	CHECK_EQ_U32(ampspi_reg(&spi, R_GPIO_CTRL1), 0x0A000100U);
	CHECK_EQ_U32(codec.spi_gpio, 0x0A000100U);
	world_free();

	/* A codec that is not bound is refused. */
	memset(&codec, 0, sizeof(codec));
	CHECK_EQ_INT(cs42l43_spi_init(&codec), EINVAL);
	CHECK_EQ_INT(cs42l43_spi_init(NULL), EINVAL);
}

static void
test_write_cs0(void)
{
	static const uint8_t tx[4] = { 0x11, 0x22, 0x33, 0x44 };
	static const struct expect want[] = {
		{ R_SPI_CONFIG1, 1U },
		{ R_GPIO_CTRL1, 0U },
		{ R_TRAN_CONFIG3, 0U },
		{ R_TRAN_CONFIG4, 3U },
		{ R_TRAN_CONFIG1, 1U },
		{ R_TX_DATA, 0x44332211U },
		{ R_TRAN_CONFIG8, 1U },
		{ R_GPIO_CTRL1, 0x100U }
	};
	unsigned first;

	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	first = spi.write_count;
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);
	check_writes(first, want, 8);
	CHECK_EQ_INT(spi.frame_count, 1);
	CHECK_EQ_INT(spi.frames[0].cs, 0);
	CHECK_EQ_INT(spi.frames[0].complete, 1);
	CHECK_EQ_INT(spi.frames[0].tx_len, 4);
	CHECK_EQ_INT(spi.frames[0].rx_len, 0);
	CHECK(memcmp(spi.frames[0].tx, tx, 4) == 0);
	CHECK_EQ_INT(spi.selected, -1);
	world_free();
}

static void
test_write_cs1(void)
{
	static const uint8_t tx[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
	static const struct expect want[] = {
		{ R_SPI_CONFIG1, 0U },
		{ R_SPI_CONFIG2, 1U },
		{ R_TRAN_CONFIG3, 0U },
		{ R_TRAN_CONFIG4, 9U },
		{ R_TRAN_CONFIG1, 1U },
		{ R_TX_DATA, 0x04030201U },
		{ R_TX_DATA, 0x08070605U },
		{ R_TX_DATA, 0x00000A09U },
		{ R_TRAN_CONFIG8, 1U },
		{ R_SPI_CONFIG2, 0U }
	};
	unsigned first;

	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	first = spi.write_count;
	CHECK_EQ_INT(transfer(1, tx, 10, NULL, 0), 0);
	check_writes(first, want, 10);
	CHECK_EQ_INT(spi.frame_count, 1);
	CHECK_EQ_INT(spi.frames[0].cs, 1);
	CHECK_EQ_INT(spi.frames[0].tx_len, 10);
	CHECK(memcmp(spi.frames[0].tx, tx, 10) == 0);
	world_free();
}

static void
test_read(void)
{
	static const uint8_t tx[6] = { 0, 1, 2, 3, 4, 5 };
	static const struct expect want[] = {
		{ R_SPI_CONFIG1, 1U },
		{ R_GPIO_CTRL1, 0U },
		{ R_TRAN_CONFIG3, 0U },
		{ R_TRAN_CONFIG4, 5U },
		{ R_TRAN_CONFIG1, 1U },
		{ R_TX_DATA, 0x03020100U },
		{ R_TX_DATA, 0x00000504U },
		{ R_TRAN_CONFIG8, 1U },
		{ R_TRAN_CONFIG3, 1U },
		{ R_TRAN_CONFIG5, 3U },
		{ R_TRAN_CONFIG1, 1U },
		{ R_TRAN_CONFIG8, 0x10U },
		{ R_GPIO_CTRL1, 0x100U }
	};
	uint8_t rx[4];
	unsigned first;

	/* Six bytes out and four in, in one chip select. */
	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	spi.raw_seed = 0x50;
	first = spi.write_count;
	memset(rx, 0, sizeof(rx));
	CHECK_EQ_INT(transfer(0, tx, 6, rx, 4), 0);
	check_writes(first, want, 13);
	CHECK_EQ_INT(rx[0], 0x50);
	CHECK_EQ_INT(rx[1], 0x51);
	CHECK_EQ_INT(rx[2], 0x52);
	CHECK_EQ_INT(rx[3], 0x53);
	CHECK_EQ_INT(spi.frame_count, 1);
	CHECK_EQ_INT(spi.frames[0].tx_len, 6);
	CHECK_EQ_INT(spi.frames[0].rx_len, 4);
	CHECK_EQ_INT(spi.frames[0].complete, 1);

	/* A receive with nothing sent is a read phase alone. */
	first = spi.write_count;
	CHECK_EQ_INT(transfer(1, NULL, 0, rx, 3), 0);
	CHECK_EQ_INT(rx[0], 0x50);
	CHECK_EQ_INT(rx[1], 0x51);
	CHECK_EQ_INT(rx[2], 0x52);
	CHECK_EQ_U32(spi.writes[first + 2].address, R_TRAN_CONFIG3);
	CHECK_EQ_U32(spi.writes[first + 2].value, 1);
	CHECK_EQ_U32(spi.writes[first + 3].address, R_TRAN_CONFIG5);
	CHECK_EQ_U32(spi.writes[first + 3].value, 2);
	world_free();
}

static void
test_blocks(void)
{
	uint8_t tx[40];
	uint8_t rx[40];
	unsigned index;
	unsigned first;
	unsigned sum;
	unsigned count;

	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	for (index = 0; index < 40U; index++)
		tx[index] = (uint8_t)(0xA0U + index);

	/* 40 bytes are blocks of 16, 16 and 8 bytes: 4, 4 and 2 words. */
	first = spi.write_count;
	CHECK_EQ_INT(transfer(1, tx, 40, NULL, 0), 0);
	CHECK_EQ_INT(spi.frames[0].tx_len, 40);
	CHECK(memcmp(spi.frames[0].tx, tx, 40) == 0);
	sum = 0;
	count = 0;
	for (index = first; index < spi.write_count; index++) {
		if (spi.writes[index].address == R_TX_DATA)
			sum++;
		if (spi.writes[index].address == R_TRAN_CONFIG8)
			count++;
	}
	CHECK_EQ_INT(sum, 10);
	CHECK_EQ_INT(count, 3);
	CHECK_EQ_U32(spi.writes[first + 4].address, R_TRAN_CONFIG1);
	CHECK_EQ_U32(spi.writes[first + 3].value, 39);

	/* The words of the second block follow the first block's end. */
	CHECK_EQ_U32(spi.writes[first + 5].value, 0xA3A2A1A0U);
	CHECK_EQ_U32(spi.writes[first + 8].value, 0xAFAEADACU);
	CHECK_EQ_U32(spi.writes[first + 9].address, R_TRAN_CONFIG8);
	CHECK_EQ_U32(spi.writes[first + 10].value, 0xB3B2B1B0U);
	CHECK_EQ_U32(spi.writes[first + 14].address, R_TRAN_CONFIG8);
	CHECK_EQ_U32(spi.writes[first + 15].value, 0xC3C2C1C0U);
	CHECK_EQ_U32(spi.writes[first + 16].value, 0xC7C6C5C4U);
	CHECK_EQ_U32(spi.writes[first + 17].address, R_TRAN_CONFIG8);

	/* 17 bytes are a full block and a block of one word of one byte. */
	first = spi.write_count;
	CHECK_EQ_INT(transfer(0, tx, 17, NULL, 0), 0);
	sum = 0;
	count = 0;
	for (index = first; index < spi.write_count; index++) {
		if (spi.writes[index].address == R_TX_DATA)
			sum++;
		if (spi.writes[index].address == R_TRAN_CONFIG8)
			count++;
	}
	CHECK_EQ_INT(sum, 5);
	CHECK_EQ_INT(count, 2);
	CHECK_EQ_U32(spi.writes[spi.write_count - 3U].value, 0xB0U);

	/* Reading 40 bytes takes three blocks of reads. */
	spi.raw_seed = 0x30;
	first = spi.write_count;
	memset(rx, 0, sizeof(rx));
	CHECK_EQ_INT(transfer(1, tx, 6, rx, 40), 0);
	for (index = 0; index < 40U; index++)
		CHECK_EQ_INT(rx[index], 0x30U + index);
	count = 0;
	for (index = first; index < spi.write_count; index++) {
		if (spi.writes[index].address == R_TRAN_CONFIG8 && spi.writes[index].value == 0x10U)
			count++;
	}
	CHECK_EQ_INT(count, 3);

	/* Reading 17 bytes: a block of 16 and a block of 1. */
	memset(rx, 0, sizeof(rx));
	CHECK_EQ_INT(transfer(0, NULL, 0, rx, 17), 0);
	for (index = 0; index < 17U; index++)
		CHECK_EQ_INT(rx[index], 0x30U + index);
	CHECK_EQ_INT(rx[17], 0);
	world_free();
}

static void
test_limits(void)
{
	static uint8_t big[65532];
	static uint8_t rx_big[65532];
	uint8_t byte;
	unsigned first;
	unsigned index;
	unsigned sum;
	unsigned count;

	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	byte = 0;
	first = spi.write_count;

	/* A chip select the master does not have. */
	CHECK_EQ_INT(transfer(2, &byte, 1, NULL, 0), EINVAL);
	CHECK_EQ_INT(transfer(3, &byte, 1, NULL, 0), EINVAL);

	/* Nothing to send and nothing to receive. */
	CHECK_EQ_INT(transfer(0, &byte, 0, &byte, 0), EINVAL);

	/* More than the master takes in one transfer, alone or together. */
	CHECK_EQ_INT(transfer(0, big, 65533, NULL, 0), EINVAL);
	CHECK_EQ_INT(transfer(0, NULL, 0, rx_big, 65533), EINVAL);
	CHECK_EQ_INT(transfer(0, big, 32766, rx_big, 32767), EINVAL);
	CHECK_EQ_INT(transfer(0, big, 65532, rx_big, 1), EINVAL);
	CHECK_EQ_INT(transfer(0, big, (size_t)-1, rx_big, 2), EINVAL);

	/* A part with bytes and no buffer. */
	CHECK_EQ_INT(transfer(0, NULL, 4, NULL, 0), EINVAL);
	CHECK_EQ_INT(transfer(0, NULL, 0, NULL, 4), EINVAL);
	CHECK_EQ_INT(transfer(0, &byte, 4, NULL, 4), EINVAL);

	/* A missing codec. */
	cs42l43_spi_lock(&codec);
	CHECK_EQ_INT(cs42l43_spi_transfer(NULL, 0, &byte, 1, NULL, 0), EINVAL);
	cs42l43_spi_unlock(&codec);

	/* None of those reached the master. */
	CHECK_EQ_INT(spi.write_count - first, 0);
	CHECK_EQ_INT(spi.frame_count, 0);

	/* The largest transfer is taken: 65532 bytes are 4096 blocks. */
	for (index = 0; index < sizeof(big); index++)
		big[index] = (uint8_t)index;
	first = spi.write_count;
	CHECK_EQ_INT(transfer(1, big, 65532, NULL, 0), 0);
	CHECK_EQ_INT(spi.frame_count, 1);
	CHECK_EQ_INT(spi.frames[0].tx_len, 65532);
	CHECK_EQ_U32(spi.frames[0].tx_sum, 8354826U);
	CHECK_EQ_U32(spi.write_count - first, 5U + 16383U + 4096U + 1U);
	(void)sum;
	(void)count;

	/* And the largest read. */
	spi.raw_seed = 7;
	CHECK_EQ_INT(transfer(0, NULL, 0, rx_big, 65532), 0);
	for (index = 0; index < sizeof(rx_big); index++) {
		if (rx_big[index] != (uint8_t)(7U + index)) {
			fake_fail(__FILE__, __LINE__, "rx byte %u is 0x%x", index, rx_big[index]);
			break;
		}
	}
	world_free();
}

static void
test_without_lock(void)
{
	static const uint8_t tx[4] = { 1, 2, 3, 4 };
	unsigned first;

	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	first = spi.write_count;

	/* The bus must be held: an unheld call is refused and touches nothing. */
	fake_expect_begin();
	CHECK_EQ_INT(cs42l43_spi_transfer(&codec, 0, tx, 4, NULL, 0), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);
	CHECK_EQ_INT(spi.write_count - first, 0);
	CHECK_EQ_INT(spi.frame_count, 0);
	world_free();
}

static void
test_locks(void)
{
	static const uint8_t tx[4] = { 1, 2, 3, 4 };

	world();

	/* The master's own lock is taken by init, and the codec's lock is not. */
	mutex_lock(&codec.codec_mutex);
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);
	CHECK_EQ_INT(mutex_owned(&codec.spi_mutex), 0);
	mutex_unlock(&codec.codec_mutex);

	/* trylock takes a free bus and refuses a held one. */
	CHECK_EQ_INT(cs42l43_spi_trylock(&codec), 0);
	CHECK_EQ_INT(mutex_owned(&codec.spi_mutex), 1);
	CHECK_EQ_INT(cs42l43_spi_trylock(&codec), EBUSY);
	CHECK_EQ_INT(cs42l43_spi_transfer(&codec, 0, tx, 4, NULL, 0), 0);
	cs42l43_spi_unlock(&codec);
	CHECK_EQ_INT(mutex_owned(&codec.spi_mutex), 0);

	/* After the release it is free again. */
	CHECK_EQ_INT(cs42l43_spi_trylock(&codec), 0);
	cs42l43_spi_unlock(&codec);

	/* A caller may hold the bus across two transfers. */
	cs42l43_spi_lock(&codec);
	CHECK_EQ_INT(cs42l43_spi_transfer(&codec, 0, tx, 4, NULL, 0), 0);
	CHECK_EQ_INT(cs42l43_spi_transfer(&codec, 1, tx, 4, NULL, 0), 0);
	CHECK_EQ_INT(mutex_owned(&codec.spi_mutex), 1);
	cs42l43_spi_unlock(&codec);
	world_free();
}

static void
test_waits(void)
{
	static const uint8_t tx[4] = { 1, 2, 3, 4 };
	uint8_t rx[4];
	uint64_t before;
	uint64_t spent;
	unsigned first;

	/* A master that answers after 3 ms is waited for. */
	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	spi.block_delay_us = 3000;
	before = fake_clock_us();
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);
	spent = fake_clock_us() - before;
	CHECK(spent >= 3000U && spent < 6000U);

	/* One that answers just before the limit is waited for as well: the sleep steps over it. */
	spi.block_delay_us = 4950;
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);
	spi.block_delay_us = 5300;
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);

	/* A read waits for the block too. */
	spi.block_delay_us = 2500;
	spi.raw_seed = 0x10;
	CHECK_EQ_INT(transfer(0, NULL, 0, rx, 4), 0);
	CHECK_EQ_INT(rx[3], 0x13);

	/* One that does not answer is given up on after 5 ms, and the select is released. */
	spi.block_delay_us = 0;
	spi.stuck = 1;
	first = spi.write_count;
	before = fake_clock_us();
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), ETIMEDOUT);
	spent = fake_clock_us() - before;
	CHECK(spent >= 5000U && spent < 8000U);
	CHECK_EQ_U32(spi.writes[spi.write_count - 1U].address, R_GPIO_CTRL1);
	CHECK_EQ_U32(spi.writes[spi.write_count - 1U].value, 0x100U);
	CHECK(spi.write_count - first > 0U);
	CHECK_EQ_INT(spi.selected, -1);
	CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].complete, 0);

	/* The same for the second chip select, and for a read. */
	CHECK_EQ_INT(transfer(1, tx, 4, NULL, 0), ETIMEDOUT);
	CHECK_EQ_U32(spi.writes[spi.write_count - 1U].address, R_SPI_CONFIG2);
	CHECK_EQ_U32(spi.writes[spi.write_count - 1U].value, 0);
	CHECK_EQ_INT(transfer(1, NULL, 0, rx, 4), ETIMEDOUT);
	CHECK_EQ_U32(spi.writes[spi.write_count - 1U].address, R_SPI_CONFIG2);
	CHECK_EQ_INT(spi.selected, -1);

	/* After the master recovers a transfer works. */
	spi.stuck = 0;
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);
	world_free();
}

static void
test_lengths(void)
{
	uint8_t tx[48];
	uint8_t rx[64];
	uint8_t *exact;
	unsigned length;
	unsigned index;
	unsigned cs;

	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);

	/* Every length from 1 to 40 is carried whole, to either select, and nothing past it is touched. */
	for (length = 1; length <= 40U; length++) {
		cs = length & 1U;
		for (index = 0; index < sizeof(tx); index++)
			tx[index] = (uint8_t)(0x40U + length + index);
		CHECK_EQ_INT(transfer(cs, tx, length, NULL, 0), 0);
		CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].cs, cs);
		CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].tx_len, length);
		CHECK(memcmp(spi.frames[spi.frame_count - 1U].tx, tx, length) == 0);

		memset(rx, 0xEE, sizeof(rx));
		spi.raw_seed = (uint8_t)(0x90U + length);
		CHECK_EQ_INT(transfer(cs, NULL, 0, rx, length), 0);
		for (index = 0; index < length; index++) {
			if (rx[index] != (uint8_t)(0x90U + length + index)) {
				fake_fail(__FILE__, __LINE__, "length %u: rx byte %u is 0x%x", length,
					  index, rx[index]);
				break;
			}
		}
		for (index = length; index < sizeof(rx); index++) {
			if (rx[index] != 0xEEU) {
				fake_fail(__FILE__, __LINE__, "length %u: rx byte %u was written", length,
					  index);
				break;
			}
		}

		/* A frame that sends and receives. */
		memset(rx, 0xEE, sizeof(rx));
		CHECK_EQ_INT(transfer(cs, tx, 6, rx, length), 0);
		for (index = 0; index < length; index++) {
			if (rx[index] != (uint8_t)(0x90U + length + index)) {
				fake_fail(__FILE__, __LINE__, "length %u after 6: rx byte %u is 0x%x",
					  length, index, rx[index]);
				break;
			}
		}
		for (index = length; index < sizeof(rx); index++) {
			if (rx[index] != 0xEEU) {
				fake_fail(__FILE__, __LINE__, "length %u after 6: rx byte %u was written",
					  length, index);
				break;
			}
		}
		CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].tx_len, 6);
		CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].rx_len, length);

		/* Buffers of exactly the length: a read or write past them is caught by the sanitizer. */
		exact = malloc(length);
		CHECK(exact != NULL);
		if (exact != NULL) {
			for (index = 0; index < length; index++)
				exact[index] = (uint8_t)(0x11U * index + length);
			CHECK_EQ_INT(transfer(cs, exact, length, NULL, 0), 0);
			CHECK(memcmp(spi.frames[spi.frame_count - 1U].tx, exact, length) == 0);
			CHECK_EQ_INT(transfer(cs, NULL, 0, exact, length), 0);
			for (index = 0; index < length; index++)
				CHECK_EQ_INT(exact[index], (uint8_t)(0x90U + length + index));
			CHECK_EQ_INT(transfer(cs, tx, 6, exact, length), 0);
			free(exact);
		}
	}
	world_free();
}

/*
 * Makes one command to the codec fail, in turn each command of an operation,
 * and checks that the operation reports the failure.
 */
static void
sweep(
	int kind)
{
	static const uint8_t tx[40] = {
		1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20,
		21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40
	};
	uint8_t rx[40];
	unsigned skip;
	unsigned failed;
	int error;

	failed = 0;
	for (skip = 0; skip < 4000U; skip += 3U) {
		world();
		if (kind != 0)
			CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
		model.peripheral[0].fail_skip = skip;
		model.peripheral[0].nak_count = 1;
		fake_expect_begin();
		switch (kind) {
		case 0:
			error = cs42l43_spi_init(&codec);
			break;
		case 1:
			error = transfer(0, tx, 4, NULL, 0);
			break;
		case 2:
			error = transfer(1, tx, 6, rx, 20);
			break;
		default:
			error = transfer(0, tx, 40, NULL, 0);
			break;
		}
		(void)fake_expect_end();
		if (model.peripheral[0].nak_count != 0U) {
			world_free();
			break;
		}
		if (error != EIO)
			fake_fail(__FILE__, __LINE__, "kind %d: a command failed at %u and the result was %d", kind,
				  skip, error);
		failed++;
		world_free();
	}
	CHECK(failed >= 10U);
}

static void
test_failures(void)
{
	sweep(0);
	sweep(1);
	sweep(2);
	sweep(3);
}

/*
 * A codec that leaves the bus in the middle of a transfer, at each command of
 * it in turn, takes nothing that would release the select.  Once it answers
 * again the next transfer, to either amplifier, is a frame of its own: the
 * select left behind is released first.
 */
static void
test_lost_select(void)
{
	static const uint8_t tx[6] = { 1, 2, 3, 4, 5, 6 };
	uint8_t rx[4];
	unsigned skip;
	unsigned cs;
	unsigned next;
	unsigned left;

	for (cs = 0; cs < 2U; cs++) {
		for (next = 0; next < 2U; next++) {
			left = 0;
			for (skip = 0; skip < 400U; skip++) {
				world();
				CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
				model.peripheral[0].fail_skip = skip;
				model.peripheral[0].nak_count = 1000;
				if (transfer(cs, tx, 6, rx, 4) == 0) {
					world_free();
					break;
				}
				if (spi.selected >= 0)
					left++;
				model.peripheral[0].fail_skip = 0;
				model.peripheral[0].nak_count = 0;

				CHECK_EQ_INT(transfer(next, tx, 6, rx, 4), 0);
				CHECK_EQ_INT(spi.selected, -1);
				CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].cs, next);
				CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].complete, 1);
				CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].tx_len, 6);
				world_free();
			}
			CHECK(left >= 20U);
		}
	}

	/* A release that fails again is made by the transfer after it. */
	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);
	model.peripheral[0].fail_skip = 20;
	model.peripheral[0].nak_count = 1000;
	CHECK_EQ_INT(transfer(0, tx, 6, NULL, 0), EIO);
	CHECK_EQ_INT(spi.selected, 0);
	CHECK_EQ_INT(transfer(1, tx, 6, NULL, 0), EIO);
	CHECK_EQ_INT(spi.selected, 0);
	model.peripheral[0].nak_count = 0;
	CHECK_EQ_INT(transfer(1, tx, 6, NULL, 0), 0);
	CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].cs, 1);
	CHECK_EQ_INT(spi.frames[spi.frame_count - 1U].complete, 1);

	/* Nothing is released twice: the transfer after that starts with its own select. */
	next = spi.write_count;
	CHECK_EQ_INT(transfer(1, tx, 6, NULL, 0), 0);
	CHECK_EQ_U32(spi.writes[next].address, R_SPI_CONFIG1);
	world_free();
}

static void
test_sleeps(void)
{
	static const uint8_t tx[4] = { 1, 2, 3, 4 };
	uint8_t rx[4];
	unsigned before;
	unsigned index;

	world();
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);

	/* A master that answers at once or in 100 us is waited for without sleeping. */
	before = model.sleep_log_count;
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);
	spi.block_delay_us = 100;
	CHECK_EQ_INT(transfer(1, tx, 4, NULL, 0), 0);
	CHECK_EQ_INT(model.sleep_log_count - before, 0);

	/* One that needs 3 ms is waited for with sleeps of a millisecond. */
	spi.block_delay_us = 3000;
	CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);
	CHECK(model.sleep_log_count - before >= 2U);
	for (index = before; index < model.sleep_log_count && index < 256U; index++)
		CHECK_EQ_INT(model.sleep_log[index], 1000);

	/* The read after a write waits for its own block, not for the write's. */
	spi.block_delay_us = 2500;
	spi.raw_seed = 0x21;
	CHECK_EQ_INT(transfer(0, tx, 4, rx, 4), 0);
	CHECK_EQ_INT(rx[0], 0x21);
	CHECK_EQ_INT(rx[3], 0x24);
	world_free();
}

static void
test_last_look(void)
{
	static const uint8_t tx[4] = { 1, 2, 3, 4 };
	unsigned back;
	unsigned word_us;

	/*
	 * A master that answers at any time up to the 5 ms the driver waits is
	 * waited for, whichever look at the status the answer falls between:
	 * the look made after the time ran out sees an answer that came in
	 * time.  The time counts from the end of the end-of-block write, which takes four
	 * accesses.
	 */
	for (word_us = 50; word_us <= 450U; word_us += 50U) {
		for (back = 100; back <= 2500U; back += 100U) {
			world();
			CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);

			/* Each access takes long enough for a look at the status to straddle the end of the time. */
			model.per_word_us = word_us;
			spi.block_delay_us = 5000U + 4U * word_us - back;
			CHECK_EQ_INT(transfer(0, tx, 4, NULL, 0), 0);
			world_free();
		}
	}
}

int
main(void)
{
	fake_kern_reset();
	test_init();
	test_write_cs0();
	test_write_cs1();
	test_read();
	test_blocks();
	test_limits();
	test_without_lock();
	test_locks();
	test_waits();
	test_lengths();
	test_failures();
	test_lost_select();
	test_sleeps();
	test_last_look();
	return fake_kern_finish() != 0;
}
